// Feature-conformance test for spec.md —
//
// Two halves:
//   1. Runtime: ConfigWriteLock acquires once, blocks the second
//      acquire (verified via fork(2) — flock semantics distinguish
//      processes, not threads), and releases on destruction.
//   2. Source-grep: every save site (Config::save,
//      ClaudeAllowlistDialog::saveSettings, SettingsDialog hook
//      installers) constructs a ConfigWriteLock and checks acquired().
//
// No Qt event loop required — ConfigWriteLock is plain POSIX flock(2)
// wrapped in RAII.

#include "../../_support/expect.h"
#include "configbackup.h"

#include <cstdlib>
#include <string>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

#include <QString>
#include <QTemporaryDir>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef SRC_CONFIG_CPP_PATH
#  error "SRC_CONFIG_CPP_PATH compile definition required"
#endif
#ifndef SRC_CLAUDEALLOWLIST_CPP_PATH
#  error "SRC_CLAUDEALLOWLIST_CPP_PATH compile definition required"
#endif
#ifndef SRC_CLAUDESETUP_CPP_PATH
#  error "SRC_CLAUDESETUP_CPP_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {




// Fork a child that tries to acquire ConfigWriteLock on `path` and
// exits with code 0 if it acquired, 1 if it did not. The child uses
// a SHORT-DEADLINE wrapper because the production helper waits 5 s,
// which is too long for tests. We instead reach for a private
// fast-path: directly call flock(LOCK_EX | LOCK_NB) once and report.
//
// This isolates "can a sibling process acquire?" from "the helper's
// 5-second deadline" — both invariants matter, but the deadline is
// not the test we want to wait on.
int childTryLock(const QString &path) {
    pid_t pid = ::fork();
    if (pid == 0) {
        // Child.
        const std::string lockPath =
            (path + QStringLiteral(".lock")).toLocal8Bit().toStdString();
        // O_NOFOLLOW: refuse to open through a symlink (defence-in-depth;
        // the lock file lives in a private QTemporaryDir so no attacker can
        // pre-place one, but the flag costs nothing). NOT O_EXCL: the parent
        // ConfigWriteLock legitimately pre-creates this file and the child
        // must open the *existing* file to contend on the flock (ANTS-1380).
        int fd = ::open(lockPath.c_str(),
                        O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0) std::exit(2);
        int rc = ::flock(fd, LOCK_EX | LOCK_NB);
        std::exit(rc == 0 ? 0 : 1);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    if (!WIFEXITED(status)) return -1;
    return WEXITSTATUS(status);
}

void runtimeTests() {
    // Private 0700 dir with a random name, auto-removed at scope exit —
    // no predictable path in world-writable /tmp, so no symlink-attack
    // window on the lock file (ANTS-1380). Parallel ctest runs each get
    // their own dir, so the old pid/time uniqueness is no longer needed.
    QTemporaryDir tmp;
    expect(tmp.isValid(), "I-A/tempdir-created",
           tmp.errorString().toStdString());
    const QString path = tmp.path() + QStringLiteral("/ants-cwl.dat");

    {
        ConfigWriteLock A(path);
        expect(A.acquired(), "I-A/first-lock-acquires",
               path.toStdString());

        // I1: a sibling process MUST NOT be able to acquire while A holds.
        int childRc = childTryLock(path);
        expect(childRc == 1,
               "I1/sibling-process-blocked-while-locked",
               "expected child to fail to acquire (rc=1); got rc=" +
                   std::to_string(childRc));
    }

    // I2: after A destructs, a fresh sibling acquire must succeed.
    int childRc = childTryLock(path);
    expect(childRc == 0,
           "I2/sibling-acquires-after-release",
           "expected child to succeed (rc=0); got rc=" +
               std::to_string(childRc));

    // I2 (also): consecutive in-process locks both acquire.
    {
        ConfigWriteLock B(path);
        expect(B.acquired(), "I2/in-process-second-lock-acquires");
    }
    {
        ConfigWriteLock C(path);
        expect(C.acquired(), "I2/in-process-third-lock-acquires");
    }

    // Cleanup.
    ::unlink((path + QStringLiteral(".lock")).toLocal8Bit().constData());
}

void sourceGrepTests() {
    {
        const std::string src = ants_test::slurpFile(SRC_CONFIG_CPP_PATH);
        // save() passes a timeout after `path` (ANTS-5106), so match the
        // construction, not its closing bracket.
        expect(src.find("ConfigWriteLock writeLock(path") != std::string::npos,
               "I3/config-save-constructs-lock");
        // Lock construction must precede the actual write so the
        // lock covers the whole rename window. We anchor on the call to
        // the shared safe-write helper, which opens the temp file.
        const size_t lockIdx = src.find("ConfigWriteLock writeLock(path");
        const size_t writeIdx = src.find("writeFileAtomicOwnerOnly(path, tmpPath");
        expect(lockIdx != std::string::npos &&
                   writeIdx != std::string::npos &&
                   lockIdx < writeIdx,
               "I3/config-lock-before-write");
        expect(src.find("writeLock.acquired()") != std::string::npos,
               "I3/config-checks-acquired");
    }

    {
        const std::string src = ants_test::slurpFile(SRC_CLAUDEALLOWLIST_CPP_PATH);
        expect(src.find("ConfigWriteLock writeLock(m_settingsPath)") !=
                   std::string::npos,
               "I4/allowlist-saveSettings-constructs-lock");
        expect(src.find("writeLock.acquired()") != std::string::npos,
               "I4/allowlist-checks-acquired");
        // I7 (ANTS-5109) — the lock is held from before the read, so a
        // writer landing between the read and the write is not overwritten.
        const size_t lockIdx = src.find("ConfigWriteLock writeLock(m_settingsPath)");
        const size_t readIdx = src.find("const QByteArray raw = file.readAll();");
        expect(lockIdx != std::string::npos && readIdx != std::string::npos &&
                   lockIdx < readIdx,
               "I7/allowlist-lock-before-read");
    }

    {
        // ANTS-5558 — the hook installers live in ants::claude_setup and
        // write settings.json through one writer. ANTS-6296 — they take the
        // lock and read the file through one helper, lockAndReadSettings.
        const std::string src = ants_test::slurpFile(SRC_CLAUDESETUP_CPP_PATH);
        auto count = [&src](const std::string &needle) {
            size_t pos = 0;
            int n = 0;
            while ((pos = src.find(needle, pos)) != std::string::npos) {
                ++n;
                pos += needle.size();
            }
            return n;
        };
        // A function's body: from its definition to the first closing brace
        // at column 0. Empty when the definition is missing.
        auto body = [&src](const std::string &def) {
            const size_t at = src.find(def);
            if (at == std::string::npos) return std::string();
            const size_t end = src.find("\n}\n", at);
            return end == std::string::npos ? std::string() : src.substr(at, end - at);
        };
        const std::string helper = body("Outcome lockAndReadSettings(");
        const size_t lockAt = helper.find("lock.emplace(settingsPath)");
        const size_t checkAt = helper.find("if (!lock->acquired()) return settingsLockBusy(");
        const size_t readAt = helper.find("return readClaudeSettings(settingsPath, root);");
        expect(lockAt != std::string::npos, "I5/claudesetup-helper-constructs-lock");
        expect(count("writeClaudeSettings(settingsPath, root)") >= 2,
               "I5/claudesetup-both-installers-write-through-it",
               "got " + std::to_string(count("writeClaudeSettings(settingsPath, root)")));
        expect(checkAt != std::string::npos, "I5/claudesetup-checks-acquired");

        // I6 (ANTS-5109) — every installer's read happens under the lock.
        // The helper takes the lock, refuses when busy, then reads; the lock
        // lives in a std::optional the installer owns, so it is held through
        // the installer's write; and nothing else calls the reader.
        expect(lockAt != std::string::npos && checkAt != std::string::npos &&
                   readAt != std::string::npos && lockAt < checkAt && checkAt < readAt,
               "I6/claudesetup-helper-locks-before-read");
        expect(helper.find("std::optional<ConfigWriteLock> &lock") != std::string::npos,
               "I6/claudesetup-caller-owns-the-lock");
        expect(count("readClaudeSettings(") == 2,  // its definition + the helper
               "I6/claudesetup-only-the-helper-reads",
               "got " + std::to_string(count("readClaudeSettings(")));
        // Every installer: status-bar, git-context and (ANTS-6708) hook pack.
        for (const char *installer : {"Outcome installStatusHooks()",
                                      "Outcome installGitContextHook()",
                                      "Outcome installHookPack("}) {
            const std::string b = body(installer);
            const size_t held = b.find("std::optional<ConfigWriteLock> writeLock;");
            const size_t call =
                b.find("lockAndReadSettings(settingsPath, writeLock, root)");
            expect(held != std::string::npos && call != std::string::npos && held < call,
                   "I6/claudesetup-installers-lock-before-read", installer);
        }
        const size_t writerDef = src.find("Outcome writeClaudeSettings(const QString");
        const size_t writerEnd =
            writerDef == std::string::npos ? writerDef : src.find("\n}\n", writerDef);
        expect(writerDef != std::string::npos && writerEnd != std::string::npos &&
                   src.substr(writerDef, writerEnd - writerDef)
                           .find("ConfigWriteLock") == std::string::npos,
               "I6/claudesetup-writer-takes-no-lock");
    }
}

}  // namespace

static int runMain() {
    expect_reset();
    runtimeTests();
    sourceGrepTests();

    return expect_finish();
}

TEST(ConcurrentWriterLock, Main) {
    ASSERT_EQ(0, runMain());
}
