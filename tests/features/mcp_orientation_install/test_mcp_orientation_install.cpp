// ANTS-1897 — MCP discoverability via SessionStart hook installer.
//
// Covers the 14 invariants in docs/specs/ANTS-1897-ants-mcp-discoverability-sessionstart.md.
//   INV-1       content-parity rewrite: byte-identical → idempotent
//               skip; in-version stale body or version bump → rewrite
//               (ANTS-2038)
//   INV-2, 2b   user-owned preserved / first-launch fresh write
//   INV-3       settings.json merge idempotent (marker substring)
//   INV-4       settings.json merge preserves unrelated entries
//   INV-5       disable removes the Ants entry
//   INV-6       selection_hint coverage (source-grep)
//   INV-7       selection_hint shape (≤280 chars, "Use " prefix)
//   INV-9       script exits 0 even when socket absent
//   INV-10      script stdout ≤ 500 bytes (ANTS-5715; was 1400)
//   INV-11      settings.json owner-only perms
//   INV-12      script byte-equality with template after arg()
//   INV-13      bad settings.json — no clobber
//   INV-14      qputenv("ANTS_MCP_SOCKET", ...) after startMcpServer (grep)
//   INV-15      settings.json merge backs off from a concurrent writer

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "antsversion.h"

#include <sys/stat.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "support/testspawn.h"

#include <QProcess>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>

#include "configbackup.h"  // ConfigWriteLock
#include "mcporientation.h"

namespace MO = ants::mcp_orientation;

namespace {

QByteArray readFileBytes(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QByteArray();
    return f.readAll();
}

bool writeFileBytes(const QString &path, const QByteArray &body) {
    QFileInfo fi(path);
    if (!fi.absolutePath().isEmpty()) QDir().mkpath(fi.absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return f.write(body) == body.size();
}

// Binds a unix socket at `path` for the script's `[ -S ]` test. False only
// when python3 cannot be started; a timeout or a failed bind fails the test.
bool bindSocket(const QString &path) {
    QProcess maker;
    maker.start("python3", {"-c",
        QStringLiteral("import socket,sys;"
                       "s=socket.socket(socket.AF_UNIX);"
                       "s.bind(sys.argv[1])"),
        path});
    if (!maker.waitForStarted(5000)) return false;
    QString why;
    EXPECT_TRUE(ants_test::waitForHelper(maker, &why)) << qPrintable(why);
    EXPECT_EQ(maker.exitCode(), 0) << maker.readAllStandardError().constData();
    return true;
}

QString scriptPathIn(const QString &home) {
    return home + QLatin1String("/.config/ants-terminal/hooks/mcp-orientation.sh");
}

QString settingsPathIn(const QString &home) {
    return home + QLatin1String("/.claude/settings.json");
}

QJsonObject readSettings(const QString &home) {
    QFile f(settingsPathIn(home));
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QByteArray raw = f.readAll();
    QJsonParseError pe;
    QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    return doc.isObject() ? doc.object() : QJsonObject();
}

int countAntsEntries(const QJsonObject &settings) {
    const auto sessions = settings.value("hooks").toObject()
                                  .value("SessionStart").toArray();
    int count = 0;
    const QString marker = MO::settingsMarkerSubstring();
    for (const auto &outerV : sessions) {
        const auto inner = outerV.toObject().value("hooks").toArray();
        for (const auto &eV : inner) {
            if (eV.toObject().value("command").toString().contains(marker)) {
                ++count;
            }
        }
    }
    return count;
}

}  // namespace

// ---------------------------------------------------------------------
// INV-1, INV-2 (first-launch), INV-12 — fresh install writes a file
// byte-identical to the template after arg(ANTS_VERSION).
TEST(McpOrientation_Inv2, FirstLaunchWritesFresh) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    auto r = MO::installAt(tmp.path());
    EXPECT_TRUE(r.ok) << r.warning.toStdString();
    EXPECT_TRUE(QFile::exists(scriptPathIn(tmp.path())));

    const QByteArray got = readFileBytes(scriptPathIn(tmp.path()));
    const QByteArray want = MO::orientationScriptTemplate()
                                .arg(QStringLiteral(ANTS_VERSION)).toUtf8();
    EXPECT_EQ(got, want);
}

// INV-1 — idempotent skip on matching marker version.
TEST(McpOrientation_Inv1, IdempotentRewrite) {
    QTemporaryDir tmp;
    auto r1 = MO::installAt(tmp.path());
    ASSERT_TRUE(r1.ok);

    const QByteArray before = readFileBytes(scriptPathIn(tmp.path()));
    const QByteArray path = QFile::encodeName(scriptPathIn(tmp.path()));
    struct stat stBefore{};
    ASSERT_EQ(::stat(path.constData(), &stBefore), 0);

    // Brief sleep so a second write would move the change time.
    QThread::msleep(20);

    auto r2 = MO::installAt(tmp.path());
    ASSERT_TRUE(r2.ok);

    const QByteArray after = readFileBytes(scriptPathIn(tmp.path()));
    EXPECT_EQ(before, after);
    // Marker version matched AND body byte-identical → no rewrite: a
    // replaced file has a new inode, one written in place a new change time.
    struct stat stAfter{};
    ASSERT_EQ(::stat(path.constData(), &stAfter), 0);
    EXPECT_EQ(stBefore.st_ino, stAfter.st_ino);
    EXPECT_EQ(stBefore.st_ctim.tv_sec, stAfter.st_ctim.tv_sec);
    EXPECT_EQ(stBefore.st_ctim.tv_nsec, stAfter.st_ctim.tv_nsec);
}

// INV-1 (ANTS-2038) — a marker-present file at the SAME version but
// with a stale body is rewritten to the canonical template. The prior
// version-only gate (markerVersion == runningVersion → skip) would
// have left it stale; content-parity rewrites on any byte difference.
TEST(McpOrientation_Inv1, InVersionBodyRefresh) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    const QByteArray canonical = MO::orientationScriptTemplate()
                                     .arg(QStringLiteral(ANTS_VERSION)).toUtf8();
    // Seed a marker-PRESENT file at the running version but with a
    // mutated body (an in-version prelude reword). Line 2 — the
    // `# ants-orientation-version:` marker — is preserved verbatim, so
    // the file classifies as Ants-managed, not user-owned (INV-2).
    QByteArray stale = canonical;
    stale.replace("session_orient", "STALE_PRELUDE_TOKEN");
    ASSERT_NE(stale, canonical)
        << "precondition: the mutation must change the body";
    ASSERT_TRUE(stale.contains("# ants-orientation-version:"))
        << "precondition: the marker line must survive the mutation";
    ASSERT_TRUE(writeFileBytes(scriptPathIn(tmp.path()), stale));

    auto r = MO::installAt(tmp.path());
    ASSERT_TRUE(r.ok) << r.warning.toStdString();

    const QByteArray after = readFileBytes(scriptPathIn(tmp.path()));
    EXPECT_EQ(after, canonical)
        << "ANTS-2038: a marker-present file with a stale body (same "
           "version) must be rewritten to the canonical template";
}

// INV-2 — pre-existing file without marker line is preserved (Ants
// does NOT overwrite a user-owned file).
TEST(McpOrientation_Inv2, UserOwnedPreserved) {
    QTemporaryDir tmp;
    const QString p = scriptPathIn(tmp.path());
    const QByteArray userBody =
        "#!/bin/sh\n"
        "echo 'user owns this file'\n";
    ASSERT_TRUE(writeFileBytes(p, userBody));

    auto r = MO::installAt(tmp.path());
    // Install reports a warning (user-owned), but settings merge still
    // succeeds — overall ok is still true.
    EXPECT_TRUE(r.ok);
    EXPECT_FALSE(r.warning.isEmpty()) << "expected user-owned warning";

    EXPECT_EQ(readFileBytes(p), userBody) << "user-owned script overwritten";
}

// INV-3 — settings merge is idempotent on the marker substring.
TEST(McpOrientation_Inv3, SettingsMergeIdempotent) {
    QTemporaryDir tmp;
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);
    EXPECT_EQ(countAntsEntries(readSettings(tmp.path())), 1);
}

// ANTS-5104 — an install that changes nothing does not rewrite settings.json.
// The merged file is re-saved compactly; a rewrite would re-indent it, so the
// check needs no file timestamps.
TEST(McpOrientation_Inv3, NoOpInstallLeavesSettingsUntouched) {
    QTemporaryDir tmp;
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);
    const QString sp = settingsPathIn(tmp.path());
    const QByteArray compact =
        QJsonDocument(readSettings(tmp.path())).toJson(QJsonDocument::Compact);
    ASSERT_TRUE(writeFileBytes(sp, compact));
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);
    EXPECT_EQ(readFileBytes(sp), compact)
        << "an install with nothing to change rewrote settings.json";
}

// Reported by the claude-config session 2026-09-29: a launch rewrote
// settings.json only to move the Ants entry behind a hook the user listed
// after it. An entry already present and canonical stays where it is, and the
// file is not written.
TEST(McpOrientation_Inv3, CanonicalEntryKeepsItsPlace) {
    QTemporaryDir tmp;
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);
    QJsonObject settings = readSettings(tmp.path());
    QJsonObject hooks = settings.value("hooks").toObject();
    QJsonArray start = hooks.value("SessionStart").toArray();
    start.append(QJsonObject{{"hooks", QJsonArray{QJsonObject{
        {"type", "command"}, {"command", "/x/users-own.sh"}}}}});
    hooks.insert("SessionStart", start);
    settings.insert("hooks", hooks);
    const QString sp = settingsPathIn(tmp.path());
    const QByteArray before = QJsonDocument(settings).toJson(QJsonDocument::Compact);
    ASSERT_TRUE(writeFileBytes(sp, before));

    ASSERT_TRUE(MO::installAt(tmp.path()).ok);
    EXPECT_EQ(readFileBytes(sp), before)
        << "an install moved an entry that was already right";
}

// ANTS-5693 — the banner is injected when a conversation starts (startup,
// clear), not again on resume, whose transcript already holds it, or after
// compaction. An entry written before the matcher existed is upgraded.
TEST(McpOrientation_Inv3, EntryFiresOnStartupAndClearOnly) {
    const auto antsMatcher = [](const QJsonObject &root) {
        const QString marker = MO::settingsMarkerSubstring();
        for (const auto &outerV : root.value("hooks").toObject()
                                      .value("SessionStart").toArray()) {
            const QJsonObject outer = outerV.toObject();
            for (const auto &eV : outer.value("hooks").toArray())
                if (eV.toObject().value("command").toString().contains(marker))
                    return outer.value("matcher").toString();
        }
        return QStringLiteral("<no ants entry>");
    };
    QTemporaryDir fresh;
    ASSERT_TRUE(MO::installAt(fresh.path()).ok);
    EXPECT_EQ(antsMatcher(readSettings(fresh.path())), "startup|clear");

    QTemporaryDir old;
    const QByteArray seed = QString(R"({"hooks":{"SessionStart":[
      {"hooks":[{"type":"command","command":"bash '%1'","timeout":3}]}]}})")
        .arg(scriptPathIn(old.path())).toUtf8();
    ASSERT_TRUE(writeFileBytes(settingsPathIn(old.path()), seed));
    ASSERT_TRUE(MO::installAt(old.path()).ok);
    const QJsonObject root = readSettings(old.path());
    EXPECT_EQ(antsMatcher(root), "startup|clear");
    EXPECT_EQ(countAntsEntries(root), 1);
}

// ANTS-1901 — installAt must sweep ALL pre-existing marker-matching
// entries (not just update the first one), then append a single
// canonical entry. Mimics a settings.json that accumulated duplicates
// from buggy prior versions where the marker substring failed to match
// the production path "Ants Terminal/hooks/mcp-orientation.sh".
TEST(McpOrientation_Inv3, SweepsExistingDuplicates) {
    QTemporaryDir tmp;
    const QString sp = settingsPathIn(tmp.path());

    // Seed three entries that all reference a script at the marker
    // suffix path (the production form with capital + space, plus a
    // single-quoted variant — three different cosmetic shapes, same
    // marker suffix).
    const QString prodLike = "/somewhere/.config/Ants Terminal/hooks/mcp-orientation.sh";
    const QByteArray seed = QString(R"({
      "hooks": {
        "SessionStart": [
          {"hooks":[{"type":"command","command":"bash %1","timeout":3}]},
          {"hooks":[{"type":"command","command":"bash %1","timeout":3}]},
          {"hooks":[{"type":"command","command":"bash '%1'","timeout":3}]}
        ]
      }
    })").arg(prodLike).toUtf8();
    ASSERT_TRUE(writeFileBytes(sp, seed));

    auto r = MO::installAt(tmp.path());
    ASSERT_TRUE(r.ok) << r.warning.toStdString();
    const auto root = readSettings(tmp.path());
    const auto sessions = root.value("hooks").toObject()
                              .value("SessionStart").toArray();
    // Dump the file content for diagnostics.
    const QByteArray dump = readFileBytes(sp);
    EXPECT_EQ(sessions.size(), 1)
        << "stale duplicates not swept: " << sessions.size()
        << " SessionStart entries remain. File content:\n"
        << dump.toStdString();
    EXPECT_EQ(countAntsEntries(root), 1)
        << "installAt must sweep all marker-matching entries down to one";
}

// ANTS-1901 — the written hook command must be runnable when the
// install path contains a space. Production Qt sets the application
// name to "Ants Terminal" so QStandardPaths::AppConfigLocation
// resolves to ".../Ants Terminal/...", which bash splits at the space
// unless the path is quoted.
TEST(McpOrientation_Inv3, CommandRunnableWithSpacesInPath) {
    QTemporaryDir tmp;
    const QString homeWithSpace = tmp.path() + QStringLiteral("/home dir");
    ASSERT_TRUE(QDir().mkpath(homeWithSpace));

    auto r = MO::installAt(homeWithSpace);
    ASSERT_TRUE(r.ok) << r.warning.toStdString();

    const auto root = readSettings(homeWithSpace);
    const auto sessions = root.value("hooks").toObject()
                              .value("SessionStart").toArray();
    ASSERT_EQ(sessions.size(), 1);
    const QString cmd = sessions.at(0).toObject().value("hooks").toArray()
                                .at(0).toObject().value("command").toString();

    QProcess p;
    auto env = QProcessEnvironment::systemEnvironment();
    env.remove("ANTS_MCP_SOCKET");
    p.setProcessEnvironment(env);
    p.start("bash", {"-c", cmd});
    QString why;                                         // ANTS-4651
    ASSERT_TRUE(ants_test::waitForHelper(p, &why)) << qPrintable(why);
    EXPECT_EQ(p.exitCode(), 0)
        << "command failed — likely an unquoted path with a space; cmd="
        << cmd.toStdString()
        << "; stderr=" << p.readAllStandardError().toStdString();
}

// INV-4 — merge preserves unrelated top-level keys + sibling
// SessionStart entries from other tools.
TEST(McpOrientation_Inv4, SettingsMergePreservesUnrelated) {
    QTemporaryDir tmp;
    const QString sp = settingsPathIn(tmp.path());
    // Pre-seed with a UserPromptSubmit hook (mimics the user's actual
    // settings) + a foreign SessionStart entry + an unrelated key.
    const QByteArray seed = R"({
      "theme": "custom",
      "hooks": {
        "UserPromptSubmit": [
          {"hooks": [{"type":"command",
                       "command":"bash /tmp/git-context.sh",
                       "timeout":5}]}
        ],
        "SessionStart": [
          {"hooks": [{"type":"command",
                       "command":"/usr/local/bin/some-other-tool",
                       "timeout":10}]}
        ]
      }
    })";
    ASSERT_TRUE(writeFileBytes(sp, seed));

    ASSERT_TRUE(MO::installAt(tmp.path()).ok);

    auto root = readSettings(tmp.path());
    EXPECT_EQ(root.value("theme").toString(), "custom");

    auto hooks = root.value("hooks").toObject();
    auto ups = hooks.value("UserPromptSubmit").toArray();
    ASSERT_EQ(ups.size(), 1);
    EXPECT_TRUE(ups.at(0).toObject().value("hooks").toArray()
                .at(0).toObject().value("command").toString()
                .contains("git-context.sh"));

    auto ss = hooks.value("SessionStart").toArray();
    // Foreign entry survives + Ants entry appended.
    ASSERT_EQ(ss.size(), 2);
    EXPECT_EQ(countAntsEntries(root), 1);
}

// ANTS-5561 — the merge edits the file as text: key order, indentation and
// every value it did not change stay as they were.
TEST(McpOrientation_Inv4, SettingsMergeKeepsTheLayout) {
    QTemporaryDir tmp;
    const QString sp = settingsPathIn(tmp.path());
    const QByteArray head =
        "{\n  \"theme\": \"custom\",\n  \"env\": {\"B\": \"2\", \"A\": \"1\"}";
    const QByteArray tail = "\n}\n";
    ASSERT_TRUE(writeFileBytes(sp, head + tail));

    ASSERT_TRUE(MO::installAt(tmp.path()).ok);
    const QByteArray merged = readFileBytes(sp);
    EXPECT_EQ(countAntsEntries(readSettings(tmp.path())), 1);
    EXPECT_TRUE(merged.startsWith(head + ",\n  \"hooks\": {\n    \"SessionStart\": ["))
        << merged.constData();
    EXPECT_TRUE(merged.endsWith("\n  }\n}\n")) << merged.constData();
}

// INV-5 — disable removes the Ants entry (but not unrelated ones).
TEST(McpOrientation_Inv5, DisableRemovesEntry) {
    QTemporaryDir tmp;
    ASSERT_TRUE(writeFileBytes(settingsPathIn(tmp.path()), R"({
      "theme": "custom",
      "hooks": {"SessionStart": [
        {"hooks": [{"type":"command",
                    "command":"/usr/local/bin/some-other-tool"}]}
      ]}
    })"));
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);
    EXPECT_EQ(countAntsEntries(readSettings(tmp.path())), 1);

    ASSERT_TRUE(MO::uninstallAt(tmp.path()).ok);
    const auto root = readSettings(tmp.path());
    EXPECT_EQ(countAntsEntries(root), 0);
    EXPECT_EQ(root.value("theme").toString(), "custom");
    const auto ss = root.value("hooks").toObject().value("SessionStart").toArray();
    ASSERT_EQ(ss.size(), 1) << "the other tool's SessionStart entry was removed";
    EXPECT_EQ(ss.at(0).toObject().value("hooks").toArray().at(0).toObject()
                  .value("command").toString(),
              "/usr/local/bin/some-other-tool");
}

// INV-9 — running the installed script without a socket exits 0
// silently (no stdout, no stderr, exit 0).
TEST(McpOrientation_Inv9, ScriptExitZero) {
    QTemporaryDir tmp;
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);

    QProcess p;
    // Clear the socket, and point HOME at a folder with no ~/.claude.json,
    // so neither reachability test (ANTS-7233) passes and the script is
    // silent.
    auto env = QProcessEnvironment::systemEnvironment();
    env.remove("ANTS_MCP_SOCKET");
    env.insert("HOME", tmp.path());
    p.setProcessEnvironment(env);
    p.start("bash", {scriptPathIn(tmp.path())});
    QString why;                                         // ANTS-4651
    ASSERT_TRUE(ants_test::waitForHelper(p, &why)) << qPrintable(why);
    EXPECT_EQ(p.exitCode(), 0);
    EXPECT_EQ(p.readAllStandardOutput().size(), 0);
}

// ANTS-7233 — outside a tab the cheat-sheet still prints when ~/.claude.json
// registers the ants server for every project (top-level mcpServers.ants),
// and stays silent when only one project registers it.
TEST(McpOrientation_Ants7233, UserScopeRegistrationPrintsWithoutATab) {
    QTemporaryDir tmp;
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);
    const auto run = [&](const QByteArray &claudeJson) {
        QFile f(tmp.path() + QStringLiteral("/.claude.json"));
        EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(claudeJson);
        f.close();
        QProcess p;
        auto env = QProcessEnvironment::systemEnvironment();
        env.remove("ANTS_MCP_SOCKET");
        env.insert("HOME", tmp.path());
        p.setProcessEnvironment(env);
        p.start("bash", {scriptPathIn(tmp.path())});
        QString why;
        EXPECT_TRUE(ants_test::waitForHelper(p, &why)) << qPrintable(why);
        EXPECT_EQ(p.exitCode(), 0);
        return p.readAllStandardOutput();
    };
    // The shape Claude Code writes: two-space indent, user scope at the top.
    const QByteArray userScope =
        "{\n  \"projects\": {\n    \"/p\": {\n      \"mcpServers\": {}\n    }\n  },\n"
        "  \"mcpServers\": {\n    \"ants\": {\n      \"type\": \"stdio\",\n"
        "      \"command\": \"/x/ants-mcpd\"\n    }\n  }\n}\n";
    const QByteArray projectOnly =
        "{\n  \"projects\": {\n    \"/p\": {\n      \"mcpServers\": {\n"
        "        \"ants\": {\n          \"command\": \"/x/ants-mcpd\"\n        }\n"
        "      }\n    }\n  },\n  \"mcpServers\": {}\n}\n";
    const QByteArray printed = run(userScope);
    EXPECT_GT(printed.size(), 100) << "user-scope ants registration gave no cheat-sheet";
    EXPECT_LE(printed.size(), 500);
    EXPECT_EQ(run(projectOnly).size(), 0) << "a one-project registration must stay silent";
}

// INV-10 — running with a present socket prints ≤ 500 bytes (ANTS-5715).
TEST(McpOrientation_Inv10, ScriptOutputByteCap) {
    QTemporaryDir tmp;
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);

    // Create a real socket file under the tmp dir.
    const QString fakeSocket = tmp.path() + QStringLiteral("/ants-mcp.sock");
    // `[ -S file ]` requires the file to be a real socket — bash's test
    // builtin will return false for a regular file. Use socat-like
    // creation? Cheapest: use python to bind a unix socket if available.
    // For this fast test we skip if no quick way; replace the script's
    // guard via an `ANTS_MCP_SOCKET_TEST_FORCE` override.
    if (!bindSocket(fakeSocket))
        GTEST_SKIP() << "python3 unavailable for socket fixture";
    ASSERT_FALSE(::testing::Test::HasFailure());

    QProcess p;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("ANTS_MCP_SOCKET", fakeSocket);
    // The script reads the project dir and HOME; keep the host's out.
    env.insert("CLAUDE_PROJECT_DIR", tmp.path());
    env.insert("HOME", tmp.path());
    p.setProcessEnvironment(env);
    p.start("bash", {scriptPathIn(tmp.path())});
    QString why;                                         // ANTS-4651
    ASSERT_TRUE(ants_test::waitForHelper(p, &why)) << qPrintable(why);
    EXPECT_EQ(p.exitCode(), 0);
    const QByteArray out = p.readAllStandardOutput();
    EXPECT_LE(out.size(), 500) << "stdout=" << out.size() << " bytes";
    // ANTS-6310 INV-12 / ANTS-6761 — the know-how hook names know_how;
    // the prelude must not repeat it.
    EXPECT_FALSE(out.contains("know_how"))
        << "ANTS-6761: prelude must not name know_how (the hook does)";
    // ANTS-2140 — the prelude advertises codebase_index (layer-3: query
    // the index instead of grep) so a session reaches for the verb.
    EXPECT_TRUE(out.contains("codebase_index"))
        << "ANTS-2140: prelude must advertise the codebase_index verb";
    // ANTS-6169 — and trace, the "who calls / where is it defined" verb
    // for every language, ahead of the C/C++-only find_sources.
    EXPECT_TRUE(out.contains("trace") && out.indexOf("trace") < out.indexOf("find_sources"))
        << "ANTS-6169: prelude must name trace before find_sources";
    EXPECT_GT(out.size(), 100) << "expected the prelude to print";

    QFile::remove(fakeSocket);  // best-effort cleanup
}

// ANTS-1985 INV-14 — the prelude's "Full catalog:" line is repointed
// at `tool_info {catalog:true}`. (The ≤500 B cap itself is INV-10
// above; this locks the content of the repoint so the prelude actually
// names the new verb.)
TEST(McpOrientation_Inv14, FullCatalogNamesToolInfoCatalog) {
    const QString tmpl = MO::orientationScriptTemplate();
    const int pos = tmpl.indexOf(QStringLiteral("Full catalog"));
    ASSERT_NE(pos, -1) << "INV-14: 'Full catalog' line missing";
    // Take the rest of that line + the continuation line.
    const QString tail = tmpl.mid(pos, 160);
    EXPECT_TRUE(tail.contains(QStringLiteral("tool_info")))
        << "INV-14: Full-catalog line must name tool_info";
    EXPECT_TRUE(tail.contains(QStringLiteral("catalog")))
        << "INV-14: Full-catalog line must name the catalog arg";
}

// ANTS-6761 — the template itself never names know_how: the SessionStart
// know-how hook says it once, and only when the store exists.
TEST(McpOrientation_Ants6761, TemplateDoesNotNameKnowHow) {
    const QString tmpl = MO::orientationScriptTemplate();
    EXPECT_FALSE(tmpl.contains(QStringLiteral("know_how")));
    EXPECT_FALSE(tmpl.contains(QStringLiteral("how-to facts")));
}

// ANTS-1971 — the feedback-tool hint is surfaced CONDITIONALLY: it
// prints only when the project CC launched in keeps a
// *_Ants_MCP_Feedback.md. Absent the file, the always-on prelude must
// NOT mention feedback_query / feedback_log (kept out to honour the
// INV-10 cap, ANTS-1970); present the file, the hint appears.
TEST(McpOrientation_Ants1971, ConditionalFeedbackHint) {
    QTemporaryDir tmp;
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);

    const QString fakeSocket = tmp.path() + QStringLiteral("/ants-mcp.sock");
    if (!bindSocket(fakeSocket))
        GTEST_SKIP() << "python3 unavailable for socket fixture";
    ASSERT_FALSE(::testing::Test::HasFailure());

    // A project dir WITHOUT a feedback file → no hint.
    QTemporaryDir noFeedback;
    auto runWithProjectDir = [&](const QString &projectDir) -> QByteArray {
        QProcess p;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("ANTS_MCP_SOCKET", fakeSocket);
        env.insert("CLAUDE_PROJECT_DIR", projectDir);
        p.setProcessEnvironment(env);
        p.start("bash", {scriptPathIn(tmp.path())});
        QString why;                                     // ANTS-4651
        EXPECT_TRUE(ants_test::waitForHelper(p, &why)) << qPrintable(why);
        EXPECT_EQ(p.exitCode(), 0);
        return p.readAllStandardOutput();
    };

    const QByteArray without = runWithProjectDir(noFeedback.path());
    EXPECT_FALSE(without.contains("feedback_query"))
        << "no feedback file present — hint must stay silent";

    // A project dir WITH a feedback file → hint present.
    QTemporaryDir withFeedback;
    ASSERT_TRUE(writeFileBytes(
        withFeedback.path() + QStringLiteral("/Demo_Ants_MCP_Feedback.md"),
        QByteArray("# placeholder\n")));
    const QByteArray with = runWithProjectDir(withFeedback.path());
    EXPECT_TRUE(with.contains("feedback_query"))
        << "feedback file present — hint must point at feedback_query/log";
    EXPECT_TRUE(with.contains("feedback_log"));

    QFile::remove(fakeSocket);  // best-effort cleanup
}

// INV-11 — settings.json after merge is mode 0600.
TEST(McpOrientation_Inv11, SettingsPermsOwnerOnly) {
    QTemporaryDir tmp;
    ASSERT_TRUE(MO::installAt(tmp.path()).ok);
    QFileInfo fi(settingsPathIn(tmp.path()));
    ASSERT_TRUE(fi.exists());
    QFile::Permissions p = fi.permissions();
    // Owner read+write must be on; group + other must be off.
    // Qt reports the owner bits again as the current user's.
    EXPECT_EQ(p, QFile::Permissions(QFile::ReadOwner | QFile::WriteOwner
                                    | QFile::ReadUser | QFile::WriteUser));
    EXPECT_TRUE(p.testFlag(QFile::ReadOwner));
    EXPECT_TRUE(p.testFlag(QFile::WriteOwner));
    EXPECT_FALSE(p.testFlag(QFile::ReadGroup));
    EXPECT_FALSE(p.testFlag(QFile::ReadOther));
}

// INV-13 — bad JSON refuses + warns + leaves file alone.
TEST(McpOrientation_Inv13, BadJsonNoClobber) {
    QTemporaryDir tmp;
    const QString sp = settingsPathIn(tmp.path());
    const QByteArray garbage = "this is not { valid JSON";
    ASSERT_TRUE(writeFileBytes(sp, garbage));

    auto r = MO::installAt(tmp.path());
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.warning.isEmpty());
    // File still on disk + byte-identical to garbage.
    EXPECT_EQ(readFileBytes(sp), garbage);
}

// ANTS-5104 — valid JSON whose hooks value has the wrong type is refused the
// same way: read as empty, it would be replaced and the user's value lost.
TEST(McpOrientation_Inv13, WrongTypedHooksNoClobber) {
    const QByteArray bodies[] = {
        QByteArray(R"({"hooks":["not","an","object"]})"),
        QByteArray(R"({"hooks":{"SessionStart":"not an array"}})"),
    };
    for (const QByteArray &body : bodies) {
        QTemporaryDir tmp;
        const QString sp = settingsPathIn(tmp.path());
        ASSERT_TRUE(writeFileBytes(sp, body));
        auto r = MO::installAt(tmp.path());
        EXPECT_FALSE(r.ok) << body.constData();
        EXPECT_FALSE(r.warning.isEmpty()) << body.constData();
        EXPECT_EQ(readFileBytes(sp), body) << "overwrote " << body.constData();
    }
}

// INV-15 (ANTS-6471) — a write Claude Code makes to settings.json between
// Ants' read and its rename is not overwritten: Ants backs off.
TEST(McpOrientation_Inv15, ConcurrentEditIsNotOverwritten) {
    QTemporaryDir tmp;
    const QString sp = settingsPathIn(tmp.path());
    ASSERT_TRUE(writeFileBytes(sp, R"({"model":"opus"})"));
    const QByteArray theirs = R"({"model":"sonnet","permissions":{}})";
    MO::setBeforeCommitHookForTest([&] { writeFileBytes(sp, theirs); });
    const auto r = MO::installAt(tmp.path());
    MO::setBeforeCommitHookForTest({});
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.warning.isEmpty());
    EXPECT_EQ(readFileBytes(sp), theirs) << "the other writer's edit was lost";
}

// INV-15 (ANTS-6471) — another Ants writer holding the settings.json lock
// makes the merge refuse rather than write under it.
TEST(McpOrientation_Inv15, HeldLockRefusesTheMerge) {
    QTemporaryDir tmp;
    const QString sp = settingsPathIn(tmp.path());
    const QByteArray before = R"({"model":"opus"})";
    ASSERT_TRUE(writeFileBytes(sp, before));
    ConfigWriteLock held(sp);
    ASSERT_TRUE(held.acquired());
    const auto r = MO::installAt(tmp.path());
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(readFileBytes(sp), before) << "merged while another writer held the lock";
}

// INV-6 / INV-7 / INV-14 — source-grep contracts.
//   INV-6: every "*Tool[\"name\"] =" site has a sibling "*Tool[\"selection_hint\"] =".
//   INV-7: every selection_hint is ≤ 280 chars + starts with "Use ".
//   INV-14: qputenv("ANTS_MCP_SOCKET", ...) is called right after
//           m_claudeIntegration->startMcpServer(mcpSocket) in mainwindow.cpp.

// Helper: read whole file as QString.
namespace {
QString slurp(const char *path) {
    QFile f(QString::fromUtf8(path));
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.readAll());
}
}  // namespace

// Project source paths are baked in via CMake -D defines; provide a
// fallback so the file compiles outside the bundle for development
// convenience.
#ifndef SRC_MCPORIENTATION_CPP
#  define SRC_MCPORIENTATION_CPP "src/mcporientation.cpp"
#endif

// ANTS-3562 — installAt must NOT write the real ~/.claude/settings.json a
// SessionStart hook pointing at a script that lives outside the settings
// file's home tree. Under --e2e the config dir (AppConfigLocation, used by
// resolveScriptPath) is redirected to a throwaway /tmp path while
// resolveSettingsPath keeps the real ~/.claude, so a naive install leaks a
// dangling temp-path hook. The split-tree case can't be driven through the
// homeOverride seam (it forces both paths under one home) and a behavioural
// run would touch the real ~/.claude, so this is a source-grep contract:
// the guard, its home-tree comparison, and the ok:true skip must be present.
TEST(McpOrientation_Ants3562, SplitTreeInstallGuardPresent) {
    const QString src = slurp(SRC_MCPORIENTATION_CPP);
    ASSERT_FALSE(src.isEmpty()) << "could not read " SRC_MCPORIENTATION_CPP;
    EXPECT_TRUE(src.contains(QStringLiteral("ANTS-3562")))
        << "split-tree guard anchor missing from installAt";
    EXPECT_TRUE(src.contains(QStringLiteral("scriptUnderHome")))
        << "installAt must compare the script path against the settings home tree";
    EXPECT_TRUE(src.contains(QStringLiteral("outside the settings-file home tree")))
        << "the skip warning must name the cross-tree cause";
    // The guard sits BEFORE the settings merge, so no cross-tree write happens.
    const int guardPos = src.indexOf(QStringLiteral("scriptUnderHome"));
    const int mergePos = src.indexOf(QStringLiteral("mergeSettings(settingsPath"));
    ASSERT_NE(guardPos, -1);
    ASSERT_NE(mergePos, -1);
    EXPECT_LT(guardPos, mergePos)
        << "the split-tree guard must run before the settings.json merge";
}

// ANTS-7445 (F477) — the merge is named steps: read, shape check, write, and
// the outcome of a write, not one long body.
TEST(McpOrientation_Ants7445, MergeSettingsSplitIntoNamedSteps) {
    const QString src = slurp(SRC_MCPORIENTATION_CPP);
    ASSERT_FALSE(src.isEmpty()) << "could not read " SRC_MCPORIENTATION_CPP;
    for (const char *name : {"readSettingsFile(", "hooksShapeIsMergeable(",
                             "canonicalSessionStartEntry(",
                             "writeSettingsIfUnchanged(", "outcomeAfterWrite("}) {
        EXPECT_TRUE(src.contains(QString::fromLatin1(name))) << name;
    }
}

TEST(McpOrientation_Inv7, SelectionHintFormat) {
    const QString src = QString::fromStdString(ants_test::slurpClaudeIntegration());
    ASSERT_FALSE(src.isEmpty())
        << "could not read the ClaudeIntegration sources";

    // Find every selection_hint string literal: starts with
    // `["selection_hint"] = QStringLiteral(` and continues with
    // concatenated string literals until a `);`.
    QRegularExpression rx(
        R"(\[\"selection_hint\"\]\s*=\s*QStringLiteral\(\s*((?:\"(?:[^\"\\]|\\.)*\"\s*)+)\);)");
    auto it = rx.globalMatch(src);
    int total = 0;
    int badPrefix = 0;
    int tooLong = 0;
    while (it.hasNext()) {
        ++total;
        auto m = it.next();
        const QString blob = m.captured(1);
        // Concatenate the literal pieces — strip the surrounding " and
        // unescape \" / \\ minimally for our length+prefix check.
        QString joined;
        QRegularExpression piece(R"(\"((?:[^\"\\]|\\.)*)\")");
        auto pi = piece.globalMatch(blob);
        while (pi.hasNext()) {
            auto pm = pi.next();
            joined += pm.captured(1)
                          .replace(QStringLiteral("\\\""), QStringLiteral("\""))
                          .replace(QStringLiteral("\\\\"), QStringLiteral("\\"));
        }
        if (joined.size() > 280) ++tooLong;
        if (!joined.startsWith(QStringLiteral("Use "), Qt::CaseInsensitive))
            ++badPrefix;
    }
    EXPECT_GE(total, 60) << "expected ≥60 selection_hint sites";
    EXPECT_EQ(badPrefix, 0)
        << "selection_hint(s) not starting with 'Use ' — see ANTS-1897 INV-7";
    EXPECT_EQ(tooLong, 0)
        << "selection_hint(s) > 280 chars — see ANTS-1897 INV-7";
}

TEST(McpOrientation_Inv6, SelectionHintCoverage) {
    // Source-grep over claudeintegration.cpp: every `*Tool["name"] =`
    // site that registers a tool (i.e. excluding serverInfo / props /
    // env-row sites) must have a sibling `*Tool["selection_hint"] =`
    // assignment within the next ~60 lines (the typical descriptor
    // block size). Cheap approximation of the runtime tools/list test.
    const QString src = QString::fromStdString(ants_test::slurpClaudeIntegration());
    ASSERT_FALSE(src.isEmpty());

    QRegularExpression nameRx(R"(\[\"name\"\]\s*=\s*)");
    QRegularExpression hintRx(R"(\[\"selection_hint\"\]\s*=\s*)");
    int nameTotal = 0, hintTotal = 0;
    {
        auto it = nameRx.globalMatch(src);
        while (it.hasNext()) { it.next(); ++nameTotal; }
    }
    {
        auto it = hintRx.globalMatch(src);
        while (it.hasNext()) { it.next(); ++hintTotal; }
    }
    EXPECT_GE(nameTotal, 60);
    EXPECT_GE(hintTotal, 60);
    // Per tool: each descriptor sets its hint before it is appended. The
    // total below cannot see one tool's hint traded for another's.
    QRegularExpression toolRx(
        R"RX((\w+)\["name"\]\s*=\s*(?:QStringLiteral\()?"([a-z_0-9]+)")RX");
    int tools = 0;
    auto sites = toolRx.globalMatch(src);
    while (sites.hasNext()) {
        const auto m = sites.next();
        const QString var = m.captured(1);
        const qsizetype from = m.capturedEnd();
        const qsizetype end = src.indexOf(
            QStringLiteral("tools.append(%1);").arg(var), from);
        ++tools;
        EXPECT_TRUE(end > from && src.mid(from, end - from).contains(
                        var + QStringLiteral("[\"selection_hint\"]")))
            << m.captured(2).toStdString() << " has no selection_hint";
    }
    EXPECT_GE(tools, 60) << "the descriptor scrape stopped matching";
    // ≤ 4 difference accounts for non-tool [name] sites
    // (serverInfo + props + env-row) and the matching env-row
    // selection_hint site (1).
    EXPECT_LE(std::abs(nameTotal - hintTotal), 4)
        << "selection_hint coverage drift — name=" << nameTotal
        << " hint=" << hintTotal;
}

TEST(McpOrientation_Inv14, MainWindowExportsSocket) {
    const QString src = QString::fromStdString(ants_test::slurpMainWindow());
    ASSERT_FALSE(src.isEmpty());

    // Find startMcpServer call site.
    QRegularExpression startRx(
        R"(m_claudeIntegration->startMcpServer\(mcpSocket\))");
    auto m = startRx.match(src);
    ASSERT_TRUE(m.hasMatch())
        << "startMcpServer(mcpSocket) not found in mainwindow.cpp";

    const int startEnd = m.capturedEnd();
    // Look ahead at most ~2000 chars for the qputenv contract.
    const QString tail = src.mid(startEnd, 2000);
    EXPECT_TRUE(tail.contains(QStringLiteral("qputenv(\"ANTS_MCP_SOCKET\"")))
        << "qputenv(\"ANTS_MCP_SOCKET\", ...) not found within ~2000 chars "
           "after startMcpServer(mcpSocket) — see ANTS-1897 INV-14";
}

// ---------------------------------------------------------------------
// ANTS-5730 — one config folder. The script lives under
// <config>/ants-terminal with config.json and the other hooks, not under
// the folder Qt derives from the application name ("Ants Terminal").

namespace {

QString legacyScriptPathIn(const QString &home) {
    return home + QLatin1String("/.config/Ants Terminal/hooks/mcp-orientation.sh");
}

QByteArray managedBody() {
    return MO::orientationScriptTemplate().arg(QStringLiteral(ANTS_VERSION)).toUtf8();
}

// settings.json holding one Ants SessionStart entry that runs `script`.
bool writeSettingsPointingAt(const QString &home, const QString &script) {
    QJsonObject entry{{"type", "command"}, {"timeout", 3},
                      {"command", QStringLiteral("bash '%1'").arg(script)}};
    QJsonObject outer{{"hooks", QJsonArray{entry}}, {"matcher", "startup|clear"}};
    QJsonObject root{{"hooks", QJsonObject{{"SessionStart", QJsonArray{outer}}}}};
    return writeFileBytes(settingsPathIn(home), QJsonDocument(root).toJson());
}

QStringList antsCommands(const QJsonObject &settings) {
    QStringList out;
    const auto sessions = settings.value("hooks").toObject().value("SessionStart").toArray();
    for (const auto &outerV : sessions)
        for (const auto &eV : outerV.toObject().value("hooks").toArray()) {
            const QString cmd = eV.toObject().value("command").toString();
            if (cmd.contains(MO::settingsMarkerSubstring())) out << cmd;
        }
    return out;
}

}  // namespace

TEST(McpOrientation_Ants5730, ScriptPathIsUnderTheLowercaseFolder) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QByteArray oldXdg = qgetenv("XDG_CONFIG_HOME");
    const bool hadXdg = qEnvironmentVariableIsSet("XDG_CONFIG_HOME");
    const QString oldName = QCoreApplication::applicationName();
    qputenv("XDG_CONFIG_HOME", tmp.path().toLocal8Bit());
    QCoreApplication::setApplicationName(QStringLiteral("Ants Terminal"));  // as main.cpp

    const QString got = MO::scriptInstallPath();

    QCoreApplication::setApplicationName(oldName);
    if (hadXdg) qputenv("XDG_CONFIG_HOME", oldXdg); else qunsetenv("XDG_CONFIG_HOME");
    EXPECT_EQ(got.toStdString(),
              (tmp.path() + "/ants-terminal/hooks/mcp-orientation.sh").toStdString());
}

TEST(McpOrientation_Ants5730, LegacyManagedScriptMovesAndTheHookFollows) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString legacy = legacyScriptPathIn(tmp.path());
    ASSERT_TRUE(writeFileBytes(legacy, managedBody()));
    ASSERT_TRUE(writeSettingsPointingAt(tmp.path(), legacy));

    auto r = MO::installAt(tmp.path());
    ASSERT_TRUE(r.ok) << r.warning.toStdString();

    EXPECT_EQ(readFileBytes(scriptPathIn(tmp.path())), managedBody());
    EXPECT_FALSE(QFile::exists(legacy)) << "the legacy script was left behind";
    EXPECT_FALSE(QDir(QFileInfo(legacy).absolutePath()).exists())
        << "the emptied legacy hooks folder was left behind";
    const QStringList cmds = antsCommands(readSettings(tmp.path()));
    ASSERT_EQ(cmds.size(), 1);
    EXPECT_TRUE(cmds.first().contains(scriptPathIn(tmp.path())))
        << "the hook still runs " << cmds.first().toStdString();
}

TEST(McpOrientation_Ants5730, LegacyUserOwnedScriptMovesIntact) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString legacy = legacyScriptPathIn(tmp.path());
    const QByteArray userBody = "#!/bin/sh\necho mine\n";
    ASSERT_TRUE(writeFileBytes(legacy, userBody));

    auto r = MO::installAt(tmp.path());
    ASSERT_TRUE(r.ok) << r.warning.toStdString();

    EXPECT_EQ(readFileBytes(scriptPathIn(tmp.path())), userBody)
        << "the user's script did not arrive unchanged";
    EXPECT_FALSE(QFile::exists(legacy));
}

TEST(McpOrientation_Ants5730, LegacyUserOwnedScriptStaysWhenTheNewPathIsTaken) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString legacy = legacyScriptPathIn(tmp.path());
    const QByteArray userBody = "#!/bin/sh\necho mine\n";
    ASSERT_TRUE(writeFileBytes(legacy, userBody));
    ASSERT_TRUE(writeFileBytes(scriptPathIn(tmp.path()), managedBody()));

    auto r = MO::installAt(tmp.path());
    ASSERT_TRUE(r.ok) << r.warning.toStdString();

    EXPECT_EQ(readFileBytes(legacy), userBody) << "a user's file was deleted";
    EXPECT_EQ(readFileBytes(scriptPathIn(tmp.path())), managedBody());
}

// INV-5 — ANTS-6006: with no Ants entry to remove, uninstall writes nothing.
TEST(McpOrientation_Inv5, UninstallWithNoEntryLeavesTheFile) {
    QTemporaryDir tmp;
    const QByteArray mine = R"({"theme":"custom"})";
    ASSERT_TRUE(writeFileBytes(settingsPathIn(tmp.path()), mine));
    ASSERT_TRUE(MO::uninstallAt(tmp.path()).ok);
    EXPECT_EQ(readFileBytes(settingsPathIn(tmp.path())), mine);
}

// INV-16 — ANTS-6007
TEST(McpOrientation_Inv16, FailedFirstWriteInstallsNoHook) {
    QTemporaryDir tmp;
    const QByteArray mine = R"({"theme":"custom"})";
    ASSERT_TRUE(writeFileBytes(settingsPathIn(tmp.path()), mine));
    // A file where the script's folder would go.
    ASSERT_TRUE(writeFileBytes(tmp.path() + "/.config/ants-terminal", "x"));
    const auto r = MO::installAt(tmp.path());
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.warning.isEmpty());
    EXPECT_EQ(readFileBytes(settingsPathIn(tmp.path())), mine)
        << "a hook entry was added for a script that does not exist";
}
