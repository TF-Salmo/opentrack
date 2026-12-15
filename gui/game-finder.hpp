#pragma once

#include <QList>
#include <QString>

struct found_game
{
    QString name; // shown to the user
    QString exe;  // file name only, as reported by the process list
    bool running; // a running program, not necessarily a game
};

// Installed games, then other programs that have a window open.
// Windows only, returns nothing elsewhere.
QList<found_game> find_games();
