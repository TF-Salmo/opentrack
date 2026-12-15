#include "game-finder.hpp"

#ifdef _WIN32

#include <algorithm>
#include <iterator>
#include <utility>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSettings>
#include <QStringList>

#include <windows.h>

namespace {

// enough for <game>/<project>/Binaries/Win64/<game>.exe
constexpr int max_depth = 4;

const QRegularExpression& skipped_dirs()
{
    static const QRegularExpression re {
        "redist|directx|dotnet|installer|backup|anticheat|battleye|^support$|^tools$|^engine$|^\\.",
        QRegularExpression::CaseInsensitiveOption
    };
    return re;
}

const QRegularExpression& skipped_exes()
{
    static const QRegularExpression re {
        "redist|dotnet|^ndp\\d|setup|install|^unins|crash|report|anticheat|battleye"
        "|cef|webhelper|subprocess|server|editor|modelviewer|updater|wizard|config|settings",
        QRegularExpression::CaseInsensitiveOption
    };
    return re;
}

void collect_exes(const QString& path, int depth, QFileInfoList& out)
{
    const QDir dir(path);

    for (const auto& x : dir.entryInfoList({ "*.exe" }, QDir::Files | QDir::Hidden))
        if (!skipped_exes().match(x.fileName()).hasMatch())
            out.append(x);

    if (depth < max_depth)
        for (const auto& x : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks))
            if (!skipped_dirs().match(x.fileName()).hasMatch())
                collect_exes(x.filePath(), depth + 1, out);
}

// The game itself is normally the largest program in its folder. Launchers
// count for less, but some games (Cliffs of Dover) really run as Launcher.exe.
qint64 score(const QFileInfo& x)
{
    return x.fileName().contains("launch", Qt::CaseInsensitive) ? x.size() / 4 : x.size();
}

void add(QList<found_game>& games, const QString& name, const QString& exe, bool running)
{
    for (auto& x : games)
        if (!x.exe.compare(exe, Qt::CaseInsensitive))
        {
            if (!running && !x.name.split(" / ").contains(name))
                x.name += " / " + name;
            return;
        }
    games.append({ name, exe, running });
}

void add_from_dir(QList<found_game>& games, const QString& name, const QString& path)
{
    // an empty path would mean the current directory
    if (name.isEmpty() || path.isEmpty() || !QDir(path).exists() || QDir(path).isRoot())
        return;

    QFileInfoList exes;
    collect_exes(path, 0, exes);
    if (exes.isEmpty())
        return;

    const auto best = *std::max_element(exes.cbegin(), exes.cend(),
                                        [](const auto& a, const auto& b) { return score(a) < score(b); });

    // some games have a separate program for each renderer
    for (const auto& x : exes)
        if (x.path() == best.path() && score(x) >= score(best) / 4 * 3)
            add(games, name, x.fileName(), false);
}

QString read_text(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString{};
}

QStringList vdf_values(const QString& text, const QString& key)
{
    const QRegularExpression re { "\"" + key + "\"\\s+\"((?:[^\"\\\\]|\\\\.)*)\"",
                                  QRegularExpression::CaseInsensitiveOption };
    QStringList ret;
    for (auto it = re.globalMatch(text); it.hasNext(); )
        ret.append(it.next().captured(1).replace("\\\\", "\\").replace("\\\"", "\""));
    return ret;
}

void find_steam(QList<found_game>& games)
{
    const QString steam = QSettings("HKEY_CURRENT_USER\\Software\\Valve\\Steam",
                                    QSettings::NativeFormat).value("SteamPath").toString();
    if (steam.isEmpty())
        return;

    QStringList libraries { steam };
    libraries += vdf_values(read_text(steam + "/steamapps/libraryfolders.vdf"), "path");

    QStringList seen;
    for (const auto& lib : libraries)
    {
        const QDir apps(lib + "/steamapps");
        const QString id = apps.canonicalPath().toLower();
        if (id.isEmpty() || seen.contains(id))
            continue;
        seen.append(id);

        for (const auto& x : apps.entryInfoList({ "appmanifest_*.acf" }, QDir::Files))
        {
            const QString text = read_text(x.filePath());
            const auto name = vdf_values(text, "name"), dir = vdf_values(text, "installdir");
            if (!name.isEmpty() && !dir.isEmpty() && !dir[0].isEmpty())
                add_from_dir(games, name[0], apps.filePath("common/" + dir[0]));
        }
    }
}

void find_epic(QList<found_game>& games)
{
    const QDir dir(qEnvironmentVariable("ProgramData") + "/Epic/EpicGamesLauncher/Data/Manifests");

    for (const auto& x : dir.entryInfoList({ "*.item" }, QDir::Files))
    {
        const auto json = QJsonDocument::fromJson(read_text(x.filePath()).toUtf8()).object();
        // the same folder lists Unreal Engine and its plugins
        if (json["AppCategories"].toArray().contains(QJsonValue("games")))
            add_from_dir(games, json["DisplayName"].toString(), json["InstallLocation"].toString());
    }
}

void find_gog(QList<found_game>& games)
{
    QSettings s("HKEY_LOCAL_MACHINE\\SOFTWARE\\GOG.com\\Games", QSettings::Registry32Format);

    for (const auto& id : s.childGroups())
        add_from_dir(games, s.value(id + "/gameName").toString(), s.value(id + "/path").toString());
}

// simulators that have their own installer
void find_standalone(QList<found_game>& games)
{
    static const QRegularExpression known {
        "FlightGear|X-Plane|DCS World|IL-2|Falcon BMS|War Thunder|Rise of Flight|Prepar3D"
        "|Flight Simulator|Condor|Aerofly|Assetto Corsa|Elite.Dangerous|Star Citizen",
        QRegularExpression::CaseInsensitiveOption
    };
    const QString key = "\\Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";

    for (const auto& [root, format] : { std::pair { "HKEY_LOCAL_MACHINE", QSettings::Registry64Format },
                                        std::pair { "HKEY_LOCAL_MACHINE", QSettings::Registry32Format },
                                        std::pair { "HKEY_CURRENT_USER", QSettings::NativeFormat } })
    {
        QSettings s(QString(root) + key, format);
        for (const auto& id : s.childGroups())
        {
            const QString name = s.value(id + "/DisplayName").toString();
            // Steam's own entries were handled above
            if (!id.startsWith("Steam App") && known.match(name).hasMatch())
                add_from_dir(games, name, s.value(id + "/InstallLocation").toString().remove('"'));
        }
    }
}

BOOL CALLBACK add_window(HWND w, LPARAM arg)
{
    if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER) || !GetWindowTextLengthW(w))
        return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (!pid || pid == GetCurrentProcessId())
        return TRUE;

    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h)
        return TRUE;

    wchar_t path[4096], title[256];
    DWORD len = (DWORD)std::size(path);
    const bool ok = QueryFullProcessImageNameW(h, 0, path, &len);
    CloseHandle(h);

    if (ok && GetWindowTextW(w, title, (int)std::size(title)))
    {
        const QFileInfo exe(QDir::fromNativeSeparators(QString::fromWCharArray(path, (int)len)));
        const QString windows = QDir::fromNativeSeparators(qEnvironmentVariable("SystemRoot")) + "/";
        if (!exe.filePath().startsWith(windows, Qt::CaseInsensitive))
            add(*reinterpret_cast<QList<found_game>*>(arg), QString::fromWCharArray(title), exe.fileName(), true);
    }

    return TRUE;
}

} // namespace

QList<found_game> find_games()
{
    QList<found_game> games;

    find_steam(games);
    find_epic(games);
    find_gog(games);
    find_standalone(games);

    std::sort(games.begin(), games.end(), [](const auto& a, const auto& b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });

    // covers games from anywhere else, such as the Microsoft Store
    EnumWindows(add_window, reinterpret_cast<LPARAM>(&games));

    return games;
}

#else

QList<found_game> find_games() { return {}; }

#endif
