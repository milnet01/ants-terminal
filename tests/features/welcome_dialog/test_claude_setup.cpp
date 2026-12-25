// Feature-conformance tests for docs/specs/ANTS-5558-welcome-dialog.md —
// the ants::claude_setup module (src/claudesetup.{h,cpp}).
//
// INV-5 — the moved hook installers behave as before (7 events, idempotent,
//         a settings.json that does not parse is copied aside and not written).
// INV-6 — registerMcp's argv, mcpd::locateLaunch, the About query's source.
// INV-7 — the CLAUDE.md note lives between its markers.
// INV-8 — shell integration: two blocks, idempotent, key kept.
// INV-15 — detection ignores a ~/.claude that Claude Code did not create.
//
// Why this exists: the setup steps moved out of SettingsDialog into one
// module the welcome dialog shares; a move that changes what is written, a
// shell-string registration, a second CLAUDE.md block, or a regenerated
// OSC 133 key would each silently break a user's setup.
//
// Every test runs under a temporary HOME (welcome_support.h Sandbox); nothing
// reads or writes the real ~/.claude, ~/.claude.json or shell rc files.

#include "claudesetup.h"
#include "configpaths.h"
#include "mcpdversion.h"
#include "mcporientation.h"
#include "shellutils.h"

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"
#include "welcome_support.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>

#include <unistd.h>

ANTS_TEST_SCOPE();

using namespace ants::claude_setup;
using namespace welcome_test;

namespace {

const char *stateName(State s) {
    switch (s) {
    case State::Installed:   return "Installed";
    case State::Partial:     return "Partial";
    case State::Missing:     return "Missing";
    case State::Unavailable: return "Unavailable";
    }
    return "?";
}

int entriesWithCommand(const QJsonArray &arr, const QString &cmd) {
    int n = 0;
    for (const QJsonValue &v : arr)
        for (const QJsonValue &h : v.toObject().value("hooks").toArray())
            if (h.toObject().value("command").toString() == cmd) ++n;
    return n;
}

QStringList corruptSiblings(const QString &settingsPath) {
    const QFileInfo fi(settingsPath);
    return QDir(fi.absolutePath())
        .entryList({fi.fileName() + QStringLiteral(".corrupt-*")}, QDir::Files);
}

// A settings.json that does not parse is copied aside and left unwritten.
void expectRefusesCorrupt(const char *tag, Outcome (*install)()) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString settings = sb.home + QStringLiteral("/.claude/settings.json");
    const QByteArray broken = "{ \"hooks\": [ this is not json\n";
    ASSERT_TRUE(writeFile(settings, broken));

    const Outcome o = install();
    expect(!o.ok, tag,
           QStringLiteral("a settings.json that does not parse must be refused "
                          "(Outcome.ok == false); got ok=true, message: %1")
               .arg(o.message));
    expect(readFile(settings) == broken, tag,
           QStringLiteral("the unparsable settings.json must be left byte-for-"
                          "byte unwritten; expected %1, actual %2")
               .arg(clip(broken), clip(readFile(settings))));
    const QStringList aside = corruptSiblings(settings);
    expect(!aside.isEmpty(), tag,
           QStringLiteral("rotateCorruptFileAside must leave a "
                          "settings.json.corrupt-* copy beside it; none found"));
    if (!aside.isEmpty())
        expect(readFile(QFileInfo(settings).absolutePath() + QLatin1Char('/') +
                        aside.first()) == broken,
               tag, QStringLiteral("the aside copy must hold the original bytes"));
}

// Executable ants-mcpd beside an app dir.
QString makeMcpdBeside(const QString &dir) {
    const QString p = dir + QStringLiteral("/ants-mcpd");
    makeExecutable(p);
    return p;
}

QStringList stripClaude(QStringList argv) {
    if (!argv.isEmpty() && (argv.first() == QLatin1String("claude") ||
                            argv.first().endsWith(QLatin1String("/claude"))))
        argv.removeFirst();
    return argv;
}

}  // namespace

// ---------------------------------------------------------------- INV-5 ----

TEST(ClaudeSetup, HookInstallersIdempotentAndRefuseCorrupt) {
    expect_reset();
    const QStringList events{
        QStringLiteral("SessionStart"),       QStringLiteral("PreToolUse"),
        QStringLiteral("PostToolUse"),        QStringLiteral("Stop"),
        QStringLiteral("PreCompact"),         QStringLiteral("PermissionRequest"),
        QStringLiteral("PostToolUseFailure")};

    // --- status-bar hooks: seven events, once, foreign content kept.
    {
        Sandbox sb;
        ASSERT_TRUE(sb.valid());
        const QString settings = sb.home + QStringLiteral("/.claude/settings.json");
        const QString fwd = ConfigPaths::antsClaudeForwardScript();
        ASSERT_TRUE(writeFile(
            settings,
            "{\"model\":\"opus\",\"hooks\":{\"UserPromptSubmit\":[{\"hooks\":"
            "[{\"type\":\"command\",\"command\":\"/x/foreign.sh\"}]}]}}"));

        const Outcome o1 = installStatusHooks();
        expect(o1.ok, "INV5a/status-first-install-ok",
               QStringLiteral("installStatusHooks() on a parsable settings.json "
                              "must succeed; expected ok=true, actual ok=false, "
                              "message: %1").arg(o1.message));
        const QJsonObject after1 = readJson(settings);
        const QJsonObject hooks1 = after1.value("hooks").toObject();
        int wired = 0;
        for (const QString &ev : events) {
            const int n = entriesWithCommand(hooks1.value(ev).toArray(), fwd);
            if (n == 1) ++wired;
            expect(n == 1, "INV5b/status-event-wired-once",
                   QStringLiteral("event %1: expected exactly 1 entry running %2, "
                                  "actual %3 (settings: %4)")
                       .arg(ev, fwd).arg(n).arg(compact(after1)));
        }
        expect(wired == 7, "INV5c/all-seven-events",
               QStringLiteral("expected all 7 events wired, actual %1").arg(wired));
        expect(after1.value("model").toString() == QLatin1String("opus"),
               "INV5d/status-keeps-foreign-key",
               QStringLiteral("a non-hooks key must survive; settings: %1")
                   .arg(compact(after1)));
        expect(entriesWithCommand(hooks1.value("UserPromptSubmit").toArray(),
                                  QStringLiteral("/x/foreign.sh")) == 1,
               "INV5e/status-keeps-foreign-hook",
               QStringLiteral("a hook the user already had must survive; "
                              "settings: %1").arg(compact(after1)));

        const Outcome o2 = installStatusHooks();
        const QJsonObject after2 = readJson(settings);
        expect(o2.ok, "INV5f/status-second-install-ok",
               QStringLiteral("second run must succeed; message: %1").arg(o2.message));
        expect(after2 == after1, "INV5g/status-second-run-adds-no-duplicate",
               QStringLiteral("a second run must change nothing; expected %1, "
                              "actual %2").arg(compact(after1), compact(after2)));

        // Reported by the claude-config session 2026-09-29: a run with
        // nothing to add still rewrote settings.json. Saved compactly here,
        // a rewrite would re-indent it, so the bytes show whether it wrote.
        const QByteArray compactBytes =
            QJsonDocument(after2).toJson(QJsonDocument::Compact);
        ASSERT_TRUE(writeFile(settings, compactBytes));
        expect(installStatusHooks().ok, "INV5h/status-third-install-ok",
               QStringLiteral("third run must succeed"));
        QFile f(settings);
        expect(f.open(QIODevice::ReadOnly) && f.readAll() == compactBytes,
               "INV5i/status-no-op-run-writes-nothing",
               QStringLiteral("a run with nothing to add rewrote settings.json"));
    }

    // --- git-context hook: one UserPromptSubmit entry, once.
    {
        Sandbox sb;
        ASSERT_TRUE(sb.valid());
        const QString settings = sb.home + QStringLiteral("/.claude/settings.json");
        const QString script = ConfigPaths::antsClaudeGitContextScript();
        ASSERT_TRUE(writeFile(
            settings,
            "{\"hooks\":{\"UserPromptSubmit\":[{\"hooks\":[{\"type\":\"command\","
            "\"command\":\"/x/foreign.sh\"}]}]}}"));

        const Outcome o1 = installGitContextHook();
        expect(o1.ok, "INV5h/git-first-install-ok",
               QStringLiteral("installGitContextHook() must succeed; expected "
                              "ok=true, actual ok=false, message: %1").arg(o1.message));
        const QJsonObject after1 = readJson(settings);
        const QJsonArray ups1 =
            after1.value("hooks").toObject().value("UserPromptSubmit").toArray();
        expect(entriesWithCommand(ups1, script) == 1, "INV5i/git-one-entry",
               QStringLiteral("expected exactly 1 UserPromptSubmit entry running "
                              "%1, actual %2 (settings: %3)")
                   .arg(script).arg(entriesWithCommand(ups1, script))
                   .arg(compact(after1)));
        expect(entriesWithCommand(ups1, QStringLiteral("/x/foreign.sh")) == 1,
               "INV5j/git-keeps-foreign-hook",
               QStringLiteral("the user's own UserPromptSubmit hook must survive; "
                              "settings: %1").arg(compact(after1)));

        (void)installGitContextHook();
        const QJsonObject after2 = readJson(settings);
        expect(after2 == after1, "INV5k/git-second-run-adds-no-duplicate",
               QStringLiteral("a second run must change nothing; expected %1, "
                              "actual %2").arg(compact(after1), compact(after2)));
    }

    // --- both refuse a settings.json that does not parse.
    expectRefusesCorrupt("INV5l/status-refuses-corrupt", &installStatusHooks);
    expectRefusesCorrupt("INV5m/git-refuses-corrupt", &installGitContextHook);

    ASSERT_EQ(0, expect_finish());
}

// ---------------------------------------------------------------- INV-6 ----

TEST(ClaudeSetup, McpRegistrationArgv) {
    expect_reset();
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    // No stray ants-mcpd or claude on PATH: every arm decides for itself.
    const QString emptyPath = sb.path(QStringLiteral("emptybin"));
    QDir().mkpath(emptyPath);
    sb.env.setEnv("PATH", emptyPath.toUtf8());

    const QString appDir = sb.path(QStringLiteral("app"));
    QDir().mkpath(appDir);
    const QString sibling = makeMcpdBeside(appDir);

    // --- the command to register.
    {
        const QString img = QStringLiteral("/opt/My Apps/Ants.AppImage");
        const QStringList l = mcpLaunchCommand(img, appDir);
        expect(l == QStringList({img, QStringLiteral("--mcpd")}),
               "INV6a/appimage-launch-is-appimage-mcpd",
               QStringLiteral("with APPIMAGE set the command is `$APPIMAGE "
                              "--mcpd` even when an ants-mcpd sits beside the "
                              "binary; expected [%1, --mcpd], actual [%2]")
                   .arg(img, l.join(QStringLiteral(", "))));
    }
    {
        const QStringList l = mcpLaunchCommand(QString(), appDir);
        expect(l.size() == 1 &&
                   QFileInfo(l.first()).absoluteFilePath() ==
                       QFileInfo(sibling).absoluteFilePath(),
               "INV6b/no-appimage-launch-is-sibling",
               QStringLiteral("without APPIMAGE the command is the ants-mcpd "
                              "beside the binary; expected [%1], actual [%2]")
                   .arg(sibling, l.join(QStringLiteral(", "))));
    }
    {
        const QString bare = sb.path(QStringLiteral("bare"));
        QDir().mkpath(bare);
        const QStringList l = mcpLaunchCommand(QString(), bare);
        expect(l.isEmpty(), "INV6c/none-found-is-empty",
               QStringLiteral("with no AppImage, no sibling and none on PATH the "
                              "command must be empty; actual [%1]")
                   .arg(l.join(QStringLiteral(", "))));
    }

    // --- the claude argv lists, as an argv (never a shell string).
    {
        const QStringList launch{QStringLiteral("/opt/My Apps/Ants.AppImage"),
                                 QStringLiteral("--mcpd")};
        QStringList wantAdd{
            QStringLiteral("mcp"), QStringLiteral("add"), QStringLiteral("--scope"),
            QStringLiteral("user"), QStringLiteral("ants"), QStringLiteral("--")};
        wantAdd += launch;
        const QStringList wantRemove{
            QStringLiteral("mcp"), QStringLiteral("remove"),
            QStringLiteral("--scope"), QStringLiteral("user"),
            QStringLiteral("ants")};

        const QList<QStringList> fresh = mcpRegistrationCommands(launch, false);
        expect(fresh.size() == 1, "INV6d/fresh-is-one-command",
               QStringLiteral("no registration yet: expected exactly the `add` "
                              "command, actual %1 commands").arg(fresh.size()));
        if (!fresh.isEmpty())
            expect(stripClaude(fresh.first()) == wantAdd, "INV6e/add-argv",
                   QStringLiteral("expected argv [%1], actual [%2] (the path "
                                  "with a space must stay ONE element: an argv, "
                                  "not a shell string)")
                       .arg(wantAdd.join(QStringLiteral(", ")),
                            stripClaude(fresh.first()).join(QStringLiteral(", "))));

        const QList<QStringList> again = mcpRegistrationCommands(launch, true);
        expect(again.size() == 2, "INV6f/registered-is-remove-then-add",
               QStringLiteral("a registration exists: expected `remove` then "
                              "`add`, actual %1 commands").arg(again.size()));
        if (again.size() == 2) {
            expect(stripClaude(again[0]) == wantRemove, "INV6g/remove-argv-first",
                   QStringLiteral("expected first argv [%1], actual [%2]")
                       .arg(wantRemove.join(QStringLiteral(", ")),
                            stripClaude(again[0]).join(QStringLiteral(", "))));
            expect(stripClaude(again[1]) == wantAdd, "INV6h/add-argv-second",
                   QStringLiteral("expected second argv [%1], actual [%2]")
                       .arg(wantAdd.join(QStringLiteral(", ")),
                            stripClaude(again[1]).join(QStringLiteral(", "))));
        }
    }

    // --- mcpd::locateLaunch keeps the registration's args only when the
    //     registered command is the program it returns.
    {
        const QString exe = sb.path(QStringLiteral("reg/Ants.AppImage"));
        ASSERT_TRUE(makeExecutable(exe));
        const QString json = sb.path(QStringLiteral("claude-a.json"));
        QJsonObject ants{{"type", "stdio"},
                         {"command", exe},
                         {"args", QJsonArray{QStringLiteral("--mcpd")}}};
        QJsonObject root{{"mcpServers", QJsonObject{{"ants", ants}}}};
        ASSERT_TRUE(writeFile(json, QJsonDocument(root).toJson()));

        const mcpd::Launch l = mcpd::locateLaunch(json, appDir);
        expect(l.program == exe, "INV6i/registered-program-kept",
               QStringLiteral("an executable `$APPIMAGE --mcpd` registration: "
                              "expected program %1, actual %2").arg(exe, l.program));
        expect(l.args == QStringList{QStringLiteral("--mcpd")},
               "INV6j/registered-args-kept",
               QStringLiteral("the registration's args must ride with its "
                              "command; expected [--mcpd], actual [%1]")
                   .arg(l.args.join(QStringLiteral(", "))));
    }
    {
        const QString json = sb.path(QStringLiteral("claude-b.json"));
        QJsonObject ants{{"type", "stdio"},
                         {"command", sb.path(QStringLiteral("gone/Ants.AppImage"))},
                         {"args", QJsonArray{QStringLiteral("--mcpd")}}};
        QJsonObject root{{"mcpServers", QJsonObject{{"ants", ants}}}};
        ASSERT_TRUE(writeFile(json, QJsonDocument(root).toJson()));

        const mcpd::Launch l = mcpd::locateLaunch(json, appDir);
        expect(QFileInfo(l.program).absoluteFilePath() ==
                   QFileInfo(sibling).absoluteFilePath(),
               "INV6k/missing-registration-falls-back-to-sibling",
               QStringLiteral("a registration whose command is missing: expected "
                              "the sibling %1, actual %2").arg(sibling, l.program));
        expect(l.args.isEmpty(), "INV6l/fallback-carries-no-args",
               QStringLiteral("a fallback program must carry none of the "
                              "registration's args; expected [], actual [%1]")
                   .arg(l.args.join(QStringLiteral(", "))));
    }

    // --- the About query runs <program> <args...> --version (source check:
    //     the About dialog must ask locateLaunch, not the args-less locateBinary).
    {
        const QString about = QString::fromStdString(
            ants_test::slurpFile(std::string(SRC_ABOUTDIALOGS_PATH)));
        expect(!about.isEmpty(), "INV6m/about-source-readable",
               QStringLiteral("could not read %1")
                   .arg(QString::fromUtf8(SRC_ABOUTDIALOGS_PATH)));
        expect(about.contains(QStringLiteral("locateLaunch")),
               "INV6n/about-uses-locateLaunch",
               QStringLiteral("aboutdialogs.cpp must find the ants-mcpd through "
                              "mcpd::locateLaunch so an AppImage registration is "
                              "queried `$APPIMAGE --mcpd --version`; the text "
                              "does not mention locateLaunch"));
    }

    ASSERT_EQ(0, expect_finish());
}

// ---------------------------------------------------------------- INV-7 ----

TEST(ClaudeSetup, ClaudeMdNoteBlockIsReplacedNotAppended) {
    expect_reset();
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QByteArray kBegin = "<!-- ants-terminal:begin -->";
    const QByteArray kEnd = "<!-- ants-terminal:end -->";

    // outside-the-block bytes: everything before the begin marker and after
    // the end marker.
    auto outside = [&](const QByteArray &t, QByteArray *before, QByteArray *after) {
        const qsizetype b = t.indexOf(kBegin);
        const qsizetype e = b < 0 ? -1 : t.indexOf(kEnd, b);
        if (b < 0 || e < 0) return false;
        *before = t.left(b);
        *after = t.mid(e + kEnd.size());
        return true;
    };

    // --- created when absent.
    {
        const QString fresh = sb.path(QStringLiteral("fresh/CLAUDE.md"));
        QDir().mkpath(QFileInfo(fresh).absolutePath());
        const Outcome o = installClaudeMdNote(fresh);
        const QByteArray t = readFile(fresh);
        expect(o.ok && countOf(t, kBegin) == 1 && countOf(t, kEnd) == 1,
               "INV7a/created-when-absent",
               QStringLiteral("installing into an absent file must create it "
                              "holding one marked block; ok=%1, actual: %2")
                   .arg(o.ok).arg(clip(t)));
    }

    const QString path = sb.path(QStringLiteral("claude/CLAUDE.md"));
    const QByteArray top = "# My rules\nkeep this line\n";
    ASSERT_TRUE(writeFile(path, top));

    const Outcome o1 = installClaudeMdNote(path);
    const QByteArray t1 = readFile(path);
    expect(o1.ok, "INV7b/first-install-ok",
           QStringLiteral("expected ok=true, message: %1").arg(o1.message));
    expect(countOf(t1, kBegin) == 1 && countOf(t1, kEnd) == 1,
           "INV7c/one-block-after-install",
           QStringLiteral("expected one begin and one end marker; actual: %1")
               .arg(clip(t1)));
    expect(t1.startsWith(top), "INV7d/user-text-above-kept",
           QStringLiteral("bytes before the block must be unchanged; expected "
                          "prefix %1, actual %2").arg(clip(top), clip(t1)));
    const QByteArray note = claudeMdNoteText().toUtf8();
    expect(!note.isEmpty() && t1.contains(note), "INV7e/note-text-inside-block",
           QStringLiteral("the block must hold claudeMdNoteText(); the text is "
                          "%1, file: %2")
               .arg(note.isEmpty() ? QStringLiteral("empty")
                                   : QStringLiteral("absent"))
               .arg(clip(t1)));

    // The user adds text below the block.
    const QByteArray tail = "\n## Below the block\nuser tail line\n";
    ASSERT_TRUE(writeFile(path, t1 + tail));
    const QByteArray t1b = readFile(path);
    QByteArray beforeA, afterA;
    const bool haveA = outside(t1b, &beforeA, &afterA);
    expect(haveA, "INV7f/markers-locatable",
           QStringLiteral("could not locate the marker pair in %1").arg(clip(t1b)));

    const Outcome o2 = installClaudeMdNote(path);
    const QByteArray t2 = readFile(path);
    QByteArray beforeB, afterB;
    const bool haveB = outside(t2, &beforeB, &afterB);
    expect(o2.ok, "INV7g/second-install-ok",
           QStringLiteral("expected ok=true, message: %1").arg(o2.message));
    expect(countOf(t2, kBegin) == 1 && countOf(t2, kEnd) == 1,
           "INV7h/second-install-leaves-one-block",
           QStringLiteral("a second install must replace the block in place, not "
                          "append; expected 1 begin marker, actual %1 (file: %2)")
               .arg(countOf(t2, kBegin)).arg(clip(t2)));
    expect(haveA && haveB && beforeA == beforeB && afterA == afterB,
           "INV7i/bytes-outside-unchanged-by-reinstall",
           QStringLiteral("bytes outside the block must be identical after a "
                          "reinstall; before-block expected %1 actual %2; "
                          "after-block expected %3 actual %4")
               .arg(clip(beforeA), clip(beforeB), clip(afterA), clip(afterB)));
    expect(countOf(t2, "user tail line") == 1, "INV7j/tail-kept-once",
           QStringLiteral("the user's line below the block must appear exactly "
                          "once; actual %1").arg(countOf(t2, "user tail line")));

    // Remove: no marker left, and every non-blank line outside survives as is.
    const Outcome o3 = removeClaudeMdNote(path);
    const QByteArray t3 = readFile(path);
    expect(o3.ok, "INV7k/remove-ok",
           QStringLiteral("expected ok=true, message: %1").arg(o3.message));
    expect(countOf(t3, "ants-terminal:begin") == 0 &&
               countOf(t3, "ants-terminal:end") == 0,
           "INV7l/remove-leaves-no-marker",
           QStringLiteral("no marker may remain after remove; actual: %1")
               .arg(clip(t3)));
    expect(!note.isEmpty() && !t3.contains(note), "INV7m/remove-drops-note",
           QStringLiteral("the note text must be gone after remove; actual: %1")
               .arg(clip(t3)));
    auto lines = [](const QByteArray &b) {
        QList<QByteArray> out;
        for (const QByteArray &l : b.split('\n'))
            if (!l.trimmed().isEmpty()) out.append(l);
        return out;
    };
    expect(haveA && lines(t3) == lines(beforeA + afterA),
           "INV7n/remove-keeps-outside-bytes",
           QStringLiteral("after remove the file must hold exactly the lines "
                          "that were outside the block; expected %1, actual %2")
               .arg(clip(beforeA + afterA), clip(t3)));

    ASSERT_EQ(0, expect_finish());
}

// ---------------------------------------------------------------- INV-8 ----

namespace {

const QByteArray kShBegin = "# >>> ants-terminal shell integration >>>";
const QByteArray kShEnd = "# <<< ants-terminal shell integration <<<";

// ANTS-6441 — the key file under the sandbox's XDG_CONFIG_HOME.
QString keyFilePath(const Sandbox &sb) {
    return sb.home + QStringLiteral("/.config/ants-terminal/osc133.key");
}

// The key file's 64-hex-digit key; empty when absent or malformed.
QByteArray keyFileKey(const Sandbox &sb) {
    const QByteArray k = readFile(keyFilePath(sb)).trimmed();
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{64}$"));
    return re.match(QString::fromUtf8(k)).hasMatch() ? k : QByteArray();
}

bool keyFileIsPrivate(const Sandbox &sb) {
    return QFileInfo(keyFilePath(sb)).permissions() ==
           (QFileDevice::ReadOwner | QFileDevice::WriteOwner |
            QFileDevice::ReadUser | QFileDevice::WriteUser);
}

// `[ -f X ] && source Y` inside the rc file; false when absent.
bool sourceLine(const QByteArray &rc, QString *fileArg, QString *srcArg) {
    static const QRegularExpression re(QStringLiteral(
        "\\[ -f [\"']?([^\"'\\s]+)[\"']? \\] && source [\"']?([^\"'\\s]+)[\"']?"));
    const auto m = re.match(QString::fromUtf8(rc));
    if (!m.hasMatch()) return false;
    *fileArg = m.captured(1);
    *srcArg = m.captured(2);
    return true;
}

bool outsideBlock(const QByteArray &t, QByteArray *before, QByteArray *after) {
    const qsizetype b = t.indexOf(kShBegin);
    const qsizetype e = b < 0 ? -1 : t.indexOf(kShEnd, b);
    if (b < 0 || e < 0) return false;
    *before = t.left(b);
    *after = t.mid(e + kShEnd.size());
    return true;
}

}  // namespace

// ANTS-7295 — status reads the key file as install does: a non-empty file
// that is not 64 hex digits is no key, so the integration is not Installed.
TEST(ClaudeSetup, Ants7295CorruptKeyFileIsNotInstalled) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString fx = sb.path(QStringLiteral("scripts"));
    ASSERT_TRUE(writeFile(fx + QStringLiteral("/ants-osc133.bash"), "# fixture bash hook\n"));
    ASSERT_TRUE(installShellIntegration({fx}).ok);
    ASSERT_EQ(shellIntegrationStatus({fx}).state, State::Installed);
    ASSERT_TRUE(writeFile(keyFilePath(sb), "not-a-key\n"));
    const Status s = shellIntegrationStatus({fx});
    EXPECT_NE(s.state, State::Installed) << qPrintable(s.detail);
}

TEST(ClaudeSetup, ShellIntegrationBlocksAndKey) {
    expect_reset();

    // --- bash: install, reinstall, key kept, outside bytes kept.
    {
        Sandbox sb;
        ASSERT_TRUE(sb.valid());
        const QString fx = sb.path(QStringLiteral("scripts"));
        const QString script = fx + QStringLiteral("/ants-osc133.bash");
        ASSERT_TRUE(writeFile(script, "# fixture bash hook\n"));
        const QStringList dirs{fx};
        const QString profile = sb.home + QStringLiteral("/.profile");
        const QString bashrc = sb.home + QStringLiteral("/.bashrc");
        const QByteArray profSeed = "export FOO=1\n";
        const QByteArray rcSeed = "alias a=b\n";
        ASSERT_TRUE(writeFile(profile, profSeed));
        ASSERT_TRUE(writeFile(bashrc, rcSeed));

        const Status s0 = shellIntegrationStatus(dirs);
        expect(s0.state == State::Missing, "INV8a/status-missing-before",
               QStringLiteral("nothing installed, script present: expected "
                              "Missing, actual %1 (%2)")
                   .arg(QLatin1String(stateName(s0.state)), s0.detail));

        const Outcome o1 = installShellIntegration(dirs);
        expect(o1.ok, "INV8b/first-install-ok",
               QStringLiteral("expected ok=true, message: %1").arg(o1.message));
        const QByteArray p1 = readFile(profile);
        const QByteArray r1 = readFile(bashrc);
        expect(p1 == profSeed, "INV8c/profile-untouched",
               QStringLiteral("ANTS-6441: ~/.profile must not change; expected "
                              "%1, actual %2").arg(clip(profSeed), clip(p1)));
        expect(countOf(r1, kShBegin) == 1 && countOf(r1, kShEnd) == 1,
               "INV8d/bashrc-one-block",
               QStringLiteral("~/.bashrc must hold one marked block; actual: %1")
                   .arg(clip(r1)));
        expect(p1.startsWith(profSeed) && r1.startsWith(rcSeed),
               "INV8e/user-text-above-kept",
               QStringLiteral("bytes before the blocks must be unchanged; "
                              "profile %1 / bashrc %2")
                   .arg(clip(p1), clip(r1)));
        const QByteArray key1 = keyFileKey(sb);
        expect(!key1.isEmpty() && keyFileIsPrivate(sb), "INV8f/key-file-64-hex-0600",
               QStringLiteral("ANTS-6441: %1 must hold 64 hex digits at mode "
                              "0600; actual: %2")
                   .arg(keyFilePath(sb), clip(readFile(keyFilePath(sb)))));
        QString fileArg, srcArg;
        const bool haveSrc = sourceLine(r1, &fileArg, &srcArg);
        expect(haveSrc && fileArg == script && srcArg == script,
               "INV8g/bashrc-sources-found-script",
               QStringLiteral("expected `[ -f %1 ] && source %1`; actual: %2")
                   .arg(script, clip(r1)));
        const Status s1 = shellIntegrationStatus(dirs);
        expect(s1.state == State::Installed, "INV8h/status-installed-after",
               QStringLiteral("both blocks present and the script exists: "
                              "expected Installed, actual %1 (%2)")
                   .arg(QLatin1String(stateName(s1.state)), s1.detail));

        // The user edits below each block; then reinstall.
        ASSERT_TRUE(writeFile(profile, p1 + "# user tail P\n"));
        ASSERT_TRUE(writeFile(bashrc, r1 + "# user tail R\n"));
        const QByteArray p1b = readFile(profile), r1b = readFile(bashrc);
        QByteArray rbA, raA;
        const bool haveOut = outsideBlock(r1b, &rbA, &raA);

        const Outcome o2 = installShellIntegration(dirs);
        const QByteArray p2 = readFile(profile), r2 = readFile(bashrc);
        expect(o2.ok, "INV8i/reinstall-ok",
               QStringLiteral("expected ok=true, message: %1").arg(o2.message));
        expect(countOf(p2, kShBegin) == 0 && countOf(r2, kShBegin) == 1,
               "INV8j/reinstall-leaves-one-block-per-file",
               QStringLiteral("a reinstall must replace, not append; begin "
                              "markers profile=%1 bashrc=%2 (expected 0 and 1)")
                   .arg(countOf(p2, kShBegin)).arg(countOf(r2, kShBegin)));
        expect(!key1.isEmpty() && keyFileKey(sb) == key1, "INV8k/reinstall-keeps-key",
               QStringLiteral("the key must not be regenerated; expected %1, "
                              "actual %2").arg(QString::fromUtf8(key1),
                                               QString::fromUtf8(keyFileKey(sb))));
        QByteArray rbB, raB;
        const bool haveOut2 = outsideBlock(r2, &rbB, &raB);
        expect(haveOut && haveOut2 && p2 == p1b && rbA == rbB && raA == raB,
               "INV8l/bytes-outside-blocks-unchanged",
               QStringLiteral("bytes outside the blocks must survive a "
                              "reinstall; profile expected %1, actual %2")
                   .arg(clip(p1b), clip(p2)));
        expect(countOf(p2, "# user tail P") == 1 && countOf(r2, "# user tail R") == 1,
               "INV8m/tail-kept-once",
               QStringLiteral("the user's trailing lines must appear exactly once"));
    }

    // --- ANTS-6441: an old ~/.profile key block moves into the key file.
    {
        Sandbox sb;
        ASSERT_TRUE(sb.valid());
        const QString fx = sb.path(QStringLiteral("scripts"));
        ASSERT_TRUE(writeFile(fx + QStringLiteral("/ants-osc133.bash"), "# fixture\n"));
        const QStringList dirs{fx};
        const QString profile = sb.home + QStringLiteral("/.profile");
        const QByteArray oldKey(64, 'c');
        ASSERT_TRUE(writeFile(profile, "keep above\n" + kShBegin +
                                           "\nexport ANTS_OSC133_KEY=\"" + oldKey +
                                           "\"\n" + kShEnd + "\nkeep below\n"));

        const Status s0 = shellIntegrationStatus(dirs);
        expect(s0.state == State::Partial, "INV8q/old-profile-block-is-partial",
               QStringLiteral("an old profile key block alone: expected Partial, "
                              "actual %1 (%2)")
                   .arg(QLatin1String(stateName(s0.state)), s0.detail));
        const Outcome o = installShellIntegration(dirs);
        expect(o.ok, "INV8r/migrating-install-ok",
               QStringLiteral("expected ok=true, message: %1").arg(o.message));
        expect(keyFileKey(sb) == oldKey && keyFileIsPrivate(sb),
               "INV8s/old-key-moves-to-key-file",
               QStringLiteral("the old block's key must be the key written at "
                              "0600; actual: %1").arg(clip(readFile(keyFilePath(sb)))));
        const QByteArray p = readFile(profile);
        expect(!p.contains(kShBegin) && !p.contains("ANTS_OSC133_KEY") &&
                   p.contains("keep above") && p.contains("keep below"),
               "INV8t/old-profile-block-removed",
               QStringLiteral("the old block must go and the user's lines stay; "
                              "actual: %1").arg(clip(p)));
    }

    // --- an unsupported shell: Unavailable, nothing written.
    {
        Sandbox sb;
        ASSERT_TRUE(sb.valid());
        sb.env.setEnv("SHELL", QByteArrayLiteral("/usr/bin/fish"));
        const QString fx = sb.path(QStringLiteral("scripts"));
        ASSERT_TRUE(writeFile(fx + QStringLiteral("/ants-osc133.bash"), "# fixture\n"));
        const QString profile = sb.home + QStringLiteral("/.profile");
        const QString bashrc = sb.home + QStringLiteral("/.bashrc");
        ASSERT_TRUE(writeFile(profile, "keep P\n"));
        ASSERT_TRUE(writeFile(bashrc, "keep R\n"));

        const Status s = shellIntegrationStatus({fx});
        expect(s.state == State::Unavailable, "INV8n/fish-is-unavailable",
               QStringLiteral("SHELL=fish: expected Unavailable, actual %1 (%2)")
                   .arg(QLatin1String(stateName(s.state)), s.detail));
        const Outcome o = installShellIntegration({fx});
        expect(!o.ok, "INV8o/fish-install-refused",
               QStringLiteral("SHELL=fish: install must not succeed; expected "
                              "ok=false, actual ok=true (%1)").arg(o.message));
        expect(readFile(profile) == "keep P\n" && readFile(bashrc) == "keep R\n" &&
                   !QFileInfo::exists(sb.home + QStringLiteral("/.zshenv")) &&
                   !QFileInfo::exists(sb.home + QStringLiteral("/.zshrc")),
               "INV8p/fish-writes-nothing",
               QStringLiteral("an unsupported shell must write nothing; "
                              "profile=%1 bashrc=%2")
                   .arg(clip(readFile(profile)), clip(readFile(bashrc))));
    }

    // --- a missing script: Unavailable, nothing written.
    {
        Sandbox sb;
        ASSERT_TRUE(sb.valid());
        const QString emptyDir = sb.path(QStringLiteral("no-scripts"));
        QDir().mkpath(emptyDir);
        const QString profile = sb.home + QStringLiteral("/.profile");
        const QString bashrc = sb.home + QStringLiteral("/.bashrc");
        ASSERT_TRUE(writeFile(profile, "keep P\n"));
        ASSERT_TRUE(writeFile(bashrc, "keep R\n"));

        const Status s = shellIntegrationStatus({emptyDir});
        expect(s.state == State::Unavailable, "INV8q/no-script-is-unavailable",
               QStringLiteral("no ants-osc133.bash in the search list: expected "
                              "Unavailable, actual %1 (%2)")
                   .arg(QLatin1String(stateName(s.state)), s.detail));
        const Outcome o = installShellIntegration({emptyDir});
        expect(!o.ok, "INV8r/no-script-install-refused",
               QStringLiteral("missing script: install must not succeed; expected "
                              "ok=false, actual ok=true (%1)").arg(o.message));
        expect(readFile(profile) == "keep P\n" && readFile(bashrc) == "keep R\n",
               "INV8s/no-script-writes-nothing",
               QStringLiteral("a missing script must write nothing; profile=%1 "
                              "bashrc=%2")
                   .arg(clip(readFile(profile)), clip(readFile(bashrc))));
    }

    // --- under an AppImage the sourced path is the per-user copy.
    {
        Sandbox sb;
        ASSERT_TRUE(sb.valid());
        sb.env.setEnv("APPIMAGE", sb.path(QStringLiteral("mnt/Ants.AppImage")).toUtf8());
        const QString fx = sb.path(QStringLiteral("mnt/squash/share/shell-integration"));
        const QString script = fx + QStringLiteral("/ants-osc133.bash");
        const QByteArray body = "# fixture inside the mount\n";
        ASSERT_TRUE(writeFile(script, body));
        const QString bashrc = sb.home + QStringLiteral("/.bashrc");
        const QString copy = sb.home +
            QStringLiteral("/.local/share/ants-terminal/shell-integration/ants-osc133.bash");

        const Outcome o = installShellIntegration({fx});
        expect(o.ok, "INV8t/appimage-install-ok",
               QStringLiteral("expected ok=true, message: %1").arg(o.message));
        const QByteArray rc = readFile(bashrc);
        QString fileArg, srcArg;
        const bool haveSrc = sourceLine(rc, &fileArg, &srcArg);
        expect(haveSrc && fileArg == copy && srcArg == copy,
               "INV8u/appimage-sources-per-user-copy",
               QStringLiteral("with APPIMAGE set the sourced path must be the "
                              "per-user copy %1; actual: %2").arg(copy, clip(rc)));
        expect(readFile(copy) == body, "INV8v/per-user-copy-holds-the-script",
               QStringLiteral("the copy must hold the script's bytes; expected "
                              "%1, actual %2").arg(clip(body), clip(readFile(copy))));
        expect(!rc.contains(fx.toUtf8()), "INV8w/no-mount-path-in-rc",
               QStringLiteral("the AppImage mount path changes each launch and "
                              "must not be written to ~/.bashrc; actual: %1")
                   .arg(clip(rc)));
    }

    ASSERT_EQ(0, expect_finish());
}

// ANTS-5109 — an outdated git-context script is not "Installed". The status
// checked only that the script existed and was wired, never its content, so
// a pre-ANTS-4999 script read as installed and its reinstall was never
// prompted.
TEST(ClaudeSetup, Ants5109OutdatedGitContextScriptIsNotInstalled) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    ASSERT_TRUE(installGitContextHook().ok);
    ASSERT_EQ(gitContextStatus().state, State::Installed);

    ASSERT_TRUE(writeFile(ConfigPaths::antsClaudeGitContextScript(),
                          "#!/bin/bash\n# an older git-context hook\n"));
    const Status st = gitContextStatus();
    EXPECT_NE(st.state, State::Installed)
        << "a script whose content differs from the current one must prompt "
           "a reinstall; detail: " << st.detail.toStdString();

    ASSERT_TRUE(installGitContextHook().ok);
    EXPECT_EQ(gitContextStatus().state, State::Installed)
        << "reinstalling must bring it back to Installed";
}

// ANTS-6476 — a file that exists but cannot be read is not rewritten. It
// read as empty, so an install replaced the user's text with the block alone.
TEST(ClaudeSetup, Ants6476UnreadableFileIsNotRewritten) {
    if (::geteuid() == 0) GTEST_SKIP() << "root reads a mode-000 file";
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QByteArray seed = "# the user's own text\n";
    // Restores read access, then returns the file's bytes.
    const auto bytesOf = [](const QString &path) {
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        return readFile(path);
    };

    const QString md = sb.path(QStringLiteral("claude/CLAUDE.md"));
    for (Outcome (*op)(const QString &) : {installClaudeMdNote, removeClaudeMdNote}) {
        ASSERT_TRUE(writeFile(md, seed));
        ASSERT_TRUE(QFile::setPermissions(md, QFileDevice::WriteOwner));
        const Outcome o = op(md);
        EXPECT_FALSE(o.ok) << "an unreadable CLAUDE.md must be refused: " << o.message.toStdString();
        EXPECT_EQ(bytesOf(md), seed) << "an unreadable CLAUDE.md must not be rewritten";
    }

    const QString fx = sb.path(QStringLiteral("scripts"));
    ASSERT_TRUE(writeFile(fx + QStringLiteral("/ants-osc133.bash"), "# fixture\n"));
    for (const QString &name : {QStringLiteral("/.bashrc"), QStringLiteral("/.profile"),
                                QStringLiteral("/.config/ants-terminal/osc133.key")}) {
        const QString rc = sb.home + name;
        ASSERT_TRUE(writeFile(rc, seed));
        ASSERT_TRUE(QFile::setPermissions(rc, QFileDevice::WriteOwner));
        const Outcome o = installShellIntegration({fx});
        EXPECT_FALSE(o.ok) << "an unreadable " << name.toStdString()
                           << " must be refused: " << o.message.toStdString();
        EXPECT_EQ(bytesOf(rc), seed) << "an unreadable " << name.toStdString()
                                     << " must not be rewritten";
    }
}

// INV-15 — the install offer depends on this answer, and both things that
// create ~/.claude on a machine without Claude Code must not change it: Ants'
// own startup hook, and an installer that failed after making its download
// folder. Reported 2026-10-30: a fresh machine never saw the install button.
TEST(ClaudeSetup, DetectionIgnoresAFolderClaudeCodeDidNotCreate) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString emptyPath = sb.path(QStringLiteral("emptybin"));
    QDir().mkpath(emptyPath);
    sb.env.setEnv("PATH", emptyPath.toUtf8());

    EXPECT_FALSE(claudeCodeDetected()) << "an empty home has no Claude Code";

    ASSERT_TRUE(ants::mcp_orientation::installAt(sb.home).ok);
    ASSERT_TRUE(QFileInfo::exists(sb.home + QStringLiteral("/.claude/settings.json")));
    EXPECT_FALSE(claudeCodeDetected())
        << "Ants' own SessionStart hook must not read as Claude Code";

    ASSERT_TRUE(QDir().mkpath(sb.home + QStringLiteral("/.claude/downloads")));
    EXPECT_FALSE(claudeCodeDetected())
        << "the folder a failed installer leaves must not hide the retry";

    // Claude Code's own record: it ran here, from a PATH Ants cannot see.
    const QString record = sb.home + QStringLiteral("/.claude.json");
    ASSERT_TRUE(writeFile(record, "{}"));
    EXPECT_TRUE(claudeCodeDetected()) << "~/.claude.json is written by Claude Code";
    ASSERT_TRUE(QFile::remove(record));

    const QString program = sb.home + QStringLiteral("/.local/bin/claude");
    ASSERT_TRUE(writeFile(program, "#!/bin/sh\n"));
    ASSERT_TRUE(makeExecutable(program));
    EXPECT_TRUE(claudeCodeDetected()) << "the installer's program must be found";
}

// ANTS-8082 — a reinstall that cannot write the key file keeps the old key.
TEST(ClaudeSetup, Ants8082AFailedKeyWriteKeepsTheKey) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString fx = sb.path(QStringLiteral("fx"));
    ASSERT_TRUE(writeFile(fx + QStringLiteral("/ants-osc133.bash"), "# v1\n"));
    ASSERT_TRUE(installShellIntegration({fx}).ok);
    const QString key = sb.home + QStringLiteral("/.config/ants-terminal/osc133.key");
    const QByteArray before = readFile(key);
    ASSERT_FALSE(before.isEmpty());
    // A folder that is not empty, where the temporary file would go.
    ASSERT_TRUE(writeFile(key + QStringLiteral(".tmp/blocker"), "x"));
    EXPECT_FALSE(installShellIntegration({fx}).ok);
    EXPECT_EQ(readFile(key), before);
}

// ANTS-6620 — a file holding one marker and not its partner is left alone.
// withBlock found no pair, so it appended a second, whole block below the
// orphan.
TEST(ClaudeSetup, Ants6620HalfBlockIsRefused) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString md = sb.path(QStringLiteral("claude/CLAUDE.md"));
    for (const QByteArray &seed :
         {QByteArray("# mine\n<!-- ants-terminal:begin -->\nold note\n"),
          QByteArray("# mine\nold note\n<!-- ants-terminal:end -->\n")}) {
        ASSERT_TRUE(writeFile(md, seed));
        const Outcome o = installClaudeMdNote(md);
        EXPECT_FALSE(o.ok) << "a lone marker must be refused: " << o.message.toStdString();
        EXPECT_EQ(readFile(md), seed) << "a CLAUDE.md with a lone marker must not be rewritten";
    }

    const QString fx = sb.path(QStringLiteral("scripts"));
    ASSERT_TRUE(writeFile(fx + QStringLiteral("/ants-osc133.bash"), "# fixture\n"));
    const QString bashrc = sb.home + QStringLiteral("/.bashrc");
    const QByteArray rcSeed = "alias a=b\n" + kShBegin + "\n[ -f x ] && source x\n";
    ASSERT_TRUE(writeFile(bashrc, rcSeed));
    const Outcome o = installShellIntegration({fx});
    EXPECT_FALSE(o.ok) << "a .bashrc with a lone marker must be refused: "
                       << o.message.toStdString();
    EXPECT_EQ(readFile(bashrc), rcSeed) << "the .bashrc must not be rewritten";
    EXPECT_FALSE(QFileInfo::exists(keyFilePath(sb)))
        << "a refused install must write nothing, the key file included";
}

// ANTS-6983 — a stray marker beside a whole pair: the pair was found, so the
// check passed, and the install rewrote the pair and kept the stray.
TEST(ClaudeSetup, Ants6983StrayMarkerBesideAPairIsRefused) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString md = sb.path(QStringLiteral("claude/CLAUDE.md"));
    for (const QByteArray &seed :
         {QByteArray("# mine\n<!-- ants-terminal:begin -->\nold\n<!-- ants-terminal:end -->\n"
                     "<!-- ants-terminal:begin -->\n"),
          QByteArray("<!-- ants-terminal:end -->\n# mine\n"
                     "<!-- ants-terminal:begin -->\nold\n<!-- ants-terminal:end -->\n")}) {
        ASSERT_TRUE(writeFile(md, seed));
        const Outcome o = installClaudeMdNote(md);
        EXPECT_FALSE(o.ok) << "a stray marker must be refused: " << o.message.toStdString();
        EXPECT_EQ(readFile(md), seed) << "a CLAUDE.md with a stray marker must not be rewritten";
    }
}

// ANTS-7117 — a stray marker beside a whole pair read as Installed, and Remove
// deleted the pair and kept the stray. It is Partial, and Remove leaves no
// marker (INV-7) and keeps every other byte.
TEST(ClaudeSetup, Ants7117StrayMarkerIsPartialAndRemoveClearsIt) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString md = sb.path(QStringLiteral("claude/CLAUDE.md"));
    ASSERT_TRUE(writeFile(md, "# mine\n<!-- ants-terminal:begin -->\nold\n"
                              "<!-- ants-terminal:end -->\nbelow\n"
                              "<!-- ants-terminal:begin -->\nlast\n"));
    EXPECT_EQ(claudeMdNoteStatus(md).state, State::Partial);
    const Outcome o = removeClaudeMdNote(md);
    ASSERT_TRUE(o.ok) << o.message.toStdString();
    EXPECT_EQ(readFile(md), QByteArray("# mine\nbelow\nlast\n"));
    EXPECT_EQ(claudeMdNoteStatus(md).state, State::Missing);
}

// ANTS-6620 — "Installed" means our forwarder runs on every event, not that
// each event has some hook. The user's own hooks sit on these events too.
TEST(ClaudeSetup, Ants6620StatusHooksNeedOurScriptOnEachEvent) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    ASSERT_TRUE(installStatusHooks().ok);
    ASSERT_EQ(statusHooksStatus().state, State::Installed);

    const QString settings = sb.home + QStringLiteral("/.claude/settings.json");
    QJsonObject root = readJson(settings);
    QJsonObject hooks = root.value("hooks").toObject();
    const QJsonArray userOnly{QJsonObject{
        {"hooks", QJsonArray{QJsonObject{{"type", "command"},
                                         {"command", "/x/user-hook.sh"}}}}}};
    for (const QString &event : hooks.keys()) hooks[event] = userOnly;
    root["hooks"] = hooks;
    ASSERT_TRUE(writeFile(settings, QJsonDocument(root).toJson()));

    const Status st = statusHooksStatus();
    EXPECT_NE(st.state, State::Installed)
        << "with only the user's hooks left on each event the status must not "
           "read Installed; detail: " << st.detail.toStdString();
}

// ANTS-7989 — Claude Code refuses a tool call whose PreToolUse hook outlives
// its timeout, and 2 s was too short on a loaded machine. The forwarder's
// entries get 10 s; an older install still at 2 reads Partial until Install
// raises it, and a longer timeout the user chose is kept.
TEST(ClaudeSetup, Ants7989ForwarderTimeoutIsTenSeconds) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    ASSERT_TRUE(installStatusHooks().ok);
    const QString settings = sb.home + QStringLiteral("/.claude/settings.json");
    const QString script = ConfigPaths::antsClaudeForwardScript();
    // Reads every forwarder timeout, or sets them all when `to` is positive.
    auto timeouts = [&](int to = 0) {
        QJsonObject root = readJson(settings);
        QJsonObject hooks = root.value("hooks").toObject();
        QList<int> seen;
        for (const QString &event : hooks.keys()) {
            QJsonArray groups = hooks.value(event).toArray();
            for (int g = 0; g < groups.size(); ++g) {
                QJsonObject group = groups[g].toObject();
                QJsonArray hs = group.value("hooks").toArray();
                for (int i = 0; i < hs.size(); ++i) {
                    QJsonObject h = hs[i].toObject();
                    if (h.value("command").toString() != script) continue;
                    if (to > 0) h["timeout"] = to;
                    seen << h.value("timeout").toInt();
                    hs[i] = h;
                }
                group["hooks"] = hs;
                groups[g] = group;
            }
            hooks[event] = groups;
        }
        root["hooks"] = hooks;
        if (to > 0) EXPECT_TRUE(writeFile(settings, QJsonDocument(root).toJson()));
        return seen;
    };
    const QList<int> fresh = timeouts();
    ASSERT_FALSE(fresh.isEmpty());
    for (int t : fresh) EXPECT_EQ(t, 10) << "a fresh install";

    timeouts(2);
    EXPECT_EQ(statusHooksStatus().state, State::Partial)
        << "an install left at 2 s must not read Installed";
    ASSERT_TRUE(installStatusHooks().ok);
    for (int t : timeouts()) EXPECT_EQ(t, 10) << "Install raises an old timeout";
    EXPECT_EQ(statusHooksStatus().state, State::Installed);

    timeouts(30);
    EXPECT_EQ(statusHooksStatus().state, State::Installed);
    ASSERT_TRUE(installStatusHooks().ok);
    for (int t : timeouts()) EXPECT_EQ(t, 30) << "a longer timeout is the user's";

    // The raise touches only the forwarder's entries: a user's group with no
    // "hooks" array and a user's own hook stay byte for byte, and a timeout
    // that is not a number is left alone.
    timeouts(2);
    QJsonObject root = readJson(settings);
    QJsonObject hooks = root.value("hooks").toObject();
    const QString event = hooks.keys().first();
    QJsonArray groups = hooks.value(event).toArray();
    const QJsonObject bare{{"matcher", "x"}};
    const QJsonObject mine{{"hooks", QJsonArray{QJsonObject{
        {"type", "command"}, {"command", "/x/user-hook.sh"}, {"timeout", 1}}}}};
    groups.append(bare);
    groups.append(mine);
    hooks[event] = groups;
    const QString other = hooks.keys().last();
    QJsonArray otherGroups = hooks.value(other).toArray();
    QJsonObject g0 = otherGroups[0].toObject();
    QJsonArray g0hooks = g0.value("hooks").toArray();
    QJsonObject h0 = g0hooks[0].toObject();
    h0["timeout"] = QStringLiteral("30");
    g0hooks[0] = h0;
    g0["hooks"] = g0hooks;
    otherGroups[0] = g0;
    hooks[other] = otherGroups;
    root["hooks"] = hooks;
    ASSERT_TRUE(writeFile(settings, QJsonDocument(root).toJson()));
    ASSERT_NE(event, other);

    ASSERT_TRUE(installStatusHooks().ok);
    const QJsonObject after = readJson(settings).value("hooks").toObject();
    const QJsonArray eventAfter = after.value(event).toArray();
    EXPECT_TRUE(eventAfter.contains(bare)) << "a group with no hooks array is kept as it was";
    EXPECT_TRUE(eventAfter.contains(mine)) << "the user's own hook keeps its timeout";
    const QJsonValue kept = after.value(other).toArray()[0].toObject()
                                .value("hooks").toArray()[0].toObject().value("timeout");
    EXPECT_EQ(kept, QJsonValue(QStringLiteral("30"))) << "a non-numeric timeout is left alone";
}

// ANTS-6620 — the source line quotes the script path so the shell expands
// nothing in it. In double quotes, `$(...)` in an install path ran in every
// new shell.
TEST(ClaudeSetup, Ants6620SourceLineExpandsNothing) {
    const QString bash = QStandardPaths::findExecutable(QStringLiteral("bash"));
    if (bash.isEmpty()) GTEST_SKIP() << "bash not on PATH";
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString fx = sb.path(QStringLiteral("it's $(touch pwned) `true` dir"));
    ASSERT_TRUE(writeFile(fx + QStringLiteral("/ants-osc133.bash"),
                          "echo fixture-sourced\n"));
    const Outcome o = installShellIntegration({fx});
    ASSERT_TRUE(o.ok) << o.message.toStdString();

    QString line;
    for (const QString &l : QString::fromUtf8(readFile(sb.home + QStringLiteral("/.bashrc")))
                                .split(QLatin1Char('\n')))
        if (l.startsWith(QStringLiteral("[ -f "))) line = l;
    ASSERT_FALSE(line.isEmpty()) << "no source line in .bashrc";

    const QString cwd = sb.path(QStringLiteral("cwd"));
    ASSERT_TRUE(QDir().mkpath(cwd));
    QProcess sh;
    sh.setWorkingDirectory(cwd);
    sh.start(bash, {QStringLiteral("--noprofile"), QStringLiteral("--norc"),
                    QStringLiteral("-c"), line});
    ASSERT_TRUE(sh.waitForFinished(10000));
    EXPECT_FALSE(QFileInfo::exists(cwd + QStringLiteral("/pwned")))
        << "the shell ran a command substitution from the path: "
        << line.toStdString();
    EXPECT_TRUE(sh.readAllStandardOutput().contains("fixture-sourced"))
        << "the script at a path with shell characters was not sourced: "
        << line.toStdString();
}

// ANTS-6022 — the hook scripts live in config.json's folder, so they follow
// XDG_CONFIG_HOME. Entries written for another folder keep working until the
// user installs again, which moves them without running anything twice.
TEST(ClaudeSetup, Ants6022HooksFollowTheConfigFolder) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString settings = sb.home + QStringLiteral("/.claude/settings.json");
    const QString foreign = QStringLiteral("/x/foreign.sh");
    ASSERT_TRUE(writeFile(
        settings,
        "{\"hooks\":{\"UserPromptSubmit\":[{\"hooks\":[{\"type\":\"command\","
        "\"command\":\"/x/foreign.sh\"}]}]}}"));
    ASSERT_TRUE(installStatusHooks().ok);
    ASSERT_TRUE(installGitContextHook().ok);
    const QString oldForward = ConfigPaths::antsClaudeForwardScript();
    const QString oldGit = ConfigPaths::antsClaudeGitContextScript();
    ASSERT_EQ(oldForward, sb.home + QStringLiteral(
        "/.config/ants-terminal/hooks/claude-forward.sh"));

    const QString moved = sb.path(QStringLiteral("cfg"));
    sb.env.setEnv("XDG_CONFIG_HOME", moved.toUtf8());
    const QString newForward = ConfigPaths::antsClaudeForwardScript();
    const QString newGit = ConfigPaths::antsClaudeGitContextScript();
    EXPECT_EQ(newForward, moved + QStringLiteral("/ants-terminal/hooks/claude-forward.sh"));

    // Nothing reinstalled: the old entries work, and say where they run.
    const Status before = statusHooksStatus();
    EXPECT_EQ(before.state, State::Installed) << before.detail.toStdString();
    EXPECT_TRUE(before.detail.contains(QFileInfo(oldForward).absolutePath()))
        << before.detail.toStdString();
    EXPECT_EQ(gitContextStatus().state, State::Installed);
    ASSERT_TRUE(writeFile(oldForward, "stale"));
    EXPECT_TRUE(refreshStatusHookScript().ok);
    EXPECT_EQ(readFile(oldForward), statusHookScript().toUtf8())
        << "the copy the entries still run must be kept current";
    EXPECT_FALSE(QFile::exists(newForward)) << "a refresh never installs";

    ASSERT_TRUE(installStatusHooks().ok);
    ASSERT_TRUE(installGitContextHook().ok);
    const QJsonObject hooks = readJson(settings).value("hooks").toObject();
    for (const QString &event : hooks.keys()) {
        const QJsonArray entries = hooks.value(event).toArray();
        const bool prompt = event == QLatin1String("UserPromptSubmit");
        EXPECT_EQ(entriesWithCommand(entries, prompt ? newGit : newForward), 1)
            << event.toStdString();
        EXPECT_EQ(entriesWithCommand(entries, prompt ? oldGit : oldForward), 0)
            << event.toStdString();
        if (prompt) EXPECT_EQ(entriesWithCommand(entries, foreign), 1);
    }
    EXPECT_TRUE(QFile::exists(oldForward)) << "a running session still calls it";
    const Status after = statusHooksStatus();
    EXPECT_EQ(after.state, State::Installed);
    EXPECT_FALSE(after.detail.contains(QStringLiteral("install again")))
        << after.detail.toStdString();

    // An entry in each folder collapses to one.
    QJsonObject root = readJson(settings);
    QJsonObject both = root.value("hooks").toObject();
    QJsonArray stop = both.value("Stop").toArray();
    stop.append(QJsonObject{{"hooks", QJsonArray{QJsonObject{
        {"type", "command"}, {"command", oldForward}}}}});
    both["Stop"] = stop;
    root["hooks"] = both;
    ASSERT_TRUE(writeFile(settings, QJsonDocument(root).toJson()));
    ASSERT_TRUE(installStatusHooks().ok);
    const QJsonArray fixed =
        readJson(settings).value("hooks").toObject().value("Stop").toArray();
    EXPECT_EQ(entriesWithCommand(fixed, newForward), 1);
    EXPECT_EQ(entriesWithCommand(fixed, oldForward), 0);
}

// A config folder whose name needs quoting: the entry must reach the script
// whole, and be recognised again.
TEST(ClaudeSetup, Ants6022HookPathIsQuotedWhenItNeedsIt) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString settings = sb.home + QStringLiteral("/.claude/settings.json");
    sb.env.setEnv("XDG_CONFIG_HOME", sb.path(QStringLiteral("it's a cfg")).toUtf8());
    ASSERT_TRUE(installStatusHooks().ok);
    ASSERT_TRUE(installGitContextHook().ok);
    const QString forward = ConfigPaths::antsClaudeForwardScript();
    const QJsonArray stop =
        readJson(settings).value("hooks").toObject().value("Stop").toArray();
    ASSERT_EQ(entriesWithCommand(stop, shellQuote(forward)), 1);

    QProcess shell;
    shell.start(QStringLiteral("/bin/sh"),
                {QStringLiteral("-c"), shellQuote(forward) + QStringLiteral(" </dev/null")});
    ASSERT_TRUE(shell.waitForFinished(10000));
    EXPECT_EQ(shell.exitCode(), 0) << "the command must run the script";

    EXPECT_EQ(statusHooksStatus().state, State::Installed);
    EXPECT_EQ(gitContextStatus().state, State::Installed);
    const QByteArray before = readFile(settings);
    ASSERT_TRUE(installStatusHooks().ok);
    ASSERT_TRUE(installGitContextHook().ok);
    EXPECT_EQ(readFile(settings), before) << "installing again changes nothing";
}

// Only an entry that is our script and nothing else is ours to move.
TEST(ClaudeSetup, Ants6022AWrappedEntryIsTheUsersOwn) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString settings = sb.home + QStringLiteral("/.claude/settings.json");
    const QString wrapped = QStringLiteral("/usr/bin/timeout 5 ")
                            + ConfigPaths::antsClaudeForwardScript();
    const QJsonObject group{{"hooks", QJsonArray{QJsonObject{
        {"type", "command"}, {"command", wrapped}}}}};
    ASSERT_TRUE(writeFile(settings, QJsonDocument(QJsonObject{{"hooks",
        QJsonObject{{"Stop", QJsonArray{group}}}}}).toJson()));
    ASSERT_TRUE(installStatusHooks().ok);
    const QJsonArray stop =
        readJson(settings).value("hooks").toObject().value("Stop").toArray();
    EXPECT_EQ(entriesWithCommand(stop, wrapped), 1);
    EXPECT_EQ(entriesWithCommand(stop, ConfigPaths::antsClaudeForwardScript()), 1);
}

// Entries can run a copy in a folder that is neither the current one nor
// ~/.config; the start-up refresh keeps that copy current too.
TEST(ClaudeSetup, Ants6022RefreshReachesTheFolderTheEntriesName) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    sb.env.setEnv("XDG_CONFIG_HOME", sb.path(QStringLiteral("one")).toUtf8());
    ASSERT_TRUE(installStatusHooks().ok);
    const QString wired = ConfigPaths::antsClaudeForwardScript();
    sb.env.setEnv("XDG_CONFIG_HOME", sb.path(QStringLiteral("two")).toUtf8());
    ASSERT_TRUE(writeFile(wired, "stale"));
    EXPECT_TRUE(refreshStatusHookScript().ok);
    EXPECT_EQ(readFile(wired), statusHookScript().toUtf8());
    EXPECT_FALSE(QFile::exists(ConfigPaths::antsClaudeForwardScript()));
}

// ANTS-8073 — a copy in another folder that runs beside the installed one is
// seen too: the status says so and the refresh rewrites it.
TEST(ClaudeSetup, Ants8073AMovedCopyBesideTheInstalledOneIsSeen) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString settings = sb.home + QStringLiteral("/.claude/settings.json");
    sb.env.setEnv("XDG_CONFIG_HOME", sb.path(QStringLiteral("one")).toUtf8());
    ASSERT_TRUE(installStatusHooks().ok);
    const QString old = ConfigPaths::antsClaudeForwardScript();
    sb.env.setEnv("XDG_CONFIG_HOME", sb.path(QStringLiteral("two")).toUtf8());
    const QString current = ConfigPaths::antsClaudeForwardScript();
    ASSERT_TRUE(writeFile(current, statusHookScript().toUtf8()));
    ASSERT_TRUE(writeFile(old, "stale"));
    QJsonObject root = readJson(settings);
    QJsonObject hooks = root.value("hooks").toObject();
    for (const QString &event : hooks.keys()) {
        QJsonArray entries = hooks.value(event).toArray();
        entries.append(QJsonObject{{"hooks", QJsonArray{QJsonObject{
            {"type", "command"}, {"command", current}, {"timeout", 10}}}}});
        hooks[event] = entries;
    }
    root["hooks"] = hooks;
    ASSERT_TRUE(writeFile(settings, QJsonDocument(root).toJson()));

    const Status st = statusHooksStatus();
    EXPECT_TRUE(st.detail.contains(QStringLiteral("install again"))) << st.detail.toStdString();
    EXPECT_TRUE(refreshStatusHookScript().ok);
    EXPECT_EQ(readFile(old), statusHookScript().toUtf8());
}

// ANTS-8073 — an `add` that fails after the `remove` puts the old
// registration back.
TEST(ClaudeSetup, Ants8073AFailedRegistrationRestoresTheOldOne) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString bin = sb.path(QStringLiteral("bin"));
    const QString log = sb.path(QStringLiteral("claude.log"));
    const QString json = sb.home + QStringLiteral("/.claude.json");
    sb.env.unsetEnv("CLAUDE_CONFIG_DIR");
    ASSERT_TRUE(writeFile(json, R"({"mcpServers":{"ants":{"command":"/old/ants-mcpd"}}})"));
    ASSERT_TRUE(writeFile(bin + QStringLiteral("/claude"),
        "#!/bin/sh\n"
        "echo \"$*\" >> \"$HOME/../claude.log\"\n"
        "case \"$*\" in\n"
        "  \"mcp remove\"*) echo '{}' > \"$HOME/.claude.json\";;\n"
        "  *\"-- /new/ants.AppImage --mcpd\") exit 1;;\n"
        "esac\n"));
    QFile::setPermissions(bin + QStringLiteral("/claude"),
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                              QFileDevice::ExeOwner);
    sb.env.setEnv("PATH", QFile::encodeName(bin) + ":/usr/bin:/bin");
    sb.env.setEnv("APPIMAGE", QByteArrayLiteral("/new/ants.AppImage"));

    QObject owner;
    bool finished = false;
    Outcome got{true, QString()};
    registerMcp(&owner, [&](const Outcome &o) { got = o; finished = true; });
    QElapsedTimer clock;
    clock.start();
    while (!finished && clock.elapsed() < 20000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    ASSERT_TRUE(finished);
    EXPECT_FALSE(got.ok);
    EXPECT_TRUE(got.message.contains(QStringLiteral("put back"))) << got.message.toStdString();
    EXPECT_TRUE(readFile(log).trimmed().endsWith(
        "mcp add --scope user ants -- /old/ants-mcpd")) << readFile(log).constData();
}

// ANTS-8073 — zsh reads .zshrc from ZDOTDIR, and an AppImage's copy of the
// script that no longer matches the bundled one is not Installed.
TEST(ClaudeSetup, Ants8073ShellIntegrationFollowsZdotdirAndTheBundle) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    const QString fx = sb.path(QStringLiteral("fx"));
    const QString script = fx + QStringLiteral("/ants-osc133.zsh");
    ASSERT_TRUE(writeFile(script, "# v1\n"));
    const QString zdot = sb.path(QStringLiteral("zdot"));
    QDir().mkpath(zdot);
    sb.env.setEnv("SHELL", QByteArrayLiteral("/usr/bin/zsh"));
    sb.env.setEnv("ZDOTDIR", zdot.toUtf8());
    sb.env.setEnv("APPIMAGE", QByteArrayLiteral("/opt/ants.AppImage"));

    ASSERT_TRUE(installShellIntegration({fx}).ok);
    EXPECT_TRUE(readFile(zdot + QStringLiteral("/.zshrc")).contains("ants-osc133.zsh"));
    EXPECT_FALSE(QFile::exists(sb.home + QStringLiteral("/.zshrc")));
    ASSERT_EQ(shellIntegrationStatus({fx}).state, State::Installed);

    ASSERT_TRUE(writeFile(script, "# v2\n"));
    EXPECT_EQ(shellIntegrationStatus({fx}).state, State::Partial);
}

// ANTS-5561 — an install edits settings.json as text: the user's key order,
// indentation and untouched text stay as they were.
TEST(ClaudeSetup, Ants5561InstallKeepsTheSettingsLayout) {
    Sandbox sb;
    ASSERT_TRUE(sb.valid());
    sb.env.unsetEnv("CLAUDE_CONFIG_DIR");
    const QString settings = sb.home + QStringLiteral("/.claude/settings.json");
    const QString script = ConfigPaths::antsClaudeGitContextScript();

    const QByteArray head =
        "{\n"
        "  \"model\": \"opus\",\n"
        "  \"env\": {\"B\": \"2\", \"A\": \"\\/a\"},\n"
        "  \"hooks\": {\n"
        "    \"Stop\": [\n"
        "      {\"hooks\": [{\"type\": \"command\", \"command\": \"/x/stop.sh\"}]}\n"
        "    ],\n"
        "    \"UserPromptSubmit\": [\n"
        "      {\n"
        "        \"hooks\": [\n"
        "          { \"type\": \"command\", \"command\": \"/x/foreign.sh\" }\n"
        "        ]\n"
        "      }";
    const QByteArray tail =
        "\n"
        "    ]\n"
        "  },\n"
        "  \"cleanupPeriodDays\": 30.0\n"
        "}\n";
    ASSERT_TRUE(writeFile(settings, head + tail));
    ASSERT_TRUE(installGitContextHook().ok);

    const QByteArray added =
        ",\n"
        "      {\n"
        "        \"hooks\": [\n"
        "          {\n"
        "            \"command\": \"" + script.toUtf8() + "\",\n"
        "            \"timeout\": 2,\n"
        "            \"type\": \"command\"\n"
        "          }\n"
        "        ],\n"
        "        \"matcher\": \"\"\n"
        "      }";
    EXPECT_EQ(readFile(settings).toStdString(), (head + added + tail).toStdString());

    // Keys an install adds go after the user's, at the file's indent.
    ASSERT_TRUE(writeFile(settings,
                          "{\n\t\"zeta\": 1,\n\t\"alpha\": []\n}\n"));
    ASSERT_TRUE(installGitContextHook().ok);
    const QByteArray tabbed = readFile(settings);
    EXPECT_TRUE(tabbed.startsWith(
        "{\n\t\"zeta\": 1,\n\t\"alpha\": [],\n\t\"hooks\": {\n"
        "\t\t\"UserPromptSubmit\": [\n\t\t\t{\n")) << tabbed.constData();
    EXPECT_TRUE(tabbed.endsWith("\n\t}\n}\n")) << tabbed.constData();

    // A file on one line stays on one line.
    ASSERT_TRUE(writeFile(settings, "{\"zeta\":1,\"alpha\":2}"));
    ASSERT_TRUE(installGitContextHook().ok);
    const QByteArray oneLine = readFile(settings);
    EXPECT_TRUE(oneLine.startsWith("{\"zeta\":1,\"alpha\":2,\"hooks\":{"))
        << oneLine.constData();
    EXPECT_EQ(oneLine.count('\n'), 0) << oneLine.constData();

    // A dropped array element takes only its own lines with it.
    const QByteArray before = "{\n  \"hooks\": {\n    \"UserPromptSubmit\": [";
    const QByteArray moved =
        "\n      {\"hooks\": [{\"type\": \"command\", "
        "\"command\": \"/old/ants-terminal/hooks/claude-git-context.sh\"}]},";
    const QByteArray rest =
        "\n      {\"hooks\": [{\"type\": \"command\",   \"command\": \"/x/foreign.sh\"}]},"
        "\n      {\"hooks\": [{\"type\": \"command\", \"command\": \""
        + script.toUtf8() + "\"}]}\n    ]\n  }\n}\n";
    ASSERT_TRUE(writeFile(settings, before + moved + rest));
    ASSERT_TRUE(installGitContextHook().ok);
    EXPECT_EQ(readFile(settings).toStdString(), (before + rest).toStdString());

    // A key written twice cannot be edited in place: today's writer.
    ASSERT_TRUE(writeFile(settings, "{\"zeta\": 1, \"zeta\": 2}\n"));
    ASSERT_TRUE(installGitContextHook().ok);
    EXPECT_EQ(readFile(settings).toStdString(),
              QJsonDocument(readJson(settings))
                  .toJson(QJsonDocument::Indented).toStdString());
}
