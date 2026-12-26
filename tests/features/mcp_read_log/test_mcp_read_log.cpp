// Feature-conformance test for the read_log MCP tool (ANTS-1855).
// Behavioural invariants exercise the pure ReadLog::filter helper;
// wiring invariants source-scrape the five registration sites.
// See spec.md + docs/specs/ANTS-1855-read-log-mcp-tool-filter.md.

#include "../../_support/expect.h"
#include "debuglog.h"
#include "readlog.h"
#include "remotecontrol.h"
#include "secretredact.h"

#include <cstdio>
#include <string>

#include <gtest/gtest.h>

#include "claudeintegration.h"
#include "mcpprojection.h"
#include "../../_support/peak_memory.h"
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QScopeGuard>
#include "../../_support/testfiles.h"

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef ANTS_SOURCE_DIR
#error "ANTS_SOURCE_DIR compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

// Write `lines` (each gets a trailing \n) to a fresh file; return path.
QString writeLog(const QTemporaryDir &dir, const QString &name,
                 const QStringList &lines) {
    QString path = dir.path() + "/" + name;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    f.write(lines.join('\n').toUtf8());
    if (!lines.isEmpty()) f.write("\n");
    f.close();
    return path;
}

QStringList linesOf(const QJsonObject &env) {
    QStringList out;
    for (const auto &v : env.value("lines").toArray()) out << v.toString();
    return out;
}

const QStringList kFixture = {
    "[2026-05-25T17:00:00.000] claude  alpha one",
    "[2026-05-25T17:05:00.000] vt      beta two",
    "[2026-05-25T17:10:00.000] claude  gamma three",
    "[2026-05-25T17:15:00.000] vt      delta four",
    "no-timestamp trailing note",
};

}  // namespace

// W1/W2 — wiring across the five registration sites.
TEST(McpReadLog, WiringContract) {
    expect_reset();
    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::stripComments(ants_test::slurpRemoteControl());
    const std::string ciCpp = ants_test::slurpClaudeIntegration();
    const std::string mwCpp = ants_test::stripComments(ants_test::slurpMainWindow());
    const std::string handler = ants_test::slurpFunctionBody(
        rcCpp, "QJsonDocument RemoteControl::cmdReadLog(");
    const std::string schema = ants_test::mcpToolDescriptor(
        ants_test::toolSchemaPiecesText(ciCpp), "read_log");
    const std::string entry = ants_test::regionBetween(
        mwCpp, "registerToolProvider(\"read_log\"", "registerToolProvider(");

    expect(ants_test::contains(rcHdr, "cmdReadLog(const QJsonObject &req)"), "W1 decl",
           "remotecontrol.h missing cmdReadLog declaration");
    expect(ants_test::contains(handler, "ReadLog::filter("),
           "W1 impl", "cmdReadLog must call ReadLog::filter");
    expect(ants_test::contains(handler, "PathValidation::validatePath("),
           "W1 pathvalidation", "cmdReadLog must validate the path arg");
    expect(!schema.empty(), "W1 contract+schema",
           "claudeintegration.cpp missing read_log registration");
    expect(ClaudeIntegration::callerCwdContractFor(QStringLiteral("read_log")) ==
               ClaudeIntegration::CallerCwdContract::Required,
           "W1 Required", "read_log must be callerCwdContractFor → Required");

    const char *props[] = {
        "\"include\"", "\"exclude\"", "\"contains\"", "\"since\"",
        "\"tail\"", "\"max_bytes\"", "\"since_cursor\"", "\"include_input_pty\"",
    };
    for (const char *p : props) {
        char label[64]; std::snprintf(label, sizeof label, "W2 prop %s", p);
        expect(ants_test::contains(schema, p), label, "read_log schema missing a property");
    }
    // ANTS-4524 — `fields=` needs no enrolment now; what read_log is still a
    // member of is the compaction table in mcpprojection.cpp.
    expect(mcp::isDefaultCompactTool(QStringLiteral("read_log")), "W2 compact",
           "mcpprojection.cpp's compaction table must include read_log");
    expect(ants_test::contains(entry, "&RemoteControl::cmdReadLog"), "W2 dispatch",
           "the read_log registration must delegate to cmdReadLog");
    EXPECT_EQ(0, expect_failures());
}

// B-INV-4 — include/exclude regex.
TEST(McpReadLog, IncludeExclude) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeLog(dir, "a.log", kFixture);
    ReadLog::Options o; o.include = "claude"; o.exclude = "gamma";
    const QJsonObject env = ReadLog::filter(p, o);
    ASSERT_TRUE(env.value("ok").toBool());
    const QStringList ls = linesOf(env);
    EXPECT_EQ(ls.size(), 1);                       // claude lines minus gamma
    EXPECT_TRUE(ls.value(0).contains("alpha one"));
}

// B-INV-4 (refusal) — invalid regex → bad_args.
TEST(McpReadLog, BadRegex) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeLog(dir, "a.log", kFixture);
    ReadLog::Options o; o.include = "([unterminated";
    const QJsonObject env = ReadLog::filter(p, o);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString().toStdString(), "bad_args");
}

// B-INV-4 (ANTS-6988) — a pattern over kMaxPatternChars refuses, and a
// pattern runs under PCRE2's match limit: `(a+)+b` backtracks about 2^18
// times on 18 a's before the `|a` branch matches, inside PCRE2's own limit
// but past the 100 000 one the hardening sets, so the line is not kept.
TEST(McpReadLog, PatternIsCappedAndMatchLimited) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeLog(dir, "a.log", {QString(18, QLatin1Char('a')), "ok"});

    ReadLog::Options longPat;
    longPat.exclude = QString(ReadLog::kMaxPatternChars + 1, QLatin1Char('x'));
    const QJsonObject refused = ReadLog::filter(p, longPat);
    EXPECT_FALSE(refused.value("ok").toBool()) << "an over-long pattern was run";
    EXPECT_EQ(refused.value("code").toString().toStdString(), "bad_args");
    longPat.exclude.chop(1);
    EXPECT_TRUE(ReadLog::filter(p, longPat).value("ok").toBool())
        << "a pattern of exactly the cap was refused";

    ReadLog::Options slow; slow.include = "^(?:(a+)+b|a)|^ok";
    const QJsonObject env = ReadLog::filter(p, slow);
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(linesOf(env), QStringList{"ok"})
        << "a match past the match limit ran to completion";
}

// B-INV-5 — contains substring.
TEST(McpReadLog, Contains) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeLog(dir, "a.log", kFixture);
    ReadLog::Options o; o.contains = "beta";
    const QJsonObject env = ReadLog::filter(p, o);
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(linesOf(env).size(), 1);
    EXPECT_TRUE(linesOf(env).value(0).contains("beta two"));
}

// B-INV-6 — since lower bound on the [..] prefix; no-prefix dropped.
TEST(McpReadLog, Since) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeLog(dir, "a.log", kFixture);
    ReadLog::Options o; o.since = "2026-05-25T17:06";
    const QJsonObject env = ReadLog::filter(p, o);
    ASSERT_TRUE(env.value("ok").toBool());
    const QStringList ls = linesOf(env);
    EXPECT_EQ(ls.size(), 2);                       // 17:10 + 17:15; not 17:00/17:05; not the no-prefix line
    EXPECT_TRUE(ls.value(0).contains("gamma three"));
    EXPECT_TRUE(ls.value(1).contains("delta four"));
}

// B-INV-7 — tail clamps + returns last N; matched is full count.
TEST(McpReadLog, TailClamp) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeLog(dir, "a.log", kFixture);
    ReadLog::Options o; o.tail = 2;
    const QJsonObject env = ReadLog::filter(p, o);
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(linesOf(env).size(), 2);
    EXPECT_EQ(env.value("matched").toInt(), kFixture.size());
    EXPECT_TRUE(linesOf(env).value(1).contains("trailing note"));

    // tail:0 is no tail.
    ReadLog::Options none; none.tail = 0;
    EXPECT_EQ(linesOf(ReadLog::filter(p, none)).size(), kFixture.size());

    // Past kMaxTail the tail is clamped to it.
    const int over = ReadLog::kMaxTail + 1;
    QStringList many;
    for (int i = 0; i < over; ++i) many << QStringLiteral("x");
    const QString big = writeLog(dir, "big.log", many);
    ReadLog::Options wide; wide.tail = 2 * ReadLog::kMaxTail;
    wide.maxBytes = ReadLog::kMaxBytesCeiling;
    const QJsonObject clamped = ReadLog::filter(big, wide);
    EXPECT_EQ(linesOf(clamped).size(), ReadLog::kMaxTail);
    EXPECT_EQ(clamped.value("matched").toInt(), over);
}

// B-INV-8 — byte cap drops the OLDEST (newest kept) + truncated.
TEST(McpReadLog, ByteCapDropsOldest) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeLog(dir, "a.log", kFixture);
    // ~45 bytes/line; cap to keep only the last couple.
    ReadLog::Options o; o.maxBytes = 80;
    const QJsonObject env = ReadLog::filter(p, o);
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_TRUE(env.value("truncated").toBool());
    EXPECT_FALSE(env.value("bytes_cap_clamped").toBool());
    ReadLog::Options huge; huge.maxBytes = ReadLog::kMaxBytesCeiling + 1;
    EXPECT_TRUE(ReadLog::filter(p, huge).value("bytes_cap_clamped").toBool());
    const QStringList ls = linesOf(env);
    EXPECT_GE(ls.size(), 1);
    EXPECT_TRUE(ls.last().contains("trailing note"));   // newest kept
    EXPECT_FALSE(ls.join('\n').contains("alpha one"));  // oldest dropped
    EXPECT_GT(env.value("lines_dropped").toInt(), 0);
}

// B-INV-9 — counts present.
TEST(McpReadLog, Counts) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeLog(dir, "a.log", kFixture);
    ReadLog::Options o; o.contains = "claude";
    const QJsonObject env = ReadLog::filter(p, o);
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("scanned").toInt(), kFixture.size());
    EXPECT_EQ(env.value("matched").toInt(), 2);     // two claude lines
}

// B-INV-10 — since_cursor reads only appended bytes; garbage cursor
// soft-falls-back (cursor_stale, not a refusal).
TEST(McpReadLog, SinceCursorIncremental) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeLog(dir, "a.log", kFixture);

    ReadLog::Options first;
    const QJsonObject e1 = ReadLog::filter(p, first);
    ASSERT_TRUE(e1.value("ok").toBool());
    const QString cursor = e1.value("cursor").toString();
    ASSERT_FALSE(cursor.isEmpty());

    // Append one line, then incremental read.
    QFile f(p); ASSERT_TRUE(f.open(QIODevice::Append));
    f.write("[2026-05-25T18:00:00.000] claude  epsilon five\n");
    f.close();

    ReadLog::Options inc; inc.hasSinceCursor = true; inc.sinceCursor = cursor;
    const QJsonObject e2 = ReadLog::filter(p, inc);
    ASSERT_TRUE(e2.value("ok").toBool());
    const QStringList ls = linesOf(e2);
    EXPECT_EQ(ls.size(), 1);
    EXPECT_TRUE(ls.value(0).contains("epsilon five"));

    // Garbage cursor → soft-fallback, full re-read, never a refusal.
    ReadLog::Options bad; bad.hasSinceCursor = true; bad.sinceCursor = "not-a-number";
    const QJsonObject e3 = ReadLog::filter(p, bad);
    EXPECT_TRUE(e3.value("ok").toBool());
    EXPECT_TRUE(e3.value("cursor_stale").toBool());
    EXPECT_GT(linesOf(e3).size(), 1);
}

// B-not_found — unopenable path.
TEST(McpReadLog, NotFound) {
    const QJsonObject env =
        ReadLog::filter("/nonexistent/ants-1855/nope.log", ReadLog::Options{});
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString().toStdString(), "not_found");
}

// B-INV-11 — a line longer than max_bytes is never held whole: it is skipped
// and counted, the lines around it survive, and the cursor passes it. One
// still being written (no newline yet) holds the cursor at its first byte.
TEST(McpReadLog, OversizedLineIsSkippedNotHeld) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QString big(8192, QLatin1Char('x'));
    const QString p = writeLog(d, "big.log", {"before", big, "after"});
    ReadLog::Options o; o.maxBytes = 4096;
    const QJsonObject env = ReadLog::filter(p, o);
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(linesOf(env), (QStringList{"before", "after"}));
    EXPECT_EQ(env.value("lines_oversize_skipped").toInt(), 1);
    EXPECT_TRUE(env.value("truncated").toBool());
    EXPECT_EQ(env.value("cursor").toString().toLongLong(), QFileInfo(p).size());

    const QString q = d.path() + "/partial.log";
    QFile f(q);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("first\n");
    f.write(big.toUtf8());           // no newline: still being written
    f.close();
    const QJsonObject e2 = ReadLog::filter(q, o);
    EXPECT_EQ(linesOf(e2), (QStringList{"first"}));
    EXPECT_EQ(e2.value("cursor").toString().toLongLong(), 6);
}

// B-INV-14 — key-block tracking covers a skipped oversized line too: its
// BEGIN marker still blanks the key body after it, and its END marker
// still closes a block. Each marker straddles a piece boundary of the
// drain, and is split in this source so the secret scan skips it.
TEST(McpReadLog, OversizedLineStillTracksKeyBlocks) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QString kind = QStringLiteral("RSA PRIVATE") + QStringLiteral(" KEY-----");
    const QString big(8180, QLatin1Char('x'));
    ReadLog::Options o; o.maxBytes = 4096;

    const QString opens = writeLog(d, "opens.log", {
        big + " -----BEGIN " + kind, "MIIEkeybody", "-----END " + kind, "after"});
    const QJsonObject e1 = ReadLog::filter(opens, o);
    EXPECT_EQ(linesOf(e1), (QStringList{"[REDACTED:private_key]",
                                        "[REDACTED:private_key]", "after"}));

    const QString closes = writeLog(d, "closes.log", {
        "-----BEGIN " + kind, "MIIEkeybody", big + " -----END " + kind, "after"});
    const QJsonObject e2 = ReadLog::filter(closes, o);
    EXPECT_EQ(linesOf(e2), (QStringList{"[REDACTED:private_key]",
                                        "[REDACTED:private_key]", "after"}));
}

// ANTS-7136 — a BEGIN marker longer than the 128-byte carry, split across
// the drain's pieces, still opens the block. With max_bytes 4096 each piece
// is 4097 bytes; the marker starts at byte 3701, so a 600-byte label spans
// two pieces and a 6000-byte one three.
TEST(McpReadLog, OversizedLineLongMarkerSplitAcrossPiecesStillOpens) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QString kind = QStringLiteral("RSA PRIVATE") + QStringLiteral(" KEY-----");
    const QString big(3700, QLatin1Char('x'));
    ReadLog::Options o; o.maxBytes = 4096;
    for (const int label : {600, 6000}) {
        const QString p = writeLog(d, QStringLiteral("long%1.log").arg(label), {
            big + " -----BEGIN " + QString(label, QLatin1Char('A')) + " " + kind,
            "MIIEkeybody", "-----END " + kind, "after"});
        EXPECT_EQ(linesOf(ReadLog::filter(p, o)),
                  (QStringList{"[REDACTED:private_key]",
                               "[REDACTED:private_key]", "after"}))
            << "label " << label;
    }
}

// ANTS-5110 — a line's cost counts its JSON escapes: two lines of 300
// quotes are 606 bytes raw but 1206 serialised, so a 1000-byte cap keeps one.
TEST(McpReadLog, ByteCapCountsJsonEscapes) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QString quotes(300, QLatin1Char('"'));
    const QString p = writeLog(d, "quotes.log", {quotes, quotes});
    ReadLog::Options o; o.maxBytes = 1000;
    const QJsonObject env = ReadLog::filter(p, o);
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("returned").toInt(), 1);
    EXPECT_EQ(env.value("lines_dropped").toInt(), 1);
}

// ANTS-5110 — past its wall-clock budget a scan stops between lines with
// time_budget_exhausted:true, and its cursor resumes exactly where it stopped.
TEST(McpReadLog, TimeBudgetStopsAtALineAndResumes) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    constexpr int kLines = 300000;
    const QString p = d.path() + "/huge.log";
    {
        QFile f(p);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        QByteArray chunk;
        for (int i = 0; i < kLines; ++i) {
            chunk += "line " + QByteArray::number(i) + '\n';
        }
        f.write(chunk);
    }
    ReadLog::Options o; o.timeBudgetMs = 1; o.tail = 1;
    const QJsonObject first = ReadLog::filter(p, o);
    ASSERT_TRUE(first.value("ok").toBool());
    ASSERT_TRUE(first.value("time_budget_exhausted").toBool())
        << "a 300000-line scan finished inside 1 ms, or no budget applies";
    EXPECT_TRUE(first.value("truncated").toBool());
    const int scanned1 = first.value("scanned").toInt();
    EXPECT_LT(scanned1, kLines);

    // The resume must finish in one call, so it gets a budget no runner
    // reaches: under ASan on CI the 5 s default ran out part-way.
    ReadLog::Options rest; rest.tail = 1; rest.timeBudgetMs = 600000;
    rest.hasSinceCursor = true;
    rest.sinceCursor = first.value("cursor").toString();
    const QJsonObject second = ReadLog::filter(p, rest);
    ASSERT_TRUE(second.value("ok").toBool());
    EXPECT_FALSE(second.contains("time_budget_exhausted"));
    EXPECT_EQ(scanned1 + second.value("scanned").toInt(), kLines)
        << "the cursor lost or repeated lines";
    EXPECT_EQ(linesOf(second), (QStringList{"line 299999"}));
}

// B-INV-14 — returned lines are scrubbed of secrets (ANTS-5707): known
// token shapes, private-key blocks a filter or a cursor cuts into, and the
// byte cap re-applied to the longer scrubbed text.
TEST(McpReadLog, Inv14ReturnedLinesAreScrubbed) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString pat = "ghp_" + QString(36, QChar('a'));
    const QString p = writeLog(dir, "s.log", {
        "[2026-10-19T09:00:00.000] claude  push with " + pat,
        "[2026-10-19T09:01:00.000] claude  api_key=hunter2hunter2",
        "[2026-10-19T09:02:00.000] vt      plain line",
    });

    const QJsonObject e = ReadLog::filter(p, ReadLog::Options{});
    ASSERT_TRUE(e.value("ok").toBool());
    const QString all = linesOf(e).join('\n');
    EXPECT_TRUE(all.contains("[REDACTED:github_pat]")) << qPrintable(all);
    EXPECT_TRUE(all.contains("api_key=[REDACTED:generic_secret]")) << qPrintable(all);
    EXPECT_FALSE(all.contains(pat));
    EXPECT_FALSE(all.contains("hunter2hunter2"));
    EXPECT_TRUE(all.contains("plain line"));
    EXPECT_EQ(e.value("redacted").toInt(), 2);

    // Off: raw lines and no `redacted` field.
    ReadLog::Options off; off.redactSecrets = false;
    const QJsonObject raw = ReadLog::filter(p, off);
    EXPECT_TRUE(linesOf(raw).join('\n').contains(pat));
    EXPECT_FALSE(raw.contains("redacted"));

    // A private-key block whose middle lines a filter keeps. The marker is
    // split so the secret scan does not read this source as a key.
    const QString kind = QStringLiteral("RSA PRIVATE") + QStringLiteral(" KEY-----");
    const QStringList key = {
        "[2026-10-19T09:03:00.000] claude  key dump follows",
        "-----BEGIN " + kind,
        "MIIEkeybodyone",
        "MIIEkeybodytwo",
        "-----END " + kind,
        "[2026-10-19T09:04:00.000] claude  after the key",
    };
    const QString k = writeLog(dir, "k.log", key);
    ReadLog::Options mid; mid.contains = "MIIE";
    const QJsonObject em = ReadLog::filter(k, mid);
    EXPECT_EQ(linesOf(em), (QStringList{"[REDACTED:private_key]",
                                        "[REDACTED:private_key]"}));
    EXPECT_EQ(em.value("redacted").toInt(), 2);

    // A since_cursor read starting inside the block returns no key line raw.
    qint64 offset = 0;
    for (int i = 0; i < 3; ++i) offset += key[i].toUtf8().size() + 1;
    ReadLog::Options cut; cut.hasSinceCursor = true;
    cut.sinceCursor = QString::number(offset);
    const QJsonObject ec = ReadLog::filter(k, cut);
    const QStringList cl = linesOf(ec);
    EXPECT_EQ(cl.size(), 3);
    EXPECT_EQ(cl.value(0), "[REDACTED:private_key]");
    EXPECT_EQ(cl.value(1), "[REDACTED:private_key]");
    EXPECT_TRUE(cl.value(2).contains("after the key"));
    EXPECT_FALSE(cl.join('\n').contains("MIIE"));

    // The byte cap counts the scrubbed text: both raw lines fit 40 bytes,
    // their longer scrubbed forms do not, so the oldest is dropped.
    const QString c = writeLog(dir, "c.log",
                               {"api_key=abcdefgh", "api_key=ijklmnop"});
    ReadLog::Options capped; capped.maxBytes = 40;
    const QJsonObject ecap = ReadLog::filter(c, capped);
    EXPECT_EQ(linesOf(ecap), (QStringList{"api_key=[REDACTED:generic_secret]"}));
    EXPECT_EQ(ecap.value("returned").toInt(), 1);
    EXPECT_EQ(ecap.value("lines_dropped").toInt(), 1);
    EXPECT_TRUE(ecap.value("truncated").toBool());
    EXPECT_EQ(ecap.value("redacted").toInt(), 1);

    // cmdReadLog takes the option from the config key on each call.
    const std::string rcCpp = ants_test::slurpRemoteControl();
    EXPECT_TRUE(ants_test::contains(rcCpp, "opts.redactSecrets = rcRedactSecrets()"));
}

// B-INV-11 — only a line LONGER than max_bytes is oversized: one of exactly
// max_bytes is read with its newline and kept.
TEST(McpReadLog, LineOfExactlyMaxBytesIsNotOversized) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    ReadLog::Options o; o.maxBytes = 64;
    const QString exact = writeLog(d, "exact.log", {QString(64, QLatin1Char('x')), "after"});
    const QJsonObject e1 = ReadLog::filter(exact, o);
    ASSERT_TRUE(e1.value("ok").toBool());
    EXPECT_FALSE(e1.contains("lines_oversize_skipped"))
        << "a line of exactly max_bytes was skipped as oversized";
    EXPECT_EQ(e1.value("matched").toInt(), 2);

    const QString longer = writeLog(d, "longer.log", {QString(65, QLatin1Char('x')), "after"});
    const QJsonObject e2 = ReadLog::filter(longer, o);
    EXPECT_EQ(e2.value("lines_oversize_skipped").toInt(), 1);
    EXPECT_EQ(linesOf(e2), (QStringList{"after"}));
}

// B-INV-13 — the budget is checked after every line, so lines that each take
// an include regex a long time to reject cannot run hundreds of lines past it.
TEST(McpReadLog, TimeBudgetHoldsAgainstSlowRegexLines) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    QStringList lines;
    for (int i = 0; i < 300; ++i) lines << QString(22, QLatin1Char('a')) + "!";
    const QString p = writeLog(d, "slow.log", lines);
    ReadLog::Options o; o.include = "^(a+)+$"; o.timeBudgetMs = 1;   // backtracks 2^22 ways
    const QJsonObject env = ReadLog::filter(p, o);
    ASSERT_TRUE(env.value("ok").toBool());
    ASSERT_TRUE(env.value("time_budget_exhausted").toBool());
    EXPECT_LT(env.value("scanned").toInt(), 256)
        << "the budget was checked only every 256 lines";
}

// B-INV-14 — an armoured PGP private key is a key block too: its markers end
// "KEY BLOCK-----". Split so the secret scan does not read this source as a key.
TEST(McpReadLog, PgpPrivateKeyBlockIsRedacted) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QString kind = QStringLiteral("PGP PRIVATE") + QStringLiteral(" KEY BLOCK-----");
    const QStringList key = {"before", "-----BEGIN " + kind, "lQOYBGkeybodyone",
                             "=abcd", "-----END " + kind, "after"};
    const QString p = writeLog(d, "pgp.log", key);
    const QStringList got = linesOf(ReadLog::filter(p, ReadLog::Options{}));
    ASSERT_EQ(got.size(), key.size());
    EXPECT_EQ(got.first(), "before");
    EXPECT_EQ(got.last(), "after");
    for (int i = 1; i < 5; ++i)
        EXPECT_EQ(got[i], "[REDACTED:private_key]") << "line " << i << " was returned raw";

    // scrub() and scrubCutPemHead() know the marker too.
    EXPECT_FALSE(SecretRedact::scrub(key.join('\n')).text.contains("lQOYBGkeybodyone"));
    QString cut = key.mid(2).join('\n');
    EXPECT_EQ(SecretRedact::scrubCutPemHead(cut), 1);
    EXPECT_FALSE(cut.contains("lQOYBGkeybodyone"));
}

// B-INV-14 (ANTS-7138) — a key-block marker in a markdown inline code span is
// prose: a quoted BEGIN opens no block, a quoted END neither closes a real
// block nor settles a since_cursor slice as having begun inside one. A
// backtick only before the marker is no span, so that marker still counts.
TEST(McpReadLog, Ants7138MarkerInInlineCodeIsProse) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QString key = QStringLiteral("[REDACTED:private_key]");
    const QString pgp = QStringLiteral("PGP PRIVATE") + QStringLiteral(" KEY BLOCK-----");
    const QString rsa = QStringLiteral("RSA PRIVATE") + QStringLiteral(" KEY-----");
    const QStringList log = {
        "armour opens with `-----BEGIN " + pgp + "` in a doc",
        "later prose",
        "-----BEGIN " + rsa,
        "MIIEkeybodyone",
        "see `-----END " + rsa + "` here",
        "MIIEkeybodytwo",
        "-----END " + rsa,
        "after",
        "a stray ` then -----BEGIN " + rsa,
        "MIIEkeybodythree",
    };
    const QString p = writeLog(d, "q.log", log);
    EXPECT_EQ(linesOf(ReadLog::filter(p, ReadLog::Options{})),
              (QStringList{log[0], "later prose", key, key, key, key, key,
                           "after", key, key}));

    // A slice whose first marker is a quoted END began outside any block.
    const QString s = writeLog(d, "s.log",
                               {"head", "see `-----END " + rsa + "` here", "plain"});
    ReadLog::Options from; from.hasSinceCursor = true;
    from.sinceCursor = QStringLiteral("5");   // past "head\n"
    EXPECT_EQ(linesOf(ReadLog::filter(s, from)),
              (QStringList{"see `-----END " + rsa + "` here", "plain"}));
}

// B-INV-14 (ANTS-7146) — a line's last key-block marker decides whether a
// block is open after it. Outside a block, BEGIN..END..BEGIN opens one, so
// the body after it is blanked; inside, END..BEGIN..END closes it, so the
// line after it reads verbatim. On a short line, on a skipped oversized
// line (max_bytes 4096, its markers straddling two pieces), and on the line
// that settles a since_cursor slice as having begun inside a block.
TEST(McpReadLog, Ants7146LastKeyMarkerDecidesTheBlock) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QString key = QStringLiteral("[REDACTED:private_key]");
    const QString kind = QStringLiteral("RSA PRIVATE") + QStringLiteral(" KEY-----");
    const QString begin = "-----BEGIN " + kind;
    const QString end = "-----END " + kind;
    const QString reopen = begin + " MIIEold " + end + " " + begin;
    const QString reclose = end + " " + begin + " MIIEnew " + end;

    const QString opens = writeLog(d, "opens.log", {reopen, "MIIEkeybodyone", end, "after"});
    EXPECT_EQ(linesOf(ReadLog::filter(opens, ReadLog::Options{})),
              (QStringList{key, key, key, "after"}));
    const QString closes = writeLog(d, "closes.log", {begin, "MIIEkeybodytwo", reclose, "after"});
    EXPECT_EQ(linesOf(ReadLog::filter(closes, ReadLog::Options{})),
              (QStringList{key, key, key, "after"}));

    const QString big(8180, QLatin1Char('x'));
    ReadLog::Options o; o.maxBytes = 4096;
    const QString bigOpens = writeLog(d, "big_opens.log",
                                      {big + " " + reopen, "MIIEkeybodyone", end, "after"});
    EXPECT_EQ(linesOf(ReadLog::filter(bigOpens, o)), (QStringList{key, key, "after"}))
        << "an oversized BEGIN..END..BEGIN line must leave the block open";
    const QString bigCloses = writeLog(d, "big_closes.log",
                                       {begin, "MIIEkeybodytwo", big + " " + reclose, "after"});
    EXPECT_EQ(linesOf(ReadLog::filter(bigCloses, o)), (QStringList{key, key, "after"}))
        << "an oversized END..BEGIN..END line must leave the block closed";

    const QString slice = writeLog(d, "slice.log", {"head", "MIIEkeybodythree", reclose, "after"});
    ReadLog::Options from; from.hasSinceCursor = true;
    from.sinceCursor = QStringLiteral("5");   // past "head\n"
    EXPECT_EQ(linesOf(ReadLog::filter(slice, from)), (QStringList{key, key, "after"}))
        << "a slice settled by END..BEGIN..END must leave the block closed";
}

// B-INV-14 (ANTS-7147) — on a skipped oversized line too, a key-block marker
// in an inline code span is prose: a quoted BEGIN opens no block and a quoted
// END does not close a real one. A backtick only before the marker is no
// span, so that marker still opens a block.
TEST(McpReadLog, Ants7147QuotedMarkerOnAnOversizedLineIsProse) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QString key = QStringLiteral("[REDACTED:private_key]");
    const QString kind = QStringLiteral("RSA PRIVATE") + QStringLiteral(" KEY-----");
    const QString big(8180, QLatin1Char('x'));
    ReadLog::Options o; o.maxBytes = 4096;

    const QString opens = writeLog(d, "q_opens.log",
                                   {big + " see `-----BEGIN " + kind + "` here", "later prose"});
    EXPECT_EQ(linesOf(ReadLog::filter(opens, o)), (QStringList{"later prose"}))
        << "a quoted BEGIN on an oversized line opened a block";

    const QString closes = writeLog(d, "q_closes.log", {
        "-----BEGIN " + kind, "MIIEkeybodyone", big + " see `-----END " + kind + "` here",
        "MIIEkeybodytwo", "-----END " + kind, "after"});
    EXPECT_EQ(linesOf(ReadLog::filter(closes, o)), (QStringList{key, key, key, key, "after"}))
        << "a quoted END on an oversized line closed a real block";

    const QString stray = writeLog(d, "q_stray.log",
                                   {big + " a stray ` then -----BEGIN " + kind, "MIIEkeybodythree"});
    EXPECT_EQ(linesOf(ReadLog::filter(stray, o)), (QStringList{key}))
        << "a BEGIN after a lone backtick must still open a block";
}

// B-INV-14 (ANTS-7152) — an oversized line packed with key-block markers is
// classified from a bounded copy of them: a 32 MiB such line must not raise
// peak memory past 16 MiB, and a packed line ending in BEGIN keeps the block
// open.
TEST(McpReadLog, Ants7152LinePackedWithKeyMarkersStaysBounded) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QByteArray kind = QByteArray("RSA PRIVATE") + " KEY-----";
    const QByteArray begin = "-----BEGIN " + kind;
    const QByteArray end = "-----END " + kind;
    const QString key = QStringLiteral("[REDACTED:private_key]");
    const auto write = [&](const QString &name, qint64 size) {
        const QString path = d.path() + "/" + name;
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return QString();
        const QByteArray pair = end + " " + begin + " ";
        f.write(begin + "\nb3BlbnNzaC1r\n");
        for (qint64 n = 0; n < size; n += pair.size()) f.write(pair);
        f.write("\nZXktdjEAAAAA\n" + end + "\nafter\n");
        return path;
    };
    ReadLog::Options o; o.maxBytes = 4096;
    const QStringList want = {key, key, key, key, "after"};
    const QString small = write("small.log", 200000);
    ASSERT_FALSE(small.isEmpty());
    EXPECT_EQ(linesOf(ReadLog::filter(small, o)), want)
        << "a packed line ending in BEGIN keeps the block open";
#ifndef ANTS_TEST_UNDER_ASAN
    const QString big = write("big.log", qint64(32) * 1024 * 1024);
    ASSERT_FALSE(big.isEmpty());
    const int grew = ants_test::peakGrowthMiB([&] {
        return linesOf(ReadLog::filter(big, o)) == want;
    });
    EXPECT_NE(grew, 251) << "the packed line must still redact";
    EXPECT_GE(grew, 0) << "fork failed";
    EXPECT_LE(grew, 16) << "peak memory grew " << grew << " MiB reading a 32 MiB line";
#endif
}

// ANTS-7153 — unquotedMarker counts backticks in one pass. It re-counted them
// from the line start for every quoted match, so a long line of quoted key
// markers cost time growing with the square of its length. 30,000 quoted
// markers, then a bare one: the bare one is found, well inside a second.
TEST(McpReadLog, Ants7153UnquotedMarkerIsOnePass) {
    const QRegularExpression re(QStringLiteral("-----BEGIN [^\\-\\n]*PRIVATE KEY-----"));
    const QString marker = QStringLiteral("-----BEGIN RSA PRIVATE") + QStringLiteral(" KEY-----");
    const QString quoted = QLatin1Char('`') + marker + QStringLiteral("` ");
    QString line;
    for (int i = 0; i < 30000; ++i) line += quoted;
    const qsizetype bareAt = line.size();
    line += marker + QStringLiteral(" `tail`");

    QElapsedTimer t;
    t.start();
    const QRegularExpressionMatch m = SecretRedact::unquotedMarker(re, line);
    const qint64 ms = t.elapsed();
    ASSERT_TRUE(m.hasMatch());
    EXPECT_EQ(m.capturedStart(), bareAt);
    EXPECT_LT(ms, 1000) << "unquotedMarker took " << ms << " ms on a "
                        << line.size() << "-character line";
}

// B-INV-15 (ANTS-6632) — the input and pty categories, which can hold typed
// passwords, are left out when omitInputPty is set and counted in
// input_pty_omitted. A line that only mentions "input" is kept.
TEST(McpReadLog, Ants6632InputPtyLinesAreLeftOut) {
    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QStringList log = {
        "[2026-11-27T10:00:00.000] input     char 'h' 'u' 'n' 't' 'e' 'r' '2'",
        "[2026-11-27T10:00:01.000] pty       read 9 bytes: hunter2\\r",
        "[2026-11-27T10:00:02.000] claude    input box focused",
    };
    const QString p = writeLog(d, "debug.log", log);
    ReadLog::Options omit; omit.omitInputPty = true;
    const QJsonObject env = ReadLog::filter(p, omit);
    EXPECT_EQ(linesOf(env), QStringList{log.last()});
    EXPECT_EQ(env.value("input_pty_omitted").toInt(), 2);
    EXPECT_EQ(env.value("scanned").toInt(), 3);

    const QJsonObject all = ReadLog::filter(p, ReadLog::Options{});
    EXPECT_EQ(linesOf(all), log);
    EXPECT_FALSE(all.contains("input_pty_omitted"));
}

// B-INV-15 (ANTS-6632) — through cmdReadLog: a default read of the debug log
// leaves the input line out; include_input_pty:true returns it.
TEST(McpReadLog, Ants6632DebugLogDefaultOmitsInputLines) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_DATA_HOME", QDir(tmp.path()).filePath("data").toUtf8());
    guard.setEnv("XDG_CONFIG_HOME", QDir(tmp.path()).filePath("config").toUtf8());
    const QString logPath = DebugLog::logFilePath();
    ASSERT_TRUE(logPath.startsWith(tmp.path())) << logPath.toStdString();
    ASSERT_TRUE(QDir().mkpath(QFileInfo(logPath).path()));
    const QString inputLine =
        "[2026-11-27T10:00:00.000] input     char 'h' 'u' 'n' 't' 'e' 'r' '2'";
    const QString normalLine = "[2026-11-27T10:00:01.000] claude    state idle";
    {
        QFile f(logPath);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write((inputLine + "\n" + normalLine + "\n").toUtf8());
    }

    RemoteControl rc(nullptr);
    const QJsonObject def = rc.cmdReadLog(QJsonObject{}).object();
    ASSERT_TRUE(def.value("ok").toBool()) << def.value("error").toString().toStdString();
    EXPECT_EQ(linesOf(def), QStringList{normalLine});
    EXPECT_EQ(def.value("input_pty_omitted").toInt(), 1);

    const QJsonObject asked =
        rc.cmdReadLog(QJsonObject{{"include_input_pty", true}}).object();
    EXPECT_EQ(linesOf(asked), (QStringList{inputLine, normalLine}));
}

// B-INV-15 (ANTS-8022) — lines DebugLog itself writes are recognised: a change
// to its line layout that readlog.cpp does not follow would show typed text.
TEST(McpReadLog, Ants8022LinesDebugLogWritesAreRecognised) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_DATA_HOME", tmp.path().toUtf8());
    ASSERT_TRUE(DebugLog::logFilePath().startsWith(tmp.path()));
    const quint32 before = DebugLog::active();
    const auto restore = qScopeGuard([before] { DebugLog::setActive(before); });
    DebugLog::setActive(0);
    DebugLog::setActive(DebugLog::Input | DebugLog::Pty | DebugLog::Claude);
    DebugLog::write(DebugLog::Input, QStringLiteral("typed-one"));
    DebugLog::write(DebugLog::Pty, QStringLiteral("typed-two"));
    DebugLog::write(DebugLog::Claude, QStringLiteral("kept"));
    DebugLog::setActive(0);

    ReadLog::Options omit; omit.omitInputPty = true;
    const QJsonObject env = ReadLog::filter(DebugLog::logFilePath(), omit);
    EXPECT_EQ(env.value("input_pty_omitted").toInt(), 2);
    const QString shown = linesOf(env).join(QLatin1Char('\n'));
    EXPECT_FALSE(shown.contains(QStringLiteral("typed-"))) << shown.toStdString();
    EXPECT_TRUE(shown.contains(QStringLiteral("kept"))) << shown.toStdString();
}

// B-INV-16 (ANTS-6642) — when the default debug log is not a regular file,
// the refusal names the log's path; it used to name the empty `path` argument.
TEST(McpReadLog, Ants6642NonRegularDebugLogRefusalNamesThePath) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    guard.setEnv("XDG_DATA_HOME", QDir(tmp.path()).filePath("data").toUtf8());
    guard.setEnv("XDG_CONFIG_HOME", QDir(tmp.path()).filePath("config").toUtf8());
    const QString logPath = DebugLog::logFilePath();
    ASSERT_TRUE(logPath.startsWith(tmp.path())) << logPath.toStdString();
    ASSERT_TRUE(QDir().mkpath(logPath));   // a directory where the log goes

    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdReadLog(QJsonObject{}).object();
    EXPECT_EQ(out.value("code").toString(), QStringLiteral("bad_path"));
    EXPECT_TRUE(out.value("error").toString().contains(logPath))
        << out.value("error").toString().toStdString();
}

// ANTS-7444 — the private-key marker pattern is typed once, in secretredact.h,
// and mcp_tool_info uses mcp::refusal rather than a private copy.
TEST(McpReadLog, Ants7444KeyMarkerPatternHasOneDefinition) {
    const std::string src = std::string(ANTS_SOURCE_DIR) + "/src/";
    for (const char *name : {"readlog.cpp", "readregion.cpp", "secretredact.h"}) {
        const std::string text = ants_test::slurpFile(src + name);
        ASSERT_FALSE(text.empty()) << name;
        EXPECT_EQ(text.find("-----BEGIN [^"), std::string::npos) << name;
        EXPECT_EQ(text.find("-----END [^"), std::string::npos) << name;
    }
    const std::string redact = ants_test::slurpFile(src + "secretredact.h");
    const std::size_t first = redact.find("-----%1 [^");
    ASSERT_NE(first, std::string::npos);
    EXPECT_EQ(redact.find("-----%1 [^", first + 1), std::string::npos);
    EXPECT_EQ(ants_test::slurpFile(src + "mcptoolinfo.cpp").find("QJsonObject refusal("),
              std::string::npos);
}
