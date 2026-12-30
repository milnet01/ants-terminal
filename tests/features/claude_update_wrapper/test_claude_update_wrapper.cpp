// Claude Code updates before each session started in an Ants tab — see
// spec.md. ANTS-7844. Behavioural: each case runs the installed wrapper on a
// real Pty, so it sees a terminal, and reads what a fake claude logged.

#include "claudemodelchoice.h"
#include "claudeupdatewrapper.h"
#include "config.h"
#include "ptyhandler.h"

#include "../../_support/expect.h"
#include "../../_support/xdg_guard.h"
#include "../../_support/testfiles.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <cstdio>
#include <ctime>
#include <functional>
#include <string>
#include <tuple>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

ANTS_TEST_SCOPE();

namespace {

bool writeScript(const QString &path, const QByteArray &text) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(text);
    f.close();
    return ::chmod(path.toLocal8Bit().constData(), 0755) == 0;
}

// The fake claude: logs "update" for an update and "run:<args>|X=<X>" for
// anything else. FAKE_UPDATE=fail fails the update; hang never finishes it.
constexpr const char *kFakeClaude =
    "#!/bin/sh\n"
    "if [ \"$1\" = update ]; then\n"
    "  echo update >> \"$FAKE_LOG\"\n"
    "  case \"${FAKE_UPDATE:-}\" in fail) exit 1;; hang) exec sleep 30;; esac\n"
    "  exit 0\n"
    "fi\n"
    "echo \"run:$*|X=${X:-}\" >> \"$FAKE_LOG\"\n";

// The tab's shell. CASE_MODE=bashrc puts the fake's folder first on PATH,
// as a ~/.bashrc line does, then types claude. CASE_MODE=path puts it last
// and runs `command claude`, which skips the bash function.
constexpr const char *kDriver =
    "#!/bin/bash\n"
    "[ -n \"$CASE_CWD\" ] && cd \"$CASE_CWD\"\n"
    "echo \"first=${PATH%%:*}|type=$(type -t claude)\" >> \"$FAKE_LOG\"\n"
    "if [ \"$CASE_MODE\" = path ]; then\n"
    "  PATH=\"$PATH:$FAKE_BIN\"\n"
    "  eval \"$CASE_PREFIX command claude $CASE_ARGS\"\n"
    "else\n"
    "  PATH=\"$FAKE_BIN:$PATH\"\n"
    "  eval \"$CASE_PREFIX claude $CASE_ARGS\"\n"
    "fi\n";

struct Sandbox {
    QTemporaryDir tmp;
    QString wrapDir, fakeBin, log, driver, cfgDir;
};

// Runs the driver on a Pty with these case settings; returns the fake's log.
// `tick` runs while it waits. The last case's update is forgotten first
// unless `keepUpdated` (ANTS-7876).
QByteArray runCase(Sandbox &s, const QByteArray &args, const QByteArray &mode = "bashrc",
                   const QByteArray &prefix = {}, const QByteArray &update = {},
                   const QString &cwd = {}, bool keepUpdated = false,
                   const std::function<void(qint64)> &tick = {}) {
    QFile::remove(s.log);
    if (!keepUpdated) QFile::remove(s.wrapDir + "/.updated");
    ants_test::XdgGuard env;
    env.setEnv("CASE_ARGS", args);
    env.setEnv("CASE_CWD", cwd.toLocal8Bit());
    env.setEnv("CASE_MODE", mode);
    env.setEnv("CASE_PREFIX", prefix);
    env.setEnv("FAKE_UPDATE", update);
    bool finished = false;
    {
        Pty pty;
        QObject::connect(&pty, &Pty::finished, [&](int) { finished = true; });
        if (!pty.start(s.driver)) return "pty-start-failed";
        QElapsedTimer clock;
        clock.start();
        while (!finished && clock.elapsed() < 8000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            if (tick) tick(clock.elapsed());
        }
    }
    return ants_test::slurpBytes(s.log);
}

void check(bool ok, const char *tag, const std::string &what, const QByteArray &log) {
    expect(ok, tag, what + "; the fake logged:\n" + log.toStdString());
}

// ANTS-7877 — INV-9 and INV-10: a session is named after its project's
// roadmap slug. INV-11's no-store half is every case above, run with an empty
// XDG_DATA_HOME. The wrapper reads the store with the sqlite3 command;
// without it these cases cannot run and say so.
void checkSessionNames(Sandbox &s) {
    const QString sqlite = QStandardPaths::findExecutable("sqlite3");
    if (sqlite.isEmpty()) {
        std::fprintf(stderr, "sqlite3 is not on PATH: ANTS-7877 naming cases not run\n");
        return;
    }
    // The quote checks the wrapper's SQL quoting.
    const QString proj = s.tmp.path() + "/it's proj";
    QDir().mkpath(proj + "/deep/dir");
    QDir().mkpath(proj + "/sub");
    QDir().mkpath(proj + "/gone");
    const QString root = QFileInfo(proj).canonicalFilePath();
    QString q = root;
    q.replace("'", "''");
    QDir().mkpath(s.tmp.path() + "/data/ants-terminal");
    QProcess db;
    db.start(sqlite, {s.tmp.path() + "/data/ants-terminal/roadmap.sqlite",
                      "CREATE TABLE project (root TEXT, export_slug TEXT, deregistered_at TEXT);"
                      "INSERT INTO project VALUES ('" + q + "', 'demo', NULL),"
                      " ('" + q + "/sub', 'inner', NULL),"
                      " ('" + q + "/gone', 'gone', '2026-12-01T00:00:00Z');"});
    db.waitForFinished(5000);
    expect(db.exitCode() == 0, "ANTS-7877-setup", "could not write the test roadmap store");

    // INV-9 — the nearest registered root names the session; an explicit
    // name, a one-shot run and an unregistered folder get none.
    const std::tuple<const char *, QString, const char *> named[] = {
        {"", proj, "update\nrun:-n demo|X=\n"},
        {"--chrome", proj + "/deep/dir", "update\nrun:-n demo --chrome|X=\n"},
        {"", proj + "/sub", "update\nrun:-n inner|X=\n"},
        {"", proj + "/gone", "update\nrun:-n demo|X=\n"},
        {"", s.tmp.path(), "update\nrun:|X=\n"},
        {"-n mine", proj, "update\nrun:-n mine|X=\n"},
        {"--name=mine", proj, "update\nrun:--name=mine|X=\n"},
        {"-p hi", proj, "run:-p hi|X=\n"},
    };
    for (const auto &[args, dir, expected] : named) {
        const QByteArray log = runCase(s, args, "bashrc", {}, {}, dir);
        check(log.endsWith(expected), "ANTS-7877-INV-9",
              std::string("claude ") + args + " in " + dir.toStdString() +
                  " must run as: " + expected, log);
    }

    // INV-9 — the user's ~/.sqliterc does not reach the name.
    QDir().mkpath(s.tmp.path() + "/rc-home");
    QFile rc(s.tmp.path() + "/rc-home/.sqliterc");
    if (rc.open(QIODevice::WriteOnly)) rc.write(".headers on\n.mode box\n");
    rc.close();
    const QByteArray rcLog = runCase(
        s, "", "bashrc", "HOME='" + QFile::encodeName(s.tmp.path()) + "/rc-home'", {}, s.tmp.path() + "/it's proj");
    check(rcLog.endsWith("update\nrun:-n demo|X=\n"), "ANTS-7877-INV-9",
          "a .sqliterc must not change the session name", rcLog);

    // INV-10 — a name a live session holds goes to the next free suffix; a
    // dead session's record does not hold it.
    QDir().mkpath(s.tmp.path() + "/cc/sessions");
    auto session = [&](qint64 pid, const char *name) {
        QFile f(s.tmp.path() + "/cc/sessions/" + QString::number(pid) + ".json");
        if (f.open(QIODevice::WriteOnly))
            f.write(QByteArray("{\"pid\":") + QByteArray::number(pid) +
                    ",\"name\": \"" + name + "\",\"nameSource\":\"derived\"}");
    };
    session(QCoreApplication::applicationPid(), "demo");
    session(2147483646, "demo-2");
    QByteArray log = runCase(s, "", "bashrc", {}, {}, proj);
    check(log.endsWith("update\nrun:-n demo-2|X=\n"), "ANTS-7877-INV-10",
          "with demo held by a live session the next one must be demo-2", log);
}

// ANTS-7876 — INV-12 and INV-13. The test holds the lock as another tab's
// update would.
void checkOneUpdate(Sandbox &s) {
    const QByteArray updated = QFile::encodeName(s.wrapDir + "/.updated");
    QByteArray log = runCase(s, "");
    check(log.endsWith("update\nrun:|X=\n") && QFileInfo::exists(s.wrapDir + "/.updated"),
          "ANTS-7876-INV-12", "a launch must update and record it", log);
    log = runCase(s, "", "bashrc", {}, {}, {}, true);
    check(!log.contains("update\n") && log.endsWith("run:|X=\n"), "ANTS-7876-INV-12",
          "a second launch within 10 minutes must not update", log);
    struct utimbuf old{::time(nullptr) - 11 * 60, ::time(nullptr) - 11 * 60};
    ::utime(updated.constData(), &old);
    log = runCase(s, "", "bashrc", {}, {}, {}, true);
    check(log.endsWith("update\nrun:|X=\n"), "ANTS-7876-INV-12",
          "a launch 11 minutes later must update", log);
    // A clock set back leaves the stamp in the future.
    struct utimbuf ahead{::time(nullptr) + 2 * 86400, ::time(nullptr) + 2 * 86400};
    ::utime(updated.constData(), &ahead);
    log = runCase(s, "", "bashrc", {}, {}, {}, true);
    check(log.endsWith("update\nrun:|X=\n"), "ANTS-7876-INV-12",
          "a stamp from the future must not stop the update", log);
    log = runCase(s, "", "bashrc", {}, "fail");
    check(!QFileInfo::exists(s.wrapDir + "/.updated"), "ANTS-7876-INV-12",
          "a failed update must not count as one", log);

    if (QStandardPaths::findExecutable("flock").isEmpty()) {
        std::fprintf(stderr, "flock is not on PATH: ANTS-7876 lock cases not run\n");
        return;
    }
    const int lock = ::open(QFile::encodeName(s.wrapDir + "/.update.lock").constData(),
                            O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (lock < 0 || ::flock(lock, LOCK_EX | LOCK_NB) != 0) {
        expect(false, "ANTS-7876-setup", "could not hold the update lock");
        if (lock >= 0) ::close(lock);
        return;
    }
    // The other tab never finishes: this one waits 1 s
    // (ANTS_CLAUDE_UPDATE_TIMEOUT), then starts with no update of its own.
    QElapsedTimer waited;
    waited.start();
    log = runCase(s, "");
    check(!log.contains("update\n") && log.endsWith("run:|X=\n") && waited.elapsed() >= 900,
          "ANTS-7876-INV-13", "a launch must wait for another tab's update", log);
    // It finishes while this one waits.
    bool released = false;
    log = runCase(s, "", "bashrc", "ANTS_CLAUDE_UPDATE_TIMEOUT=6", {}, {}, false,
                  [&](qint64 ms) {
        if (released || ms < 500) return;
        QFile stamp(s.wrapDir + "/.updated");
        released = stamp.open(QIODevice::WriteOnly) && ::flock(lock, LOCK_UN) == 0;
    });
    check(released && !log.contains("update\n") && log.endsWith("run:|X=\n"),
          "ANTS-7876-INV-13", "a launch must use the update it waited for", log);
    ::close(lock);
}

// A sandbox with the fake claude, the tab's driver shell and the environment
// every case runs under. With `install` the wrapper is already in place.
struct Harness {
    Sandbox s;
    ants_test::XdgGuard env;
    QString wrapper;
    QByteArray first;   // the driver's first log line

    bool setUp(bool install = true) {
        if (!s.tmp.isValid()) {
            expect(false, "ANTS-7844-setup", "could not create QTemporaryDir");
            return false;
        }
        s.wrapDir = s.tmp.path() + "/wrap";
        s.fakeBin = s.tmp.path() + "/fake";
        s.log = s.tmp.path() + "/log";
        s.driver = s.tmp.path() + "/driver.sh";
        s.cfgDir = s.tmp.path() + "/cfg";
        QDir().mkpath(s.fakeBin);
        QDir().mkpath(s.cfgDir + "/ants-terminal");
        if (!writeScript(s.fakeBin + "/claude", kFakeClaude) ||
            !writeScript(s.driver, kDriver)) {
            expect(false, "ANTS-7844-setup", "could not write the fake claude or driver");
            return false;
        }
        wrapper = s.wrapDir + "/claude";
        if (install && !ClaudeUpdateWrapper::install(s.wrapDir)) {
            expect(false, "ANTS-7844-setup", "install() into an empty folder failed");
            return false;
        }
        env.setEnv("ANTS_CLAUDE_WRAPPER_DIR", s.wrapDir.toLocal8Bit());
        env.setEnv("PATH", "/usr/bin:/bin");
        env.setEnv("FAKE_BIN", s.fakeBin.toLocal8Bit());
        env.setEnv("FAKE_LOG", s.log.toLocal8Bit());
        env.setEnv("XDG_CONFIG_HOME", s.cfgDir.toLocal8Bit());
        // ANTS-7877 — no roadmap store and no Claude Code sessions until the
        // naming cases make them.
        env.setEnv("XDG_DATA_HOME", (s.tmp.path() + "/data").toLocal8Bit());
        env.setEnv("CLAUDE_CONFIG_DIR", (s.tmp.path() + "/cc").toLocal8Bit());
        env.setEnv("ANTS_CLAUDE_UPDATE_TIMEOUT", "1");
        first = "first=" + s.wrapDir.toLocal8Bit() + "|type=function\n";
        return true;
    }
};

}  // namespace

TEST(ClaudeUpdateWrapper, InstallWritesTheBuiltInWrapperOnce) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp(/*install=*/false));
    Sandbox &s = h.s;
    const QString &wrapper = h.wrapper;
    // INV-8 — install writes the built-in wrapper, executable, and leaves an
    // identical copy untouched.
    QFile builtIn(":/claude-wrapper/claude");
    const bool haveBuiltIn = builtIn.open(QIODevice::ReadOnly);
    const QByteArray builtInText = builtIn.readAll();
    expect(haveBuiltIn && !builtInText.isEmpty(), "ANTS-7844-INV-8",
           "the wrapper is not built in as :/claude-wrapper/claude");
    expect(ClaudeUpdateWrapper::install(s.wrapDir), "ANTS-7844-INV-8",
           "install() into an empty folder failed");
    expect(ants_test::slurpBytes(wrapper) == builtInText && QFileInfo(wrapper).isExecutable(),
           "ANTS-7844-INV-8", "the installed wrapper is not the built-in one, executable");
    struct utimbuf old{1000000000, 1000000000};
    ::utime(wrapper.toLocal8Bit().constData(), &old);
    expect(ClaudeUpdateWrapper::install(s.wrapDir) &&
               QFileInfo(wrapper).lastModified().toSecsSinceEpoch() == 1000000000,
           "ANTS-7844-INV-8", "re-installing an identical wrapper rewrote it");
    EXPECT_EQ(0, expect_finish());
}

TEST(ClaudeUpdateWrapper, BareAndOptionLaunchesUpdateThenRun) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp());
    Sandbox &s = h.s;
    // INV-7 + INV-1 — the bash function wins over a PATH that puts the real
    // claude first; a bare launch updates, then runs.
    QByteArray log = runCase(s, "");
    check(log == h.first + "update\nrun:|X=\n", "ANTS-7844-INV-7",
          "a tab must start with the wrapper first on PATH and a bash claude "
          "function, and a bare claude must update then run", log);
    log = runCase(s, "--chrome");
    check(log.endsWith("update\nrun:--chrome|X=\n"), "ANTS-7844-INV-1",
          "claude --chrome must update, then run with --chrome", log);
    log = runCase(s, "--resume abc 'fix the mcp'");
    check(log.endsWith("update\nrun:--resume abc fix the mcp|X=\n"), "ANTS-7844-INV-1",
          "options and a prompt are a session", log);
    EXPECT_EQ(0, expect_finish());
}

TEST(ClaudeUpdateWrapper, SubcommandsAndOneShotsDoNotUpdate) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp());
    Sandbox &s = h.s;
    // INV-2 — subcommands and one-shot flags do not update.
    const std::pair<const char *, const char *> oneShot[] = {
        {"mcp list", "run:mcp list|X=\n"}, {"update", "update\n"},
        {"-p hi", "run:-p hi|X=\n"},       {"--version", "run:--version|X=\n"},
        {"--help", "run:--help|X=\n"},     {"--model opus -p hi", "run:--model opus -p hi|X=\n"},
        {"remote-control", "run:remote-control|X=\n"}};
    QByteArray log;
    for (const auto &[args, expected] : oneShot) {
        log = runCase(s, args);
        check(log == h.first + expected, "ANTS-7844-INV-2",
              std::string("claude ") + args + " must run once, with no update first", log);
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(ClaudeUpdateWrapper, VariableSetInFrontReachesClaude) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp());
    Sandbox &s = h.s;
    // INV-5 — a variable set in front reaches the real claude.
    QByteArray log = runCase(s, "", "bashrc", "X=1");
    check(log.endsWith("update\nrun:|X=1\n"), "ANTS-7844-INV-5",
          "X=1 claude must pass X=1 through", log);
    EXPECT_EQ(0, expect_finish());
}

TEST(ClaudeUpdateWrapper, CommandClaudeThroughPathSkipsItsOwnFolder) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp());
    Sandbox &s = h.s;
    // INV-6 — through PATH alone, the wrapper skips its own folder.
    QByteArray log = runCase(s, "--chrome", "path");
    check(log.endsWith("update\nrun:--chrome|X=\n"), "ANTS-7844-INV-6",
          "command claude must reach the wrapper on PATH, which must find the "
          "real claude after it", log);

    // An Ants started in another Ants's tab: both wrappers are on PATH.
    const QString outer = s.tmp.path() + "/outer/claude-wrapper";
    ASSERT_TRUE(QDir().mkpath(outer));
    ASSERT_TRUE(ClaudeUpdateWrapper::install(outer));
    ants_test::XdgGuard env;
    env.setEnv("PATH", outer.toLocal8Bit() + ':' + qgetenv("PATH"));
    log = runCase(s, "--chrome", "path");
    check(log.endsWith("update\nrun:--chrome|X=\n"), "ANTS-7844-INV-6",
          "two wrappers must not run each other", log);
    EXPECT_EQ(0, expect_finish());
}

TEST(ClaudeUpdateWrapper, FailedOrHungUpdateStillStartsTheSession) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp());
    Sandbox &s = h.s;
    // INV-4 — a failed or hung update still starts the session.
    QByteArray log = runCase(s, "", "bashrc", {}, "fail");
    check(log.endsWith("update\nrun:|X=\n"), "ANTS-7844-INV-4",
          "a failed update must still start claude", log);
    QElapsedTimer hung;
    hung.start();
    log = runCase(s, "", "bashrc", {}, "hang");
    check(log.endsWith("update\nrun:|X=\n") && hung.elapsed() < 6000, "ANTS-7844-INV-4",
          "an update past ANTS_CLAUDE_UPDATE_TIMEOUT must be cut short", log);
    EXPECT_EQ(0, expect_finish());
}

TEST(ClaudeUpdateWrapper, ConfigSwitchTurnsUpdatingOff) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp());
    Sandbox &s = h.s;
    // INV-3 — the switch in config.json turns updating off.
    {
        QFile cfg(s.cfgDir + "/ants-terminal/config.json");
        if (cfg.open(QIODevice::WriteOnly))
            cfg.write("{\n    \"claude.update_before_session\": false\n}\n");
    }
    const QByteArray log = runCase(s, "");
    check(log == h.first + "run:|X=\n", "ANTS-7844-INV-3",
          "\"claude.update_before_session\": false must skip the update", log);
    QFile::remove(s.cfgDir + "/ants-terminal/config.json");
    EXPECT_EQ(0, expect_finish());
}

TEST(ClaudeUpdateWrapper, OneUpdatePerTenMinutesAcrossTabs) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp());
    checkOneUpdate(h.s);
    EXPECT_EQ(0, expect_finish());
}

// ANTS-7225-INV-11 — a session, and nothing else, loads the add-on, and only
// where it is installed. Installing copies the built-in files.
TEST(ClaudeUpdateWrapper, SessionLoadsTheAddOn) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp());
    Sandbox &s = h.s;
    const QString mod = s.tmp.path() + "/claude-mod";
    expect(ClaudeUpdateWrapper::installMod(mod), "ANTS-7225-INV-11", "installMod() into an empty folder failed");
    const QString source = QDir::cleanPath(QStringLiteral(SRC_DIR) + "/../packaging/claude-mod");
    int files = 0;
    for (QDirIterator it(source, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories); it.hasNext();) {
        const QString rel = it.next().mid(source.size());
        // Claude Code writes these where it loads an add-on from.
        if (rel == "/tsconfig.json" || rel.startsWith("/.claude-plugin/types/")) continue;
        ++files;
        expect(ants_test::slurpBytes(mod + rel) == ants_test::slurpBytes(source + rel), "ANTS-7225-INV-11",
               "not installed as it is in the source tree: " + rel.toStdString());
    }
    expect(files >= 7, "ANTS-7225-INV-11", "packaging/claude-mod was not found");
    const QByteArray hooks = QFile::encodeName(mod + "/hooks/hooks.json");
    struct utimbuf old{1000000000, 1000000000};
    ::utime(hooks.constData(), &old);
    expect(ClaudeUpdateWrapper::installMod(mod) &&
               QFileInfo(mod + "/hooks/hooks.json").lastModified().toSecsSinceEpoch() == 1000000000,
           "ANTS-7225-INV-11", "re-installing an identical add-on rewrote it");

    const QByteArray flag = "--plugin-dir " + QFile::encodeName(mod);
    QByteArray log = runCase(s, "");
    check(log.endsWith("update\nrun:" + flag + "|X=\n"), "ANTS-7225-INV-11", "a session must load the add-on", log);
    log = runCase(s, "'fix the mcp'");
    check(log.endsWith("run:" + flag + " fix the mcp|X=\n"), "ANTS-7225-INV-11", "a prompt must stay behind the flag", log);
    for (const char *args : {"mcp list", "-p hi", "--version"}) {
        log = runCase(s, args);
        check(!log.contains("--plugin-dir"), "ANTS-7225-INV-11", std::string("claude ") + args + " must not get the flag", log);
    }
    QFile::remove(mod + "/hooks/hooks.json");
    log = runCase(s, "");
    check(log.endsWith("update\nrun:|X=\n"), "ANTS-7225-INV-11", "with no add-on installed there must be no flag", log);
    EXPECT_EQ(0, expect_finish());
}

// INV-15 (ANTS-6838)
TEST(ClaudeUpdateWrapper, AChoiceForEveryProjectReachesEachSession) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp());
    Sandbox &s = h.s;
    const qint64 now = ::time(nullptr);
    const std::tuple<const char *, const char *, qint64, const char *, const char *> cases[] = {
        {"opus", "high", now + 600, "", "run:--model opus --effort high|X=\n"},
        {"opus", "", 0, "--chrome", "run:--model opus --chrome|X=\n"},
        {"", "low", 0, "'fix the bug'", "run:--effort low fix the bug|X=\n"},
        {"claude-opus-5-6[1m]", "", 0, "", "run:--model claude-opus-5-6[1m]|X=\n"},
        {"opus", "", 0, "--model haiku", "run:--model opus --model haiku|X=\n"},
        {"opus", "high", now - 5, "", "run:|X=\n"},
        {"opus x", "-high", 0, "", "run:|X=\n"},
        {"opus", "high", 0, "-p hi", "run:-p hi|X=\n"},
        {"opus", "high", 0, "mcp list", "run:mcp list|X=\n"},
    };
    for (const auto &[model, effort, until, args, expected] : cases) {
        // Ants writes the file, so the two cannot name its keys differently.
        Config().setClaudeOverride({.choice = {.model = model, .effort = effort}, .untilSecs = until});
        const QByteArray log = runCase(s, args);
        check(log.endsWith(QByteArray("\n") + expected), "ANTS-6838-INV-15",
              std::string("model '") + model + "', effort '" + effort + "', until " + std::to_string(until) +
                  ": claude " + args + " must run as: " + expected, log);
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(ClaudeUpdateWrapper, SessionIsNamedAfterItsProject) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp());
    checkSessionNames(h.s);
    EXPECT_EQ(0, expect_finish());
}

TEST(ClaudeUpdateWrapper, NoTerminalNoUpdate) {
    expect_reset();
    Harness h;
    ASSERT_TRUE(h.setUp());
    Sandbox &s = h.s;
    const QString &wrapper = h.wrapper;
    // INV-2 — no terminal, no update.
    QFile::remove(s.log);
    QProcess p;
    QProcessEnvironment pe = QProcessEnvironment::systemEnvironment();
    pe.insert("PATH", s.fakeBin + ":/usr/bin:/bin");
    p.setProcessEnvironment(pe);
    p.start(wrapper, {"--chrome"});
    p.waitForFinished(5000);
    const QByteArray log = ants_test::slurpBytes(s.log);
    check(log == "run:--chrome|X=\n", "ANTS-7844-INV-2",
          "without a terminal the wrapper must not update", log);
    EXPECT_EQ(0, expect_finish());
}
