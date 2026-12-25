// ANTS-4746 — session_returns. Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include "mcpprojection.h"
#include "sessionreturnsverb.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>

#include <fstream>
#include <sstream>

namespace {

const QString kCwd = QStringLiteral("/work/proj");
const QString kFolder = QStringLiteral("-work-proj");
const QString kSession = QStringLiteral("11111111-aaaa");

QByteArray line(const QJsonObject &o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
}

// A notice as Claude Code writes it; `result` is left out when null.
QString notice(const QString &id, const QString &summary, const QString &result) {
    QString s = QStringLiteral("<task-notification>\n<task-id>%1</task-id>\n"
                               "<status>completed</status>\n<summary>%2</summary>\n")
                    .arg(id, summary);
    if (!result.isNull())
        s += QStringLiteral("<result>") + result + QStringLiteral("</result>\n");
    return s + QStringLiteral("</task-notification>");
}

QByteArray queued(const QString &content, const QString &op = QStringLiteral("enqueue")) {
    return line({{"type", "queue-operation"}, {"operation", op}, {"content", content}});
}

QByteArray attached(const QString &prompt) {
    return line({{"type", "attachment"},
                 {"attachment", QJsonObject{{"type", "queued_command"}, {"prompt", prompt}}}});
}

QByteArray userTurn(const QString &content) {
    return line({{"type", "user"},
                 {"message", QJsonObject{{"role", "user"}, {"content", content}}}});
}

// The Agent call and its result, waited for or launched in the background.
QByteArray messageLine(const char *type, const QJsonObject &block,
                       const QJsonObject &extra = {}) {
    QJsonObject o = extra;
    o["type"] = type;
    o["message"] = QJsonObject{{"content", QJsonArray{block}}};
    return line(o);
}

QByteArray agentCall(const QString &useId, const QString &description) {
    const QJsonObject input{{"description", description}};
    return messageLine("assistant", {{"type", "tool_use"}, {"id", useId},
                                     {"name", "Agent"}, {"input", input}});
}

QByteArray agentResult(const QString &useId, const QString &status, const QString &text) {
    const QJsonArray blocks{QJsonObject{{"type", "text"}, {"text", text}}};
    const QJsonObject result{{"status", status}, {"agentId", "a9"}, {"content", blocks}};
    return messageLine("user",
                       {{"type", "tool_result"}, {"tool_use_id", useId}, {"content", blocks}},
                       {{"toolUseResult", result}});
}

struct Fixture {
    QTemporaryDir dir;
    bool write(const QString &id, const QByteArray &bytes) const {
        const QString path = dir.filePath(kFolder + '/' + id + QStringLiteral(".jsonl"));
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
    }
    QJsonObject run(const QJsonObject &args = {}) const {
        return SessionReturns::run({dir.path()}, kCwd, args,
                                   QDateTime::currentMSecsSinceEpoch());
    }
};

QByteArray sample() {
    const QString first = notice("a1", "Agent \"Lane one\" finished",
                                 "\nFound two bugs.\nif (a &lt; b &amp;&amp; c &gt; d)");
    QByteArray t;
    t += line({{"type", "queue-operation"}, {"operation", "dequeue"}});  // no content
    t += queued(first);
    t += queued(first, "remove");
    t += attached(first);
    t += queued(notice("b1", "Background command \"x\" completed", QString()));
    t += userTurn(notice("a2", "Agent \"Lane two\" finished", "Second report"));
    t += agentCall("u3", "Lane three");
    t += agentResult("u3", "completed", "Third report");
    t += agentCall("u4", "Lane four");
    t += agentResult("u4", "async_launched", "launched");
    t += queued(notice("a1", "Agent \"Lane one\" finished", "Resumed report"));
    return t;
}

}  // namespace

TEST(SessionReturns, Inv1To3ListsEachReturnOnce) {
    Fixture f;
    ASSERT_TRUE(f.write(kSession, sample()));
    const QJsonObject r = f.run();
    ASSERT_TRUE(r.value("ok").toBool()) << r.value("error").toString().toStdString();
    EXPECT_EQ(r.value("count").toInt(), 4);
    const QJsonArray list = r.value("returns").toArray();
    ASSERT_EQ(list.size(), 4);
    const QJsonObject one = list.at(0).toObject();
    EXPECT_EQ(one.value("index").toInt(), 0);
    EXPECT_EQ(one.value("label").toString(), "Agent \"Lane one\" finished");
    EXPECT_EQ(one.value("first_line").toString(), "Found two bugs.");
    EXPECT_GT(one.value("bytes").toInt(), 0);
    EXPECT_EQ(list.at(1).toObject().value("first_line").toString(), "Second report");
    EXPECT_EQ(list.at(2).toObject().value("label").toString(), "Agent \"Lane three\"");
    EXPECT_EQ(list.at(2).toObject().value("first_line").toString(), "Third report");
    EXPECT_EQ(list.at(3).toObject().value("first_line").toString(), "Resumed report");
}

TEST(SessionReturns, Inv4FetchByIndexUnescapes) {
    Fixture f;
    ASSERT_TRUE(f.write(kSession, sample()));
    const QJsonObject r = f.run({{"index", 0}});
    ASSERT_TRUE(r.value("ok").toBool()) << r.value("error").toString().toStdString();
    const QString text = r.value("text").toString();
    EXPECT_EQ(text, "\nFound two bugs.\nif (a < b && c > d)");
    EXPECT_EQ(r.value("bytes").toInt(), text.toUtf8().size());
    EXPECT_FALSE(r.value("truncated").toBool());
}

TEST(SessionReturns, Inv5ByteCapKeepsCharactersWhole) {
    Fixture f;
    const QString body = QString(3, QChar('a')) + QString(3, QChar(0x00E9));  // 9 bytes
    ASSERT_TRUE(f.write(kSession, queued(notice("a1", "s", body))));
    const QJsonObject head = f.run({{"index", 0}, {"max_bytes", 4}});
    EXPECT_EQ(head.value("text").toString(), "aaa");
    EXPECT_TRUE(head.value("truncated").toBool());
    EXPECT_EQ(head.value("next_offset").toInt(), 3);
    const QJsonObject tail = f.run({{"index", 0}, {"offset", 3}});
    EXPECT_EQ(tail.value("text").toString(), QString(3, QChar(0x00E9)));
    EXPECT_FALSE(tail.value("truncated").toBool());
    // A cap smaller than one character still moves on.
    const QJsonObject one = f.run({{"index", 0}, {"offset", 3}, {"max_bytes", 1}});
    EXPECT_EQ(one.value("next_offset").toInt(), 5);
}

TEST(SessionReturns, Inv6PicksTheTranscriptFromTheCwd) {
    Fixture f;
    EXPECT_EQ(f.run().value("code").toString(), "not_found");
    ASSERT_TRUE(f.write("22222222-bbbb", queued(notice("a1", "old", "old report"))));
    QFile old(f.dir.filePath(kFolder + "/22222222-bbbb.jsonl"));
    ASSERT_TRUE(old.open(QIODevice::ReadWrite));
    ASSERT_TRUE(old.setFileTime(QDateTime::currentDateTime().addSecs(-3600),
                                QFileDevice::FileModificationTime));
    old.close();
    ASSERT_TRUE(f.write(kSession, queued(notice("a1", "new", "new report"))));

    const QJsonObject newest = f.run();
    EXPECT_EQ(newest.value("session_id").toString(), kSession);
    EXPECT_TRUE(newest.value("session_inferred").toBool());
    EXPECT_EQ(newest.value("other_active_sessions").toInt(-1), 0);
    const QJsonObject named = f.run({{"session_id", "22222222-bbbb"}, {"index", 0}});
    EXPECT_EQ(named.value("text").toString(), "old report");
    EXPECT_FALSE(named.value("session_inferred").toBool());

    EXPECT_EQ(f.run({{"session_id", "../../etc/passwd"}}).value("code").toString(), "bad_args");
    EXPECT_EQ(f.run({{"session_id", "33333333-cccc"}}).value("code").toString(), "not_found");
    EXPECT_EQ(f.run({{"index", 1}}).value("code").toString(), "bad_args");
    EXPECT_EQ(f.run({{"index", -1}}).value("code").toString(), "bad_args");
}

TEST(SessionReturns, Inv7Registration) {
    std::ifstream in(std::string(ANTS_SRC_DIR) + "/mcptoolregistry.cpp");
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string reg = ss.str();
    const std::string ci = ants_test::slurpClaudeIntegration();
    const std::string entry =
        ants_test::regionBetween(reg, "registerToolProvider(\"session_returns\"", ";");
    EXPECT_NE(entry.find("CallerCwdContract::Required"), std::string::npos);
    EXPECT_NE(ci.find("toolName == QStringLiteral(\"session_returns\"))"), std::string::npos);
    EXPECT_NE(ci.find("t[\"name\"] = \"session_returns\";"), std::string::npos);
    EXPECT_TRUE(mcp::isOffloadEligible(QStringLiteral("session_returns")));
}
