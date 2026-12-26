// Source-grep harness for ANTS-1306 — locks the wiring contract and
// load-bearing logic markers for the `task_priors` MCP tool. See
// spec.md and docs/specs/ANTS-1306-task-priors-mcp-bundled-context.md.
//
// The later cases run cmdTaskPriors itself on a RemoteControl with no
// MainWindow.

#include "../../_support/expect.h"

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include "claudeintegration.h"
#include "remotecontrol.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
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

ANTS_TEST_SCOPE();

namespace {


// Slice cmdTaskPriors's body so logic-marker assertions don't match
// stray text elsewhere in the file.
std::string fnBody(const std::string &src, const char *decl) {
    const auto pos = src.find(decl);
    if (pos == std::string::npos) return {};
    auto end = src.find("\nQJsonDocument RemoteControl::cmd",
                        pos + std::string(decl).size());
    if (end == std::string::npos) end = src.size();
    return src.substr(pos, end - pos);
}

}  // namespace

TEST(McpTaskPriors, WiringAndLogicContract) {
    expect_reset();

    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::slurpRemoteControl();
    const std::string ciCpp = ants_test::slurpClaudeIntegration();
    const std::string mwCpp = ants_test::slurpMainWindow();

    const std::string body =
        fnBody(rcCpp, "QJsonDocument RemoteControl::cmdTaskPriors(");

    // INV-1 — declaration + definition + anchor.
    expect(ants_test::contains(rcHdr, "cmdTaskPriors(const QJsonObject &req)"),
           "INV-1", "cmdTaskPriors decl missing from remotecontrol.h");
    expect(!body.empty(),
           "INV-1", "cmdTaskPriors definition missing from remotecontrol.cpp");
    expect(ants_test::contains(rcCpp, "ANTS-1306"),
           "INV-1", "ANTS-1306 anchor comment missing");

    // INV-2 — the three extraction regexes + a stopword set.
    // ANTS-7275 — the prefix comes from idPrefixPattern, as kIdPrefixShape's.
    expect(ants_test::contains(rcCpp, "-[0-9]{3,}\\\\b"),
           "INV-2", "prefix-agnostic id regex missing (ANTS-6256)");
    expect(ants_test::contains(rcCpp, "cpp|cc|cxx|c|h|hpp|hh|hxx|py|lua|sh|md|json|cmake|txt"),
           "INV-2", "path-extension regex set missing");
    expect(ants_test::contains(rcCpp, "[A-Za-z_][A-Za-z0-9_]{3,}"),
           "INV-2", "term regex missing");
    expect(ants_test::contains(rcCpp, "taskPriorStopwords"),
           "INV-2", "stopword set helper missing");

    // INV-3 — refusal codes.
    expect(ants_test::contains(body, "bad_args"),
           "INV-3", "bad_args refusal missing");
    expect(ants_test::contains(body, "no_project"),
           "INV-3", "no_project refusal missing");

    // INV-4 — composes over cmdRoadmapQuery + cmdGitState.
    expect(ants_test::contains(body, "cmdRoadmapQuery"),
           "INV-4", "does not compose over cmdRoadmapQuery");
    expect(ants_test::contains(body, "include_body"),
           "INV-4", "roadmap query does not request include_body");
    expect(ants_test::contains(ants_test::squashWhitespace(body), "rq[\"limit\"] = 500;"),
           "INV-4", "roadmap query limit:500 missing");
    expect(ants_test::contains(body, "cmdGitState"),
           "INV-4", "does not compose over cmdGitState");

    // INV-5 — id boost + descending score sort.
    expect(ants_test::contains(body, "score += 5"),
           "INV-5", "+5 id-in-filename boost missing");
    // ANTS-6131 — the buckets rank through tpEmitRanked.
    const std::string ranker =
        fnBody(rcCpp, "void tpEmitRanked(");
    expect(ants_test::contains(body, "tpEmitRanked(") && ants_test::contains(ranker, "a.score > b.score"),
           "INV-5", "descending score sort comparator missing");

    // INV-6 — caps with defaults + clamp. CapsDefaultAndClamp drives the
    // card cap; the other three share its lambda.
    for (const char *row : {"clampCap(\"max_specs\", 5)",
                            "clampCap(\"max_cards\", 5)",
                            "clampCap(\"max_commits\", 5)",
                            "clampCap(\"max_adrs\", 3)"}) {
        expect(ants_test::contains(body, row), "INV-6: cap default", row);
    }

    // INV-7 — envelope keys.
    for (const char *k : {"\"terms\"", "\"ids\"", "\"paths\"",
                          "\"specs\"", "\"specs_count\"",
                          "\"roadmap_cards\"", "\"cards_count\"",
                          "\"commits\"", "\"commits_count\"",
                          "\"adrs\"", "\"adrs_count\""}) {
        std::string msg = std::string("INV-7 envelope key ") + k;
        expect(ants_test::contains(body, k), "INV-7", msg.c_str());
    }

    // INV-8 — MainWindow registration, Required contract.
    expect(ants_test::contains(mwCpp, "registerToolProvider(\"task_priors\""),
           "INV-8", "task_priors not registered in mainwindow.cpp");
    {
        // ANTS-3681 — this one registration entry, up to the next
        // registerToolProvider( call, not a byte window that also read
        // the neighbouring entry's contract.
        const std::string window = ants_test::regionBetween(
            mwCpp, "registerToolProvider(\"task_priors\"",
            "registerToolProvider(");
        expect(ants_test::contains(window, "CallerCwdContract::Required"),
               "INV-8", "task_priors registration not Required");
    }

    // INV-9 — callerCwdContractFor Required branch.
    expect(ClaudeIntegration::callerCwdContractFor(QStringLiteral("task_priors")) ==
               ClaudeIntegration::CallerCwdContract::Required,
           "INV-9", "callerCwdContractFor missing task_priors Required");

    // INV-10 — kindForName "context" bucket: task_priors' own branch.
    const std::string kinds = ants_test::slurpFunctionBody(
        ants_test::stripComments(ciCpp), "QString kindForName(");
    expect(ants_test::contains(ants_test::regionBetween(kinds, "\"task_priors\"", "if (name"),
               "\"context\""),
           "INV-10", "kindForName missing task_priors -> context");

    // INV-11 — token-cost ledger: the row itself.
    expect(ants_test::contains(ants_test::squashWhitespace(ciCpp),
               "{QStringLiteral(\"task_priors\"), {1200, 6000}}"),
           "INV-11", "token-cost {1200,6000} for task_priors missing");

    // INV-12 — tools/list schema.
    expect(ants_test::contains(ciCpp, "t[\"name\"] = \"task_priors\""),
           "INV-12", "tools/list schema entry for task_priors missing");
    {
        const auto pos = ciCpp.find("t[\"name\"] = \"task_priors\"");
        const auto endp = ciCpp.find("tools.append(t);", pos);
        const std::string block =
            (pos == std::string::npos || endp == std::string::npos)
                ? std::string()
                : ciCpp.substr(pos, endp - pos);
        expect(ants_test::contains(block, "selection_hint"),
               "INV-12", "task_priors schema missing selection_hint");
        expect(ants_test::contains(block, "\"description\""),
               "INV-12", "task_priors schema missing description prop");
        expect(ants_test::mcpRequiresArg(block, "description") &&
               ants_test::mcpRequiresArg(block, "caller_cwd"),
               "INV-12", "task_priors required args missing");
    }

    EXPECT_EQ(0, expect_failures());
}

// ---------------------------------------------------------------------------
// ANTS-4460 / ANTS-4376 — behavioural: a project whose specs are NOT `ANTS-*`
// is seen.
//
// task_priors is the sibling ANTS-4376's fix did not reach. It hard-coded both
// the `docs/specs` directory and the `ANTS-*.md` glob, so on any project whose
// id prefix is not ANTS it reported `specs_count: 0` with `ok:true` — which is
// indistinguishable from "no spec mentions this task". This project's prefix
// simply happens to be ANTS.
//
// The file header above says this verb is not GUI-free-exercisable. It is:
// task_priors resolves its root through resolveRootCanonical(m_main, req),
// which honours caller_cwd, exactly as invariant_check does — and invariant_check
// is exercised this way in tests/features/mcp_invariant_check/.

TEST(McpTaskPriors, ScansSpecsOfAnyProjectPrefix) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/docs/specs")));

    const auto write = [&](const QString &rel, const QString &body) {
        QFile f(root + QLatin1Char('/') + rel);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body.toUtf8());
    };
    // LottoTracker's real shape: a non-ANTS prefix AND a topic suffix.
    write(QStringLiteral("docs/specs/LOTTO-0001-ticket-tracker.md"),
          QStringLiteral("# LOTTO-0001 — tickets\n\n"
                         "The ticket scanner reads a barcode off the slip.\n"));

    QJsonObject req;
    req[QStringLiteral("caller_cwd")]  = root;
    req[QStringLiteral("description")] = QStringLiteral("barcode scanner slip");

    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdTaskPriors(req).object();

    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out.value(QStringLiteral("specs_count")).toInt(), 1)
        << "a spec whose id prefix is not ANTS must still be READ: "
        << QJsonDocument(out).toJson().toStdString();
}

// ANTS-5801 — roadmap_query cuts a page to a byte budget even under an explicit
// limit (ANTS-5651), and this verb read only the first page: 10 of 3963 cards on
// this project, so what it offered was whatever the oldest cards happened to say.
TEST(McpTaskPriors, ScoresCardsPastTheFirstPage) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QFile f(root + QStringLiteral("/ROADMAP.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QByteArray roadmap = "# Roadmap\n\n## Work\n\n";
    const QByteArray filler(1500, 'x');
    for (int i = 1; i <= 120; ++i)
        roadmap += "- 📋 [ANTS-" + QByteArray::number(i) + "] **Card number " + QByteArray::number(i)
                   + ".**\n  " + filler + "\n";
    roadmap += "- 📋 [ANTS-500] **The zebrafish card.**\n";
    f.write(roadmap);
    f.close();

    QJsonObject req;
    req[QStringLiteral("caller_cwd")]  = root;
    req[QStringLiteral("description")] = QStringLiteral("zebrafish");
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdTaskPriors(req).object();

    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    const QJsonArray cards = out.value(QStringLiteral("roadmap_cards")).toArray();
    ASSERT_EQ(cards.size(), 1) << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(cards.at(0).toObject().value(QStringLiteral("id")).toString(),
              QStringLiteral("ANTS-500"));
}

// ANTS-5801 — a word a quarter of the cards hold says nothing about a task, so
// it does not score. A rarer word and a named path score above a merely uncommon
// one. A description of nothing but common words still gets its matches.
TEST(McpTaskPriors, CommonWordsDoNotScoreCards) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QFile f(root + QStringLiteral("/ROADMAP.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QByteArray roadmap = "# Roadmap\n\n## Work\n\n";
    for (int i = 1; i <= 60; ++i)
        roadmap += "- 📋 [ANTS-" + QByteArray::number(i) + "] **The common widget number "
                   + QByteArray::number(i) + (i <= 6 ? ", uncommon." : ".") + "**\n";
    roadmap += "- 📋 [ANTS-900] **The zebrafish card.**\n"
               "- 📋 [ANTS-901] **Change src/a.cpp here.**\n";
    f.write(roadmap);
    f.close();

    const auto cardIds = [&](const QString &description) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")]  = root;
        req[QStringLiteral("description")] = description;
        req[QStringLiteral("max_cards")]   = 20;
        RemoteControl rc(nullptr);
        QStringList ids;
        const QJsonObject out = rc.cmdTaskPriors(req).object();
        for (const QJsonValue v : out.value(QStringLiteral("roadmap_cards")).toArray())
            ids.append(v.toObject().value(QStringLiteral("id")).toString());
        return ids;
    };

    // `common` and `widget` sit on most cards; only the rare words place any.
    EXPECT_EQ(cardIds(QStringLiteral("common widget zebrafish")),
              QStringList{QStringLiteral("ANTS-900")});

    // A rare word outranks an uncommon one, and a path outranks a rare word.
    const QStringList ranked = cardIds(QStringLiteral("zebrafish uncommon src/a.cpp"));
    ASSERT_GE(ranked.size(), 3) << ranked.join(' ').toStdString();
    EXPECT_EQ(ranked.at(0), QStringLiteral("ANTS-901"));
    EXPECT_EQ(ranked.at(1), QStringLiteral("ANTS-900"));

    // Nothing but common words: they still find their cards.
    EXPECT_EQ(cardIds(QStringLiteral("common widget")).size(), 20);
}

// INV-6 — the card cap: default 5, clamped to 1..20.
TEST(McpTaskPriors, CapsDefaultAndClamp) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QFile f(root + QStringLiteral("/ROADMAP.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QByteArray roadmap = "# Roadmap\n\n## Work\n\n";
    for (int i = 1; i <= 30; ++i)
        roadmap += "- 📋 [ANTS-" + QByteArray::number(i) + "] **The zebrafish card "
                   + QByteArray::number(i) + ".**\n";
    f.write(roadmap);
    f.close();

    const auto cards = [&](const QJsonValue &cap) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")]  = root;
        req[QStringLiteral("description")] = QStringLiteral("zebrafish");
        if (!cap.isNull()) req[QStringLiteral("max_cards")] = cap;
        RemoteControl rc(nullptr);
        return rc.cmdTaskPriors(req).object()
            .value(QStringLiteral("roadmap_cards")).toArray().size();
    };
    EXPECT_EQ(cards(QJsonValue()), 5);
    EXPECT_EQ(cards(0), 1);
    EXPECT_EQ(cards(99), 20);
}

// The `specs_dir` override is honoured, so a project that keeps its specs
// somewhere other than docs/specs is not silently invisible either (ANTS-2160).
TEST(McpTaskPriors, HonoursTheSpecsDirOverride) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/.ants")));
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/design/contracts")));

    const auto write = [&](const QString &rel, const QString &body) {
        QFile f(root + QLatin1Char('/') + rel);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body.toUtf8());
    };
    write(QStringLiteral(".ants/project.json"),
          QStringLiteral("{\"specs_dir\": \"design/contracts\"}"));
    write(QStringLiteral("design/contracts/DOOM-0331-bloom.md"),
          QStringLiteral("# DOOM-0331 — bloom\n\n"
                         "The bloom pass blurs the framebuffer.\n"));

    QJsonObject req;
    req[QStringLiteral("caller_cwd")]  = root;
    req[QStringLiteral("description")] = QStringLiteral("bloom framebuffer blur");

    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdTaskPriors(req).object();

    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out.value(QStringLiteral("specs_count")).toInt(), 1)
        << "specs_dir was ignored: " << QJsonDocument(out).toJson().toStdString();
    // The reported path must be relative to the override, not to docs/specs.
    const QJsonArray specs = out.value(QStringLiteral("specs")).toArray();
    ASSERT_EQ(specs.size(), 1);
    EXPECT_EQ(specs.at(0).toObject().value(QStringLiteral("path")).toString(),
              QStringLiteral("design/contracts/DOOM-0331-bloom.md"));
}

// ANTS-6256 — an id in the description is recognised whatever the project's
// prefix, so its card gets the id boost. The description also names a word
// only the other card holds; without the boost that card ranks first.
TEST(McpTaskPriors, RecognisesIdsOfAnyProjectPrefix) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QFile f(root + QStringLiteral("/ROADMAP.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("# Roadmap\n\n## Work\n\n"
            "- 📋 [DOOM-0041] **The zebrafish card.**\n"
            "- 📋 [DOOM-0042] **The other card.**\n");
    f.close();

    QJsonObject req;
    req[QStringLiteral("caller_cwd")]  = root;
    req[QStringLiteral("description")] = QStringLiteral("Fix doom-0042 and the zebrafish");
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdTaskPriors(req).object();

    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out.value(QStringLiteral("ids")).toArray(),
              (QJsonArray{QStringLiteral("DOOM-0042")}))
        << QJsonDocument(out).toJson().toStdString();
    const QJsonArray cards = out.value(QStringLiteral("roadmap_cards")).toArray();
    ASSERT_FALSE(cards.isEmpty()) << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(cards.at(0).toObject().value(QStringLiteral("id")).toString(),
              QStringLiteral("DOOM-0042"))
        << QJsonDocument(out).toJson().toStdString();
}

// ANTS-7275 — a digit-led prefix that kIdPrefixShape accepts, such as 3D_E,
// is an id too.
TEST(McpTaskPriors, RecognisesDigitLedPrefixes) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]  = root;
    req[QStringLiteral("description")] = QStringLiteral("Fix 3D_E-0042 in the renderer");
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdTaskPriors(req).object();
    EXPECT_EQ(out.value(QStringLiteral("ids")).toArray(),
              (QJsonArray{QStringLiteral("3D_E-0042")}))
        << QJsonDocument(out).toJson().toStdString();
}

// ANTS-6256 — an id needs three or more digits after its dash, as every id in
// the roadmap store has (2026-11-15), so UTF-8, SHA-1 and x86-64 are not ids.
TEST(McpTaskPriors, VersionLikeTokensAreNotIds) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    QJsonObject req;
    req[QStringLiteral("caller_cwd")]  = root;
    req[QStringLiteral("description")] = QStringLiteral("decode UTF-8 and SHA-1 on x86-64");
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdTaskPriors(req).object();
    EXPECT_TRUE(out.value(QStringLiteral("ids")).toArray().isEmpty())
        << QJsonDocument(out).toJson().toStdString();
}

// ANTS-6775 — a spec named <ID>-<topic>.md gets the +5 id boost when the
// description names <ID>. Neither body holds a needle, so only the boost lists a
// spec. DEMO-00012-x starts with the text DEMO-0001 but is another id.
TEST(McpTaskPriors, SpecIdBoostIgnoresTheTopicSuffix) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(QDir().mkpath(root + QStringLiteral("/docs/specs")));

    const auto write = [&](const QString &rel, const QString &body) {
        QFile f(root + QLatin1Char('/') + rel);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(body.toUtf8());
    };
    write(QStringLiteral("docs/specs/DEMO-0001-topic.md"),
          QStringLiteral("# Topic\n\nNothing the description names.\n"));
    write(QStringLiteral("docs/specs/DEMO-00012-x.md"),
          QStringLiteral("# Other\n\nNothing the description names.\n"));

    QJsonObject req;
    req[QStringLiteral("caller_cwd")]  = root;
    req[QStringLiteral("description")] = QStringLiteral("DEMO-0001");
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdTaskPriors(req).object();

    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    const QJsonArray specs = out.value(QStringLiteral("specs")).toArray();
    ASSERT_EQ(specs.size(), 1) << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(specs.at(0).toObject().value(QStringLiteral("id")).toString(),
              QStringLiteral("DEMO-0001-topic"));
    EXPECT_EQ(specs.at(0).toObject().value(QStringLiteral("score")).toInt(), 5);
}
