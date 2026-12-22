// Feature-conformance test for tests/features/roadmap_dialog_cards/spec.md.
//
// Locks ANTS-1154 — v2 card-style RoadmapDialog renderer. Drives the
// pure-static helpers (parseBullets, renderCardsHtml, parseShippedDates)
// against synthetic markdown/changelog fixtures, plus source-greps
// roadmapdialog.cpp for the load-bearing INV anchors.
//
// Exit 0 = all invariants hold.

#include <QTextTable>
#include <QTextFrame>
#include <QTextCursor>
#include <QAbstractTextDocumentLayout>
#include <QFontMetricsF>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextLayout>
#include <QList>
#include <functional>
#include "roadmapdialog.h"
#include "roadmapindex.h"

#include <QSet>
#include <QString>
#include <QTemporaryFile>
#include <QTextDocument>

#include <cstdio>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

int fail(const char *label, const char *why) {
    ADD_FAILURE_AT(__FILE__, __LINE__) << "[" << label << "] " << why;
    return 1;
}

// Mixed fixture — ✅, 🚧, 📋 bullets; one bullet has Layman: line,
// one bullet has no Kind: line, plus a non-status narration bullet
// and a prose-intro paragraph in one section. Exercises INV-3/4/5/11/12.
QString fixtureMarkdown() {
    return QStringLiteral(
        "# Sample Roadmap\n"
        "\n"
        "## 0.8.0 — feature delivery\n"
        "\n"
        "Prose intro paragraph describing the release. This should NOT\n"
        "appear under the History preset.\n"
        "\n"
        "### Features\n"
        "\n"
        "- ✅ [ANTS-9001] **Shipped widget.** Body text.\n"
        "  Layman: A new widget that users have asked for.\n"
        "  Kind: implement.\n"
        "\n"
        "- 🚧 [ANTS-9002] **In-progress refactor.** Body text.\n"
        "  Kind: refactor.\n"
        "\n"
        "- 📋 [ANTS-9003] **Planned no-kind bullet.** Body text.\n"
        "\n"
        "## 0.9.0 — far-future\n"
        "\n"
        "### Considered\n"
        "\n"
        "- 💭 [ANTS-9004] **Idea bullet.** Body.\n"
        "  Kind: research.\n"
        "\n"
        "## empty-section-only\n"
        "\n"
        "### no-bullets-here\n"
        "\n"
        "Just prose. No actionable bullets. Should fully suppress\n"
        "under non-Full presets.\n");
}

// ANTS-1239 — duplicate h3 fixture. Three "Performance" h3s under
// three different version h2s, each with one bullet. parseBullets
// MUST produce three distinct sectionSlugs (performance,
// performance-2, performance-3); renderCardsHtml MUST emit the
// matching `ants://expand-section/<slug>` URLs so each Performance
// section toggles independently.
QString fixtureDuplicateHeadings() {
    return QStringLiteral(
        "# Sample Roadmap\n"
        "\n"
        "## 0.7.0 — release\n"
        "\n"
        "### Performance\n"
        "\n"
        "- ✅ [ANTS-7001] **First perf bullet.** Body.\n"
        "  Kind: implement.\n"
        "\n"
        "## 0.8.0 — release\n"
        "\n"
        "### Performance\n"
        "\n"
        "- ✅ [ANTS-7002] **Second perf bullet.** Body.\n"
        "  Kind: implement.\n"
        "\n"
        "## Beyond 1.0\n"
        "\n"
        "### Performance\n"
        "\n"
        "- ✅ [ANTS-7003] **Third perf bullet.** Body.\n"
        "  Kind: implement.\n");
}

QString fixtureChangelog() {
    return QStringLiteral(
        "# Changelog\n"
        "\n"
        "## [Unreleased]\n"
        "\n"
        "- Work in progress on ANTS-9999.\n"
        "\n"
        "## [0.8.0] — 2026-05-11\n"
        "\n"
        "### Added\n"
        "\n"
        "- ANTS-9001 — Shipped widget.\n"
        "\n"
        "## [0.7.82] — 2026-05-10\n"
        "\n"
        "- Earlier work: ANTS-9000.\n");
}

constexpr unsigned kAllOn = 0x1F;  // Done | Planned | InProgress | Considered | Current

}  // namespace

static int runMain(int argc, char **argv) {
    (void)argc; (void)argv;
    using RD = RoadmapDialog;

    // INV-4 / parser: parseBullets exposes layman.
    {
        const auto bullets = RD::parseBullets(fixtureMarkdown());
        const RD::BulletRecord *with = nullptr;
        const RD::BulletRecord *without = nullptr;
        for (const auto &b : bullets) {
            if (b.id == QStringLiteral("ANTS-9001")) with = &b;
            else if (b.id == QStringLiteral("ANTS-9002")) without = &b;
        }
        if (!with) {
            fail("INV-4", "ANTS-9001 not parsed");
        } else if (with->layman != QStringLiteral(
                       "A new widget that users have asked for")) {
            std::fprintf(stderr, "got layman='%s'\n",
                         with->layman.toUtf8().constData());
            fail("INV-4", "layman text doesn't match");
        }
        if (!without) fail("INV-4", "ANTS-9002 not parsed");
        else if (!without->layman.isEmpty())
            fail("INV-4", "layman set when no Layman: line");
    }

    // INV-5 / parser: sectionSlug populated.
    {
        const auto bullets = RD::parseBullets(fixtureMarkdown());
        for (const auto &b : bullets) {
            if (b.id == QStringLiteral("ANTS-9001")) {
                if (b.sectionSlug != QStringLiteral("features")) {
                    std::fprintf(stderr, "got slug='%s'\n",
                                 b.sectionSlug.toUtf8().constData());
                    fail("INV-5",
                        "ANTS-9001 sectionSlug != 'features'");
                }
            }
            if (b.id == QStringLiteral("ANTS-9004")) {
                if (b.sectionSlug != QStringLiteral("considered"))
                    fail("INV-5",
                        "ANTS-9004 sectionSlug != 'considered'");
            }
        }
    }

    // INV-1 / INV-2 / renderer: render Full preset, check HTML shape.
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::Full;
        opts.expandedSections.insert(QStringLiteral("features"));
        opts.expandedSections.insert(QStringLiteral("0-8-0-feature-delivery"));
        const QString html = RD::renderCardsHtml(
            fixtureMarkdown(), kAllOn, {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, opts);
        const std::string h = html.toStdString();
        // ANTS-3392 — cards are `<tr class="rm-card">` rows inside a
        // per-section `<table class="rm-cards">`, one bullet per row.
        if (!contains(h, "<table class=\"rm-cards\">"))
            fail("INV-1", "no rm-cards table emitted");
        if (!contains(h, "<tr class=\"rm-card"))
            fail("INV-1", "no rm-card row emitted");
        if (!contains(h, "id=\"rm-ANTS-9001\""))
            fail("INV-1",
                "expected card id=\"rm-ANTS-9001\" not found");
        // INV-2 — the four aligned column cells + the inner spans.
        for (const char *cls : {"rm-col-state", "rm-col-kind",
                                "rm-col-summary", "rm-col-meta"}) {
            if (!contains(h, std::string("class=\"") + cls))
                fail("INV-2",
                    (std::string("missing cell class ") + cls).c_str());
        }
        if (!contains(h, "class=\"rm-state\""))
            fail("INV-2", "rm-state span missing");
        if (!contains(h, "class=\"rm-summary\""))
            fail("INV-2", "rm-summary span missing");
        if (!contains(h, "class=\"rm-toggle\""))
            fail("INV-2", "rm-toggle link missing");
        if (!contains(h, "ants://expand/ANTS-9001"))
            fail("INV-2", "ants://expand URL missing");
    }

    // INV-3 / renderer: layman beats headline.
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::Full;
        opts.expandedSections.insert(QStringLiteral("features"));
        opts.expandedSections.insert(QStringLiteral("0-8-0-feature-delivery"));
        const QString html = RD::renderCardsHtml(
            fixtureMarkdown(), kAllOn, {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, opts);
        const std::string h = html.toStdString();
        // The bullet with Layman: should show "A new widget...".
        if (!contains(h, "A new widget that users have asked for"))
            fail("INV-3", "layman text not in render output");
        // ANTS-9002 has no Layman, so the headline appears (minus
        // any leading ANTS-NNNN — token; the test headline has no
        // such prefix so the raw text appears).
        if (!contains(h, "In-progress refactor"))
            fail("INV-3", "headline fallback missing");
    }

    // INV-11 / renderer: History preset strips prose.
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::History;
        const QString html = RD::renderCardsHtml(
            fixtureMarkdown(),
            /*filter=*/0x01,  // ShowDone only
            {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, opts);
        const std::string h = html.toStdString();
        if (contains(h, "Prose intro paragraph"))
            fail("INV-11",
                "prose narration rendered under History preset");
        if (contains(h, "Just prose. No actionable bullets"))
            fail("INV-11",
                "non-status section prose rendered under History");
    }

    // INV-26 (ANTS-5596) — a collapsed ## hides its ### sub-sections,
    // even one the user expanded; expanding the ## brings them back.
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::Full;
        opts.expandedSections.insert(QStringLiteral("features"));
        const auto render = [&]() {
            return RD::renderCardsHtml(
                fixtureMarkdown(), /*filter=*/0xFF,
                {}, QStringLiteral("light"),
                RD::SortOrder::Document, QString(), {}, opts).toStdString();
        };
        const std::string collapsed = render();
        if (!contains(collapsed, ">feature delivery<"))
            fail("INV-26", "collapsed ## heading itself not rendered");
        if (contains(collapsed, "ants://collapse-section/features\"")
            || contains(collapsed, "rm-ANTS-9001"))
            fail("INV-26", "### and its cards rendered under a collapsed ##");
        opts.expandedSections.insert(QStringLiteral("0-8-0-feature-delivery"));
        const std::string open = render();
        if (!contains(open, "ants://collapse-section/features\"")
            || !contains(open, "rm-ANTS-9001"))
            fail("INV-26", "### hidden under an expanded ##");
    }

    // INV-27 (ANTS-5597) — a heading's anchor is the one extractToc gives
    // it, even when headings before it are hidden. With nothing expanded,
    // "### Features" is hidden, so "## 0.9.0" must still carry entry 3's
    // anchor, not entry 2's.
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::Full;
        const std::string h = RD::renderCardsHtml(
            fixtureMarkdown(), /*filter=*/0xFF,
            {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, opts).toStdString();
        const auto toc = RD::extractToc(fixtureMarkdown());
        int checked = 0;
        for (const auto &e : toc) {
            const std::string tag =
                "<a name=\"" + e.anchor.toStdString() + "\"></a>";
            const size_t at = h.find(tag);
            if (at == std::string::npos) continue;
            // ANTS-5604 — a heading row splits its title into label and
            // text cells, so look for the text anywhere in the row.
            const size_t end = h.find("</tr>", at);
            const std::string want =
                RD::splitHeadingDate(e.text).title.toStdString();
            if (end == std::string::npos
                || h.substr(at, end - at).find(want) == std::string::npos)
                fail("INV-27", ("anchor " + e.anchor.toStdString()
                                + " does not head \"" + e.text.toStdString()
                                + "\"").c_str());
            ++checked;
        }
        if (!contains(h, ">far-future<") || checked < 3)
            fail("INV-27", "fixture no longer renders the headings it checks");
    }

    // INV-12 / renderer: empty sections suppressed on non-Full.
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::History;
        // INV-26 — the parent must be open for its ### to show at all.
        opts.expandedSections.insert(QStringLiteral("0-8-0-feature-delivery"));
        const QString html = RD::renderCardsHtml(
            fixtureMarkdown(),
            /*filter=*/0x01,  // ShowDone only
            {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, opts);
        const std::string h = html.toStdString();
        // "empty-section-only" has no ✅ bullets — its header MUST
        // be suppressed.
        if (contains(h, "empty-section-only"))
            fail("INV-12",
                "empty section header rendered under History");
        // 0.9.0 has only 💭, no ✅ — its header MUST also be
        // suppressed when filter is ShowDone only.
        if (contains(h, ">far-future<"))
            fail("INV-12",
                "0.9.0 section header rendered when no ✅ inside");
        // ANTS-5572 — 0.8.0 has no direct bullets, but its ### Features
        // holds a ✅: the parent MUST head its visible sub-section, and
        // the h3 carries no "· parent" breadcrumb.
        if (!contains(h, ">feature delivery<"))
            fail("INV-12",
                "parent h2 hidden above its visible sub-section");
        else if (h.find(">feature delivery<") > h.find("Features"))
            fail("INV-12", "parent h2 rendered after its sub-section");
        if (contains(h, "rm-parent"))
            fail("INV-12", "h3 still carries the parent breadcrumb");
    }

    // ANTS-5572 — sub-section headings indent under their parent. Their
    // cards do not, so every card table keeps one grid (ANTS-3762).
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::Full;
        opts.expandedSections.insert(QStringLiteral("features"));
        opts.expandedSections.insert(QStringLiteral("0-8-0-feature-delivery"));
        const QString html = RD::renderCardsHtml(
            fixtureMarkdown(), /*filter=*/0xFF,
            {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, opts);
        const std::string h = html.toStdString();
        if (!contains(h, "margin-left:24px;} h4{"))
            fail("INV-12", "h3 style rule carries no indent");
        if (contains(h, "<table class=\"rm-cards\" style="))
            fail("INV-12", "h3 cards table indented, breaking the ANTS-3762 grid");
    }

    // INV-1 / INV-4 source-grep — anchor comments live next to the
    // load-bearing strings.
    //
    // ANTS-3764 split which file that is. INV-1 annotates the CARD RENDERER
    // and stayed in roadmapdialog.cpp; INV-4 annotates the `Layman:` PARSE and
    // moved to roadmapparse.cpp with the reader. Two paths rather than one,
    // because an anchor that follows its code is the anchor working — grepping
    // the old file for it would only prove where the comment used to be.
    {
        const std::string src = ants_test::slurpFile(ROADMAPDIALOG_CPP);
        if (src.empty())
            fail("INV-1", "roadmapdialog.cpp not readable");
        if (!contains(src, "// ANTS-1154-INV-1"))
            fail("INV-1", "// ANTS-1154-INV-1 anchor missing");
        const std::string parseSrc = ants_test::slurpFile(ROADMAPPARSE_CPP);
        if (parseSrc.empty())
            fail("INV-4", "roadmapparse.cpp not readable");
        if (!contains(parseSrc, "// ANTS-1154-INV-4"))
            fail("INV-4", "// ANTS-1154-INV-4 anchor missing");
        // Anchor proximity — INV-1 should be within ~200 chars of
        // the `<tr class=\"rm-card` literal in the source file. The
        // slurped file contains the escaped form (backslash + quote
        // pair) because the renderer uses `QStringLiteral("<tr
        // class=\"rm-card%1...\"")` (ANTS-3392; was a `<div>`).
        const auto anchorPos = src.find("// ANTS-1154-INV-1");
        const auto literalPos = src.find("<tr class=\\\"rm-card%1");
        if (anchorPos == std::string::npos ||
                literalPos == std::string::npos)
            fail("INV-1", "could not locate both literals");
        const size_t gap =
            anchorPos < literalPos
                ? literalPos - anchorPos
                : anchorPos - literalPos;
        if (gap > 200)
            fail("INV-1",
                "anchor far from load-bearing rm-card emission");
    }

    // ShippedDates — parseShippedDates maps ✅ IDs to release dates.
    {
        QTemporaryFile tmp;
        if (!tmp.open()) fail("ShippedDates", "tmpfile failed");
        tmp.write(fixtureChangelog().toUtf8());
        tmp.flush();
        const auto dates = RD::parseShippedDates(tmp.fileName());
        if (dates.value(QStringLiteral("ANTS-9001"))
                != QStringLiteral("2026-05-11"))
            fail("ShippedDates",
                "ANTS-9001 should map to 2026-05-11");
        if (dates.value(QStringLiteral("ANTS-9000"))
                != QStringLiteral("2026-05-10"))
            fail("ShippedDates",
                "ANTS-9000 should map to 2026-05-10");
        // [Unreleased] section has no date — IDs in it must NOT map.
        if (dates.contains(QStringLiteral("ANTS-9999")))
            fail("ShippedDates",
                "ANTS-9999 from [Unreleased] should not appear");
    }

    // ANTS-1239 — unique slugs for duplicate headings. parseBullets
    // and renderCardsHtml must walk in lockstep, producing the same
    // sequence performance / performance-2 / performance-3 so the
    // bySection[slug] keys match the slugs emitted into the click
    // URLs.
    {
        const auto bullets = RD::parseBullets(fixtureDuplicateHeadings());
        const RD::BulletRecord *b1 = nullptr;
        const RD::BulletRecord *b2 = nullptr;
        const RD::BulletRecord *b3 = nullptr;
        for (const auto &b : bullets) {
            if (b.id == QStringLiteral("ANTS-7001")) b1 = &b;
            else if (b.id == QStringLiteral("ANTS-7002")) b2 = &b;
            else if (b.id == QStringLiteral("ANTS-7003")) b3 = &b;
        }
        if (!b1 || !b2 || !b3) {
            fail("UniqueSlugs", "missing one of ANTS-7001/02/03");
        } else {
        if (b1->sectionSlug != QStringLiteral("performance")) {
            std::fprintf(stderr, "got slug1='%s'\n",
                         b1->sectionSlug.toUtf8().constData());
            fail("UniqueSlugs",
                "first Performance h3 slug != 'performance'");
        }
        if (b2->sectionSlug != QStringLiteral("performance-2")) {
            std::fprintf(stderr, "got slug2='%s'\n",
                         b2->sectionSlug.toUtf8().constData());
            fail("UniqueSlugs",
                "second Performance h3 slug != 'performance-2'");
        }
        if (b3->sectionSlug != QStringLiteral("performance-3")) {
            std::fprintf(stderr, "got slug3='%s'\n",
                         b3->sectionSlug.toUtf8().constData());
            fail("UniqueSlugs",
                "third Performance h3 slug != 'performance-3'");
        }
        }
    }
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::Full;
        // Expand only the *second* Performance section. With unique
        // slugs, only ANTS-7002 should render as a card; the first
        // and third must stay collapsed.
        opts.expandedSections.insert(QStringLiteral("performance-2"));
        opts.expandedSections.insert(QStringLiteral("0-8-0-release"));
        opts.expandedSections.insert(QStringLiteral("0-7-0-release"));
        opts.expandedSections.insert(QStringLiteral("beyond-1-0"));
        const QString html = RD::renderCardsHtml(
            fixtureDuplicateHeadings(), kAllOn, {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, opts);
        const std::string h = html.toStdString();
        if (!contains(h, "ants://expand-section/performance\""))
            fail("UniqueSlugs",
                "missing expand URL for performance (1st)");
        if (!contains(h, "ants://collapse-section/performance-2\""))
            fail("UniqueSlugs",
                "missing collapse URL for performance-2 (the open one)");
        if (!contains(h, "ants://expand-section/performance-3\""))
            fail("UniqueSlugs",
                "missing expand URL for performance-3 (3rd)");
        if (!contains(h, "id=\"rm-ANTS-7002\""))
            fail("UniqueSlugs",
                "ANTS-7002 card not rendered when its slug expanded");
        if (contains(h, "id=\"rm-ANTS-7001\""))
            fail("UniqueSlugs",
                "ANTS-7001 (1st Perf) leaked into expanded view");
        if (contains(h, "id=\"rm-ANTS-7003\""))
            fail("UniqueSlugs",
                "ANTS-7003 (3rd Perf) leaked into expanded view");
    }

    // ANTS-1277 — INV-33: a section's toggle link names its state in
    // words after the chevron, so a screen reader announces it. Qt's
    // QTextDocument drops aria-* attributes, so the word is the only
    // carrier.
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::Full;
        // The release sections are opened too, or their Performance
        // headings do not render at all.
        opts.expandedSections.insert(QStringLiteral("performance-2"));
        opts.expandedSections.insert(QStringLiteral("0-8-0-release"));
        opts.expandedSections.insert(QStringLiteral("0-7-0-release"));
        opts.expandedSections.insert(QStringLiteral("beyond-1-0"));
        const std::string h = RD::renderCardsHtml(
            fixtureDuplicateHeadings(), kAllOn, {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, opts).toStdString();
        if (!contains(h, "href=\"ants://collapse-section/performance-2\">▾"
                         "<span class=\"rm-section-state\">open</span></a>"))
            fail("SectionStateWord",
                "the open section's toggle does not say \"open\"");
        if (!contains(h, "href=\"ants://expand-section/performance\">▸"
                         "<span class=\"rm-section-state\">closed</span></a>"))
            fail("SectionStateWord",
                "a closed section's toggle does not say \"closed\"");
    }

    // ANTS-1239 — section-header <a> tags carry an explicit color.
    // Source-grep guards against a regression to `color:inherit`
    // which Qt's text engine doesn't honor for <a> (it falls back
    // to QPalette::Link), leaving the section titles unreadable on
    // dark themes.
    {
        const std::string src = ants_test::slurpFile(ROADMAPDIALOG_CPP);
        if (src.empty())
            fail("LinkColor", "roadmapdialog.cpp not readable");
        if (!contains(src, ".rm-section-title{color:@heading@;"))
            fail("LinkColor",
                ".rm-section-title must set explicit color (not inherit)");
        if (!contains(src, ".rm-section-toggle{color:@heading@;"))
            fail("LinkColor",
                ".rm-section-toggle must set explicit color");
        if (!contains(src, "vp.setColor(QPalette::Link, th.textPrimary)"))
            fail("LinkColor",
                "viewer palette must set QPalette::Link from theme");
    }

    // ANTS-1240 — INV-15: dialog/viewer/TOC palette themed from
    // bgPrimary/textPrimary. Source-grep guards against a regression
    // that drops the theme application (e.g. leaving only Link/
    // LinkVisited as in the 0.7.83 ship state). We look for the
    // four load-bearing palette roles on the three widgets.
    {
        const std::string src = ants_test::slurpFile(ROADMAPDIALOG_CPP);
        if (src.empty())
            fail("DialogPalette", "roadmapdialog.cpp not readable");
        // Dialog gets Window + Base from theme, through the shared
        // DialogChrome::applyTheme (ANTS-6216), not a copy of its own.
        if (!contains(src, "DialogChrome::install(this, m_themeName"))
            fail("DialogPalette",
                "dialog must theme itself via DialogChrome::install");
        if (contains(src, "dp.setColor(QPalette::Window"))
            fail("DialogPalette",
                "dialog must not repeat DialogChrome::applyTheme's palette");
        const std::string chrome = ants_test::slurpFile(SRC_DIALOGCHROME_CPP);
        if (!contains(chrome, "dp.setColor(QPalette::Window, th.bgPrimary)"))
            fail("DialogPalette",
                "applyTheme must set QPalette::Window from theme bgPrimary");
        if (!contains(chrome, "dp.setColor(QPalette::Base, th.bgPrimary)"))
            fail("DialogPalette",
                "applyTheme must set QPalette::Base from theme bgPrimary");
        // Viewer gets Base + Text from theme.
        if (!contains(src, "vp.setColor(QPalette::Base, th.bgPrimary)"))
            fail("DialogPalette",
                "m_viewer must set QPalette::Base from theme bgPrimary");
        if (!contains(src, "vp.setColor(QPalette::Text, th.textPrimary)"))
            fail("DialogPalette",
                "m_viewer must set QPalette::Text from theme textPrimary");
        // TOC gets Base + Highlight from theme.
        if (!contains(src, "tp.setColor(QPalette::Base, th.bgPrimary)"))
            fail("DialogPalette",
                "m_toc must set QPalette::Base from theme bgPrimary");
        if (!contains(src, "tp.setColor(QPalette::Highlight, th.accent)"))
            fail("DialogPalette",
                "m_toc must set QPalette::Highlight from theme accent");
    }

    // ANTS-6219 — every named @token@ in the card stylesheet is filled.
    {
        const QString html = RD::renderCardsHtml(
            fixtureMarkdown(), kAllOn, {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, RD::CardRenderOptions{});
        const int styleEnd = html.indexOf(QStringLiteral("</style>"));
        if (styleEnd < 0)
            fail("CssTokens", "rendered page has no <style> block");
        else if (html.left(styleEnd).contains(QLatin1Char('@')))
            fail("CssTokens", "the card stylesheet has an unfilled @token@");
    }

    // ANTS-1240 — INV-16: expanded body is emitted as direct <p>
    // children of the card (no `<div class="rm-body">` wrapper), so
    // Qt's text engine doesn't paint a nested block frame with
    // QPalette::Base over the card's bgSecondary background. Verify
    // both via render output (no rm-body div, but the new classes
    // appear) and via source-grep (the CSS rules exist).
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::Full;
        opts.expandedSections.insert(QStringLiteral("features"));
        opts.expandedSections.insert(QStringLiteral("0-8-0-feature-delivery"));
        opts.expandedItems.insert(QStringLiteral("ANTS-9001"));
        const QString html = RD::renderCardsHtml(
            fixtureMarkdown(), kAllOn, {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, opts);
        const std::string h = html.toStdString();
        // No nested wrapper div.
        if (contains(h, "<div class=\"rm-body\">"))
            fail("BodyFrame",
                "expanded card still wraps body in <div class=\"rm-body\">");
        // First body line carries rm-body-first class.
        if (!contains(h, "class=\"rm-body-first\""))
            fail("BodyFrame",
                "first body <p> missing rm-body-first class");
        // ANTS-3392 — the expanded body is a full-width row beneath the
        // summary row, its text in the summary column of ANTS-5604's grid
        // (not a spanning cell, which would widen the count columns).
        if (!contains(h, "<tr class=\"rm-card-body\">"))
            fail("BodyFrame",
                "expanded body missing rm-card-body row (ANTS-3392)");
        if (!contains(h, "<td colspan=\"6\" class=\"rm-col-kind\"></td>"
                         "<td class=\"rm-col-body\">"))
            fail("BodyFrame",
                "expanded body text not in the summary column (ANTS-5604)");
        if (contains(h, "colspan=\"11\""))
            fail("BodyFrame", "a full-width cell widens the count columns");
    }
    {
        const std::string src = ants_test::slurpFile(ROADMAPDIALOG_CPP);
        if (src.empty())
            fail("BodyFrame", "roadmapdialog.cpp not readable");
        // ANTS-1238 parameterised the per-tier px values, so the
        // padding-top literal now reads `@bodyFirstPaddingTop@px` (cozy tier maps to
        // 4 via kDensityTable). Match the CSS rule prefix only;
        // the cozy `4px` value is locked by the renderer's tier
        // test (tests/features/roadmap_density/).
        if (!contains(src, ".rm-body-first{padding-top:"))
            fail("BodyFrame",
                ".rm-body-first CSS rule missing in renderer");
        if (!contains(src, ".rm-body-line{padding-left:20px;"))
            fail("BodyFrame",
                ".rm-body-line CSS rule missing in renderer");
        // The old wrapper rule MUST NOT regress back in.
        if (contains(src, ".rm-body{padding-top"))
            fail("BodyFrame",
                "old .rm-body{...} wrapper rule reappeared — Qt paints a "
                "nested block frame over the card bg");
    }

    // ANTS-1241 — INV-17: card hashed-id + shipped date are inline
    // spans on the summary row (before the rm-toggle anchor), NOT
    // wrapped in `<div class="rm-meta">`. Same Qt nested-block
    // QPalette::Base rationale as INV-16; the old meta div painted
    // a darker band under the ID on dark themes. Also verifies the
    // CSS font-size bump (10 px → 12 px) and that the rm-id span
    // appears in the HTML stream BEFORE the rm-toggle anchor so it
    // visually lands at the end of the summary line rather than
    // after the toggle.
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::Full;
        // Section must be expanded for the card bullets to render.
        opts.expandedSections.insert(QStringLiteral("features"));
        opts.expandedSections.insert(QStringLiteral("0-8-0-feature-delivery"));
        // ANTS-9001 is ✅ in the fixture; feed a shippedDate so the
        // rm-date span emission path is also exercised.
        opts.shippedDates.insert(QStringLiteral("ANTS-9001"),
                                 QStringLiteral("2026-05-11"));
        const QString html = RD::renderCardsHtml(
            fixtureMarkdown(), kAllOn, {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, opts);
        const std::string h = html.toStdString();
        // No nested meta div.
        if (contains(h, "<div class=\"rm-meta\">"))
            fail("IdInline",
                "card still wraps id in <div class=\"rm-meta\">");
        // Inline rm-id span with #NNNN MUST be present for ANTS-9001.
        if (!contains(h, "<span class=\"rm-id\">#9001</span>"))
            fail("IdInline",
                "expected inline <span class=\"rm-id\">#9001</span> not found");
        // rm-id span MUST appear before rm-toggle anchor in the
        // stream (positioning it at the end of the summary line,
        // ahead of the toggle).
        const auto idPos = h.find("<span class=\"rm-id\">#9001</span>");
        const auto togglePos = h.find("ants://expand/ANTS-9001");
        if (idPos == std::string::npos || togglePos == std::string::npos ||
            idPos >= togglePos)
            fail("IdInline",
                "rm-id span MUST precede the rm-toggle anchor for ANTS-9001");
        // ANTS-5604 — the shipped date sits in the grid's date column
        // (ANTS-9001 is ✅ and shippedDates was populated above).
        if (!contains(h, "<td class=\"rm-col-date\"><span class=\"rm-date\">"
                         "2026-05-11</span></td>"))
            fail("IdInline",
                "expected the shipped date in the rm-col-date cell");
    }
    {
        const std::string src = ants_test::slurpFile(ROADMAPDIALOG_CPP);
        if (src.empty())
            fail("IdInline", "roadmapdialog.cpp not readable");
        // ANTS-1238 — `.rm-id` font-size was parameterised; the cozy
        // value (12px) is locked by the renderer-tier test
        // (tests/features/roadmap_density/, INV-1). Here we only
        // assert the rule exists with the monospace font-family and
        // a parameterised font-size placeholder pointing at the
        // codePx tier slot.
        if (!contains(src, ".rm-id{font-family:monospace;font-size:@codePx@px;"))
            fail("IdInline",
                ".rm-id CSS rule must declare font-family:monospace + "
                "font-size:@codePx@px (codePx tier slot — cozy value 12px "
                "lives in kDensityTable)");
        // Old meta wrapper rule MUST NOT regress.
        if (contains(src, ".rm-meta{font-size:10px"))
            fail("IdInline",
                "old .rm-meta{font-size:10px;...} rule reappeared — Qt "
                "paints a nested block frame over the card bg");
        // The old `<div class="rm-meta">` emit site MUST NOT regress
        // back into the renderer source either.
        if (contains(src, "<div class=\\\"rm-meta\\\">"))
            fail("IdInline",
                "renderer still emits <div class=\"rm-meta\"> wrapper");
    }

    // ANTS-1235 — INV-18..24: every status emoji gets a screen-
    // reader-readable text label so Orca / NVDA announce "shipped"
    // instead of "white heavy check mark". Test the rendered HTML
    // for the rm-state-label spans, the chip-text labels in the
    // section count row, the source-grep guards for the lookup
    // table and CSS, and the plain-text projection via
    // QTextDocument (the surface Qt's accessibility layer reads).
    {
        RD::CardRenderOptions opts;
        opts.activePreset = RD::Preset::Full;
        opts.expandedSections.insert(QStringLiteral("features"));
        opts.expandedSections.insert(QStringLiteral("0-8-0-feature-delivery"));
        opts.expandedSections.insert(QStringLiteral("considered"));
        opts.expandedSections.insert(QStringLiteral("0-9-0-far-future"));
        // INV-21 — a heading that leads with an emoji gets no state label.
        QString md = fixtureMarkdown();
        md.replace(QStringLiteral("## empty-section-only"),
                   QStringLiteral("## 🐛 empty-section-only"));
        const QString html = RD::renderCardsHtml(
            md, kAllOn, {}, QStringLiteral("light"),
            RD::SortOrder::Document, QString(), {}, opts);
        const std::string h = html.toStdString();
        if (!contains(h, "empty-section-only"))
            fail("StateLabel", "setup: the 🐛 heading was not rendered");

        // INV-18: each rm-state span is immediately followed by an
        // rm-state-label span carrying the right lowercase word.
        struct Expect { const char *emoji; const char *label; };
        const Expect cases[] = {
            {"✅", "shipped"},
            {"🚧", "in progress"},
            {"📋", "planned"},
            {"💭", "considered"},
        };
        for (const auto &c : cases) {
            const std::string needle =
                std::string("<span class=\"rm-state\">") + c.emoji
                + "</span><span class=\"rm-state-label\">" + c.label
                + "</span>";
            if (!contains(h, needle))
                fail("StateLabel",
                    (std::string("expected ") + needle + " not in rendered HTML").c_str());
        }

        // INV-21: rm-state-label appears exactly once per card —
        // never on section headings or anywhere else. Fixture has
        // 4 cards (ANTS-9001..9004); count of rm-state-label spans
        // must be 4.
        std::string::size_type pos = 0;
        int labelCount = 0;
        const std::string token = "<span class=\"rm-state-label\">";
        while ((pos = h.find(token, pos)) != std::string::npos) {
            ++labelCount; pos += token.size();
        }
        if (labelCount != 4)
            fail("StateLabel",
                (std::string("expected 4 rm-state-label spans (one per card), got ")
                 + std::to_string(labelCount)).c_str());

        // INV-20 (ANTS-5604): one count column per status, headed once by
        // its emoji; a cell holds the number alone, blank when zero. The
        // fixture's "Features" section has 1 ✅, 1 🚧, 1 📋, 0 💭, 0 🚫.
        {
            const std::string cell = "<td class=\"rm-hd rm-count\">";
            const std::string head = "<tr class=\"rm-colhead\">";
            const auto first = h.find(head);
            if (first == std::string::npos
                || h.find(head, first + 1) != std::string::npos)
                fail("ChipText", "the emoji column-head row must appear once");
            else if (!contains(h.substr(first, h.find("</tr>", first) - first),
                               cell + "✅</td>" + cell + "🚧</td>" + cell
                                   + "📋</td>" + cell + "💭</td>" + cell
                                   + "🚫</td>"))
                fail("ChipText", "column-head row not ✅ 🚧 📋 💭 🚫 in order");
            const auto feat = h.find("ants://collapse-section/features\"");
            const auto row = h.rfind("<tr class=\"rm-section\">", feat);
            const auto rowEnd = h.find("</tr>", feat);
            if (feat == std::string::npos || row == std::string::npos
                || rowEnd == std::string::npos
                || !contains(h.substr(row, rowEnd - row),
                             cell + "1</td>" + cell + "1</td>" + cell
                                 + "1</td>" + cell + "</td>" + cell + "</td>"))
                fail("ChipText",
                     "Features row must read 1, 1, 1, blank, blank");
            if (contains(h, "1 shipped"))
                fail("ChipText", "old labelled chip text still rendered");
        }

        // INV-24: plain-text projection of the rendered HTML
        // contains the four label words in document order.
        // QTextDocument is what Qt's QAccessibleTextInterface
        // surfaces to AT-SPI / IAccessible2.
        QTextDocument doc;
        doc.setHtml(html);
        const QString plain = doc.toPlainText();
        const auto posShipped = plain.indexOf(QStringLiteral("shipped"));
        const auto posInProg  = plain.indexOf(QStringLiteral("in progress"));
        const auto posPlanned = plain.indexOf(QStringLiteral("planned"));
        const auto posConsid  = plain.indexOf(QStringLiteral("considered"));
        if (posShipped < 0 || posInProg < 0 ||
            posPlanned < 0 || posConsid < 0)
            fail("PlainText",
                "QTextDocument.toPlainText() missing one of the "
                "four status labels — Qt accessibility surface "
                "won't see them either");
        else if (!(posShipped < posInProg && posInProg < posPlanned
                   && posPlanned < posConsid))
            fail("PlainText", "status labels are not in card order");
    }

    // INV-19 + INV-22 + INV-23: source-grep guards.
    {
        const std::string src = ants_test::slurpFile(ROADMAPDIALOG_CPP);
        if (src.empty())
            fail("StateLabel", "roadmapdialog.cpp not readable");
        // ANTS-2012: collectCurrentWorkSignals() caches its blocking git-log
        // result with a TTL so rebuild() (per search keystroke) doesn't
        // spawn `git log` each time — multi-second typing jank otherwise.
        if (!contains(src, "kExternalSignalsTtlMs"))
            fail("Ants2012",
                "collectCurrentWorkSignals must cache external signals "
                "(kExternalSignalsTtlMs TTL) to avoid per-keystroke git jank");
        // INV-19: the kFilterRows table + its static_assert against
        // RoadmapParse::kStatuses (ANTS-6908).
        if (!contains(src, "constexpr FilterRow kFilterRows[]"))
            fail("StateLabel",
                "kFilterRows file-scope table missing");
        if (!contains(src, "static_assert(std::size(kFilterRows) == kStatusRows + 1"))
            fail("StateLabel",
                "static_assert on kFilterRows count missing — "
                "a new status could land without a label");
        // INV-22 is read off the live checkboxes by
        // RoadmapFilterBar.StatusBoxesKeepTheirWords (ANTS-6908).
        // INV-23: CSS rule for rm-state-label + nowrap on section counts.
        // ANTS-1238 — `.rm-state-label` font-size was parameterised
        // to the labelPx tier slot (@labelPx@); cozy value (10px) lives in
        // kDensityTable and is locked by tests/features/roadmap_density/.
        if (!contains(src, ".rm-state-label{font-size:@labelPx@px;color:@muted@;"))
            fail("CssRule",
                ".rm-state-label CSS rule missing or wrong "
                "(must declare font-size:@labelPx@px [labelPx tier slot — "
                "cozy 10px lives in kDensityTable]; color:@muted@;)");
        if (!contains(src, ".rm-count{text-align:center;white-space:nowrap;"))
            fail("CssRule",
                ".rm-count must be centred and nowrap (ANTS-5604)");
    }

    // ANTS-1276 — anchor-target validation. handleAnchorClicked
    // persists the parsed target into the expanded-state sets (which
    // serialise to Config), so a hostile ROADMAP.md anchor must not
    // smuggle arbitrary strings in. RD is in scope from above.
    {
        // Legitimate targets: roadmap item IDs + section slugs.
        if (!RD::isValidAnchorTarget(QStringLiteral("ANTS-1145")))
            fail("AnchorTarget", "valid item ID rejected");
        if (!RD::isValidAnchorTarget(QStringLiteral("MAME_CURATOR-7")))
            fail("AnchorTarget", "valid underscored ID rejected");
        if (!RD::isValidAnchorTarget(QStringLiteral(
                "ants-mcp-improvements-from-running-audit-2026-05-14")))
            fail("AnchorTarget", "valid long slug rejected");
        // ANTS-6647 — slugifyHeading keeps letters of any script, so a
        // non-ASCII section's own slug must pass or it can never open.
        for (const char *heading : {"Café notes", "Ünïcode 2026", "日本語"}) {
            const QString slug =
                RoadmapIndex::slugifyHeading(QString::fromUtf8(heading));
            if (!RD::isValidAnchorTarget(slug))
                fail("AnchorTarget", "non-ASCII section slug rejected");
        }
        // Hostile / malformed targets must be rejected.
        if (RD::isValidAnchorTarget(QStringLiteral("' OR 1=1 --")))
            fail("AnchorTarget", "SQL-ish injection accepted");
        if (RD::isValidAnchorTarget(QStringLiteral("a/b")))
            fail("AnchorTarget", "path-separator target accepted");
        if (RD::isValidAnchorTarget(QStringLiteral("a b")))
            fail("AnchorTarget", "whitespace target accepted");
        if (RD::isValidAnchorTarget(QString()))
            fail("AnchorTarget", "empty target accepted");
        if (RD::isValidAnchorTarget(QString(201, QLatin1Char('a'))))
            fail("AnchorTarget", "over-long target accepted");
        // Source guard: validation is actually wired into the handler.
        const std::string src = ants_test::slurpFile(ROADMAPDIALOG_CPP);
        if (!contains(src, "isValidAnchorTarget(target)"))
            fail("AnchorTarget",
                "handleAnchorClicked must call isValidAnchorTarget(target) "
                "before inserting into the expanded-state sets");
    }

    std::fprintf(stderr, "OK — RoadmapDialog v2 card INVs hold.\n");
    return 0;
}

TEST(RoadmapDialogCards, Main) {
    ASSERT_EQ(0, runMain(0, nullptr));
}

// INV-29 (ANTS-5213) — a repeated heading keeps its document-order slug
// under the History sort. The dialog hands renderCardsHtml bullets parsed
// in document order (opts.bullets); the sort reverses the sections. Each
// card must sit under its own heading, and opening "performance" must open
// the first Performance section in every sort.
TEST(RoadmapDialogCards, Ants5213RepeatedHeadingsKeepTheirSlugWhenReversed) {
    RoadmapDialog::CardRenderOptions opts;
    opts.activePreset = RoadmapDialog::Preset::History;
    const auto bullets = RoadmapDialog::parseBullets(fixtureDuplicateHeadings());
    opts.bullets = bullets;
    for (const auto &s : RoadmapIndex::buildIndex(fixtureDuplicateHeadings()))
        opts.expandedSections.insert(s.slug);
    const std::string h = RoadmapDialog::renderCardsHtml(
        fixtureDuplicateHeadings(), 0xFF, {}, QStringLiteral("light"),
        RoadmapDialog::SortOrder::DescendingChronological, QString(), {},
        opts).toStdString();
    // History order: Beyond 1.0, 0.8.0, 0.7.0. Each Performance card must
    // sit under its own release, not under whichever Performance heading
    // the reversed walk happened to give its slug.
    const auto at = [&](const std::string &needle) { return h.find(needle); };
    const auto beyond = at(">Beyond 1.0<"), v08 = at(">0.8.0<"), v07 = at(">0.7.0<");
    const auto c7001 = at("id=\"rm-ANTS-7001\""), c7002 = at("id=\"rm-ANTS-7002\""),
               c7003 = at("id=\"rm-ANTS-7003\"");
    ASSERT_NE(beyond, std::string::npos);
    ASSERT_NE(v08, std::string::npos);
    ASSERT_NE(v07, std::string::npos);
    ASSERT_TRUE(beyond < v08 && v08 < v07) << "fixture not reversed";
    EXPECT_TRUE(beyond < c7003 && c7003 < v08) << "ANTS-7003 not under Beyond 1.0";
    EXPECT_TRUE(v08 < c7002 && c7002 < v07) << "ANTS-7002 not under 0.8.0";
    EXPECT_TRUE(v07 < c7001 && c7001 != std::string::npos)
        << "ANTS-7001 not under 0.7.0";

    // Opening only "performance" (the first, 0.7.0's) opens that section
    // and no other Performance section.
    opts.expandedSections = {QStringLiteral("0-7-0-release"),
                             QStringLiteral("0-8-0-release"),
                             QStringLiteral("beyond-1-0"),
                             QStringLiteral("performance")};
    const std::string one = RoadmapDialog::renderCardsHtml(
        fixtureDuplicateHeadings(), 0xFF, {}, QStringLiteral("light"),
        RoadmapDialog::SortOrder::DescendingChronological, QString(), {},
        opts).toStdString();
    EXPECT_NE(one.find("id=\"rm-ANTS-7001\""), std::string::npos)
        << "opening performance did not open 0.7.0's section";
    EXPECT_EQ(one.find("id=\"rm-ANTS-7003\""), std::string::npos)
        << "opening performance opened Beyond 1.0's section";
}

// INV-30 (ANTS-1695) — a roadmap with headings but no item the parser can
// read says so, with its heading count, instead of showing bare sections.
TEST(RoadmapDialogCards, Ants1695UnrecognisedFormatSaysSo) {
    RoadmapDialog::CardRenderOptions opts;
    const QString tableRoadmap = QStringLiteral(
        "# Plans\n\n"
        "## Soon\n\n"
        "| Item | State |\n|---|---|\n| Faster startup | planned |\n\n"
        "## Later\n\n"
        "### Ideas\n\n"
        "Some prose.\n");
    const QString html = RoadmapDialog::renderCardsHtml(
        tableRoadmap, 0xFF, {}, QStringLiteral("light"),
        RoadmapDialog::SortOrder::Document, QString(), {}, opts);
    EXPECT_TRUE(html.contains(QStringLiteral("class=\"rm-unrecognised\"")))
        << "no notice for a roadmap with no readable items";
    EXPECT_TRUE(html.contains(QStringLiteral("3 section headings")))
        << "the notice does not give the heading count";

    const QString normal = RoadmapDialog::renderCardsHtml(
        fixtureMarkdown(), 0xFF, {}, QStringLiteral("light"),
        RoadmapDialog::SortOrder::Document, QString(), {}, opts);
    EXPECT_FALSE(normal.contains(QStringLiteral("rm-unrecognised")))
        << "the notice shows on a roadmap whose items were read";

    // A filter that hides every item is not an unrecognised format.
    const QString filtered = RoadmapDialog::renderCardsHtml(
        fixtureMarkdown(), 0u, {}, QStringLiteral("light"),
        RoadmapDialog::SortOrder::Document, QString(), {}, opts);
    EXPECT_FALSE(filtered.contains(QStringLiteral("rm-unrecognised")))
        << "the notice shows when a filter hides every item";
}

// INV-31 (ANTS-5213) — an item's paragraph after a blank line is still the
// item's, so it never renders as the section's own text.
TEST(RoadmapDialogCards, Ants5213LaterBodyParagraphStaysInItsItem) {
    RoadmapDialog::CardRenderOptions opts;
    opts.expandedSections = {QStringLiteral("now")};
    const QString md = QStringLiteral(
        "# Roadmap\n\n"
        "## Now\n\n"
        "- 📋 [ANTS-0001] **First item.**\n"
        "  First paragraph.\n"
        "\n"
        "  Second paragraph of the item.\n"
        "  Kind: fix.\n"
        "\n"
        "Section narration after the item.\n");
    const QString html = RoadmapDialog::renderCardsHtml(
        md, 0xFF, {}, QStringLiteral("light"),
        RoadmapDialog::SortOrder::Document, QString(), {}, opts);
    EXPECT_FALSE(html.contains(QStringLiteral("Second paragraph of the item")))
        << "a collapsed item's second paragraph rendered as section text";
    EXPECT_TRUE(html.contains(QStringLiteral("Section narration after the item")))
        << "the section's own text after the item was dropped";
}

// INV-28 (ANTS-5604) — a heading's first date moves out of its title, with
// its kind where the heading names one.
TEST(RoadmapDialogCards, Ants5604SplitHeadingDate) {
    struct Case { const char *in, *label, *title, *kind, *date; };
    const Case cases[] = {
        // The three date shapes the roadmap item names.
        {"Release 0.8 (target: 2026-05-21)", "", "Release 0.8", "target",
         "2026-05-21"},
        {"Card dialog — shipped 2026-05-10 → 2026-05-11", "", "Card dialog",
         "shipped", "2026-05-10 → 2026-05-11"},
        {"Ants MCP feedback — 2026-08-18 second triage", "",
         "Ants MCP feedback — second triage", "", "2026-08-18"},
        // This project's common shapes.
        {"🎨 UI polish (user request 2026-04-20)", "", "🎨 UI polish",
         "user request", "2026-04-20"},
        {"🔍 Static-analysis fold-in (2026-05-02)", "",
         "🔍 Static-analysis fold-in", "", "2026-05-02"},
        {"🐛 Regressions (user, 2026-04-25)", "", "🐛 Regressions", "user",
         "2026-04-25"},
        {"🐛 Paint pipeline (user reports 2026-04-07/08)", "",
         "🐛 Paint pipeline", "user reports", "2026-04-07/08"},
        {"Ants MCP feedback (2026-09-01 triage)", "",
         "Ants MCP feedback (triage)", "", "2026-09-01"},
        {"🔍 Indie-review fold-in (2026-05-13) — follow-up sweep", "",
         "🔍 Indie-review fold-in — follow-up sweep", "", "2026-05-13"},
        {"🧪 Test Audit 2026-06-01", "", "🧪 Test Audit", "", "2026-06-01"},
        {"🐛 Resize (user report 2026-04-30, ANTS-1187 root cause)", "",
         "🐛 Resize (ANTS-1187 root cause)", "user report", "2026-04-30"},
        // Not a short word kind: the date moves alone, the words stay.
        {"🧪 Lanes (carry from the 2026-05-14 review)", "",
         "🧪 Lanes (carry from the review)", "", "2026-05-14"},
        {"🧰 Prep (ADR-0002 fold-out, 2026-05-20)", "",
         "🧰 Prep (ADR-0002 fold-out)", "", "2026-05-20"},
        // A month, and an open-ended date; both carry a version label.
        {"0.8.0 — multiplexing (target: 2026-08)", "0.8.0", "multiplexing",
         "target", "2026-08"},
        {"0.7.50–0.7.59 — sweep — shipped 2026-04-28+ (in flight at 0.7.59)",
         "0.7.50–0.7.59", "sweep (in flight at 0.7.59)", "shipped",
         "2026-04-28+"},
        // Labels with no date: a version, a patch stream, one word.
        {"0.7.0 — he can see who is reading", "0.7.0",
         "he can see who is reading", "", ""},
        {"0.4.x — patch stream", "0.4.x", "patch stream", "", ""},
        {"Backlog — no version yet", "Backlog", "no version yet", "", ""},
        // No label, no date: unchanged.
        {"Planned Features", "", "Planned Features", "", ""},
    };
    for (const Case &c : cases) {
        const auto got = RoadmapDialog::splitHeadingDate(QString::fromUtf8(c.in));
        EXPECT_EQ(got.label.toStdString(), std::string(c.label)) << c.in;
        EXPECT_EQ(got.title.toStdString(), std::string(c.title)) << c.in;
        EXPECT_EQ(got.kind.toStdString(), std::string(c.kind)) << c.in;
        EXPECT_EQ(got.date.toStdString(), std::string(c.date)) << c.in;
    }
}

// ANTS-3762 / ANTS-5604 — headings and cards share ONE column grid.
//
// ANTS-3762's defect was that each section rendered its own table, so Qt
// sized each from its own content and the columns landed somewhere different
// in every group. ANTS-5604 makes the whole view one table, and puts section
// headings in it too: a heading's title sits in the cards' summary column and
// its date in the date columns. This drives the SAME static the dialog calls.
namespace {

using RD = RoadmapDialog;
constexpr int kGrid = 11;

QList<QTextTable *> gridTablesOf(QTextDocument &doc) {
    QList<QTextTable *> out;
    std::function<void(QTextFrame *)> walk = [&](QTextFrame *f) {
        for (auto it = f->begin(); !it.atEnd(); ++it)
            if (QTextFrame *cf = it.currentFrame()) {
                if (auto *tt = qobject_cast<QTextTable *>(cf))
                    if (tt->columns() == kGrid) out << tt;
                walk(cf);
            }
    };
    walk(doc.rootFrame());
    return out;
}

double cellX(QTextDocument &doc, QTextTable *t, int row, int col) {
    const QTextCursor cur = t->cellAt(row, col).firstCursorPosition();
    return doc.documentLayout()->blockBoundingRect(cur.block()).x();
}

QString cellText(QTextTable *t, int row, int col) {
    const QTextTableCell cell = t->cellAt(row, col);
    QTextCursor cur = cell.firstCursorPosition();
    cur.setPosition(cell.lastCursorPosition().position(),
                    QTextCursor::KeepAnchor);
    return cur.selectedText();
}

// The first row whose summary/title cell contains `needle`, or -1.
int rowWith(QTextTable *t, const QString &needle) {
    for (int r = 0; r < t->rows(); ++r)
        if (cellText(t, r, 7).contains(needle)) return r;
    return -1;
}

// Two sections that size very differently (long status labels and a kind on
// every row, against short ones and no kind), plus a collapsed dated one.
QString gridFixtureMarkdown() {
    return QStringLiteral(
        "# Fixture\n\n"
        "## 0.7.0 — Wide section\n\n"
        "- 📋 [ANTS-9101] **A considerably longer headline for the wide "
        "section so the summary column has real content.**\n"
        "  Layman: wide one.\n"
        "  Kind: review-fix.\n"
        "  Source: fixture.\n"
        "- 🚧 [ANTS-9102] **Second wide row.**\n"
        "  Layman: wide two.\n"
        "  Kind: implement.\n"
        "  Source: fixture.\n\n"
        "## Narrow section\n\n"
        "- 📋 [ANTS-9103] **Short.**\n"
        "  Layman: narrow one.\n"
        "  Source: fixture.\n\n"
        "## Dated section (target: 2026-05-21)\n\n"
        "- 📋 [ANTS-9104] **Tiny.**\n"
        "  Layman: dated one.\n"
        "  Source: fixture.\n");
}

}  // namespace

TEST(RoadmapDialogCards, Ants5604HeadingsAndCardsShareOneGrid) {
    RD::CardRenderOptions opts;
    opts.activePreset = RD::Preset::Full;
    opts.expandedSections.insert(QStringLiteral("0-7-0-wide-section"));
    opts.expandedSections.insert(QStringLiteral("narrow-section"));
    const QString html = RD::renderCardsHtml(
        gridFixtureMarkdown(), kAllOn, {}, QStringLiteral("light"),
        RD::SortOrder::Document, QString(), {}, opts);

    QTextDocument doc;
    constexpr int kWidth = 1400;
    doc.setTextWidth(kWidth);
    doc.setHtml(html);
    RoadmapDialog::applyCardColumnGrid(&doc, RD::Density::Cozy);

    const QList<QTextTable *> tables = gridTablesOf(doc);
    ASSERT_EQ(tables.size(), 1)
        << "the whole view must be one table of " << kGrid << " columns";
    QTextTable *t = tables.first();

    const int wideHead = rowWith(t, QStringLiteral("Wide section"));
    const int wideCard = rowWith(t, QStringLiteral("wide one"));
    const int narrowCard = rowWith(t, QStringLiteral("narrow one"));
    const int datedHead = rowWith(t, QStringLiteral("Dated section"));
    ASSERT_GE(wideHead, 0);
    ASSERT_GE(wideCard, 0);
    ASSERT_GE(narrowCard, 0);
    ASSERT_GE(datedHead, 0);

    // A heading's title starts where every card's summary starts, and a card
    // with no kind starts its summary where one with a kind does.
    EXPECT_EQ(cellX(doc, t, wideHead, 7), cellX(doc, t, wideCard, 7));
    EXPECT_EQ(cellX(doc, t, wideCard, 7), cellX(doc, t, narrowCard, 7));
    EXPECT_GT(cellX(doc, t, wideCard, 7), cellX(doc, t, wideCard, 1))
        << "the summary column starts after the kind cells";

    // The version label has a column of its own, left of the heading text.
    EXPECT_EQ(cellText(t, wideHead, 6), QStringLiteral("0.7.0"));
    EXPECT_EQ(cellText(t, wideHead, 7), QStringLiteral("Wide section"));
    EXPECT_EQ(cellText(t, datedHead, 6), QString());

    // The heading's date left its title for the two date columns.
    EXPECT_EQ(cellText(t, datedHead, 7), QStringLiteral("Dated section"));
    EXPECT_EQ(cellText(t, datedHead, 8), QStringLiteral("target"));
    EXPECT_EQ(cellText(t, datedHead, 9), QStringLiteral("2026-05-21"));

    // The counts read one number per status column: 1 📋 and 1 🚧.
    EXPECT_EQ(cellText(t, wideHead, 1), QString());
    EXPECT_EQ(cellText(t, wideHead, 2), QStringLiteral("1"));
    EXPECT_EQ(cellText(t, wideHead, 3), QStringLiteral("1"));

    // The summary column takes the spare width; a count column does not.
    const double summaryW =
        cellX(doc, t, wideCard, 8) - cellX(doc, t, wideCard, 7);
    const double countW =
        cellX(doc, t, wideHead, 3) - cellX(doc, t, wideHead, 2);
    EXPECT_GT(summaryW, kWidth / 3.0) << "summary column did not take the "
                                         "spare width";
    EXPECT_LT(countW, 80.0) << "a count column grew past its content";
    EXPECT_LT(cellX(doc, t, wideCard, 10), double(kWidth))
        << "the id column was pushed past the right edge";
}

// ANTS-5610 — at the first-run dialog size the viewer is about 900 px wide.
// Every column but the summary sized to its one-line content, so the widest
// date kind and date took the summary's width and a title broke mid-word.
TEST(RoadmapDialogCards, Ants5610NarrowViewKeepsTheSummaryReadable) {
    const QString md = QStringLiteral(
        "# Fixture\n\n"
        "## Distribution-adoption overview\n\n"
        "- 🚧 [ANTS-9201] **Distribution-adoption overview card.**\n"
        "  Layman: a card whose summary must stay readable.\n"
        "  Kind: review-fix.\n"
        "  Source: fixture.\n\n"
        "## 0.7.80–0.7.84 — post-0.7.79 user-feedback rolling sweep — "
        "shipped 2026-05-10 → 2026-05-11\n\n"
        "- ✅ [ANTS-9202] **Shipped.**\n"
        "  Layman: shipped one.\n"
        "  Source: fixture.\n\n"
        "## Ants-MCP feedback from CC sessions (cross-session reports "
        "2026-06-10)\n\n"
        "- 📋 [ANTS-9203] **Planned.**\n"
        "  Layman: planned one.\n"
        "  Source: fixture.\n");
    RD::CardRenderOptions opts;
    opts.activePreset = RD::Preset::Full;
    opts.expandedSections.insert(
        QStringLiteral("distribution-adoption-overview"));
    const QString html = RD::renderCardsHtml(
        md, kAllOn, {}, QStringLiteral("light"), RD::SortOrder::Document,
        QString(), {}, opts);

    QTextDocument doc;
    constexpr int kWidth = 900;
    doc.setTextWidth(kWidth);
    doc.setHtml(html);
    RoadmapDialog::applyCardColumnGrid(&doc, RD::Density::Cozy);

    const QList<QTextTable *> tables = gridTablesOf(doc);
    ASSERT_EQ(tables.size(), 1);
    QTextTable *t = tables.first();
    const int head = rowWith(t, QStringLiteral("Distribution-adoption"));
    const int card = rowWith(t, QStringLiteral("must stay readable"));
    ASSERT_GE(head, 0);
    ASSERT_GE(card, 0);

    // The summary column holds the heading's widest word, measured in the
    // heading's own font. Not a fixed share of the width: that depends on the
    // installed fonts, and CI's (196 px of 900) differ from a desktop's.
    const double summaryW = cellX(doc, t, head, 8) - cellX(doc, t, head, 7);
    const QTextBlock titleBlock =
        t->cellAt(head, 7).firstCursorPosition().block();
    qreal widestWord = 0;
    for (auto f = titleBlock.begin(); !f.atEnd(); ++f) {
        const QTextFragment frag = f.fragment();
        const QFontMetricsF fm(
            frag.charFormat().font().resolve(doc.defaultFont()));
        // A line may break after a hyphen (breaksMidWord below allows it),
        // so "Distribution-" and "adoption" are measured separately.
        static const QRegularExpression breakAfter(QStringLiteral("(?<=-)| "));
        for (const QString &w : frag.text().split(breakAfter))
            widestWord = qMax(widestWord, fm.horizontalAdvance(w));
    }
    ASSERT_GT(widestWord, 0.0) << "measured no word in the heading";
    EXPECT_GE(summaryW, widestWord)
        << "the summary column was crushed to " << summaryW
        << " px, narrower than the heading's widest word (" << widestWord
        << " px)";

    // A cell's lines may end only at a space or a hyphen, never mid-word —
    // "Distribu / tion- / adoption / overview" was the report.
    const auto breaksMidWord = [&](int row, int col) {
        const QTextBlock b = t->cellAt(row, col).firstCursorPosition().block();
        const QTextLayout *l = b.layout();
        for (int i = 0; i + 1 < l->lineCount(); ++i) {
            const QTextLine line = l->lineAt(i);
            const QChar last =
                b.text().at(line.textStart() + line.textLength() - 1);
            if (last != QLatin1Char(' ') && last != QLatin1Char('-'))
                return true;
        }
        return false;
    };
    EXPECT_FALSE(breaksMidWord(head, 7))
        << "\"Distribution-adoption overview\" broke inside a word";

    // A date column that wraps breaks at its spaces, never inside a word.
    const auto lines = [&](int row, int col) {
        return t->cellAt(row, col).firstCursorPosition().block()
            .layout()->lineCount();
    };
    const int shipped = rowWith(t, QStringLiteral("rolling sweep"));
    const int reports = rowWith(t, QStringLiteral("Ants-MCP feedback"));
    ASSERT_GE(shipped, 0);
    ASSERT_GE(reports, 0);
    EXPECT_EQ(cellText(t, shipped, 8), QStringLiteral("shipped"));
    EXPECT_EQ(lines(shipped, 8), 1) << "\"shipped\" broke inside the word";
    EXPECT_FALSE(breaksMidWord(shipped, 9)) << "a date broke inside itself";
    EXPECT_LE(lines(shipped, 9), 3);
    EXPECT_FALSE(breaksMidWord(reports, 8))
        << "\"cross-session reports\" broke inside a word";
    EXPECT_LT(cellX(doc, t, card, 10), double(kWidth))
        << "the id column was pushed past the right edge";
}

// ANTS-1277 — the chevron cell carries the state word, in the first column.
// When applyCardColumnGrid fixed that column at zero and every section was
// collapsed, no card's state cell widened it, and "closed" broke one letter
// per line.
TEST(RoadmapDialogCards, Ants1277StateWordStaysOnOneLine) {
    const QString md = QStringLiteral(
        "# Fixture\n\n"
        "## Per-store publication playbook\n\n"
        "- ✅ [ANTS-9211] **Shipped.**\n"
        "  Source: fixture.\n\n"
        "## Memory-efficiency sweep\n\n"
        "- 📋 [ANTS-9212] **Planned.**\n"
        "  Source: fixture.\n");
    RD::CardRenderOptions opts;
    opts.activePreset = RD::Preset::Full;
    const QString html = RD::renderCardsHtml(
        md, kAllOn, {}, QStringLiteral("light"), RD::SortOrder::Document,
        QString(), {}, opts);

    QTextDocument doc;
    doc.setTextWidth(1400);
    doc.setHtml(html);
    RoadmapDialog::applyCardColumnGrid(&doc, RD::Density::Cozy);

    const QList<QTextTable *> tables = gridTablesOf(doc);
    ASSERT_EQ(tables.size(), 1);
    QTextTable *t = tables.first();
    const int head = rowWith(t, QStringLiteral("publication playbook"));
    ASSERT_GE(head, 0);
    ASSERT_TRUE(cellText(t, head, 0).contains(QStringLiteral("closed")));
    EXPECT_EQ(t->cellAt(head, 0).firstCursorPosition().block()
                  .layout()->lineCount(), 1)
        << "\"▸ closed\" broke across lines";
}

// ANTS-5793 — the columns' widths come from the document's width alone. A
// view showing only a short "Planned" card and one adding an In-progress card
// with a long legend put the summary column at x=290 and x=930. Every column
// must start at the same x in both, and the long legend wraps at its spaces.
TEST(RoadmapDialogCards, Ants5793ColumnsHoldStillWhatEverIsShown) {
    const QString shortView = QStringLiteral(
        "# Fixture\n\n"
        "## Work\n\n"
        "- 📋 [ANTS-9301] **Short.**\n"
        "  Layman: the plain card.\n"
        "  Kind: ux.\n"
        "  Source: fixture.\n");
    const QString longView = shortView + QStringLiteral(
        "- 🚧 [ANTS-9302] **Long.**\n"
        "  Layman: the in-progress card.\n"
        "  Kind: implement.\n"
        "  Source: fixture.\n");
    RD::CardRenderOptions opts;
    opts.activePreset = RD::Preset::Full;
    opts.expandedSections.insert(QStringLiteral("work"));
    opts.legendFromStore = true;
    opts.legend.insert(QStringLiteral("📋"), QStringLiteral("Planned"));
    opts.legend.insert(QStringLiteral("🚧"), QStringLiteral(
        "In progress (active commit work — usually direct-to-main, "
        "sometimes on a branch)"));

    for (const int width : {900, 1400}) {
        SCOPED_TRACE(width);
        QTextDocument shortDoc, longDoc;
        for (auto [doc, md] : {std::pair{&shortDoc, shortView},
                               std::pair{&longDoc, longView}}) {
            doc->setTextWidth(width);
            doc->setHtml(RD::renderCardsHtml(
                md, kAllOn, {}, QStringLiteral("light"),
                RD::SortOrder::Document, QString(), {}, opts));
            RoadmapDialog::applyCardColumnGrid(doc, RD::Density::Cozy);
        }
        const QList<QTextTable *> shortTables = gridTablesOf(shortDoc);
        const QList<QTextTable *> longTables = gridTablesOf(longDoc);
        ASSERT_EQ(shortTables.size(), 1);
        ASSERT_EQ(longTables.size(), 1);
        QTextTable *s = shortTables.first();
        QTextTable *l = longTables.first();
        const int sCard = rowWith(s, QStringLiteral("plain card"));
        const int lCard = rowWith(l, QStringLiteral("plain card"));
        const int lLong = rowWith(l, QStringLiteral("in-progress card"));
        ASSERT_GE(sCard, 0);
        ASSERT_GE(lCard, 0);
        ASSERT_GE(lLong, 0);

        for (const int col : {0, 1, 7, 8, 9, 10})
            EXPECT_EQ(cellX(shortDoc, s, sCard, col),
                      cellX(longDoc, l, lCard, col))
                << "column " << col << " moved when a card was added";

        const QTextBlock legend =
            l->cellAt(lLong, 0).firstCursorPosition().block();
        EXPECT_GT(legend.layout()->lineCount(), 1)
            << "the long legend did not wrap";
        for (int i = 0; i + 1 < legend.layout()->lineCount(); ++i) {
            const QTextLine line = legend.layout()->lineAt(i);
            const QChar last =
                legend.text().at(line.textStart() + line.textLength() - 1);
            EXPECT_TRUE(last == QLatin1Char(' ') || last == QLatin1Char('-'))
                << "the legend broke inside a word, at line " << i;
        }
    }
}

// ANTS-6960 — the title carries one total per status, counting each item
// the tab's filters keep once, in the count columns' order.
TEST(RoadmapDialogCards, Ants6960TitleTotalsFollowTheFilter) {
    const QString md = QStringLiteral(
        "# Sample Roadmap\n\n"
        "## Parent\n\n"
        "- ✅ [ANTS-1100] **Shipped one.** Body.\n\n"
        "### Child\n\n"
        "- ✅ [ANTS-1101] **Shipped two.** Body.\n\n"
        "- 📋 [ANTS-1300] **Planned one.** Body.\n");
    const auto totals = [&](unsigned filter) {
        RoadmapDialog::CardRenderOptions opts;
        const QString html = RoadmapDialog::renderCardsHtml(
            md, filter, {}, QStringLiteral("default"),
            RoadmapDialog::SortOrder::Document, QString(), {}, opts);
        const QRegularExpressionMatch m =
            QRegularExpression(QStringLiteral(
                "<span class=\"rm-totals\">(.*?)</span>")).match(html);
        return m.hasMatch() ? m.captured(1).replace(QStringLiteral("&nbsp;"),
                                                    QStringLiteral(" "))
                                  .simplified()
                            : QStringLiteral("<no totals>");
    };
    using RD = RoadmapDialog;
    const unsigned all = RD::ShowDone | RD::ShowPlanned | RD::ShowInProgress
                       | RD::ShowConsidered | RD::ShowDropped;
    EXPECT_EQ(totals(all).toStdString(), "✅ 2 🚧 0 📋 1 💭 0 🚫 0");
    EXPECT_EQ(totals(all & ~RD::ShowDone).toStdString(),
              "✅ 0 🚧 0 📋 1 💭 0 🚫 0");
}

// ANTS-7301 — each level-1 heading's totals count only the items under it,
// up to the next level-1 heading: an archive heading shows its own items.
TEST(RoadmapDialogCards, Ants7301EachTitleCountsItsOwnItems) {
    const QString md = QStringLiteral(
        "# Sample Roadmap\n\n"
        "- 📋 [ANTS-1299] **Unsectioned.** Body.\n\n"
        "## Current\n\n"
        "- 📋 [ANTS-1300] **Planned one.** Body.\n\n"
        "# 0.6.x archive\n\n"
        "## Old\n\n"
        "### Older\n\n"
        "- ✅ [ANTS-1100] **Shipped one.** Body.\n\n"
        "# 0.5.x archive\n\n"
        "## Oldest\n\n"
        "- 🚫 [ANTS-1050] **Dropped one.** Body.\n");
    using RD = RoadmapDialog;
    const unsigned all = RD::ShowDone | RD::ShowPlanned | RD::ShowInProgress
                       | RD::ShowConsidered | RD::ShowDropped;
    RD::CardRenderOptions opts;
    const QString html = RD::renderCardsHtml(
        md, all, {}, QStringLiteral("default"), RD::SortOrder::Document,
        QString(), {}, opts);
    QStringList seen;
    auto it = QRegularExpression(QStringLiteral(
        "<span class=\"rm-totals\">(.*?)</span>")).globalMatch(html);
    while (it.hasNext())
        seen << it.next().captured(1).replace(QStringLiteral("&nbsp;"),
                                              QStringLiteral(" ")).simplified();
    ASSERT_EQ(seen.size(), 3) << html.toStdString();
    EXPECT_EQ(seen.at(0).toStdString(), "✅ 0 🚧 0 📋 2 💭 0 🚫 0");
    EXPECT_EQ(seen.at(1).toStdString(), "✅ 1 🚧 0 📋 0 💭 0 🚫 0");
    EXPECT_EQ(seen.at(2).toStdString(), "✅ 0 🚧 0 📋 0 💭 0 🚫 1");
}
