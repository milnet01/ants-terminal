// The shell receives the terminal's whole environment — see spec.md.
// ANTS-5075. Behavioural: starts a real child and reads what it printed.

#include "debuglog.h"
#include "ptyhandler.h"

#include "../../_support/expect.h"
#include "../../_support/xdg_guard.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>

#include <optional>
#include <string>
#include <sys/stat.h>

ANTS_TEST_SCOPE();

namespace {

// More than the fixed table Pty::start used to copy the environment into.
constexpr int kPadEntries = 700;

int runMain() {
    expect_reset();

    QTemporaryDir dir;
    if (!dir.isValid()) {
        expect(false, "ANTS-5075-setup", "could not create QTemporaryDir");
        return expect_finish();
    }
    const QString script = dir.path() + "/print_env.sh";
    {
        QFile f(script);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            expect(false, "ANTS-5075-setup", "could not write print_env.sh");
            return expect_finish();
        }
        f.write("#!/bin/sh\n"
                "printf 'I=%s/%s/%s/%s/%s;\\n' \"$CLAUDE_CODE_SESSION_ID\" "
                "\"$CLAUDE_PID\" \"$CLAUDE_CODE_MESSAGING_SOCKET\" "
                "\"$CLAUDE_CODE_EXECPATH\" \"$AI_AGENT\"\n"
                "printf 'S=%s T=%s P=%s C=%s K=%s U=%s\\n' "
                "\"$ANTS_PTYENV_SENTINEL\" \"$TERM\" \"$TERM_PROGRAM\" "
                "\"$CLAUDECODE\" \"$CLAUDE_CODE_CHILD_SESSION\" "
                "\"$CLAUDE_CODE_ANTS_TEST_KEEP\"\n"
                "exit 0\n");
    }
    ::chmod(script.toLocal8Bit().constData(), 0755);

    // setenv appends a new name at the end of environ, so the sentinel lands
    // after every pad entry.
    std::optional<ants_test::XdgGuard> env(std::in_place);
    for (int i = 0; i < kPadEntries; ++i)
        env->setEnv((QByteArray("ANTS_PTYENV_PAD_") + QByteArray::number(i))
                        .constData(), "x");
    env->setEnv("ANTS_PTYENV_SENTINEL", "reached");
    // ANTS-4541 — a dead session's identity, plus one CLAUDE_CODE_ setting
    // that is not identity. This suite may itself run inside a Claude session,
    // so the guard restores the prior values rather than unsetting them.
    env->setEnv("CLAUDECODE", "1");
    env->setEnv("CLAUDE_CODE_CHILD_SESSION", "1");
    for (const char *key : {"CLAUDE_CODE_SESSION_ID", "CLAUDE_PID",
                            "CLAUDE_CODE_MESSAGING_SOCKET",
                            "CLAUDE_CODE_EXECPATH", "AI_AGENT"})
        env->setEnv(key, "stale");
    env->setEnv("CLAUDE_CODE_ANTS_TEST_KEEP", "kept");

    QByteArray output;
    bool finished = false;
    {
        Pty pty;
        QObject::connect(&pty, &Pty::dataReceived,
                         [&](const QByteArray &d) { output += d; });
        QObject::connect(&pty, &Pty::finished, [&](int) { finished = true; });
        const bool started = pty.start(script);

        // The child's environment is fixed at fork, so the test process can
        // restore its own now.
        env.reset();

        if (!started) {
            expect(false, "ANTS-5075-setup", "Pty::start(print_env.sh) failed");
            return expect_finish();
        }
        QElapsedTimer clock;
        clock.start();
        while (!finished && clock.elapsed() < 3000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }

    const std::string out = output.toStdString();
    expect(output.contains("S=reached"), "ANTS-5075-INV-1",
           "the sentinel set after " + std::to_string(kPadEntries) +
           " other entries did not reach the child; it printed: " + out);
    expect(output.contains("T=xterm-256color") &&
               output.contains("P=AntsTerminal"),
           "ANTS-5075-INV-2",
           "the TERM / TERM_PROGRAM overrides were not applied; child printed: " +
               out);
    expect(output.contains("C= K= U=kept"), "ANTS-4541-INV-3",
           "the child must not inherit a Claude session's identity, and must "
           "still receive other CLAUDE_CODE_ settings; child printed: " + out);
    expect(output.contains("I=////;"), "ANTS-4541-INV-3",
           "session id, pid, messaging socket, exec path or agent marker "
           "reached the child; child printed: " + out);
    return expect_finish();
}

}  // namespace

TEST(PtyChildEnv, Main) {
    ASSERT_EQ(0, runMain());
}

// INV-5 — start() says so when the shell cannot be run.
TEST(PtyChildEnv, AShellThatCannotRunDoesNotStart) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QFile plain(dir.filePath(QStringLiteral("bash")));
    ASSERT_TRUE(plain.open(QIODevice::WriteOnly));
    plain.close();
    for (const QString &shell : {dir.filePath(QStringLiteral("missing/bash")), plain.fileName(),
                                 dir.path(), QStringLiteral("ants-no-such-shell")}) {
        Pty pty;
        EXPECT_FALSE(pty.start(shell)) << shell.toStdString();
    }
}

// INV-6 — what is typed never reaches the debug log.
TEST(PtyChildEnv, TheDebugLogHasNoTypedKeys) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ants_test::XdgGuard env;
    env.setEnv("XDG_DATA_HOME", dir.path().toLocal8Bit());
    const quint32 before = DebugLog::active();
    DebugLog::clear();   // closes a log an earlier test opened elsewhere
    DebugLog::setActive(DebugLog::Pty);
    {
        Pty pty;
        ASSERT_TRUE(pty.start(QStringLiteral("cat")));
        for (const char *key : {"Zq", "Xj", "Zq"}) pty.write(key);
    }
    const QString path = DebugLog::logFilePath();
    DebugLog::setActive(before);
    QFile log(path);
    ASSERT_TRUE(log.open(QIODevice::ReadOnly)) << path.toStdString();
    const QByteArray text = log.readAll();
    DebugLog::clear();
    EXPECT_TRUE(text.contains("write 2 bytes")) << "setup: nothing was logged";
    EXPECT_FALSE(text.contains("Zq")) << text.toStdString();
    EXPECT_FALSE(text.contains("Xj")) << text.toStdString();
}

// INV-4 (ANTS-7256) — a shell configured by name alone is looked up on PATH,
// as a shell resolves a command; execle takes the name as a path and fails.
TEST(PtyChildEnv, BareShellNameIsFoundOnPath) {
    int exitCode = -1;
    bool finished = false;
    Pty pty;
    QObject::connect(&pty, &Pty::finished, [&](int code) {
        exitCode = code;
        finished = true;
    });
    ASSERT_TRUE(pty.start(QStringLiteral("true")));
    QElapsedTimer clock;
    clock.start();
    while (!finished && clock.elapsed() < 3000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    ASSERT_TRUE(finished) << "the child did not finish";
    EXPECT_EQ(exitCode, 0) << "exit 127 means the exec of the bare name failed";
}
