// ANTS-4909 — whether a worker's tab may be opened, and what is typed into it.
// Contract: docs/specs/ANTS-4909-colony-spawn.md.
//
// Every decision of the `colony_spawn` verb over plain values, so it is tested
// with no window. Who is calling, and opening the tab, are the verb's:
// RemoteControl::cmdColonySpawn() (src/remotecontrol_terminal.cpp).
#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

class RoadmapStore;

namespace ColonySpawn {

// Longest line typed into the new shell, in UTF-8. It is typed before the shell
// reads it, and a terminal in that state keeps only 4095 bytes of a line.
inline constexpr int kLineMaxBytes = 4000;

struct Request { QString id, cwd, prompt; };

struct Facts {
    QString mainRoot;       // the caller's main checkout, canonical
    QStringList shellCwds;  // the folder of every shell this terminal holds
    QString shell;          // the program a new tab runs
    int maxWorkers = 0;     // Config::colonyMaxWorkers()
};

struct Plan {
    QJsonObject refusal;    // empty when the tab may be opened
    QString id, cwd;        // as the store holds it; canonical
    QString command;        // the line to type, its newline included
};

Plan plan(const RoadmapStore &store, qint64 projectId, const Request &request,
          const Facts &facts);

}  // namespace ColonySpawn
