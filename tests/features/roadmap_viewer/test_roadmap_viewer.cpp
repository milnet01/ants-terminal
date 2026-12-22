// Feature-conformance test for tests/features/roadmap_viewer/spec.md.
//
// Asserts the contract for the status-bar Roadmap viewer:
//
//   INV-1 RoadmapDialog::renderCardsHtml exists as a static method.
//   INV-2 Filter behaviour — toggling each emoji filter flips the
//         expected category (cards, every section open; ANTS-1263).
//   INV-3 All four legend emojis (✅ 📋 🚧 💭) are recognised in the
//         renderer; all five filter bits are referenced.
//   INV-4 Current-work highlight puts rm-current on the card row
//         when a signal phrase matches a bullet.
//   INV-5 Empty signal set means no rm-current row.
//   INV-6 MainWindow::refreshRoadmapButton hides the button when no
//         ROADMAP.md is present.
//   INV-7 RoadmapDialog::rebuild reuses the scroll-preservation
//         pattern (`maximum`, `qMin`, capture-before-setHtml).
//   INV-8 Case-insensitive filename probe (Qt::CaseInsensitive).
//   INV-9 MainWindow constructs an m_roadmapBtn and wires its clicked
//         signal to a slot.
//   INV-10 refreshStatusBarForActiveTab calls refreshRoadmapButton.
//   INV-11 extractToc returns headings in document order with
//          matching level, text, and `roadmap-toc-N` anchor.
//   INV-12 moved to roadmap_dialog_cards INV-27 (ANTS-1263).
//   INV-13 Dialog wires a TOC list (m_toc / objectName "roadmap-toc")
//          into a QSplitter and connects activation to scrollToAnchor.
//   INV-14 Close button connected directly via
//          QAbstractButton::clicked (not only via rejected()).
//
// INV-1 / INV-2 / INV-4 / INV-5 / INV-11 also drive the
// renderer behaviourally (link the source file directly, call the
// helper, assert HTML / TOC entries).
//
// Exit 0 = all assertions hold.

#include "roadmapdialog.h"

#include <QCoreApplication>

#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/srcregex.h"
#include "../../_support/roadmap_cards.h"
namespace {


bool contains(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

int fail(const char *label, const char *why) {
    ADD_FAILURE_AT(__FILE__, __LINE__) << "[" << label << "] " << why;
    return 1;
}

bool qcontains(const QString &hay, const char *needle) {
    return hay.contains(QString::fromUtf8(needle));
}

}  // namespace

static int runMain() {
    // QCoreApplication app(argc, argv);  // ANTS-1217: bundle_main creates the app

    const std::string header = ants_test::slurpFile(ROADMAPDIALOG_H);
    const std::string source = ants_test::slurpFile(ROADMAPDIALOG_CPP);
    const std::string mwHeader = ants_test::slurpFile(MAINWINDOW_H);
    const std::string mwSource = ants_test::slurpMainWindow();

    if (header.empty()) fail("INV-1", "roadmapdialog.h not readable");
    if (source.empty()) fail("INV-1", "roadmapdialog.cpp not readable");
    if (mwHeader.empty()) fail("INV-1", "mainwindow.h not readable");
    if (mwSource.empty()) fail("INV-1", "mainwindow.cpp not readable");

    // INV-1: helper signature
    if (!contains(header, "static QString renderCardsHtml"))
        fail("INV-1", "RoadmapDialog::renderCardsHtml static method missing");

    // INV-3: all four legend emojis present in the source
    const char *emojis[] = {"✅", "\U0001F4CB", "\U0001F6A7", "\U0001F4AD"};
    const char *names[] = {"done", "planned", "in-progress", "considered"};
    for (size_t i = 0; i < sizeof(emojis) / sizeof(emojis[0]); ++i) {
        if (!contains(source, emojis[i]))
            fail("INV-3", names[i]);
    }
    // All five filter bits
    const char *bits[] = {
        "ShowDone", "ShowPlanned", "ShowInProgress",
        "ShowConsidered", "ShowCurrent",
    };
    for (const char *b : bits) {
        if (!contains(header, b)) fail("INV-3", b);
        if (!contains(source, b)) fail("INV-3", b);
    }

    // INV-2: filter behaviour. Synthesize a 5-bullet input and assert
    // the renderer drops the right category each time.
    const QString sample = QStringLiteral(
        "## Section\n"
        "\n"
        "- ✅ **Done thing.** Body.\n"
        "- 📋 **Planned thing.** Body.\n"
        "- 🚧 **In-progress thing.** Body.\n"
        "- 💭 **Considered thing.** Body.\n");

    auto haveBullet = [&](unsigned filterBits, const char *needle) {
        QString out = ants_test::cardsAllOpen(sample, filterBits);
        return qcontains(out, needle);
    };

    // All filters on — every bullet renders.
    const unsigned allOn =
        RoadmapDialog::ShowDone | RoadmapDialog::ShowPlanned |
        RoadmapDialog::ShowInProgress | RoadmapDialog::ShowConsidered |
        RoadmapDialog::ShowCurrent;
    if (!haveBullet(allOn, "Done thing.")) fail("INV-2", "all-on missing Done");
    if (!haveBullet(allOn, "Planned thing.")) fail("INV-2", "all-on missing Planned");
    if (!haveBullet(allOn, "In-progress thing.")) fail("INV-2", "all-on missing InProgress");
    if (!haveBullet(allOn, "Considered thing.")) fail("INV-2", "all-on missing Considered");

    // Done off only — Done dropped, others kept.
    const unsigned noDone = allOn & ~RoadmapDialog::ShowDone;
    if (haveBullet(noDone, "Done thing.")) fail("INV-2", "ShowDone off didn't drop Done");
    if (!haveBullet(noDone, "Planned thing.")) fail("INV-2", "ShowDone off dropped Planned");

    // Planned off only.
    const unsigned noPlanned = allOn & ~RoadmapDialog::ShowPlanned;
    if (haveBullet(noPlanned, "Planned thing.")) fail("INV-2", "ShowPlanned off didn't drop Planned");
    if (!haveBullet(noPlanned, "Done thing.")) fail("INV-2", "ShowPlanned off dropped Done");

    // In-progress off only.
    const unsigned noInProg = allOn & ~RoadmapDialog::ShowInProgress;
    if (haveBullet(noInProg, "In-progress thing.")) fail("INV-2", "ShowInProgress off didn't drop InProgress");
    if (!haveBullet(noInProg, "Done thing.")) fail("INV-2", "ShowInProgress off dropped Done");

    // Considered off only.
    const unsigned noConsidered = allOn & ~RoadmapDialog::ShowConsidered;
    if (haveBullet(noConsidered, "Considered thing.")) fail("INV-2", "ShowConsidered off didn't drop Considered");
    if (!haveBullet(noConsidered, "Done thing.")) fail("INV-2", "ShowConsidered off dropped Done");

    // Everything off — nothing renders.
    if (haveBullet(0u, "Done thing.")) fail("INV-2", "all-off kept Done");

    // INV-4: current-work highlight. With an explicit signal phrase
    // matching the Done bullet, its card row carries rm-current.
    QStringList sigs;
    sigs << QStringLiteral("done thing");
    QString hl = ants_test::cardsAllOpen(sample, allOn, sigs);
    // On the matched card's own row, not anywhere in the page.
    {
        const qsizetype at = hl.indexOf(QStringLiteral("rm-current"));
        const qsizetype rowStart = at < 0 ? -1 : hl.lastIndexOf(QStringLiteral("<tr"), at);
        const qsizetype rowEnd = at < 0 ? -1 : hl.indexOf(QStringLiteral("</tr>"), at);
        if (rowStart < 0 || rowEnd < 0
            || !hl.mid(rowStart, rowEnd - rowStart)
                    .contains(QStringLiteral("Done thing.")))
            fail("INV-4", "rm-current is not on the matched card's row");
    }

    // INV-5: no signal phrases, no rm-current row. The stylesheet names
    // only .rm-cur and .rm-col-cur, so this matches applied rows alone.
    QString plain = ants_test::cardsAllOpen(sample, allOn);
    if (qcontains(plain, "rm-current"))
        fail("INV-5", "rm-current applied with no signal phrases");

    // Each check below reads the function or statement the spec names, with
    // comments stripped.
    const std::string code = ants_test::stripComments(source);
    const std::string mwCode = ants_test::stripComments(mwSource);

    // INV-6: refreshRoadmapButton hides the button on absence.
    const std::string refresh = ants_test::slurpFunctionBody(
        mwCode, "void MainWindow::refreshRoadmapButton()");
    if (!ants_test::srcSearch(refresh,
            R"(if \(found\.isEmpty\(\)\)\s*\{\s*m_roadmapBtn->hide\(\);)"))
        fail("INV-6", "refreshRoadmapButton does not hide the button when no roadmap is found");

    // INV-7: scroll-preservation triple, inside rebuild().
    const std::string rebuild = ants_test::slurpFunctionBody(
        code, "void RoadmapDialog::rebuild()");
    if (!contains(rebuild, "vbar->value()"))
        fail("INV-7", "rebuild() does not capture the vbar value");
    if (!contains(rebuild, "vbar->maximum()"))
        fail("INV-7", "rebuild() does not read the vbar maximum");
    if (!contains(rebuild, "vbar->setValue(qMin(saved, vbar->maximum()))"))
        fail("INV-7", "rebuild() does not restore the value clamped by qMin");

    // INV-8: case-insensitive filename probe.
    if (!contains(mwSource, "Qt::CaseInsensitive"))
        fail("INV-8", "Qt::CaseInsensitive not used in mainwindow probes");

    // INV-9: button construction + click wiring.
    if (!contains(mwSource, "m_roadmapBtn = new QPushButton"))
        fail("INV-9", "m_roadmapBtn not constructed");
    if (!contains(mwSource, "MainWindow::showRoadmapDialog"))
        fail("INV-9", "showRoadmapDialog slot missing");
    if (!ants_test::srcSearch(mwCode,
            R"(connect\(m_roadmapBtn,\s*&QPushButton::clicked,\s*this,\s*&MainWindow::showRoadmapDialog\))"))
        fail("INV-9", "m_roadmapBtn click does not open the roadmap dialog");

    // INV-10: refreshStatusBarForActiveTab calls refreshRoadmapButton.
    // Locate the function start and assert the call appears within it.
    const size_t fnStart = mwSource.find("void MainWindow::refreshStatusBarForActiveTab");
    if (fnStart == std::string::npos)
        fail("INV-10", "refreshStatusBarForActiveTab not found");
    const size_t fnEnd = mwSource.find("\nvoid MainWindow::", fnStart + 1);
    const std::string fnBody = mwSource.substr(
        fnStart, fnEnd == std::string::npos ? std::string::npos : fnEnd - fnStart);
    if (!contains(fnBody, "refreshRoadmapButton"))
        fail("INV-10", "refreshRoadmapButton not called from refreshStatusBarForActiveTab");

    // INV-11: extractToc returns headings with matching level/text/anchor.
    {
        const QString tocSample = QStringLiteral(
            "# Top heading\n"
            "Some prose.\n"
            "\n"
            "## Section A\n"
            "- bullet\n"
            "\n"
            "### Sub of A\n"
            "\n"
            "## Section B\n"
            "#### Deep one\n");
        const QVector<RoadmapDialog::TocEntry> toc =
            RoadmapDialog::extractToc(tocSample);
        if (toc.size() != 5)
            fail("INV-11", "expected 5 TOC entries");
        const int levels[] = {1, 2, 3, 2, 4};
        const char *texts[] = {
            "Top heading", "Section A", "Sub of A", "Section B", "Deep one"
        };
        for (int i = 0; i < 5; ++i) {
            if (toc[i].level != levels[i])
                fail("INV-11", "level mismatch");
            if (toc[i].text != QString::fromUtf8(texts[i]))
                fail("INV-11", "text mismatch");
            const QString want =
                QStringLiteral("roadmap-toc-%1").arg(i);
            if (toc[i].anchor != want)
                fail("INV-11", "anchor mismatch");
        }
    }

    // INV-12 moved (ANTS-1263): each heading's anchor matching its TOC
    // entry is roadmap_dialog_cards INV-27.

    // INV-13: TOC list widget wired into the dialog with scrollToAnchor.
    if (!contains(source, "roadmap-toc"))
        fail("INV-13", "roadmap-toc objectName missing");
    if (!contains(source, "QSplitter"))
        fail("INV-13", "QSplitter not used in dialog body");
    if (!contains(ants_test::regionBetween(code, "const auto jumpToEntry", "};"),
                  "scrollToAnchor")
        || !contains(code, "connect(m_toc, &QListWidget::itemClicked, this, jumpToEntry)"))
        fail("INV-13", "scrollToAnchor not invoked from the TOC handler");

    // INV-14: Close button is a plain QPushButton wired to close.
    // 0.7.50 retired QDialogButtonBox::Close — its role-dispatch path
    // dropped clicks on KWin/Wayland (per QTBUG-79126) even with the
    // direct clicked-on-button workaround that 0.7.43 added. Plain
    // QPushButton + clicked → QDialog::close mirrors the proven
    // bg-tasks pattern.
    // Match the constructor call shape so explanatory comments
    // mentioning the type don't false-positive the grep.
    if (contains(source, "new QDialogButtonBox"))
        fail("INV-14",
                    "QDialogButtonBox constructor still present — 0.7.50 "
                    "reverted to plain QPushButton because role-dispatch "
                    "dropped clicks on KWin/Wayland (QTBUG-79126)");
    if (!contains(source, "roadmap-close-button"))
        fail("INV-14", "roadmap-close-button objectName missing");
    if (!contains(code,
                  "connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);"))
        fail("INV-14",
                    "Close button must wire clicked() directly to "
                    "QDialog::close");

    std::puts("OK roadmap_viewer: 14/14 invariants");
    return 0;
}

TEST(RoadmapViewer, Main) {
    ASSERT_EQ(0, runMain());
}

// INV-15: prose is drawn as Markdown would draw it, so a comment or a `---`
// rule never shows as text. A comment-shaped string quoted inside a sentence
// is ordinary prose and stays.
TEST(RoadmapViewer, Inv15CommentsAndRulesAreNotProse) {
    const QString markdown = QStringLiteral(
        "<!-- ants-roadmap-format: 1 -->\n"
        "# Title\n"
        "\n"
        "Kept intro, naming `<!-- quoted -->` in a sentence.\n"
        "\n"
        "<!-- first line of a long note\n"
        "second line of the note\n"
        "-->\n"
        "\n"
        "---\n"
        "\n"
        "Kept after the note.\n");
    RoadmapDialog::CardRenderOptions opts;
    opts.activePreset = RoadmapDialog::Preset::Full;
    const std::string html = RoadmapDialog::renderCardsHtml(
        markdown, RoadmapDialog::filterFor(RoadmapDialog::Preset::Full), {},
        QStringLiteral("light"), RoadmapDialog::SortOrder::Document, QString(), {}, opts)
        .toStdString();

    EXPECT_EQ(html.find("ants-roadmap-format"), std::string::npos) << html;
    EXPECT_EQ(html.find("first line of a long note"), std::string::npos) << html;
    EXPECT_EQ(html.find("second line of the note"), std::string::npos) << html;
    EXPECT_EQ(html.find("<p>--&gt;</p>"), std::string::npos) << html;
    EXPECT_EQ(html.find("<p>---</p>"), std::string::npos) << html;
    EXPECT_NE(html.find("Kept intro"), std::string::npos) << html;
    EXPECT_NE(html.find("quoted"), std::string::npos) << html;
    EXPECT_NE(html.find("Kept after the note."), std::string::npos) << html;
}

// INV-17 (ANTS-7010): a heading or bullet inside a multi-line comment is
// skipped by every walk alike — the parser, the section index, the Contents
// pane and the cards view. Why this exists: only the cards view's prose
// branch knew about comments, so a commented-out `## Work` showed as a section,
// its bullet as a card, and the next real `## Work` slugged as `work-3`.
TEST(RoadmapViewer, Inv17HeadingsAndBulletsInCommentsAreSkipped) {
    const QString markdown = QStringLiteral(
        "<!-- ants-roadmap-format: 1 -->\n"
        "# Title\n"
        "\n"
        "## Work\n"
        "\n"
        "- 📋 [ANTS-9101] **Visible one.**\n"
        "\n"
        "<!-- an old plan, kept out of view\n"
        "## Work\n"
        "\n"
        "- 📋 [ANTS-9102] **Hidden item.**\n"
        "-->\n"
        "\n"
        "## Work\n"
        "\n"
        "- 📋 [ANTS-9103] **Visible two.**\n"
        "  <!-- a note in the body opens no comment\n"
        "- 📋 [ANTS-9104] **Visible three.**\n"
        "\n"
        "Closing --> text.\n");

    QStringList ids, slugs;
    for (const auto &b : RoadmapDialog::parseBullets(markdown)) {
        ids << b.id;
        slugs << b.sectionSlug;
    }
    EXPECT_EQ(ids, (QStringList{QStringLiteral("ANTS-9101"), QStringLiteral("ANTS-9103"),
                                QStringLiteral("ANTS-9104")}));
    EXPECT_EQ(slugs, (QStringList{QStringLiteral("work"), QStringLiteral("work-2"),
                                  QStringLiteral("work-2")}));

    QStringList indexSlugs;
    for (const auto &s : RoadmapIndex::buildIndex(markdown)) indexSlugs << s.slug;
    EXPECT_EQ(indexSlugs, (QStringList{QStringLiteral("work"), QStringLiteral("work-2")}));

    const auto toc = RoadmapDialog::extractToc(markdown);
    ASSERT_EQ(toc.size(), 3);   // Title, Work, Work
    EXPECT_EQ(toc[2].anchor, QStringLiteral("roadmap-toc-2"));

    const std::string html =
        ants_test::cardsAllOpen(markdown, RoadmapDialog::filterFor(RoadmapDialog::Preset::Full))
            .toStdString();
    EXPECT_EQ(html.find("ANTS-9102"), std::string::npos) << html;
    EXPECT_EQ(html.find("Hidden item"), std::string::npos) << html;
    EXPECT_EQ(html.find("an old plan"), std::string::npos) << html;
    EXPECT_EQ(html.find("work-3"), std::string::npos) << html;
    EXPECT_EQ(html.find("roadmap-toc-3"), std::string::npos) << html;
    EXPECT_NE(html.find("rm-ANTS-9103"), std::string::npos) << html;
    EXPECT_NE(html.find("rm-ANTS-9104"), std::string::npos) << html;
}

// INV-17 (ANTS-7010): a comment never closed hides nothing, so one stray
// `<!--` cannot take every section and item after it out of the roadmap.
TEST(RoadmapViewer, Inv17UnclosedCommentHidesNothing) {
    const QString markdown = QStringLiteral(
        "# Title\n"
        "\n"
        "<!-- never closed\n"
        "\n"
        "## Tail\n"
        "\n"
        "- 📋 [ANTS-9105] **Still listed.**\n");
    const auto bullets = RoadmapDialog::parseBullets(markdown);
    ASSERT_EQ(bullets.size(), 1);
    EXPECT_EQ(bullets[0].sectionSlug, QStringLiteral("tail"));
    EXPECT_EQ(RoadmapDialog::extractToc(markdown).size(), 2);
    EXPECT_EQ(RoadmapIndex::buildIndex(markdown).size(), 1);
}

// INV-18 (ANTS-7023): a heading or bullet inside a fenced code block is text
// to every walk alike, and a `<!--` there opens no comment. Why this exists:
// no walk consulted fences, so a sample `## Work` slugged as a section, its
// sample bullet parsed as an item, and a sample `<!--` hid the real section
// after the fence up to the next `-->`.
TEST(RoadmapViewer, Inv18FencedHeadingsAndBulletsAreText) {
    const QString markdown = QStringLiteral(
        "# Title\n"
        "\n"
        "## Work\n"
        "\n"
        "- 📋 [ANTS-9111] **Visible one.**\n"
        "\n"
        "```markdown\n"
        "## Work\n"
        "- 📋 [ANTS-9112] **Sample item.**\n"
        "<!-- a sample comment\n"
        "```\n"
        "\n"
        "## Work\n"
        "\n"
        "- 📋 [ANTS-9113] **Visible two.**\n"
        "\n"
        "Arrows --> here.\n");

    QStringList ids, slugs;
    for (const auto &b : RoadmapDialog::parseBullets(markdown)) {
        ids << b.id;
        slugs << b.sectionSlug;
    }
    EXPECT_EQ(ids, (QStringList{QStringLiteral("ANTS-9111"), QStringLiteral("ANTS-9113")}));
    EXPECT_EQ(slugs, (QStringList{QStringLiteral("work"), QStringLiteral("work-2")}));

    QStringList indexSlugs;
    for (const auto &s : RoadmapIndex::buildIndex(markdown)) indexSlugs << s.slug;
    EXPECT_EQ(indexSlugs, (QStringList{QStringLiteral("work"), QStringLiteral("work-2")}));

    const auto toc = RoadmapDialog::extractToc(markdown);
    ASSERT_EQ(toc.size(), 3);   // Title, Work, Work
    EXPECT_EQ(toc[2].anchor, QStringLiteral("roadmap-toc-2"));

    // Both sort orders: the History tab reverses top-level sections, and a
    // fenced `## ` must not split one there either.
    for (const auto order : {RoadmapDialog::SortOrder::Document,
                             RoadmapDialog::SortOrder::DescendingChronological}) {
        const QString html = ants_test::cardsAllOpen(
            markdown, RoadmapDialog::filterFor(RoadmapDialog::Preset::Full), {},
            QStringLiteral("default"), order);
        const std::string s = html.toStdString();
        EXPECT_EQ(html.count(QStringLiteral("<tr class=\"rm-section\"")), 2) << s;
        EXPECT_EQ(s.find("rm-ANTS-9112"), std::string::npos) << s;
        EXPECT_EQ(s.find("work-3"), std::string::npos) << s;
        EXPECT_EQ(s.find("roadmap-toc-3"), std::string::npos) << s;
        const auto one = s.find("rm-ANTS-9111");
        const auto two = s.find("rm-ANTS-9113");
        ASSERT_NE(one, std::string::npos) << s;
        ASSERT_NE(two, std::string::npos) << s;
        EXPECT_EQ(order == RoadmapDialog::SortOrder::Document, one < two) << s;
        // The sample is still shown, as text.
        EXPECT_NE(s.find("Sample item"), std::string::npos) << s;
    }
}

// INV-18 (ANTS-7023): a fence opened in one item's body and never closed ends
// with that item, so the next section and item are still read. Why this
// exists: MarkdownScan::fenceMask runs an unclosed fence to the end of the
// file, so one item's stray ``` took every later section and item out of
// the parser, the index, the Contents pane and the cards view.
TEST(RoadmapViewer, Inv18UnclosedBodyFenceEndsWithItsItem) {
    const QString markdown = QStringLiteral(
        "# Title\n"
        "\n"
        "## Work\n"
        "\n"
        "- 📋 [ANTS-9121] **Unclosed sample.**\n"
        "  ```sh\n"
        "  echo never closed\n"
        "\n"
        "## Next\n"
        "\n"
        "- 📋 [ANTS-9122] **Still listed.**\n");

    QStringList ids, slugs;
    for (const auto &b : RoadmapDialog::parseBullets(markdown)) {
        ids << b.id;
        slugs << b.sectionSlug;
    }
    EXPECT_EQ(ids, (QStringList{QStringLiteral("ANTS-9121"), QStringLiteral("ANTS-9122")}));
    EXPECT_EQ(slugs, (QStringList{QStringLiteral("work"), QStringLiteral("next")}));

    QStringList indexSlugs;
    for (const auto &s : RoadmapIndex::buildIndex(markdown)) indexSlugs << s.slug;
    EXPECT_EQ(indexSlugs, (QStringList{QStringLiteral("work"), QStringLiteral("next")}));
    EXPECT_EQ(RoadmapDialog::extractToc(markdown).size(), 3);   // Title, Work, Next

    for (const auto order : {RoadmapDialog::SortOrder::Document,
                             RoadmapDialog::SortOrder::DescendingChronological}) {
        const QString html = ants_test::cardsAllOpen(
            markdown, RoadmapDialog::filterFor(RoadmapDialog::Preset::Full), {},
            QStringLiteral("default"), order);
        const std::string s = html.toStdString();
        EXPECT_EQ(html.count(QStringLiteral("<tr class=\"rm-section\"")), 2) << s;
        EXPECT_NE(s.find("rm-ANTS-9121"), std::string::npos) << s;
        EXPECT_NE(s.find("rm-ANTS-9122"), std::string::npos) << s;
    }
}

// INV-16 (ANTS-5611): prose shows no `>` quote marker and no link markup.
// Why this exists: the Full tab drew the document's intro as raw Markdown,
// `> ` markers and `[text](target)` included.
TEST(RoadmapViewer, Inv16QuoteMarkersAndLinkMarkupAreNotProse) {
    const QString markdown = QStringLiteral(
        "# Title\n"
        "\n"
        "> **Shipped versions** are in [CHANGELOG.md](CHANGELOG.md); see\n"
        "> [the guide](docs/guide.md#top) too.\n"
        ">\n"
        "> Second quoted paragraph.\n"
        "\n"
        "Plain line citing [ANTS-1234] and `[kept](as-code)` and a > b.\n");
    RoadmapDialog::CardRenderOptions opts;
    opts.activePreset = RoadmapDialog::Preset::Full;
    const std::string html = RoadmapDialog::renderCardsHtml(
        markdown, RoadmapDialog::filterFor(RoadmapDialog::Preset::Full), {},
        QStringLiteral("light"), RoadmapDialog::SortOrder::Document, QString(), {}, opts)
        .toStdString();

    // The quote marker is gone, and the empty quote line draws no row.
    EXPECT_EQ(html.find("<p>&gt;"), std::string::npos) << html;
    EXPECT_NE(html.find("<p><strong>Shipped versions</strong> are in CHANGELOG.md; see</p>"),
              std::string::npos) << html;
    EXPECT_NE(html.find("<p>the guide too.</p>"), std::string::npos) << html;
    EXPECT_NE(html.find("<p>Second quoted paragraph.</p>"), std::string::npos) << html;
    // No link target and no bracket-paren markup survives outside code.
    EXPECT_EQ(html.find("](CHANGELOG.md)"), std::string::npos) << html;
    EXPECT_EQ(html.find("docs/guide.md"), std::string::npos) << html;
    // What is not a quote marker or a link stays as written.
    EXPECT_NE(html.find("[ANTS-1234]"), std::string::npos) << html;
    EXPECT_NE(html.find("[kept](as-code)"), std::string::npos) << html;
    EXPECT_NE(html.find("a &gt; b."), std::string::npos) << html;
}
