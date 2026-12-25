// ANTS-6324 — the terminal's Claude state readers against whole sessions.
// See spec.md. tools/replay-claude-sessions.sh runs DISABLED_RealSessions.

#include "claudebgtasks.h"
#include "claudeintegration.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <cstdio>

namespace {

// Every record type seen in this machine's transcripts on 2026-12-25.
const QSet<QString> &knownTypes() {
    static const QSet<QString> k = {
        "assistant", "user", "human", "attachment", "system", "summary", "progress",
        "queue-operation", "data-flow-records", "api-request", "api-request-blob",
        "api-request-route", "api-request-shape", "last-prompt", "session-owner",
        "atis-latch", "repl-mode", "agent-name", "custom-title", "ai-title", "mode",
        "permission-mode", "call-started", "file-history-delta", "file-history-snapshot",
        "tools-used", "cost-state", "pr-link", "derived-from"};
    return k;
}

struct Session {
    QByteArray bytes;             // the read part, from a line start
    QList<qsizetype> turnEnds;    // cut points, see turnEnds()
    QMap<QString, int> unknown;   // type -> count
    QString lastTurn;             // how the newest turn record reads
};

bool endsTurn(const QJsonObject &ev) {
    if (ev.value("type").toString() != QLatin1String("assistant")) return false;
    const QJsonObject msg = ev.value("message").toObject();
    const QString stop = msg.value("stop_reason").toString();
    if (stop != QLatin1String("end_turn") && stop != QLatin1String("stop_sequence")) return false;
    for (const QJsonArray content = msg.value("content").toArray(); const QJsonValue &c : content)
        if (c.toObject().value("type").toString() == QLatin1String("tool_use")) return false;
    return true;
}

// INV-1 — for each record that ends a turn, the offset of the next turn record,
// or the end of the file.
Session read(const QByteArray &bytes) {
    Session s;
    s.bytes = bytes;
    bool open = false;
    for (qsizetype at = 0; at < bytes.size();) {
        qsizetype nl = bytes.indexOf('\n', at);
        if (nl < 0) nl = bytes.size();
        const QJsonObject ev = QJsonDocument::fromJson(bytes.mid(at, nl - at)).object();
        const QString type = ev.value("type").toString();
        if (!type.isEmpty() && !knownTypes().contains(type)) ++s.unknown[type];
        const bool turn = type == QLatin1String("assistant") || type == QLatin1String("user")
            || type == QLatin1String("human");
        if (turn) {
            if (open) s.turnEnds << at;
            open = endsTurn(ev);
            s.lastTurn = type;
            const QString stop = ev.value("message").toObject().value("stop_reason").toString();
            if (!stop.isEmpty()) s.lastTurn += QLatin1Char('/') + stop;
        }
        at = nl + 1;
    }
    if (open) s.turnEnds << bytes.size();
    return s;
}

const char *name(ClaudeState s) {
    switch (s) {
    case ClaudeState::NotRunning: return "NotRunning";
    case ClaudeState::Idle: return "Idle";
    case ClaudeState::Thinking: return "Thinking";
    case ClaudeState::ToolUse: return "ToolUse";
    case ClaudeState::Compacting: return "Compacting";
    }
    return "?";
}

ClaudeState stateOf(const QString &scratch, const QByteArray &bytes) {
    QFile f(scratch);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size()) {
        ADD_FAILURE() << "cannot write " << scratch.toStdString();
        return ClaudeState::NotRunning;
    }
    f.close();
    return ClaudeIntegration::parseTranscriptTail(scratch, false).state;
}

QByteArray assistant(const char *stop) {
    return QByteArray(R"({"type":"assistant","message":{"stop_reason":")") + stop
        + R"(","content":[{"type":"text","text":"x"}]}})" + "\n";
}
const QByteArray kPrompt = R"({"type":"user","message":{"role":"user","content":"go"}})" "\n";
const QByteArray kMode = R"({"type":"mode","mode":"normal"})" "\n";

}  // namespace

// INV-1
TEST(ClaudeTranscriptReplay, EachEndedTurnIsCutBeforeTheNextOne) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QByteArray first = kPrompt + assistant("end_turn") + kMode;
    const QByteArray all = first + kPrompt + assistant("tool_use") + kPrompt
        + assistant("end_turn") + kMode;
    const Session s = read(all);
    EXPECT_EQ(s.turnEnds, (QList<qsizetype>{first.size(), all.size()}));
    for (const qsizetype cut : s.turnEnds)
        EXPECT_EQ(stateOf(tmp.filePath(QStringLiteral("t.jsonl")), all.first(cut)),
                  ClaudeState::Idle);
    // One record later the next turn is running, so the cut is what matters.
    EXPECT_EQ(stateOf(tmp.filePath(QStringLiteral("t.jsonl")), first + kPrompt),
              ClaudeState::Thinking);
}

// INV-2
TEST(ClaudeTranscriptReplay, AnUnknownRecordTypeIsNamed) {
    const QByteArray mystery = R"({"type":"mystery"})" "\n";
    const Session s = read(kPrompt + mystery + assistant("end_turn") + mystery);
    EXPECT_EQ(s.unknown, (QMap<QString, int>{{QStringLiteral("mystery"), 2}}));
}

// Not a contract: a measurement over this machine's own sessions, started by
// tools/replay-claude-sessions.sh. ANTS_REPLAY_DAYS bounds how far back.
TEST(ClaudeTranscriptReplay, DISABLED_RealSessions) {
    constexpr qint64 kRead = 4 * 1024 * 1024;   // the newest part of each file
    constexpr int kTurnsEach = 12;
    const QString dir = qEnvironmentVariable("ANTS_REPLAY_DIR");
    ASSERT_FALSE(dir.isEmpty()) << "set ANTS_REPLAY_DIR to Claude Code's projects folder";
    const int days = qEnvironmentVariableIntValue("ANTS_REPLAY_DAYS");
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QDateTime since = now.addDays(days > 0 ? -days : -3);
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    struct Group { int count = 0; QString example; };
    QMap<QString, Group> wrongTurnEnd, notIdle, openTask, unknown;
    const auto note = [](QMap<QString, Group> &g, const QString &key, const QString &file, int n = 1) {
        Group &e = g[key];
        e.count += n;
        e.example = file;
    };
    int sessions = 0, turns = 0;
    // <project>/<session>.jsonl only: a helper's transcript lies deeper.
    const QStringList projects = QDir(dir).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &project : projects) {
        const QFileInfoList files = QDir(dir + QLatin1Char('/') + project)
            .entryInfoList({QStringLiteral("*.jsonl")}, QDir::Files);
        for (const QFileInfo &fi : files) {
            if (fi.lastModified() < since) continue;
            QFile f(fi.filePath());
            if (!f.open(QIODevice::ReadOnly)) continue;
            if (f.size() > kRead) {
                f.seek(f.size() - kRead);
                f.readLine();
            }
            const Session s = read(f.readAll());
            f.close();
            ++sessions;
            for (auto it = s.unknown.cbegin(); it != s.unknown.cend(); ++it)
                note(unknown, it.key(), fi.filePath(), it.value());
            for (const qsizetype cut : s.turnEnds.last(qMin<qsizetype>(kTurnsEach, s.turnEnds.size()))) {
                ++turns;
                const qsizetype from = qMax<qsizetype>(0, cut - 1024 * 1024);
                const ClaudeState got = stateOf(tmp.filePath(QStringLiteral("cut.jsonl")),
                                                s.bytes.mid(from, cut - from));
                if (got != ClaudeState::Idle)
                    note(wrongTurnEnd, QString::fromLatin1(name(got)),
                         fi.filePath() + QStringLiteral(" at byte ")
                             + QString::number(fi.size() - s.bytes.size() + cut));
            }
            if (fi.lastModified().secsTo(now) < 3600) continue;   // may still be running
            const auto snap = ClaudeIntegration::parseTranscriptTail(fi.filePath(), false);
            if (snap.stateDetermined && snap.state != ClaudeState::Idle)
                note(notIdle, QStringLiteral("%1 after %2").arg(QLatin1String(name(snap.state)), s.lastTurn),
                     fi.filePath());
            for (const auto tasks = ClaudeBgTaskTracker::parseTranscript(fi.filePath());
                 const ClaudeBackgroundTask &t : tasks)
                if (!t.finished) note(openTask, t.tool, fi.filePath());
        }
    }
    const auto print = [](const char *title, const QMap<QString, Group> &g) {
        fprintf(stderr, "\n%s: %s\n", title, g.isEmpty() ? "none" : "");
        for (auto it = g.cbegin(); it != g.cend(); ++it)
            fprintf(stderr, "  %5d  %-34s e.g. %s\n", it->count, qPrintable(it.key()),
                    qPrintable(it->example));
    };
    fprintf(stderr, "sessions %d, ended turns checked %d\n", sessions, turns);
    print("WRONG: an ended turn that does not read Idle", wrongTurnEnd);
    print("WRONG: record types the readers do not know", unknown);
    print("LOOK: quiet for an hour, not Idle (right if it was closed mid-turn)", notIdle);
    print("LOOK: background tasks still open in a quiet session, by tool", openTask);
    EXPECT_TRUE(wrongTurnEnd.isEmpty());
    EXPECT_TRUE(unknown.isEmpty());
}
