// PTY closefrom — source-grep regression test.
// See spec.md. Fails non-zero if the post-fork close-inherited-FDs
// path reverts to the hard-coded fd<1024 loop, drops close_range(2),
// or skips the RLIMIT_NOFILE-bounded fallback.

#include <cstdio>
#include <regex>
#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef SRC_PTYHANDLER_CPP_PATH
#  error "SRC_PTYHANDLER_CPP_PATH compile definition required"
#endif


// The body of the first block opened by `opener` (a regex ending in `{`).
// Returns empty string if not found. A plain brace counter is enough here:
// the blocks it reads hold no braces inside strings or comments.
static std::string extractBlock(const std::string &src, const char *opener) {
    std::regex marker(opener);
    std::smatch m;
    if (!std::regex_search(src, m, marker)) return {};
    size_t start = m.position(0) + m.length(0);
    int depth = 1;
    size_t i = start;
    while (i < src.size() && depth > 0) {
        char c = src[i];
        if (c == '{') ++depth;
        else if (c == '}') --depth;
        ++i;
    }
    if (depth != 0) return {};
    return src.substr(start, i - start - 1);
}

static int runMain() {
    const std::string src = ants_test::slurpFile(SRC_PTYHANDLER_CPP_PATH);
    // ANTS-7090 — the post-fork child branch calls closeInheritedFds();
    // the invariants below read that function's body.
    // Comments stripped: a token only a comment names must not count.
    const std::string code = ants_test::stripComments(src);
    const std::string childBranch =
        extractBlock(code, R"(if\s*\(\s*m_childPid\s*==\s*0\s*\)\s*\{)");
    const std::string closeBody =
        extractBlock(code, R"(void\s+closeInheritedFds\s*\(\s*\)\s*\{)");
    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    if (childBranch.empty() || closeBody.empty()) {
        fail("precondition: could not locate the `if (m_childPid == 0) { ... }` "
             "block or the `void closeInheritedFds() { ... }` body in "
             "src/ptyhandler.cpp — refactor likely renamed one and this test "
             "needs updating.");
        std::fprintf(stderr,
            "\n%d invariant(s) failed — see "
            "tests/features/pty_closefrom/spec.md for context\n",
            failures);
        return 1;
    }

    // INV-1 — the child branch runs the FD close before it execs.
    if (!std::regex_search(childBranch,
                           std::regex(R"(\bcloseInheritedFds\s*\(\s*\))"))) {
        fail("INV-1: the post-fork child branch does not call "
             "closeInheritedFds(), so the child execs with every inherited "
             "FD open.");
    }

    // INV-1 — close_range syscall is invoked at the close-inherited-FDs
    // site; the #ifdef alone does not count.
    if (!std::regex_search(closeBody,
                           std::regex(R"(\bsyscall\s*\(\s*SYS_close_range\b)"))) {
        fail("INV-1: SYS_close_range not called inside "
             "closeInheritedFds(). Without close_range(2) the only path is the "
             "fallback loop, defeating the speed/correctness gain.");
    }

    // INV-2 — the hard-coded fd<1024 loop is gone. The exact pattern of
    // the pre-fix code is: for (int fd = 3; fd < 1024; ++fd).
    std::regex hardcodedLoop(
        R"(for\s*\(\s*int\s+fd\s*=\s*3\s*;\s*fd\s*<\s*1024\s*;)");
    if (std::regex_search(src, hardcodedLoop)) {
        fail("INV-2: hard-coded `for (int fd = 3; fd < 1024; ...)` loop is "
             "back in src/ptyhandler.cpp. This silently leaks FDs above "
             "1023 on systemd / container default RLIMIT_NOFILE profiles.");
    }

    // INV-3 — fallback consults RLIMIT_NOFILE. Either the symbol or
    // `getrlimit` must appear inside closeInheritedFds().
    if (closeBody.find("RLIMIT_NOFILE") == std::string::npos &&
        closeBody.find("getrlimit") == std::string::npos) {
        fail("INV-3: RLIMIT_NOFILE / getrlimit not referenced inside "
             "closeInheritedFds(). Fallback must be bounded by the "
             "runtime soft cap, not a compile-time constant.");
    }

    // INV-4 — required headers included. <sys/resource.h> for getrlimit,
    // <sys/syscall.h> for SYS_close_range. Tolerant of whitespace.
    std::regex resourceInclude(R"(#include\s*<sys/resource\.h>)");
    if (!std::regex_search(src, resourceInclude)) {
        fail("INV-4: #include <sys/resource.h> not found — getrlimit / "
             "RLIMIT_NOFILE may not be declared.");
    }
    std::regex syscallInclude(R"(#include\s*<sys/syscall\.h>)");
    if (!std::regex_search(src, syscallInclude)) {
        fail("INV-4: #include <sys/syscall.h> not found — SYS_close_range "
             "may not be declared.");
    }

    // INV-5 — fallback bound is capped to a sane maximum. Look for any
    // of the common spellings of 65536 within closeInheritedFds().
    // The cap has to bound the value read from rlim_cur.
    const bool capped = std::regex_search(closeBody, std::regex(
        R"(rlim_cur;[\s\S]{0,300}?>\s*(?:65536|0x10000|1\s*<<\s*16)\s*\))"));
    if (!capped) {
        fail("INV-5: no numeric cap (65536 / 0x10000 / 1<<16) found inside "
             "closeInheritedFds(). An unbounded RLIMIT_NOFILE-sized "
             "loop on hardened-server profiles (rlim_cur ~ 1M) issues a "
             "million close() syscalls per shell spawn.");
    }

    if (failures > 0) {
        std::fprintf(stderr,
            "\n%d invariant(s) failed — see "
            "tests/features/pty_closefrom/spec.md for context\n",
            failures);
        return 1;
    }
    std::printf("OK: PTY child closes inherited FDs via close_range "
                "with RLIMIT_NOFILE-bounded fallback\n");
    return 0;
}

TEST(PtyClosefrom, Main) {
    ASSERT_EQ(0, runMain());
}
