// ANTS-4412 — the roadmap dialog's collapsed filter chrome. Contract: spec.md
// beside this file.
//
// Sixteen always-visible checkboxes across two rows became two summarising
// buttons plus a reset. The checkboxes are the SAME widgets, re-parented into
// the buttons' popup menus, so the first row here is the one that matters: if
// a re-parent had turned into a rewrite, every rule ANTS-1106 / ANTS-1150 /
// ANTS-1238 lock would be quietly gone and their tests would not notice,
// because they scrape source strings rather than the live tree.

#include "config.h"
#include "roadmapdialog.h"
#include "roadmapparse.h"
#include "titlebar.h"

#include "../../_support/app_sheet.h"
#include "../../_support/xdg_guard.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QString>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTimer>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QUrl>
#include <QToolButton>

#include <gtest/gtest.h>

namespace {

const char *kFixture =
    "# ROADMAP\n"
    "\n"
    "## Now\n"
    "\n"
    "- ✅ [ANTS-0001] **A shipped thing.**\n"
    "  Kind: fix.\n"
    "- 📋 [ANTS-0002] **A planned thing.**\n"
    "  Kind: implement.\n";

// One dialog over one throwaway roadmap. Config is real but XDG-guarded, so a
// filter toggle's persistence write cannot reach the user's own settings.
struct Harness {
    ants_test::XdgGuard guard;
    QTemporaryDir       dir;
    QString             path;

    Harness() {
        // setTestMode(false) is deliberate and load-bearing. Test mode makes
        // QStandardPaths ignore XDG_CONFIG_HOME in favour of one shared
        // per-binary location — so with it ON, a sibling test in this bundle
        // that persists a kind filter (ANTS-1150 writes on every toggle) is
        // restored into THIS dialog, and the defaults asserted below come back
        // as whatever ran before. Measured: with test mode on,
        // roadmap-filter-done arrived unchecked and two kind boxes checked.
        // It is set explicitly rather than left alone because a sibling may
        // have turned it on without a guard.
        guard.setTestMode(false);
        guard.setEnv("XDG_CONFIG_HOME", dir.path().toUtf8());
        path = dir.filePath(QStringLiteral("ROADMAP.md"));
        QFile f(path);
        if (f.open(QIODevice::WriteOnly)) f.write(kFixture);
    }
};

QToolButton *btn(RoadmapDialog &d, const char *name) {
    return d.findChild<QToolButton *>(QString::fromLatin1(name));
}
QCheckBox *box(RoadmapDialog &d, const char *name) {
    return d.findChild<QCheckBox *>(QString::fromLatin1(name));
}

}  // namespace

// The load-bearing row. A QMenu owned by the dialog is still in its object
// tree, so `findChild` reaches the boxes — and every existing test, signal and
// config write reaches them by exactly that route.
TEST(RoadmapFilterBar, CheckboxesSurviveTheReparent) {
    Harness h;
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);

    for (const char *n : {"roadmap-filter-done", "roadmap-filter-planned",
                          "roadmap-filter-in-progress",
                          "roadmap-filter-considered",
                          "roadmap-filter-current"}) {
        QCheckBox *cb = box(dlg, n);
        ASSERT_NE(cb, nullptr) << n << " is no longer reachable by objectName";
        EXPECT_TRUE(cb->isChecked())
            << n << " must still default to on — the status set counts DOWN "
                    "from all-on and a flipped default silently hides items";
        EXPECT_FALSE(cb->accessibleName().isEmpty())
            << n << " lost its accessibleName in the re-parent";
    }

    // The kind boxes default OFF: an empty kind set means no narrowing
    // (ANTS-1106), the opposite convention to the status set above.
    for (const QString &kind : RoadmapParse::canonicalKinds()) {
        const std::string n =
            "roadmap-filter-kind-" + kind.toStdString();
        QCheckBox *cb = box(dlg, n.c_str());
        ASSERT_NE(cb, nullptr) << n << " is no longer reachable by objectName";
        EXPECT_FALSE(cb->isChecked()) << n << " must still default to off";
    }
}

TEST(RoadmapFilterBar, SummariesTrackTheCheckboxes) {
    Harness h;
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);

    QToolButton *status = btn(dlg, "roadmap-filter-status-button");
    QToolButton *kind   = btn(dlg, "roadmap-filter-kind-button");
    ASSERT_NE(status, nullptr);
    ASSERT_NE(kind, nullptr);

    EXPECT_TRUE(status->text().contains(QStringLiteral("all")))
        << "at rest every status shows: " << status->text().toStdString();
    EXPECT_TRUE(kind->text().contains(QStringLiteral("all")))
        << "at rest every kind shows: " << kind->text().toStdString();

    box(dlg, "roadmap-filter-done")->setChecked(false);
    EXPECT_TRUE(status->text().contains(QStringLiteral("5 of 6")))
        << "one status off must read 5 of 6, not 'all': "
        << status->text().toStdString();

    box(dlg, "roadmap-filter-kind-fix")->setChecked(true);
    box(dlg, "roadmap-filter-kind-doc")->setChecked(true);
    int kindBoxes = 0;
    for (const QCheckBox *cb : dlg.findChildren<QCheckBox *>())
        kindBoxes += cb->objectName().startsWith(
            QStringLiteral("roadmap-filter-kind-"));
    EXPECT_TRUE(kind->text().contains(
        QStringLiteral("2 of %1").arg(kindBoxes)))
        << "two kinds on must read 2 of " << kindBoxes << ": "
        << kind->text().toStdString();
    // …and the two summaries do not derive from one another's shape: status
    // counts what is SHOWN, kind counts what is SELECTED.
    EXPECT_TRUE(status->text().contains(QStringLiteral("5 of 6")));
}

TEST(RoadmapFilterBar, ResetIsEnabledExactlyWhenNarrowed) {
    Harness h;
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);

    QToolButton *reset = btn(dlg, "roadmap-filter-reset-button");
    ASSERT_NE(reset, nullptr);
    EXPECT_FALSE(reset->isEnabled())
        << "nothing is filtered at rest, so the control must read as inert";

    box(dlg, "roadmap-filter-done")->setChecked(false);
    EXPECT_TRUE(reset->isEnabled()) << "a hidden status is a narrowed list";
    box(dlg, "roadmap-filter-done")->setChecked(true);
    EXPECT_FALSE(reset->isEnabled());

    box(dlg, "roadmap-filter-kind-fix")->setChecked(true);
    EXPECT_TRUE(reset->isEnabled()) << "a selected kind is a narrowed list";
    box(dlg, "roadmap-filter-kind-fix")->setChecked(false);
    EXPECT_FALSE(reset->isEnabled());

    // Search counts. It narrows as hard as any checkbox and the reset clears
    // it, so a reset that looked inert while a search was active would be
    // lying about the only control most sessions actually use.
    QLineEdit *search =
        dlg.findChild<QLineEdit *>(QStringLiteral("roadmap-search-box"));
    ASSERT_NE(search, nullptr);
    search->setText(QStringLiteral("zzz"));
    EXPECT_TRUE(reset->isEnabled()) << "search text narrows the list too";
}

TEST(RoadmapFilterBar, ResetRestoresEveryControl) {
    Harness h;
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);

    box(dlg, "roadmap-filter-done")->setChecked(false);
    box(dlg, "roadmap-filter-considered")->setChecked(false);
    box(dlg, "roadmap-filter-kind-fix")->setChecked(true);
    QLineEdit *search =
        dlg.findChild<QLineEdit *>(QStringLiteral("roadmap-search-box"));
    ASSERT_NE(search, nullptr);
    search->setText(QStringLiteral("something"));

    QToolButton *reset = btn(dlg, "roadmap-filter-reset-button");
    ASSERT_NE(reset, nullptr);
    ASSERT_TRUE(reset->isEnabled());
    reset->click();

    EXPECT_TRUE(box(dlg, "roadmap-filter-done")->isChecked());
    EXPECT_TRUE(box(dlg, "roadmap-filter-considered")->isChecked());
    EXPECT_FALSE(box(dlg, "roadmap-filter-kind-fix")->isChecked());
    EXPECT_TRUE(search->text().isEmpty());
    EXPECT_FALSE(reset->isEnabled())
        << "after a reset there is nothing left to reset";
}

TEST(RoadmapFilterBar, ControlsAreKeyboardReachable) {
    Harness h;
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);

    // The row this replaced was sixteen tab stops. Collapsing it must not cost
    // keyboard access — the buttons take focus and the two filter ones open a
    // menu whose checkboxes are reachable with the arrow keys.
    for (const char *n : {"roadmap-filter-status-button",
                          "roadmap-filter-kind-button",
                          "roadmap-filter-reset-button"}) {
        QToolButton *b = btn(dlg, n);
        ASSERT_NE(b, nullptr) << n;
        EXPECT_EQ(b->focusPolicy(), Qt::StrongFocus)
            << n << " must be tab-reachable";
    }
    EXPECT_NE(btn(dlg, "roadmap-filter-status-button")->menu(), nullptr);
    EXPECT_NE(btn(dlg, "roadmap-filter-kind-button")->menu(), nullptr);
    EXPECT_EQ(btn(dlg, "roadmap-filter-reset-button")->menu(), nullptr)
        << "reset is an action, not a popup";
}

// ANTS-6647 — the checkboxes live in popup menus, which are other windows, so
// Tab walks the buttons that stand in for them. The next widget Tab reaches
// after each control is the next one along the row, in reading order.
TEST(RoadmapFilterBar, TabWalksTheFilterRowInReadingOrder) {
    Harness h;
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);

    const auto nextTabStop = [](QWidget *from) -> QWidget * {
        for (QWidget *w = from->nextInFocusChain(); w && w != from;
             w = w->nextInFocusChain())
            if (w->focusPolicy() & Qt::TabFocus) return w;
        return nullptr;
    };
    const QList<QWidget *> order = {
        dlg.findChild<QLineEdit *>(QStringLiteral("roadmap-search-box")),
        dlg.findChild<QComboBox *>(QStringLiteral("roadmap-density-combo")),
        btn(dlg, "roadmap-toc-toggle-button"),
        btn(dlg, "roadmap-filter-status-button"),
        btn(dlg, "roadmap-filter-kind-button"),
        btn(dlg, "roadmap-filter-reset-button"),
        dlg.findChild<QListWidget *>(QStringLiteral("roadmap-toc")),
    };
    for (QWidget *w : order) ASSERT_NE(w, nullptr);
    for (int i = 1; i < order.size(); ++i)
        EXPECT_EQ(nextTabStop(order[i - 1]), order[i])
            << "Tab from " << order[i - 1]->objectName().toStdString()
            << " should reach " << order[i]->objectName().toStdString();
}

// ANTS-6647 — Reset View asks for a second click within three seconds. A
// timeout left from an earlier arm must not disarm a later one, or the
// confirming click is taken as a first click.
TEST(RoadmapFilterBar, ReArmedResetViewStaysArmedForItsOwnWindow) {
    Harness h;
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
    auto *reset = dlg.findChild<QPushButton *>(QStringLiteral("roadmap-reset-button"));
    ASSERT_NE(reset, nullptr);
    const auto pump = [](int ms) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) QCoreApplication::processEvents();
    };
    const QString atRest = reset->text();
    // Three seconds in the product; shortened on the button's own timer.
    QTimer *disarm = reset->findChild<QTimer *>();
    ASSERT_NE(disarm, nullptr);
    ASSERT_EQ(disarm->interval(), 3000);
    disarm->setInterval(1200);

    reset->click();                       // arm at t = 0
    ASSERT_NE(reset->text(), atRest) << "the first click must arm";
    pump(600);
    reset->click();                       // confirm
    ASSERT_EQ(reset->text(), atRest) << "the second click must confirm";
    reset->click();                       // arm again at t = 0.6 s
    pump(750);                            // t = 1.35 s: the first window is past
    EXPECT_NE(reset->text(), atRest)
        << "the first arm's timeout disarmed the second arm early";
    pump(750);                            // t = 2.1 s: the second window is past
    EXPECT_EQ(reset->text(), atRest) << "the armed button never disarmed";
}

namespace {
// The tab order the dialog's Preset enum fixes: Full, History, Current, Next,
// Far Future, Custom.
constexpr int kFarFutureTab = 4;
constexpr int kCustomTab    = 5;
constexpr int kFullTab      = 0;
}  // namespace

// Reported 2026-09-29: filters set on Custom were replaced by Far Future's on a
// round trip through that tab, and the Kind set followed every tab. Each tab
// now owns its Status and Kind filters.
TEST(RoadmapFilterBar, EachTabKeepsItsOwnFilters) {
    Harness h;
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
    QTabBar *tabs = dlg.findChild<QTabBar *>();
    ASSERT_NE(tabs, nullptr);

    tabs->setCurrentIndex(kCustomTab);
    box(dlg, "roadmap-filter-done")->setChecked(false);
    box(dlg, "roadmap-filter-kind-fix")->setChecked(true);
    ASSERT_EQ(tabs->currentIndex(), kCustomTab);

    tabs->setCurrentIndex(kFarFutureTab);
    EXPECT_FALSE(box(dlg, "roadmap-filter-kind-fix")->isChecked())
        << "Custom's Kind filter followed the user onto Far Future";
    EXPECT_TRUE(box(dlg, "roadmap-filter-considered")->isChecked());
    EXPECT_FALSE(box(dlg, "roadmap-filter-planned")->isChecked())
        << "Far Future shows its own statuses";

    tabs->setCurrentIndex(kCustomTab);
    EXPECT_FALSE(box(dlg, "roadmap-filter-done")->isChecked())
        << "Custom lost its own Status filter";
    EXPECT_TRUE(box(dlg, "roadmap-filter-planned")->isChecked())
        << "Far Future's statuses were carried onto Custom";
    EXPECT_TRUE(box(dlg, "roadmap-filter-kind-fix")->isChecked())
        << "Custom lost its own Kind filter";
}

// A filter changed on a named tab belongs to that tab: the tab stays, the
// change is still there on return, and no other tab sees it.
TEST(RoadmapFilterBar, AFilterChangedOnANamedTabStaysOnThatTab) {
    Harness h;
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
    QTabBar *tabs = dlg.findChild<QTabBar *>();
    ASSERT_NE(tabs, nullptr);

    tabs->setCurrentIndex(kFarFutureTab);
    box(dlg, "roadmap-filter-kind-doc")->setChecked(true);
    box(dlg, "roadmap-filter-planned")->setChecked(true);
    EXPECT_EQ(tabs->currentIndex(), kFarFutureTab)
        << "changing a filter moved the user to another tab";

    tabs->setCurrentIndex(kFullTab);
    EXPECT_FALSE(box(dlg, "roadmap-filter-kind-doc")->isChecked());
    tabs->setCurrentIndex(kCustomTab);
    EXPECT_FALSE(box(dlg, "roadmap-filter-kind-doc")->isChecked());

    tabs->setCurrentIndex(kFarFutureTab);
    EXPECT_TRUE(box(dlg, "roadmap-filter-kind-doc")->isChecked());
    EXPECT_TRUE(box(dlg, "roadmap-filter-planned")->isChecked());

    // Reset puts THIS tab back to its own defaults, not to "show everything".
    btn(dlg, "roadmap-filter-reset-button")->click();
    EXPECT_FALSE(box(dlg, "roadmap-filter-kind-doc")->isChecked());
    EXPECT_FALSE(box(dlg, "roadmap-filter-planned")->isChecked());
    EXPECT_TRUE(box(dlg, "roadmap-filter-considered")->isChecked());
    EXPECT_FALSE(btn(dlg, "roadmap-filter-reset-button")->isEnabled())
        << "a tab at its defaults has nothing to reset";
}

// Filters are remembered per project: reopening the dialog on one roadmap
// brings back its last tab and that tab's filters, and another project's
// roadmap is untouched by them. Keyed by the roadmap's path (user request
// 2026-09-29: "link it to the cwd").
TEST(RoadmapFilterBar, FiltersAreRememberedPerProject) {
    Harness h;
    const QString other = h.dir.filePath(QStringLiteral("other/ROADMAP.md"));
    QDir().mkpath(QFileInfo(other).path());
    {
        QFile f(other);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(kFixture);
    }
    {
        Config cfg;
        RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
        dlg.findChild<QTabBar *>()->setCurrentIndex(kFarFutureTab);
        box(dlg, "roadmap-filter-kind-doc")->setChecked(true);
    }
    {
        Config cfg;   // a fresh read of the saved file, as after a relaunch
        RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
        EXPECT_EQ(dlg.findChild<QTabBar *>()->currentIndex(), kFarFutureTab)
            << "the project's last tab was not restored";
        EXPECT_TRUE(box(dlg, "roadmap-filter-kind-doc")->isChecked())
            << "the tab's Kind filter was not restored";
    }
    {
        Config cfg;
        RoadmapDialog dlg(other, QStringLiteral("light"), nullptr, &cfg);
        EXPECT_EQ(dlg.findChild<QTabBar *>()->currentIndex(), kFullTab)
            << "another project took this one's tab";
        EXPECT_FALSE(box(dlg, "roadmap-filter-kind-doc")->isChecked())
            << "another project took this one's filters";
    }
}

// ANTS-5214 — what is open is remembered per project too. A section opened
// in one project's roadmap is open when that project is reopened, and stays
// closed in another project's roadmap that has a section of the same name.
TEST(RoadmapFilterBar, OpenSectionsAreRememberedPerProject) {
    Harness h;
    const QString other = h.dir.filePath(QStringLiteral("other/ROADMAP.md"));
    QDir().mkpath(QFileInfo(other).path());
    {
        QFile f(other);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(kFixture);
    }
    // A click re-renders after the dialog's debounce, so let it fire.
    const auto visible = [](RoadmapDialog &dlg) {
        return dlg.findChild<QTextBrowser *>()->toPlainText().contains(
            QStringLiteral("A planned thing"));
    };
    // Waits for the items to appear.
    const auto shows = [&visible](RoadmapDialog &dlg) {
        QElapsedTimer t;
        t.start();
        while (!visible(dlg) && t.elapsed() < 5000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        return visible(dlg);
    };
    // Twice the debounce, for the cases where nothing should appear.
    const auto showsAfterSettling = [&visible](RoadmapDialog &dlg) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 400)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        return visible(dlg);
    };
    {
        Config cfg;
        RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
        ASSERT_FALSE(showsAfterSettling(dlg))
            << "fixture: the section starts closed";
        emit dlg.findChild<QTextBrowser *>()->anchorClicked(
            QUrl(QStringLiteral("ants://expand-section/now")));
        ASSERT_TRUE(shows(dlg)) << "opening the section did not show its items";
        dlg.close();
    }
    {
        Config cfg;   // a fresh read of the saved file, as after a relaunch
        RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
        EXPECT_TRUE(shows(dlg)) << "the project's open section was not restored";
        dlg.close();
    }
    {
        Config cfg;
        RoadmapDialog dlg(other, QStringLiteral("light"), nullptr, &cfg);
        EXPECT_FALSE(showsAfterSettling(dlg))
            << "another project's same-named section opened with this one's";
        dlg.close();
    }
}

// ANTS-6541 — Esc and the title-bar × close through reject(), which never
// reaches closeEvent. The open cards must still be saved.
TEST(RoadmapFilterBar, Ants6541RejectSavesTheOpenCards) {
    Harness h;
    Config cfg;
    const QString key = QFileInfo(h.path).canonicalFilePath();
    {
        RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
        dlg.show();
        QCoreApplication::processEvents();
        auto *browser = dlg.findChild<QTextBrowser *>();
        ASSERT_NE(browser, nullptr);
        emit browser->anchorClicked(QUrl(QStringLiteral("ants://expand/ANTS-0001")));
        dlg.reject();
    }
    const QJsonArray open =
        cfg.roadmapViewState(key).value(QStringLiteral("expanded_items")).toArray();
    EXPECT_TRUE(open.contains(QStringLiteral("ANTS-0001")))
        << "the card opened before Esc was not saved";
}

// ANTS-1235 / ANTS-6908 — the words a sighted user and a screen reader get on
// each status box. They come from one table now, so this reads the live
// widgets rather than the source lines that used to spell each one out.
TEST(RoadmapFilterBar, StatusBoxesKeepTheirWords) {
    Harness h;
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);

    struct Want { const char *name, *text, *a11y; };
    const Want want[] = {
        {"roadmap-filter-done", "✅ Shipped", "Show shipped items"},
        {"roadmap-filter-in-progress", "🚧 In progress", "Show in-progress items"},
        {"roadmap-filter-planned", "📋 Planned", "Show planned items"},
        {"roadmap-filter-considered", "💭 Considered", "Show considered items"},
        {"roadmap-filter-dropped", "🚫 Dropped", "Show dropped items"},
        {"roadmap-filter-current", "Currently being tackled",
         "Show only items currently being worked on"},
    };
    for (const Want &w : want) {
        QCheckBox *cb = box(dlg, w.name);
        ASSERT_NE(cb, nullptr) << w.name;
        EXPECT_EQ(cb->text(), QString::fromUtf8(w.text)) << w.name;
        EXPECT_EQ(cb->accessibleName(), QString::fromUtf8(w.a11y)) << w.name;
    }
}

// ANTS-8014. The desktop palette here is light, as in the AppImage, so a
// button the stylesheet misses draws light on a dark dialog.
TEST(RoadmapFilterBar, ButtonsFollowTheThemeNotTheDesktopPalette) {
    Harness h;
    Config cfg;
    const ants_test::AppSheet sheet;
    ASSERT_GT(QApplication::palette().color(QPalette::Button).lightness(), 128);
    RoadmapDialog dlg(h.path, QStringLiteral("Dark"), nullptr, &cfg);
    dlg.show();
    QCoreApplication::processEvents();
    for (const char *n : {"roadmap-toc-toggle-button", "roadmap-filter-status-button",
                          "roadmap-filter-kind-button", "roadmap-filter-reset-button"}) {
        QToolButton *b = btn(dlg, n);
        ASSERT_NE(b, nullptr) << n;
        const QImage img = b->grab().toImage();
        // Inside the left edge, clear of the border and the text.
        const QColor back = img.pixelColor(4, img.height() / 2);
        EXPECT_LT(back.lightness(), 100) << n << " draws " << back.name().toStdString();
    }
    // The window's own title buttons are QToolButtons too, and keep their size.
    const QList<TitleBar *> bars = dlg.findChildren<TitleBar *>();
    ASSERT_EQ(bars.size(), 1);
    const QList<QToolButton *> title = bars.first()->findChildren<QToolButton *>();
    ASSERT_FALSE(title.isEmpty());
    for (const QToolButton *b : title) EXPECT_EQ(b->size(), QSize(32, 28));
}
