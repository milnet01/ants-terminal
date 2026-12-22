// ANTS-3600 — contract-doc ↔ code literal-drift lane, conformance test.
// See spec.md for the full contract. Headless: drives
// FeatureCoverage's two directory-scoped drift lanes directly over a temp
// fixture tree (no QtWidgets, no AuditDialog), asserting INV-1 … INV-13.

#include "featurecoverage.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef ANTS_AUDITDIALOG_SOURCES
#error "ANTS_AUDITDIALOG_SOURCES compile definition required (INV-10 source-grep)"
#endif

namespace {

// Write `content` to `path`, creating parent dirs. Returns false on I/O error.
bool writeFile(const QString &path, const QString &content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    f.write(content.toUtf8());
    return true;
}

// How many finding lines mention `needle`.
int countMentions(const QString &out, const QString &needle) {
    int n = 0;
    const QStringList lines = out.split('\n', Qt::SkipEmptyParts);
    for (const QString &l : lines)
        if (l.contains(needle)) ++n;
    return n;
}

}  // namespace

// INV-1 (unknown symbol flags), INV-3 (doc-B prose does not resolve),
// INV-5 (slash-path literal flags). A real symbol in src/ does NOT flag.
TEST(ContractDocDrift, DriftAndResolve) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();

    ASSERT_TRUE(writeFile(root + "/src/code.cpp",
                          "void realSymbol() {}\n// key: x-checker-data\n"));
    ASSERT_TRUE(writeFile(root + "/docs/standards/doc.md",
                          "Cites `realSymbol` (resolves).\n"
                          "Cites `nonexistent_symbol_xyz` (INV-1).\n"
                          "Cites `archived/unknown` (INV-5 slash-path).\n"
                          "Cites `madeUpToken` (INV-3, only in doc B prose).\n"));
    // doc B mentions madeUpToken as PROSE (no backticks) — it is a *.md body,
    // excluded from the blob, so it must not resolve doc A's citation.
    ASSERT_TRUE(writeFile(root + "/docs/standards/docB.md",
                          "Here madeUpToken appears only as prose.\n"));

    const QString out = FeatureCoverage::runContractDocDriftStandardsCheck(root);

    EXPECT_EQ(countMentions(out, "nonexistent_symbol_xyz"), 1);
    EXPECT_EQ(countMentions(out, "archived/unknown"), 1);
    EXPECT_EQ(countMentions(out, "madeUpToken"), 1);
    EXPECT_EQ(countMentions(out, "realSymbol"), 0);
    EXPECT_EQ(countMentions(out, "x-checker-data"), 0);  // config key resolves
}

// INV-2 — a literal naming a real file is not flagged, even for the
// name-excluded ROADMAP.md/CHANGELOG.md and an extensionless LICENSE
// (the manifest append precedes every walk gate). Deleting the files
// makes all three flag — proving the manifest, not doc prose, resolves them.
TEST(ContractDocDrift, RealFilenamesResolveViaManifest) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();

    ASSERT_TRUE(writeFile(root + "/src/code.cpp", "int x;\n"));
    ASSERT_TRUE(writeFile(root + "/ROADMAP.md", "# roadmap\n"));
    ASSERT_TRUE(writeFile(root + "/CHANGELOG.md", "# changelog\n"));
    ASSERT_TRUE(writeFile(root + "/LICENSE", "MIT\n"));
    ASSERT_TRUE(writeFile(root + "/docs/standards/doc.md",
                          "See `ROADMAP.md`, `CHANGELOG.md` and `LICENSE`.\n"));

    QString out = FeatureCoverage::runContractDocDriftStandardsCheck(root);
    EXPECT_EQ(countMentions(out, "ROADMAP.md"), 0);
    EXPECT_EQ(countMentions(out, "CHANGELOG.md"), 0);
    EXPECT_EQ(countMentions(out, "LICENSE"), 0);

    // Remove the three real files; the citations now drift.
    ASSERT_TRUE(QFile::remove(root + "/ROADMAP.md"));
    ASSERT_TRUE(QFile::remove(root + "/CHANGELOG.md"));
    ASSERT_TRUE(QFile::remove(root + "/LICENSE"));
    out = FeatureCoverage::runContractDocDriftStandardsCheck(root);
    EXPECT_EQ(countMentions(out, "ROADMAP.md"), 1);
    EXPECT_EQ(countMentions(out, "CHANGELOG.md"), 1);
    EXPECT_EQ(countMentions(out, "LICENSE"), 1);
}

// INV-4 — a literal inside a fenced code block is not extracted; the same
// token inline in prose is.
TEST(ContractDocDrift, FencedTokensSkipped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();

    ASSERT_TRUE(writeFile(root + "/src/code.cpp", "int x;\n"));
    ASSERT_TRUE(writeFile(root + "/docs/standards/doc.md",
                          "Inline `driftInline` reference.\n"
                          "\n"
                          "```bash\n"
                          "echo `driftFenced`\n"
                          "```\n"));

    const QString out = FeatureCoverage::runContractDocDriftStandardsCheck(root);
    EXPECT_EQ(countMentions(out, "driftInline"), 1);
    EXPECT_EQ(countMentions(out, "driftFenced"), 0);
}

// INV-6 — an allowlisted token is never reported; #-comment and blank lines
// are ignored and surrounding whitespace is trimmed. Removing the entry
// makes the token flag (proving the allowlist, not blob coincidence — the
// allowlist file's own content is excluded from the blob).
TEST(ContractDocDrift, AllowlistSuppresses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();

    ASSERT_TRUE(writeFile(root + "/src/code.cpp", "int x;\n"));
    ASSERT_TRUE(writeFile(root + "/docs/standards/doc.md",
                          "Cites `someDriftToken` here.\n"));
    ASSERT_TRUE(writeFile(root + "/.ants_doc_drift_allow.txt",
                          "# a whole-line comment\n"
                          "\n"
                          "  someDriftToken  \n"));

    QString out = FeatureCoverage::runContractDocDriftStandardsCheck(root);
    EXPECT_EQ(countMentions(out, "someDriftToken"), 0);

    // Drop the allowlist entirely — the token now drifts.
    ASSERT_TRUE(QFile::remove(root + "/.ants_doc_drift_allow.txt"));
    out = FeatureCoverage::runContractDocDriftStandardsCheck(root);
    EXPECT_EQ(countMentions(out, "someDriftToken"), 1);
}

// INV-9 (ANTS-3849 form) — each lane is silent when ITS OWN directory is
// absent, and reports when it is present. Before the split one runner scanned
// whichever of the two existed; now the standards lane must stay empty for a
// specs-only tree, which is what makes the two categories separable.
TEST(ContractDocDrift, NoOpAndPartialDir) {
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ASSERT_TRUE(writeFile(tmp.path() + "/src/code.cpp", "int x;\n"));
        EXPECT_TRUE(FeatureCoverage::runContractDocDriftStandardsCheck(tmp.path()).isEmpty());
        EXPECT_TRUE(FeatureCoverage::runContractDocDriftSpecsCheck(tmp.path()).isEmpty());
    }
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString root = tmp.path();
        ASSERT_TRUE(writeFile(root + "/src/code.cpp", "int x;\n"));
        // Only docs/specs/ present (no docs/standards/).
        ASSERT_TRUE(writeFile(root + "/docs/specs/ANTS-9001.md",
                              "Cites `driftInSpecsOnly` token.\n"));
        EXPECT_EQ(countMentions(FeatureCoverage::runContractDocDriftSpecsCheck(root),
                                "driftInSpecsOnly"), 1);
        EXPECT_TRUE(FeatureCoverage::runContractDocDriftStandardsCheck(root).isEmpty())
            << "the standards lane must not report a docs/specs/ finding";
    }
}

// INV-12 (ANTS-3849) — the two lanes partition the corpus: a drifting token in
// each directory is reported by its own lane and by neither the other. This is
// the whole point of the split, and it is what a single shared category could
// not give. Asserted in BOTH directions, because a lane that scanned both dirs
// would pass a one-directional check.
TEST(ContractDocDrift, LanesPartitionByDirectory) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();

    ASSERT_TRUE(writeFile(root + "/src/code.cpp", "int x;\n"));
    ASSERT_TRUE(writeFile(root + "/docs/standards/std.md",
                          "Cites `driftOnlyInStandards` token.\n"));
    ASSERT_TRUE(writeFile(root + "/docs/specs/ANTS-9002.md",
                          "Cites `driftOnlyInSpecs` token.\n"));

    const QString std_ = FeatureCoverage::runContractDocDriftStandardsCheck(root);
    const QString spec = FeatureCoverage::runContractDocDriftSpecsCheck(root);

    EXPECT_EQ(countMentions(std_, "driftOnlyInStandards"), 1);
    EXPECT_EQ(countMentions(std_, "driftOnlyInSpecs"), 0);
    EXPECT_EQ(countMentions(spec, "driftOnlyInSpecs"), 1);
    EXPECT_EQ(countMentions(spec, "driftOnlyInStandards"), 0);
}

// INV-13 (ANTS-4994) — the specs lane reads a spec's design discussion as
// design: a name under a Problem / Out of scope / Open questions / Rejected /
// Why not heading, at any depth below it, and every name in a superseded
// spec, is not reported. A claim of fact under any other heading still is,
// and the standards lane is unchanged.
TEST(ContractDocDrift, SpecDesignSectionsSkipped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();

    ASSERT_TRUE(writeFile(root + "/src/code.cpp", "int x;\n"));
    const QString body =
        "# ANTS-9003 — fixture\n\n"
        "**Status:** accepted (2026-11-21).\n\n"
        "## 1. Problem\n\n`goneInProblem` was removed.\n\n"
        "### 1.1 Timeline\n\n`goneInProblemChild` too.\n\n"
        "## 2. Invariants\n\n- INV-1 — `testNamedButMissing` locks it.\n\n"
        "## 3. Out of scope\n\n`neverBuilt` waits.\n\n"
        "## Open questions\n\n`maybeLater`?\n\n"
        "## 4.a Rejected — a flag\n\n`rejectedFlag`.\n\n"
        "## Why not a cache\n\n`notACache`.\n\n"
        "## Non-goals\n\n`notAGoal`.\n\n"
        "## Alternatives considered\n\n`otherWay`.\n\n"
        "## 5. Tests\n\n`test_missing_file.cpp`.\n";
    ASSERT_TRUE(writeFile(root + "/docs/specs/ANTS-9003.md", body));
    ASSERT_TRUE(writeFile(root + "/docs/specs/ANTS-9004.md",
                          "# ANTS-9004\n\n**Status:** superseded (2026-11-21) by ANTS-9003.\n\n"
                          "## Invariants\n\n`goneWithItsSpec`.\n"));
    ASSERT_TRUE(writeFile(root + "/docs/standards/std.md",
                          "## Out of scope\n\n`standardsStillFlag`.\n"));

    const QString spec = FeatureCoverage::runContractDocDriftSpecsCheck(root);
    for (const char *design : {"goneInProblem`", "goneInProblemChild", "neverBuilt",
                               "maybeLater", "rejectedFlag", "notACache",
                               "goneWithItsSpec", "notAGoal", "otherWay"})
        EXPECT_EQ(countMentions(spec, design), 0) << design << "\n" << spec.toStdString();
    EXPECT_EQ(countMentions(spec, "testNamedButMissing"), 1) << spec.toStdString();
    EXPECT_EQ(countMentions(spec, "test_missing_file.cpp"), 1) << spec.toStdString();
    EXPECT_EQ(countMentions(FeatureCoverage::runContractDocDriftStandardsCheck(root),
                            "standardsStillFlag"), 1);
}

// INV-11 (ANTS-3849) — a `<head>:<line|json-literal>` citation is not
// extracted: source spells the head and the literal separately, so the joined
// form can never resolve. Path-shaped heads were 49.5% of this lane's findings
// on the Ants corpus; widening to any head took a further 14.9%, measured at
// 128 of 129 residual heads resolving in source. The bare path is still in
// scope (INV-5), and a head carrying a colon (`Qt::CaseSensitive`) is not a
// citation.
TEST(ContractDocDrift, PathLineCitationsSkipped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = tmp.path();

    ASSERT_TRUE(writeFile(root + "/src/code.cpp", "int x;\n"));
    ASSERT_TRUE(writeFile(root + "/docs/standards/doc.md",
                          "Cites `src/gone.cpp:2540` (citation, skipped).\n"
                          "Cites `gone.cpp:39-49` (range citation, skipped).\n"
                          "Cites `applyGone:3118` (symbol:line, skipped).\n"
                          "Cites `gone_checked:false` (field:value, skipped).\n"
                          "Cites `src/gone.cpp` (bare path, still flags).\n"
                          "Cites `Gone::method` (scoped name, still flags).\n"));

    const QString out = FeatureCoverage::runContractDocDriftStandardsCheck(root);
    EXPECT_EQ(countMentions(out, "src/gone.cpp:2540"), 0);
    EXPECT_EQ(countMentions(out, "gone.cpp:39-49"), 0);
    EXPECT_EQ(countMentions(out, "applyGone:3118"), 0);
    EXPECT_EQ(countMentions(out, "gone_checked:false"), 0);
    EXPECT_EQ(countMentions(out, "`src/gone.cpp`"), 1);
    EXPECT_EQ(countMentions(out, "Gone::method"), 1);
}

// INV-10 — the registered audit check leaves the output filter uncapped
// (maxLines = 0), so no finding is dropped past the default 100-line cap.
// Source-grep over auditdialog.cpp's populateChecks (the feature test cannot
// exercise applyFilter, so this is a registration invariant).
TEST(ContractDocDrift, RegistrationUncapped) {
    const QString src = QString::fromStdString(ants_test::slurpAuditDialog());
    ASSERT_FALSE(src.isEmpty());
    // ANTS-3849 — BOTH lanes are registered and both must stay uncapped. The
    // needle is the quoted id, not the bare prefix: "contract_doc_drift" is a
    // prefix of both ids, so a prefix search would find the first block twice
    // and report the second as covered without ever looking at it.
    for (const char *id : {"\"contract_doc_drift_standards\"",
                           "\"contract_doc_drift_specs\""}) {
        const int idx = src.indexOf(QString::fromLatin1(id));
        ASSERT_GE(idx, 0) << id << " not registered in auditdialog.cpp";
        // This registration only: up to the next one.
        const int next = src.indexOf(QStringLiteral("addInProcessCheck("), idx);
        ASSERT_GT(next, idx) << "no registration follows " << id;
        const QString window = src.mid(idx, next - idx);
        EXPECT_TRUE(window.contains(QStringLiteral("maxLines = 0")))
            << id << " must set c.filter.maxLines = 0 (INV-10)";
    }
}
