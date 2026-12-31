#include "remotecontrol.h"
#include "testhistory.h"
#include "testrunners.h"
#include "gitwrap.h"
#include "../../_support/testfiles.h"

#include <gtest/gtest.h>

#include <QDateTime>
#include <QScopeGuard>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>

namespace {
using ants_test::writeFile;
using TestResCache::ParsedTests;

bool initRepo(const QString &root) {
    return GitWrap::run(root, {"init", "-q"}).exitCode == 0
        && writeFile(root + "/a", "one")
        && GitWrap::run(root, {"add", "a"}).exitCode == 0
        && GitWrap::run(root, {"-c", "user.name=test", "-c", "user.email=test@example.invalid",
                               "commit", "--no-gpg-sign", "-qm", "base"}).exitCode == 0;
}

TEST(McpTestFlaky, Fingerprint) {
    QTemporaryDir dir;
    const QString root = dir.path();
    ASSERT_TRUE(dir.isValid());
    EXPECT_TRUE(TestHistory::fingerprint(root).isEmpty());
    ASSERT_TRUE(initRepo(root));
    auto code = [&] { return TestHistory::fingerprint(root); };
    const auto clean = code();
    ASSERT_FALSE(clean.isEmpty());
    ParsedTests result;
    result.fingerprint = clean;
    TestResCache::appendFailure(result, "X", "failure");
    ASSERT_TRUE(TestResCache::recordTests(root, result));
    TestHistory::record(root, result, clean);
    ASSERT_TRUE(writeFile(root + "/.audit_cache/other.lock", "busy"));
    EXPECT_EQ(clean, code());
    const auto cached = TestResCache::loadTests(root);
    ASSERT_TRUE(cached.has_value());
    EXPECT_EQ(cached->fingerprint, clean);
    EXPECT_FALSE(TestResCache::toJsonWire(*cached).contains("fingerprint"));
    ASSERT_TRUE(writeFile(root + "/a", "one"));
    EXPECT_EQ(clean, code());
    ASSERT_TRUE(writeFile(root + "/a", "two"));
    const auto edited = code();
    ASSERT_FALSE(edited.isEmpty());
    EXPECT_NE(clean, edited);
    result.failingTests.clear();
    result.passedNames << "X";
    TestHistory::record(root, result, edited);
    EXPECT_TRUE(TestHistory::summary(root).value("flaky_tests").toArray().isEmpty());
    ASSERT_EQ(GitWrap::run(root, {"add", "a"}).exitCode, 0);
    const auto staged = code();
    ASSERT_FALSE(staged.isEmpty());
    EXPECT_NE(clean, staged);
    ASSERT_TRUE(writeFile(root + "/b", "one"));
    const auto added = code();
    ASSERT_FALSE(added.isEmpty());
    EXPECT_NE(staged, added);
    ASSERT_TRUE(writeFile(root + "/b", "two"));
    ASSERT_FALSE(code().isEmpty());
    EXPECT_NE(added, code());
    EXPECT_TRUE(TestHistory::fingerprint(root, 1).isEmpty());
    ASSERT_TRUE(QFile::resize(root + "/b", 64 * 1024 * 1024 + 1));
    EXPECT_TRUE(code().isEmpty());
    ASSERT_TRUE(QFile::resize(root + "/b", 0));
    for (int i = 0; i < 2000; ++i)
        ASSERT_TRUE(writeFile(root + "/u" + QString::number(i), ""));
    EXPECT_TRUE(code().isEmpty());
}

TEST(McpTestFlaky, PassingNames) {
    using R = TestRunners::Runner;
    const struct { R runner; const char *output; const char *name; } samples[] = {
        {R::Ctest, "1/1 Test #1: Foo.Bar .... Passed 0.01 sec", "Foo.Bar"},
        {R::Pytest, "test_a.py::test_x PASSED [100%]\n1 passed in 0.01s", "test_a.py::test_x"},
        {R::Jest, "PASS ./a.js\n  math\n    ✓ adds (2 ms)\nTests: 1 passed, 1 total", "math › adds"},
        {R::Vitest, " ✓ math.test.js > math > adds 3ms\n Tests  1 passed (1)", "math.test.js > math > adds"},
        {R::Cargo, "test tests::adds ... ok\ntest result: ok. 1 passed; 0 failed; 0 ignored;", "tests::adds"},
        {R::Go, "=== RUN   TestX\n--- PASS: TestX (0.00s)", "TestX"},
    };
    for (const auto &s : samples) {
        const auto t = TestRunners::parse(s.runner, QString::fromUtf8(s.output));
        EXPECT_EQ(t.passedNames, QStringList{QString::fromUtf8(s.name)}) << s.output;
        EXPECT_FALSE(QJsonDocument(TestResCache::toJsonOnDisk(t)).toJson().contains(s.name)) << s.output;
    }
    const auto many = TestRunners::parse(R::Go, QString("=== RUN   X\n--- PASS: X (0.00s)\n").repeated(20001));
    EXPECT_EQ(many.passedNames.size(), 20000);
}

const QString first(64, 'a'), second(64, 'b');

ParsedTests outcome(bool pass, const QString &name = "X") {
    ParsedTests t;
    t.total = 1;
    t.passed = pass;
    t.failed = !pass;
    if (pass) t.passedNames << name;
    else TestResCache::appendFailure(t, name, "failure");
    return t;
}

QJsonArray flips(const QString &root) {
    return TestHistory::summary(root).value("flaky_tests").toArray();
}

TEST(McpTestFlaky, SameCode) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto root = dir.path();
    auto failed = outcome(false);
    const auto plain = TestResCache::toJsonWire(failed);
    auto pass = outcome(true);
    pass.passedNames << "X";
    TestHistory::record(root, pass, first);
    TestHistory::record(root, failed, first);
    auto env = plain;
    TestHistory::annotate(root, failed, first, env);
    EXPECT_EQ(env.value("flaky_count").toInt(), 1);
    const auto item = env.value("failing_tests").toArray().first().toObject();
    EXPECT_TRUE(item.value("likely_flaky").toBool());
    const QJsonObject counts{{"passed", 1}, {"failed", 1}, {"runs_on_same_code", 2}};
    EXPECT_EQ(item.value("flaky").toObject(), counts);
    EXPECT_EQ(env.value("failed").toInt(), 1);
    const auto list = flips(root);
    ASSERT_EQ(list.size(), 1);
    const auto row = list.first().toObject();
    EXPECT_EQ(row.value("name").toString(), "X");
    EXPECT_EQ(row.value("runner").toString(), "ctest");
    EXPECT_EQ(row.value("passed").toInt(), 1);
    EXPECT_EQ(row.value("failed").toInt(), 1);
    EXPECT_TRUE(row.value("last_seen").toInteger() > 0);
}

TEST(McpTestFlaky, DifferentCodeOrRunner) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto root = dir.path();
    auto failed = outcome(false);
    TestHistory::record(root, failed, first);
    TestHistory::record(root, outcome(true), second);
    auto other = outcome(true);
    other.runner = "go";
    TestHistory::record(root, other, first);
    TestHistory::record(root, failed, {});
    TestHistory::record(root, outcome(true), {});
    const QJsonObject failure{{"name", "X"}, {"excerpt", "failure"}};
    const QJsonObject plain{
        {"schema_version", 1}, {"recorded_at_ms", 0}, {"exit_code", 0},
        {"passed", 0}, {"failed", 1}, {"skipped", 0}, {"total", 1},
        {"failing_tests", QJsonArray{failure}}, {"failing_tests_truncated", false},
        {"output_byte_size", 0}, {"runner", "ctest"}, {"nothing_ran", false}};
    failed.fingerprint = first;
    auto env = TestResCache::toJsonWire(failed);
    TestHistory::annotate(root, failed, first, env);
    EXPECT_EQ(QJsonDocument(env).toJson(), QJsonDocument(plain).toJson());
    EXPECT_TRUE(flips(root).isEmpty());
    TestHistory::record(root, outcome(true), first);
    EXPECT_EQ(flips(root).size(), 1);
}

TEST(McpTestFlaky, Recovery) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto root = dir.path();
    const auto path = root + "/.audit_cache/test-history.json";
    enum Damage { Oversized, WrongVersion, BrokenJson };
    for (const auto damage : {Oversized, WrongVersion, BrokenJson}) {
        TestHistory::record(root, outcome(true), first);
        ASSERT_TRUE(QFile::exists(path));
        if (damage == Oversized) {
            QFile file(path);
            ASSERT_TRUE(file.open(QIODevice::Append));
            ASSERT_EQ(file.write(QByteArray(4194304, ' ')), 4194304);
        } else {
            auto doc = QJsonDocument::fromJson(ants_test::slurpBytes(path)).object();
            doc["version"] = 2;
            ASSERT_TRUE(writeFile(path, damage == WrongVersion ? QJsonDocument(doc).toJson() : QByteArray("{")));
        }
        const auto empty = TestHistory::summary(root);
        EXPECT_TRUE(empty.value("ok").toBool() && empty.value("flaky_tests").isArray());
        EXPECT_FALSE(empty.value("hint").toString().isEmpty());
        TestHistory::record(root, outcome(false), first);
        EXPECT_TRUE(flips(root).isEmpty());
        TestHistory::record(root, outcome(true), first);
        EXPECT_EQ(flips(root).size(), 1);
    }
}

TEST(McpTestFlaky, Retention) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto root = dir.path();
    const auto path = root + "/.audit_cache/test-history.json";
    TestHistory::record(root, outcome(true), first);
    TestHistory::record(root, outcome(false), first);
    auto doc = QJsonDocument::fromJson(ants_test::slurpBytes(path)).object();
    auto runs = doc.value("runs").toArray();
    ASSERT_EQ(runs.size(), 2);
    ASSERT_EQ(doc.value("names").toArray().size(), 1);
    const auto failure = runs.at(1);
    while (runs.size() < 200) runs.append(failure);
    doc["runs"] = runs;
    ASSERT_TRUE(writeFile(path, QJsonDocument(doc).toJson()));
    ASSERT_EQ(flips(root).size(), 1);
    TestHistory::record(root, outcome(false), first);
    EXPECT_TRUE(flips(root).isEmpty());
    ParsedTests passes, failures;
    for (int i = 0; i < 50; ++i) {
        const auto name = QString::number(i);
        passes.passedNames << name;
        TestResCache::appendFailure(failures, name, "failure");
    }
    TestHistory::record(root, passes, first);
    TestHistory::record(root, failures, first);
    TestHistory::record(root, outcome(true, "50"), first);
    TestHistory::record(root, outcome(false, "50"), first);
    const auto list = flips(root);
    ASSERT_EQ(list.size(), 50);
    EXPECT_EQ(TestHistory::summary(root).value("omitted").toInt(), 1);
    EXPECT_EQ(list.first().toObject().value("name").toString(), "50");
    ParsedTests large;
    for (int i = 0; i < 10000; ++i) large.passedNames << QString(230, 'z') + QString::number(i);
    TestHistory::record(root, large, first);
    for (auto &name : large.passedNames) name[0] = 'y';
    TestHistory::record(root, large, first);
    EXPECT_LE(QFileInfo(path).size(), 4 * 1024 * 1024);
    EXPECT_TRUE(flips(root).isEmpty());
    TestHistory::record(root, outcome(false, large.passedNames.first()), first);
    EXPECT_EQ(flips(root).size(), 1);
}
}  // namespace

TEST(McpTestFlaky, Commands) {
    QTemporaryDir dir;
    const QString root = dir.path();
    ASSERT_TRUE(dir.isValid() && initRepo(root));
    const auto program = root + "/go";
    ASSERT_TRUE(writeFile(program, "#!/bin/sh\necho '=== RUN   X'\necho '--- FAIL: X (0.01s)'\n"));
    ASSERT_TRUE(QFile::setPermissions(program, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    const auto path = qgetenv("PATH");
    auto restore = qScopeGuard([&] { qputenv("PATH", path); });
    qputenv("PATH", root.toUtf8() + ":" + path);
    RemoteControl rc(nullptr);
    QJsonObject req{{"caller_cwd", root}, {"runner", "go"}};
    auto record = req;
    record["op"] = "record";
    record["exit_code"] = 0;
    record["finished_at_ms"] = QDateTime::currentMSecsSinceEpoch();
    record["output"] = "=== RUN   X\n--- PASS: X (0.01s)";
    ASSERT_TRUE(rc.cmdTestResults(record).object().value("ok").toBool());
    req["changed_files"] = QJsonArray{};
    auto focused = rc.cmdFocusedTest(req).object();
    EXPECT_EQ(focused.value("flaky_count").toInt(), 1);
    ASSERT_TRUE(writeFile(program, "#!/bin/sh\necho edit > a\necho '=== RUN   X'\necho '--- FAIL: X (0.01s)'\n"));
    auto changed = rc.cmdFocusedTest(req).object();
    EXPECT_EQ(changed.value("failed").toInt(), 1);
    EXPECT_FALSE(changed.contains("flaky_count"));
    auto history = TestHistory::summary(root);
    EXPECT_EQ(history.value("runs_kept").toInt(), 3);
    EXPECT_EQ(history.value("runs_checked").toInt(), 2);
    ASSERT_TRUE(writeFile(root + "/a", "one"));
    ASSERT_TRUE(writeFile(program, "#!/bin/sh\necho '=== RUN   X'\necho '--- FAIL: X (0.01s)'\n"));
    QJsonObject read{{"caller_cwd", root}};
    EXPECT_EQ(rc.cmdTestResults(read).object().value("passed").toInt(), 1);
    record["output"] = "=== RUN   X\n--- FAIL: X (0.01s)";
    record["exit_code"] = 1;
    record["finished_at_ms"] = QDateTime::currentMSecsSinceEpoch();
    EXPECT_EQ(rc.cmdTestResults(record).object().value("flaky_count").toInt(), 1);
    EXPECT_EQ(rc.cmdTestResults(read).object().value("flaky_count").toInt(), 1);
    read["op"] = "flaky";
    EXPECT_EQ(rc.cmdTestResults(read).object().value("flaky_tests").toArray().size(), 1);
    record["finished_at_ms"] = 1;
    const auto stale = rc.cmdTestResults(record).object();
    EXPECT_TRUE(stale.value("ok").toBool());
    EXPECT_FALSE(stale.contains("flaky_count"));
}

TEST(McpTestFlaky, RecordTimes) {
    QTemporaryDir dir;
    const auto root = dir.path();
    ASSERT_TRUE(dir.isValid() && initRepo(root));
    RemoteControl rc(nullptr);
    QJsonObject req{{"caller_cwd", root}, {"op", "record"}, {"runner", "go"}};
    for (bool timed : {false, true}) {
        for (bool pass : {false, true}) {
            req["exit_code"] = pass ? 0 : 1;
            req["output"] = pass ? "=== RUN   X\n--- PASS: X (0.01s)" : "=== RUN   X\n--- FAIL: X (0.01s)";
            if (timed) req["finished_at_ms"] = QDateTime::currentMSecsSinceEpoch();
            ASSERT_TRUE(rc.cmdTestResults(req).object().value("ok").toBool());
        }
        EXPECT_EQ(flips(root).size(), timed ? 1 : 0);
        EXPECT_EQ(TestHistory::summary(root).value("runs_checked").toInt(), timed ? 2 : 0);
    }
}

TEST(McpTestFlaky, RecordedBuild) {
    QTemporaryDir dir, outside;
    const auto root = dir.path();
    ASSERT_TRUE(dir.isValid() && outside.isValid() && initRepo(root));
    ASSERT_TRUE(writeFile(root + "/.gitignore", "/build/\n"));
    const auto build = root + "/build";
    const auto log = build + "/.ninja_log";
    ASSERT_TRUE(QDir().mkpath(build));
    ASSERT_TRUE(writeFile(outside.filePath(".ninja_log"), "old\n"));
    RemoteControl rc(nullptr);
    auto record = [&](const QString &header, bool pass) {
        const auto line = pass ? "1/1 Test #1: X .... Passed 0.01 sec"
                               : "1/1 Test #1: X .... ***Failed 0.01 sec";
        return rc.cmdTestResults({{"caller_cwd", root}, {"op", "record"}, {"runner", "ctest"},
                                  {"finished_at_ms", QDateTime::currentMSecsSinceEpoch()},
                                  {"exit_code", pass ? 0 : 1}, {"output", header + line}})
            .object().value("ok").toBool();
    };
    const auto header = "Test project " + build + "\n";
    ASSERT_TRUE(record(header, false));
    ASSERT_TRUE(record(header, true));
    EXPECT_TRUE(flips(root).isEmpty());
    ASSERT_TRUE(record("Test project " + outside.path() + "\n", false));
    ASSERT_TRUE(writeFile(log, "old\n"));
    ASSERT_TRUE(record({}, false));
    EXPECT_EQ(TestHistory::summary(root).value("runs_checked").toInt(), 0);
    ASSERT_TRUE(record(header, false));
    ASSERT_TRUE(writeFile(log, "old\nnew\n"));
    ASSERT_TRUE(record(header, true));
    EXPECT_TRUE(flips(root).isEmpty());
    ASSERT_TRUE(record("Internal ctest changing into directory: " + build + "\n", false));
    EXPECT_EQ(flips(root).size(), 1);
    EXPECT_EQ(TestHistory::summary(root).value("runs_checked").toInt(), 3);
    ASSERT_TRUE(QFile::resize(log, 64 * 1024 * 1024 + 1));
    ASSERT_TRUE(record(header, true));
    EXPECT_EQ(TestHistory::summary(root).value("runs_checked").toInt(), 3);
}

TEST(McpTestFlaky, FocusedBuild) {
    QTemporaryDir dir;
    const auto root = dir.path();
    ASSERT_TRUE(dir.isValid() && initRepo(root));
    ASSERT_TRUE(writeFile(root + "/.gitignore", "/build/\n"));
    const auto build = root + "/build";
    ASSERT_TRUE(writeFile(build + "/CMakeCache.txt", ""));
    const auto program = build + "/ctest";
    ASSERT_TRUE(writeFile(program, "#!/bin/sh\necho '1/1 Test #1: X .... Passed 0.01 sec'\n"));
    ASSERT_TRUE(QFile::setPermissions(program, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    const auto path = qgetenv("PATH");
    auto restore = qScopeGuard([&] { qputenv("PATH", path); });
    qputenv("PATH", build.toUtf8() + ":" + path);
    RemoteControl rc(nullptr);
    const QJsonObject req{{"caller_cwd", root}, {"runner", "ctest"}, {"changed_files", QJsonArray{}}};
    auto run = [&] { return rc.cmdFocusedTest(req).object(); };
    ASSERT_TRUE(run().value("ok").toBool());
    EXPECT_EQ(TestHistory::summary(root).value("runs_checked").toInt(), 0);
    ASSERT_TRUE(writeFile(build + "/.ninja_log", "old\n"));
    ASSERT_TRUE(run().value("ok").toBool());
    ASSERT_TRUE(writeFile(program, "#!/bin/sh\necho new >> build/.ninja_log\n"
                                   "echo '1/1 Test #1: X .... ***Failed 0.01 sec'\n"));
    EXPECT_FALSE(run().contains("flaky_count"));
    EXPECT_EQ(TestHistory::summary(root).value("runs_checked").toInt(), 1);
    ASSERT_TRUE(writeFile(program, "#!/bin/sh\necho '1/1 Test #1: X .... ***Failed 0.01 sec'\n"));
    EXPECT_FALSE(run().contains("flaky_count"));
    EXPECT_EQ(TestHistory::summary(root).value("runs_checked").toInt(), 2);
}
