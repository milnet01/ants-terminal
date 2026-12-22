// Feature-conformance test for tests/features/roadmap_scroll_persistence/spec.md.
//
// Locks ANTS-1264 — Roadmap dialog scroll-position persistence (spec
// ANTS-1154 §4.5 / INV-13). Drives the pure resolver
// RoadmapDialog::resolveScrollAnchor against synthetic present-id /
// present-slug sets (the deterministic contract), and source-greps
// roadmapdialog.cpp for the capture-on-close / restore-on-show wiring.

#include "config.h"
#include "roadmapdialog.h"

#include "../../_support/xdg_guard.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QUrl>

#include <QSet>
#include <QString>

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

namespace {

using Anchor = RoadmapDialog::ScrollAnchor;
using Target = RoadmapDialog::ScrollTarget;

Anchor anchor(const QString &slug, const QString &id, int offset) {
    Anchor a;
    a.sectionSlug = slug;
    a.id = id;
    a.offsetPx = offset;
    return a;
}

// INV-1 — saved id present → Card with the saved offset preserved.
TEST(RoadmapScrollPersistence, Inv1CardHit) {
    const QSet<QString> ids{QStringLiteral("ANTS-9002"),
                            QStringLiteral("ANTS-9003")};
    const QSet<QString> slugs{QStringLiteral("features")};
    const Target t = RoadmapDialog::resolveScrollAnchor(
        anchor(QStringLiteral("features"), QStringLiteral("ANTS-9002"), 37),
        ids, slugs);
    EXPECT_EQ(t.kind, Target::Card);
    EXPECT_EQ(t.id, QStringLiteral("ANTS-9002"));
    EXPECT_EQ(t.offsetPx, 37);
}

// INV-2 — saved id gone but its section survives → Section (offset dropped).
TEST(RoadmapScrollPersistence, Inv2SectionFallback) {
    const QSet<QString> ids{QStringLiteral("ANTS-9003")};       // 9002 deleted
    const QSet<QString> slugs{QStringLiteral("features")};
    const Target t = RoadmapDialog::resolveScrollAnchor(
        anchor(QStringLiteral("features"), QStringLiteral("ANTS-9002"), 37),
        ids, slugs);
    EXPECT_EQ(t.kind, Target::Section);
    EXPECT_EQ(t.sectionSlug, QStringLiteral("features"));
}

// INV-3 — neither id nor section survives → Top.
TEST(RoadmapScrollPersistence, Inv3TopFallback) {
    const QSet<QString> ids{QStringLiteral("ANTS-9003")};
    const QSet<QString> slugs{QStringLiteral("other-section")};
    const Target t = RoadmapDialog::resolveScrollAnchor(
        anchor(QStringLiteral("features"), QStringLiteral("ANTS-9002"), 37),
        ids, slugs);
    EXPECT_EQ(t.kind, Target::Top);
}

// INV-4 — id and section both present → Card wins.
TEST(RoadmapScrollPersistence, Inv4CardPrecedence) {
    const QSet<QString> ids{QStringLiteral("ANTS-9002")};
    const QSet<QString> slugs{QStringLiteral("features")};
    const Target t = RoadmapDialog::resolveScrollAnchor(
        anchor(QStringLiteral("features"), QStringLiteral("ANTS-9002"), 5),
        ids, slugs);
    EXPECT_EQ(t.kind, Target::Card);
    EXPECT_EQ(t.id, QStringLiteral("ANTS-9002"));
}

// INV-5 — empty id + empty slug → Top, even if the present sets happen to
// carry an empty string (empty fields must never count as a hit).
TEST(RoadmapScrollPersistence, Inv5EmptyAnchorIsTop) {
    const QSet<QString> ids{QString()};
    const QSet<QString> slugs{QString()};
    const Target t = RoadmapDialog::resolveScrollAnchor(
        anchor(QString(), QString(), 0), ids, slugs);
    EXPECT_EQ(t.kind, Target::Top);
}

// INV-6 — capture-on-close + restore-on-show wiring, round-tripping through
// the project's view state (ANTS-5214; Config::roadmapScrollAnchors is only
// the one-time seed now). Source-grep so a future refactor that drops
// either half trips the test rather than silently disabling the feature.
TEST(RoadmapScrollPersistence, Inv6SourceWiring) {
    const std::string src = ants_test::slurpFile(ROADMAPDIALOG_CPP);
    ASSERT_FALSE(src.empty()) << "could not read roadmapdialog.cpp";
    auto has = [&](const char *needle) {
        return src.find(needle) != std::string::npos;
    };
    // Each call inside the function that must make it: a whole-file search
    // is met by the definitions alone.
    const std::string code = ants_test::stripComments(src);
    auto bodyHas = [&code](const char *function, const char *call) {
        return ants_test::slurpFunctionBody(code, function).find(call)
               != std::string::npos;
    };
    EXPECT_TRUE(bodyHas("void RoadmapDialog::done(", "persistOnClose()"))
        << "done() must persist on close";
    EXPECT_TRUE(bodyHas("void RoadmapDialog::closeEvent(", "persistOnClose()"))
        << "closeEvent must persist on close";
    EXPECT_TRUE(bodyHas("void RoadmapDialog::persistOnClose(", "captureScrollAnchor()"))
        << "closing must capture the scroll anchor";
    EXPECT_TRUE(bodyHas("void RoadmapDialog::showEvent(", "restoreScrollAnchor()"))
        << "showEvent must restore the scroll anchor";
    EXPECT_TRUE(has("void RoadmapDialog::showEvent"))
        << "a showEvent override is required for first-show restore";
    EXPECT_TRUE(has("state[QLatin1String(\"scroll\")]"))
        << "saveViewState must persist the scroll anchors per project";
    EXPECT_TRUE(has("state.value(QLatin1String(\"scroll\"))"))
        << "the ctor must restore the project's scroll anchors";
    EXPECT_FALSE(has("setRoadmapScrollAnchors"))
        << "the global anchors are a read-only seed (ANTS-5214)";
}

// INV-7 — end to end (ANTS-7916): the rendered page carries the card anchors, so
// closing a scrolled dialog saves a card and its section, and reads nothing.
TEST(RoadmapScrollPersistence, Inv7ClosingAScrolledDialogSavesTheCard) {
    ants_test::XdgGuard guard;
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    guard.setTestMode(false);
    guard.setEnv("XDG_CONFIG_HOME", dir.filePath(QStringLiteral("config")).toUtf8());
    guard.setEnv("XDG_DATA_HOME", dir.filePath(QStringLiteral("data")).toUtf8());
    const QString path = dir.filePath(QStringLiteral("ROADMAP.md"));
    QByteArray md = "# ROADMAP\n\n## Now\n\n";
    for (int i = 1; i <= 80; ++i)
        md += "- 📋 [ANTS-" + QByteArray::number(9000 + i) + "] **Planned thing "
              + QByteArray::number(i) + ".**\n  Kind: fix.\n";
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        ASSERT_EQ(f.write(md), md.size());
    }

    Config cfg;
    RoadmapDialog dlg(path, QStringLiteral("light"), nullptr, &cfg);
    dlg.resize(900, 500);
    dlg.show();
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 600)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    auto *viewer = dlg.findChild<QTextBrowser *>();
    ASSERT_NE(viewer, nullptr);
    // Sections start collapsed: open "now" the way a click on its heading does,
    // then let the debounced rebuild render its cards.
    emit viewer->anchorClicked(QUrl(QStringLiteral("ants://expand-section/now")));
    t.restart();
    while (t.elapsed() < 800)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    auto *vbar = viewer->verticalScrollBar();
    ASSERT_GT(vbar->maximum(), 0) << "80 cards did not overflow the viewport";
    vbar->setValue(vbar->maximum() / 2);

    const int reads = dlg.sourceReadsForTest();
    dlg.done(QDialog::Accepted);
    EXPECT_EQ(dlg.sourceReadsForTest(), reads) << "closing re-read the roadmap";

    const QJsonObject state =
        cfg.roadmapViewState(QFileInfo(path).canonicalFilePath());
    const QJsonObject scroll = state.value(QStringLiteral("scroll")).toObject();
    ASSERT_FALSE(scroll.isEmpty()) << "closing saved no scroll anchor";
    const QJsonObject a = scroll.begin()->toObject();
    EXPECT_TRUE(a.value(QStringLiteral("id")).toString().startsWith(QStringLiteral("ANTS-9")))
        << "the saved anchor names no card";
    EXPECT_EQ(a.value(QStringLiteral("slug")).toString(), QStringLiteral("now"));
}

}  // namespace
