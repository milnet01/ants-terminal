// ANTS-1719 — feature-conformance test for the native auto-fix engine.
// Behavioural coverage of ants::autofix (pure, Qt6::Core).
// See tests/features/audit_low_confidence_autofix/spec.md.

#include "auditautofix.h"
#include "auditengine.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QList>
#include <QString>
#include <QTemporaryDir>

namespace {

Finding mk(const QString &checkId, const QString &message, int line) {
    Finding f;
    f.checkId = checkId;
    f.message = message;
    f.file = QStringLiteral("src/x.cpp");
    f.line = line;
    return f;
}

QString readFile(const QString &p) {
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly)) return QStringLiteral("<open-fail>");
    return QString::fromUtf8(f.readAll());
}

QString writeTmp(QTemporaryDir &dir, const QString &name, const QString &body) {
    QString p = dir.path() + "/" + name;
    QFile f(p);
    if (!f.open(QIODevice::WriteOnly)) return QStringLiteral("<open-fail>");
    f.write(body.toUtf8());
    f.close();
    return p;
}

const char *kVer = "0.7.92";

}  // namespace

// INV-1 (ANTS-2006) — cppcheck `unusedInclude` is NOT auto-removed. cppcheck
// has a well-known false-positive rate on Qt code (it doesn't model Qt's
// transitive includes / moc needs), so deleting a "unused" header can break the
// build — violating the behaviour-neutral contract. planRepair must decline it,
// leaving the finding for manual review.
TEST(AuditAutofix, Inv1UnusedIncludeNotAutoRemoved) {
    QTemporaryDir dir;
    const QString body =
        "#include <QString>\n#include <QDebug>\nint main(){}\n";
    const QString p = writeTmp(dir, "x.cpp", body);
    const Finding f = mk("cppcheck",
                         "x.cpp:2: style: Include file not used. [unusedInclude]", 2);
    const auto r = ants::autofix::planRepair(f, p, body, kVer);
    EXPECT_FALSE(r.has_value());
}

// INV-1 — dead Q_UNUSED round-trips.
TEST(AuditAutofix, Inv1DeadQUnusedRoundTrip) {
    QTemporaryDir dir;
    const QString body = "void g(){\n    Q_UNUSED(x);\n}\n";
    const QString p = writeTmp(dir, "x.cpp", body);
    const Finding f = mk("clazy", "dead Q_UNUSED(x) — x no longer declared", 2);
    const auto r = ants::autofix::planRepair(f, p, body, kVer);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->rule.toStdString(), "autofix.dead_q_unused");
    ASSERT_TRUE(ants::autofix::applyRepair(*r));
    EXPECT_EQ(readFile(p).toStdString(), "void g(){\n}\n");
}

// INV-1 — stale (past-version) TODO round-trips.
TEST(AuditAutofix, Inv1StaleTodoRoundTrip) {
    QTemporaryDir dir;
    const QString body =
        "int a;\n    // TODO: remove after 0.7.50 once migrated\nint b;\n";
    const QString p = writeTmp(dir, "x.cpp", body);
    const Finding f = mk("grep", "stale TODO marker", 2);
    const auto r = ants::autofix::planRepair(f, p, body, kVer);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->rule.toStdString(), "autofix.stale_todo");
    ASSERT_TRUE(ants::autofix::applyRepair(*r));
    EXPECT_EQ(readFile(p).toStdString(), "int a;\nint b;\n");
}

// INV-1 — comment-space round-trips (reformat, not removal).
TEST(AuditAutofix, Inv1CommentSpaceRoundTrip) {
    QTemporaryDir dir;
    const QString body = "code();\n  //tight comment\nmore();\n";
    const QString p = writeTmp(dir, "x.cpp", body);
    const Finding f = mk("clang-tidy", "comment should have a space", 2);
    const auto r = ants::autofix::planRepair(f, p, body, kVer);
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->rule.toStdString(), "autofix.comment_space");
    EXPECT_FALSE(r->removeLine);
    ASSERT_TRUE(ants::autofix::applyRepair(*r));
    EXPECT_EQ(readFile(p).toStdString(),
              "code();\n  // tight comment\nmore();\n");
}

// INV-2 — unsafe findings are never auto-fixed.
TEST(AuditAutofix, Inv2UnsafeNeverFixed) {
    QTemporaryDir dir;
    // future-version TODO: not yet removable.
    {
        const QString body = "// TODO: remove after 0.9.0\n";
        const QString p = writeTmp(dir, "a.cpp", body);
        EXPECT_FALSE(ants::autofix::planRepair(
            mk("grep", "todo", 1), p, body, kVer).has_value());
    }
    // Q_UNUSED finding but the statement is not alone on its line -> refuse.
    {
        const QString body = "init(); Q_UNUSED(x);\n";
        const QString p = writeTmp(dir, "b.cpp", body);
        EXPECT_FALSE(ants::autofix::planRepair(
            mk("clazy", "dead Q_UNUSED(x)", 1), p, body, kVer).has_value());
    }
    // Q_UNUSED finding but line is real code -> refuse.
    {
        const QString body = "int y = Q_UNUSED_fake(z) + 1;\n";
        const QString p = writeTmp(dir, "c.cpp", body);
        EXPECT_FALSE(ants::autofix::planRepair(
            mk("clazy", "Q_UNUSED", 1), p, body, kVer).has_value());
    }
    // //word line but finding does not mention "comment" -> refuse.
    {
        const QString body = "//word\n";
        const QString p = writeTmp(dir, "d.cpp", body);
        EXPECT_FALSE(ants::autofix::planRepair(
            mk("perf_rule", "hot path", 1), p, body, kVer).has_value());
    }
    // line out of range -> refuse, for a finding that is otherwise safe.
    {
        const QString body = "    Q_UNUSED(x);\n";
        const QString p = writeTmp(dir, "e.cpp", body);
        EXPECT_FALSE(ants::autofix::planRepair(
            mk("clazy", "dead Q_UNUSED(x)", 9), p, body, kVer).has_value());
    }
    // /// doc comment is not reformatted.
    {
        const QString body = "///doc\n";
        const QString p = writeTmp(dir, "f.cpp", body);
        EXPECT_FALSE(ants::autofix::planRepair(
            mk("lint", "comment", 1), p, body, kVer).has_value());
    }
}

// INV-2 (ANTS-6622) — a line inside a multi-line raw string is program
// data; no safe-list rule edits it, though its text has the right shape.
TEST(AuditAutofix, Inv2LineInsideRawStringNeverFixed) {
    QTemporaryDir dir;
    const QString body = QStringLiteral(
        "const char *k = R\"(\n"
        "// TODO: remove after 0.7.0\n"
        "    Q_UNUSED(x);\n"
        "//tight\n"
        ")\";\n");
    const QString p = writeTmp(dir, "r.cpp", body);
    EXPECT_FALSE(ants::autofix::planRepair(
        mk("grep", "stale TODO marker", 2), p, body, kVer).has_value())
        << "stale_todo removed a line of a raw string";
    EXPECT_FALSE(ants::autofix::planRepair(
        mk("clazy", "dead Q_UNUSED(x)", 3), p, body, kVer).has_value())
        << "dead_q_unused removed a line of a raw string";
    EXPECT_FALSE(ants::autofix::planRepair(
        mk("lint", "comment", 4), p, body, kVer).has_value())
        << "comment_space rewrote a line of a raw string";
}

// INV-3 — applyRepair refuses a stale plan and leaves the file untouched.
TEST(AuditAutofix, Inv3StalePlanRefused) {
    QTemporaryDir dir;
    const QString body = "#include <A>\n#include <B>\nx();\n";
    const QString p = writeTmp(dir, "x.cpp", body);
    ants::autofix::Repair r;
    r.rule = "autofix.unused_include";
    r.file = p;
    r.line = 2;
    r.original = "#include <DIFFERENT>";  // does not match line 2
    r.removeLine = true;
    EXPECT_FALSE(ants::autofix::applyRepair(r));
    EXPECT_EQ(readFile(p).toStdString(), body.toStdString());
}

// INV-4 — the log is append-only with a header on first write.
TEST(AuditAutofix, Inv4LogAppendOnly) {
    QTemporaryDir dir;
    const QString cache = dir.path() + "/.audit_cache";
    ants::autofix::Repair r;
    r.rule = "autofix.stale_todo";
    r.file = "src/x.cpp";
    r.line = 7;
    r.original = "// TODO: remove after 0.7.0";
    r.removeLine = true;
    ASSERT_TRUE(ants::autofix::logRepair(cache, r));
    ASSERT_TRUE(ants::autofix::logRepair(cache, r));

    // The log is named by date, so two writes across midnight make two files:
    // count over all of them.
    QDir d(cache);
    const QStringList logs = d.entryList({"autofix-*.jsonl"}, QDir::Files);
    ASSERT_GE(logs.size(), 1);
    ASSERT_LE(logs.size(), 2);
    QString text;
    for (const QString &name : logs) text += readFile(cache + "/" + name);
    EXPECT_TRUE(text.contains("ANTS-1719"));            // header present
    // one header per file + two records.
    EXPECT_EQ(text.count('\n'), logs.size() + 2);
    EXPECT_EQ(text.count("\"rule\":\"autofix.stale_todo\""), 2);
}

// INV-6 — a file without a final newline keeps none.
TEST(AuditAutofix, Inv6NoFinalNewlineStaysThatWay) {
    QTemporaryDir dir;
    const QString body = "void g(){\n    Q_UNUSED(x);\n}";
    const QString p = writeTmp(dir, "x.cpp", body);
    const auto r = ants::autofix::planRepair(
        mk("clazy", "dead Q_UNUSED(x)", 2), p, body, kVer);
    ASSERT_TRUE(r.has_value());
    ASSERT_TRUE(ants::autofix::applyRepair(*r));
    EXPECT_EQ(readFile(p).toStdString(), "void g(){\n}");
}

// INV-5 — version comparison is conservative.
TEST(AuditAutofix, Inv5VersionLE) {
    EXPECT_TRUE(ants::autofix::versionLE("0.7.50", "0.7.92"));
    EXPECT_TRUE(ants::autofix::versionLE("0.7.92", "0.7.92"));
    EXPECT_TRUE(ants::autofix::versionLE("0.6.0", "0.7.0"));
    EXPECT_FALSE(ants::autofix::versionLE("0.8.0", "0.7.92"));
    EXPECT_FALSE(ants::autofix::versionLE("garbage", "0.7.92"));
    EXPECT_FALSE(ants::autofix::versionLE("0.7", "0.7.92"));
}

// INV-7 (ANTS-5085) — a CRLF file is repaired and keeps its line endings.
TEST(AuditAutofix, Inv7CrlfFileRepairedKeepsEndings) {
    QTemporaryDir dir;
    const QString body =
        "void f(int a) {\r\n    Q_UNUSED(a);\r\n    return;\r\n}\r\n";
    const QString p = writeTmp(dir, "x.cpp", body);
    const Finding f = mk("clazy", "unused parameter: dead Q_UNUSED", 2);
    const auto r = ants::autofix::planRepair(f, p, readFile(p), kVer);
    ASSERT_TRUE(r.has_value());
    EXPECT_TRUE(ants::autofix::applyRepair(*r))
        << "the plan made from the file's bytes was refused as stale";
    EXPECT_EQ(readFile(p),
              QStringLiteral("void f(int a) {\r\n    return;\r\n}\r\n"));
}

// ANTS-7336 — applyRepairs applies one file's repairs as applyRepair would
// one after another, with one save: high line first, a stale one skipped,
// and a list naming two files refused whole.
TEST(AuditAutofix, Ants7336OneFileRepairsInOneSave) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString body = QStringLiteral(
        "int a;\n//word\nint b;\nint c;\n    Q_UNUSED(x);\nint d;\n");
    const QString p = writeTmp(dir, QStringLiteral("x.cpp"), body);
    auto plan = [&](const QString &id, const QString &msg, int line) {
        return ants::autofix::planRepair(mk(id, msg, line), p, body, kVer);
    };
    const auto unused = plan(QStringLiteral("x"), QStringLiteral("dead Q_UNUSED"), 5);
    const auto comment = plan(QStringLiteral("x"), QStringLiteral("comment style"), 2);
    ASSERT_TRUE(unused && comment);
    ants::autofix::Repair stale = *comment;
    stale.line = 3;   // "int b;" is not what was planned
    const QList<bool> done = ants::autofix::applyRepairs({*unused, stale, *comment});
    EXPECT_EQ(done, (QList<bool>{true, false, true}));
    EXPECT_EQ(readFile(p), QStringLiteral("int a;\n// word\nint b;\nint c;\nint d;\n"));

    ants::autofix::Repair other = *comment;
    other.file = writeTmp(dir, QStringLiteral("y.cpp"), body);
    EXPECT_EQ(ants::autofix::applyRepairs({*comment, other}), (QList<bool>{false, false}));
}
