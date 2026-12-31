// ANTS-1217 — bundle main for GUI-flavoured GoogleTest bundles.
// Used by test_vt, test_chrome, test_claude, test_audit, test_dialogs,
// test_lua. Sets QT_QPA_PLATFORM=offscreen *before* QApplication construction
// (after-construction is too late). app.exec() is intentionally not called —
// Ants tests are pure invariant checks; tests that need event-loop dispatch
// call processEvents() or use QSignalSpy from inside their TEST block.
#include <gtest/gtest.h>
#include <QApplication>
#include <QTemporaryDir>

#include <cstdio>

#include "_support/git_env_guard.h"
#include "_support/temp_folder.h"

int main(int argc, char *argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    // ANTS-3841 — a git environment inherited from the caller redirects every
    // git-fixture test onto the developer's real repository. Scrub it before
    // any test runs; see tests/_support/git_env_guard.h for the measurement.
    ants_test::scrubInheritedGitEnv();
    ants_test::avoidSharedTmp();

    // ANTS-5573 — the tab's ANTS_OSC133_KEY turns the OSC 133 HMAC verifier
    // on; see tests/bundle_main_core.cpp.
    qunsetenv("ANTS_OSC133_KEY");

    // ANTS-3856 — see tests/bundle_main_core.cpp for the whole reasoning: a
    // per-process XDG_DATA_HOME, so a test that omits its store path opens a
    // throwaway roadmap store instead of the user's live one.
    QTemporaryDir dataHome;
    if (!dataHome.isValid()) {
        std::fprintf(stderr, "cannot create the XDG_DATA_HOME sandbox: %s\n",
                     qUtf8Printable(dataHome.errorString()));
        return 1;  // fail closed — unsandboxed, a test can write real data.
    }
    qputenv("XDG_DATA_HOME", dataHome.path().toLocal8Bit());

    // ANTS-4898 — and XDG_CONFIG_HOME, which ANTS-3856 did not cover; see
    // tests/bundle_main_core.cpp for the measurement. Config::load() reads the
    // user's real config.json on construction, and on 2026-09-06 one live
    // setting sent twelve tests' writes into the user's real feedback corpus.
    QTemporaryDir configHome;
    if (!configHome.isValid()) {
        std::fprintf(stderr, "cannot create the XDG_CONFIG_HOME sandbox: %s\n",
                     qUtf8Printable(configHome.errorString()));
        return 1;  // fail closed — unsandboxed, a test can write real files.
    }
    qputenv("XDG_CONFIG_HOME", configHome.path().toLocal8Bit());

    QApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    const int rc = RUN_ALL_TESTS();
    // Run the deleteLater() calls a test left pending, as app.exec() would on
    // its way out. Offscreen Qt has no Selection clipboard, so each Selection
    // write hands its QMimeData to deleteLater(); without this flush ASan
    // reports it as leaked (TripleClickSelectsTheLine, CI 2026-12-12).
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    return rc;
}
