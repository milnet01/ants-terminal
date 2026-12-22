// ANTS-2094 — result offload as a client sees it, through a real ants-mcpd.
// Contract: spec.md here. In test_claude, which builds that binary; the rest
// of the feature's cases are in test_core.

#include "../standalone_mcp_server/mcpd_session.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#ifndef ANTS_SOURCE_DIR
#error "ANTS_SOURCE_DIR compile definition required"
#endif

using ants_test::McpdSession;

namespace {

// A socket path with no listener, so nothing is forwarded to a terminal.
QString deadSocket(const QTemporaryDir &tmp) {
    return tmp.filePath(QStringLiteral("no-terminal.sock"));
}

// Writes <configHome>/ants-terminal/config.json with the flat dotted keys
// Config::load() reads. False on any I/O failure.
bool writeConfig(const QString &configHome, const QJsonObject &keys) {
    const QString dir = configHome + QStringLiteral("/ants-terminal");
    if (!QDir().mkpath(dir)) return false;
    QFile f(dir + QStringLiteral("/config.json"));
    if (!f.open(QIODevice::WriteOnly)) return false;
    const QByteArray body = QJsonDocument(keys).toJson(QJsonDocument::Compact);
    return f.write(body) == body.size();
}

}  // namespace

// ANTS-5356, ANTS-5363 — a spilled reply through the real reply pipeline, whose
// order is the defect in ANTS-5356: `fields` ran before the offload, so asking
// for the handle narrowed the body below the threshold and nothing spilled.
TEST(McpResultOffloadWire, SpilledReplyKeepsItsHandleAndNamesTheRightRows) {
    QTemporaryDir tmp, sock, cfg, data;
    ASSERT_TRUE(tmp.isValid() && sock.isValid() && cfg.isValid() && data.isValid());
    const QString proj = QFileInfo(tmp.path()).canonicalFilePath();
    // 30 long matching lines, so a search reply is too big to send inline.
    // ANTS-7822: a roadmap ids fetch now pages to fit, so it no longer spills.
    QFile notes(proj + QStringLiteral("/notes.txt"));
    ASSERT_TRUE(notes.open(QIODevice::WriteOnly));
    const QByteArray filler(3000, 'x');
    for (int i = 1; i <= 30; ++i)
        notes.write("Spill " + QByteArray::number(i) + " " + filler + "\n");
    notes.close();
    QFile f(proj + QStringLiteral("/ROADMAP.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("# Roadmap\n\n## Work\n\n- 📋 [ANTS-1] **Card 1.**\n");
    f.close();
    ASSERT_TRUE(writeConfig(cfg.path(), QJsonObject{{"claude.mcp_offload_large_results", true}}));

    McpdSession session(QStringLiteral(ANTS_SOURCE_DIR), deadSocket(sock),
        QHash<QString, QString>{{QStringLiteral("XDG_CONFIG_HOME"), cfg.path()},
                                {QStringLiteral("XDG_DATA_HOME"), data.path()},
                                {QStringLiteral("HOME"), cfg.path()}});
    ASSERT_TRUE(session.started());
    const QJsonObject base{{"caller_cwd", proj}, {"query", "Spill"}};

    // ANTS-7979 — the first call also waits for the server to start, which on a
    // loaded machine outlasted call()'s 20 s; the search itself is cut at 5 s.
    const QJsonObject spilled =
        session.call(QStringLiteral("workspace_search"), base, 45000);
    ASSERT_TRUE(spilled.value(QStringLiteral("offloaded")).toBool())
        << "the fixture must spill: " << QJsonDocument(spilled).toJson().toStdString();
    // The hint says where a row page lands, since that is not the source key.
    EXPECT_TRUE(spilled.value(QStringLiteral("hint")).toString().contains(QStringLiteral("`rows`")))
        << spilled.value(QStringLiteral("hint")).toString().toStdString();

    QJsonObject narrowed = base;
    narrowed[QStringLiteral("fields")] = QJsonArray{QStringLiteral("handle")};
    const QJsonObject handleOnly = session.call(QStringLiteral("workspace_search"), narrowed);
    EXPECT_FALSE(handleOnly.contains(QStringLiteral("hint")))
        << QJsonDocument(handleOnly).toJson().toStdString();
    const QJsonObject page = session.call(QStringLiteral("read_spill"), QJsonObject{
        {"caller_cwd", proj},
        {"handle", handleOnly.value(QStringLiteral("handle")).toString()},
        {"row_count", 1}});
    EXPECT_EQ(page.value(QStringLiteral("total_rows")).toInt(), 30)
        << QJsonDocument(page).toJson().toStdString();
    EXPECT_EQ(page.value(QStringLiteral("rows")).toArray().size(), 1);

    // A reply too small to spill still narrows, and reports no handle.
    QJsonObject small{{"caller_cwd", proj}, {"id", "ANTS-1"},
                      {"fields", QJsonArray{QStringLiteral("id"), QStringLiteral("handle")}}};
    const QJsonObject notSpilled = session.call(QStringLiteral("roadmap_query"), small);
    EXPECT_EQ(notSpilled.value(QStringLiteral("id")).toString(), QStringLiteral("ANTS-1"))
        << QJsonDocument(notSpilled).toJson().toStdString();
    EXPECT_FALSE(notSpilled.contains(QStringLiteral("bullets")))
        << QJsonDocument(notSpilled).toJson().toStdString();
}
