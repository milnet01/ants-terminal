// Feature-conformance test for tests/features/audit_fp_ledger/spec.md.
//
// ANTS-1708 — fingerprint-keyed learned-FP ledger. Exercises the pure
// ledger module (ants::auditfp) and the AuditEngine suppression filter.

#include "auditengine.h"
#include "auditfpledger.h"
#include "auditrunner.h"  // ANTS-1820 — headless suppression hook

#include <gtest/gtest.h>

#include <QFile>
#include <QTemporaryDir>

using ants::auditfp::Entry;

// INV-1 — fingerprint is line-independent.
TEST(AuditFpLedger, FingerprintIsLineIndependent) {
    const QString a = ants::auditfp::computeFingerprint(
        "src/foo.cpp", "clang_tidy",
        "src/foo.cpp:42:7: warning: bogus thing [-Wunused]");
    const QString b = ants::auditfp::computeFingerprint(
        "src/foo.cpp", "clang_tidy",
        "src/foo.cpp:118:7: warning: bogus thing [-Wunused]");
    EXPECT_EQ(a, b) << "line shift must not change the fingerprint";
    EXPECT_EQ(a.size(), 16);
}

// INV-2 — fingerprint discriminates on file / check / descriptive message.
TEST(AuditFpLedger, FingerprintDiscriminates) {
    const QString base = ants::auditfp::computeFingerprint(
        "src/foo.cpp", "clang_tidy", "src/foo.cpp:1: warning: thing A");
    EXPECT_NE(base, ants::auditfp::computeFingerprint(
        "src/bar.cpp", "clang_tidy", "src/bar.cpp:1: warning: thing A"));
    EXPECT_NE(base, ants::auditfp::computeFingerprint(
        "src/foo.cpp", "cppcheck", "src/foo.cpp:1: warning: thing A"));
    EXPECT_NE(base, ants::auditfp::computeFingerprint(
        "src/foo.cpp", "clang_tidy", "src/foo.cpp:1: warning: thing B"));
}

// INV-3 — append → load round-trip.
TEST(AuditFpLedger, AppendLoadRoundTrip) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Entry e;
    e.fingerprint = "00112233445566aa";
    e.rule = "unsafe_c_funcs";
    e.reason = "fixture string, not a real call";
    ASSERT_TRUE(ants::auditfp::appendEntry(dir.path(), e));

    const QList<Entry> loaded = ants::auditfp::loadEntries(dir.path());
    ASSERT_EQ(loaded.size(), 1);
    EXPECT_EQ(loaded.first().fingerprint, e.fingerprint);
    EXPECT_EQ(loaded.first().rule, e.rule);
    EXPECT_FALSE(loaded.first().timestamp.isEmpty()) << "timestamp auto-stamped";
    EXPECT_TRUE(loaded.first().contexts.isEmpty());
}

// INV-11 — contexts round-trip, a new place joins the held ones, correcting a
// reason keeps them, and an entry without any covers every place.
TEST(AuditFpLedger, ContextsMergePerFingerprint) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto record = [&dir](const QStringList &contexts, const char *reason,
                               bool replaceReason) {
        ants::auditfp::RecordRequest r;
        r.entry.fingerprint = "00112233445566aa";
        r.entry.reason = QString::fromLatin1(reason);
        r.entry.contexts = contexts;
        r.replaceReason = replaceReason;
        const auto results = ants::auditfp::recordEntries(dir.path(), {r});
        return results ? results->first().entry : Entry{};
    };
    const auto held = [&dir] { return ants::auditfp::loadEntries(dir.path()).value(0); };

    record({"a"}, "first", false);
    EXPECT_EQ(held().contexts, QStringList{"a"});
    record({"b"}, "other", false);
    EXPECT_EQ(held().contexts, (QStringList{"a", "b"}));
    EXPECT_EQ(held().reason, QStringLiteral("first")) << "replace_reason was not given";
    record({}, "second", true);
    record({}, "third", false);
    EXPECT_EQ(held().contexts, (QStringList{"a", "b"})) << "code not known widens nothing";
    EXPECT_EQ(held().reason, QStringLiteral("second"));
}

// INV-11 — an entry with no contexts already covers every place.
TEST(AuditFpLedger, AnEntryWithNoContextsStaysThatWay) {
    ants::auditfp::Ledger ledger;
    const QString fp = ants::auditfp::computeFingerprint("a.c", "rule", "bad");
    ledger.add(fp);
    ledger.add(fp, {"a"});
    EXPECT_TRUE(ledger.hides("a.c", "rule", "bad", "b"));
    EXPECT_TRUE(ledger.hides("a.c", "rule", "bad", {}));
}

// INV-12 — the context of a line, and where there is none.
TEST(AuditFpLedger, ContextIsTheLineAndItsNeighbours) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.path() + QStringLiteral("/a.c");
    ants::auditfp::Ledger ledger(dir.path());
    const auto contextOf = [&](const QByteArray &body, int line) {
        QFile f(path);
        EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body);
        f.close();
        ledger.forgetFiles();
        return ledger.contextAt(QStringLiteral("a.c"), line);
    };
    const QString base = contextOf("w\nx\ny\nz\n", 2);
    EXPECT_EQ(base.size(), 16);
    EXPECT_EQ(contextOf("0\nw\n\tx \r\ny\nQ\n", 3), base) << "moved, re-indented";
    EXPECT_NE(contextOf("W\nx\ny\nz\n", 2), base) << "the line above";
    EXPECT_NE(contextOf("w\nX\ny\nz\n", 2), base);
    EXPECT_NE(contextOf("w\nx\nY\nz\n", 2), base) << "the line below";
    EXPECT_FALSE(contextOf("only", 1).isEmpty());
    EXPECT_TRUE(contextOf("\n \n\nx\n", 2).isEmpty()) << "blank lines tell nothing";
    EXPECT_TRUE(contextOf(QByteArray(AuditLineCache::kMaxFileBytes, 'x'), 1).isEmpty())
        << "too large to read";
    for (int line : {-1, 0, 9}) EXPECT_TRUE(ledger.contextAt(path, line).isEmpty()) << line;
    EXPECT_TRUE(ledger.contextAt(QStringLiteral("absent.c"), 1).isEmpty());
    EXPECT_TRUE(ledger.contextAt(QStringLiteral("/etc/passwd"), 1).isEmpty());
}

// INV-4 — missing file empty; malformed line skipped.
TEST(AuditFpLedger, MissingEmptyAndMalformedSkipped) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    EXPECT_TRUE(ants::auditfp::loadEntries(dir.path()).isEmpty())
        << "missing ledger → empty";

    ASSERT_TRUE(QDir(dir.path()).mkpath(".audit_cache"));
    const QString path = dir.path() + "/.audit_cache/learned-fp.jsonl";
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("# header comment\n");
    f.write("this is not json\n");
    f.write("{\"fingerprint\":\"abcdef0123456789\",\"rule\":\"r\"}\n");
    f.write("{\"fingerprint\":\"short\",\"rule\":\"bad\"}\n");  // invalid fp
    f.close();

    const QList<Entry> loaded = ants::auditfp::loadEntries(dir.path());
    ASSERT_EQ(loaded.size(), 1) << "only the one valid 16-hex entry survives";
    EXPECT_EQ(loaded.first().fingerprint, "abcdef0123456789");
}

// INV-5 — append dedups.
TEST(AuditFpLedger, AppendDedups) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    Entry e;
    e.fingerprint = "dededededededede";
    e.rule = "weak_crypto";
    ASSERT_TRUE(ants::auditfp::appendEntry(dir.path(), e));
    ASSERT_TRUE(ants::auditfp::appendEntry(dir.path(), e))
        << "second append of same fingerprint is a no-op that still succeeds";
    EXPECT_EQ(ants::auditfp::loadEntries(dir.path()).size(), 1);
    // loadEntries folds repeats, so count the rows the file holds.
    QFile f(dir.path() + "/.audit_cache/learned-fp.jsonl");
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    int rows = 0;
    for (const QByteArray &line : f.readAll().split('\n'))
        if (!line.trimmed().isEmpty() && !line.startsWith('#')) ++rows;
    EXPECT_EQ(rows, 1) << "the second append wrote another row";
}

// INV-8 (ANTS-5603) — a later row for a fingerprint supersedes the earlier one.
TEST(AuditFpLedger, LaterRowSupersedes) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(QDir(dir.path()).mkpath(".audit_cache"));
    QFile f(dir.path() + "/.audit_cache/learned-fp.jsonl");
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("{\"fingerprint\":\"aaaaaaaaaaaaaaaa\",\"rule\":\"r\",\"reason\":\"old\"}\n");
    f.write("{\"fingerprint\":\"bbbbbbbbbbbbbbbb\",\"rule\":\"r\",\"reason\":\"b\"}\n");
    f.write("{\"fingerprint\":\"aaaaaaaaaaaaaaaa\",\"rule\":\"r\",\"reason\":\"new\"}\n");
    f.close();

    const QList<Entry> loaded = ants::auditfp::loadEntries(dir.path());
    ASSERT_EQ(loaded.size(), 2);
    EXPECT_EQ(loaded.at(0).fingerprint, "aaaaaaaaaaaaaaaa")
        << "keeps the first row's place";
    EXPECT_EQ(loaded.at(0).reason, "new");
}

// INV-6 — filter marks matching findings suppressed.
TEST(AuditFpLedger, FilterMarksMatchingSuppressed) {
    Finding hit;
    hit.checkId = "clang_tidy";
    hit.file = "src/foo.cpp";
    hit.message = "src/foo.cpp:42:7: warning: bogus thing [-Wunused]";

    Finding miss;
    miss.checkId = "clang_tidy";
    miss.file = "src/bar.cpp";
    miss.message = "src/bar.cpp:9:1: warning: different thing";

    QList<Finding> findings = {hit, miss};
    ants::auditfp::Ledger learned;
    learned.add(ants::auditfp::computeFingerprint(
        hit.file, hit.checkId, hit.message));

    const int marked = AuditEngine::applyLearnedFpSuppressions(findings, learned);
    EXPECT_EQ(marked, 1);
    EXPECT_TRUE(findings[0].suppressed) << "matching finding must be suppressed";
    EXPECT_FALSE(findings[1].suppressed) << "non-matching finding untouched";
    EXPECT_FALSE(findings[0].aiReasoning.isEmpty())
        << "a learned-FP note must be recorded";
}

// INV-7 — the headless audit_run runner consumes the same ledger. A learned
// FP recorded via the GUI (keyed on the full-line Finding::message) suppresses
// the matching finding the runner sees in raw tool output (stripped message).
TEST(AuditFpLedger, HeadlessRunnerSuppressesLearnedFp) {
    ants::auditfp::Ledger learned;
    learned.add(ants::auditfp::computeFingerprint(
        "src/foo.cpp", "cppcheck",
        "src/foo.cpp:42:7: warning: bogus thing [-Wunused]"));

    // cppcheck is line-based; the runner re-keys by (file, tool-name, message).
    const QString raw =
        "src/foo.cpp:42:7: warning: bogus thing [-Wunused]\n"
        "src/bar.cpp:9:1: warning: a real finding\n";

    const auto counts = AuditRunner::internal::parseWithSuppression(
        "cppcheck", raw, 10, learned);
    EXPECT_EQ(counts.rawCount, 2) << "rawCount keeps the tool's raw total";
    EXPECT_EQ(counts.afterFilterCount, 1) << "the learned FP is filtered out";
    EXPECT_EQ(counts.sampleCount, 1) << "a suppressed finding yields no sample";
}

// INV-7 — an empty ledger suppresses nothing.
TEST(AuditFpLedger, HeadlessRunnerEmptyLedgerNoSuppression) {
    const QString raw =
        "src/foo.cpp:42:7: warning: bogus thing [-Wunused]\n"
        "src/bar.cpp:9:1: warning: a real finding\n";
    const auto counts = AuditRunner::internal::parseWithSuppression(
        "cppcheck", raw, 10, {});
    EXPECT_EQ(counts.rawCount, 2);
    EXPECT_EQ(counts.afterFilterCount, 2);
    EXPECT_EQ(counts.sampleCount, 2);
}

// INV-10 — a revoked row removes its fingerprint, its neighbours keep their
// order, and a later row records it again.
TEST(AuditFpLedger, RevokedRowRemovesTheFingerprint) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString a = QStringLiteral("aaaaaaaaaaaaaaaa");
    const QString b = QStringLiteral("bbbbbbbbbbbbbbbb");
    const QString c = QStringLiteral("cccccccccccccccc");
    for (const QString &fp : {a, b, c}) {
        Entry e;
        e.fingerprint = fp;
        e.rule = QStringLiteral("ruff");
        ASSERT_TRUE(ants::auditfp::appendEntry(tmp.path(), e));
    }
    QFile f(tmp.path() + QStringLiteral("/.audit_cache/learned-fp.jsonl"));
    const auto appendRaw = [&f](const QByteArray &fp, const QByteArray &extra) {
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Append));
        f.write("{\"fingerprint\":\"" + fp + "\"" + extra + "}\n");
        f.close();
    };
    const auto held = [&tmp] {
        QStringList out;
        for (const Entry &e : ants::auditfp::loadEntries(tmp.path()))
            out << e.fingerprint;
        return out;
    };
    appendRaw("dddddddddddddddd", ",\"revoked\":true");
    EXPECT_EQ(held(), (QStringList{a, b, c})) << "nothing to revoke";
    appendRaw(a.toLatin1(), ",\"revoked\":true");
    EXPECT_EQ(held(), (QStringList{b, c}));
    appendRaw(c.toLatin1(), ",\"reason\":\"new\"");
    EXPECT_EQ(ants::auditfp::loadEntries(tmp.path()).last().reason,
              QStringLiteral("new")) << "a later entry still lands in its place";
    appendRaw(a.toLatin1(), "");
    EXPECT_EQ(held(), (QStringList{b, c, a}));
}

// INV-9 — the GUI and the runner read a tool line with one parser, so a false
// positive learned in the GUI on a path with a space, or on an indented line,
// suppresses in the runner too.
TEST(AuditFpLedger, GuiAndRunnerParseToolLinesAlike) {
    AuditCheck check;
    check.id = QStringLiteral("cppcheck");
    for (const QString &line :
         {QStringLiteral("src/my file.cpp:12:3: warning: bogus thing"),
          QStringLiteral("  src/foo.cpp:42: style: indented finding")}) {
        const QList<Finding> gui = AuditEngine::parseFindings(line, check);
        EXPECT_EQ(gui.size(), 1) << line.toStdString();
        if (gui.size() != 1) continue;  // still report the other line
        EXPECT_FALSE(gui.first().file.startsWith(QLatin1Char(' ')))
            << line.toStdString();
        EXPECT_TRUE(gui.first().file.endsWith(QLatin1String(".cpp")))
            << "the GUI found no file in: " << line.toStdString();

        ants::auditfp::Ledger learned;
        learned.add(ants::auditfp::computeFingerprint(
            gui.first().file, check.id, gui.first().message));
        const auto counts = AuditRunner::internal::parseWithSuppression(
            QStringLiteral("cppcheck"), line, 10, learned);
        EXPECT_EQ(counts.rawCount, 1) << line.toStdString();
        EXPECT_EQ(counts.afterFilterCount, 0)
            << "the runner kept a finding the GUI marked: "
            << line.toStdString();
    }
}
