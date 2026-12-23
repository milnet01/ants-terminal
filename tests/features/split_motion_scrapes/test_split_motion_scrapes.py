#!/usr/bin/env python3
"""ANTS-6423 / ANTS-6424 / ANTS-6657 — see spec.md. Exits 77 when git is missing."""
import os
import shutil
import subprocess
import sys
import tempfile

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                    "..", "..", "..", "tools", "split-motion-check.py")

TERNARY_TEST = r'''
TEST(X, Window) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    const auto pos = ci.find("ANCHOR");
    const auto endPos = ci.find("END", pos);
    const std::string w = endPos == std::string::npos ? ci.substr(pos)
                                                      : ci.substr(pos, endPos - pos);
}
'''

OPEN_TEST = r'''
TEST(X, Open) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    const std::string w = ci.substr(ci.find("ANCHOR"));
}
'''

# The callable's window never closes: its bracket has no match before EOF.
UNCLOSED_TEST = r'''
TEST(X, Callable) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    cut(ci);
}

static std::string cut(const std::string &t) {
    return t.substr(0, t.find("END");
}
'''


# The commit's source edit flips the arm, and it edits the newly taken bound.
ARM_TEST = r'''
TEST(X, Arm) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    const auto a = ci.find("ONE");
    const auto b = ci.find("TWO");
    const std::string w = ci.substr(ci.find("FLAG") == std::string::npos ? a : b, 3);
}
'''

MULTILINE_TEST = r'''
TEST(X, Lines) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    const std::string w = ci.substr(ci.find("ANCHOR"),
                                    20);
}
'''


# A lambda that cuts windows in one block, and a same-named call in the next.
LAMBDA_TEST = r'''
TEST(X, Binds) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    auto cut = [](const std::string &t) { return t.substr(0, t.find("END")); };
}

TEST(X, Other) {
    const std::string ci = ants_test::slurpClaudeIntegration();
    cut(ci);
}
'''


def run_case(test_src: str, pre: str, post: str, extra_tests: int = 0,
             git_log: str | None = None,
             test_post: str | None = None) -> subprocess.CompletedProcess:
    repo = tempfile.mkdtemp(prefix="split-motion-")
    tool_env = dict(os.environ)
    if git_log:
        # A git that logs each start, ahead of the real one on PATH.
        shim = os.path.join(repo, ".shim")
        os.makedirs(shim)
        with open(os.path.join(shim, "git"), "w") as f:
            f.write('#!/bin/sh\necho "$1" >> "%s"\nexec "%s" "$@"\n'
                    % (git_log, shutil.which("git")))
        os.chmod(os.path.join(shim, "git"), 0o755)
        tool_env["PATH"] = shim + os.pathsep + os.environ.get("PATH", "")
    try:
        def git(*args):
            subprocess.run(["git", *args], cwd=repo, check=True, capture_output=True,
                           env={**os.environ, "GIT_CONFIG_GLOBAL": "/dev/null",
                                "GIT_CONFIG_NOSYSTEM": "1"})
        git("init", "-q")
        os.makedirs(os.path.join(repo, "src"))
        os.makedirs(os.path.join(repo, "tests"))
        for i in range(extra_tests):
            with open(os.path.join(repo, "tests", "other_%d_test.cpp" % i), "w") as f:
                f.write("TEST(Other, N%d) {}\n" % i)
        for text, test in ((pre, test_src), (post, test_post or test_src)):
            with open(os.path.join(repo, "tests", "a_test.cpp"), "w") as f:
                f.write(test)
            with open(os.path.join(repo, "src", "claudeintegration.cpp"), "w") as f:
                f.write(text)
            git("add", "-A")
            git("-c", "user.name=T", "-c", "user.email=t@example.invalid",
                "commit", "-q", "-m", "c")
        proc = subprocess.run([sys.executable, TOOL, "--scrapes", "--pre", "HEAD~1",
                               "--post", "HEAD", "--stem", "claudeintegration"],
                              cwd=repo, capture_output=True, text=True, env=tool_env)
        if proc.returncode not in (0, 1):
            print(proc.stdout, proc.stderr)
        return proc
    finally:
        shutil.rmtree(repo, ignore_errors=True)


def main() -> int:
    if shutil.which("git") is None:
        return 77
    failures = 0

    def expect(name, got, want):
        nonlocal failures
        if got != want:
            failures += 1
            print("FAIL %s: exit %d, expected %d" % (name, got, want))

    # INV-1: END is found at both revisions, so ci.substr(pos) is never taken;
    # only the text after END differs.
    expect("INV-1 untaken arm", run_case(TERNARY_TEST, "a ANCHOR b END tail one\n",
                                         "a ANCHOR b END tail two\n").returncode, 0)
    # INV-2: text appended after everything the open window's parent held.
    expect("INV-2 appended", run_case(OPEN_TEST, "a ANCHOR b\n", "a ANCHOR b\nmore\n").returncode, 0)
    # INV-3: the text the bounded arm reads changes.
    expect("INV-3 real change", run_case(TERNARY_TEST, "a ANCHOR b END\n",
                                         "a ANCHOR c END\n").returncode, 1)
    expect("INV-3 open window changed",
           run_case(OPEN_TEST, "a ANCHOR b\n", "a ANCHOR c\n").returncode, 1)
    # INV-4: an unclosed window in a callable is listed by its head, not as "".
    out = run_case(UNCLOSED_TEST, "a ANCHOR b END\n", "a ANCHOR c END\n").stdout
    if "`t.substr(`" not in out:
        failures += 1
        print("FAIL INV-4 unclosed window: no `t.substr(` site in:\n" + out)
    # INV-6: an edit to the arm only the child takes is an edit to the call.
    expect("INV-6 newly taken arm",
           run_case(ARM_TEST, "ONE TWO\n", "FLAG ONE TWO\n",
                    test_post=ARM_TEST.replace('find("TWO")', 'find("ONE")')).returncode, 0)
    # INV-7: lines inserted inside the call, none removed, are an edit to it.
    expect("INV-7 inserted line",
           run_case(MULTILINE_TEST, "a ANCHOR b\n", "a ANCHOR c\n",
                    test_post=MULTILINE_TEST.replace("                                    20",
                                                     "                                    // n\n"
                                                     "                                    20")
                    ).returncode, 0)
    # INV-8: a block's lambda is not a callable for the blocks after it.
    out = run_case(LAMBDA_TEST, "a ANCHOR b END\n", "a ANCHOR c END\n").stdout
    if "unevaluated: 0" not in out:
        failures += 1
        print("FAIL INV-8 lambda leaked into a later block:\n" + out)
    # INV-5: the git processes started do not grow with the test files read.
    starts = []
    for extra in (1, 21):
        log = tempfile.mktemp(prefix="split-motion-git-")
        run_case(OPEN_TEST, "a ANCHOR b\n", "a ANCHOR c\n", extra_tests=extra, git_log=log)
        with open(log) as f:
            starts.append(len(f.read().splitlines()))
        os.remove(log)
    if starts[0] != starts[1]:
        failures += 1
        print("FAIL INV-5 git starts: %d with 2 test files, %d with 22" % tuple(starts))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
