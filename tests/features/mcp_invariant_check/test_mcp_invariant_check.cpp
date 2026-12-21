// Source-grep harness for ANTS-1308 — locks the wiring contract for
// the `invariant_check` MCP tool. See spec.md.
//
// Exit 0 = all 8 invariants hold.

#include "../../_support/expect.h"
#include "remotecontrol.h"

#include <string>

#include <gtest/gtest.h>
#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include "../../_support/srcgrep.h"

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

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

std::string extractFunctionBody(const std::string &src,
                                const std::string &declarationStart) {
    const auto pos = src.find(declarationStart);
    if (pos == std::string::npos) return {};
    auto end = src.find("\nQJsonDocument RemoteControl::cmd",
                        pos + declarationStart.size());
    if (end == std::string::npos) end = src.size();
    return src.substr(pos, end - pos);
}

}  // namespace

TEST(McpInvariantCheck, WiringContract) {
    expect_reset();

    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string ciCpp = ants_test::slurpClaudeIntegration();
    const std::string mwCpp = ants_test::slurpMainWindow();

    // INV-1 — declaration on RemoteControl.
    expect(contains(rcHdr, "cmdInvariantCheck(const QJsonObject &req)"),
           "INV-1",
           "cmdInvariantCheck decl missing from src/remotecontrol.h");

    // INV-2 — definition + ANTS-1308 anchor.
    const std::string body =
        extractFunctionBody(rcCpp,
            "QJsonDocument RemoteControl::cmdInvariantCheck(");
    expect(!body.empty(),
           "INV-2a",
           "cmdInvariantCheck body missing from the remotecontrol TUs");
    expect(contains(rcCpp, "ANTS-1308"),
           "INV-2b",
           "cmdInvariantCheck section must carry an ANTS-1308 anchor");

    // INV-3 — bad_files refusal.
    expect(contains(body, "bad_files"),
           "INV-3",
           "cmdInvariantCheck must refuse missing/empty files with "
           "code:bad_files");

    // INV-4 — directory walk via QDir + ANTS-*.md filter. ANTS-7433 — the
    // walk is scanSpecDir, which the verb reaches through matchInvariantSpecs.
    const std::string walk =
        ants_test::slurpFunctionBody(rcCpp, "void scanSpecDir(") +
        ants_test::slurpFunctionBody(rcCpp, "void forEachSpecFile(");
    expect(contains(body, "matchInvariantSpecs("),
           "INV-4",
           "cmdInvariantCheck must match specs through matchInvariantSpecs");
    expect(contains(walk, "QDir"),
           "INV-4a",
           "scanSpecDir's walker (forEachSpecFile) must iterate via QDir");
    // ANTS-4376 — this assertion used to REQUIRE the `ANTS-*.md` glob, which
    // pinned the defect: the verb saw nothing on any project whose id prefix
    // is not ANTS (LottoTracker 0 specs scanned where spec_query lists 8,
    // DOOM 0 where it lists 19, OneUp 0). Inverted deliberately — a
    // project-prefix-specific glob must never come back.
    expect(!contains(ants_test::stripComments(body), "ANTS-*.md"),
           "INV-4b",
           "cmdInvariantCheck must NOT filter specs by a project-specific "
           "prefix glob — it saw nothing on every project but this one");
    expect(contains(body, "specsDir"),
           "INV-4c",
           "cmdInvariantCheck must honour .ants/project.json specs_dir "
           "rather than hard-coding docs/specs");

    // INV-5 — shared parser delegation.
    expect(contains(walk, "parseSpecBody"),
           "INV-5",
           "cmdInvariantCheck must delegate parsing to the shared "
           "parseSpecBody helper (single-source the parser)");

    // INV-6 — mainwindow registration.
    expect(contains(mwCpp, "registerToolProvider(\"invariant_check\""),
           "INV-6a",
           "MainWindow must register \"invariant_check\" via "
           "registerToolProvider");
    expect(contains(mwCpp, "cmdInvariantCheck"),
           "INV-6b",
           "MainWindow registration must delegate to "
           "m_remoteControl->cmdInvariantCheck");

    // INV-7 — tools/list schema entry.
    expect(contains(ciCpp, "t[\"name\"] = \"invariant_check\""),
           "INV-7a",
           "tools/list block must register an \"invariant_check\" "
           "entry");
    {
        // ANTS-3720 — self-sizing descriptor block. This was a fixed 3000-byte
        // window from the ANTS-1308 anchor, which ANTS-3699's `mode` property
        // pushed `req.append("files")` straight past: a scrape that measures
        // the descriptor's length, not the wiring it claims to lock.
        const std::string region =
            ants_test::mcpToolDescriptor(ciCpp, "invariant_check");
        ASSERT_FALSE(region.empty())
            << "invariant_check descriptor block not found in "
               "src/claudeintegration.cpp";
        expect(ants_test::mcpRequiresArg(region, "files"),
               "INV-7b",
               "invariant_check schema must mark \"files\" as required");
        expect(ants_test::mcpRequiresArg(region, "caller_cwd"),
               "INV-7c",
               "invariant_check schema must mark \"caller_cwd\" as "
               "required");
        expect(contains(region, "minItems"),
               "INV-7d",
               "invariant_check schema's files array must declare a "
               "minItems constraint (non-empty)");
    }

    // INV-8 — Required contract.
    {
        const auto pos = ciCpp.find(
            "callerCwdContractFor(const QString &toolName)");
        ASSERT_NE(pos, std::string::npos);
        const auto end = ciCpp.find("\n}\n", pos);
        ASSERT_NE(end, std::string::npos);
        const std::string fn = ciCpp.substr(pos, end - pos);
        const auto branch = fn.find("\"invariant_check\"");
        ASSERT_NE(branch, std::string::npos)
            << "invariant_check must have an explicit branch in "
               "callerCwdContractFor";
        const auto eol = fn.find('\n', branch);
        ASSERT_NE(eol, std::string::npos);
        const std::string line = fn.substr(branch, eol - branch);
        expect(line.find("C::Required;") != std::string::npos,
               "INV-8",
               "invariant_check must be classified C::Required");
    }
    EXPECT_EQ(0, expect_failures());
}

namespace {

// Seed <root>/docs/specs/<id>.md with one INV bullet whose body is long
// enough that its presence or absence is unmistakable in the envelope.
void seedSpec(const QString &root, const QString &id, const QString &mentions) {
    QDir(root).mkpath(QStringLiteral("docs/specs"));
    QFile f(root + QStringLiteral("/docs/specs/") + id + QStringLiteral(".md"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    f.write((QStringLiteral("# ") + id + QStringLiteral(" — seeded\n\n"
            "**Status:** accepted.\n\n## 2. Surface\n\nTouches `") + mentions +
            QStringLiteral("` in anger.\n\n## 3. Invariants\n\n"
            "- **INV-1** — ") + QString(400, QLatin1Char('x')) +
            QStringLiteral(". *Test:* T1.\n"
            "- **INV-2** — ") + QString(400, QLatin1Char('y')) +
            QStringLiteral(". *Test:* T2.\n")).toUtf8());
}

QJsonObject runCheck(const QString &root, const QString &file,
                     const QString &mode) {
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    QJsonArray files;
    files.append(file);
    req[QStringLiteral("files")] = files;
    if (!mode.isEmpty()) req[QStringLiteral("mode")] = mode;
    return rc.cmdInvariantCheck(req).object();
}

}  // namespace

// INV-9 (ANTS-3699) — summary is the DEFAULT shape: the match list survives,
// the invariant BODIES do not, and the envelope says so. The whole point is
// that a caller who knows nothing about `mode` gets the cheap answer, so the
// default is what this pins.
TEST(McpInvariantCheck, Ants3699SummaryOmitsBodiesByDefault) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("ANTS-9001"),
             QStringLiteral("src/widget.cpp"));

    const QJsonObject env =
        runCheck(dir.path(), QStringLiteral("src/widget.cpp"), QString());
    ASSERT_TRUE(env.value("ok").toBool());
    ASSERT_EQ(env.value("matched_count").toInt(), 1);
    EXPECT_EQ(env.value("mode").toString(), "summary");
    EXPECT_FALSE(env.value("invariants_included").toBool());

    const QJsonObject spec =
        env.value("matched_specs").toArray().at(0).toObject();
    EXPECT_EQ(spec.value("id").toString(), "ANTS-9001");
    EXPECT_EQ(spec.value("path").toString(), "docs/specs/ANTS-9001.md");
    EXPECT_EQ(spec.value("matched_terms").toArray().size(), 1);
    // The count is the real one even though the bodies are gone — that is what
    // makes the summary a usable answer rather than a truncation.
    EXPECT_EQ(spec.value("invariants_count").toInt(), 2);
    EXPECT_FALSE(spec.contains("invariants"))
        << "summary mode must OMIT invariant bodies, not shorten them";
    EXPECT_TRUE(env.contains("hint"))
        << "a summary with matches must say how to get the bodies";
}

// INV-10 (ANTS-3699) — mode:"full" restores the bodies verbatim, and the
// envelope's shape flags flip with it.
TEST(McpInvariantCheck, Ants3699FullRestoresBodies) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("ANTS-9002"),
             QStringLiteral("src/widget.cpp"));

    const QJsonObject env = runCheck(dir.path(),
                                     QStringLiteral("src/widget.cpp"),
                                     QStringLiteral("full"));
    ASSERT_TRUE(env.value("ok").toBool());
    ASSERT_EQ(env.value("matched_count").toInt(), 1);
    EXPECT_EQ(env.value("mode").toString(), "full");
    EXPECT_TRUE(env.value("invariants_included").toBool());
    EXPECT_FALSE(env.contains("hint"));

    const QJsonObject spec =
        env.value("matched_specs").toArray().at(0).toObject();
    const QJsonArray invs = spec.value("invariants").toArray();
    ASSERT_EQ(invs.size(), 2);
    EXPECT_EQ(spec.value("invariants_count").toInt(), invs.size());
    EXPECT_TRUE(invs.at(0).toObject().value("body").toString().contains(
        QString(400, QLatin1Char('x'))))
        << "full mode must carry the invariant body verbatim";
}

// INV-11 (ANTS-3699) — an unknown mode refuses rather than silently picking
// one. A typo'd "brief" that quietly returned summary would look identical to
// a spec with no invariants.
TEST(McpInvariantCheck, Ants3699UnknownModeRefuses) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("ANTS-9003"),
             QStringLiteral("src/widget.cpp"));

    const QJsonObject env = runCheck(dir.path(),
                                     QStringLiteral("src/widget.cpp"),
                                     QStringLiteral("brief"));
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(), "bad_mode");
}

// ANTS-6131 — a `specs_dir` naming a FILE is treated as unset (ANTS-2160
// INV-5), so the scan reads docs/specs, as spec_query's list does. This verb
// used the file path as a folder and read nothing.
TEST(McpInvariantCheck, Ants6131SpecsDirNamingAFileFallsBack) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("ANTS-9004"),
             QStringLiteral("src/widget.cpp"));
    QDir(dir.path()).mkpath(QStringLiteral(".ants"));
    QFile notes(dir.path() + QStringLiteral("/notes.md"));
    ASSERT_TRUE(notes.open(QIODevice::WriteOnly));
    notes.close();
    QFile cfg(dir.path() + QStringLiteral("/.ants/project.json"));
    ASSERT_TRUE(cfg.open(QIODevice::WriteOnly));
    cfg.write(R"({"specs_dir":"notes.md"})");
    cfg.close();

    const QJsonObject env =
        runCheck(dir.path(), QStringLiteral("src/widget.cpp"), QString());
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("matched_count").toInt(), 1);
    EXPECT_FALSE(env.value("scanned_nothing").toBool());
}

// ANTS-4376 — behavioural: a project whose specs are NOT `ANTS-*` is seen.
// The guard above only proves the bad glob is gone; this proves the verb
// actually reads such a project's specs.
TEST(McpInvariantCheck, ScansSpecsOfAnyProjectPrefix) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(QDir().mkpath(root + "/docs/specs"));

    const auto write = [&](const QString &rel, const QString &body) {
        QFile f(root + QLatin1Char('/') + rel);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body.toUtf8());
    };
    // LottoTracker's real shape: a non-ANTS prefix AND a topic suffix.
    write(QStringLiteral("docs/specs/LOTTO-0001-ticket-tracker.md"),
          QStringLiteral("# LOTTO-0001 — tickets\n\n"
                         "## 3. Invariants\n\n"
                         "- **INV-1** — `check.py` holds. *Test:* a test.\n"));
    write(QStringLiteral("docs/specs/DOOM-0331-bloom.md"),
          QStringLiteral("# DOOM-0331 — bloom\n\n"
                         "## 3. Invariants\n\n"
                         "- **INV-1** — unrelated. *Test:* a test.\n"));

    QJsonObject req;
    req["caller_cwd"] = root;
    QJsonArray files; files.append(QStringLiteral("check.py"));
    req["files"] = files;

    RemoteControl rc(nullptr, nullptr);
    const QJsonObject out = rc.cmdInvariantCheck(req).object();

    EXPECT_TRUE(out.value("ok").toBool());
    EXPECT_EQ(out.value("specs_scanned").toInt(), 2)
        << "both specs must be READ, whatever their id prefix";
    EXPECT_EQ(out.value("matched_count").toInt(), 1)
        << "and only the one citing check.py matches";
}

// ANTS-4376 / ANTS-4374 — a scan that read NOTHING must be distinguishable
// from a scan that read specs and matched none. Those were the same envelope
// for three sessions, which is what let a blind verb read as an all-clear.
TEST(McpInvariantCheck, ScanningNothingIsDistinguishableFromMatchingNothing) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QJsonObject req;
    req["caller_cwd"] = root;
    QJsonArray files; files.append(QStringLiteral("src/x.cpp"));
    req["files"] = files;

    RemoteControl rc(nullptr, nullptr);
    // (a) no specs dir at all — scanned nothing.
    const QJsonObject none = rc.cmdInvariantCheck(req).object();
    EXPECT_TRUE(none.value("ok").toBool());
    EXPECT_EQ(none.value("matched_count").toInt(), 0);
    EXPECT_TRUE(none.value("scanned_nothing").toBool())
        << "matched_count:0 with nothing read must say so";
    EXPECT_FALSE(none.value("hint").toString().isEmpty());

    // (b) a real spec that simply does not mention the file — matched
    // nothing, but DID look. No scanned_nothing marker.
    ASSERT_TRUE(QDir().mkpath(root + "/docs/specs"));
    QFile f(root + "/docs/specs/PROJ-0001-thing.md");
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("# PROJ-0001 — thing\n\n## 3. Invariants\n\n"
            "- **INV-1** — about something else. *Test:* a test.\n");
    f.close();
    const QJsonObject looked = rc.cmdInvariantCheck(req).object();
    EXPECT_EQ(looked.value("matched_count").toInt(), 0);
    EXPECT_EQ(looked.value("specs_scanned").toInt(), 1);
    EXPECT_FALSE(looked.contains("scanned_nothing"))
        << "it looked and found nothing — that is the legitimate case";
}

// ANTS-4644 — a spec cites a module the way a human writes it, so the
// project-relative form this verb's own description prescribes is the one that
// matches nothing. Reproduced in this repo: docs/specs/ANTS-2161-auto-detect-non-standard-layout.md, which
// governs op:detect, cites `projectsettings.cpp` and is invisible to a query
// for `src/projectsettings.cpp`.
TEST(McpInvariantCheck, Ants4644PathSuffixFallbackRescuesAConfidentZero) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("PROJ-0007"),
             QStringLiteral("services/auth.py"));

    const QJsonObject env =
        runCheck(dir.path(),
                 QStringLiteral("src/finbreak/services/auth.py"), QString());
    ASSERT_TRUE(env.value("ok").toBool());
    ASSERT_EQ(env.value("matched_count").toInt(), 1)
        << "the prescribed path form must not answer a confident zero";
    EXPECT_TRUE(env.value("fallback_match").toBool());
    EXPECT_EQ(env.value("fallback_kind").toString(), "path_suffix");
    // A rescued hit that looks like a direct hit is a different lie from the
    // one being fixed — say which form actually matched.
    EXPECT_EQ(env.value("matched_as").toObject()
                  .value("src/finbreak/services/auth.py").toString(),
              "services/auth.py");
    EXPECT_FALSE(env.value("hint").toString().isEmpty());
}

// ANTS-4566 — ANTS-4644's rescue fires only on a ZERO, so the worse case went
// unfixed: a query that matches ONE spec, on an incidental mention, never
// learns that the spec actually GOVERNING the file cites it by basename. An
// empty result prompts a second look; a confident single result does not — and
// write-code Phase 0 designs the edit against whatever came back.
TEST(McpInvariantCheck, Ants4566NearMissIsReportedBesideAConfidentHit) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    // The reporter's shape: a packaging spec mentions the full path once in a
    // list, and the spec that sets the file's contract names it by basename.
    seedSpec(dir.path(), QStringLiteral("PROJ-0025"),
             QStringLiteral("src/ui/card.cpp"));
    seedSpec(dir.path(), QStringLiteral("PROJ-0017"),
             QStringLiteral("card.cpp"));

    const QJsonObject env =
        runCheck(dir.path(), QStringLiteral("src/ui/card.cpp"), QString());
    ASSERT_TRUE(env.value("ok").toBool());

    // matched_specs keeps its exact meaning: the direct hit, and only it.
    ASSERT_EQ(env.value("matched_count").toInt(), 1);
    EXPECT_EQ(env.value("matched_specs").toArray().at(0).toObject()
                  .value("id").toString(), "PROJ-0025");
    EXPECT_FALSE(env.value("fallback_match").toBool())
        << "the rescue must NOT fire — this is a non-empty result, which is "
           "precisely why the near miss was invisible";

    // …and the governing spec is surfaced beside it rather than merged in.
    const QJsonArray near = env.value("basename_matches").toArray();
    ASSERT_EQ(near.size(), 1)
        << "the spec citing the file by basename must be reported";
    EXPECT_EQ(near.at(0).toObject().value("id").toString(), "PROJ-0017");
    EXPECT_EQ(near.at(0).toObject().value("matched_terms").toArray()
                  .at(0).toString(), "card.cpp")
        << "say WHICH shorter form matched, so a near miss never passes for "
           "a direct hit";
    EXPECT_EQ(env.value("basename_matches_count").toInt(), 1);
    EXPECT_FALSE(env.value("basename_matches_hint").toString().isEmpty());
}

// ANTS-4566 — the field is emitted only when it says something. A direct hit
// with nothing citing the file by a shorter form must not carry an empty array
// on every call.
TEST(McpInvariantCheck, Ants4566NoNearMissMeansNoField) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("PROJ-0026"),
             QStringLiteral("src/ui/card.cpp"));

    const QJsonObject env =
        runCheck(dir.path(), QStringLiteral("src/ui/card.cpp"), QString());
    ASSERT_EQ(env.value("matched_count").toInt(), 1);
    EXPECT_FALSE(env.contains("basename_matches"))
        << "absent means no spec cites it by a shorter form, which is the "
           "same answer an empty array gives at a cost";
}

// ANTS-4644 — the bare basename is its own tier because it is the one that can
// collide, and it is also the tier the ANTS-2161 case needs.
TEST(McpInvariantCheck, Ants4644BasenameIsItsOwnTier) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("PROJ-0008"),
             QStringLiteral("projectsettings.cpp"));

    const QJsonObject env =
        runCheck(dir.path(), QStringLiteral("src/projectsettings.cpp"),
                 QString());
    ASSERT_EQ(env.value("matched_count").toInt(), 1);
    EXPECT_TRUE(env.value("fallback_match").toBool());
    EXPECT_EQ(env.value("fallback_kind").toString(), "basename")
        << "a basename hit must be reported as one, not as a path match";
    EXPECT_EQ(env.value("matched_as").toObject()
                  .value("src/projectsettings.cpp").toString(),
              "projectsettings.cpp");
}

// ANTS-4644 — the basename tier is GATED behind the fuller forms, so an
// unrelated `auth.py` elsewhere in the corpus cannot dilute a good answer.
TEST(McpInvariantCheck, Ants4644BasenameTierGatedBehindFullerForms) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("PROJ-0009"),
             QStringLiteral("services/auth.py"));
    seedSpec(dir.path(), QStringLiteral("PROJ-0010"),
             QStringLiteral("auth.py"));   // a different module, same basename

    const QJsonObject env =
        runCheck(dir.path(),
                 QStringLiteral("src/finbreak/services/auth.py"), QString());
    ASSERT_EQ(env.value("matched_count").toInt(), 1)
        << "the colliding basename must not be admitted once a longer form hit";
    EXPECT_EQ(env.value("matched_specs").toArray().at(0).toObject()
                  .value("id").toString(), "PROJ-0009");
    EXPECT_EQ(env.value("fallback_kind").toString(), "path_suffix");
}

// ANTS-4644 — a direct hit must stay a direct hit, and say so. `fallback_match`
// is emitted on every reply: an absent flag is exactly how the defect above
// reads to a caller that cannot tell which build it is talking to.
TEST(McpInvariantCheck, Ants4644DirectHitNeverFallsBack) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("PROJ-0011"),
             QStringLiteral("src/widget.cpp"));

    const QJsonObject env =
        runCheck(dir.path(), QStringLiteral("src/widget.cpp"), QString());
    ASSERT_EQ(env.value("matched_count").toInt(), 1);
    ASSERT_TRUE(env.contains("fallback_match"));
    EXPECT_FALSE(env.value("fallback_match").toBool());
    EXPECT_FALSE(env.contains("matched_as"));
    EXPECT_FALSE(env.contains("fallback_kind"));
}

// ANTS-4645 — the envelope is confident and complete-looking, and the ROADMAP
// was never in scope. The harm case is a NON-zero answer, so the scope note
// rides on a matching reply too, not only on an empty one.
TEST(McpInvariantCheck, Ants4645SaysTheRoadmapWasNotConsulted) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("PROJ-0012"),
             QStringLiteral("src/registry.py"));

    const QJsonObject env =
        runCheck(dir.path(), QStringLiteral("src/registry.py"), QString());
    ASSERT_EQ(env.value("matched_count").toInt(), 1);
    ASSERT_TRUE(env.contains("roadmap_scanned"))
        << "an absent flag is indistinguishable from a build that never checked";
    EXPECT_FALSE(env.value("roadmap_scanned").toBool());
    EXPECT_TRUE(env.value("scope_note").toString().contains("roadmap_query"))
        << "the note must name where roadmap coverage actually comes from";
}

// ANTS-4742 — a zero that is NOT `scanned_nothing` must say WHY it can be
// wrong.
//
// Every match tier here keys on the PATH: as given, with leading components
// stripped, or by bare filename. A spec that cites the module by SYMBOL carries
// no path form at all, so no suffix of the path can reach it — and the reply
// then reads "no spec governs this file", which is the opposite of the truth.
//
// The direction is what makes it worth a field. write-code's Phase 0 makes this
// the first lookup, ahead of the first line of code: a false zero sends the
// session to write against no contract, while a false hit is visible and gets
// read. On the reporting session the missed spec was the one that DECIDED the
// fix — it named the remedy as the opposite of the one the finding implied, so
// a session trusting the zero would have shipped the wrong fix and it would
// have passed its tests.
TEST(McpInvariantCheck, Ants4742ZeroSaysMatchingIsByPathOnly) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    // The reporter's shape: the governing spec names the module by SYMBOL, so
    // no path form of it appears anywhere in the document.
    seedSpec(dir.path(), QStringLiteral("PROJ-0019"),
             QStringLiteral("vault_migration.resume"));

    const QJsonObject env = runCheck(
        dir.path(), QStringLiteral("services/vault_migration.py"), QString());
    ASSERT_EQ(env.value("matched_count").toInt(), 0);
    ASSERT_GT(env.value("total_scanned").toInt(), 0)
        << "specs WERE read — this is not the scanned_nothing case";
    EXPECT_FALSE(env.contains("scanned_nothing"))
        << "the two zeroes are different and must stay distinguishable";

    EXPECT_TRUE(env.value("path_match_only").toBool())
        << "a silent zero is indistinguishable from a genuine absence";
    const QString hint = env.value("hint").toString();
    EXPECT_TRUE(hint.contains(QStringLiteral("PATH substring")))
        << "the hint must say what was actually matched against";
    EXPECT_TRUE(hint.contains(QStringLiteral("workspace_search")))
        << "naming the cheap fallback is what makes the hint actionable";

    // It fires ONLY on the zero. A reply that matched something is not in
    // doubt, and a constant flag would be noise. Without this arm the test is
    // satisfied by an implementation that flags every call.
    seedSpec(dir.path(), QStringLiteral("PROJ-0020"),
             QStringLiteral("services/vault_migration.py"));
    const QJsonObject hit = runCheck(
        dir.path(), QStringLiteral("services/vault_migration.py"), QString());
    ASSERT_GT(hit.value("matched_count").toInt(), 0);
    EXPECT_FALSE(hit.contains("path_match_only"));
}

// ANTS-4744 — `paths` is an alias for `files`.
//
// The multi-path verbs disagreed on the name: read_regions takes `items` with
// three aliases, doc_integrity and file_outline take `paths`, and this one took
// `files` alone. A caller arriving from any of the other three paid a round trip
// on a refusal. There is no files-versus-directories distinction behind the
// name — every entry is substring-matched — so the asymmetry was accidental.
TEST(McpInvariantCheck, Ants4744PathsIsAnAliasForFiles) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("PROJ-0044"),
             QStringLiteral("src/store.py"));

    RemoteControl rc(nullptr);
    const auto call = [&](const char *key) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = dir.path();
        QJsonArray a; a.append(QStringLiteral("src/store.py"));
        req[QString::fromUtf8(key)] = a;
        return rc.cmdInvariantCheck(req).object();
    };

    const QJsonObject viaFiles = call("files");
    ASSERT_TRUE(viaFiles.value("ok").toBool());
    ASSERT_EQ(viaFiles.value("matched_count").toInt(), 1);

    const QJsonObject viaPaths = call("paths");
    ASSERT_TRUE(viaPaths.value("ok").toBool())
        << "the alias must not refuse — a wasted round trip is the whole cost";
    EXPECT_EQ(viaPaths.value("matched_count").toInt(),
              viaFiles.value("matched_count").toInt())
        << "the alias must give the SAME answer, not merely an ok one";

    // ANTS-6360 — both names refuse bad_op_combo, naming both in supplied[]
    // (mcp-tools.md, schema hygiene). Picking one hid the caller's mistake.
    {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = dir.path();
        QJsonArray good; good.append(QStringLiteral("src/store.py"));
        QJsonArray bad;  bad.append(QStringLiteral("src/nothing_cited.py"));
        req[QStringLiteral("files")] = good;
        req[QStringLiteral("paths")] = bad;
        const QJsonObject both = rc.cmdInvariantCheck(req).object();
        EXPECT_FALSE(both.value("ok").toBool());
        EXPECT_EQ(both.value("code").toString().toStdString(),
                  std::string("bad_op_combo"));
        const QJsonArray supplied = both.value("supplied").toArray();
        ASSERT_EQ(supplied.size(), 2);
        EXPECT_EQ(supplied.at(0).toString().toStdString(), std::string("files"));
        EXPECT_EQ(supplied.at(1).toString().toStdString(), std::string("paths"));
    }

    // Neither key still refuses, and the refusal names both spellings — which
    // is what makes the correction cheap from the reply alone.
    {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = dir.path();
        const QJsonObject env = rc.cmdInvariantCheck(req).object();
        EXPECT_FALSE(env.value("ok").toBool());
        EXPECT_EQ(env.value("code").toString().toStdString(),
                  std::string("bad_files"));
        EXPECT_TRUE(env.value("error").toString().contains(QStringLiteral("paths")))
            << "the refusal must name the alias it now accepts";
    }
}

// ANTS-4972 — a reply that matched a spec still says matching is by path, so a
// spec citing the module only by symbol is known to be out of reach. The note
// rides on every reply; path_match_only keeps firing only on the zero.
TEST(McpInvariantCheck, Ants4972ScopeNoteSaysPathOnlyOnAHit) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("PROJ-0030"),
             QStringLiteral("services/vault_migration.py"));
    const QJsonObject env = runCheck(
        dir.path(), QStringLiteral("services/vault_migration.py"), QString());
    ASSERT_GT(env.value("matched_count").toInt(), 0);
    const QString note = env.value("scope_note").toString();
    EXPECT_TRUE(note.contains(QStringLiteral("matched by PATH")))
        << "a hit must still say what was matched against: " << note.toStdString();
    EXPECT_TRUE(note.contains(QStringLiteral("SYMBOL")))
        << "and name what that misses: " << note.toStdString();
    EXPECT_TRUE(note.contains(QStringLiteral("workspace_search")))
        << "and the fallback: " << note.toStdString();
    EXPECT_FALSE(env.contains("path_match_only"))
        << "ANTS-4742's flag stays zero-only";
}

// ANTS-5696 — a zero carries the path-only warning in `hint`; `scope_note`
// does not repeat it there, and keeps its roadmap sentence.
TEST(McpInvariantCheck, Ants5696ZeroSaysPathOnlyOnce) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("PROJ-0031"),
             QStringLiteral("services/other_module.py"));
    const QJsonObject env = runCheck(
        dir.path(), QStringLiteral("services/vault_migration.py"), QString());
    ASSERT_EQ(env.value("matched_count").toInt(), 0);
    ASSERT_TRUE(env.value("path_match_only").toBool());
    EXPECT_TRUE(env.value("hint").toString().contains(QStringLiteral("SYMBOL")))
        << "the zero's hint carries the path-only warning";
    const QString note = env.value("scope_note").toString();
    EXPECT_FALSE(note.contains(QStringLiteral("SYMBOL")))
        << "the warning is sent twice: " << note.toStdString();
    EXPECT_TRUE(note.contains(QStringLiteral("roadmap_query")))
        << "the roadmap half stays: " << note.toStdString();
}

// ANTS-5513 — an ADR that names a file is part of what governs it, so it is
// scanned beside the specs. Its README is an index, as task_priors treats it.
TEST(McpInvariantCheck, Ants5513ReadsDecisionsBesideSpecs) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("PROJ-0001"), QStringLiteral("unrelated"));
    const QString decisions = dir.path() + QStringLiteral("/docs/decisions");
    ASSERT_TRUE(QDir().mkpath(decisions));
    for (const char *name : {"0001-use-sqlite.md", "README.md"}) {
        QFile f(decisions + QLatin1Char('/') + QLatin1String(name));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# A decision\n\nThe store lives in src/store.cpp.\n");
    }

    const QJsonObject env = runCheck(dir.path(), QStringLiteral("src/store.cpp"), QString());
    ASSERT_EQ(env.value("matched_count").toInt(), 1) << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(env.value("matched_specs").toArray().at(0).toObject().value("path").toString(),
              QStringLiteral("docs/decisions/0001-use-sqlite.md"));
    EXPECT_EQ(env.value("decisions_scanned").toInt(), 1);
    EXPECT_EQ(env.value("specs_scanned").toInt(), 1) << "its meaning stays specs only";
    EXPECT_EQ(env.value("total_scanned").toInt(), 2);
    EXPECT_TRUE(env.value("scope_note").toString().contains(QStringLiteral("docs/decisions")));
}

// ANTS-6955 — the ADR index is skipped whatever its case, as task_priors skips
// it. A lower-case readme.md used to be read as a decision here.
TEST(McpInvariantCheck, Ants6955DecisionsIndexSkippedIgnoringCase) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString decisions = dir.path() + QStringLiteral("/docs/decisions");
    ASSERT_TRUE(QDir().mkpath(decisions));
    for (const char *name : {"0001-use-sqlite.md", "readme.md"}) {
        QFile f(decisions + QLatin1Char('/') + QLatin1String(name));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# A decision\n\nThe store lives in src/store.cpp.\n");
    }

    const QJsonObject env = runCheck(dir.path(), QStringLiteral("src/store.cpp"), QString());
    EXPECT_EQ(env.value("decisions_scanned").toInt(), 1)
        << QJsonDocument(env).toJson().toStdString();
    ASSERT_EQ(env.value("matched_count").toInt(), 1);
    EXPECT_EQ(env.value("matched_specs").toArray().at(0).toObject().value("path").toString(),
              QStringLiteral("docs/decisions/0001-use-sqlite.md"));
}

// A project with ADRs and no specs read something, so its zero is not
// scanned_nothing.
TEST(McpInvariantCheck, Ants5513DecisionsAloneAreAScan) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString decisions = dir.path() + QStringLiteral("/docs/decisions");
    ASSERT_TRUE(QDir().mkpath(decisions));
    QFile f(decisions + QStringLiteral("/0001-a.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("# A decision\n");
    f.close();

    const QJsonObject env = runCheck(dir.path(), QStringLiteral("src/store.cpp"), QString());
    EXPECT_EQ(env.value("matched_count").toInt(), 0);
    EXPECT_FALSE(env.contains("scanned_nothing"));
    EXPECT_TRUE(env.value("path_match_only").toBool());
}

// ANTS-5270 — with no spec scanned, a shorter-form mention in a phase document
// is coincidence far more often than contract, so only its count is reported.
// The direct hit stays: a phase document naming the full path is ANTS-1880's
// contract, and dropping it as the finding suggested would break that.
TEST(McpInvariantCheck, Ants5270NoSpecsScannedKeepsOnlyTheNearMissCount) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString phases = dir.path() + QStringLiteral("/docs/phases");
    ASSERT_TRUE(QDir().mkpath(phases));
    const auto seedPhase = [&](const QString &name, const QByteArray &cites) {
        QFile f(phases + QLatin1Char('/') + name);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# A phase\n\nTouches " + cites + ".\n");
    };
    seedPhase(QStringLiteral("phase_01.md"), "src/ui/card.cpp");
    seedPhase(QStringLiteral("phase_02.md"), "card.cpp");

    const QJsonObject env =
        runCheck(dir.path(), QStringLiteral("src/ui/card.cpp"), QString());
    ASSERT_EQ(env.value("specs_scanned").toInt(), 0);
    EXPECT_EQ(env.value("matched_count").toInt(), 1) << "the direct hit stays";
    EXPECT_FALSE(env.contains("basename_matches"));
    EXPECT_EQ(env.value("basename_matches_count").toInt(), 1) << "never silently dropped";
    const QString hint = env.value("basename_matches_hint").toString();
    EXPECT_TRUE(hint.contains(QStringLiteral("no spec"))) << hint.toStdString();
    EXPECT_TRUE(hint.contains(QStringLiteral("workspace_search"))) << hint.toStdString();
}

// ANTS-6332 — in a linked worktree whose branch lacks the specs, the hint names
// the main checkout, not a setting that is already right.
TEST(McpInvariantCheck, Ants6332WorktreeHintNamesTheMainCheckout) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString base = QFileInfo(tmp.path()).canonicalFilePath();
    const QString main = base + "/main";
    const QString side = base + "/side";
    ASSERT_TRUE(QDir().mkpath(main + "/.git/worktrees/side"));
    ASSERT_TRUE(QDir().mkpath(main + "/docs/specs"));
    ASSERT_TRUE(QDir().mkpath(side));
    QFile link(side + "/.git");
    ASSERT_TRUE(link.open(QIODevice::WriteOnly));
    link.write(("gitdir: " + main + "/.git/worktrees/side\n").toUtf8());
    link.close();
    // git's back-reference from the worktree dir to this `.git` (ANTS-7005).
    QFile back(main + "/.git/worktrees/side/gitdir");
    ASSERT_TRUE(back.open(QIODevice::WriteOnly));
    back.write((side + "/.git\n").toUtf8());
    back.close();

    QJsonObject req;
    req["caller_cwd"] = side;
    req["files"] = QJsonArray{QStringLiteral("src/x.cpp")};
    RemoteControl rc(nullptr, nullptr);
    const QJsonObject env = rc.cmdInvariantCheck(req).object();
    EXPECT_TRUE(env.value("scanned_nothing").toBool());
    EXPECT_EQ(env.value("main_checkout").toString(), main);
    EXPECT_TRUE(env.value("hint").toString().contains(main)) << env.value("hint").toString().toStdString();
    EXPECT_FALSE(env.value("hint").toString().contains("Set `specs_dir`"));

    // ANTS-7005 — a `.git` file that only claims that worktree dir: its
    // back-reference names side's `.git`, so no main checkout is named.
    const QString unpacked = base + "/unpacked";
    ASSERT_TRUE(QDir().mkpath(unpacked));
    QFile claim(unpacked + "/.git");
    ASSERT_TRUE(claim.open(QIODevice::WriteOnly));
    claim.write(("gitdir: " + main + "/.git/worktrees/side\n").toUtf8());
    claim.close();
    QJsonObject foreignReq = req;
    foreignReq["caller_cwd"] = unpacked;
    const QJsonObject foreign = rc.cmdInvariantCheck(foreignReq).object();
    EXPECT_TRUE(foreign.value("scanned_nothing").toBool());
    EXPECT_FALSE(foreign.contains("main_checkout"))
        << "an unverified .git file named the main checkout: "
        << foreign.value("main_checkout").toString().toStdString();
    EXPECT_TRUE(foreign.value("hint").toString().contains("specs_dir"));

    // The main checkout without the specs: the ordinary hint stands.
    ASSERT_TRUE(QDir(main + "/docs/specs").removeRecursively());
    const QJsonObject bare = rc.cmdInvariantCheck(req).object();
    EXPECT_FALSE(bare.contains("main_checkout"));
    EXPECT_TRUE(bare.value("hint").toString().contains("specs_dir"));
}

// ANTS-5414 — max_specs caps matched_specs (default 50, clamped 1-200).
// matched_count is the length of the returned array, so a zero still means
// nothing matched; matched_total is how many matched before the cap, and
// truncated says the cap cut the list.
TEST(McpInvariantCheck, Ants5414MaxSpecsCapsTheMatchList) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    for (const char *id : {"ANTS-9101", "ANTS-9102", "ANTS-9103"})
        seedSpec(dir.path(), QString::fromLatin1(id),
                 QStringLiteral("src/widget.cpp"));

    auto run = [&](const QJsonValue &maxSpecs) {
        RemoteControl rc(nullptr);
        QJsonObject req;
        req[QStringLiteral("caller_cwd")] = dir.path();
        req[QStringLiteral("files")] =
            QJsonArray{QStringLiteral("src/widget.cpp")};
        if (!maxSpecs.isUndefined()) req[QStringLiteral("max_specs")] = maxSpecs;
        return rc.cmdInvariantCheck(req).object();
    };

    const QJsonObject capped = run(2);
    ASSERT_TRUE(capped.value("ok").toBool());
    EXPECT_EQ(capped.value("matched_specs").toArray().size(), 2);
    EXPECT_EQ(capped.value("matched_count").toInt(), 2);
    EXPECT_EQ(capped.value("matched_total").toInt(), 3);
    EXPECT_TRUE(capped.value("truncated").toBool());

    const QJsonObject whole = run(QJsonValue(QJsonValue::Undefined));
    EXPECT_EQ(whole.value("matched_count").toInt(), 3);
    EXPECT_EQ(whole.value("matched_total").toInt(), 3);
    EXPECT_FALSE(whole.value("truncated").toBool());

    const QJsonObject floor = run(0);
    EXPECT_EQ(floor.value("matched_specs").toArray().size(), 1)
        << "max_specs below 1 clamps to 1";
}

// INV-23 (ANTS-6498) — a spec longer than the read limit is skipped, not read
// whole into memory.
TEST(McpInvariantCheck, Ants6498OversizedSpecIsSkipped) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    seedSpec(dir.path(), QStringLiteral("ANTS-9001"), QStringLiteral("src/a.cpp"));
    QFile big(dir.path() + QStringLiteral("/docs/specs/ANTS-9002.md"));
    ASSERT_TRUE(big.open(QIODevice::WriteOnly));
    big.write("# ANTS-9002 — huge\n\nTouches `src/a.cpp`.\n\n");
    big.write(QByteArray(5 * 1024 * 1024, 'x'));
    big.close();

    const QJsonObject env = runCheck(dir.path(), QStringLiteral("src/a.cpp"), QString());
    ASSERT_EQ(env.value("matched_count").toInt(), 1) << QJsonDocument(env).toJson().toStdString();
    EXPECT_TRUE(env.value("matched_specs").toArray().at(0).toObject()
                    .value("path").toString().contains(QStringLiteral("ANTS-9001")));
}


// ANTS-7433 — each pass returns its own result: the suffix fallback is a
// function returning what it matched, not a lambda that silently replaces the
// first pass's list through a captured reference.
TEST(McpInvariantCheck, Ants7433FallbackReturnsItsOwnMatches) {
    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string fallback = ants_test::slurpFunctionBody(
        rcCpp, "SuffixFallback suffixFallback(");
    ASSERT_FALSE(fallback.empty()) << "suffixFallback missing";
    EXPECT_EQ(fallback.find("[&]"), std::string::npos)
        << "suffixFallback must not capture by reference";
    const std::string match = ants_test::slurpFunctionBody(
        rcCpp, "InvariantMatches matchInvariantSpecs(");
    EXPECT_NE(match.find("suffixFallback("), std::string::npos);
    EXPECT_NE(match.find("nearMissSpecs("), std::string::npos);
}
