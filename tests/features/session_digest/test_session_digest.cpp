#include "sessiondigest.h"
#include "sessionreturnsverb.h"
#include "../../_support/testfiles.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>

namespace {

const QString root = "/work/app";
const QString start = "2026-01-10T00:00:00Z";
const QString end = "2026-01-10T01:00:00Z";
const qint64 now = QDateTime::fromString(end, Qt::ISODate).addSecs(600).toMSecsSinceEpoch();

QByteArray line(QJsonObject entry) {
    return QJsonDocument(entry).toJson(QJsonDocument::Compact) + '\n';
}

QByteArray turn(const QString &type, const QJsonValue &content, QJsonObject extra = {}) {
    extra["type"] = type;
    extra["message"] = QJsonObject{{"content", content}};
    return line(extra);
}

QByteArray call(QString id, QString name, QJsonObject input) {
    return turn("assistant", QJsonArray{QJsonObject{{"type", "tool_use"}, {"id", id},
                                                    {"name", name}, {"input", input}}});
}

QByteArray result(QString id, QString output = {}, bool failed = false, QJsonObject details = {}) {
    return turn("user", QJsonArray{QJsonObject{{"type", "tool_result"}, {"tool_use_id", id},
                                               {"content", output}, {"is_error", failed}}},
                {{"toolUseResult", details}});
}

struct Project {
    QTemporaryDir dir;

    bool write(QString id, QByteArray data, int age = 0) const {
        QFile file(dir.filePath("-work-app/" + id + ".jsonl"));
        return ants_test::writeFile(file.fileName(), data) && file.open(QIODevice::ReadWrite)
            && file.setFileTime(QDateTime::fromMSecsSinceEpoch(now - age * 1000LL),
                                QFileDevice::FileModificationTime);
    }

    QJsonObject run(QJsonObject args = {}) const {
        args["mode"] = "digest";
        return SessionReturns::run({dir.path()}, root, args, now);
    }

    QJsonObject previous() const { return SessionDigest::previous({dir.path()}, root, now); }
};

QJsonObject digest(const QByteArray &data) {
    Project p;
    EXPECT_TRUE(p.write("aaaaaaaa", data));
    return p.run()["digest"].toObject();
}

}  // namespace

TEST(SessionDigest, Messages) {
    const QString prompt(310, 'p'), reply(310, 'r');
    QByteArray data = turn("user", "old", {{"timestamp", start}})
        + turn("user", QJsonArray{QJsonObject{{"type", "text"}, {"text", prompt}}})
        + turn("assistant", "old")
        + turn("assistant", QJsonArray{QJsonObject{{"type", "text"}, {"text", reply}}},
               {{"gitBranch", "topic"}})
        + turn("assistant", "helper", {{"isSidechain", true}})
        + turn("user", "hook", {{"isMeta", true}})
        + turn("user", "summary", {{"isCompactSummary", true}})
        + turn("user", "<system-reminder>hook</system-reminder>")
        + turn("user", "<task-notification>done</task-notification>")
        + turn("user", "<command-name>/compact</command-name>")
        + turn("user", "<local-command-stdout>done</local-command-stdout>")
        + result("other", "tool output") + line({{"type", "system"}, {"timestamp", end}});
    const auto d = digest(data);
    EXPECT_EQ(d["session"].toString(), "aaaaaaaa");
    EXPECT_EQ(d["started"].toString(), start);
    EXPECT_EQ(d["ended"].toString(), end);
    EXPECT_EQ(d["branch"].toString(), "topic");
    EXPECT_EQ(d["last_prompt"].toString(), prompt.left(300));
    EXPECT_EQ(d["last_reply"].toString(), reply.left(300));
    EXPECT_TRUE(d["note"].toString().contains("record"));
}

TEST(SessionDigest, Tasks) {
    QJsonArray todos{QJsonObject{{"content", "done"}, {"status", "completed"}}};
    for (int i = 0; i < 12; ++i)
        todos.append(QJsonObject{{"content", QString(121, 'x')}, {"status", "pending"}});
    QByteArray data = call("a", "TodoWrite", {{"todos", todos}}) + result("a");
    const auto list = digest(data)["todo"].toArray();
    ASSERT_EQ(list.size(), 10);
    EXPECT_EQ(list.first().toString(), QString(120, 'x'));
    data += call("b", "TaskCreate", {{"subject", "remove"}}) + result("b", "Task #2 created")
        + call("c", "TaskCreate", {{"subject", "keep"}}) + result("c", "Task #3 created")
        + call("d", "TaskUpdate", {{"taskId", "2"}, {"status", "completed"}}) + result("d");
    EXPECT_EQ(digest(data)["todo"].toArray(), QJsonArray{"keep"});
    EXPECT_TRUE(digest(data + call("e", "TodoWrite", {{"todos", QJsonArray{}}})
                       + result("e"))["todo"].toArray().isEmpty());
}

TEST(SessionDigest, Edits) {
    QByteArray data;
    for (int i = 0; i < 16; ++i)
        data += call("e", "Write", {{"file_path", root + "/" + QString::number(i)}}) + result("e");
    for (const auto path : {"../escape", "/work/app2/foreign", "1"})
        data += call("x", "Edit", {{"file_path", path}}) + result("x");
    data += call("y", "Edit", {{"file_path", "bad"}}) + result("y", "denied", true)
        + call("z", "Write", {{"file_path", "unfinished"}});
    const auto d = digest(data);
    EXPECT_EQ(d["files_edited_total"].toInt(), 16);
    const auto files = d["files_edited"].toArray();
    ASSERT_EQ(files.size(), 15);
    EXPECT_EQ(files.first().toString(), "1");
    EXPECT_EQ(files.at(1).toString(), "15");
}

TEST(SessionDigest, Failures) {
    QByteArray data;
    for (int i = 0; i < 7; ++i)
        data += call("a", "Bash", {{"command", QString::number(i)}}) + result("a", "failed", true);
    const QString command(205, 'q');
    data += call("b", "Bash", {{"command", "6"}}) + result("b")
        + call("c", "Bash", {{"command", command}}) + result("c", QString(350, 'x'), true)
        + call("d", "Bash", {{"command", "make"}})
        + result("d", "Exit code 7\nfirst\nsecond\nthird\n", true);
    const auto failures = digest(data)["failed_commands"].toArray();
    ASSERT_EQ(failures.size(), 5);
    const auto last = failures.first().toObject();
    EXPECT_EQ(last["command"].toString(), "make");
    EXPECT_EQ(last["exit_code"].toInt(), 7);
    EXPECT_EQ(last["tail"].toString(), "first second third");
    EXPECT_EQ(failures.at(1).toObject()["command"].toString(), command.left(200));
    EXPECT_EQ(failures.at(1).toObject()["tail"].toString(), QString(300, 'x'));
    EXPECT_EQ(failures.at(2).toObject()["command"].toString(), "5");
}

TEST(SessionDigest, CommitsAndIds) {
    QByteArray data = turn("user", "NO-1") + turn("assistant", "NO-2")
        + call("a", "Bash", {{"command", "git commit -m NO-3"}}) + result("a", "failed", true)
        + call("b", "mcp__ants__roadmap_query", {{"id", "A_B2-1"}}) + result("b");
    for (int i = 0; i < 6; ++i) {
        const QString subject = QString("TEST-%1 change").arg(i);
        data += call("c", "Bash", {{"command", "git commit -m '" + subject + "'"}})
            + result("c", "[topic abc1234] " + subject + "\n 1 file changed");
    }
    const auto d = digest(data);
    EXPECT_EQ(d["commits"].toArray().size(), 5);
    EXPECT_EQ(d["commits"].toArray().at(0).toString(), "TEST-5 change");
    EXPECT_EQ(d["ids"].toArray().size(), 7);
    EXPECT_TRUE(d["ids"].toArray().contains("A_B2-1"));
    for (int i = 0; i < 6; ++i)
        data += call("d", "roadmap_log", {{"id", QString("MORE-%1").arg(i)}});
    EXPECT_EQ(digest(data)["ids"].toArray().size(), 10);
}

TEST(SessionDigest, Interrupted) {
    const auto data = call("x", "Read", {{"file_path", "p"}});
    EXPECT_TRUE(digest(data)["interrupted"].toBool());
    EXPECT_FALSE(digest(data + result("x"))["interrupted"].toBool(true));
    EXPECT_FALSE(digest(data + turn("assistant", "later"))["interrupted"].toBool(true));
    EXPECT_TRUE(digest(turn("assistant", "working") +
                       turn("user", "[Request interrupted by user]"))["interrupted"].toBool());
}

TEST(SessionDigest, Redaction) {
    const QString fake = "ghp_" + QString(36, 'z');
    const auto d = digest(turn("user", "hello\x1b " + fake) +
        call("a", "Bash", {{"command", "run " + fake}}) + result("a", "error " + fake, true));
    const auto bytes = line(d);
    EXPECT_FALSE(bytes.contains(fake.toUtf8()));
    EXPECT_FALSE(bytes.contains("\\u001b"));
    EXPECT_EQ(bytes.count("REDACTED"), 3);
}

TEST(SessionDigest, DamageAndWindow) {
    const QByteArray data = turn("user", "before") + "bad\n[]\n"
        + turn("user", QString(5 * 1024 * 1024, 'x'))
        + turn("unknown", "ignore") + turn("assistant", "after") + "{\"type\":";
    const auto d = digest(data);
    EXPECT_EQ(d["last_prompt"].toString(), "before");
    EXPECT_EQ(d["last_reply"].toString(), "after");
    const auto cut = digest(turn("assistant", "outside") + QByteArray(32 * 1024 * 1024, 'x')
                            + "\n" + turn("user", "inside"));
    EXPECT_FALSE(cut.contains("last_reply"));
    EXPECT_EQ(cut["last_prompt"].toString(), "inside");
}

TEST(SessionDigest, ByteBudget) {
    const QString wide(300, QChar(0x754c));
    QJsonArray todos;
    QByteArray data = turn("user", wide) + turn("assistant", wide);
    for (int i = 0; i < 10; ++i) {
        todos.append(QJsonObject{{"content", wide}});
        data += call("e", "Edit", {{"file_path", QString::number(i) + QString(80, 'a')}}) + result("e");
    }
    data += call("t", "TodoWrite", {{"todos", todos}}) + result("t")
        + call("b", "Bash", {{"command", "test"}}) + result("b", wide, true);
    const auto d = digest(data);
    EXPECT_LE(line(d).size() - 1, 2500);
    EXPECT_TRUE(d["trimmed"].toBool());
    EXPECT_EQ(d["last_prompt"].toString(), wide);
    ASSERT_EQ(d["failed_commands"].toArray().size(), 1);
    EXPECT_FALSE(d.contains("last_reply"));
    EXPECT_FALSE(d["failed_commands"].toArray().at(0).toObject().contains("tail"));
    EXPECT_LE(d["todo"].toArray().size(), 5);
    EXPECT_LE(d["files_edited"].toArray().size(), 5);
}

TEST(SessionDigest, Selection) {
    Project p;
    const auto past = turn("user", "previous", {{"timestamp", end}});
    ASSERT_TRUE(p.write("aaaaaaaa", past, 90));
    ASSERT_TRUE(p.write("agent-12345", past, 70));
    ASSERT_TRUE(p.write("bbbbbbbb/subagents/agent-45678", past, 65));
    ASSERT_TRUE(p.write("bbbbbbbb", turn("user", "current", {{"timestamp", end}}), 5));
    const auto previous = p.previous();
    EXPECT_EQ(previous["session"].toString(), "aaaaaaaa");
    EXPECT_EQ(previous["picked_by"].toString(), "newest_idle_60s");
    EXPECT_EQ(p.run()["digest"].toObject()["last_prompt"].toString(), "current");
    EXPECT_TRUE(p.run()["session_inferred"].toBool());
    EXPECT_EQ(p.run({{"session_id", "aaaaaaaa"}})["digest"].toObject()["session"].toString(), "aaaaaaaa");
    EXPECT_EQ(p.run({{"session", "aaaaaaaa"}})["digest"].toObject()["last_prompt"].toString(), "previous");
    EXPECT_EQ(p.run({{"session", "../other"}})["code"].toString(), "bad_args");
    EXPECT_EQ(p.run({{"index", 0}})["code"].toString(), "bad_args");
    ASSERT_TRUE(ants_test::writeFile(p.dir.filePath("-work-app2/cccccccc.jsonl"), past));
    EXPECT_EQ(p.run({{"session", "cccccccc"}})["code"].toString(), "not_found");
    ASSERT_TRUE(p.write("aaaaaaaa", turn("user", "old", {{"timestamp", "2025-12-01T12:00:00Z"}}), 90));
    EXPECT_TRUE(p.previous().isEmpty());
}

TEST(SessionDigest, StructuredResults) {
    const auto data = call("a", "Bash", {{"command", "test"}})
        + result("a", {}, false, {{"exit_code", 9}, {"stderr", "failed"}})
        + call("b", "Bash", {{"command", "git commit -m 'APP-1 work' -m 'Closes APP-2'"}})
        + result("b", {}, false, {{"stdout", "[main abcde23] APP-1 work"}})
        + call("c", "Bash", {{"command", "git status && echo NO-3"}})
        + result("c", "[main abcde23] NO-3 unrelated");
    const auto d = digest(data);
    EXPECT_EQ(d["commits"].toArray(), QJsonArray{"APP-1 work"});
    EXPECT_EQ(d["ids"].toArray(), (QJsonArray{"APP-1", "APP-2"}));
    const auto failures = d["failed_commands"].toArray();
    ASSERT_EQ(failures.size(), 1);
    EXPECT_EQ(failures.at(0).toObject()["exit_code"].toInt(), 9);
    EXPECT_EQ(failures.at(0).toObject()["tail"].toString(), "failed");
}

TEST(SessionDigest, FreshnessAndScope) {
    Project p;
    const auto data = turn("user", "original", {{"timestamp", end}});
    ASSERT_TRUE(p.write("aaaaaaaa", data, 60));
    EXPECT_EQ(p.previous()["last_prompt"].toString(), "original");
    ASSERT_TRUE(p.write("aaaaaaaa", turn("user", "changed", {{"timestamp", end}}), 60));
    EXPECT_EQ(p.previous()["last_prompt"].toString(), "changed");
    ASSERT_TRUE(p.write("aaaaaaaa", turn("user", "updated", {{"timestamp", end}}), 61));
    EXPECT_EQ(p.previous()["last_prompt"].toString(), "updated");
    const QString other = p.dir.filePath("-work-app2/bbbbbbbb.jsonl");
    ASSERT_TRUE(ants_test::writeFile(other, data));
    ASSERT_TRUE(QFile::link(other, p.dir.filePath("-work-app/bbbbbbbb.jsonl")));
    EXPECT_EQ(p.run({{"session", "bbbbbbbb"}})["code"].toString(), "not_found");
    EXPECT_TRUE(SessionDigest::previous({p.dir.path()}, root + "/nested", now).isEmpty());
    EXPECT_TRUE(SessionDigest::previous({p.dir.path()}, root, now + 7LL * 86400000).isEmpty());
}

TEST(SessionDigest, TrimmingOrder) {
    SessionDigest::Facts facts;
    facts.session = "aaaaaaaa";
    facts.prompt = QString(300, 'p');
    facts.reply = QString(300, 'r');
    facts.failures.append(QJsonObject{{"command", "test"}, {"tail", QString(300, QChar(0x754c))}});
    for (int i = 0; i < 10; ++i) {
        facts.todo.append(QString(80, 't'));
        facts.files.append(QString(45, 'f'));
    }
    auto d = facts.json();
    EXPECT_TRUE(d["trimmed"].toBool());
    ASSERT_EQ(d["failed_commands"].toArray().size(), 1);
    EXPECT_FALSE(d["failed_commands"].toArray().at(0).toObject().contains("tail"));
    EXPECT_EQ(d["last_reply"].toString(), facts.reply);
    facts.reply = QString(300, QChar(0x754c));
    d = facts.json();
    EXPECT_FALSE(d.contains("last_reply"));
    EXPECT_EQ(d["todo"].toArray().size(), 10);
    facts.files.fill(QString(120, 'f'));
    d = facts.json();
    EXPECT_EQ(d["todo"].toArray().size(), 5);
    EXPECT_EQ(d["files_edited"].toArray().size(), 10);
}

TEST(SessionDigest, Wiring) {
    const auto source = [](const char *file) {
        return ants_test::slurpFile(std::string(ANTS_SRC_DIR) + "/" + file);
    };
    const auto orient = ants_test::slurpFunctionBody(source("remotecontrol_state.cpp"), "cmdSessionOrient");
    EXPECT_NE(orient.find("SessionDigest::previous("), std::string::npos);
    EXPECT_NE(orient.find("\"last_session\""), std::string::npos);
    const auto handler = ants_test::slurpFunctionBody(source("remotecontrol_session_cost.cpp"), "cmdSessionReturns");
    const auto schema = ants_test::mcpToolDescriptor(ants_test::slurpClaudeIntegration(), "session_returns");
    for (const auto key : {"\"mode\"", "\"session\""}) {
        EXPECT_NE(handler.find(key), std::string::npos) << key;
        EXPECT_NE(schema.find(key), std::string::npos) << key;
    }
}
