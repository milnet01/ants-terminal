// The roadmap dialog's rebuild reads only what moved, and says when it cannot
// read — see spec.md. ANTS-5088.

#include "config.h"
#include "roadmapdialog.h"

#include "../../_support/xdg_guard.h"
#include "support/testspawn.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QCheckBox>
#include <QDir>
#include <QFileInfo>
#include <QLineEdit>
#include <QListWidget>
#include <QSignalBlocker>
#include <QMetaObject>
#include <QProcess>
#include <QRegularExpression>
#include <QString>
#include <QTemporaryDir>
#include <QTextBrowser>

#include <gtest/gtest.h>

namespace {

const char *kRoadmap =
    "# ROADMAP\n"
    "\n"
    "## Now\n"
    "\n"
    "- 📋 [ANTS-0001] **A planned thing.**\n"
    "  Kind: fix.\n";

// Both XDG roots go to the temp dir: the dialog opens the roadmap store, and
// the store's default path would otherwise be the machine's real one.
struct Harness {
    ants_test::XdgGuard guard;
    QTemporaryDir       dir;
    QString             path;

    Harness() {
        guard.setTestMode(false);
        guard.setEnv("XDG_CONFIG_HOME", dir.filePath(QStringLiteral("config")).toUtf8());
        guard.setEnv("XDG_DATA_HOME", dir.filePath(QStringLiteral("data")).toUtf8());
        path = dir.filePath(QStringLiteral("ROADMAP.md"));
    }
    bool write(const QString &file, const QByteArray &bytes) const {
        QFile f(dir.filePath(file));
        return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
    }
};

template <typename Pred>
bool spinUntil(Pred p, int budgetMs = 30000) {
    QElapsedTimer t;
    t.start();
    while (!p() && t.elapsed() < budgetMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    return p();
}

// Let construction's own work settle: the first rebuild, the git runs it
// starts, and the debounced re-render their answers schedule.
void settle(RoadmapDialog &dlg) {
    spinUntil([&] {
        return !dlg.recentCommitsInFlight() && !dlg.lastTouchBlameInFlight();
    });
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 400)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
}

void rebuild(RoadmapDialog &dlg) {
    ASSERT_TRUE(QMetaObject::invokeMethod(&dlg, "rebuild", Qt::DirectConnection));
}

// Type into the search box and render, without the box's own debounce.
void search(RoadmapDialog &dlg, const char *text) {
    auto *box = dlg.findChild<QLineEdit *>(QStringLiteral("roadmap-search-box"));
    ASSERT_NE(box, nullptr);
    {
        const QSignalBlocker quiet(box);
        box->setText(QString::fromUtf8(text));
    }
    rebuild(dlg);
}

QString shownText(RoadmapDialog &dlg) {
    auto *viewer = dlg.findChild<QTextBrowser *>();
    return viewer ? viewer->toPlainText() : QString();
}

bool gitAvailable() {
    QProcess p;
    p.start(QStringLiteral("git"), {QStringLiteral("--version")});
    return ants_test::waitForHelper(p) && p.exitCode() == 0;
}

bool git(const QString &dir, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(QStringLiteral("git"), args);
    return p.waitForStarted(2000) && p.waitForFinished(15000) && p.exitCode() == 0;
}

}  // namespace

// INV-1
TEST(RoadmapDialogRebuildCost, OversizedLiveRoadmapIsReported) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("ROADMAP.md"));
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Roadmap\n");
        ASSERT_TRUE(f.resize(qint64{64} * 1024 * 1024 + 1));   // sparse
    }
    QString err;
    const QString md = RoadmapDialog::loadMarkdown(path, false, &err);
    EXPECT_TRUE(md.isEmpty()) << "an oversized roadmap was returned cut short";
    EXPECT_TRUE(err.contains(path)) << "no report names the file: " << err.toStdString();
}

// INV-2
TEST(RoadmapDialogRebuildCost, UnreadableLiveRoadmapIsReported) {
    Harness h;
    QString err;
    const QString md = RoadmapDialog::loadMarkdown(h.path, false, &err);
    EXPECT_TRUE(md.isEmpty());
    EXPECT_TRUE(err.contains(h.path)) << "no report names the file";

    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
    auto *viewer = dlg.findChild<QTextBrowser *>();
    ASSERT_NE(viewer, nullptr);
    const QString shown = viewer->toPlainText();
    EXPECT_TRUE(shown.contains(QStringLiteral("Could not read this roadmap.")))
        << "a missing roadmap rendered as: " << shown.toStdString();
    EXPECT_TRUE(shown.contains(h.path));
}

// INV-3
TEST(RoadmapDialogRebuildCost, SourceIsReadOncePerChange) {
    Harness h;
    ASSERT_TRUE(h.write(QStringLiteral("ROADMAP.md"), kRoadmap));
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
    settle(dlg);

    const int before = dlg.sourceReadsForTest();
    ASSERT_GE(before, 1) << "construction never read the roadmap";
    rebuild(dlg);
    rebuild(dlg);
    EXPECT_EQ(dlg.sourceReadsForTest(), before)
        << "a rebuild with nothing changed re-read the roadmap";

    // A different size moves the stamp whatever the clock's resolution.
    ASSERT_TRUE(h.write(QStringLiteral("ROADMAP.md"),
                        QByteArray(kRoadmap) + "\n## Later\n"));
    rebuild(dlg);
    EXPECT_EQ(dlg.sourceReadsForTest(), before + 1)
        << "a changed roadmap was not re-read";
}

// INV-4
TEST(RoadmapDialogRebuildCost, UndatedChangelogIsParsedOnce) {
    Harness h;
    ASSERT_TRUE(h.write(QStringLiteral("ROADMAP.md"), kRoadmap));
    ASSERT_TRUE(h.write(QStringLiteral("CHANGELOG.md"),
                        "# Changelog\n\n## [Unreleased]\n\n- Something.\n"));
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
    settle(dlg);

    const int before = dlg.shippedDateParsesForTest();
    ASSERT_GE(before, 1);
    rebuild(dlg);
    rebuild(dlg);
    EXPECT_EQ(dlg.shippedDateParsesForTest(), before)
        << "a CHANGELOG with no dated release was re-parsed per rebuild";
}

// INV-7
TEST(RoadmapDialogRebuildCost, SearchAndClearReadEachVariantOnce) {
    Harness h;
    ASSERT_TRUE(h.write(QStringLiteral("ROADMAP.md"), kRoadmap));
    ASSERT_TRUE(QDir(h.dir.path()).mkpath(QStringLiteral("docs/roadmap")));
    ASSERT_TRUE(h.write(QStringLiteral("docs/roadmap/0.1.md"),
                        "# Archive\n\n## Archived release\n\n"
                        "- ✅ [ANTS-0009] **An archived thing.**\n  Kind: fix.\n"));
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
    settle(dlg);

    const int before = dlg.sourceReadsForTest();
    search(dlg, "thing");
    ASSERT_TRUE(shownText(dlg).contains(QStringLiteral("Archived release")))
        << "a search did not bring in the archives, so this test proves nothing";
    EXPECT_EQ(dlg.sourceReadsForTest(), before + 1);

    search(dlg, "");
    EXPECT_EQ(dlg.sourceReadsForTest(), before + 1)
        << "clearing the search re-read the live roadmap";
    EXPECT_FALSE(shownText(dlg).contains(QStringLiteral("Archived release")))
        << "the cleared search still shows the archives";

    search(dlg, "thing");
    EXPECT_EQ(dlg.sourceReadsForTest(), before + 1)
        << "searching again re-read the archives";
}

// INV-8
TEST(RoadmapDialogRebuildCost, FilterTogglesReuseTheSourceWalk) {
    Harness h;
    ASSERT_TRUE(h.write(QStringLiteral("ROADMAP.md"),
                        QByteArray(kRoadmap)
                            + "\n## Done\n\n- ✅ [ANTS-0002] **A shipped thing.**\n"
                              "  Kind: fix.\n"));
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
    settle(dlg);
    auto *done = dlg.findChild<QCheckBox *>(QStringLiteral("roadmap-filter-done"));
    ASSERT_NE(done, nullptr);
    auto *toc = dlg.findChild<QListWidget *>(QStringLiteral("roadmap-toc"));
    ASSERT_NE(toc, nullptr);
    ASSERT_GT(toc->count(), 0);

    const int tocBefore = dlg.tocFillsForTest();
    const int prepBefore = dlg.sourcePrepsForTest();
    ASSERT_GE(prepBefore, 1) << "construction's render built no source walk";
    const QString shown = shownText(dlg);
    done->setChecked(!done->isChecked());
    rebuild(dlg);
    ASSERT_NE(shownText(dlg), shown) << "the toggle changed nothing on screen";
    done->setChecked(!done->isChecked());
    rebuild(dlg);
    EXPECT_EQ(dlg.tocFillsForTest(), tocBefore)
        << "a filter toggle refilled the contents pane from an unchanged source";
    EXPECT_EQ(dlg.sourcePrepsForTest(), prepBefore)
        << "a filter toggle walked the unchanged source again";
    EXPECT_GT(toc->count(), 0);

    // Positive control: a changed source does refill it.
    ASSERT_TRUE(h.write(QStringLiteral("ROADMAP.md"),
                        QByteArray(kRoadmap) + "\n## Later\n"));
    rebuild(dlg);
    EXPECT_EQ(dlg.tocFillsForTest(), tocBefore + 1);
    EXPECT_EQ(dlg.sourcePrepsForTest(), prepBefore + 1);
}

// INV-5
TEST(RoadmapDialogRebuildCost, RecentCommitsDoNotBlock) {
    if (!gitAvailable()) GTEST_SKIP() << "git not on PATH";
    Harness h;
    ASSERT_TRUE(h.write(QStringLiteral("ROADMAP.md"), kRoadmap));
    const QString d = h.dir.path();
    ASSERT_TRUE(git(d, {QStringLiteral("init"), QStringLiteral("-q")}));
    ASSERT_TRUE(git(d, {QStringLiteral("config"), QStringLiteral("user.email"),
                        QStringLiteral("t@example.invalid")}));
    ASSERT_TRUE(git(d, {QStringLiteral("config"), QStringLiteral("user.name"),
                        QStringLiteral("Test")}));
    ASSERT_TRUE(git(d, {QStringLiteral("config"), QStringLiteral("commit.gpgsign"),
                        QStringLiteral("false")}));
    ASSERT_TRUE(git(d, {QStringLiteral("add"), QStringLiteral("ROADMAP.md")}));
    ASSERT_TRUE(git(d, {QStringLiteral("commit"), QStringLiteral("-q"),
                        QStringLiteral("-m"), QStringLiteral("fixture subject")}));

    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
    // Structural, not a stopwatch: a synchronous `git log` would have the
    // subject in hand by the time the constructor's rebuild returned.
    EXPECT_TRUE(dlg.recentCommitSubjects().isEmpty())
        << "construction returned with the git log answer already in hand";
    EXPECT_TRUE(dlg.recentCommitsInFlight()) << "no git log was dispatched";

    ASSERT_TRUE(spinUntil([&] { return !dlg.recentCommitSubjects().isEmpty(); }))
        << "the git log never produced a subject";
    EXPECT_TRUE(dlg.recentCommitSubjects().contains(QStringLiteral("fixture subject")));
}

// INV-6
TEST(RoadmapDialogRebuildCost, CurrentWorkTintFollowsToolUse) {
    QFile src(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
              + QStringLiteral("/../../../src/roadmapdialog.cpp"));
    ASSERT_TRUE(src.open(QIODevice::ReadOnly | QIODevice::Text));
    EXPECT_FALSE(QString::fromUtf8(src.readAll())
                     .contains(QStringLiteral("rgba(229,194,74")))
        << "the tint repeats the ToolUse colour as a literal";

    const QString html = RoadmapDialog::renderCardsHtml(
        QString::fromUtf8(kRoadmap), RoadmapDialog::ShowPlanned, {},
        QStringLiteral("light"));
    EXPECT_TRUE(html.contains(QStringLiteral(".rm-cur{background:rgba(229,194,74,0.08);}")))
        << "the rendered tint changed";
}

// INV-9 (ANTS-7341)
TEST(RoadmapDialogRebuildCost, CurrentMatchesWorkedOutOncePerSignalSet) {
    Harness h;
    ASSERT_TRUE(h.write(QStringLiteral("ROADMAP.md"), kRoadmap));
    ASSERT_TRUE(h.write(QStringLiteral("CHANGELOG.md"),
                        "# Changelog\n\n## [Unreleased]\n\n- Something else shipped.\n"));
    Config cfg;
    RoadmapDialog dlg(h.path, QStringLiteral("light"), nullptr, &cfg);
    settle(dlg);
    const int before = dlg.currentFlagBuildsForTest();
    ASSERT_GE(before, 1) << "the first render matched nothing";
    rebuild(dlg);
    rebuild(dlg);
    EXPECT_EQ(dlg.currentFlagBuildsForTest(), before)
        << "a rebuild with the same read and signals matched every record again";

    // A new [Unreleased] line is a new signal set: matched once more.
    ASSERT_TRUE(h.write(QStringLiteral("CHANGELOG.md"),
                        "# Changelog\n\n## [Unreleased]\n\n- Something else shipped.\n"
                        "- A planned thing is in progress.\n"));
    rebuild(dlg);
    EXPECT_EQ(dlg.currentFlagBuildsForTest(), before + 1);
}

namespace {
const QRegularExpression kCardRow(QStringLiteral("<tr class=\"rm-card[ \"]"));
const QString kTinted = QStringLiteral("class=\"rm-card rm-current");
}  // namespace

// INV-10 (ANTS-7341)
TEST(RoadmapDialogRebuildCost, RenderLooksUpTheCurrentMatches) {
    // A prose headline: the match reads the start of a body, past any bold.
    const QString md = QStringLiteral(
        "# ROADMAP\n\n## Now\n\n- 📋 [ANTS-0001] Teach the dialog to wrap long headlines.\n");
    RoadmapDialog::CardRenderOptions opts;
    opts.bullets = RoadmapDialog::parseBullets(md);
    ASSERT_EQ(opts.bullets->size(), 1);
    for (const auto &rec : *opts.bullets) opts.expandedSections.insert(rec.sectionSlug);
    const QStringList signalList{opts.bullets->first().body};
    const unsigned filter = RoadmapDialog::ShowPlanned | RoadmapDialog::ShowCurrent;
    const auto render = [&](const RoadmapDialog::CardRenderOptions &o) {
        return RoadmapDialog::renderCardsHtml(md, filter, signalList, QStringLiteral("light"),
                                              RoadmapDialog::SortOrder::Document, {}, {}, o);
    };
    RoadmapDialog::CardRenderOptions unaided = opts;
    unaided.bullets.reset();
    const QString worked = render(unaided);
    ASSERT_TRUE(worked.contains(kTinted)) << "the fixture's card must match its signal";

    const QVector<bool> flags = RoadmapDialog::currentFlags(*opts.bullets, signalList);
    opts.current = &flags;
    EXPECT_EQ(render(opts), worked) << "the looked-up matches render differently";

    const QVector<bool> none(flags.size(), false);
    opts.current = &none;
    EXPECT_FALSE(render(opts).contains(kTinted)) << "the render did not use the matches given";

    const QVector<bool> wrongSize(flags.size() + 1, false);
    opts.current = &wrongSize;
    EXPECT_EQ(render(opts), worked) << "matches for other records were used";
}

// INV-11 (ANTS-7341)
TEST(RoadmapDialogRebuildCost, PlainSearchMatchesFieldsAndAcrossThem) {
    const QString md = QStringLiteral(
        "# ROADMAP\n\n## Now\n\n- 📋 [ANTS-0001] **A planned thing.**\n"
        "  **Layman:** Plain words here.\n  Kind: fix.\n");
    RoadmapDialog::CardRenderOptions opts;
    opts.bullets = RoadmapDialog::parseBullets(md);
    ASSERT_EQ(opts.bullets->size(), 1);
    ASSERT_EQ(opts.bullets->first().layman, QStringLiteral("Plain words here"));
    for (const auto &rec : *opts.bullets) opts.expandedSections.insert(rec.sectionSlug);
    const auto shown = [&](const char *predicate) {
        return RoadmapDialog::renderCardsHtml(md, RoadmapDialog::ShowPlanned, {},
                                              QStringLiteral("light"),
                                              RoadmapDialog::SortOrder::Document,
                                              QString::fromUtf8(predicate), {}, opts)
            .count(kCardRow);
    };
    EXPECT_EQ(shown("WORDS"), 1) << "a word in one field, any case";
    EXPECT_EQ(shown("thing. plain"), 1) << "a match across the headline and the layman";
    EXPECT_EQ(shown("absent"), 0);
}
