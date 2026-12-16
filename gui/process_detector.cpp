/* Copyright (c) 2015, Stanislaw Halik <sthalik@misaki.pl>

 * Permission to use, copy, modify, and/or distribute this
 * software for any purpose with or without fee is hereby granted,
 * provided that the above copyright notice and this permission
 * notice appear in all copies.
 */

#include "process_detector.h"
#include "game-finder.hpp"
#include "options/options.hpp"
#include "compat/process-list.hpp"
#include "compat/base-path.hpp"

#include <QList>
#include <QFileDialog>
#include <QComboBox>
#include <QString>
#include <QHash>
#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QVBoxLayout>
#include <QPushButton>
#include <QSettings>
#include <QtEvents>

static constexpr auto RECORD_SEPARATOR = QChar(char(0x1e));  // RS ^]
static constexpr auto UNIT_SEPARATOR = QChar(char(0x1f));    // US ^_

enum column : int { col_game, col_exe, col_profile, col_browse };

using namespace options;
using namespace options::globals;

void proc_detector_settings::set_game_list(const QString &game_list)
{
    with_global_settings_object([&](QSettings& settings) {
        settings.setValue("executable-list", game_list);
        mark_global_ini_modified();
    });
}

QString proc_detector_settings::get_game_list()
{
    return with_global_settings_object([&](QSettings& settings) {
        return settings.value("executable-list").toString();
    });
}

// kept apart from the executable list, so that other versions can still read the list
void proc_detector_settings::set_game_names(const QString& names)
{
    with_global_settings_object([&](QSettings& settings) {
        settings.setValue("executable-game-names", names);
        mark_global_ini_modified();
    });
}

bool proc_detector_settings::is_enabled()
{
    return with_global_settings_object([&](QSettings& settings) {
        return settings.value("executable-detector-enabled", false).toBool();
    });
}

void proc_detector_settings::set_is_enabled(bool enabled)
{
    with_global_settings_object([&](QSettings& settings) {
        settings.setValue("executable-detector-enabled", enabled);
        mark_global_ini_modified();
    });
}

#ifdef __GNUG__
#   pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

static QHash<QString, QString> split_pairs(const QString& str)
{
    constexpr auto split_flag =
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
        Qt::SkipEmptyParts;
#else
        QString::SkipEmptyParts;
#endif
    QStringList pairs = str.split(RECORD_SEPARATOR, split_flag);
    QHash<QString, QString> ret;
    ret.reserve(pairs.size() * 2);
    for (auto const& pair : pairs)
    {
        QStringList tmp = pair.split(UNIT_SEPARATOR);
        if (tmp.count() != 2)
            continue;
        if (tmp[0].contains(UNIT_SEPARATOR) || tmp[0].contains(RECORD_SEPARATOR))
            continue;
        if (tmp[1].contains(UNIT_SEPARATOR) || tmp[1].contains(RECORD_SEPARATOR))
            continue;
        if (tmp[0].isEmpty() || tmp[1].isEmpty())
            continue;
        ret[tmp[0]] = tmp[1];
    }
    return ret;
}

QHash<QString, QString> proc_detector_settings::split_process_names()
{
    return split_pairs(get_game_list());
}

QHash<QString, QString> proc_detector_settings::get_game_names()
{
    return split_pairs(with_global_settings_object([&](QSettings& settings) {
        return settings.value("executable-game-names").toString();
    }));
}

void BrowseButton::browse()
{
    QString dir_path = QFileInfo(ini_pathname()).absolutePath();
    QString filename = QFileDialog::getOpenFileName(
                           this,
                           tr("Set executable name"),
                           dir_path,
                           tr("Executable (*.exe);;All Files (*)"));
    QDir::setCurrent(OPENTRACK_BASE_PATH);
    filename = QFileInfo(filename).fileName();
    if (!filename.isNull())
        twi->setText(filename);
}

int process_detector::add_row(QString const& exe_name, QString const& profile, QString const& game_name)
{
    int i = ui.tableWidget->rowCount();
    ui.tableWidget->insertRow(i);

    QComboBox* cb = new QComboBox();
    cb->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Maximum);
    cb->addItems(ini_list());
    cb->setCurrentText(ini_filename());
    cb->setToolTip(tr("The opentrack profile to load when this game starts."));
    ui.tableWidget->setCellWidget(i, col_profile, cb);

    QTableWidgetItem* twi = new QTableWidgetItem(exe_name);
    ui.tableWidget->setItem(i, col_exe, twi);
    ui.tableWidget->setItem(i, col_game, new QTableWidgetItem(game_name));

    {
        BrowseButton* b = new BrowseButton(twi);
        b->setText("...");
        b->setToolTip(tr("Find the game's program on this PC."));
        QObject::connect(b, &BrowseButton::clicked, b, &BrowseButton::browse);
        ui.tableWidget->setCellWidget(i, col_browse, b);
    }

    cb->setCurrentText(profile);

    return i;
}

void process_detector::load_rows()
{
    for (int k = ui.tableWidget->size().height() - 1; k >= 0; k--)
        ui.tableWidget->removeRow(k);
    auto profiles = s.split_process_names();
    auto names = s.get_game_names();
    auto keys = profiles.keys();
    std::sort(keys.begin(), keys.end(), [&](auto const& a, auto const& b) {
        int x = names.value(a).compare(names.value(b), Qt::CaseInsensitive);
        return x ? x < 0 : a < b;
    });
    for (auto const& n : keys)
        add_row(n, profiles[n], names.value(n));
}

process_detector::process_detector(QWidget* parent) : QWidget(parent)
{
    ui.setupUi(this);
    connect(ui.add, SIGNAL(clicked()), this, SLOT(add()));
    connect(ui.remove, SIGNAL(clicked()), this, SLOT(remove()));
    connect(ui.detect, &QPushButton::clicked, this, &process_detector::detect);
#ifndef _WIN32
    ui.detect->hide();
#endif

    load_rows();

    QResizeEvent e(ui.tableWidget->size(), ui.tableWidget->size());
    ui.tableWidget->resizeEvent(&e);
    ui.enabled->setChecked(s.is_enabled());
}

void process_detector::save()
{
    QString str, names;

    for (int i = 0; i < ui.tableWidget->rowCount(); i++)
    {
        auto exe = ui.tableWidget->item(i, col_exe)->text();
        auto name = ui.tableWidget->item(i, col_game)->text().simplified()
                        .remove(RECORD_SEPARATOR).remove(UNIT_SEPARATOR);
        auto widget = qobject_cast<QComboBox*>(ui.tableWidget->cellWidget(i, col_profile));
        if (!widget)
            continue;
        auto profile = widget->currentText();
        str += RECORD_SEPARATOR + exe + UNIT_SEPARATOR + profile;
        names += RECORD_SEPARATOR + exe + UNIT_SEPARATOR + name;
    }

    s.set_game_list(str);
    s.set_game_names(names);
    s.set_is_enabled(ui.enabled->isChecked());
}

void process_detector::revert()
{
    load_rows();
    ui.enabled->setChecked(s.is_enabled());
}

void process_detector::add()
{
    add_row();
}

void process_detector::remove()
{
    int r = ui.tableWidget->currentRow();
    if (r != -1)
        ui.tableWidget->removeRow(r);
}

void process_detector::detect()
{
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto games = find_games();
    QApplication::restoreOverrideCursor();

    QStringList listed;
    for (int i = 0; i < ui.tableWidget->rowCount(); i++)
    {
        const auto exe = ui.tableWidget->item(i, col_exe)->text();
        listed.append(exe);

        // name the games that were added by hand
        if (auto* name = ui.tableWidget->item(i, col_game); name->text().isEmpty())
            for (auto const& g : games)
                if (!g.running && !g.exe.compare(exe, Qt::CaseInsensitive))
                    name->setText(g.name);
    }

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Detect games"));
    dlg.resize(520, 400);

    auto* label = new QLabel(tr("Tick the games to add. They will use the current profile, %1.").arg(ini_filename()));
    label->setWordWrap(true);
    auto* list = new QListWidget;
    list->setToolTip(tr("Tick a game to start tracking automatically when it runs."));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    auto* layout = new QVBoxLayout(&dlg);
    layout->addWidget(label);
    layout->addWidget(list);
    layout->addWidget(buttons);

    for (auto const& g : games)
    {
        if (listed.contains(g.exe, Qt::CaseInsensitive))
            continue;
        auto text = g.running ? tr("Running now: %1 (%2)") : tr("%1 (%2)");
        auto* item = new QListWidgetItem(text.arg(g.name, g.exe), list);
        item->setData(Qt::UserRole, g.exe);
        item->setData(Qt::UserRole + 1, g.name);
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        // running programs may be anything, so leave those to the user
        item->setCheckState(g.running ? Qt::Unchecked : Qt::Checked);
    }

    if (!list->count())
    {
        QMessageBox::information(this, tr("Detect games"),
                                 tr("No new games were found. Start the game, then try again."));
        return;
    }

    if (dlg.exec() != QDialog::Accepted)
        return;

    bool added = false;
    for (int i = 0; i < list->count(); i++)
        if (auto* item = list->item(i); item->checkState() == Qt::Checked)
        {
            add_row(item->data(Qt::UserRole).toString(), {}, item->data(Qt::UserRole + 1).toString());
            added = true;
        }

    // the list does nothing while this is off
    if (added)
        ui.enabled->setChecked(true);
}

bool process_detector_worker::should_stop()
{
    if (last_exe_name == QString())
        return false;

    proc_detector_settings s;

    if (!s.is_enabled())
    {
        last_exe_name = QString{};
        return false;
    }

    QStringList exe_list = get_all_executable_names();

    if (exe_list.contains(last_exe_name))
        return false;

    last_exe_name = QString{};

    return true;
}

bool process_detector_worker::profile_to_start(QString& str)
{
    proc_detector_settings s;
    if (!s.is_enabled())
    {
        last_exe_name = QString{};
        return false;
    }

    auto filenames = s.split_process_names();
    if (filenames.isEmpty())
        return false;

    QStringList exe_list = get_all_executable_names();

    // assuming manual stop by user button click.
    // don't automatically start again while the same process is running.
    if (!last_exe_name.isEmpty() && exe_list.contains(last_exe_name))
        return false;
    // it's gone, we can start automatically again
    last_exe_name = QString();

    for (auto&& name : exe_list)
        if (filenames.contains(name))
        {
            str = filenames[name];
            last_exe_name = name;
            return str != QString{};
        }

    return false;
}
