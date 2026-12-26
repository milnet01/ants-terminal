// Feature-conformance test for the spec_log MCP tool (ANTS-1963).
// Drives the pure SpecLog transforms directly + cmdSpecLog (caller_cwd
// canonical root, m_main-independent). See spec.md + docs/specs/ANTS-1963-spec-log-mcp-tool-write.md.

#include "speclog.h"
#include "remotecontrol.h"

#include <gtest/gtest.h>
#include <algorithm>
#include <iterator>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include "../../_support/testfiles.h"

namespace {

// Seed a project root with docs/specs/<id>.md containing `body`.
QString seedSpec(const QTemporaryDir &dir, const QString &id,
                 const QString &body) {
    const QString rel = "docs/specs";
    QDir(dir.path()).mkpath(rel);
    QString path = dir.path() + "/" + rel + "/" + id + ".md";
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    f.write(body.toUtf8());
    f.close();
    return path;
}

const char *kSpec =
    "# ANTS-9999 — Sample spec\n"
    "\n"
    "**Status:** spec draft (2026-06-03).\n"
    "**Kind:** implement.\n"
    "\n"
    "## 3. Invariants\n"
    "\n"
    "- **INV-1** — first invariant. *Test:* T1.\n"
    "- **INV-2** — second invariant. *Test:* T2.\n"
    "\n"
    "## 8. Cold-eyes loop log\n"
    "\n"
    "- **Loop 1 (2026-06-03)** — initial pass.\n";

// ANTS-3785 — a WRAPPED Status field, the shape 49 of 172 specs in this
// corpus carry. Modelled on docs/specs/ANTS-3766-roadmap-migration-archives.md:
// opener + 3 continuation lines, terminated by `**Kind:**` with NO blank line,
// and an inline `**Split at loop 4:**` bold run inside the value (INV-9).
const char *kWrappedSpec =
    "# ANTS-9998 — Wrapped status spec\n"
    "\n"
    "**Status:** shipped (2026-08-01). **Split at loop 4:** the persistence "
    "half is\n"
    "[ANTS-3782](ANTS-3782-roadmap-section-provenance.md), which shipped in "
    "the\n"
    "same change; this document is the read half.\n"
    "**Kind:** implement.\n"
    "**Source:** ROADMAP.md ANTS-9998.\n"
    "\n"
    "## 1. Problem\n"
    "\n"
    "body.\n";

// Count of lines matching a prefix, for the orphan assertions below.
int countLinesStartingWith(const QString &text, const QString &prefix) {
    int n = 0;
    const auto lines = text.split(QLatin1Char('\n'));
    for (const QString &l : lines)
        if (l.startsWith(prefix)) ++n;
    return n;
}

}  // namespace

// ANTS-3785 INV-4 — setStatus replaces the field's WHOLE extent, so no
// continuation line survives the write. Against pre-fix code this FAILS:
// only the opener is replaced and the three continuation lines are orphaned
// as a stray paragraph, while the verb still reports ok.
TEST(McpSpecLog, SetStatusReplacesWholeWrappedExtent) {
    const SpecLog::EditResult r =
        SpecLog::setStatus(QString::fromUtf8(kWrappedSpec),
                           QStringLiteral("accepted (2026-08-02)"));
    ASSERT_TRUE(r.ok) << r.code.toStdString();

    EXPECT_EQ(countLinesStartingWith(r.content, QStringLiteral("**Status:**")), 1)
        << "exactly one Status line must survive";
    EXPECT_TRUE(r.content.contains("**Status:** accepted (2026-08-02)"));

    // The orphan signature: any continuation fragment left behind.
    EXPECT_FALSE(r.content.contains("[ANTS-3782]"))
        << "continuation line 1 orphaned";
    EXPECT_FALSE(r.content.contains("same change; this document is the read half."))
        << "continuation line 3 orphaned";
    EXPECT_FALSE(r.content.contains("Split at loop 4"))
        << "the inline bold run belonged to the replaced value";

    // **Kind:** is the very next line, with nothing wedged between.
    const auto lines = r.content.split(QLatin1Char('\n'));
    const int statusIdx = static_cast<int>(
        std::distance(lines.cbegin(),
                      std::find_if(lines.cbegin(), lines.cend(),
                                   [](const QString &l) {
                                       return l.startsWith("**Status:**");
                                   })));
    ASSERT_LT(statusIdx + 1, lines.size());
    EXPECT_EQ(lines.at(statusIdx + 1), QStringLiteral("**Kind:** implement."));

    // INV-5 — the returned line is 1-based and names the Status line.
    EXPECT_EQ(r.line, statusIdx + 1);
}

// ANTS-3785 INV-5 — bytes outside the field are untouched and the trailing
// newline is preserved exactly.
TEST(McpSpecLog, SetStatusWrappedPreservesSurroundingBytes) {
    const QString before = QString::fromUtf8(kWrappedSpec);
    const SpecLog::EditResult r =
        SpecLog::setStatus(before, QStringLiteral("accepted (2026-08-02)"));
    ASSERT_TRUE(r.ok);

    EXPECT_TRUE(r.content.startsWith("# ANTS-9998 — Wrapped status spec\n\n"))
        << "head bytes before the field must be identical";
    EXPECT_TRUE(r.content.endsWith("## 1. Problem\n\nbody.\n"))
        << "tail bytes after the field must be identical";
    EXPECT_TRUE(r.content.contains("**Source:** ROADMAP.md ANTS-9998."));
    EXPECT_TRUE(r.content.endsWith(QLatin1Char('\n')));
}

// ANTS-3785 INV-10 — the search is bounded to the header block, so a
// **Status:** line inside a fenced example below the first `## ` heading is
// never matched and the refusal still fires. Against an unbounded scan this
// FAILS: the fenced line is rewritten and the verb returns ok.
TEST(McpSpecLog, SetStatusIgnoresFencedStatusBelowHeaderBlock) {
    const QString doc = QStringLiteral(
        "# ANTS-9997 — No header status\n"
        "\n"
        "**Kind:** doc.\n"
        "\n"
        "## 3. Header block\n"
        "\n"
        "```\n"
        "**Status:** spec draft (YYYY-MM-DD).\n"
        "```\n");
    const SpecLog::EditResult r =
        SpecLog::setStatus(doc, QStringLiteral("accepted"));
    // ANTS-5690 — the field goes into the header block, never the example.
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_TRUE(r.content.contains(
        QStringLiteral("**Kind:** doc.\n**Status:** accepted\n\n## 3.")))
        << r.content.toStdString();
    EXPECT_TRUE(r.content.contains(QStringLiteral("**Status:** spec draft (YYYY-MM-DD).")))
        << "a fenced example is not this document's Status";
}

// T1 (pure) — set_status rewrites the Status field and nothing else. (Its
// fixture's Status is single-line; the wrapped case is covered below.)
TEST(McpSpecLog, SetStatusPure) {
    const SpecLog::EditResult r =
        SpecLog::setStatus(QString::fromUtf8(kSpec),
                           QStringLiteral("accepted (2026-06-04)"));
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.content.contains("**Status:** accepted (2026-06-04)"));
    EXPECT_FALSE(r.content.contains("spec draft"));
    EXPECT_TRUE(r.content.contains("**Kind:** implement."));  // untouched
    EXPECT_GT(r.line, 0);
}

// T13 (ANTS-4114, pure) — set_status reports the value it REPLACED. The verb
// imposes no Status vocabulary (the caller's string is written verbatim), so
// the replaced value is the only evidence of the project's own vocabulary,
// and without it a wrong value surfaces at the project's lint gate minutes
// later instead of at the call.
TEST(McpSpecLog, SetStatusPureReportsPreviousValue) {
    const SpecLog::EditResult r =
        SpecLog::setStatus(QString::fromUtf8(kSpec),
                           QStringLiteral("accepted (2026-06-04)"));
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.previousValue, QStringLiteral("spec draft (2026-06-03)."));
}

// T13 (ANTS-4114, pure) — a WRAPPED Status reports its whole extent, joined,
// not just the opener. Reporting the opener alone would misrepresent the
// vocabulary of exactly the specs (49 of 172) whose Status carries history.
TEST(McpSpecLog, SetStatusPreviousValueJoinsWrappedExtent) {
    const SpecLog::EditResult r =
        SpecLog::setStatus(QString::fromUtf8(kWrappedSpec),
                           QStringLiteral("accepted (2026-08-02)"));
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.previousValue.startsWith(
        QStringLiteral("shipped (2026-08-01). **Split at loop 4:**")));
    EXPECT_TRUE(r.previousValue.endsWith(
        QStringLiteral("this document is the read half.")))
        << "the continuation lines belong to the replaced value";
    EXPECT_FALSE(r.previousValue.contains(QLatin1Char('\n')))
        << "the extent is space-joined, one line";
}

// T1 (refusal) — neither a title nor a header field → unrecognised_format.
TEST(McpSpecLog, SetStatusNoLine) {
    const SpecLog::EditResult r =
        SpecLog::setStatus(QStringLiteral("body only.\n"),
                           QStringLiteral("accepted"));
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.code, "unrecognised_format");
}

// T3 (pure) — append_inv appends at the end of Invariants, with *Test:*.
TEST(McpSpecLog, AppendInvPure) {
    const SpecLog::EditResult r =
        SpecLog::appendInv(QString::fromUtf8(kSpec), QStringLiteral("INV-3"),
                           QStringLiteral("third invariant"),
                           QStringLiteral("T3"));
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.content.contains(
        "- **INV-3** — third invariant.\n  *Test:* T3.\n"));
    // Existing INVs unchanged + not renumbered.
    EXPECT_TRUE(r.content.contains("- **INV-1** — first invariant."));
    EXPECT_TRUE(r.content.contains("- **INV-2** — second invariant."));
    // New bullet sits inside the Invariants section, before loop log.
    const int invIdx = r.content.indexOf("**INV-3**");
    const int logIdx = r.content.indexOf("Cold-eyes loop log");
    EXPECT_GT(invIdx, 0);
    EXPECT_LT(invIdx, logIdx) << "INV-3 must land before the next section";
}

// T22 (ANTS-6833) — a body and test the caller already closed, the test
// naming its own *Test:* and carrying a *Breaks when:* line, come out in the
// specs' shape: each clause on its own indented line, no doubled full stop.
TEST(McpSpecLog, Ants6833AppendInvTestClauseOnItsOwnLine) {
    const SpecLog::EditResult r = SpecLog::appendInv(
        QString::fromUtf8(kSpec), QStringLiteral("INV-3"),
        QStringLiteral("a revived helper runs (ANTS-6832)."),
        QStringLiteral("*Test:* `T3`.\n  *Breaks when:* it stays ended."));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_TRUE(r.content.contains(
        "- **INV-3** — a revived helper runs (ANTS-6832).\n"
        "  *Test:* `T3`.\n"
        "  *Breaks when:* it stays ended.\n"))
        << r.content.toStdString();
    EXPECT_FALSE(r.content.contains(QStringLiteral("..")));
    EXPECT_EQ(r.content.count(QStringLiteral("*Test:* `T3`")), 1);
}

// T4 — duplicate / malformed inv_id → bad_args.
TEST(McpSpecLog, AppendInvRefusals) {
    const SpecLog::EditResult dup =
        SpecLog::appendInv(QString::fromUtf8(kSpec), QStringLiteral("INV-2"),
                           QStringLiteral("dup"), QString());
    EXPECT_FALSE(dup.ok);
    EXPECT_EQ(dup.code, "bad_args");

    // No Invariants section → unrecognised_format.
    const SpecLog::EditResult none =
        SpecLog::appendInv(QStringLiteral("# T\n\nbody.\n"),
                           QStringLiteral("INV-1"),
                           QStringLiteral("x"), QString());
    EXPECT_FALSE(none.ok);
    EXPECT_EQ(none.code, "unrecognised_format");
}

// T2 (pure) — append_loop appends at the end of an existing section.
TEST(McpSpecLog, AppendLoopPure) {
    const SpecLog::EditResult r =
        SpecLog::appendLoop(QString::fromUtf8(kSpec),
                            QStringLiteral("Loop 2 (2026-06-04)"),
                            QStringLiteral("second pass, clean."));
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.content.contains(
        "- **Loop 2 (2026-06-04)** — second pass, clean."));
    EXPECT_TRUE(r.content.contains("- **Loop 1 (2026-06-03)** — initial"));
    EXPECT_GT(r.line, 0);
}

// T5 — append_loop on a spec with no loop-log section creates it at EOF.
TEST(McpSpecLog, AppendLoopCreatesSection) {
    const QString noLog =
        QStringLiteral("# T\n\n**Status:** draft.\n\n## 3. Invariants\n\n"
                       "- **INV-1** — x. *Test:* T1.\n");
    const SpecLog::EditResult r =
        SpecLog::appendLoop(noLog, QStringLiteral("Loop 1 (2026-06-04)"),
                            QStringLiteral("first."));
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.content.contains("## Cold-eyes loop log"));
    EXPECT_TRUE(r.content.contains("- **Loop 1 (2026-06-04)** — first."));
    // Heading + bullet at EOF, after the Invariants section.
    EXPECT_GT(r.content.indexOf("Cold-eyes loop log"),
              r.content.indexOf("Invariants"));
}

// T8 — fenced `## ` inside a section is not a premature boundary.
TEST(McpSpecLog, FencedHeadingSafety) {
    const QString spec = QStringLiteral(
        "# T\n\n**Status:** d.\n\n## 3. Invariants\n\n"
        "- **INV-1** — x. *Test:* T1.\n\n"
        "```\n## Not A Section\n```\n\n"
        "- **INV-2** — y. *Test:* T2.\n\n"
        "## 8. Cold-eyes loop log\n\n"
        "- **Loop 1** — p.\n");
    const SpecLog::EditResult r =
        SpecLog::appendInv(spec, QStringLiteral("INV-3"),
                           QStringLiteral("z"), QStringLiteral("T3"));
    ASSERT_TRUE(r.ok);
    // INV-3 must land after INV-2 (the section did NOT end at the fenced
    // "## Not A Section") and before the loop-log section.
    const int inv2 = r.content.indexOf("**INV-2**");
    const int inv3 = r.content.indexOf("**INV-3**");
    const int log  = r.content.indexOf("Cold-eyes loop log");
    EXPECT_GT(inv3, inv2);
    EXPECT_LT(inv3, log);
}

// T8b — a fence nested in a list item. Its opener is indented past the
// top-level limit and its closer is not, so a top-level-only walk reads the
// closer as an opener and hides every heading after it.
TEST(McpSpecLog, ListNestedFenceDoesNotHideNextSection) {
    const QString spec = QStringLiteral(
        "# T\n\n**Status:** d.\n\n## 3. Invariants\n\n"
        "- **INV-1** — x. *Test:* T1.\n"
        "- an item with a sample:\n\n"
        "     ```\n     sample\n  ```\n\n"
        "## 4. Next\n\nbody.\n");
    const SpecLog::EditResult r =
        SpecLog::appendInv(spec, QStringLiteral("INV-2"),
                           QStringLiteral("y"), QStringLiteral("T2"));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_LT(r.content.indexOf("**INV-2**"), r.content.indexOf("## 4. Next"))
        << "INV-2 must land inside Invariants, not after the next section";
}

// T1/T10 (handler) — set_status via cmdSpecLog routes by id + envelope.
TEST(McpSpecLog, HandlerSetStatus) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedSpec(dir, "ANTS-9999", QString::fromUtf8(kSpec));
    ASSERT_FALSE(p.isEmpty());

    const qint64 sizeBefore = QFileInfo(p).size();

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = dir.path();
    req["id"] = "ANTS-9999";
    req["op"] = "set_status";
    req["status"] = "accepted (2026-06-04)";
    const QJsonObject env = rc.cmdSpecLog(req).object();
    ASSERT_TRUE(env.value("ok").toBool()) << "set_status should succeed";
    EXPECT_EQ(env.value("op").toString(), "set_status");
    EXPECT_EQ(env.value("id").toString(), "ANTS-9999");
    EXPECT_EQ(env.value("path").toString(), "docs/specs/ANTS-9999.md");
    EXPECT_GT(env.value("line").toInt(), 0);
    EXPECT_TRUE(QString::fromUtf8(ants_test::slurpBytes(p)).contains(
        "**Status:** accepted (2026-06-04)"));

    // ANTS-4114 — the envelope names the value that was replaced, so a caller
    // writing a value the project's own standard rejects sees the mismatch
    // here rather than at the project's lint gate.
    EXPECT_EQ(env.value("previous_status").toString(),
              "spec draft (2026-06-03).");

    // ANTS-3724 — bytes_written is the ADDED-bytes delta, file_bytes the whole
    // file (parity with roadmap_log/changelog_log). The old `bytes_written > 0`
    // assertion could not distinguish the two, and is wrong here besides: this
    // set_status swaps a longer status for a shorter one, so the honest delta
    // is NEGATIVE. Pin both against the file on disk.
    const qint64 sizeAfter = QFileInfo(p).size();
    EXPECT_EQ(env.value("file_bytes").toInteger(), sizeAfter);
    EXPECT_EQ(env.value("bytes_written").toInteger(), sizeAfter - sizeBefore);
    EXPECT_LT(env.value("bytes_written").toInteger(), 0)
        << "shorter replacement status must report a negative delta, not the "
           "whole-file size";
}

// T6 — refusals.
TEST(McpSpecLog, Refusals) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir, "ANTS-9999", QString::fromUtf8(kSpec));
    RemoteControl rc(nullptr);
    auto base = [&]() {
        QJsonObject r; r["caller_cwd"] = dir.path(); return r;
    };

    // bad op → bad_mode (id valid + file present).
    { QJsonObject r = base(); r["id"] = "ANTS-9999"; r["op"] = "weird";
      EXPECT_EQ(rc.cmdSpecLog(r).object().value("code").toString(),
                "bad_mode"); }
    // malformed id → bad_id.
    { QJsonObject r = base(); r["id"] = "NOTANID"; r["op"] = "set_status";
      r["status"] = "x";
      EXPECT_EQ(rc.cmdSpecLog(r).object().value("code").toString(),
                "bad_id"); }
    // path traversal → bad_path.
    { QJsonObject r = base(); r["path"] = "../x"; r["op"] = "set_status";
      r["status"] = "x";
      EXPECT_EQ(rc.cmdSpecLog(r).object().value("code").toString(),
                "bad_path"); }
    // neither id nor path → bad_id.
    { QJsonObject r = base(); r["op"] = "set_status"; r["status"] = "x";
      EXPECT_EQ(rc.cmdSpecLog(r).object().value("code").toString(),
                "bad_id"); }
    // absent spec file → not_found (distinct from unrecognised_format).
    { QJsonObject r = base(); r["id"] = "ANTS-1234"; r["op"] = "set_status";
      r["status"] = "x";
      EXPECT_EQ(rc.cmdSpecLog(r).object().value("code").toString(),
                "not_found"); }
}

// T7 — atomicity: forced write failure leaves the spec byte-identical.
TEST(McpSpecLog, AtomicWriteFailure) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedSpec(dir, "ANTS-9999", QString::fromUtf8(kSpec));
    const QByteArray before = ants_test::slurpBytes(p);

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = dir.path(); req["id"] = "ANTS-9999";
    req["op"] = "set_status"; req["status"] = "accepted";

    RemoteControl::setForceSpecWriteFailForTest(true);
    const QJsonObject env = rc.cmdSpecLog(req).object();
    RemoteControl::setForceSpecWriteFailForTest(false);

    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(), "write_failed");
    EXPECT_EQ(ants_test::slurpBytes(p), before) << "spec must be byte-identical";
}

// T4 — the malformed inv_id half lives in the handler.
TEST(McpSpecLog, HandlerRefusesMalformedInvId) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedSpec(dir, "ANTS-9999", QString::fromUtf8(kSpec));
    const QByteArray before = ants_test::slurpBytes(p);
    RemoteControl rc(nullptr);
    for (const char *bad : {"NOTANINV", "FOO", "INV-x"}) {
        QJsonObject req;
        req["caller_cwd"] = dir.path(); req["id"] = "ANTS-9999";
        req["op"] = "append_inv"; req["inv_id"] = bad; req["body"] = "x";
        const QJsonObject env = rc.cmdSpecLog(req).object();
        EXPECT_EQ(env.value("code").toString(), "bad_args") << bad;
    }
    EXPECT_EQ(ants_test::slurpBytes(p), before);
}

// T11 (ANTS-2136) — dry_run previews the landing line + bytes without
// writing the spec, for each of the three section-routed ops.
TEST(McpSpecLog, HandlerDryRunWritesNothing) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedSpec(dir, "ANTS-9999", QString::fromUtf8(kSpec));
    const QByteArray before = ants_test::slurpBytes(p);

    RemoteControl rc(nullptr);
    auto base = [&]() {
        QJsonObject r; r["caller_cwd"] = dir.path(); r["id"] = "ANTS-9999";
        r["dry_run"] = true; return r;
    };

    // set_status dry_run.
    { QJsonObject r = base(); r["op"] = "set_status";
      r["status"] = "accepted (2026-06-17)";
      const QJsonObject env = rc.cmdSpecLog(r).object();
      ASSERT_TRUE(env.value("ok").toBool())
          << env.value("error").toString().toStdString();
      EXPECT_TRUE(env.value("dry_run").toBool());
      EXPECT_GT(env.value("line").toInt(), 0);
      EXPECT_GT(env.value("bytes").toInt(), 0);
      EXPECT_FALSE(env.contains("bytes_written"));
      // ANTS-3724 — the write-side pair is absent on a preview, both halves.
      EXPECT_FALSE(env.contains("file_bytes"));
      // ANTS-4114 — previous_status is on the PREVIEW too: that is what makes
      // dry_run a free pre-flight for "what vocabulary does this project use?"
      // rather than something you learn only after writing.
      EXPECT_EQ(env.value("previous_status").toString(),
                "spec draft (2026-06-03)."); }

    // append_inv dry_run.
    { QJsonObject r = base(); r["op"] = "append_inv";
      r["inv_id"] = "INV-3"; r["body"] = "third invariant";
      const QJsonObject env = rc.cmdSpecLog(r).object();
      ASSERT_TRUE(env.value("ok").toBool())
          << env.value("error").toString().toStdString();
      EXPECT_TRUE(env.value("dry_run").toBool());
      EXPECT_GT(env.value("line").toInt(), 0);
      EXPECT_GT(env.value("bytes").toInt(), 0);
      // ANTS-4114 — set_status-only; an append op has no replaced value, and
      // an empty string would read as "the Status was blank".
      EXPECT_FALSE(env.contains("previous_status")); }

    // append_loop dry_run.
    { QJsonObject r = base(); r["op"] = "append_loop";
      r["loop_label"] = "Loop 2 (2026-06-17)"; r["body"] = "second pass.";
      const QJsonObject env = rc.cmdSpecLog(r).object();
      ASSERT_TRUE(env.value("ok").toBool())
          << env.value("error").toString().toStdString();
      EXPECT_TRUE(env.value("dry_run").toBool());
      EXPECT_GT(env.value("line").toInt(), 0);
      EXPECT_GT(env.value("bytes").toInt(), 0); }

    // None of the three previews touched the spec.
    EXPECT_EQ(ants_test::slurpBytes(p), before) << "dry_run must not write the spec";
}

// ANTS-4364 — the shipped spec skeleton's loop log is a TABLE; this verb only
// ever wrote a bullet, so on a conforming spec it was unusable.
// `review-contract` therefore tells sessions outright not to reach for it,
// which is self-reinforcing: a verb the governing skill says to avoid gets no
// usage, so the mismatch never becomes pressure to fix.
//
// ANTS-4353 — and loop logs run in OPPOSITE directions across specs in one
// corpus. This project has both: ANTS-4108's spec runs oldest-first and
// ANTS-4065's runs newest-first, and a session prepended a row twice on a
// rule learned from the wrong sibling. A row at the wrong end reads as a
// different loop's result, and a checker that only balances per-row tallies
// passes the corruption — so the direction is INFERRED, not assumed.
TEST(McpSpecLog, Ants4364TableFormAnd4353DirectionInference) {
    const QString head = QStringLiteral(
        "# PROJ-1 — a spec\n"
        "\n"
        "## 12. Cold-eyes loop log\n"
        "\n"
        "| Loop | Date | Outcome |\n"
        "|------|------|---------|\n");

    // Oldest-first (1, 2) → the new row goes at the BOTTOM.
    const QString oldestFirst = head +
        QStringLiteral("| 1 | 2026-08-01 | 3 findings |\n"
                       "| 2 | 2026-08-02 | 1 finding |\n");
    const auto a = SpecLog::appendLoop(
        oldestFirst, QString(), QString(),
        {QStringLiteral("3"), QStringLiteral("2026-08-14"),
         QStringLiteral("0 findings")});
    ASSERT_TRUE(a.ok) << a.error.toStdString();
    EXPECT_EQ(a.rowShape, QStringLiteral("table"));
    EXPECT_EQ(a.rowOrder, QStringLiteral("oldest_first"));
    EXPECT_GT(a.content.indexOf(QStringLiteral("| 3 | 2026-08-14")),
              a.content.indexOf(QStringLiteral("| 2 | 2026-08-02")))
        << "an oldest-first log continues at the bottom";

    // Newest-first (2, 1) → the SAME call must go at the TOP. This is the
    // pair that makes the inference load-bearing: identical input, opposite
    // placement, decided only by the rows already there.
    const QString newestFirst = head +
        QStringLiteral("| 2 | 2026-08-02 | 1 finding |\n"
                       "| 1 | 2026-08-01 | 3 findings |\n");
    const auto b = SpecLog::appendLoop(
        newestFirst, QString(), QString(),
        {QStringLiteral("3"), QStringLiteral("2026-08-14"),
         QStringLiteral("0 findings")});
    ASSERT_TRUE(b.ok) << b.error.toStdString();
    EXPECT_EQ(b.rowOrder, QStringLiteral("newest_first"));
    EXPECT_LT(b.content.indexOf(QStringLiteral("| 3 | 2026-08-14")),
              b.content.indexOf(QStringLiteral("| 2 | 2026-08-02")))
        << "a newest-first log continues at the top — the opposite end, from "
           "the same call";

    // One row carries no direction. Reported as ambiguous rather than
    // guessed at silently.
    const QString single = head +
        QStringLiteral("| 1 | 2026-08-01 | 3 findings |\n");
    const auto c = SpecLog::appendLoop(
        single, QString(), QString(),
        {QStringLiteral("2"), QStringLiteral("2026-08-14"), QStringLiteral("x")});
    ASSERT_TRUE(c.ok);
    EXPECT_EQ(c.rowOrder, QStringLiteral("ambiguous"));

    // A table with no `cells` REFUSES rather than writing a bullet into it —
    // that silent corruption is the original defect.
    const auto noCells =
        SpecLog::appendLoop(oldestFirst, QStringLiteral("3"),
                            QStringLiteral("0 findings"));
    EXPECT_FALSE(noCells.ok);
    EXPECT_EQ(noCells.code, QStringLiteral("format_mismatch"));
    EXPECT_TRUE(noCells.error.contains(QStringLiteral("Loop | Date | Outcome")))
        << "the refusal names the columns it read, so the caller can compose "
           "`cells` without opening the file";

    // Wrong column count refuses too, rather than writing a ragged row.
    const auto ragged = SpecLog::appendLoop(
        oldestFirst, QString(), QString(),
        {QStringLiteral("3"), QStringLiteral("2026-08-14")});
    EXPECT_FALSE(ragged.ok);
    EXPECT_EQ(ragged.code, QStringLiteral("column_mismatch"));

    // A BULLET loop log still takes the bullet form — the table support must
    // not have broken the shape that already worked.
    const QString bulletLog = QStringLiteral(
        "# PROJ-1 — a spec\n"
        "\n"
        "## 12. Cold-eyes loop log\n"
        "\n"
        "- **Loop 1** — 3 findings.\n");
    const auto d = SpecLog::appendLoop(bulletLog, QStringLiteral("Loop 2"),
                                       QStringLiteral("0 findings."));
    ASSERT_TRUE(d.ok) << d.error.toStdString();
    EXPECT_EQ(d.rowShape, QStringLiteral("bullet"));
    EXPECT_TRUE(d.content.contains(QStringLiteral("- **Loop 2** — 0 findings.")));
}

// ANTS-6047 — a row labelled `impl` carries no number, and the direction was
// read from the first and last rows only, so a log ending in one reported
// "ambiguous" however clearly its other rows ran. The numbered rows decide.
TEST(McpSpecLog, Ants6047UnnumberedRowDoesNotHideDirection) {
    const QString head = QStringLiteral(
        "# PROJ-1 — a spec\n"
        "\n"
        "## 12. Cold-eyes loop log\n"
        "\n"
        "| Loop | Date | Outcome |\n"
        "|------|------|---------|\n");
    const QStringList newRow = {QStringLiteral("4"), QStringLiteral("2026-08-14"),
                                QStringLiteral("x")};

    // Unnumbered last row, the reported case: the new row still goes last.
    const auto a = SpecLog::appendLoop(
        head + QStringLiteral("| 1 | 2026-08-01 | a |\n"
                              "| 2 | 2026-08-02 | b |\n"
                              "| impl | 2026-08-03 | c |\n"),
        QString(), QString(), newRow);
    ASSERT_TRUE(a.ok) << a.error.toStdString();
    EXPECT_EQ(a.rowOrder, QStringLiteral("oldest_first"));
    EXPECT_GT(a.content.indexOf(QStringLiteral("| 4 | 2026-08-14")),
              a.content.indexOf(QStringLiteral("| impl |")));

    // Unnumbered first row of a newest-first log: the new row goes above it.
    // Reading "ambiguous" here put the row at the bottom, under the oldest.
    const auto b = SpecLog::appendLoop(
        head + QStringLiteral("| impl | 2026-08-03 | c |\n"
                              "| 2 | 2026-08-02 | b |\n"
                              "| 1 | 2026-08-01 | a |\n"),
        QString(), QString(), newRow);
    ASSERT_TRUE(b.ok) << b.error.toStdString();
    EXPECT_EQ(b.rowOrder, QStringLiteral("newest_first"));
    EXPECT_LT(b.content.indexOf(QStringLiteral("| 4 | 2026-08-14")),
              b.content.indexOf(QStringLiteral("| impl |")));

    // One numbered row carries no direction, so the report stays honest.
    const auto c = SpecLog::appendLoop(
        head + QStringLiteral("| 1 | 2026-08-01 | a |\n"
                              "| impl | 2026-08-03 | c |\n"),
        QString(), QString(), newRow);
    ASSERT_TRUE(c.ok) << c.error.toStdString();
    EXPECT_EQ(c.rowOrder, QStringLiteral("ambiguous"));
}

// ANTS-5769 — a BULLET log runs in either direction too. Seen on
// docs/specs/ANTS-1855-read-log-mcp-tool-filter.md: its log runs newest first, and a dry run reported
// landing at the end of the file, below the oldest row. The direction comes
// from the first and last rows' labels: the loop number, else the date.
TEST(McpSpecLog, Ants5769BulletLogDirectionInference) {
    const QString head = QStringLiteral(
        "# PROJ-1 — a spec\n"
        "\n"
        "## Cold-eyes loop log\n"
        "\n");
    const QString tail = QStringLiteral("\n## Later\n\ntext.\n");

    // Newest first by loop number, with a suffixed label and a wrapped body,
    // as ANTS-1855 has them → the new row goes at the TOP.
    const QString newestFirst = head + QStringLiteral(
        "- **8-fix (2026-10-19) — not a loop.** Fixed one\n"
        "  thing.\n"
        "- **Loop 1 (2026-05-25) — 2 lanes.** Three findings.\n") + tail;
    const auto a = SpecLog::appendLoop(newestFirst,
                                       QStringLiteral("Loop 9 (2026-10-20)"),
                                       QStringLiteral("clean."));
    ASSERT_TRUE(a.ok) << a.error.toStdString();
    EXPECT_EQ(a.rowOrder, QStringLiteral("newest_first"));
    EXPECT_LT(a.content.indexOf(QStringLiteral("- **Loop 9")),
              a.content.indexOf(QStringLiteral("- **8-fix")))
        << "a newest-first bullet log continues at the top";
    EXPECT_EQ(a.line, 5) << "the reported line is the row's real line";

    // Oldest first → the same call goes at the BOTTOM, inside the section.
    const QString oldestFirst = head + QStringLiteral(
        "- **Loop 1 (2026-05-25)** — three findings.\n"
        "- **Loop 2 (2026-05-26)** — one.\n") + tail;
    const auto b = SpecLog::appendLoop(oldestFirst,
                                       QStringLiteral("Loop 3 (2026-10-20)"),
                                       QStringLiteral("clean."));
    ASSERT_TRUE(b.ok) << b.error.toStdString();
    EXPECT_EQ(b.rowOrder, QStringLiteral("oldest_first"));
    EXPECT_GT(b.content.indexOf(QStringLiteral("- **Loop 3")),
              b.content.indexOf(QStringLiteral("- **Loop 2")));
    EXPECT_LT(b.content.indexOf(QStringLiteral("- **Loop 3")),
              b.content.indexOf(QStringLiteral("## Later")));

    // No loop number at one end → the dates decide; a date is never read as
    // a loop number.
    const QString byDate = head + QStringLiteral(
        "- **amend (2026-10-19)** — ANTS-5707.\n"
        "- **Loop 6 (2026-05-25)** — clean.\n") + tail;
    const auto c = SpecLog::appendLoop(byDate,
                                       QStringLiteral("Loop 7 (2026-10-20)"),
                                       QStringLiteral("x."));
    ASSERT_TRUE(c.ok);
    EXPECT_EQ(c.rowOrder, QStringLiteral("newest_first"));
    EXPECT_LT(c.content.indexOf(QStringLiteral("- **Loop 7")),
              c.content.indexOf(QStringLiteral("- **amend")));

    // One row carries no direction: reported, and the row goes at the end.
    const QString single = head + QStringLiteral(
        "- **Loop 1 (2026-05-25)** — three findings.\n") + tail;
    const auto d = SpecLog::appendLoop(single,
                                       QStringLiteral("Loop 2 (2026-10-20)"),
                                       QStringLiteral("x."));
    ASSERT_TRUE(d.ok);
    EXPECT_EQ(d.rowOrder, QStringLiteral("ambiguous"));
    EXPECT_GT(d.content.indexOf(QStringLiteral("- **Loop 2")),
              d.content.indexOf(QStringLiteral("- **Loop 1")));
}

// ANTS-6361 — a log whose latest rows are `### <label>` headings with prose
// under them gets a heading row, not a bullet. Seen on docs/specs/ANTS-2094-proactive-server-side-result-offload.md:
// bullet loops first, then heading rows; the verb wrote `- **label** — body`
// glued to the last heading's prose and reported row_order "ambiguous".
TEST(McpSpecLog, Ants6361HeadingShapedLogGetsAHeadingRow) {
    const QString log = QStringLiteral(
        "# PROJ-1 — a spec\n"
        "\n"
        "## Cold-eyes loop log\n"
        "\n"
        "- **Loop 1 (2026-06-16)** — two findings.\n"
        "\n"
        "### ANTS-1 amendment loop (2026-07-16)\n"
        "\n"
        "- **Loop 1** — clean.\n"
        "\n"
        "### ANTS-2 implementation row (2026-10-03)\n"
        "\n"
        "Origin: implementation. Some prose\n"
        "that wraps.\n"
        "\n"
        "## Later\n"
        "\n"
        "text.\n");
    const auto r = SpecLog::appendLoop(
        log, QStringLiteral("ANTS-3 implementation row (2026-11-03)"),
        QStringLiteral("Origin: implementation."));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(r.rowShape, QStringLiteral("heading"));
    EXPECT_EQ(r.rowOrder, QStringLiteral("oldest_first"));
    EXPECT_TRUE(r.content.contains(QStringLiteral(
        "that wraps.\n"
        "\n"
        "### ANTS-3 implementation row (2026-11-03)\n"
        "\n"
        "Origin: implementation.\n"
        "\n"
        "## Later\n")))
        << r.content.toStdString();
    EXPECT_FALSE(r.content.contains(QStringLiteral("- **ANTS-3")));
    EXPECT_EQ(r.line, 16) << "the reported line is the heading's real line";

    // Newest first by date → the heading row goes above the first heading.
    const QString newest = QStringLiteral(
        "## Cold-eyes loop log\n"
        "\n"
        "### ANTS-2 row (2026-10-03)\n"
        "\n"
        "Later prose.\n"
        "\n"
        "### ANTS-1 row (2026-07-16)\n"
        "\n"
        "Earlier prose.\n");
    const auto n = SpecLog::appendLoop(newest,
                                       QStringLiteral("ANTS-3 row (2026-11-03)"),
                                       QStringLiteral("Newest."));
    ASSERT_TRUE(n.ok) << n.error.toStdString();
    EXPECT_EQ(n.rowOrder, QStringLiteral("newest_first"));
    EXPECT_TRUE(n.content.startsWith(QStringLiteral(
        "## Cold-eyes loop log\n"
        "\n"
        "### ANTS-3 row (2026-11-03)\n"
        "\n"
        "Newest.\n"
        "\n"
        "### ANTS-2 row (2026-10-03)\n")))
        << n.content.toStdString();
    EXPECT_EQ(n.line, 3);

    // A heading row needs a label: the heading IS the label.
    const auto noLabel = SpecLog::appendLoop(log, QString(),
                                             QStringLiteral("body only."));
    EXPECT_FALSE(noLabel.ok);
    EXPECT_EQ(noLabel.code, QStringLiteral("bad_args"));
}

// ANTS-7022 — a log of `**<label>** — <body>` paragraphs inside a
// doc-examples region, as docs/reviews/ANTS-3636-doc-citations-resolve-doc-s-loop-log.md
// has it, gets a paragraph row above the region's `end` marker. The verb
// wrote a `- **label** —` bullet below the marker, outside the region.
TEST(McpSpecLog, Ants7022ParagraphRowGoesInsideTheDocExamplesRegion) {
    const QString log = QStringLiteral(
        "# PROJ-1 — a log\n"
        "\n"
        "## Cold-eyes loop log\n"
        "\n"
        "<!-- doc-examples: begin -->\n"
        "\n"
        "Intro prose.\n"
        "\n"
        "**Loop 1** — **C4 · H7**, 35 verified.\n"
        "More prose\n"
        "that wraps.\n"
        "\n"
        "**amend-6634 (2026-11-28)** — not a review loop.\n"
        "\n"
        "<!-- doc-examples: end -->\n");
    const auto r = SpecLog::appendLoop(
        log, QStringLiteral("amend-7022 (2026-11-29)"), QStringLiteral("x."));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(r.rowShape, QStringLiteral("paragraph"));
    EXPECT_TRUE(r.content.endsWith(QStringLiteral(
        "**amend-6634 (2026-11-28)** — not a review loop.\n"
        "\n"
        "**amend-7022 (2026-11-29)** — x.\n"
        "\n"
        "<!-- doc-examples: end -->\n")))
        << r.content.toStdString();
    EXPECT_FALSE(r.content.contains(QStringLiteral("- **amend-7022")));
    EXPECT_EQ(r.line, 15) << "the reported line is the row's real line";

    // Newest first → the paragraph row goes above the first one.
    const auto n = SpecLog::appendLoop(
        QStringLiteral("## Cold-eyes loop log\n"
                       "\n"
                       "**Loop 2** — b.\n"
                       "\n"
                       "**Loop 1** — a.\n"),
        QStringLiteral("Loop 3"), QStringLiteral("c."));
    ASSERT_TRUE(n.ok) << n.error.toStdString();
    EXPECT_EQ(n.rowOrder, QStringLiteral("newest_first"));
    EXPECT_TRUE(n.content.startsWith(QStringLiteral(
        "## Cold-eyes loop log\n\n**Loop 3** — c.\n\n**Loop 2** — b.\n")))
        << n.content.toStdString();

    // The bold label is the row, so a paragraph row needs one.
    const auto noLabel = SpecLog::appendLoop(log, QString(),
                                             QStringLiteral("body only."));
    EXPECT_FALSE(noLabel.ok);
    EXPECT_EQ(noLabel.code, QStringLiteral("bad_args"));

    // A bullet log inside a region keeps its bullet shape, above the marker.
    const auto b = SpecLog::appendLoop(
        QStringLiteral("## Cold-eyes loop log\n"
                       "\n"
                       "<!-- doc-examples: begin -->\n"
                       "- **Loop 1** — a.\n"
                       "- **Loop 2** — b.\n"
                       "<!-- doc-examples: end -->\n"
                       "\n"
                       "## Later\n"),
        QStringLiteral("Loop 3"), QStringLiteral("c."));
    ASSERT_TRUE(b.ok) << b.error.toStdString();
    EXPECT_EQ(b.rowShape, QStringLiteral("bullet"));
    EXPECT_TRUE(b.content.contains(QStringLiteral(
        "- **Loop 2** — b.\n- **Loop 3** — c.\n<!-- doc-examples: end -->\n")))
        << b.content.toStdString();
}

// ANTS-7891 — a paragraph row's findings follow it as bullets, with no blank
// line between, as docs/reviews/ANTS-3600-audit-lane-contract-doc-literal-loop-log.md
// has them. Those bullets belong to the paragraph, so the log is still a
// paragraph log; the verb read the last bullet as the row shape and wrote
// the new row as a finding of the last loop.
TEST(McpSpecLog, Ants7891FindingBulletsUnderAParagraphRowAreNotRows) {
    const QString log = QStringLiteral(
        "## Cold-eyes loop log\n"
        "\n"
        "**Loop 1 (2026-07-24)** — CRITICAL 1 · LOW 1.\n"
        "- **CRITICAL** — a.\n"
        "- **LOW** — b.\n"
        "\n"
        "**Loop 2 (2026-07-24, cold)** — HIGH 1.\n"
        "- **HIGH** — c.\n");
    const auto r = SpecLog::appendLoop(
        log, QStringLiteral("Correction (2026-12-08)"), QStringLiteral("x."));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(r.rowShape, QStringLiteral("paragraph"));
    EXPECT_TRUE(r.content.endsWith(QStringLiteral(
        "- **HIGH** — c.\n\n**Correction (2026-12-08)** — x.\n")))
        << r.content.toStdString();

    // A blank line ends the paragraph: a bullet after it is a row.
    const auto b = SpecLog::appendLoop(
        QStringLiteral("## Cold-eyes loop log\n"
                       "\n"
                       "**Loop 1** — a.\n"
                       "\n"
                       "- **Loop 2** — b.\n"),
        QStringLiteral("Loop 3"), QStringLiteral("c."));
    ASSERT_TRUE(b.ok) << b.error.toStdString();
    EXPECT_EQ(b.rowShape, QStringLiteral("bullet"));
}

// ANTS-3651 — append_loop must append to the EXISTING loop-log section,
// wherever it sits, and must never create a second one.
//
// Observed on docs/specs/ANTS-3636-doc-citations-resolve-doc-s.md: after appending loop 7 the file carried
// TWO `## Cold-eyes loop log` headings, loop 7 alone under the trailing one.
// Loops 8 and 9 then matched the FIRST, so the rendered order became
// 1-6, 8, 9, then 7 under a duplicate heading, and the repair was by hand.
//
// The absent-detection is what was wrong: the section was present and the verb
// created another anyway. `findSectionHeading` now scans the whole file for any
// level-2 heading carrying the keyword, so the section no longer has to be
// last. This locks that in — the fixture deliberately puts a section AFTER the
// loop log, which is the shape that used to fail.
// ANTS-5476 — a blank line after row 1 split the table in two, and the new
// row landed after row 1: between loop 1 and loop 2, in a record that is
// permanent once committed. Rows after the gap with the same column count are
// the same table. A second table (its own header and separator) is not.
TEST(McpSpecLog, Ants5476BlankLineInsideTheLoopLogDoesNotSplitIt) {
    const QString head = QStringLiteral(
        "# PROJ-1 — a spec\n"
        "\n"
        "## 12. Cold-eyes loop log\n"
        "\n"
        "| Loop | Date | Outcome |\n"
        "|------|------|---------|\n"
        "| 1 | 2026-08-01 | 3 findings |\n"
        "\n"
        "| 2 | 2026-08-02 | 1 finding |\n"
        "| 3 | 2026-08-03 | 0 findings |\n");
    const auto a = SpecLog::appendLoop(
        head, QString(), QString(),
        {QStringLiteral("4"), QStringLiteral("2026-08-14"), QStringLiteral("x")});
    ASSERT_TRUE(a.ok) << a.error.toStdString();
    EXPECT_EQ(a.rowOrder, QStringLiteral("oldest_first"));
    EXPECT_GT(a.content.indexOf(QStringLiteral("| 4 | 2026-08-14")),
              a.content.indexOf(QStringLiteral("| 3 | 2026-08-03")))
        << "the row went inside the log, not after its last row:\n"
        << a.content.toStdString();

    // A different table further down the section is not the loop log.
    const QString twoTables = QStringLiteral(
        "# PROJ-1 — a spec\n"
        "\n"
        "## 12. Cold-eyes loop log\n"
        "\n"
        "| Loop | Date | Outcome |\n"
        "|------|------|---------|\n"
        "| 1 | 2026-08-01 | 3 findings |\n"
        "| 2 | 2026-08-02 | 1 finding |\n"
        "\n"
        "| Finding | Loop | Fixed |\n"
        "|---------|------|-------|\n"
        "| 7 | 9 | yes |\n");
    const auto b = SpecLog::appendLoop(
        twoTables, QString(), QString(),
        {QStringLiteral("3"), QStringLiteral("2026-08-14"), QStringLiteral("x")});
    ASSERT_TRUE(b.ok) << b.error.toStdString();
    const qsizetype row = b.content.indexOf(QStringLiteral("| 3 | 2026-08-14"));
    EXPECT_GT(row, b.content.indexOf(QStringLiteral("| 2 | 2026-08-02")));
    EXPECT_LT(row, b.content.indexOf(QStringLiteral("| Finding |")))
        << "the row was written into the second table:\n" << b.content.toStdString();
}

// ANTS-6380 — a loop log split in two when its columns changed (the first
// table frozen, the second live) takes the new row in the second table. Both
// open with the same first column; the 5476 case above, whose second table
// opens with a different one, still writes to the first.
TEST(McpSpecLog, Ants6380SplitLoopLogAppendsToTheLiveTable) {
    const QString split = QStringLiteral(
        "# PROJ-1 — a spec\n"
        "\n"
        "## 12. Cold-eyes loop log\n"
        "\n"
        "| Loop | Date | CRIT | Outcome |\n"
        "|------|------|------|---------|\n"
        "| 0 | 2026-08-01 | — | provenance |\n"
        "\n"
        "The columns changed, so the log is split rather than restated.\n"
        "\n"
        "| Loop | Date | Outcome |\n"
        "|------|------|---------|\n"
        "| 1 | 2026-08-02 | 3 findings |\n"
        "| 2 | 2026-08-03 | 0 findings |\n"
        "\n"
        "## 13. Resource cost\n");
    const auto r = SpecLog::appendLoop(
        split, QString(), QString(),
        {QStringLiteral("3"), QStringLiteral("2026-11-05"), QStringLiteral("amendment")});
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    const qsizetype row = r.content.indexOf(QStringLiteral("| 3 | 2026-11-05 | amendment |"));
    EXPECT_GT(row, r.content.indexOf(QStringLiteral("| 2 | 2026-08-03")))
        << "the row did not land after the live table's last row:\n"
        << r.content.toStdString();
    EXPECT_LT(row, r.content.indexOf(QStringLiteral("## 13.")));
}

TEST(McpSpecLog, Ants3651AppendsToLoopLogThatIsNotTheLastSection) {
    const QString before = QStringLiteral(
        "# ANTS-9999 — Fixture\n"
        "\n"
        "**Status:** draft\n"
        "\n"
        "## Cold-eyes loop log\n"
        "\n"
        "- **Loop 1** — 3 findings, 3 fixed.\n"
        "\n"
        "## 7. Open questions\n"
        "\n"
        "Something that follows the loop log.\n");

    const SpecLog::EditResult r = SpecLog::appendLoop(
        before, QStringLiteral("Loop 2"),
        QStringLiteral("0 findings; converged."), {});
    ASSERT_TRUE(r.ok) << r.error.toStdString();

    EXPECT_EQ(r.content.count(QStringLiteral("## Cold-eyes loop log")), 1)
        << "ANTS-3651: appending must not create a SECOND loop-log heading";
    EXPECT_TRUE(r.content.contains(QStringLiteral("- **Loop 2** — 0 findings")));

    // Loop 2 must land INSIDE the loop-log section — above the section that
    // follows it — not after the whole document.
    const int loop2  = r.content.indexOf(QStringLiteral("- **Loop 2**"));
    const int nextH2 = r.content.indexOf(QStringLiteral("## 7. Open questions"));
    ASSERT_GE(loop2, 0);
    ASSERT_GE(nextH2, 0);
    EXPECT_LT(loop2, nextH2)
        << "ANTS-3651: the new row belongs in the existing section, not "
           "appended past the section that follows it";
}

// ANTS-3651, the other half — a file that ALREADY carries two loop-log
// headings is ambiguous, and the item asked for a refusal rather than a guess.
// Appending to the first silently deepens a structural defect the author has
// not noticed; refusing names it.
TEST(McpSpecLog, Ants3651RefusesWhenTheLoopLogSectionIsDuplicated) {
    const QString before = QStringLiteral(
        "# ANTS-9999 — Fixture\n"
        "\n"
        "**Status:** draft\n"
        "\n"
        "## Cold-eyes loop log\n"
        "\n"
        "- **Loop 1** — 3 findings.\n"
        "\n"
        "## 7. Open questions\n"
        "\n"
        "Prose.\n"
        "\n"
        "## Cold-eyes loop log\n"
        "\n"
        "- **Loop 7** — stranded under a duplicate heading.\n");

    const SpecLog::EditResult r = SpecLog::appendLoop(
        before, QStringLiteral("Loop 8"), QStringLiteral("body"), {});
    EXPECT_FALSE(r.ok)
        << "ANTS-3651: two loop-log sections is ambiguous — appending to the "
           "first silently deepens the defect";
    EXPECT_EQ(r.code, QStringLiteral("unrecognised_format"));
    EXPECT_TRUE(r.error.contains(QStringLiteral("Cold-eyes loop log")))
        << "the refusal must name what it found: " << r.error.toStdString();
}

// RC-30 (audit 2026-09-26) — append_inv carries the same guard.
TEST(McpSpecLog, AppendInvRefusesWhenTheInvariantsSectionIsDuplicated) {
    const QString before = QStringLiteral(
        "# ANTS-9999 — Fixture\n"
        "\n"
        "## Invariants\n"
        "\n"
        "- **INV-1** — first.\n"
        "\n"
        "## Invariants\n"
        "\n"
        "- **INV-2** — stranded under a duplicate heading.\n");

    const SpecLog::EditResult r = SpecLog::appendInv(
        before, QStringLiteral("INV-3"), QStringLiteral("body"), {});
    EXPECT_FALSE(r.ok) << "two Invariants sections is ambiguous";
    EXPECT_EQ(r.code, QStringLiteral("unrecognised_format"));
    EXPECT_TRUE(r.error.contains(QStringLiteral("Invariants")))
        << r.error.toStdString();
}

// ANTS-4136 — `preserve_body` keeps a wrapped Status field's prose.
//
// A spec's Status is a wrapped field and this corpus routinely carries a
// paragraph there. Replacing the whole extent to change one word deleted a
// 490-byte review history during ANTS-4127. It is recoverable — the envelope
// returns `previous_status` — but only if the caller notices, and then the
// repair is the hand-edit this verb exists to avoid.
TEST(McpSpecLog, Ants4136PreserveBodyKeepsWrappedStatusProse) {
    const QString before = QStringLiteral(
        "# ANTS-9999 — Fixture\n"
        "\n"
        "**Status:** accepted (2026-08-02)\n"
        "3 review loops; converged on loop 3 with 0 verified findings.\n"
        "Most-revised sections: § 4 (emission) and § 6 (tests).\n"
        "\n"
        "## 1. Problem\n");

    // Default is unchanged — the whole extent goes, as ANTS-3785 established.
    const SpecLog::EditResult wiped =
        SpecLog::setStatus(before, QStringLiteral("implemented (2026-08-15)"));
    ASSERT_TRUE(wiped.ok) << wiped.error.toStdString();
    EXPECT_FALSE(wiped.content.contains(QStringLiteral("3 review loops")))
        << "default behaviour is unchanged: the wrapped extent is replaced";

    // Opted in — the continuation lines survive, the state word changes.
    const SpecLog::EditResult kept = SpecLog::setStatus(
        before, QStringLiteral("implemented (2026-08-15)"), true);
    ASSERT_TRUE(kept.ok) << kept.error.toStdString();
    EXPECT_TRUE(kept.content.contains(
        QStringLiteral("**Status:** implemented (2026-08-15)")))
        << "ANTS-4136: the opener still carries the new value";
    EXPECT_FALSE(kept.content.contains(QStringLiteral("accepted (2026-08-02)")))
        << "ANTS-4136: the OLD state word is gone — this is set_status, not "
           "an append";
    EXPECT_TRUE(kept.content.contains(QStringLiteral(
        "3 review loops; converged on loop 3 with 0 verified findings.")))
        << "ANTS-4136: the wrapped review history survives";
    EXPECT_TRUE(kept.content.contains(QStringLiteral(
        "Most-revised sections: § 4 (emission) and § 6 (tests).")))
        << "ANTS-4136: every continuation line survives, not just the first";

    // The section after the field is untouched either way.
    EXPECT_TRUE(kept.content.contains(QStringLiteral("## 1. Problem")));
    // And `previous_status` is still reported, so the ANTS-4114 recovery path
    // is unaffected by opting in.
    EXPECT_FALSE(kept.previousValue.isEmpty());
}

// ANTS-4959 — op:"append_status" adds a clause at the END of a wrapped Status
// field and rewrites nothing else, so recording "this decision was later
// built" needs neither a retyped paragraph nor a mid-sentence cut.
TEST(McpSpecLog, Ants4959AppendStatusAddsToTheFieldsEnd) {
    const QString before = QStringLiteral(
        "# ANTS-9999 — Fixture\n"
        "\n"
        "**Status:** accepted (2026-09-06), which is\n"
        "not the direction a spec usually runs.\n"
        "\n"
        "## 1. Problem\n");
    const SpecLog::EditResult r = SpecLog::appendStatus(
        before, QStringLiteral("Built 2026-11-03."));
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(r.content, QStringLiteral(
        "# ANTS-9999 — Fixture\n"
        "\n"
        "**Status:** accepted (2026-09-06), which is\n"
        "not the direction a spec usually runs. Built 2026-11-03.\n"
        "\n"
        "## 1. Problem\n"))
        << "only the field's last line changes, and only by the appended text";
    EXPECT_EQ(r.line, 4) << "line names where the text landed";
    EXPECT_EQ(r.previousValue, QStringLiteral(
        "accepted (2026-09-06), which is not the direction a spec usually runs."));

    // A one-line Status takes the text on that line.
    const SpecLog::EditResult one = SpecLog::appendStatus(
        QStringLiteral("**Status:** draft.\n"), QStringLiteral("More."));
    ASSERT_TRUE(one.ok);
    EXPECT_EQ(one.content, QStringLiteral("**Status:** draft. More.\n"));

    // No Status field → the same refusal set_status gives.
    const SpecLog::EditResult none = SpecLog::appendStatus(
        QStringLiteral("# x\n"), QStringLiteral("More."));
    EXPECT_FALSE(none.ok);
    EXPECT_EQ(none.code, QStringLiteral("unrecognised_format"));
}

TEST(McpSpecLog, Ants4959AppendStatusHandler) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedSpec(dir, "ANTS-9999", QString::fromUtf8(kSpec));
    ASSERT_FALSE(p.isEmpty());
    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = dir.path();
    req["id"] = "ANTS-9999";
    req["op"] = "append_status";
    req["status"] = "Built 2026-11-03.";

    // ANTS-6364 — the preview shows the Status as it would read after the
    // write, so a caller sees where the text lands without writing it.
    req["dry_run"] = true;
    const QJsonObject preview = rc.cmdSpecLog(req).object();
    ASSERT_TRUE(preview.value("ok").toBool());
    EXPECT_EQ(preview.value("new_status").toString(),
              "spec draft (2026-06-03). Built 2026-11-03.");
    req.remove("dry_run");

    const QJsonObject env = rc.cmdSpecLog(req).object();
    EXPECT_EQ(env.value("new_status").toString(),
              "spec draft (2026-06-03). Built 2026-11-03.");
    ASSERT_TRUE(env.value("ok").toBool()) << env.value("error").toString().toStdString();
    EXPECT_EQ(env.value("op").toString(), "append_status");
    EXPECT_EQ(env.value("previous_status").toString(), "spec draft (2026-06-03).");
    EXPECT_TRUE(QString::fromUtf8(ants_test::slurpBytes(p)).contains(
        "**Status:** spec draft (2026-06-03). Built 2026-11-03."));

    // An empty addition refuses rather than writing a trailing space.
    req["status"] = "";
    EXPECT_EQ(rc.cmdSpecLog(req).object().value("code").toString(), "bad_args");
}

// --------------------------------------------------------------- ANTS-4886 --
//
// appendLoop locates the log by its `## Cold-eyes loop log` heading. Given a
// file whose table sits under a different heading it fell through to the bullet
// arm, which renders from `label` and `body` alone — so a caller passing only
// `cells` got the literal line `- **** — `, every cell discarded, ok:true.
//
// It then appended the heading whose absence caused the fallback, after the
// existing table. The next call takes the table arm and writes into the
// one-bullet section below the real log, so the file ends up with two logs and
// the failure is self-perpetuating rather than repeatable.
//
// Reported by the claude_config session twice: once from a dry run, then as a
// live repro that lost ~3.5 KB of composed outcome prose behind bytes_written:36.

TEST(McpSpecLog, Ants4886RefusesRatherThanDroppingCellsIntoABullet) {
    // A table-shaped log under an H1, which is the shape the report hit: the
    // rows are there, the `## Cold-eyes loop log` heading is not.
    const QString headless =
        QStringLiteral("# documentation loop log\n\n"
                       "| Loop | Date | Outcome |\n"
                       "|---|---|---|\n"
                       "| 1 | 2026-09-01 | Nine findings, nine fixed. |\n");

    const SpecLog::EditResult r = SpecLog::appendLoop(
        headless, QString(), QString(),
        QStringList{QStringLiteral("2"), QStringLiteral("2026-09-06"),
                    QStringLiteral("Seven verified, seven fixed.")});

    EXPECT_FALSE(r.ok)
        << "wrote a row into a file whose log it could not locate: "
        << r.content.toStdString();
    EXPECT_EQ(r.code, QStringLiteral("unrecognised_format"));
    // The heading must not be manufactured on the refusal path: emitting it is
    // what makes a second call take the table arm below the real table.
    EXPECT_FALSE(r.content.contains(QStringLiteral("## Cold-eyes loop log")))
        << "created the anchoring heading it could not find";
}

// ANTS-6755 — a log under a plain "Loop log" heading, numbered or not, is the
// loop log: its shape is judged from that section, not from a table elsewhere
// in the file. The shape is ANTS-1359's spec: a § 2.9 table and a bullet log.
TEST(McpSpecLog, Ants6755PlainLoopLogHeadingIsTheLog) {
    for (const char *heading : {"## 8. Loop log", "## Loop log"}) {
        const QString spec =
            QStringLiteral("# Spec\n\n## 2.9 RAM budget\n\n"
                           "| Item | Bytes |\n|---|---|\n| key | 64 |\n\n"
                           "%1\n\n"
                           "- **Draft 2026-05-15** — initial spec.\n"
                           "- **Cold-eyes pass 1 (2026-05-15)** — two reviewers.\n\n"
                           "## 9. Next\n\nText.\n").arg(QLatin1String(heading));
        const SpecLog::EditResult r = SpecLog::appendLoop(
            spec, QStringLiteral("impl (2026-11-15)"), QStringLiteral("built."));
        ASSERT_TRUE(r.ok) << heading << ": " << r.error.toStdString();
        EXPECT_EQ(r.rowShape, QStringLiteral("bullet"));
        EXPECT_TRUE(r.content.contains(QStringLiteral(
            "two reviewers.\n- **impl (2026-11-15)** — built.\n\n## 9. Next")))
            << r.content.toStdString();
        EXPECT_FALSE(r.content.contains(QStringLiteral("## Cold-eyes loop log")));
    }
}

TEST(McpSpecLog, Ants4886RefusesCellsWhenTheLogIsBulletShaped) {
    // A genuine bullet-shaped log, correctly located. `cells` still cannot be
    // rendered into it, and silently dropping them is the same loss.
    const QString bulletLog =
        QStringLiteral("## Cold-eyes loop log\n\n"
                       "- **Loop 1** — Nine findings, nine fixed.\n");

    const SpecLog::EditResult r = SpecLog::appendLoop(
        bulletLog, QStringLiteral("Loop 2"), QStringLiteral("Seven fixed."),
        QStringList{QStringLiteral("2"), QStringLiteral("2026-09-06")});

    EXPECT_FALSE(r.ok) << r.content.toStdString();
    EXPECT_EQ(r.code, QStringLiteral("bad_args"));
}

TEST(McpSpecLog, Ants4886NeverRendersAnEmptyBullet) {
    // No cells either — nothing asserts a table, so the only defect left is the
    // row itself. `- **** — ` is not a log entry.
    const QString bulletLog =
        QStringLiteral("## Cold-eyes loop log\n\n"
                       "- **Loop 1** — Nine findings, nine fixed.\n");

    const SpecLog::EditResult r =
        SpecLog::appendLoop(bulletLog, QString(), QString(), QStringList{});

    EXPECT_FALSE(r.ok) << r.content.toStdString();
    EXPECT_EQ(r.code, QStringLiteral("bad_args"));
}

TEST(McpSpecLog, Ants4886StillCreatesTheSectionOnASpecThatHasNoLogYet) {
    // The repair must not cost the first-loop case: a spec with no loop log and
    // no table anywhere is the one place creating the heading is right.
    const QString noLog =
        QStringLiteral("# A spec\n\n## 1. Problem\n\nSomething.\n");

    const SpecLog::EditResult r = SpecLog::appendLoop(
        noLog, QStringLiteral("Loop 1 (2026-09-06)"),
        QStringLiteral("Seven verified, seven fixed."), QStringList{});

    ASSERT_TRUE(r.ok) << r.content.toStdString();
    EXPECT_EQ(r.rowShape, QStringLiteral("bullet"));
    EXPECT_TRUE(r.content.contains(QStringLiteral("## Cold-eyes loop log")));
    EXPECT_TRUE(r.content.contains(QStringLiteral("- **Loop 1 (2026-09-06)** — ")));
}

// T19 (ANTS-6652) — a table inside a fenced example is not a loop log under an
// unrecognised heading, so a spec whose only table is fenced gets a new log.
TEST(McpSpecLog, Ants6652FencedTableDoesNotBlockANewLoopLog) {
    const QString spec = QStringLiteral(
        "# A spec\n\n## 1. Problem\n\n"
        "```markdown\n| Loop | Date |\n|---|---|\n| 1 | 2026-09-06 |\n```\n");

    const SpecLog::EditResult r = SpecLog::appendLoop(
        spec, QStringLiteral("Loop 1 (2026-09-06)"),
        QStringLiteral("Seven verified, seven fixed."), QStringList{});

    ASSERT_TRUE(r.ok) << r.code.toStdString() << ": " << r.error.toStdString();
    EXPECT_EQ(r.rowShape, QStringLiteral("bullet"));
    EXPECT_TRUE(r.content.contains(QStringLiteral("## Cold-eyes loop log")));
}

// T18 (ANTS-6652) — a one-line field with a line break in it would write extra
// lines, here a heading; each op refuses and writes nothing.
TEST(McpSpecLog, Ants6652LineBreakInAOneLineFieldRefuses) {
    const QString spec = QString::fromUtf8(kSpec);
    const QString injected = QStringLiteral("accepted\n## Injected");

    const SpecLog::EditResult set = SpecLog::setStatus(spec, injected);
    EXPECT_FALSE(set.ok) << set.content.toStdString();
    EXPECT_EQ(set.code, QStringLiteral("bad_args"));

    const SpecLog::EditResult app = SpecLog::appendStatus(spec, injected);
    EXPECT_FALSE(app.ok) << app.content.toStdString();
    EXPECT_EQ(app.code, QStringLiteral("bad_args"));

    const SpecLog::EditResult label = SpecLog::appendLoop(
        spec, QStringLiteral("Loop 2\r\n## Injected"), QStringLiteral("x"));
    EXPECT_FALSE(label.ok) << label.content.toStdString();
    EXPECT_EQ(label.code, QStringLiteral("bad_args"));

    const SpecLog::EditResult body =
        SpecLog::appendLoop(spec, QStringLiteral("Loop 2"), injected);
    EXPECT_FALSE(body.ok) << body.content.toStdString();
    EXPECT_EQ(body.code, QStringLiteral("bad_args"));

    const SpecLog::EditResult clean =
        SpecLog::appendLoop(spec, QStringLiteral("Loop 2"), QStringLiteral("x"));
    EXPECT_TRUE(clean.ok) << "the one-line form still writes";
}

// ANTS-5100 — append_inv's duplicate guard reads the invariants the parser
// reads (SpecParse::invariantsSection, the one definition) plus any table row
// anchor in that section. It matched only `- **INV-N` across the whole file:
// a table-form invariant was not a duplicate, a fenced example elsewhere was,
// and an existing INV-3b blocked INV-3.
TEST(McpSpecLog, Ants5100AppendInvDuplicateGuardReadsTheSection) {
    const QString spec = QStringLiteral(
        "# ANTS-9 — t\n"
        "\n"
        "## 3. Invariants\n"
        "\n"
        "| ID | Rule | Test |\n"
        "|---|---|---|\n"
        "| INV-1 | a | b |\n"
        "| INV-2 | c |  |\n"
        "\n"
        "- **INV-3b** — a sub-lettered one.\n"
        "\n"
        "## 7. Examples\n"
        "\n"
        "```\n"
        "- **INV-7** — an example, not an invariant.\n"
        "```\n");
    const auto add = [&](const char *id) {
        return SpecLog::appendInv(spec, QString::fromUtf8(id),
                                  QStringLiteral("x"), QString());
    };
    const auto one = add("INV-1");
    EXPECT_FALSE(one.ok) << "a table-form INV-1 already exists";
    EXPECT_EQ(one.code, QStringLiteral("bad_args"));
    const auto two = add("INV-2");
    EXPECT_FALSE(two.ok) << "a table row with an empty test cell still exists";
    EXPECT_TRUE(add("INV-3").ok) << "INV-3b is not INV-3";
    EXPECT_TRUE(add("INV-7").ok) << "a fenced example outside the section is "
                                    "not an invariant";
}

// ANTS-6972 — a fenced `## Invariants` example before the real section is not
// the section: the duplicate guard reads the section append_inv writes into.
// The guard read the example's, so the example's id was refused and a real id
// was written a second time.
TEST(McpSpecLog, Ants6972AppendInvSkipsAFencedInvariantsExample) {
    const QString spec = QStringLiteral(
        "# ANTS-9 — t\n"
        "\n"
        "## 1. Format\n"
        "\n"
        "```\n"
        "## Invariants\n"
        "- **INV-1** — an example, not an invariant.\n"
        "```\n"
        "\n"
        "## 3. Invariants\n"
        "\n"
        "- **INV-2** — real.\n"
        "\n"
        "## 4. Next\n");
    const auto add = [&](const char *id) {
        return SpecLog::appendInv(spec, QString::fromUtf8(id),
                                  QStringLiteral("x"), QString());
    };
    const auto two = add("INV-2");
    EXPECT_FALSE(two.ok) << "INV-2 is already in the real section";
    EXPECT_EQ(two.code, QStringLiteral("bad_args"));
    const auto one = add("INV-1");
    ASSERT_TRUE(one.ok) << "the fenced INV-1 is an example: "
                        << one.error.toStdString();
    const int at = one.content.indexOf(QStringLiteral("- **INV-1** — x."));
    EXPECT_GT(at, one.content.indexOf(QStringLiteral("- **INV-2** — real.")));
    EXPECT_LT(at, one.content.indexOf(QStringLiteral("## 4. Next")));
}

// ANTS-7114 — the more-than-one guard counts the headings invariantsSection
// chooses between, so a heading that only mentions the word is not a second
// Invariants section. Two real ones still refuse.
TEST(McpSpecLog, Ants7114AppendInvGuardCountsRealSectionsOnly) {
    const QString spec = QStringLiteral(
        "# ANTS-9 — t\n"
        "\n"
        "## At a glance — invariants\n"
        "\n"
        "Prose.\n"
        "\n"
        "## Invariants (testable)\n"
        "\n"
        "- **INV-1** — real.\n"
        "\n"
        "## 4. Next\n");
    const auto r = SpecLog::appendInv(spec, QStringLiteral("INV-2"),
                                      QStringLiteral("x"), QString());
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    const int at = r.content.indexOf(QStringLiteral("- **INV-2** — x."));
    EXPECT_GT(at, r.content.indexOf(QStringLiteral("- **INV-1** — real.")));
    EXPECT_LT(at, r.content.indexOf(QStringLiteral("## 4. Next")));

    const QString twice = spec + QStringLiteral("\n## Invariants\n\n- **INV-3** — y.\n");
    const auto dup = SpecLog::appendInv(twice, QStringLiteral("INV-4"),
                                        QStringLiteral("x"), QString());
    EXPECT_FALSE(dup.ok);
    EXPECT_EQ(dup.code, QStringLiteral("unrecognised_format"));
}

// ANTS-5100 — append_loop's section scan honours fences: a `## ` line inside
// a fenced block in the loop log does not end the section, so the table below
// it is still found.
TEST(McpSpecLog, Ants5100AppendLoopSectionScanSkipsFences) {
    const QString spec = QStringLiteral(
        "# T\n"
        "\n"
        "## 12. Cold-eyes loop log\n"
        "\n"
        "```\n"
        "## an example heading inside a fence\n"
        "```\n"
        "\n"
        "| Loop | Date | Outcome |\n"
        "|------|------|---------|\n"
        "| 1 | 2026-08-01 | x |\n");
    const auto r = SpecLog::appendLoop(
        spec, QString(), QString(),
        {QStringLiteral("2"), QStringLiteral("2026-08-02"), QStringLiteral("y")});
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(r.rowShape, QStringLiteral("table"));
    EXPECT_GT(r.content.indexOf(QStringLiteral("| 2 | 2026-08-02 | y |")),
              r.content.indexOf(QStringLiteral("| 1 | 2026-08-01 | x |")));
}

// T14 (ANTS-6434) — a spec found by id that is a symlink leaving the project is
// neither read nor rewritten, by spec_log or by spec_query.
TEST(McpSpecLog, IdRouteRefusesASymlinkOutOfTheRoot) {
    QTemporaryDir outside; ASSERT_TRUE(outside.isValid());
    const QString target = outside.path() + "/victim.md";
    {
        QFile f(target);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(kSpec);
    }
    const QByteArray before = ants_test::slurpBytes(target);

    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(QDir(dir.path()).mkpath("docs/specs"));
    ASSERT_TRUE(QFile::link(target, dir.path() + "/docs/specs/ANTS-9999.md"));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = dir.path();
    req["id"] = "ANTS-9999";
    req["op"] = "set_status";
    req["status"] = "hijacked";
    const QJsonObject env = rc.cmdSpecLog(req).object();
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(), "bad_path");
    EXPECT_EQ(ants_test::slurpBytes(target), before) << "the outside file must be untouched";

    QJsonObject q;
    q["caller_cwd"] = dir.path();
    q["id"] = "ANTS-9999";
    const QJsonObject qenv = rc.cmdSpecQuery(q).object();
    EXPECT_FALSE(qenv.value("ok").toBool());
    EXPECT_EQ(qenv.value("code").toString(), "bad_path");
}

// T17 (ANTS-5346) — a loop-log section holding only a link to a separate file
// (the layout documentation.md § 9.1 prescribes) sends append_loop there. The
// row lands in the linked file, the spec is untouched, and the envelope names
// both. A link that leaves the project, or names no file, writes nothing.
TEST(McpSpecLog, Ants5346AppendLoopFollowsAPointerToASeparateLog) {
    const char *pointerSpec =
        "# ANTS-9999 — Sample spec\n"
        "\n"
        "**Status:** spec draft (2026-06-03).\n"
        "\n"
        "## 12. Cold-eyes loop log\n"
        "\n"
        "Rows live in [`../reviews/ANTS-9999-loop-log.md`]"
        "(../reviews/ANTS-9999-loop-log.md#cold-eyes-loop-log).\n"
        "\n"
        "## 13. Resource cost\n"
        "\n"
        "None.\n";
    const char *logFile =
        "# `docs/specs/ANTS-9999.md` — cold-eyes loop log\n"
        "\n"
        "## Cold-eyes loop log\n"
        "\n"
        "| Loop | Date | Outcome |\n"
        "|------|------|---------|\n"
        "| 1 | 2026-08-01 | x |\n";

    EXPECT_EQ(SpecLog::loopLogPointer(QString::fromUtf8(pointerSpec)),
              QStringLiteral("../reviews/ANTS-9999-loop-log.md"));
    EXPECT_TRUE(SpecLog::loopLogPointer(
                    QString::fromUtf8(kSpec) +
                    "\nNotes: [notes](../reviews/n.md).\n")
                    .isEmpty())
        << "a section with rows is the log itself, whatever it links";

    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString spec = seedSpec(dir, "ANTS-9999", pointerSpec);
    const QByteArray specBefore = ants_test::slurpBytes(spec);
    ASSERT_TRUE(QDir(dir.path()).mkpath("docs/reviews"));
    const QString log = dir.path() + "/docs/reviews/ANTS-9999-loop-log.md";
    {
        QFile f(log);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(logFile);
    }

    RemoteControl rc(nullptr);
    const auto base = [&] {
        QJsonObject r;
        r["caller_cwd"] = dir.path();
        r["id"] = "ANTS-9999";
        r["op"] = "append_loop";
        r["cells"] = QJsonArray{"2", "2026-08-02", "y"};
        return r;
    };
    const QJsonObject env = rc.cmdSpecLog(base()).object();
    ASSERT_TRUE(env.value("ok").toBool()) << env.value("error").toString().toStdString();
    EXPECT_EQ(env.value("path").toString(),
              QStringLiteral("docs/reviews/ANTS-9999-loop-log.md"));
    EXPECT_EQ(env.value("followed_from").toString(),
              QStringLiteral("docs/specs/ANTS-9999.md"));
    EXPECT_EQ(env.value("row_shape").toString(), QStringLiteral("table"));
    EXPECT_TRUE(ants_test::slurpBytes(log).contains("| 2 | 2026-08-02 | y |"));
    EXPECT_EQ(ants_test::slurpBytes(spec), specBefore) << "the spec holding the pointer is untouched";

    // A pointer naming no file refuses not_found and names the file.
    QFile::remove(log);
    const QJsonObject missing = rc.cmdSpecLog(base()).object();
    EXPECT_EQ(missing.value("code").toString(), QStringLiteral("not_found"));
    EXPECT_TRUE(missing.value("error").toString().contains("ANTS-9999-loop-log.md"));
    EXPECT_EQ(ants_test::slurpBytes(spec), specBefore);

    // A pointer leaving the project refuses bad_path.
    QString escaping = QString::fromUtf8(pointerSpec);
    escaping.replace("../reviews/ANTS-9999-loop-log.md", "../../../outside.md");
    seedSpec(dir, "ANTS-9999", escaping);
    const QJsonObject out = rc.cmdSpecLog(base()).object();
    EXPECT_EQ(out.value("code").toString(), QStringLiteral("bad_path"));
}

// T23 (ANTS-7031) — append_inv writes its id and body on the bullet line,
// so a line break in either would write a line the caller never meant, here a
// heading; it refuses and writes nothing. A table cell already turns a line
// feed into <br>; a carriage return gets the same treatment.
TEST(McpSpecLog, Ants7031LineBreakInAnInvOrCellIsNotWrittenRaw) {
    const QString spec = QString::fromUtf8(kSpec);
    for (const auto &[id, body] :
         {std::pair{QStringLiteral("INV-3\n## Injected"), QStringLiteral("x")},
          std::pair{QStringLiteral("INV-3"), QStringLiteral("x\r\n## Injected")}}) {
        const SpecLog::EditResult r = SpecLog::appendInv(spec, id, body, QString());
        EXPECT_FALSE(r.ok) << r.content.toStdString();
        EXPECT_EQ(r.code, QStringLiteral("bad_args"));
    }

    const QString table = QStringLiteral(
        "# A spec\n\n## Cold-eyes loop log\n\n"
        "| Loop | Outcome |\n|---|---|\n| 1 | Fine. |\n");
    const SpecLog::EditResult row = SpecLog::appendLoop(
        table, QString(), QString(),
        QStringList{QStringLiteral("2"), QStringLiteral("a\r\nb\rc\nd")});
    ASSERT_TRUE(row.ok) << row.code.toStdString() << ": " << row.error.toStdString();
    EXPECT_TRUE(row.content.contains(QStringLiteral("| 2 | a<br>b<br>c<br>d |")))
        << row.content.toStdString();
    EXPECT_FALSE(row.content.contains(QLatin1Char('\r')));
}

// T24 (ANTS-7255) — loopLogPointer reads a section the way appendLoop does:
// a paragraph row means the log is here, whatever it links, and a plain
// "## Loop log" heading can hold the pointer.
TEST(McpSpecLog, Ants7255PointerReadsRowsAndHeadingsAsAppendLoopDoes) {
    const QString paragraphLog = QStringLiteral(
        "# Spec\n\n## Cold-eyes loop log\n\n"
        "**Loop 1 (2026-11-01)** — see [notes](../reviews/n.md).\n\n"
        "## Next\n\nText.\n");
    EXPECT_TRUE(SpecLog::loopLogPointer(paragraphLog).isEmpty())
        << "a paragraph row is the log itself; the link is not a pointer";

    const QString plainPointer = QStringLiteral(
        "# Spec\n\n## 8. Loop log\n\n"
        "Rows live in [the log](../reviews/ANTS-9999-loop-log.md).\n\n"
        "## 9. Next\n\nText.\n");
    EXPECT_EQ(SpecLog::loopLogPointer(plainPointer),
              QStringLiteral("../reviews/ANTS-9999-loop-log.md"))
        << "a pointer under a plain Loop log heading was not followed";
}

// T25 (ANTS-7255) — two plain "## Loop log" headings are as ambiguous as two
// Cold-eyes ones (T-ANTS-3651): refuse, and open no third log.
TEST(McpSpecLog, Ants7255RefusesWhenThePlainLoopLogIsDuplicated) {
    const QString before = QStringLiteral(
        "# Spec\n\n## Loop log\n\n- **Loop 1** — a.\n\n"
        "## Notes\n\nProse.\n\n## Loop log\n\n- **Loop 2** — b.\n");
    const SpecLog::EditResult r = SpecLog::appendLoop(
        before, QStringLiteral("Loop 3"), QStringLiteral("c."), {});
    EXPECT_FALSE(r.ok) << "a third log was opened:\n" << r.content.toStdString();
    EXPECT_EQ(r.code, QStringLiteral("unrecognised_format"));
    EXPECT_TRUE(r.error.contains(QStringLiteral("Loop log"))) << r.error.toStdString();
}

// T27 (ANTS-5412) — append_inv strips leaked tool-call markup from `body`
// and `test` and names what it removed.
TEST(McpSpecLog, Ants5412AppendInvScrubsLeakedToolMarkup) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = seedSpec(dir, "ANTS-9999", QString::fromUtf8(kSpec));
    ASSERT_FALSE(p.isEmpty());
    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = dir.path();
    req["id"] = "ANTS-9999";
    req["op"] = "append_inv";
    req["inv_id"] = "INV-3";
    req["body"] = "third invariant.\n<parameter name=\"kind\">fix</parameter>";
    req["test"] = "T3</invoke>";
    const QJsonObject env = rc.cmdSpecLog(req).object();
    ASSERT_TRUE(env.value("ok").toBool()) << "append_inv should succeed";
    EXPECT_EQ(env.value("scrubbed_params").toArray(), QJsonArray{"kind"});
    const QByteArray on = ants_test::slurpBytes(p);
    EXPECT_TRUE(on.contains("third invariant."));
    EXPECT_FALSE(on.contains("<parameter"));
    EXPECT_FALSE(on.contains("</invoke>"));
}

// T28 (ANTS-5690) — a Status written as a list item or a quote is rewritten in
// that form; an absent one is inserted and the reply says inserted:true.
TEST(McpSpecLog, Ants5690ListQuoteAndAbsentStatus) {
    const QString accepted = QStringLiteral("accepted (2026-12-26)");
    const std::pair<const char *, const char *> forms[] = {
        {"# T\n\n- **Kind:** fix.\n- **Status:** draft,\n  loop 1.\n- plain\n\n## 1. A\n",
         "# T\n\n- **Kind:** fix.\n- **Status:** accepted (2026-12-26)\n- plain\n\n## 1. A\n"},
        {"# T\n\n> **Status:** draft,\n> loop 1.\n>\n> Note.\n\n## 1. A\n",
         "# T\n\n> **Status:** accepted (2026-12-26)\n>\n> Note.\n\n## 1. A\n"}};
    for (const auto &[from, to] : forms) {
        const SpecLog::EditResult r = SpecLog::setStatus(QString::fromUtf8(from), accepted);
        ASSERT_TRUE(r.ok) << from << r.error.toStdString();
        EXPECT_EQ(r.content.toStdString(), to);
        EXPECT_EQ(r.previousValue, QStringLiteral("draft, loop 1."));
        EXPECT_EQ(r.newValue, accepted);
        const SpecLog::EditResult more =
            SpecLog::appendStatus(QString::fromUtf8(from), QStringLiteral("Built."));
        ASSERT_TRUE(more.ok) << from;
        EXPECT_TRUE(more.content.contains(QStringLiteral("loop 1. Built.\n")))
            << more.content.toStdString();
    }
    // Absent: after the header fields, else after the title.
    EXPECT_EQ(SpecLog::setStatus(
                  QStringLiteral("# T\n\n**Kind:** fix,\nwrapped.\n**Source:** x.\n\nProse.\n"),
                  accepted).content,
              QStringLiteral("# T\n\n**Kind:** fix,\nwrapped.\n**Source:** x.\n"
                             "**Status:** accepted (2026-12-26)\n\nProse.\n"));
    EXPECT_EQ(SpecLog::setStatus(QStringLiteral("# T\nProse.\n"), accepted).content,
              QStringLiteral("# T\n\n**Status:** accepted (2026-12-26)\n\nProse.\n"));
    EXPECT_EQ(SpecLog::setStatus(QStringLiteral("# T\n"), accepted).content,
              QStringLiteral("# T\n\n**Status:** accepted (2026-12-26)\n"));

    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir, "ANTS-9999", QStringLiteral("# T\n\nProse.\n"));
    RemoteControl rc(nullptr);
    QJsonObject req{{"caller_cwd", dir.path()}, {"id", "ANTS-9999"},
                    {"op", "set_status"}, {"status", accepted}};
    const QJsonObject first = rc.cmdSpecLog(req).object();
    ASSERT_TRUE(first.value("ok").toBool()) << first.value("error").toString().toStdString();
    EXPECT_TRUE(first.value("inserted").toBool());
    EXPECT_EQ(first.value("line").toInt(), 3);
    EXPECT_EQ(first.value("new_status").toString(), accepted);
    EXPECT_FALSE(rc.cmdSpecLog(req).object().contains("inserted"));
}

// T29 (ANTS-5797) — a loop-log section with no rows and no link may name the
// log as a backticked relative path. Another file named in prose is no pointer.
TEST(McpSpecLog, Ants5797BacktickedPathIsAPointer) {
    const auto pointer = [](const char *section) {
        return SpecLog::loopLogPointer(
            QStringLiteral("# T\n\n## Cold-eyes loop log\n\n") + QString::fromUtf8(section));
    };
    EXPECT_EQ(pointer("Rows live in `../reviews/X-loop-log.md`.\n"),
              QStringLiteral("../reviews/X-loop-log.md"));
    EXPECT_EQ(pointer("Rows live in `X-loop-log.md#log`.\n"), QStringLiteral("X-loop-log.md"));
    EXPECT_EQ(pointer("[`docs/reviews/X-loop-log.md`](../reviews/X-loop-log.md)\n"),
              QStringLiteral("../reviews/X-loop-log.md")) << "a link outranks its own label";
    for (const char *none : {"No review ran; see `docs/standards/documentation.md`.\n",
                             "`a-loop-log.md` or `b-loop-log.md`\n",
                             "`/abs/X-loop-log.md`\n", "`~/X-loop-log.md`\n",
                             "- **Loop 1** — see `X-loop-log.md`\n"})
        EXPECT_TRUE(pointer(none).isEmpty()) << none;
}

// T30 — an added Status never comes between a field and the list or fence it
// owns: read back with those lines as its value, a second set_status would
// delete them.
TEST(McpSpecLog, InsertedStatusLeavesAFieldsOwnBlockAlone) {
    const QString first = QStringLiteral("draft");
    const QString second = QStringLiteral("accepted");
    const char *headers[] = {
        "**Kind:** fix.\n**Depends on:**\n- ANTS-1\n- ANTS-2\n",
        "**Depends on:**\n\n- ANTS-1\n\n- ANTS-2\n",
        "**Depends on:** these:\n1. ANTS-1\n2. ANTS-2\n",
        "**Example:**\n```\nANTS-1\n```\n",
        "- **Kind:** fix.\n- **Depends on:**\n  - ANTS-1\n",
        "> **Depends on:**\n> - ANTS-1\n"};
    for (const char *header : headers) {
        const QString before =
            QStringLiteral("# T\n\n") + QString::fromUtf8(header) + QStringLiteral("\n## 1. A\n");
        const SpecLog::EditResult one = SpecLog::setStatus(before, first);
        ASSERT_TRUE(one.ok) << header;
        EXPECT_EQ(one.newValue, first) << one.content.toStdString();
        const SpecLog::EditResult two = SpecLog::setStatus(one.content, second);
        ASSERT_TRUE(two.ok) << header;
        QStringList left = two.content.split(QLatin1Char('\n'));
        EXPECT_EQ(left.removeIf([](const QString &l) {
                      return l.contains(QStringLiteral("**Status:** accepted")); }), 1);
        EXPECT_EQ(left.join(QLatin1Char('\n')).toStdString(), before.toStdString())
            << two.content.toStdString();
        EXPECT_TRUE(two.content.contains(QStringLiteral("**Status:** accepted\n")
                                         + (header[0] == '*' ? "**" : header[0] == '-' ? "- **" : "> **")))
            << "the Status is not above the field that owns the block:\n"
            << two.content.toStdString();
    }
}

// T31 — a loop log named in backticks ends `loop-log.md`, the form
// spec_query's gate_drift reads, and may be named from the project root.
TEST(McpSpecLog, BacktickedLoopLogMayBeRootRelative) {
    EXPECT_TRUE(SpecLog::loopLogPointer(QStringLiteral(
        "# T\n\n## Loop log\n\nThe loop is in `main-loop.md`.\n")).isEmpty());

    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString spec = seedSpec(dir, "ANTS-9999", QStringLiteral(
        "# T\n\n## Loop log\n\nSee `docs/reviews/X-loop-log.md`.\n"));
    const QByteArray specBefore = ants_test::slurpBytes(spec);
    ASSERT_TRUE(QDir(dir.path()).mkpath("docs/reviews"));
    const QString log = dir.path() + "/docs/reviews/X-loop-log.md";
    { QFile f(log); ASSERT_TRUE(f.open(QIODevice::WriteOnly));
      f.write("# X\n\n## Loop log\n\n- **Loop 1** — a.\n"); }
    RemoteControl rc(nullptr);
    const QJsonObject r = rc.cmdSpecLog(QJsonObject{
        {"caller_cwd", dir.path()}, {"id", "ANTS-9999"}, {"op", "append_loop"},
        {"loop_label", "Loop 2"}, {"body", "b."}}).object();
    ASSERT_TRUE(r.value("ok").toBool()) << r.value("error").toString().toStdString();
    EXPECT_EQ(r.value("path").toString(), QStringLiteral("docs/reviews/X-loop-log.md"));
    EXPECT_TRUE(ants_test::slurpBytes(log).contains("- **Loop 2**"));
    EXPECT_EQ(ants_test::slurpBytes(spec), specBefore);
}
