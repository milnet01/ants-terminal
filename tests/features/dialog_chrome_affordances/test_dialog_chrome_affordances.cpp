// ANTS-1842 — DialogChrome D2–D4 affordances (GUI bundle, offscreen).
// See tests/features/dialog_chrome_affordances/spec.md.

#include "config.h"
#include "dialogchrome.h"
#include "themes.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

#include <QApplication>
#include <QCloseEvent>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPoint>
#include <QRegularExpression>
#include <QShowEvent>
#include <QSize>
#include <QSizeGrip>
#include <QTemporaryDir>
#include <QTreeView>
#include <QStringList>
#include <QWidget>

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <QElapsedTimer>
#include <QThread>

namespace {
// A window-state change reaches the widget through the platform plugin's
// event queue, which one processEvents() may not drain yet on a slow or
// headless host. Pump events until `done` holds or a second passes.
template <typename Pred>
bool settleUntil(Pred done) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < 1000) {
        QApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
    return done();
}
}  // namespace

namespace {

// Points Config at a directory of the test's own, not Qt's test-mode path
// under the user's home.
struct TempConfigHome {
    QTemporaryDir dir;
    ants_test::XdgGuard xdg;
    TempConfigHome() {
        xdg.setEnv("XDG_CONFIG_HOME", dir.path().toUtf8());
        xdg.setTestMode(false);
    }
};

// Restores the process-global Config registration to nullptr on scope exit
// so a test that registers a temp Config can't dangle it for the next
// bundle-sibling dialog test.
struct ConfigGuard {
    explicit ConfigGuard(Config *c) { DialogChrome::setConfig(c); }
    ~ConfigGuard() { DialogChrome::setConfig(nullptr); }
};

}  // namespace

// INV-1 — resizable install adds a QSizeGrip (D2).
TEST(DialogChromeAffordances, INV1_ResizableAddsSizeGrip) {
    QDialog dlg;
    DialogChrome::install(&dlg, QString(), /*resizable=*/true,
                          QStringLiteral("K1"));
    EXPECT_NE(dlg.findChild<QSizeGrip *>(), nullptr)
        << "resizable dialog must carry a QSizeGrip (frameless = no OS edge)";
}

// INV-2 — default (D1-only) install adds NO QSizeGrip.
TEST(DialogChromeAffordances, INV2_DefaultHasNoGrip) {
    QDialog dlg;
    DialogChrome::install(&dlg);  // resizable defaults false
    EXPECT_EQ(dlg.findChild<QSizeGrip *>(), nullptr)
        << "a non-opted-in dialog must stay D1-only (no grip)";
}

// INV-3 — closing a resizable+keyed dialog persists its size (D3 save).
TEST(DialogChromeAffordances, INV3_CloseSavesSize) {
    TempConfigHome home;
    Config cfg;
    ConfigGuard cg(&cfg);

    QDialog dlg;
    DialogChrome::install(&dlg, QString(), /*resizable=*/true,
                          QStringLiteral("SaveMe"));
    dlg.resize(640, 480);
    QCloseEvent ce;
    QApplication::sendEvent(&dlg, &ce);

    EXPECT_EQ(cfg.dialogSize(QStringLiteral("SaveMe")), QSize(640, 480))
        << "close must persist the chosen size under the key";

    // INV-5 — the stored entry is the size alone, never a position.
    QFile stored(home.dir.filePath(QStringLiteral("ants-terminal/config.json")));
    ASSERT_TRUE(stored.open(QIODevice::ReadOnly));
    const QJsonValue entry = QJsonDocument::fromJson(stored.readAll())
        .object().value(QStringLiteral("dialog_sizes"))
        .toObject().value(QStringLiteral("SaveMe"));
    EXPECT_EQ(entry.toArray().size(), 2);
}

// INV-4 — a keyed dialog restores its saved size on first show (D3 restore).
TEST(DialogChromeAffordances, INV4_ShowRestoresSize) {
    TempConfigHome home;
    Config cfg;
    cfg.setDialogSize(QStringLiteral("RestoreMe"), QSize(720, 510));
    ConfigGuard cg(&cfg);

    QDialog dlg;
    DialogChrome::install(&dlg, QString(), /*resizable=*/true,
                          QStringLiteral("RestoreMe"));
    QShowEvent se;
    QApplication::sendEvent(&dlg, &se);

    EXPECT_EQ(dlg.size(), QSize(720, 510))
        << "first show must restore the persisted size";
}

// INV-5 — Config size map round-trips a QSize; missing key → invalid.
TEST(DialogChromeAffordances, INV5_ConfigSizeRoundTrip) {
    TempConfigHome home;
    Config cfg;
    EXPECT_FALSE(cfg.dialogSize(QStringLiteral("none")).isValid());
    cfg.setDialogSize(QStringLiteral("d"), QSize(1024, 768));
    EXPECT_EQ(cfg.dialogSize(QStringLiteral("d")), QSize(1024, 768));
    // Invalid / empty sizes are not stored.
    cfg.setDialogSize(QStringLiteral("e"), QSize());
    EXPECT_FALSE(cfg.dialogSize(QStringLiteral("e")).isValid());
}

// INV-6 — releasing a Config falls back to the one registered before it
// (ANTS-5036). A second window closing must not leave D3 on its Config.
TEST(DialogChromeAffordances, INV6_ReleaseFallsBackToEarlierConfig) {
    TempConfigHome home;
    Config first;
    first.setDialogSize(QStringLiteral("Fallback"), QSize(700, 500));
    ConfigGuard cg(&first);
    Config second;
    second.setDialogSize(QStringLiteral("Fallback"), QSize(800, 600));
    DialogChrome::setConfig(&second);
    DialogChrome::releaseConfig(&second);

    QDialog dlg;
    DialogChrome::install(&dlg, QString(), /*resizable=*/true,
                          QStringLiteral("Fallback"));
    QShowEvent se;
    QApplication::sendEvent(&dlg, &se);

    EXPECT_EQ(dlg.size(), QSize(700, 500))
        << "after releasing the second Config, D3 must use the first";
}

// INV-7 — releasing the only Config leaves D3 inert (ANTS-5036).
TEST(DialogChromeAffordances, INV7_ReleasingLastConfigLeavesD3Inert) {
    TempConfigHome home;
    Config only;
    only.setDialogSize(QStringLiteral("Inert"), QSize(700, 500));
    ConfigGuard cg(&only);
    DialogChrome::releaseConfig(&only);

    QDialog dlg;
    dlg.resize(300, 200);
    DialogChrome::install(&dlg, QString(), /*resizable=*/true,
                          QStringLiteral("Inert"));
    QShowEvent se;
    QApplication::sendEvent(&dlg, &se);

    EXPECT_EQ(dlg.size(), QSize(300, 200))
        << "a released Config must not be read on show";
}

// INV-8 — ~MainWindow releases its own Config (ANTS-5036). Source scrape:
// a MainWindow cannot be built headless in this bundle.
TEST(DialogChromeAffordances, INV8_MainWindowDtorReleasesConfig) {
    const std::string body = ants_test::squashWhitespace(
        ants_test::slurpFunctionBody(ants_test::slurpMainWindow(),
                                     "MainWindow::~MainWindow()"));
    ASSERT_FALSE(body.empty()) << "~MainWindow not found";
    EXPECT_NE(body.find("DialogChrome::releaseConfig(&m_config);"),
              std::string::npos)
        << "~MainWindow must release the Config it registered";
}

// Why this exists: ANTS-5037 — ChromeGuard only saves on QEvent::Close.
// The chrome's title-bar close button and Esc call QDialog::reject(), which
// (per dialogs.md D3's own claim that reject() "routes through" close/done)
// is supposed to save too. INV-9/INV-10 lock reject()/accept(); INV-11 is a
// same-shape regression guard that the pre-existing close() path still
// saves after any fix.

// INV-9 — reject() (title-bar close button / Esc) persists the size (D3).
TEST(DialogChromeAffordances, INV9_RejectSavesSize) {
    TempConfigHome home;
    Config cfg;
    ConfigGuard cg(&cfg);

    QDialog dlg;
    DialogChrome::install(&dlg, QString(), /*resizable=*/true,
                          QStringLiteral("RejectMe"));
    dlg.show();
    QApplication::processEvents();
    const QSize expected(650, 490);
    dlg.resize(expected);
    QApplication::processEvents();

    dlg.reject();
    QApplication::processEvents();

    const QSize saved = cfg.dialogSize(QStringLiteral("RejectMe"));
    EXPECT_EQ(saved, expected)
        << "reject() (chrome close button / Esc) must persist the chosen "
           "size under the key — saved "
        << saved.width() << "x" << saved.height() << ", expected "
        << expected.width() << "x" << expected.height();
}

// INV-10 — accept() persists the size (D3), same defect class as reject().
TEST(DialogChromeAffordances, INV10_AcceptSavesSize) {
    TempConfigHome home;
    Config cfg;
    ConfigGuard cg(&cfg);

    QDialog dlg;
    DialogChrome::install(&dlg, QString(), /*resizable=*/true,
                          QStringLiteral("AcceptMe"));
    dlg.show();
    QApplication::processEvents();
    const QSize expected(700, 520);
    dlg.resize(expected);
    QApplication::processEvents();

    dlg.accept();
    QApplication::processEvents();

    const QSize saved = cfg.dialogSize(QStringLiteral("AcceptMe"));
    EXPECT_EQ(saved, expected)
        << "accept() must persist the chosen size under the key — saved "
        << saved.width() << "x" << saved.height() << ", expected "
        << expected.width() << "x" << expected.height();
}

// INV-11 — regression guard: an explicit close() (via QWidget::close(), not
// a synthetic QCloseEvent) must still persist the size after any INV-9/
// INV-10 fix. Same shape as INV-9/INV-10 (show, resize, process events,
// act, process events) so it exercises the same code path they do.
TEST(DialogChromeAffordances, INV11_CloseStillSavesSize) {
    TempConfigHome home;
    Config cfg;
    ConfigGuard cg(&cfg);

    QDialog dlg;
    DialogChrome::install(&dlg, QString(), /*resizable=*/true,
                          QStringLiteral("CloseStill"));
    dlg.show();
    QApplication::processEvents();
    const QSize expected(660, 500);
    dlg.resize(expected);
    QApplication::processEvents();

    dlg.close();
    QApplication::processEvents();

    const QSize saved = cfg.dialogSize(QStringLiteral("CloseStill"));
    EXPECT_EQ(saved, expected)
        << "close() must still persist the chosen size under the key — "
           "saved "
        << saved.width() << "x" << saved.height() << ", expected "
        << expected.width() << "x" << expected.height();
}

// INV-12 (ANTS-1734) — every DialogChrome::install call in src/ opts into
// D2–D4: its third argument is `true` and it passes a fourth, the size
// key. The default (`resizable=false`) is for this suite's own INV-2.
// A scan of the call sites, because eight dialogs kept the default
// after the standard listed no non-conformers.
TEST(DialogChromeAffordances, INV12_EveryInstallCallIsResizableAndKeyed) {
    const QDir src(QStringLiteral(SRC_DIR));
    const QStringList files =
        src.entryList({QStringLiteral("*.cpp")}, QDir::Files, QDir::Name);
    ASSERT_FALSE(files.isEmpty()) << "no sources under " << SRC_DIR;
    const std::string needle = "DialogChrome::install(";
    int calls = 0;
    for (const QString &name : files) {
        const std::string text =
            ants_test::slurpFile(src.filePath(name).toStdString());
        for (size_t pos = text.find(needle); pos != std::string::npos;
             pos = text.find(needle, pos + needle.size())) {
            // A call quoted in a comment is not a call.
            const size_t lineStart = text.rfind('\n', pos) + 1;
            const std::string lead = text.substr(lineStart, pos - lineStart);
            if (lead.find("//") != std::string::npos) continue;
            // Split the arguments at top-level commas.
            std::vector<std::string> args(1);
            int depth = 0;
            for (size_t i = pos + needle.size(); i < text.size(); ++i) {
                const char ch = text[i];
                if (ch == '(') ++depth;
                if (ch == ')' && depth-- == 0) break;
                if (ch == ',' && depth == 0) { args.emplace_back(); continue; }
                args.back() += ch;
            }
            ++calls;
            const int line = static_cast<int>(
                std::count(text.begin(), text.begin() + pos, '\n')) + 1;
            EXPECT_TRUE(args.size() >= 4
                        && args[2].find("true") != std::string::npos)
                << name.toStdString() << ":" << line
                << " — install() without resizable=true and a size key";
        }
    }
    EXPECT_GT(calls, 0) << "the scan found no install() calls";
}

// INV-13 (ANTS-5681) — every plain QDialog built in src/ gets the chrome.
// INV-12 reads install() calls, so it cannot see a dialog with none: five
// were built bare. Each `new QDialog(` or `QDialog name(` must be followed,
// before its function ends, by an install() call on that same variable.
TEST(DialogChromeAffordances, INV13_EveryPlainDialogInstallsChrome) {
    const QDir src(QStringLiteral(SRC_DIR));
    const QStringList files =
        src.entryList({QStringLiteral("*.cpp")}, QDir::Files, QDir::Name);
    ASSERT_FALSE(files.isEmpty()) << "no sources under " << SRC_DIR;
    static const QRegularExpression built(QStringLiteral(
        R"((?:\*\s*(\w+)\s*=\s*new QDialog\(|\bQDialog\s+(\w+)\())"));
    int dialogs = 0;
    for (const QString &name : files) {
        const QString text = QString::fromStdString(
            ants_test::slurpFile(src.filePath(name).toStdString()));
        auto it = built.globalMatch(text);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            const int pos = static_cast<int>(m.capturedStart());
            const int lineStart = static_cast<int>(text.lastIndexOf(QLatin1Char('\n'), pos)) + 1;
            if (text.mid(lineStart, pos - lineStart).contains(QLatin1String("//")))
                continue;
            const bool onHeap = !m.captured(1).isEmpty();
            const QString var = onHeap ? m.captured(1) : m.captured(2);
            // A function body ends at the first `}` in column 0.
            int end = static_cast<int>(text.indexOf(QLatin1String("\n}"), pos));
            if (end < 0) end = static_cast<int>(text.size());
            // Whitespace out, so a call wrapped after its `(` still matches.
            QString rest = text.mid(pos, end - pos);
            rest.remove(QRegularExpression(QStringLiteral("\\s")));
            const QString call = QStringLiteral("DialogChrome::install(")
                                 + (onHeap ? QString() : QStringLiteral("&")) + var;
            ++dialogs;
            const int line = static_cast<int>(text.left(pos).count(QLatin1Char('\n'))) + 1;
            EXPECT_TRUE(rest.contains(call + QLatin1Char(','))
                        || rest.contains(call + QLatin1Char(')')))
                << name.toStdString() << ":" << line << " — the dialog `"
                << var.toStdString() << "` is built without DialogChrome::install";
        }
    }
    EXPECT_GT(dialogs, 0) << "the scan found no plain QDialog";
}

// INV-14 (ANTS-6633) — closing a maximised dialog saves the size the user
// picked, not the screen-sized one (D3).
TEST(DialogChromeAffordances, INV14_MaximisedCloseSavesPickedSize) {
    TempConfigHome home;
    Config cfg;
    ConfigGuard cg(&cfg);

    QDialog dlg;
    DialogChrome::install(&dlg, QString(), /*resizable=*/true,
                          QStringLiteral("MaxMe"));
    const QSize picked(320, 240);
    dlg.show();
    QApplication::processEvents();
    dlg.resize(picked);
    QApplication::processEvents();
    dlg.showMaximized();
    QApplication::processEvents();
    settleUntil([&dlg, picked] { return dlg.isMaximized() && dlg.size() != picked; });
    if (dlg.size() == picked)
        GTEST_SKIP() << "this platform plugin does not resize a maximised window";

    dlg.close();
    QApplication::processEvents();

    const QSize saved = cfg.dialogSize(QStringLiteral("MaxMe"));
    EXPECT_EQ(saved, picked)
        << "a maximised close saved " << saved.width() << "x" << saved.height()
        << ", expected the picked " << picked.width() << "x" << picked.height();
}

// INV-15 (ANTS-6633) — restoring a minimised dialog leaves it where the
// user moved it; a fresh open still re-centres it (D4).
TEST(DialogChromeAffordances, INV15_UnminimiseKeepsMovedPosition) {
    QWidget parent;
    parent.setGeometry(100, 100, 600, 400);
    parent.show();
    QApplication::processEvents();

    QDialog dlg(&parent);
    DialogChrome::install(&dlg, QString(), /*resizable=*/true,
                          QStringLiteral("MoveMe"));
    dlg.resize(200, 150);
    dlg.show();
    QApplication::processEvents();
    const QPoint centred = dlg.pos();
    const QPoint moved = centred - QPoint(60, 40);
    dlg.move(moved);
    QApplication::processEvents();
    ASSERT_EQ(dlg.pos(), moved) << "the platform plugin ignored move()";

    dlg.showMinimized();
    QApplication::processEvents();
    settleUntil([&dlg] { return dlg.isMinimized(); });
    dlg.showNormal();
    QApplication::processEvents();
    settleUntil([&dlg] { return !dlg.isMinimized() && dlg.isVisible(); });
    EXPECT_EQ(dlg.pos(), moved)
        << "un-minimising re-centred a dialog the user had moved";

    dlg.hide();
    QApplication::processEvents();
    dlg.show();
    QApplication::processEvents();
    EXPECT_EQ(dlg.pos(), centred) << "a fresh open no longer re-centres (D4)";
}

// INV-16 (ANTS-8141) — a list in a themed dialog keeps the stylesheet's text
// colour. Only Qt 6.2 loses it, so the polish check stands in on newer Qt.
TEST(DialogChromeAffordances, INV16_ListsKeepTheStylesheetTextColour) {
    qApp->setStyleSheet(QStringLiteral("QTreeView { color: #cdd6f4; }"));
    QDialog dlg;
    const auto chrome = DialogChrome::install(&dlg, QStringLiteral("Dark"), /*resizable=*/true,
                                              QStringLiteral("Colours"));
    EXPECT_TRUE(dlg.testAttribute(Qt::WA_WState_Polished))
        << "the palette was set before the dialog was polished";
    auto *tree = new QTreeView(chrome.contentArea);
    dlg.show();
    QApplication::processEvents();
    EXPECT_EQ(tree->palette().color(QPalette::Text), QColor(QStringLiteral("#cdd6f4")));
    qApp->setStyleSheet(QString());
}

// INV-17 — a link in a themed dialog has the theme's text colour, not Qt's own
// dark blue, under the app stylesheet too.
TEST(DialogChromeAffordances, INV17_LinksCanBeRead) {
    const QPalette before = QApplication::palette();
    const QString themeBefore = DialogChrome::activeTheme();
    qApp->setStyleSheet(QStringLiteral("QWidget { color: #cdd6f4; }"));
    for (const QString &theme : {QStringLiteral("Dark"), QStringLiteral("Nord")}) {
        DialogChrome::setActiveTheme(theme);
        const QColor text = Themes::byName(theme).textPrimary;
        QDialog dlg;
        const auto chrome = DialogChrome::install(&dlg);
        auto *label = new QLabel(QStringLiteral("<a href=\"x\">x</a>"), chrome.contentArea);
        dlg.show();
        QApplication::processEvents();
        EXPECT_EQ(label->palette().color(QPalette::Link), text) << theme.toStdString();
        EXPECT_EQ(label->palette().color(QPalette::LinkVisited), text) << theme.toStdString();
        EXPECT_EQ(QApplication::palette().color(QPalette::Link), text) << "Markdown takes this one";
    }
    qApp->setStyleSheet(QString());
    DialogChrome::setActiveTheme(themeBefore);
    QApplication::setPalette(before);
}
