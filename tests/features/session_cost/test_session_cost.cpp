// ANTS-5698 — session_cost. Contract: spec.md beside this file; the test for
// each invariant is named there.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"

#include "sessioncostverb.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>

#include <fstream>
#include <sstream>

namespace {

QByteArray line(const QJsonObject &o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
}

QJsonObject assistant(const QString &id, int in, int read, int write, int out,
                      const QJsonArray &content = {}, bool sidechain = false) {
    return QJsonObject{
        {"type", "assistant"}, {"isSidechain", sidechain},
        {"message", QJsonObject{
            {"id", id}, {"content", content},
            {"usage", QJsonObject{{"input_tokens", in},
                                  {"cache_read_input_tokens", read},
                                  {"cache_creation_input_tokens", write},
                                  {"output_tokens", out}}}}}};
}

QJsonObject toolUse(const QString &id, const QString &name) {
    return QJsonObject{{"type", "tool_use"}, {"id", id}, {"name", name}};
}

QJsonObject toolResult(const QString &useId, const QJsonValue &content) {
    return QJsonObject{
        {"type", "user"},
        {"message", QJsonObject{{"role", "user"},
                                {"content", QJsonArray{QJsonObject{
                                    {"type", "tool_result"},
                                    {"tool_use_id", useId},
                                    {"content", content}}}}}}};
}

using ants_test::writeFile;

}  // namespace

TEST(SessionCost, Inv1RequestsCountedOncePerMessageId) {
    QTemporaryDir dir;
    const QString path = dir.filePath("s.jsonl");
    QByteArray t;
    t += line(assistant("m1", 10, 1000, 500, 20));
    t += line(assistant("m1", 10, 1000, 500, 20));  // second block, same message
    t += line(assistant("m2", 5, 1600, 100, 30));
    t += line(assistant("m3", 2, 1200, 0, 10));
    t += line(assistant("side", 1, 99999, 0, 1, {}, true));  // subagent line
    ASSERT_TRUE(writeFile(path, t));

    const QJsonObject r = SessionCost::analyse(path, 8);
    EXPECT_EQ(r.value("requests").toInt(), 3);
    const QJsonObject c = r.value("context").toObject();
    EXPECT_EQ(c.value("first").toInt(), 1510);
    EXPECT_EQ(c.value("current").toInt(), 1202);
    EXPECT_EQ(c.value("peak").toInt(), 1705);
    const QJsonObject s = r.value("totals").toObject();
    EXPECT_EQ(s.value("input").toInt(), 17);
    EXPECT_EQ(s.value("cache_read").toInt(), 3800);
    EXPECT_EQ(s.value("cache_write").toInt(), 600);
    EXPECT_EQ(s.value("output").toInt(), 60);
}

TEST(SessionCost, Inv2LargestItemsNameTheTool) {
    QTemporaryDir dir;
    const QString path = dir.filePath("s.jsonl");
    QByteArray t;
    t += line(assistant("m1", 1, 100, 0, 1,
                        QJsonArray{toolUse("u1", "Read"), toolUse("u2", "Bash")}));
    t += line(toolResult("u1", QString(5000, 'x')));
    t += line(toolResult("u2", QJsonArray{
        QJsonObject{{"type", "text"}, {"text", QString(300, 'y')}},
        QJsonObject{{"type", "image"},
                    {"source", QJsonObject{{"type", "base64"},
                                           {"data", QString(90000, 'A')}}}}}));
    t += line(QJsonObject{{"type", "user"}, {"isMeta", true},
                          {"message", QJsonObject{{"role", "user"},
                                                  {"content", QString(2000, 'z')}}}});
    t += line(assistant("m2", 1, 9000, 0, 1));
    ASSERT_TRUE(writeFile(path, t));

    const QJsonObject r = SessionCost::analyse(path, 8);
    EXPECT_EQ(r.value("images").toInt(), 1);
    const QJsonArray items = r.value("largest_items").toArray();
    ASSERT_EQ(items.size(), 3);
    const QJsonObject first = items.at(0).toObject();
    EXPECT_EQ(first.value("kind").toString(), "tool_result");
    EXPECT_EQ(first.value("tool").toString(), "Read");
    EXPECT_EQ(first.value("bytes").toInt(), 5000);
    EXPECT_EQ(first.value("request").toInt(), 2);
    EXPECT_EQ(items.at(1).toObject().value("kind").toString(), "meta_text");
    const QJsonObject bash = items.at(2).toObject();
    EXPECT_EQ(bash.value("tool").toString(), "Bash");
    EXPECT_EQ(bash.value("bytes").toInt(), 300) << "an image is never sized by its base64";

    const QJsonObject capped = SessionCost::analyse(path, 1);
    EXPECT_EQ(capped.value("largest_items").toArray().size(), 1);
}

TEST(SessionCost, Inv3StartupFromRequestShape) {
    QTemporaryDir dir;
    const QString path = dir.filePath("s.jsonl");
    const QJsonObject big{{"name", "Big"}, {"description", QString(900, 'd')}};
    const QJsonObject small{{"name", "Small"}, {"description", "s"}};
    QByteArray t;
    t += line(QJsonObject{
        {"type", "api-request-shape"},
        {"shape", QJsonObject{
            {"system", QJsonArray{QJsonObject{{"type", "text"}, {"text", QString(400, 's')}},
                                  QJsonObject{{"type", "text"}, {"text", QString(100, 's')}}}},
            {"tools", QJsonArray{small, big}}}}});
    t += line(assistant("m1", 1, 100, 0, 1));
    ASSERT_TRUE(writeFile(path, t));

    const QJsonObject s = SessionCost::analyse(path, 8).value("startup").toObject();
    EXPECT_EQ(s.value("system_bytes").toInt(), 500);
    EXPECT_EQ(s.value("tool_count").toInt(), 2);
    const QJsonArray tools = s.value("largest_tools").toArray();
    ASSERT_EQ(tools.size(), 2);
    EXPECT_EQ(tools.at(0).toObject().value("name").toString(), "Big");
    EXPECT_EQ(s.value("tool_bytes").toInt(),
              tools.at(0).toObject().value("bytes").toInt()
                  + tools.at(1).toObject().value("bytes").toInt());

    const QString bare = dir.filePath("bare.jsonl");
    ASSERT_TRUE(writeFile(bare, line(assistant("m1", 1, 100, 0, 1))));
    const QJsonObject r = SessionCost::analyse(bare, 8);
    EXPECT_TRUE(r.value("ok").toBool());
    EXPECT_TRUE(r.contains("startup"));
    EXPECT_TRUE(r.value("startup").isNull());
}

TEST(SessionCost, Inv4Refusals) {
    QTemporaryDir dir;
    const QStringList projects{dir.path()};
    const QString cwd = QStringLiteral("/mnt/Some_Project");
    ASSERT_TRUE(writeFile(dir.filePath(SessionCost::folderNameFor(cwd) + "/abcdef12.jsonl"),
                          line(assistant("m1", 1, 1, 1, 1))));
    EXPECT_EQ(SessionCost::folderNameFor(cwd), "-mnt-Some-Project");

    const auto code = [&](const QString &c, const QJsonObject &args) {
        return SessionCost::run(projects, c, args, 0).value("code").toString();
    };
    EXPECT_EQ(code(cwd, {{"session_id", "../../etc"}}), "bad_args");
    EXPECT_EQ(code(cwd, {{"session_id", "ffffffff"}}), "not_found");
    EXPECT_EQ(code(QStringLiteral("/nowhere/at/all"), {}), "not_found");
    EXPECT_TRUE(SessionCost::run(projects, cwd, {{"session_id", "abcdef12"}}, 0)
                    .value("ok").toBool());
    EXPECT_TRUE(SessionCost::run(projects, cwd + "/sub/dir", {}, 0)
                    .value("ok").toBool()) << "an ancestor's folder is found";
}

TEST(SessionCost, Inv5NewestWhenUnnamed) {
    QTemporaryDir dir;
    const QString cwd = QStringLiteral("/p");
    const QString folder = dir.filePath(SessionCost::folderNameFor(cwd));
    ASSERT_TRUE(writeFile(folder + "/olderaaa.jsonl", line(assistant("m1", 1, 1, 1, 1))));
    ASSERT_TRUE(writeFile(folder + "/newerbbb.jsonl", line(assistant("m1", 1, 1, 1, 1))));
    QFile older(folder + "/olderaaa.jsonl");
    ASSERT_TRUE(older.open(QIODevice::ReadWrite));
    const QDateTime now = QDateTime::currentDateTime();
    ASSERT_TRUE(older.setFileTime(now.addSecs(-3600), QFileDevice::FileModificationTime));
    older.close();

    const QJsonObject r =
        SessionCost::run({dir.path()}, cwd, {}, now.toMSecsSinceEpoch());
    EXPECT_EQ(r.value("session_id").toString(), "newerbbb");
    EXPECT_TRUE(r.value("session_inferred").toBool());
    EXPECT_EQ(r.value("other_active_sessions").toInt(), 0);
}

namespace {

// A session transcript and one helper agent's, with set mtimes.
struct HelperFixture {
    QTemporaryDir dir;
    QString cwd = QStringLiteral("/p");
    QString folder = dir.filePath(SessionCost::folderNameFor(cwd));
    QString session = folder + "/main1234.jsonl";
    QString helper = folder + "/main1234/subagents/agent-a7487c40babb.jsonl";
    QDateTime now = QDateTime::currentDateTime();

    bool write(qint64 sessionAgeSecs, qint64 helperAgeSecs) {
        QByteArray h;  // a helper's own lines all carry isSidechain
        h += line(assistant("h1", 1, 100, 0, 1, {}, true));
        h += line(assistant("h2", 1, 300, 0, 1, {}, true));
        return writeFile(session, line(assistant("m1", 1, 1, 1, 1)))
            && writeFile(helper, h)
            && age(session, sessionAgeSecs) && age(helper, helperAgeSecs);
    }
    bool age(const QString &path, qint64 secs) {
        QFile f(path);
        return f.open(QIODevice::ReadWrite)
            && f.setFileTime(now.addSecs(-secs), QFileDevice::FileModificationTime);
    }
    QJsonObject run(const QString &id) {
        const QJsonObject args = id.isEmpty() ? QJsonObject{}
                                              : QJsonObject{{"session_id", id}};
        return SessionCost::run({dir.path()}, cwd, args, now.toMSecsSinceEpoch());
    }
};

}  // namespace

// INV-7
TEST(SessionCost, Inv7HelperTranscriptCountsItsOwnLines) {
    HelperFixture f;
    ASSERT_TRUE(f.write(60, 60));
    const QJsonObject r = SessionCost::analyse(f.helper, 8);
    EXPECT_EQ(r.value("requests").toInt(), 2);
    EXPECT_EQ(r.value("context").toObject().value("peak").toInt(), 301);
}

// INV-8
TEST(SessionCost, Inv8AgentIdReadsTheHelper) {
    HelperFixture f;
    ASSERT_TRUE(f.write(60, 60));
    const QJsonObject r = f.run("agent-a7487c40babb");
    ASSERT_TRUE(r.value("ok").toBool()) << r.value("error").toString().toStdString();
    EXPECT_EQ(r.value("session_id").toString(), "agent-a7487c40babb");
    EXPECT_EQ(r.value("parent_session_id").toString(), "main1234");
    EXPECT_EQ(r.value("requests").toInt(), 2);
    EXPECT_FALSE(r.value("session_inferred").toBool());
    EXPECT_EQ(f.run("agent-ffffffffffff").value("code").toString(), "not_found");
}

// INV-9
TEST(SessionCost, Inv9SelfIsTheNewestSessionOrHelper) {
    HelperFixture f;
    ASSERT_TRUE(f.write(120, 5));
    QJsonObject r = f.run("self");
    EXPECT_EQ(r.value("session_id").toString(), "agent-a7487c40babb");
    EXPECT_TRUE(r.value("session_inferred").toBool());
    EXPECT_EQ(r.value("other_active_sessions").toInt(), 1);
    EXPECT_EQ(f.run(QString()).value("session_id").toString(), "main1234")
        << "with no id, helpers are never read";

    ASSERT_TRUE(f.age(f.session, 1));
    r = f.run("self");
    EXPECT_EQ(r.value("session_id").toString(), "main1234");
}

// INV-16
TEST(SessionCost, Inv16IncludeAgentsSumsHelpers) {
    HelperFixture f;
    ASSERT_TRUE(f.write(60, 60));
    const auto runWith = [&f](const QJsonObject &args) {
        return SessionCost::run({f.dir.path()}, f.cwd, args, f.now.toMSecsSinceEpoch());
    };
    const QJsonObject r = runWith({{"session_id", "main1234"}, {"include_agents", true}});
    ASSERT_TRUE(r.value("ok").toBool()) << r.value("error").toString().toStdString();
    const QJsonObject agents = r.value("agents").toObject();
    EXPECT_EQ(agents.value("count").toInt(), 1);
    EXPECT_EQ(agents.value("requests").toInt(), 2);
    EXPECT_EQ(agents.value("totals").toObject().value("cache_read").toInt(), 400);
    EXPECT_TRUE(agents.contains("rent_total"));
    EXPECT_FALSE(runWith({{"session_id", "main1234"}}).contains("agents"));
    EXPECT_FALSE(runWith({{"session_id", "agent-a7487c40babb"}, {"include_agents", true}})
                     .contains("agents")) << "a helper has no helpers of its own";
}

// INV-20
TEST(SessionCost, Inv20IncludeDescendantsFollowsTheParentChain) {
    HelperFixture f;
    ASSERT_TRUE(f.write(60, 60));
    const QString folder = QFileInfo(f.helper).path();
    // a7487c40babb started lane1; lane1 started lane2; other is the session's own.
    const auto helper = [&](const char *id, const char *parent, int requests) {
        QByteArray t;
        for (int i = 0; i < requests; ++i)
            t += line(assistant(QStringLiteral("%1-%2").arg(QLatin1String(id)).arg(i), 1, 10, 0, 1, {}, true));
        QJsonObject meta{{"description", QStringLiteral("does %1").arg(QLatin1String(id))}};
        if (*parent) meta["parentAgentId"] = QLatin1String(parent);
        const QString base = folder + "/agent-" + QLatin1String(id);
        return writeFile(base + ".jsonl", t) && writeFile(base + ".meta.json", line(meta));
    };
    ASSERT_TRUE(helper("lane1aaa", "a7487c40babb", 1));
    ASSERT_TRUE(helper("lane2aaa", "lane1aaa", 3));
    ASSERT_TRUE(helper("otheraaa", "", 5));
    const auto run = [&f](const QString &id, int top) {
        return SessionCost::run({f.dir.path()}, f.cwd,
                                {{"session_id", id}, {"include_descendants", true}, {"top", top}},
                                f.now.toMSecsSinceEpoch());
    };
    const auto ids = [](const QJsonObject &d) {
        std::string out;
        for (const QJsonValue v : d.value("helpers").toArray())
            out += v.toObject().value("id").toString().toStdString() + " ";
        return out;
    };

    const QJsonObject r = run("agent-a7487c40babb", 8);
    ASSERT_TRUE(r.value("ok").toBool()) << r.value("error").toString().toStdString();
    EXPECT_EQ(r.value("requests").toInt(), 2) << "its own numbers stay its own";
    const QJsonObject d = r.value("descendants").toObject();
    EXPECT_EQ(d.value("count").toInt(), 2);
    EXPECT_EQ(d.value("requests").toInt(), 4);
    EXPECT_EQ(d.value("totals").toObject().value("cache_read").toInt(), 40);
    EXPECT_EQ(ids(d), "agent-lane2aaa agent-lane1aaa ") << "most requests first";
    const QJsonObject first = d.value("helpers").toArray().at(0).toObject();
    EXPECT_EQ(first.value("description").toString(), "does lane2aaa");
    EXPECT_EQ(first.value("requests").toInt(), 3);
    EXPECT_EQ(first.value("totals").toObject().value("cache_read").toInt(), 30);

    const QJsonObject all = run("main1234", 1).value("descendants").toObject();
    EXPECT_EQ(all.value("count").toInt(), 4) << "every helper of a session is its own";
    EXPECT_EQ(ids(all), "agent-otheraaa ") << "top caps the list, not the sums";
    EXPECT_EQ(all.value("requests").toInt(), 11);
    EXPECT_EQ(run("agent-lane2aaa", 8).value("descendants").toObject().value("count").toInt(), 0);
    EXPECT_FALSE(f.run("agent-a7487c40babb").contains("descendants"));
}

// ANTS-6697 — rent by tool, server and hook.
namespace {

QJsonObject toolDef(const QString &name, int descBytes) {
    return QJsonObject{{"name", name}, {"description", QString(descBytes, 'd')}};
}
qint64 defBytes(const QJsonObject &def) {
    return QJsonDocument(def).toJson(QJsonDocument::Compact).size();
}
QJsonObject shapeLine(const QJsonArray &tools) {
    return QJsonObject{{"type", "api-request-shape"},
                       {"shape", QJsonObject{{"system", QJsonArray{}}, {"tools", tools}}}};
}
QJsonObject attachment(const QJsonObject &a, int renderedBytes) {
    return QJsonObject{
        {"type", "attachment"}, {"attachment", a}, {"renderedRole", "system"},
        {"rendered", QJsonArray{QJsonObject{{"content", QString(renderedBytes, 'h')}}}}};
}
QJsonObject findRow(const QJsonArray &rows, const QString &key, const QString &value) {
    for (const auto &v : rows)
        if (v.toObject().value(key).toString() == value) return v.toObject();
    return {};
}

// Five requests; the fourth's context (400) is under half the third's
// (1300), so requests 1-3 and 4-5 are two segments.
struct RentFixture {
    QTemporaryDir dir;
    QString path = dir.filePath("s.jsonl");
    QJsonObject a = toolDef("mcp__ants__a", 100);
    QJsonObject read = toolDef("Read", 50);
    QJsonObject b = toolDef("mcp__ants__b", 70);

    bool write() {
        QByteArray t;
        t += line(shapeLine(QJsonArray{a, read}));
        t += line(attachment(QJsonObject{{"type", "hook_additional_context"},
                                         {"hookName", "SessionStart"}}, 200));
        t += line(attachment(QJsonObject{{"type", "deferred_tools_delta"},
                                         {"addedNames", QJsonArray{"mcp__ants__b", "Cron"}}},
                             40));
        t += line(assistant("m1", 0, 1000, 0, 1,
                            QJsonArray{toolUse("u1", "mcp__ants__a"), toolUse("u2", "Read")}));
        t += line(toolResult("u1", QString(300, 'x')));
        t += line(toolResult("u2", QString(100, 'x')));
        t += line(shapeLine(QJsonArray{a, read, b}));
        t += line(assistant("m2", 0, 1200, 0, 1, QJsonArray{toolUse("u3", "mcp__ants__a")}));
        t += line(toolResult("u3", QString(50, 'x')));
        t += line(assistant("m3", 0, 1300, 0, 1));
        t += line(assistant("m4", 0, 400, 0, 1));
        t += line(assistant("m5", 0, 500, 0, 1));
        return writeFile(path, t);
    }
};

}  // namespace

// INV-10
TEST(SessionCost, Inv10RentStopsAtACompaction) {
    RentFixture f;
    ASSERT_TRUE(f.write());
    const QJsonObject r = SessionCost::analyse(f.path, 8);
    EXPECT_EQ(r.value("compactions").toInt(), 1);
    // The hook text arrives before request 1 and is held for requests 1-3.
    EXPECT_EQ(r.value("hooks").toObject().value("rent_bytes").toInt(), 200 * 3);
    // u3 arrives before request 3, the segment's last.
    const QJsonObject a = findRow(r.value("tools").toArray(), "name", "mcp__ants__a");
    EXPECT_EQ(a.value("rent_bytes").toInt(), 300 * 2 + 50 * 1);
}

// INV-11 to INV-14
TEST(SessionCost, Inv11ToolsAndServers) {
    RentFixture f;
    ASSERT_TRUE(f.write());
    const QJsonObject r = SessionCost::analyse(f.path, 8);

    const QJsonArray tools = r.value("tools").toArray();
    EXPECT_EQ(tools.size(), 2);
    const QJsonObject a = tools.at(0).toObject();  // largest rent first
    EXPECT_EQ(a.value("name").toString(), "mcp__ants__a");
    EXPECT_EQ(a.value("server").toString(), "ants");
    EXPECT_EQ(a.value("calls").toInt(), 2);
    EXPECT_EQ(a.value("result_bytes").toInt(), 350);
    const QJsonObject rd = tools.at(1).toObject();
    EXPECT_EQ(rd.value("server").toString(), "builtin");
    EXPECT_EQ(rd.value("rent_bytes").toInt(), 100 * 2);
    EXPECT_EQ(SessionCost::analyse(f.path, 1).value("tools").toArray().size(), 1);

    const QJsonObject su = r.value("startup").toObject();
    const QJsonObject suAnts = findRow(su.value("servers").toArray(), "server", "ants");
    EXPECT_EQ(suAnts.value("tool_count").toInt(), 1);
    EXPECT_EQ(suAnts.value("bytes").toInt(), defBytes(f.a));
    const QJsonArray later = su.value("loaded_later").toArray();
    EXPECT_EQ(later.size(), 1);
    EXPECT_EQ(later.at(0).toObject().value("server").toString(), "ants");
    EXPECT_EQ(later.at(0).toObject().value("tool_count").toInt(), 1);
    EXPECT_EQ(later.at(0).toObject().value("bytes").toInt(), defBytes(f.b));

    const QJsonObject hooks = r.value("hooks").toObject();
    EXPECT_EQ(hooks.value("count").toInt(), 1);
    EXPECT_EQ(hooks.value("bytes").toInt(), 200);
    EXPECT_EQ(findRow(hooks.value("by_hook").toArray(), "hook", "SessionStart")
                  .value("rent_bytes").toInt(), 600);
    const QJsonObject dt = r.value("deferred_tools").toObject();
    EXPECT_EQ(dt.value("count").toInt(), 1);
    EXPECT_EQ(dt.value("bytes").toInt(), 40);
    EXPECT_EQ(dt.value("rent_bytes").toInt(), 40 * 3);

    // Request 1 carries the first shape; requests 2-5 the second.
    const qint64 antsDefs = defBytes(f.a) * 5 + defBytes(f.b) * 4;
    const qint64 builtinDefs = defBytes(f.read) * 5;
    const QJsonObject ants = findRow(r.value("servers").toArray(), "server", "ants");
    EXPECT_EQ(ants.value("calls").toInt(), 2);
    EXPECT_EQ(ants.value("result_bytes").toInt(), 350);
    EXPECT_EQ(ants.value("result_rent_bytes").toInt(), 650);
    EXPECT_EQ(ants.value("definition_rent_bytes").toInt(), antsDefs);
    EXPECT_EQ(ants.value("deferred_name_rent_bytes").toInt(), 13 * 3);  // "mcp__ants__b\n"
    EXPECT_EQ(ants.value("rent_bytes").toInt(), 650 + antsDefs + 39);
    const QJsonObject builtin = findRow(r.value("servers").toArray(), "server", "builtin");
    EXPECT_EQ(builtin.value("deferred_name_rent_bytes").toInt(), 5 * 3);  // "Cron\n"

    const QJsonObject rent = r.value("rent").toObject();
    EXPECT_EQ(rent.value("results").toInt(), 850);
    EXPECT_EQ(rent.value("definitions").toInt(), antsDefs + builtinDefs);
    EXPECT_EQ(rent.value("hooks").toInt(), 600);
    EXPECT_EQ(rent.value("deferred_tools").toInt(), 120);
    EXPECT_EQ(rent.value("total").toInt(), 850 + antsDefs + builtinDefs + 600 + 120);
}

// INV-13 — hook_success is hook text too, and a line with no rendered text is
// skipped.
TEST(SessionCost, Inv13HookSuccessAndUnrenderedLines) {
    QTemporaryDir dir;
    const QString path = dir.filePath("s.jsonl");
    const auto unrendered = [](const char *type) {
        return QJsonObject{{"type", "attachment"},
                           {"attachment", QJsonObject{{"type", type}, {"hookName", "Stop"}}},
                           {"renderedRole", "system"}, {"rendered", QJsonArray{}}};
    };
    QByteArray t;
    t += line(attachment(QJsonObject{{"type", "hook_success"}, {"hookName", "Stop"}}, 30));
    t += line(unrendered("hook_additional_context"));
    t += line(unrendered("deferred_tools_delta"));
    t += line(assistant("m1", 0, 1000, 0, 1));
    ASSERT_TRUE(writeFile(path, t));
    const QJsonObject r = SessionCost::analyse(path, 8);
    EXPECT_EQ(r.value("hooks").toObject().value("count").toInt(), 1);
    EXPECT_EQ(r.value("hooks").toObject().value("bytes").toInt(), 30);
    EXPECT_EQ(r.value("deferred_tools").toObject().value("count").toInt(), 0);
}

// INV-15
TEST(SessionCost, Inv15NoShapeSaysWhy) {
    QTemporaryDir dir;
    const QString bare = dir.filePath("bare.jsonl");
    ASSERT_TRUE(writeFile(bare, line(assistant("m1", 1, 100, 0, 1))));
    const QJsonObject r = SessionCost::analyse(bare, 8);
    EXPECT_TRUE(r.value("startup").isNull());
    EXPECT_EQ(r.value("rent").toObject().value("definitions").toInt(), 0);
    const QJsonArray notices = r.value("notices").toArray();
    ASSERT_EQ(notices.size(), 1);
    EXPECT_TRUE(notices.at(0).toString().contains("api-request-shape"));

    RentFixture f;
    ASSERT_TRUE(f.write());
    EXPECT_FALSE(SessionCost::analyse(f.path, 8).contains("notices"));
}

TEST(SessionCost, Inv6Registration) {
    const auto slurp = [](const char *rel) {
        return ants_test::slurpFile(std::string(ANTS_SRC_DIR) + rel);
    };
    const std::string reg = slurp("/mcptoolregistry.cpp");
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(reg.empty());
    ASSERT_FALSE(ci.empty());
    const auto at = reg.find("registerToolProvider(\"session_cost\"");
    ASSERT_NE(at, std::string::npos);
    // The registration statement, up to its terminating `;`.
    const std::string entry =
        ants_test::regionBetween(reg, "registerToolProvider(\"session_cost\"", ";");
    ASSERT_FALSE(entry.empty());
    EXPECT_NE(entry.find("CallerCwdContract::Required"), std::string::npos);
    // registerProjectScopedVerbs registers the plain forwards through
    // registerRcForwards(); the last definition of that name is its body.
    EXPECT_NE(ants_test::slurpFunctionBody(reg, "void registerProjectScopedVerbs(")
                  .find("registerRcForwards(sink, rc);"),
              std::string::npos);
    const auto forwards = reg.rfind("void registerRcForwards(");
    ASSERT_NE(forwards, std::string::npos);
    EXPECT_NE(ants_test::slurpFunctionBody(reg.substr(forwards), "void registerRcForwards(")
                  .find("registerToolProvider(\"session_cost\""),
              std::string::npos);
    EXPECT_NE(ci.find("toolName == QStringLiteral(\"session_cost\"))"), std::string::npos);
    const auto schema = ci.find("t[\"name\"] = \"session_cost\";");
    ASSERT_NE(schema, std::string::npos);
    const auto end = ci.find("tools.append(t);", schema);
    ASSERT_NE(end, std::string::npos);
}

// ANTS-6826 — an estimated dollar cost, from the price file.
namespace {

// An assistant line with a model and the usage fields the harness writes.
QJsonObject priced(const QString &id, const QString &model, int in, int read,
                   int write1h, int write5m, int out, const QJsonObject &extra = {}) {
    QJsonObject usage{{"input_tokens", in},
                      {"cache_read_input_tokens", read},
                      {"cache_creation_input_tokens", write1h + write5m},
                      {"cache_creation", QJsonObject{{"ephemeral_1h_input_tokens", write1h},
                                                     {"ephemeral_5m_input_tokens", write5m}}},
                      {"output_tokens", out}};
    for (auto it = extra.constBegin(); it != extra.constEnd(); ++it)
        usage[it.key()] = it.value();
    return QJsonObject{{"type", "assistant"},
                       {"message", QJsonObject{{"id", id}, {"model", model},
                                               {"content", QJsonArray{}},
                                               {"usage", usage}}}};
}

// m-a: flat prices. m-t: dearer once a request's prompt is over 1000 tokens.
// "us" doubles every price.
const char *kPriceFile = R"({
  "read": "2026-11-18",
  "inference_geo": {"global": 1, "us": 2},
  "models": {
    "m-a": {"input": 1, "cache_write_5m": 2, "cache_write_1h": 3, "cache_read": 0.5,
            "output": 10},
    "m-t": {"input": 1, "cache_write_5m": 1, "cache_write_1h": 1, "cache_read": 1,
            "output": 1, "over_prompt_tokens": 1000,
            "over": {"input": 2, "cache_write_5m": 2, "cache_write_1h": 2,
                     "cache_read": 2, "output": 2}}
  }
})";

SessionCost::Prices testPrices(const QTemporaryDir &dir) {
    const QString path = dir.filePath("prices.json");
    if (!writeFile(path, kPriceFile))
        return {};
    return SessionCost::loadPrices(path);
}

}  // namespace

// INV-17
TEST(SessionCost, Inv17CostFromThePriceFile) {
    QTemporaryDir dir;
    const SessionCost::Prices prices = testPrices(dir);
    ASSERT_TRUE(prices.error.isEmpty()) << prices.error.toStdString();

    QByteArray t;
    // $1 input + $6 one-hour writes + $1 output.
    t += line(priced("r1", "m-a", 1000000, 0, 2000000, 0, 100000));
    // A line without the cache_creation split: every write is five-minute.
    // $1 cache read + $2 writes.
    QJsonObject r2 = priced("r2", "m-a", 0, 2000000, 0, 0, 0);
    QJsonObject u2 = r2["message"].toObject()["usage"].toObject();
    u2.remove("cache_creation");
    u2["cache_creation_input_tokens"] = 1000000;
    QJsonObject m2 = r2["message"].toObject();
    m2["usage"] = u2;
    r2["message"] = m2;
    t += line(r2);
    t += line(priced("r3", "m-t", 500, 0, 0, 0, 0));    // under the tier: $0.0005
    t += line(priced("r4", "m-t", 1500, 500, 0, 0, 0));  // a 2000-token prompt: $0.004
    t += line(priced("r5", "<synthetic>", 0, 0, 0, 0, 0));  // no tokens, no price needed
    t += line(priced("r6", "m-a", 1000000, 0, 0, 0, 0,
                     {{"inference_geo", "us"}, {"speed", "standard"}}));  // $2
    const QString path = dir.filePath("s.jsonl");
    ASSERT_TRUE(writeFile(path, t));

    const QJsonObject r = SessionCost::analyse(path, 8, prices);
    ASSERT_TRUE(r.value("cost_usd").isDouble()) << QJsonDocument(r).toJson().toStdString();
    EXPECT_NEAR(r.value("cost_usd").toDouble(), 8 + 3 + 0.0005 + 0.004 + 2, 1e-9);
    const QJsonObject cost = r.value("cost").toObject();
    EXPECT_TRUE(cost.value("estimate").toBool());
    EXPECT_EQ(cost.value("prices_read").toString(), "2026-11-18");
    EXPECT_EQ(cost.value("prices_file").toString(), dir.filePath("prices.json"));
    EXPECT_TRUE(cost.value("unpriced").toArray().isEmpty());
}

// INV-18
TEST(SessionCost, Inv18UnpricedRequestsGiveNullAndAreNamed) {
    QTemporaryDir dir;
    const SessionCost::Prices prices = testPrices(dir);
    QByteArray t;
    t += line(priced("r1", "m-a", 10, 0, 0, 0, 0));
    t += line(priced("r2", "m-unknown", 10, 0, 0, 0, 0));
    t += line(priced("r3", "m-unknown", 10, 0, 0, 0, 0));
    t += line(priced("r4", "m-a", 10, 0, 0, 0, 0, {{"speed", "fast"}}));
    t += line(priced("r5", "m-a", 10, 0, 0, 0, 0, {{"inference_geo", "eu"}}));
    const QString path = dir.filePath("s.jsonl");
    ASSERT_TRUE(writeFile(path, t));

    const QJsonObject r = SessionCost::analyse(path, 8, prices);
    EXPECT_TRUE(r.value("cost_usd").isNull());
    const QJsonArray unpriced = r.value("cost").toObject().value("unpriced").toArray();
    EXPECT_EQ(unpriced, (QJsonArray{"m-a (inference_geo eu)", "m-a (speed fast)", "m-unknown"}))
        << "each named once, sorted";

    // No price file, or a broken one: null, and the reason names the file.
    const QJsonObject none = SessionCost::analyse(path, 8);
    EXPECT_TRUE(none.value("cost_usd").isNull());
    EXPECT_FALSE(none.value("cost").toObject().value("reason").toString().isEmpty());
    const QString broken = dir.filePath("broken.json");
    ASSERT_TRUE(writeFile(broken, "{ not json"));
    const SessionCost::Prices bad = SessionCost::loadPrices(broken);
    EXPECT_TRUE(bad.error.contains(broken)) << bad.error.toStdString();
    EXPECT_TRUE(SessionCost::loadPrices(dir.filePath("absent.json")).error.contains("absent.json"));
    EXPECT_TRUE(SessionCost::analyse(path, 8, bad).value("cost").toObject()
                    .value("reason").toString().contains(broken));
}

// INV-19
TEST(SessionCost, Inv19IncludeAgentsSumsTheirCost) {
    QTemporaryDir dir;
    const SessionCost::Prices prices = testPrices(dir);
    const QString cwd = QStringLiteral("/p");
    const QString folder = dir.filePath(SessionCost::folderNameFor(cwd));
    ASSERT_TRUE(writeFile(folder + "/main1234.jsonl",
                          line(priced("m1", "m-a", 1000000, 0, 0, 0, 0))));
    QJsonObject h = priced("h1", "m-a", 2000000, 0, 0, 0, 0);
    h["isSidechain"] = true;
    ASSERT_TRUE(writeFile(folder + "/main1234/subagents/agent-a7487c40babb.jsonl", line(h)));

    const QJsonObject r = SessionCost::run({dir.path()}, cwd,
                                           {{"session_id", "main1234"}, {"include_agents", true}},
                                           0, prices);
    EXPECT_NEAR(r.value("cost_usd").toDouble(), 1, 1e-9);
    EXPECT_NEAR(r.value("agents").toObject().value("cost_usd").toDouble(), 2, 1e-9);

    // One helper with an unpriced model: no sum, and the model is named.
    QJsonObject u = priced("u1", "m-unknown", 10, 0, 0, 0, 0);
    u["isSidechain"] = true;
    ASSERT_TRUE(writeFile(folder + "/main1234/subagents/agent-b7487c40babb.jsonl", line(u)));
    const QJsonObject agents =
        SessionCost::run({dir.path()}, cwd,
                         {{"session_id", "main1234"}, {"include_agents", true}}, 0, prices)
            .value("agents").toObject();
    EXPECT_TRUE(agents.value("cost_usd").isNull());
    EXPECT_EQ(agents.value("unpriced").toArray(), (QJsonArray{"m-unknown"}));
}

// INV-17 — the shipped price file loads and prices the models this machine runs.
TEST(SessionCost, Inv17ShippedPriceFileLoads) {
    const SessionCost::Prices p = SessionCost::loadPrices(
        QStringLiteral(ANTS_SRC_DIR "/../share/ants-terminal/model-prices.json"));
    ASSERT_TRUE(p.error.isEmpty()) << p.error.toStdString();
    for (const char *m : {"claude-fable-5-2", "claude-opus-5-6", "claude-opus-5-5",
                          "claude-sonnet-5-6", "claude-sonnet-5-5", "claude-haiku-5-5"})
        EXPECT_TRUE(p.models.contains(QLatin1String(m))) << m;
}

// ANTS-7435 (F352) — turning a session id into a transcript path is written
// once; session_cost and run_trace both call it.
TEST(SessionCost, Ants7435TranscriptPathHasOneHome) {
    const std::string cost = ants_test::slurpFile(std::string(ANTS_SRC_DIR) + "/sessioncostverb.cpp");
    const std::string trace = ants_test::slurpFile(std::string(ANTS_SRC_DIR) + "/runtraceverb.cpp");
    ASSERT_FALSE(cost.empty());
    ASSERT_FALSE(trace.empty());
    // The id pattern and the subagents folder walk live only in the shared helper.
    EXPECT_EQ(ants_test::countOccurrences(cost, "{8,64}"), 1u);
    EXPECT_EQ(ants_test::countOccurrences(trace, "{8,64}"), 0u);
    EXPECT_EQ(ants_test::countOccurrences(trace, "/subagents"), 0u);
    EXPECT_GE(ants_test::countOccurrences(cost, "transcriptPathFor(folder, sessionId)"), 2u);
    EXPECT_GE(ants_test::countOccurrences(trace, "SessionCost::transcriptPathFor("), 1u);
    EXPECT_GE(ants_test::countOccurrences(trace, "SessionCost::isSessionId("), 1u);
}
