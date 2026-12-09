// ANTS-7890 — an --e2e instance stops when its launcher dies. INV-1 forks a
// stand-in launcher and instance, kills the launcher with SIGKILL and reaps the
// orphaned instance as this process's child (PR_SET_CHILD_SUBREAPER). INV-2 is
// a scrape of main.cpp. See spec.md.

#include "../../_support/srcgrep.h"
#include "diewithparent.h"

#include <gtest/gtest.h>

#include <chrono>
#include <csignal>
#include <string>
#include <thread>

#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef SRC_MAIN_CPP_PATH
#error "SRC_MAIN_CPP_PATH compile definition required"
#endif

TEST(E2eParentDeath, Inv1InstanceStopsWhenItsLauncherIsKilled) {
    ASSERT_EQ(0, ::prctl(PR_SET_CHILD_SUBREAPER, 1));
    int ready[2];
    ASSERT_EQ(0, ::pipe(ready));
    const pid_t launcher = ::fork();
    ASSERT_GE(launcher, 0);
    if (launcher == 0) {
        const pid_t instance = ::fork();
        if (instance == 0) {
            if (!ants::dieWithParent()) ::_exit(3);
            const pid_t me = ::getpid();
            (void)!::write(ready[1], &me, sizeof me);
            ::pause();
            ::_exit(0);
        }
        ::pause();
        ::_exit(0);
    }
    pid_t instance = 0;
    ASSERT_EQ(ssize_t(sizeof instance), ::read(ready[0], &instance, sizeof instance));
    ::close(ready[0]);
    ::close(ready[1]);

    ::kill(launcher, SIGKILL);
    ::waitpid(launcher, nullptr, 0);

    int status = 0;
    pid_t reaped = 0;
    for (int i = 0; i < 200 && reaped == 0; ++i) {
        reaped = ::waitpid(instance, &status, WNOHANG);
        if (reaped == 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (reaped == 0) {   // still running: stop it so the test leaks nothing
        ::kill(instance, SIGKILL);
        ::waitpid(instance, nullptr, 0);
    }
    ::prctl(PR_SET_CHILD_SUBREAPER, 0);
    ASSERT_EQ(instance, reaped) << "the instance outlived its killed launcher";
    ASSERT_TRUE(WIFSIGNALED(status));
    EXPECT_EQ(SIGTERM, WTERMSIG(status));
}

TEST(E2eParentDeath, Inv2OnlyE2eModeAsks) {
    const std::string main = ants_test::slurpFile(SRC_MAIN_CPP_PATH);
    ASSERT_FALSE(main.empty());
    EXPECT_NE(std::string::npos, main.find("e2eMode && !ants::dieWithParent()"))
        << "main.cpp does not ask for SIGTERM on its launcher's death under --e2e";
}
