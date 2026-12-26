// Feature-conformance test for spec.md — asserts
//   (A/B/C) rule normalisation + generalisation + subsumption
//           (every splitter, safety denylist, segment-aware subsumption).
//   (D)     hook-path button retraction: the production site must
//           connect toolFinished + sessionStopped, not only
//           claudePermissionCleared. Source-grep assertion.
//   (E)     openClaudeAllowlistDialog must call show+raise+activate so
//           the dialog becomes the active window on a frameless parent.
//           API-level + source-grep pair, same pattern as
//           tests/features/review_changes_click.
//
// Links against src/claudeallowlist.cpp for the rule-logic tests. The
// §D/§E assertions grep the MainWindow sources directly — no MainWindow
// instantiation required.
//
// Runs under QT_QPA_PLATFORM=offscreen; QApplication::activeWindow is
// reliable under offscreen (tracks the most-recently-activated
// top-level QWidget regardless of real WM).
//
// Exit 0 = all assertions hold. Non-zero = regression.

#include "claudeallowlist.h"
#include "configbackup.h"
#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>
#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QPushButton>
#include <QRegularExpression>
#include <QString>
#include <QTemporaryDir>

#include <cstdio>

namespace {

struct NormCase {
    const char *label;
    const char *input;
    const char *expected;
};

// `normalizeRule` contract. Each raw input → canonical form.
const NormCase kNormalize[] = {
    {"colon-to-space",       "Bash(git:*)",                "Bash(git *)"},
    {"colon-space-to-space", "Bash(git: *)",               "Bash(git *)"},
    {"bare-single-word",     "Bash(git)",                  "Bash(git *)"},
    {"bare-make-kept",       "Bash(make)",                 "Bash(make)"},
    {"bare-env-kept",        "Bash(env)",                  "Bash(env)"},
    // ANTS-7249 — a dangerous command stays bare: `rm *` deletes anything.
    {"bare-rm-kept",         "Bash(rm)",                   "Bash(rm)"},
    {"bare-sudo-kept",       "Bash(sudo)",                 "Bash(sudo)"},
    {"sudo-to-askpass",      "Bash(sudo ls -la)",
     "Bash(SUDO_ASKPASS=/usr/libexec/ssh/ksshaskpass sudo -A ls -la)"},
    {"edit-add-slashslash",  "Edit(/etc/hosts)",           "Edit(//etc/hosts)"},
    {"bare-xargs-kept",      "Bash(xargs)",                "Bash(xargs)"},
    {"webfetch-add-domain",  "WebFetch(example.com)",      "WebFetch(domain:example.com)"},
    {"read-add-slashslash",  "Read(/etc/passwd)",          "Read(//etc/passwd)"},
    {"write-add-slashslash", "Write(/tmp/x)",              "Write(//tmp/x)"},
};

struct GenCase {
    const char *label;
    const char *input;      // already normalized
    const char *expected;   // "" = return empty (no generalisation)
};

// `generalizeRule` contract — the splitter coverage is the headline.
const GenCase kGeneralize[] = {
    // Simple single-command cases.
    {"simple-git",           "Bash(git status --short)",           "Bash(git *)"},
    {"simple-gh",            "Bash(gh pr create --title x)",       "Bash(gh *)"},
    {"already-wildcarded",   "Bash(git *)",                        ""},
    {"already-double-wild",  "Bash(find **)",                      ""},

    // Safety denylist.
    {"rm-denylist",          "Bash(rm -rf /tmp/foo)",              ""},
    {"bare-sudo-denylist",   "Bash(sudo apt install foo)",         ""},
    {"SUDO_OTHER-denylist",  "Bash(SUDO_OTHER=x do-thing arg)",    ""},
    // ANTS-7249 — a wrapper that runs its arguments as a command: `env *`
    // or `nohup *` would allow any command at all.
    {"env-led-denylist",     "Bash(env FOO=1 make)",               ""},
    {"nohup-denylist",       "Bash(nohup ./server --port 1)",      ""},
    {"xargs-in-pipe",        "Bash(ls | xargs echo)",              ""},

    // SUDO_ASKPASS — specific form.
    {"sudo-askpass-specific",
     "Bash(SUDO_ASKPASS=/usr/libexec/ssh/ksshaskpass sudo -A zypper install foo)",
     "Bash(SUDO_ASKPASS=/usr/libexec/ssh/ksshaskpass sudo -A zypper *)"},
    // ANTS-6435 — under sudo -A, rm, a shell or an interpreter stays specific:
    // `sudo -A rm *` would be root rm with any arguments.
    {"sudo-askpass-rm",
     "Bash(SUDO_ASKPASS=/usr/libexec/ssh/ksshaskpass sudo -A rm -rf /var/x)",  ""},
    {"sudo-askpass-abs-rm",
     "Bash(SUDO_ASKPASS=/usr/libexec/ssh/ksshaskpass sudo -A /usr/bin/rm -f x)", ""},
    {"sudo-askpass-bash",
     "Bash(SUDO_ASKPASS=/usr/libexec/ssh/ksshaskpass sudo -A bash -c x)",       ""},
    {"sudo-askpass-python",
     "Bash(SUDO_ASKPASS=/usr/libexec/ssh/ksshaskpass sudo -A python3 -c x)",    ""},
    {"sudo-askpass-env",
     "Bash(SUDO_ASKPASS=/usr/libexec/ssh/ksshaskpass sudo -A env rm -rf x)",    ""},

    // `&&` chains — preserve structure, wildcard each side.
    {"cd-and-cmd",           "Bash(cd /mnt/Storage && cmake --build build)",
                             "Bash(cd * && cmake *)"},
    {"make-and-echo",        "Bash(make && echo done)",
                             "Bash(make && echo *)"},
    {"triple-and",           "Bash(a && b && c x y)",
                             "Bash(a && b && c *)"},

    // `;` chains.
    {"semicolon-pair",       "Bash(git pull; make)",
                             "Bash(git * ; make)"},

    // `|` pipes.
    {"pipe-pair",            "Bash(cat file.txt | grep foo)",
                             "Bash(cat * | grep *)"},

    // `||` chains.
    {"or-pair",              "Bash(make || echo failed)",
                             "Bash(make || echo *)"},

    // rm on either side of a compound → denylist triggers.
    {"compound-with-rm-lhs", "Bash(rm -rf x && make)",             ""},
    {"compound-with-rm-rhs", "Bash(make && rm -rf x)",             ""},
};

// ----------------------------------------------------------------------------

int checkNormalize() {
    int failures = 0;
    for (const auto &c : kNormalize) {
        const QString got = ClaudeAllowlistDialog::normalizeRule(c.input);
        const bool ok = (got == QString::fromUtf8(c.expected));
        if (!ok) {
            std::fprintf(stderr,
                         "[norm/%-24s] input='%s' got='%s' want='%s'  FAIL\n",
                         c.label, c.input, qUtf8Printable(got), c.expected);
        }
        if (!ok) ++failures;
    }

    // Idempotency: normalize(normalize(x)) == normalize(x) for every case.
    for (const auto &c : kNormalize) {
        const QString once  = ClaudeAllowlistDialog::normalizeRule(c.input);
        const QString twice = ClaudeAllowlistDialog::normalizeRule(once);
        if (once != twice) {
            std::fprintf(stderr,
                "[norm/idempotent:%s] once='%s' twice='%s'  FAIL\n",
                c.label, qUtf8Printable(once), qUtf8Printable(twice));
            ++failures;
        }
    }
    return failures;
}

int checkGeneralize() {
    int failures = 0;
    for (const auto &c : kGeneralize) {
        const QString got = ClaudeAllowlistDialog::generalizeRule(c.input);
        const bool ok = (got == QString::fromUtf8(c.expected));
        if (!ok) {
            std::fprintf(stderr,
                         "[gen/ %-24s] input='%s' got='%s' want='%s'  FAIL\n",
                         c.label, c.input, qUtf8Printable(got), c.expected);
        }
        if (!ok) ++failures;
    }
    return failures;
}

struct SubCase {
    const char *label;
    const char *broad;
    const char *narrow;
    bool expected;
};

// `ruleSubsumes` contract — asserts segment-aware semantics. The key
// regressions this guards against:
//   (a) A simple "Bash(cmd *)" rule must NOT be reported as subsuming a
//       compound narrow rule whose segments don't all start with "cmd " —
//       that was the 0.6.22 bug where "Bash(make *)" wrongly blocked
//       "Bash(make * | tail * && ctest * | tail *)" from being added.
//   (b) Simple-vs-simple behavior unchanged: prefix match still subsumes.
//   (c) Compound narrow where EVERY segment does match the broad prefix
//       is legitimately subsumed (e.g. Bash(git *) covers
//       Bash(git status && git push)).
const SubCase kSubsume[] = {
    // (b) Simple subsumption — preserved from pre-0.6.23 behavior.
    {"simple-prefix",          "Bash(git *)",     "Bash(git status)",           true},
    {"simple-exact-prefix",    "Bash(git *)",     "Bash(git)",                  true},
    {"simple-different-cmd",   "Bash(git *)",     "Bash(make test)",            false},
    {"bare-tool-any",          "Read",            "Read(//etc/passwd)",         true},
    {"bare-tool-diff",         "Read",            "Write(//tmp/x)",             false},
    {"path-glob",              "Read(//etc/**)",  "Read(//etc/passwd)",         true},
    {"path-glob-diff-prefix",  "Read(//etc/**)",  "Read(//tmp/x)",              false},

    // (c) Compound narrow, every segment covered → legitimately subsumed.
    {"compound-all-git-and",   "Bash(git *)",
     "Bash(git status && git push)",                                            true},
    {"compound-all-git-pipe",  "Bash(git *)",
     "Bash(git log | git show)",                                                true},
    {"compound-all-make-semi", "Bash(make *)",
     "Bash(make build ; make test)",                                            true},
    // ANTS-6162 — a pipe with no spaces splits too. Claude Code 2.1.357, run
    // 2026-12-23 with `Bash(P *)` allowed, ran `P|P x` and refused `P|Q x`.
    {"compound-bare-pipe",     "Bash(git *)",
     "Bash(git|git show)",                                                      true},
    {"compound-bare-pipe-diverge", "Bash(git *)",
     "Bash(git|tail x)",                                                        false},

    // (a) THE HEADLINE BUG: simple broad does NOT subsume compound narrow
    // when any segment diverges. The exact 0.6.22 reproduction case:
    {"reproduction-case",      "Bash(make *)",
     "Bash(make * | tail * && ctest * | tail *)",                               false},
    {"compound-pipe-diverge",  "Bash(make *)",
     "Bash(make x | tail y)",                                                   false},
    {"compound-and-diverge",   "Bash(make *)",
     "Bash(make x && echo done)",                                               false},
    {"compound-or-diverge",    "Bash(make *)",
     "Bash(make x || echo failed)",                                             false},
    {"compound-semi-diverge",  "Bash(git *)",
     "Bash(git status ; make test)",                                            false},

    // Compound broad: err on the side of false (safe) — matcher semantics
    // for segment-wise compound-vs-compound aren't modeled yet. A false
    // negative means at worst a redundant rule; a false positive blocks
    // the user from adding a rule they need.
    {"compound-broad-skip",    "Bash(make * && echo *)",
     "Bash(make test && echo done)",                                            false},
};

int checkSubsume() {
    int failures = 0;
    for (const auto &c : kSubsume) {
        const bool got = ClaudeAllowlistDialog::ruleSubsumes(
            QString::fromUtf8(c.broad), QString::fromUtf8(c.narrow));
        const bool ok = (got == c.expected);
        if (!ok) {
            std::fprintf(stderr,
                         "[sub/ %-24s] broad='%s' narrow='%s' got=%s want=%s  FAIL\n",
                         c.label, c.broad, c.narrow,
                         got ? "true" : "false",
                         c.expected ? "true" : "false");
        }
        if (!ok) ++failures;
    }
    return failures;
}

// --- §E API-level invariant -------------------------------------------------
//
// Harness precondition only: under the offscreen platform a QDialog on a
// frameless QMainWindow ends up active after show+raise+activateWindow.
// It builds its own dialog, so it cannot see the production show sequence;
// checkDialogShowSequence() below guards that.

int checkDialogActivation() {
    int failures = 0;

    QMainWindow win;
    // Match the project's MainWindow flag at mainwindow.cpp:74. Without
    // FramelessWindowHint, most WMs auto-activate child dialogs via the
    // WM_TRANSIENT_FOR hint on decorated windows — the bug only
    // manifests on frameless parents.
    win.setWindowFlag(Qt::FramelessWindowHint);
    win.resize(800, 600);
    win.show();
    QApplication::processEvents();

    if (QApplication::activeWindow() != &win) {
        std::fprintf(stderr,
            "[E1/harness-precondition] main window not active after show — "
            "QT_QPA_PLATFORM=offscreen not set?  FAIL\n");
        ++failures;
    }

    auto *dialog = new QDialog(&win);
    dialog->setWindowTitle("Claude Code Allowlist");
    dialog->resize(400, 300);
    dialog->setAttribute(Qt::WA_DeleteOnClose);

    // The sequence openClaudeAllowlistDialog ends with.
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
    QApplication::processEvents();

    if (!dialog->isVisible()) {
        std::fprintf(stderr,
            "[E1/visible] dialog not visible after show()  FAIL\n");
        ++failures;
    }
    if (QApplication::activeWindow() != dialog) {
        std::fprintf(stderr,
            "[E1/active] dialog did not become active window after "
            "raise()+activateWindow()  FAIL\n");
        ++failures;
    }

    dialog->close();
    QApplication::processEvents();
    return failures;
}

// --- Helpers for production-binding assertions ------------------------------

// Extract the body of a top-level function by name from a source string.
// Returns empty QString if the function isn't found or braces don't
// balance. Caller is responsible for matching the canonical signature
// passed in.
// ANTS-1468 — delegate to the shared string/comment-aware extractor.
QString extractFunctionBody(const QString &src, const QString &signature) {
    return QString::fromStdString(ants_test::slurpFunctionBody(
        src.toStdString(), signature.toStdString()));
}

// Read the MainWindow sources.
QString readMainWindowSrc() {
    return QString::fromStdString(ants_test::slurpMainWindow());
}

// Read the ClaudeStatusBarController sources (post-ANTS-1146 home of the
// permissionRequested handler that §D asserts against).
QString readClaudeStatusWidgetsSrc() {
    return QString::fromStdString(ants_test::slurpClaudeStatusWidgets());
}

// --- §E production binding: openClaudeAllowlistDialog calls show+raise+activate ---

int checkDialogShowSequence() {
    int failures = 0;
    const QString src = readMainWindowSrc();
    if (src.isEmpty()) return 1;

    const QString body = extractFunctionBody(
        src,
        QStringLiteral(
            "void MainWindow::openClaudeAllowlistDialog("
            "const QString &prefillRule)"));
    if (body.isEmpty()) {
        std::fprintf(stderr,
            "[E2/find] openClaudeAllowlistDialog not found in mainwindow.cpp "
            "— function renamed?  FAIL\n");
        return 1;
    }

    // We don't care about the exact receiver expression (m_claudeDialog
    // vs. m_claudeDialog-> vs. some wrapped call) — what matters is that
    // the three calls all appear inside the function body. A simple
    // substring check is sufficient because this function body contains
    // no string literals that mention these method names.
    struct Req {
        const char *needle;
        const char *why;
    };
    const Req kRequired[] = {
        {"->show()",
         "openClaudeAllowlistDialog no longer calls show() on the dialog"},
        {"->raise()",
         "openClaudeAllowlistDialog no longer calls raise() — dialog may open "
         "behind frameless main window (0.6.31 bug regression)"},
        {"->activateWindow()",
         "openClaudeAllowlistDialog no longer calls activateWindow() — user "
         "reports 'Add to allowlist click does nothing' (0.6.31 bug regression)"},
    };
    for (const auto &r : kRequired) {
        if (!body.contains(QString::fromUtf8(r.needle))) {
            std::fprintf(stderr, "[E2/%s] %s  FAIL\n", r.needle, r.why);
            ++failures;
        }
    }
    return failures;
}

// --- §D production binding: hook-path permissionRequested handler --------
//
// The user-reported 0.6.30 bug: the "Add to allowlist" button lingered
// on the status bar long after the underlying prompt was resolved.
// Root cause: the hook-path (ClaudeIntegration::permissionRequested)
// button listened ONLY to TerminalWidget::claudePermissionCleared for
// retraction — a signal gated on the terminal scroll-scanner having
// independently observed the prompt (terminalwidget.cpp:3658). When a
// prompt reaches the hook but not the scanner (unmatched footer
// format, prompt off-screen, headless session), the clear signal
// never fires and the button is orphaned.
//
// The fix: also connect toolFinished and sessionStopped from
// ClaudeIntegration. Proxy signals, but Claude Code has no canonical
// PermissionResolved event.
//
// This assertion reads mainwindow.cpp and checks that the lambda body
// wired to `permissionRequested` contains connect() calls for those
// two signals. If a future refactor drops either connect, the button
// goes back to hanging indefinitely on hook-only prompts — exactly
// the user-reported 0.6.30 symptom.

int checkHookPathRetraction() {
    int failures = 0;
    // ANTS-1146 — handler moved from mainwindow.cpp into
    // claudestatuswidgets.cpp (ClaudeStatusBarController::attach).
    // The §D check now reads the new TU; the rest of the test still
    // grep's mainwindow.cpp via readMainWindowSrc().
    const QString src = readClaudeStatusWidgetsSrc();
    if (src.isEmpty()) return 1;

    // Locate the connect() to permissionRequested — the lambda body
    // following it contains the button creation and the retraction
    // wiring we care about. We bracket the search between the
    // permissionRequested connect and the closing brace of attach()
    // (followed by the next out-of-line method definition
    // setPromptActive). Pre-ANTS-1146 the end anchor was the
    // "Set up MCP server" comment which sat next to the handler in
    // setupClaudeIntegration; post-extraction MCP setup lives in a
    // separate MainWindow helper, hence the new anchor.
    const QString startAnchor =
        QStringLiteral("ClaudeIntegration::permissionRequested");
    const QString endAnchor =
        QStringLiteral("void ClaudeStatusBarController::setPromptActive");
    const int startIdx = src.indexOf(startAnchor);
    const int endIdx = src.indexOf(endAnchor, startIdx);
    if (startIdx < 0 || endIdx < 0 || endIdx <= startIdx) {
        std::fprintf(stderr,
            "[D/locate] permissionRequested handler not found between "
            "expected anchors — refactor broke the test harness's scope bracketing.  FAIL\n");
        return 1;
    }
    const QString handler = src.mid(startIdx, endIdx - startIdx);

    struct Req {
        const char *needle;
        const char *why;
    };
    const Req kRequired[] = {
        {"ClaudeIntegration::toolFinished",
         "hook-path permissionRequested handler no longer connects "
         "toolFinished — button orphaned when scroll-scanner never "
         "observed the prompt (0.6.30 bug regression)"},
        {"ClaudeIntegration::sessionStopped",
         "hook-path permissionRequested handler no longer connects "
         "sessionStopped — button orphaned when session ends without "
         "scroll-scan seeing the prompt (0.6.30 bug regression)"},
        // Existing connection must also still be present — this guards
        // against someone \"fixing\" the new wiring by replacing rather
        // than adding. The TerminalWidget path is still the fastest
        // retraction trigger when it does fire.
        {"TerminalWidget::claudePermissionCleared",
         "hook-path permissionRequested handler dropped "
         "claudePermissionCleared — loses the fast retraction path when "
         "scroll-scanner does see the prompt"},
    };
    for (const auto &r : kRequired) {
        if (!handler.contains(QString::fromUtf8(r.needle))) {
            std::fprintf(stderr, "[D/%s] %s  FAIL\n", r.needle, r.why);
            ++failures;
        }
    }
    return failures;
}

// --- F. No `*` inside a NAME=value prefix on the Allow list (ANTS-6759) ----

// Every rule in the dialog's Allow/Deny/Ask lists.
QStringList allRules(const ClaudeAllowlistDialog &dlg) {
    QStringList out;
    const auto lists = dlg.findChildren<QListWidget *>();
    for (const QListWidget *list : lists)
        for (int i = 0; i < list->count(); ++i) out << list->item(i)->text();
    return out;
}

// Type `rule` into the rule box and press Return, as a user would.
void typeAndAdd(ClaudeAllowlistDialog &dlg, const QString &rule) {
    auto *input = dlg.findChild<QLineEdit *>();
    if (!input) return;
    input->setText(rule);
    emit input->returnPressed();
}

int checkEnvValueWildcard() {
    int failures = 0;

    // The variable the hint must name, in `refused` order.
    const QStringList variables = {QStringLiteral("QT_LOGGING_RULES"),
                                   QStringLiteral("DESTDIR"),
                                   QStringLiteral("DESTDIR")};
    const QStringList refused = {
        // The `*` sits inside a quoted value.
        QStringLiteral(R"(Bash(QT_LOGGING_RULES="*.debug=true" QT_DEBUG_PLUGINS=1 /opt/app/bin/app))"),
        // The whole value is `*`.
        QStringLiteral("Bash(DESTDIR=* cmake --install * --prefix *)"),
        // The assignment opens the second command of a compound rule.
        QStringLiteral("Bash(cd /src && DESTDIR=/tmp/stage-* cmake --install build)"),
    };
    for (const QString &rule : refused) {
        {
            ClaudeAllowlistDialog dlg;
            dlg.prefillRule(rule);
            const QString named = variables.at(refused.indexOf(rule)) + QLatin1Char('=');
            bool hinted = false;
            for (const QLabel *l : dlg.findChildren<QLabel *>())
                if (l->text().startsWith(QLatin1String("Not added"))
                    && l->text().contains(named)) hinted = true;
            if (!hinted) {
                std::fprintf(stderr, "[F/hint] no hint names %s  FAIL\n",
                             qUtf8Printable(named));
                ++failures;
            }
            const QStringList got = allRules(dlg);
            if (!got.isEmpty()) {
                std::fprintf(stderr, "[F/prefill] %s was added as: %s  FAIL\n",
                             qUtf8Printable(rule), qUtf8Printable(got.join(" , ")));
                ++failures;
            }
        }
        {
            ClaudeAllowlistDialog dlg;
            typeAndAdd(dlg, rule);
            const QStringList got = allRules(dlg);
            if (!got.isEmpty()) {
                std::fprintf(stderr, "[F/typed] %s was added as: %s  FAIL\n",
                             qUtf8Printable(rule), qUtf8Printable(got.join(" , ")));
                ++failures;
            }
        }
    }

    // Controls: an exact value is still added, and so is a `*` that sits
    // in the command's own arguments. Without these a dialog that adds
    // nothing at all would pass the checks above.
    const QStringList accepted = {
        QStringLiteral("Bash(QT_QPA_PLATFORM=offscreen /opt/app/bin/app --version)"),
        QStringLiteral("Bash(MANWIDTH=80 man -l *)"),
    };
    for (const QString &rule : accepted) {
        {
            ClaudeAllowlistDialog dlg;
            dlg.prefillRule(rule);
            if (!allRules(dlg).contains(rule)) {
                std::fprintf(stderr, "[F/prefill-control] %s was not added  FAIL\n",
                             qUtf8Printable(rule));
                ++failures;
            }
        }
        {
            ClaudeAllowlistDialog dlg;
            typeAndAdd(dlg, rule);
            if (!allRules(dlg).contains(rule)) {
                std::fprintf(stderr, "[F/typed-control] %s was not added  FAIL\n",
                             qUtf8Printable(rule));
                ++failures;
            }
        }
    }
    return failures;
}

}  // namespace

TEST(AllowlistAdd, EnvValueWildcard) {
    if (checkEnvValueWildcard()) FAIL();
}

// ANTS-6627 — the hint after a prefilled add names a button the dialog has,
// and opening the dialog on another settings file hides the hint row.
TEST(AllowlistAdd, AddedHintNamesRealButtonAndHidesOnReopen) {
    ClaudeAllowlistDialog dlg;
    dlg.prefillRule(QStringLiteral("Bash(ls -la)"));
    QLabel *hint = nullptr;
    for (QLabel *l : dlg.findChildren<QLabel *>())
        if (l->text().startsWith(QLatin1String("Added to Allow list"))) hint = l;
    ASSERT_NE(hint, nullptr) << "a prefilled add shows the added hint";
    EXPECT_FALSE(hint->isHidden());

    const QString named = QRegularExpression(QStringLiteral("Click (\\w+)"))
                              .match(hint->text()).captured(1);
    ASSERT_FALSE(named.isEmpty()) << qPrintable(hint->text());
    bool exists = false;
    for (const QPushButton *b : dlg.findChildren<QPushButton *>())
        if (b->text().remove(QLatin1Char('&')) == named) exists = true;
    EXPECT_TRUE(exists) << "the hint names a \"" << qPrintable(named)
                        << "\" button the dialog does not have";

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    dlg.setSettingsPath(dir.filePath(QStringLiteral("settings.local.json")));
    EXPECT_TRUE(hint->isHidden()) << "a reopened dialog shows an empty hint row";

    // A load error reported after the reset still shows.
    const QString bad = dir.filePath(QStringLiteral("bad.json"));
    QFile f(bad);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("{ not json");
    f.close();
    dlg.setSettingsPath(bad);
    EXPECT_FALSE(hint->isHidden()) << "the load error must show";
    EXPECT_TRUE(hint->text().contains(QLatin1String("could not be read")))
        << qPrintable(hint->text());
}

// ANTS-7249 — a refused save says why, not "check permissions" for every
// refusal. Pressing Apply shows the reason in the dialog's hint row.
static QString applyAndReadHint(ClaudeAllowlistDialog &dlg) {
    auto *box = dlg.findChild<QDialogButtonBox *>();
    if (!box || !box->button(QDialogButtonBox::Apply)) return {};
    box->button(QDialogButtonBox::Apply)->click();
    QString shown;
    for (const QLabel *l : dlg.findChildren<QLabel *>())
        if (!l->isHidden() && l->text().contains(QLatin1String("settings.local.json")))
            shown = l->text();
    return shown;
}

TEST(AllowlistAdd, SaveFailureSaysWhy) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("settings.local.json"));

    {   // Another writer holds the lock past the wait.
        ClaudeAllowlistDialog dlg;
        dlg.setSettingsPath(path);
        ConfigWriteLock held(path);
        ASSERT_TRUE(held.acquired());
        const QString hint = applyAndReadHint(dlg);
        EXPECT_TRUE(hint.contains(QLatin1String("another program"), Qt::CaseInsensitive))
            << qPrintable(hint);
        EXPECT_FALSE(hint.contains(QLatin1String("permissions"))) << qPrintable(hint);
    }
    {   // The file is not JSON: it is copied aside and the save refused.
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("{ not json");
        f.close();
        ClaudeAllowlistDialog dlg;
        dlg.setSettingsPath(path);
        const QString hint = applyAndReadHint(dlg);
        EXPECT_TRUE(hint.contains(QLatin1String("not valid JSON"))) << qPrintable(hint);
        EXPECT_FALSE(hint.contains(QLatin1String("permissions"))) << qPrintable(hint);
    }
}

// ANTS-5561 — a save changes only the rule lists: the file's key order,
// indentation and every other value stay as they were.
TEST(AllowlistAdd, SaveKeepsTheSettingsLayout) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("settings.local.json"));
    const QByteArray head =
        "{\n  \"model\": \"opus\",\n  \"env\": {\"B\": \"2\", \"A\": \"1\"},\n"
        "  \"permissions\": {\n    \"defaultMode\": \"plan\",\n    \"allow\": [\n"
        "      \"Bash(git *)\"";
    const QByteArray tail = "\n    ]\n  },\n  \"alpha\": 30.0\n}\n";
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(head + tail);
    }
    ClaudeAllowlistDialog dlg;
    dlg.setSettingsPath(path);
    dlg.prefillRule(QStringLiteral("Bash(ls -la)"));
    applyAndReadHint(dlg);

    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QByteArray saved = f.readAll();
    EXPECT_TRUE(saved.startsWith(head + ",\n      \"Bash(ls ")) << saved.constData();
    EXPECT_TRUE(saved.endsWith(tail)) << saved.constData();
}

TEST(AllowlistAdd, Main) {
    int failures = 0;
    // §A/B/C are GUI-independent; §D/E need a QApplication (provided
    // by the bundle main).
    failures += checkNormalize();
    failures += checkGeneralize();
    // Generalising a generalised rule offers nothing further.
    for (const auto &c : kGeneralize) {
        const QString once = QString::fromUtf8(c.expected);
        if (once.isEmpty()) continue;
        const QString twice = ClaudeAllowlistDialog::generalizeRule(once);
        if (!twice.isEmpty() && twice != once) {
            std::fprintf(stderr, "[gen/idempotent] %s became %s  FAIL\n",
                         c.expected, qUtf8Printable(twice));
            ++failures;
        }
    }
    failures += checkSubsume();
    failures += checkDialogActivation();
    failures += checkDialogShowSequence();
    failures += checkHookPathRetraction();
    if (failures) FAIL();
}

