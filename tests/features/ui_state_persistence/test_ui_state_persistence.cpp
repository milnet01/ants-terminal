// Feature-conformance test for ANTS-1150 (Phase 1) — UI / chrome
// state persistence. Hybrid: round-trip Config setters (link
// src/config.cpp) + source-grep on the four dialog files.
//
// INV labels are qualified ANTS-1150-INV-N to avoid cross-spec
// collision (per cold-eyes MEDIUM #13).
//
// INV map (full text in spec.md):
//   1   setSettingsDialogLastTab round-trip (5 + 0)
//   2   setRoadmapActivePreset round-trip + unknown-string fallback
//   3   setRoadmapKindFilters round-trip (sorted on disk)
//   4   setRoadmapStatusFilters round-trip (5-key object)
//   5   setAuditSeverityFilters round-trip (5-key object, mixed)
//   6   setAuditShowNewOnly round-trip
//   7   storeIfChanged short-circuit (rawData byte-equal)
//   8   First-launch defaults (no config.json)
//   9   settingsdialog.cpp wiring (setter + currentChanged + QSignalBlocker)
//   10  roadmapdialog.cpp wiring (setRoadmapActivePreset in BOTH applyPreset
//       AND onCheckboxToggled)
//   11  roadmapdialog.cpp wiring (Kind + Status setter calls)
//   12  roadmapdialog.cpp ctor restore reads three getters; status read
//       gated on Custom preset
//   13  auditdialog.h ctor takes Config* (no nullptr default)
//   14  auditdialog.cpp wiring (severity + show-new-only setter/getter)
//   15  mainwindow.cpp passes &m_config to new AuditDialog (multi-line grep)

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"
#include "config.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <gtest/gtest.h>

// ANTS-1150 source-grep INVs anchor to bundle-supplied absolute paths so
// the test fails loudly if a future build wires the bundle without them,
// rather than silently passing because readFile() returned empty
// (gtest_discover_tests sets CWD to the build dir, where bare relative
// paths like "src/settingsdialog.cpp" don't resolve).
#ifndef SRC_SETTINGSDIALOG_CPP_PATH
#  error "SRC_SETTINGSDIALOG_CPP_PATH must be defined by the bundle's compile defs"
#endif
#ifndef SRC_ROADMAPDIALOG_CPP_PATH
#  error "SRC_ROADMAPDIALOG_CPP_PATH must be defined by the bundle's compile defs"
#endif
#ifndef SRC_AUDITDIALOG_H_PATH
#  error "SRC_AUDITDIALOG_H_PATH must be defined by the bundle's compile defs"
#endif
#ifndef ANTS_AUDITDIALOG_SOURCES
#  error "ANTS_AUDITDIALOG_SOURCES must be defined by the bundle's compile defs"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#  error "ANTS_MAINWINDOW_SOURCES must be defined by the bundle's compile defs"
#endif

ANTS_TEST_SCOPE();

namespace {

std::string readFile(const char *path) {
    std::ifstream f(path);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

// ANTS-1468 — delegate to the shared string/comment-aware extractor;
// prepend the signature so the returned span matches the original
// (signature line through the matching closing brace).
std::string extractBody(const std::string &source, const std::string &sig) {
    const std::string body = ants_test::slurpFunctionBody(source, sig);
    if (body.empty()) return {};
    const auto sigPos = source.find(sig);
    return source.substr(sigPos, source.find('{', sigPos) - sigPos) + body;
}

// Sandboxed Config — sets XDG_CONFIG_HOME, mkpath's the ants-terminal
// dir, returns the temp path. Caller's Config instances see only this
// dir for the lifetime of the QTemporaryDir.
struct Sandbox {
    QTemporaryDir tmp;
    // Declared after tmp, so it restores XDG_CONFIG_HOME before the
    // directory goes; otherwise the next Sandbox or sibling test in the
    // bundle sees a deleted directory.
    ants_test::XdgGuard env;
    QString configDir;
    bool valid() const { return tmp.isValid(); }
    Sandbox() {
        if (!tmp.isValid()) return;
        env.setEnv("XDG_CONFIG_HOME", tmp.path().toLocal8Bit());
        configDir = tmp.path() + "/ants-terminal";
        QDir().mkpath(configDir);
    }
};

// ----- Round-trip lane -----

TEST(UiStatePersistence, Inv1_settingsDialogLastTab) {
    expect_reset();
    Sandbox sb;
    ASSERT_TRUE(sb.valid()) << "ANTS-1150-INV-1 setup";

    {
        Config a;
        a.setSettingsDialogLastTab(5);
    }  // a destroyed — config.json on disk
    {
        Config b;
        expect(b.settingsDialogLastTab() == 5,
               "ANTS-1150-INV-1: setSettingsDialogLastTab(5) round-trip");
    }
    // Default-equal (0) round-trip — first call may no-op (default match)
    // but the read-back must still return 0.
    {
        Config c;
        c.setSettingsDialogLastTab(0);
    }
    {
        Config d;
        expect(d.settingsDialogLastTab() == 0,
               "ANTS-1150-INV-1: setSettingsDialogLastTab(0) round-trip");
    }
    EXPECT_EQ(0, expect_failures()) << "Inv1_settingsDialogLastTab failed";
}

TEST(UiStatePersistence, Inv2_roadmapActivePreset) {
    expect_reset();
    Sandbox sb;
    ASSERT_TRUE(sb.valid()) << "ANTS-1150-INV-2 setup";

    {
        Config a;
        a.setRoadmapActivePreset(QStringLiteral("current"));
    }
    {
        Config b;
        expect(b.roadmapActivePreset() == QStringLiteral("current"),
               "ANTS-1150-INV-2: setRoadmapActivePreset(\"current\") round-trip");
    }
    // Unknown-string fallback: simulate an on-disk corruption (e.g.
    // a future preset enum being downgraded to). The setter has been
    // hardened in ANTS-1179 to reject unknown strings, so the only
    // realistic path to a bogus value on disk is a direct file edit
    // or a forward-version write being read by an older binary.
    // Whatever the source, the getter must still fall back to "full"
    // so the dialog opens in a known-good preset rather than empty.
    {
        // Write a garbage preset directly into config.json, bypassing
        // the setter (mimics a forward-version write or a hand edit).
        const QString cfgPath = QStandardPaths::writableLocation(
                                    QStandardPaths::ConfigLocation)
                                + "/ants-terminal/config.json";
        QFile f(cfgPath);
        QJsonObject obj;
        if (f.exists() && f.open(QIODevice::ReadOnly)) {
            obj = QJsonDocument::fromJson(f.readAll()).object();
            f.close();
        }
        obj["roadmap_active_preset"] = QStringLiteral("garbage-not-a-preset");
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(QJsonDocument(obj).toJson());
            f.close();
        }
    }
    {
        Config d;
        expect(d.roadmapActivePreset() == QStringLiteral("full"),
               "ANTS-1150-INV-2: unknown preset string falls back to \"full\"");
    }
    // ANTS-1179: setter now rejects unknown strings outright (defense
    // at write). Verify the rejection by setting a known value, then
    // attempting to overwrite with garbage, then reading back — the
    // known value should survive.
    {
        Config e;
        e.setRoadmapActivePreset(QStringLiteral("history"));
        e.setRoadmapActivePreset(QStringLiteral("garbage-not-a-preset"));
    }
    {
        Config f;
        expect(f.roadmapActivePreset() == QStringLiteral("history"),
               "ANTS-1179: setRoadmapActivePreset(unknown) is a no-op; "
               "prior known value preserved");
    }
    EXPECT_EQ(0, expect_failures()) << "Inv2_roadmapActivePreset failed";
}

TEST(UiStatePersistence, Inv3_roadmapKindFilters) {
    expect_reset();
    Sandbox sb;
    ASSERT_TRUE(sb.valid()) << "ANTS-1150-INV-3 setup";

    {
        Config a;
        a.setRoadmapKindFilters({QStringLiteral("fix"),
                                 QStringLiteral("audit-fix")});
    }
    {
        Config b;
        const QStringList got = b.roadmapKindFilters();
        QSet<QString> want{QStringLiteral("fix"), QStringLiteral("audit-fix")};
        QSet<QString> have(got.begin(), got.end());
        expect(have == want,
               "ANTS-1150-INV-3: roadmapKindFilters round-trip preserves "
               "set membership");
    }
    // Bonus: stable on-disk ordering — read raw config.json, check
    // the array is sorted ASCII-wise. Only meaningful if the spec's
    // write-side `.sort()` actually fires.
    {
        const QString cfgPath = sb.configDir + "/config.json";
        const std::string raw = readFile(cfgPath.toLocal8Bit().constData());
        // Sorted ASCII: "audit-fix" < "fix" (lex), so the array on
        // disk must show "audit-fix" first.
        const auto a = raw.find("\"audit-fix\"");
        const auto f = raw.find("\"fix\"");
        expect(a != std::string::npos && f != std::string::npos && a < f,
               "ANTS-1150-INV-3: kinds sorted ASCII on disk "
               "(audit-fix before fix)");
    }
    EXPECT_EQ(0, expect_failures()) << "Inv3_roadmapKindFilters failed";
}

TEST(UiStatePersistence, Inv4_roadmapStatusFilters) {
    expect_reset();
    Sandbox sb;
    ASSERT_TRUE(sb.valid()) << "ANTS-1150-INV-4 setup";

    QJsonObject sf;
    sf["done"]        = true;
    sf["planned"]     = false;
    sf["in_progress"] = true;
    sf["considered"]  = false;
    sf["current"]     = true;

    {
        Config a;
        a.setRoadmapStatusFilters(sf);
    }
    {
        Config b;
        const QJsonObject got = b.roadmapStatusFilters();
        const bool ok =
            got.value("done").toBool(false) == true   &&
            got.value("planned").toBool(true) == false &&
            got.value("in_progress").toBool(false) == true &&
            got.value("considered").toBool(true) == false &&
            got.value("current").toBool(false) == true;
        expect(ok, "ANTS-1150-INV-4: roadmapStatusFilters round-trip "
                   "preserves five-key boolean object");
    }
    EXPECT_EQ(0, expect_failures()) << "Inv4_roadmapStatusFilters failed";
}

TEST(UiStatePersistence, Inv5_auditSeverityFilters) {
    expect_reset();
    Sandbox sb;
    ASSERT_TRUE(sb.valid()) << "ANTS-1150-INV-5 setup";

    QJsonObject sev;
    sev["blocker"]  = true;
    sev["critical"] = true;
    sev["major"]    = true;
    sev["minor"]    = false;
    sev["info"]     = false;

    {
        Config a;
        a.setAuditSeverityFilters(sev);
    }
    {
        Config b;
        const QJsonObject got = b.auditSeverityFilters();
        const bool ok =
            got.value("blocker").toBool(false)  == true &&
            got.value("critical").toBool(false) == true &&
            got.value("major").toBool(false)    == true &&
            got.value("minor").toBool(true)     == false &&
            got.value("info").toBool(true)      == false;
        expect(ok, "ANTS-1150-INV-5: auditSeverityFilters round-trip "
                   "preserves five-key boolean object");
    }
    EXPECT_EQ(0, expect_failures()) << "Inv5_auditSeverityFilters failed";
}

TEST(UiStatePersistence, Inv6_auditShowNewOnly) {
    expect_reset();
    Sandbox sb;
    ASSERT_TRUE(sb.valid()) << "ANTS-1150-INV-6 setup";

    {
        Config a;
        a.setAuditShowNewOnly(true);
    }
    {
        Config b;
        expect(b.auditShowNewOnly() == true,
               "ANTS-1150-INV-6: setAuditShowNewOnly(true) round-trip");
    }
    EXPECT_EQ(0, expect_failures()) << "Inv6_auditShowNewOnly failed";
}

// INV-7 — short-circuit on second same-value setter call. Asserts
// at the rawData() in-memory layer (not filesystem mtime — see
// cold-eyes HIGH #5). Sample one of each setter shape.
TEST(UiStatePersistence, Inv7_storeIfChangedShortCircuit) {
    expect_reset();
    Sandbox sb;
    ASSERT_TRUE(sb.valid()) << "ANTS-1150-INV-7 setup";

    Config c;

    // Prime each key with a non-default value.
    c.setSettingsDialogLastTab(3);
    c.setRoadmapActivePreset(QStringLiteral("history"));
    c.setRoadmapKindFilters({QStringLiteral("fix")});
    QJsonObject sf;
    sf["done"] = false;
    c.setRoadmapStatusFilters(sf);
    QJsonObject sev;
    sev["blocker"] = false;
    c.setAuditSeverityFilters(sev);
    c.setAuditShowNewOnly(true);

    // Snapshot, repeat each setter with the SAME value, assert
    // rawData() byte-identical.
    const QJsonObject snap = c.rawData();

    c.setSettingsDialogLastTab(3);
    c.setRoadmapActivePreset(QStringLiteral("history"));
    c.setRoadmapKindFilters({QStringLiteral("fix")});
    c.setRoadmapStatusFilters(sf);
    c.setAuditSeverityFilters(sev);
    c.setAuditShowNewOnly(true);

    expect(c.rawData() == snap,
           "ANTS-1150-INV-7: same-value re-set leaves rawData() "
           "byte-identical (storeIfChanged short-circuit)");

    // rawData() alone cannot see a setter that writes and saves regardless:
    // with the file gone, a save would put it back.
    const QString cfgPath = sb.configDir + "/config.json";
    ASSERT_TRUE(QFile::remove(cfgPath)) << "priming wrote no config.json";
    c.setSettingsDialogLastTab(3);
    c.setRoadmapActivePreset(QStringLiteral("history"));
    c.setRoadmapKindFilters({QStringLiteral("fix")});
    c.setRoadmapStatusFilters(sf);
    c.setAuditSeverityFilters(sev);
    c.setAuditShowNewOnly(true);
    EXPECT_FALSE(QFile::exists(cfgPath))
        << "ANTS-1150-INV-7: a same-value re-set saved config.json again";
    EXPECT_EQ(0, expect_failures()) << "Inv7_storeIfChangedShortCircuit failed";
}

// ANTS-7465 — one rule for every JSON string-list setting: an empty entry in
// the stored array is dropped by the getter (a hand-edited config.json still
// loads).
TEST(UiStatePersistence, StringListGettersDropEmptyEntries) {
    expect_reset();
    Sandbox sb;
    ASSERT_TRUE(sb.valid()) << "ANTS-7465 setup";

    const QJsonArray withEmpty{QStringLiteral("a"), QString(), QStringLiteral("b")};
    const QStringList expected{QStringLiteral("a"), QStringLiteral("b")};
    Config c;
    QJsonObject raw = c.rawData();
    raw["roadmap_expanded_items"] = withEmpty;
    raw["enabled_plugins"] = withEmpty;
    raw["claude_project_dirs"] = withEmpty;
    QJsonObject grants;
    grants["p"] = withEmpty;
    raw["plugin_grants"] = grants;
    c.setRawData(raw);

    expect(c.roadmapExpandedItems() == expected, "ANTS-7465: roadmapExpandedItems drops empties");
    expect(c.enabledPlugins() == expected, "ANTS-7465: enabledPlugins drops empties");
    expect(c.claudeProjectDirs() == expected, "ANTS-7465: claudeProjectDirs drops empties");
    expect(c.pluginGrants(QStringLiteral("p")) == expected, "ANTS-7465: pluginGrants drops empties");
    EXPECT_EQ(0, expect_failures()) << "StringListGettersDropEmptyEntries failed";
}

// INV-8 — first-launch defaults. Fresh Config, no config.json,
// every getter returns the documented default without throwing.
TEST(UiStatePersistence, Inv8_firstLaunchDefaults) {
    expect_reset();
    Sandbox sb;
    ASSERT_TRUE(sb.valid()) << "ANTS-1150-INV-8 setup";

    Config c;
    expect(c.settingsDialogLastTab() == 0,
           "ANTS-1150-INV-8: settingsDialogLastTab default = 0");
    expect(c.roadmapActivePreset() == QStringLiteral("full"),
           "ANTS-1150-INV-8: roadmapActivePreset default = \"full\"");
    expect(c.roadmapKindFilters().isEmpty(),
           "ANTS-1150-INV-8: roadmapKindFilters default = empty list");
    expect(c.roadmapStatusFilters().isEmpty(),
           "ANTS-1150-INV-8: roadmapStatusFilters default = empty object");
    expect(c.auditSeverityFilters().isEmpty(),
           "ANTS-1150-INV-8: auditSeverityFilters default = empty object");
    expect(c.auditShowNewOnly() == false,
           "ANTS-1150-INV-8: auditShowNewOnly default = false");
    EXPECT_EQ(0, expect_failures()) << "Inv8_firstLaunchDefaults failed";
}

// ----- Wiring lane (source-grep) -----

TEST(UiStatePersistence, Inv9_settingsDialogWiring) {
    expect_reset();
    const std::string sd = readFile(SRC_SETTINGSDIALOG_CPP_PATH);
    ASSERT_FALSE(sd.empty()) << "ANTS-1150-INV-9: read settingsdialog.cpp (" << SRC_SETTINGSDIALOG_CPP_PATH << ")";

    expect(contains(sd, "setSettingsDialogLastTab("),
           "ANTS-1150-INV-9: settingsdialog.cpp calls setSettingsDialogLastTab(");
    // currentChanged connect on m_tabs (any of the modern syntaxes).
    expect(contains(sd, "&QTabWidget::currentChanged") ||
           contains(sd, "QTabWidget::currentChanged") ||
           contains(sd, "currentChanged(int)"),
           "ANTS-1150-INV-9: settingsdialog.cpp connects QTabWidget::currentChanged");
    // QSignalBlocker on restore — guards against the restore writing
    // back through the just-installed handler (cold-eyes MEDIUM #9). It
    // must sit in the scope of the restore's own setCurrentIndex.
    expect(std::regex_search(ants_test::stripComments(sd), std::regex(
               R"(QSignalBlocker\s+\w+\(m_tabs\);\s*m_tabs->setCurrentIndex\()")),
           "ANTS-1150-INV-9: the restore's setCurrentIndex runs under a "
           "QSignalBlocker on m_tabs");
    EXPECT_EQ(0, expect_failures()) << "Inv9_settingsDialogWiring failed";
}

// INV-10 to INV-12 were rewritten 2026-09-29, when the roadmap dialog's filters
// became per roadmap tab and per project (user request). The three global keys
// are now a one-time seed, read and never written.
TEST(UiStatePersistence, Inv10_roadmapDialogPresetWriteSites) {
    expect_reset();
    const std::string rd = readFile(SRC_ROADMAPDIALOG_CPP_PATH);
    ASSERT_FALSE(rd.empty()) << "INV-10: read roadmapdialog.cpp";

    // Both places the active tab or its filters change save the view.
    for (const char *fn : {"void RoadmapDialog::applyPreset",
                           "void RoadmapDialog::onCheckboxToggled"}) {
        const std::string body = extractBody(rd, fn);
        expect(!body.empty(), (std::string("INV-10: body extracted: ") + fn).c_str());
        expect(contains(body, "saveViewState()"),
               (std::string("INV-10: saves the view state: ") + fn).c_str());
    }
    EXPECT_EQ(0, expect_failures()) << "Inv10_roadmapDialogPresetWriteSites failed";
}

TEST(UiStatePersistence, Inv11_roadmapDialogKindStatusWiring) {
    expect_reset();
    const std::string rd = readFile(SRC_ROADMAPDIALOG_CPP_PATH);
    ASSERT_FALSE(rd.empty()) << "INV-11: read roadmapdialog.cpp";

    const std::string body = extractBody(rd, "void RoadmapDialog::saveViewState");
    expect(contains(body, "setRoadmapViewState("),
           "INV-11: saveViewState writes the per-project state");
    // ANTS-5214 — the open cards and sections and the scroll anchors joined
    // the per-project state, so their global setters went the same way.
    for (const char *legacy : {"setRoadmapKindFilters(", "setRoadmapStatusFilters(",
                               "setRoadmapActivePreset(", "setRoadmapExpandedItems(",
                               "setRoadmapExpandedSections(", "setRoadmapScrollAnchors("})
        expect(!contains(rd, legacy),
               (std::string("INV-11: the global key is a read-only seed now: ") + legacy).c_str());
    EXPECT_EQ(0, expect_failures()) << "Inv11_roadmapDialogKindStatusWiring failed";
}

TEST(UiStatePersistence, Inv12_roadmapDialogCtorRestore) {
    expect_reset();
    const std::string rd = readFile(SRC_ROADMAPDIALOG_CPP_PATH);
    ASSERT_FALSE(rd.empty()) << "INV-12: read roadmapdialog.cpp";

    expect(contains(rd, "roadmapViewState("), "INV-12: ctor reads roadmapViewState(");
    // The three global getters seed the first project only: each read sits
    // after the `!m_config->hasRoadmapViewStates()` test.
    const auto seed = rd.find("!m_config->hasRoadmapViewStates()");
    expect(seed != std::string::npos, "INV-12: the seed branch is gated");
    for (const char *getter : {"roadmapKindFilters()", "roadmapStatusFilters()",
                               "roadmapActivePreset()", "roadmapExpandedItems()",
                               "roadmapExpandedSections()", "roadmapScrollAnchors()"}) {
        const auto at = rd.find(getter);
        expect(at != std::string::npos && seed != std::string::npos && at > seed,
               (std::string("INV-12: read only in the seed branch: ") + getter).c_str());
        // ANTS-5214 — and only ONCE: a second read elsewhere (the scroll
        // anchor's old key lookup) is a global read after all.
        expect(at == std::string::npos || rd.find(getter, at + 1) == std::string::npos,
               (std::string("INV-12: read exactly once: ") + getter).c_str());
    }
    EXPECT_EQ(0, expect_failures()) << "Inv12_roadmapDialogCtorRestore failed";
}

TEST(UiStatePersistence, Inv13_auditDialogCtorSignature) {
    expect_reset();
    const std::string ah = readFile(SRC_AUDITDIALOG_H_PATH);
    ASSERT_FALSE(ah.empty()) << "ANTS-1150-INV-13: read auditdialog.h";

    // Ctor must take Config* with no nullptr default (cold-eyes HIGH #3).
    // Accept either `Config *config` or `Config* config` etc.
    const bool hasConfigParam =
        contains(ah, "Config *config") ||
        contains(ah, "Config* config") ||
        contains(ah, "Config *cfg")     ||
        contains(ah, "Config* cfg");
    expect(hasConfigParam,
           "ANTS-1150-INV-13: auditdialog.h ctor takes Config* third arg");

    // No `= nullptr` default for the Config arg. Heuristic: find the
    // Config* token in the ctor signature and verify no `= nullptr`
    // follows it before the declaration's `;`. Comments are stripped
    // first: the header's own comment names `Config *config` above the
    // declaration, and an anchor there never reached the signature.
    const std::string ahCode = ants_test::stripComments(ah);
    const char *cfgAnchor = contains(ahCode, "Config *config") ? "Config *config"
                          : contains(ahCode, "Config* config") ? "Config* config"
                          : contains(ahCode, "Config *cfg")    ? "Config *cfg"
                          : contains(ahCode, "Config* cfg")    ? "Config* cfg"
                          : nullptr;
    ASSERT_NE(cfgAnchor, nullptr)
        << "ANTS-1150-INV-13: no Config* parameter left to check for a default";
    {
        // From the Config* token to the end of the declaration.
        const std::string tail = ants_test::regionBetween(ahCode, cfgAnchor, ";");
        const bool defaulted = contains(tail, "= nullptr");
        expect(!defaulted,
               "ANTS-1150-INV-13: Config* third arg has no `= nullptr` "
               "default (cold-eyes HIGH #3 — single call site, no need)");
    }
    EXPECT_EQ(0, expect_failures()) << "Inv13_auditDialogCtorSignature failed";
}

TEST(UiStatePersistence, Inv14_auditDialogWiring) {
    expect_reset();
    const std::string ad = ants_test::slurpAuditDialog();
    ASSERT_FALSE(ad.empty()) << "ANTS-1150-INV-14: read auditdialog.cpp";

    expect(contains(ad, "setAuditSeverityFilters("),
           "ANTS-1150-INV-14: auditdialog.cpp calls setAuditSeverityFilters(");
    expect(contains(ad, "setAuditShowNewOnly("),
           "ANTS-1150-INV-14: auditdialog.cpp calls setAuditShowNewOnly(");
    expect(contains(ad, "auditSeverityFilters()"),
           "ANTS-1150-INV-14: auditdialog.cpp ctor reads auditSeverityFilters()");
    expect(contains(ad, "auditShowNewOnly()"),
           "ANTS-1150-INV-14: auditdialog.cpp ctor reads auditShowNewOnly()");
    EXPECT_EQ(0, expect_failures()) << "Inv14_auditDialogWiring failed";
}

TEST(UiStatePersistence, Inv15_mainWindowAuditDialogCallSite) {
    expect_reset();
    const std::string mw = ants_test::slurpMainWindow();
    ASSERT_FALSE(mw.empty()) << "ANTS-1150-INV-15: read mainwindow.cpp";

    // Multi-line aware: find first `new AuditDialog(` and look up to
    // the matching `)` for `&m_config`. Cold-eyes MEDIUM #12: don't
    // rely on a single-line regex — future ctor line-wraps would
    // silently break the test.
    const auto pos = mw.find("new AuditDialog(");
    ASSERT_NE(pos, std::string::npos)
        << "ANTS-1150-INV-15: `new AuditDialog(` call site not found";

    // Walk forward, paren-counted, until depth returns to 0.
    int depth = 0;
    std::size_t i = pos + std::string("new AuditDialog").size();
    std::size_t end = i;
    while (i < mw.size()) {
        if (mw[i] == '(') {
            ++depth;
        } else if (mw[i] == ')') {
            --depth;
            if (depth == 0) { end = i; break; }
        }
        ++i;
    }
    ASSERT_TRUE(depth == 0 && end != pos)
        << "ANTS-1150-INV-15: could not find matching `)` for "
           "`new AuditDialog(`";

    const std::string ctorArgs = mw.substr(pos, end - pos + 1);
    expect(contains(ctorArgs, "&m_config"),
           "ANTS-1150-INV-15: `new AuditDialog(...)` includes `&m_config` "
           "in its argument list");
    EXPECT_EQ(0, expect_failures()) << "Inv15_mainWindowAuditDialogCallSite failed";
}

// ANTS-6511 — roadmap_view_state is bounded: a write drops entries whose
// roadmap file is gone, and the map never exceeds kMaxPathKeyedEntries.
TEST(UiStatePersistence, Inv16_roadmapViewStateBounded) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QJsonObject state{{"preset", "full"}};
    auto touch = [&](const QString &name) {
        const QString p = sb.tmp.path() + "/" + name;
        QFile f(p);
        EXPECT_TRUE(f.open(QIODevice::WriteOnly)) << p.toStdString();
        return p;
    };
    Config cfg;
    const QString gone = touch("gone.md");
    cfg.setRoadmapViewState(gone, state);
    ASSERT_FALSE(cfg.roadmapViewState(gone).isEmpty());
    QFile::remove(gone);
    const QString live = touch("live.md");
    cfg.setRoadmapViewState(live, state);
    EXPECT_TRUE(cfg.roadmapViewState(gone).isEmpty())
        << "an entry whose roadmap file is gone survived a write";
    EXPECT_FALSE(cfg.roadmapViewState(live).isEmpty());

    QString last;
    for (int i = 0; i < Config::kMaxPathKeyedEntries + 5; ++i) {
        last = touch(QStringLiteral("r%1.md").arg(i));
        cfg.setRoadmapViewState(last, state);
    }
    const auto n = cfg.rawData().value("roadmap_view_state").toObject().size();
    EXPECT_LE(n, Config::kMaxPathKeyedEntries);
    EXPECT_FALSE(cfg.roadmapViewState(last).isEmpty())
        << "the entry just written was evicted";
}

}  // namespace

