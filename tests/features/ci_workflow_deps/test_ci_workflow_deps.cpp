// ANTS-4391 / ANTS-4717 — every environment that runs the test suite must
// declare each external tool the suite shells out to with no skip path. See
// spec.md for why this is a static check rather than a better test run:
// locally the tool is always present, so no local execution can catch its
// absence on a runner or in a build VM.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"

#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include "../../_support/testfiles.h"

#ifndef SRC_CI_WORKFLOW_PATH
#error "SRC_CI_WORKFLOW_PATH compile definition required"
#endif
#ifndef SRC_ANTS_TERMINAL_SPEC_PATH
#error "SRC_ANTS_TERMINAL_SPEC_PATH compile definition required"
#endif
#ifndef SRC_ARCH_PKGBUILD_PATH
#error "SRC_ARCH_PKGBUILD_PATH compile definition required"
#endif
#ifndef SRC_DEBIAN_CONTROL_PATH
#error "SRC_DEBIAN_CONTROL_PATH compile definition required"
#endif
#ifndef CMAKELISTS_PATH
#error "CMAKELISTS_PATH compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

// A declaration, not a mention. All four carriers comment with `#`, and the
// RPM spec discusses ripgrep at length in prose — so a substring match over
// the raw bytes would pass on the comment block alone, with the
// BuildRequires line deleted. Whole-line comments only; a trailing comment
// after code is not a shape any of these files uses.
std::string codeLines(const std::string &text) {
    std::istringstream in(text);
    std::string line;
    std::string out;
    while (std::getline(in, line)) {
        const size_t first = line.find_first_not_of(" \t");
        if (first != std::string::npos && line[first] == '#') {
            continue;
        }
        out += line;
        out += '\n';
    }
    return out;
}

// One debian/control field: its line and the indented lines after it.
std::string debianField(const std::string &code, const std::string &name) {
    const size_t start = code.find("\n" + name + ":");
    if (start == std::string::npos) return {};
    size_t end = code.find('\n', start + 1);
    while (end != std::string::npos && end + 1 < code.size() && code[end + 1] == ' ')
        end = code.find('\n', end + 1);
    return code.substr(start, end - start);
}

}  // namespace

// INV-1 — a tool the suite invokes with no skip path is declared by every
// environment that runs the suite.
TEST(CiWorkflowDeps, RequiredToolsAreDeclared) {
    // {label, path}. Flatpak is absent on purpose: it builds with
    // -DANTS_TESTS=OFF and runs no ctest, so it needs no test-only tool.
    const std::vector<std::vector<std::string>> environments = {
        {"the CI workflow", SRC_CI_WORKFLOW_PATH},
        {"the openSUSE/Fedora RPM spec (%check)", SRC_ANTS_TERMINAL_SPEC_PATH},
        {"the Arch PKGBUILD (check())", SRC_ARCH_PKGBUILD_PATH},
        {"the Debian control (dh_auto_test)", SRC_DEBIAN_CONTROL_PATH},
    };

    // {package, the binary it provides, why it has no skip path}. The name is
    // matched as a substring, so openSUSE's nodejs-default counts as nodejs; a
    // tool whose name diverges more needs a per-environment spelling.
    const std::vector<std::vector<std::string>> required = {
        {"ripgrep", "rg",
         "cited_by / workspace_search / co_change_family start it through "
         "rcRunRg() and their tests assert on real results, so an absent rg "
         "is a FAILED test (rg_failed), not a skipped one"},
        {"nodejs", "node",
         "secret_masking runs the Claude Code add-on under it and fails "
         "without it (ANTS-7225)"},
    };

    for (const auto &env : environments) {
        const std::string body = ants_test::slurpFile(env[1]);
        ASSERT_FALSE(body.empty()) << env[1] << " must be readable";
        const std::string code = codeLines(body);

        for (const auto &row : required) {
            EXPECT_TRUE(ants_test::contains(code, row[0]))
                << env[0] << " does not declare `" << row[0] << "` (provides `"
                << row[1] << "`). " << row[2]
                << ". This omission held main red on 2026-08-14 (ANTS-4391) "
                   "and broke the OBS build on 2026-08-26 (ANTS-4717), both "
                   "while the suite was green locally, because the dev host "
                   "has it.";
        }
    }
}

// INV-2 — the distro recipes that may build with no network declare GTest and
// git, and the Debian package depends on Qt's SQLite driver.
TEST(CiWorkflowDeps, RecipesDeclareGtestGitAndSqliteDriver) {
    const std::string deb = codeLines(ants_test::slurpFile(SRC_DEBIAN_CONTROL_PATH));
    const std::string build = debianField(deb, "Build-Depends");
    for (const char *dep : {" libgtest-dev (>= 1.13),", " git,", " libqt6sql6-sqlite"})
        EXPECT_TRUE(ants_test::contains(build, dep)) << "debian Build-Depends lacks" << dep;
    EXPECT_TRUE(ants_test::contains(debianField(deb, "Depends"), " libqt6sql6-sqlite"))
        << "debian Depends lacks libqt6sql6-sqlite; a no-recommends install has "
           "no SQLite driver";

    const std::string arch = codeLines(ants_test::slurpFile(SRC_ARCH_PKGBUILD_PATH));
    const size_t open = arch.find("makedepends=(");
    ASSERT_NE(open, std::string::npos);
    const std::string make = arch.substr(open, arch.find("\n)", open) - open);
    for (const char *dep : {"'gtest>=1.13'", "'git'"})
        EXPECT_TRUE(ants_test::contains(make, dep)) << "PKGBUILD makedepends lacks " << dep;
}

// INV-3 — every Qt component the top-level find_package requires is a
// BuildRequires of the RPM spec. debian/control is left out: its
// qt6-base-dev holds every module, so it names none of them.
TEST(CiWorkflowDeps, RequiredQtComponentsAreBuildRequired) {
    const std::string cmake = codeLines(ants_test::slurpFile(CMAKELISTS_PATH));
    const std::string spec = codeLines(ants_test::slurpFile(SRC_ANTS_TERMINAL_SPEC_PATH));
    ASSERT_FALSE(spec.empty());
    const std::string head = "\nfind_package(Qt6 6.2 REQUIRED COMPONENTS ";
    const size_t at = cmake.find(head);
    ASSERT_NE(at, std::string::npos) << "CMakeLists.txt: no top-level Qt6 find_package";
    const size_t from = at + head.size();
    const size_t close = cmake.find(')', from);
    ASSERT_NE(close, std::string::npos);

    std::istringstream components(cmake.substr(from, close - from));
    std::string name;
    int seen = 0;
    while (components >> name) {
        ++seen;
        EXPECT_TRUE(ants_test::contains(spec, "cmake(Qt6" + name + ")"))
            << "the RPM spec has no BuildRequires: cmake(Qt6" << name << "), which "
               "CMakeLists.txt requires; openSUSE, Fedora and Mageia split Qt, "
               "so their configure fails";
    }
    EXPECT_GE(seen, 8) << "the component list was not read whole";
}

// The REQUIRED set is only honest if `rg` really is invoked with no skip
// path. If the production code stops shelling out to it, this test is
// pinning a dependency the project no longer has — so tie the assertion to
// the source rather than to a comment that can rot.
TEST(CiWorkflowDeps, RipgrepIsStillInvokedByTheSource) {
    const std::string rc = ants_test::slurpRemoteControl();
    ASSERT_FALSE(rc.empty());
    EXPECT_TRUE(ants_test::contains(rc, "QStringLiteral(\"rg\")"))
        << "no RemoteControl TU starts `rg` any more — if that is deliberate, "
           "drop ripgrep from this test's REQUIRED set as well, rather than "
           "leaving every packaging carrier installing a package nothing needs";
}
