#include "roadmapdialog.h"
#include "roadmapmigrate.h"  // ANTS-6964 — parseArchiveName, the archive-name rule

#include "coloredtabbar.h"     // for ClaudeTabIndicator::color (ToolUse yellow)
#include "config.h"
#include "projectsettings.h"   // ANTS-3771 — the declared id format
#include "dialogchrome.h"      // ANTS-1242 — frameless dialog chrome
#include "futurecallback.h"    // ANTS-8007
#include "roadmapindex.h"      // ANTS-1287 — canonical home for heading/slug helpers
// ANTS-3793 — the read seam and the store behind it. Included HERE and not in
// roadmapdialog.h: roadmapstore.h pulls <QSqlDatabase>, and ants_dialogs_lib
// links the store PRIVATE.
#include "roadmapsource.h"
#include "roadmapstore.h"
#include "roadmapshortcutsdialog.h"  // ANTS-1236 — `?` cheatsheet overlay
#include "themes.h"
#include "hostexec.h"   // ANTS-5598 — git and gh run on the host inside a Flatpak

#include <QAbstractTextDocumentLayout>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QApplication>
#include <QClipboard>
#include <QListWidget>
#include <QMenu>
#include <QPalette>
#include <QProcess>
#include <QThreadPool>
#include <QPromise>
#include <QFuture>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSplitter>
#include <QStringBuilder>
#include <QShowEvent>
#include <QTabBar>
#include <QToolButton>      // ANTS-4412 — collapsed filter controls
#include <QWidgetAction>    // ANTS-4412 — checkboxes hosted inside a QMenu
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTextTable>
#include <QTextFrame>
#include <functional>
#include <QTimer>

#include <cctype>
#include <QVBoxLayout>

namespace {

// Status emojis the ROADMAP legend documents. Keep in lock-step with
// the legend block at the top of ROADMAP.md and with INV-3 of the
// roadmap_viewer feature test.
// ANTS-3764 — the status-emoji vocabulary moved to roadmapparse.h with the
// parser that reads it. Pulled back into scope here for kFilterRows.
using RoadmapParse::kEmojiDone;
using RoadmapParse::kEmojiPlanned;
using RoadmapParse::kEmojiInProgress;
using RoadmapParse::kEmojiConsidered;
using RoadmapParse::kEmojiDropped;

// ANTS-6908 — the dialog's one table of status filters. Every list the
// dialog keeps per status reads it: the count columns and the title's totals
// (in row order), the Status menu's checkboxes and their saved names, the
// screen-reader labels (ANTS-1235) and the glyphs bulletPayload strips. The
// five lifecycle statuses come first; the last row is "currently being
// tackled", a filter with no glyph and no count column. QT_TR_NOOP marks the
// strings for lupdate; RoadmapDialog's tr() resolves them at use.
struct FilterRow {
    const char *glyph;     // nullptr on the Current row
    unsigned bit;          // RoadmapDialog::Filter
    const char *key;       // the name in the saved filter JSON
    const char *label;     // statusAccessibleLabel's answer
    const char *boxText;   // the checkbox's visible text
    const char *boxName;   // the checkbox's objectName
    const char *boxA11y;   // the checkbox's accessibleName
};
constexpr FilterRow kFilterRows[] = {
    {kEmojiDone, RoadmapDialog::ShowDone, "done", QT_TR_NOOP("shipped"),
     QT_TR_NOOP("✅ Shipped"), "roadmap-filter-done", QT_TR_NOOP("Show shipped items")},
    {kEmojiInProgress, RoadmapDialog::ShowInProgress, "in_progress",
     QT_TR_NOOP("in progress"), QT_TR_NOOP("🚧 In progress"),
     "roadmap-filter-in-progress", QT_TR_NOOP("Show in-progress items")},
    {kEmojiPlanned, RoadmapDialog::ShowPlanned, "planned", QT_TR_NOOP("planned"),
     QT_TR_NOOP("📋 Planned"), "roadmap-filter-planned", QT_TR_NOOP("Show planned items")},
    {kEmojiConsidered, RoadmapDialog::ShowConsidered, "considered",
     QT_TR_NOOP("considered"), QT_TR_NOOP("💭 Considered"),
     "roadmap-filter-considered", QT_TR_NOOP("Show considered items")},
    {kEmojiDropped, RoadmapDialog::ShowDropped, "dropped", QT_TR_NOOP("dropped"),
     QT_TR_NOOP("🚫 Dropped"), "roadmap-filter-dropped", QT_TR_NOOP("Show dropped items")},
    {nullptr, RoadmapDialog::ShowCurrent, "current", nullptr,
     QT_TR_NOOP("Currently being tackled"), "roadmap-filter-current",
     QT_TR_NOOP("Show only items currently being worked on")},
};
constexpr size_t kStatusRows = std::size(RoadmapParse::kStatuses);
static_assert(std::size(kFilterRows) == kStatusRows + 1,
              "one row per lifecycle status, then the Current row");

// The kFilterRows index of a status glyph, or -1 for a bullet with none.
int statusRowOf(const QString &glyph) {
    for (size_t i = 0; i < kStatusRows; ++i)
        if (glyph == QString::fromUtf8(kFilterRows[i].glyph)) return int(i);
    return -1;
}

// The dialog's tabs, left to right: tab i shows kTabs[i].preset. Adding the
// tabs, the tab click and applyPreset's tab sync all read this table.
struct TabRow {
    RoadmapDialog::Preset preset;
    const char *label;   // QT_TR_NOOP; RoadmapDialog's tr() resolves it
};
constexpr TabRow kTabs[] = {
    {RoadmapDialog::Preset::Full,      QT_TR_NOOP("Full roadmap")},
    {RoadmapDialog::Preset::History,   QT_TR_NOOP("History")},
    {RoadmapDialog::Preset::Current,   QT_TR_NOOP("Current")},
    {RoadmapDialog::Preset::Next,      QT_TR_NOOP("Next")},
    {RoadmapDialog::Preset::FarFuture, QT_TR_NOOP("Far Future")},
    {RoadmapDialog::Preset::Custom,    QT_TR_NOOP("Custom")},
};
// Custom is the highest preset by convention (restoreViewState relies on it
// too), so a preset added before it and missing here fails the size check;
// one listed twice fails the second.
static_assert(std::size(kTabs) == size_t(RoadmapDialog::Preset::Custom) + 1,
              "one tab per preset");
static_assert([] {
    for (int p = 0; p < int(std::size(kTabs)); ++p) {
        int seen = 0;
        for (const TabRow &tab : kTabs) seen += int(tab.preset) == p;
        if (seen != 1) return false;
    }
    return true;
}(), "kTabs holds each preset once");

int tabIndexOf(RoadmapDialog::Preset p) {
    for (size_t i = 0; i < std::size(kTabs); ++i)
        if (kTabs[i].preset == p) return int(i);
    return -1;   // unreachable: the static_asserts above hold every preset
}

// ANTS-1236 — file-scope cheatsheet data table. Single source of truth
// for the Roadmap dialog's keyboard surface; the cheatsheet sub-dialog
// reads through `roadmapShortcutRows()` (defined below) and the
// feature test source-greps these literal byte sequences (INV-1 / INV-2
// / INV-5 / INV-8 — see docs/specs/ANTS-1236-roadmapdialog-v2-keyboard-shortcut.md § 4).
//
// Adding a shortcut: bump the row count below + the test's exact-10
// assertions in tests/features/roadmap_shortcuts_cheatsheet/ in the
// same commit. The static_assert guards against silent drift.
struct ShortcutRow { const char *keys; const char *action; };
constexpr ShortcutRow kRoadmapShortcuts[] = {
    {"?",              QT_TR_NOOP("Show this cheatsheet")},
    {"/",              QT_TR_NOOP("Focus search box")},
    {"Esc",            QT_TR_NOOP("Close dialog")},
    {"F5",             QT_TR_NOOP("Refresh from disk")},
    {"Ctrl+C",         QT_TR_NOOP("Copy selection")},
    {"Ctrl+A",         QT_TR_NOOP("Select all")},
    {"↑ ↓",            QT_TR_NOOP("Scroll one line")},
    {"PgUp PgDn",      QT_TR_NOOP("Scroll one page")},
    {"Home End",       QT_TR_NOOP("Jump to top / bottom")},
    {"Tab Shift+Tab",  QT_TR_NOOP("Move focus to next / previous control")},
};
static_assert(std::size(kRoadmapShortcuts) == 10,
              "ANTS-1234/1236 INV-1: cheatsheet row count must match the test's "
              "exact-10 assertion. Bump both in lock-step when adding a new "
              "shortcut.");

QString htmlEscape(QString s) {
    s.replace('&', QStringLiteral("&amp;"));
    s.replace('<', QStringLiteral("&lt;"));
    s.replace('>', QStringLiteral("&gt;"));
    // Escape '"' too: htmlEscape output lands in HTML *attribute* position in
    // several card sinks (href="ants://…/%1", id="rm-%1") where rec.id is
    // attacker-influenceable via a hostile ROADMAP.md bold-ID. Without this a
    // '"' in the id breaks out of the attribute (CWE-79, markup-injection).
    s.replace('"', QStringLiteral("&quot;"));
    return s;
}

// ANTS-1106 + ANTS-1150 — Kind facet entries. Lifted to file scope
// so the ctor's build loop and the persisted-Kind-filter restore
// iterate the same source-of-truth table. Adding a new Kind here
// is a one-touch change: a new checkbox appears + the new value
// participates in persistence. objectNames are kept as literal
// strings so existing source-grep tests
// (`tests/features/roadmap_kind_facets/`) can pin them.
struct KindEntry {
    const char *value;
    const char *objectName;
    const char *labelTxt;
};
constexpr KindEntry kKinds[] = {
    {"implement",  "roadmap-filter-kind-implement",  "✨ implement"},
    {"fix",        "roadmap-filter-kind-fix",        "🐛 fix"},
    {"audit-fix",  "roadmap-filter-kind-audit-fix",  "🔍 audit-fix"},
    {"review-fix", "roadmap-filter-kind-review-fix", "🔁 review-fix"},
    {"doc",        "roadmap-filter-kind-doc",        "📚 doc"},
    {"doc-fix",    "roadmap-filter-kind-doc-fix",    "📝 doc-fix"},
    {"refactor",   "roadmap-filter-kind-refactor",   "🏗 refactor"},
    {"test",       "roadmap-filter-kind-test",       "🧪 test"},
    {"chore",      "roadmap-filter-kind-chore",      "🧹 chore"},
    {"release",    "roadmap-filter-kind-release",    "🚢 release"},
    {"research",   "roadmap-filter-kind-research",   "🔬 research"},
    {"ux",         "roadmap-filter-kind-ux",         "🎨 ux"},
    // ANTS-5088 — the rest of roadmap-format.md § 3.5.3's enum
    // (RoadmapParse::canonicalKinds()); with twelve, these kinds could not be
    // filtered and any kind filter hid them.
    {"perf",          "roadmap-filter-kind-perf",          "⚡ perf"},
    {"optimize",      "roadmap-filter-kind-optimize",      "🚀 optimize"},
    {"security",      "roadmap-filter-kind-security",      "🔒 security"},
    {"feature",       "roadmap-filter-kind-feature",       "🧩 feature"},
    {"enhancement",   "roadmap-filter-kind-enhancement",   "🌱 enhancement"},
    {"investigate",   "roadmap-filter-kind-investigate",   "🕵 investigate"},
    {"accessibility", "roadmap-filter-kind-accessibility", "♿ accessibility"},
    {"package",       "roadmap-filter-kind-package",       "📦 package"},
    {"marketing",     "roadmap-filter-kind-marketing",     "📣 marketing"},
};

// ANTS-1238 — per-density-tier CSS px values + vertical-padding
// scale, looked up by renderCardsHtml when building the embedded
// `<style>` block. Cozy is the default tier (INV-1 locks default==Cozy;
// ANTS-2211 raised its meta/label tier to 12 px, so Cozy is no longer
// byte-equal to the pre-1238 renderer for those classes). Compact /
// Comfortable are -2 / +2 shifts on the body / heading / code groups,
// except h4Px (Compact -1) and metaPx (Compact -1, Comfortable +1); the meta
// + label tier has an 11 px floor (INV-8; raised from 9 px by ANTS-2211).
// Spec:
// docs/specs/ANTS-1238-roadmapdialog-v2-density-toggle-compact.md § 2.f.
//
// Field naming mirrors the spec: bodyPx covers `body`,
// `.rm-summary`, `.rm-state`, `.rm-section-toggle`,
// `.rm-body-first`, `.rm-body-line` (all at the same value per
// tier). h1Px..h4Px cover the four heading levels. codePx
// covers `code`, `.rm-toggle`, `.rm-id`, `td`, `th`. metaPx
// covers `.rm-kind`, `.rm-count`, `.rm-col-datekind`, `.rm-date`.
// labelPx is `.rm-state-label`; at Compact it shares the 11 px
// floor with metaPx (ANTS-2211). Vertical padding scales: pMargin is `p` `margin:Npx 0`; hMarginTop /
// hMarginBottom are h1-h4 `margin:Tpx 0 Bpx 0`; cardPaddingY /
// cardPaddingX are `.rm-card` `padding:Ypx Xpx`; cardMargin
// is `.rm-card` `margin:Npx 0`; bodyFirstPaddingTop /
// bodyFirstMarginTop are `.rm-body-first` top spacing.
struct DensityTier {
    int bodyPx;
    int h1Px, h2Px, h3Px, h4Px;
    int codePx;
    int metaPx;
    int labelPx;
    int pMargin;
    int hMarginTop, hMarginBottom;
    int cardPaddingY, cardPaddingX;
    int cardMargin;
    int bodyFirstPaddingTop;
    int bodyFirstMarginTop;
    // ANTS-3762 — the floor width of the card grid's meta column (#id +
    // toggle); see applyCardColumnGrid. It scales with the tier because the
    // text in it does.
    int colMetaPx;
};
// ANTS-5604 — the card view is ONE table of this many columns: state or
// chevron, five status counts, a heading's label ("0.7.0", "Backlog"; a
// card's kind spans the counts and this), summary or heading text, date
// kind, date, and #id + toggle.
constexpr int kColFirstCount = 1;
constexpr int kCountColumns = 5;
constexpr int kColLabel = kColFirstCount + kCountColumns;
// A card's kind cell spans the count columns and the label column.
constexpr int kKindSpan = kColLabel - kColFirstCount + 1;
constexpr int kColSummary = kColLabel + 1;
constexpr int kColDateKind = kColSummary + 1;
constexpr int kColDate = kColDateKind + 1;
// The last column, kGridColumns - 1, holds #id + toggle.
constexpr int kGridColumns = kColDate + 2;
constexpr DensityTier kDensityTable[3] = {
    // Compact: -2 px tier; label + meta groups floored at 11 px (ANTS-2211,
    // raised from 9 px for readability).
    {/*bodyPx*/11, /*h1Px*/14, /*h2Px*/11, /*h3Px*/10, /*h4Px*/10,
     /*codePx*/10, /*metaPx*/11, /*labelPx*/11,
     /*pMargin*/1, /*hMarginTop*/2, /*hMarginBottom*/1,
     /*cardPaddingY*/2, /*cardPaddingX*/6, /*cardMargin*/1,
     /*bodyFirstPaddingTop*/2, /*bodyFirstMarginTop*/1,
     /*colMetaPx*/68},
    // Cozy: current default. (ANTS-2211 raised the meta + label tier to
    // 12 px for readability, so Cozy is no longer byte-equal to the
    // pre-1238 renderer for those two classes; INV-1 default==Cozy holds.)
    {/*bodyPx*/13, /*h1Px*/16, /*h2Px*/13, /*h3Px*/12, /*h4Px*/11,
     /*codePx*/12, /*metaPx*/12, /*labelPx*/12,
     /*pMargin*/3, /*hMarginTop*/4, /*hMarginBottom*/2,
     /*cardPaddingY*/4, /*cardPaddingX*/8, /*cardMargin*/2,
     /*bodyFirstPaddingTop*/4, /*bodyFirstMarginTop*/2,
     /*colMetaPx*/76},
    // Comfortable: +2 px tier, more vertical headroom.
    {/*bodyPx*/15, /*h1Px*/18, /*h2Px*/15, /*h3Px*/14, /*h4Px*/13,
     /*codePx*/14, /*metaPx*/13, /*labelPx*/12,
     /*pMargin*/5, /*hMarginTop*/6, /*hMarginBottom*/4,
     /*cardPaddingY*/6, /*cardPaddingX*/12, /*cardMargin*/4,
     /*bodyFirstPaddingTop*/6, /*bodyFirstMarginTop*/3,
     /*colMetaPx*/86},
};
static_assert(std::size(kDensityTable) == 3,
              "kDensityTable must keep one row per Density enum value.");

QString densityToString(RoadmapDialog::Density d) {
    switch (d) {
        case RoadmapDialog::Density::Compact:     return QStringLiteral("compact");
        case RoadmapDialog::Density::Cozy:        return QStringLiteral("cozy");
        case RoadmapDialog::Density::Comfortable: return QStringLiteral("comfortable");
    }
    return QStringLiteral("cozy");
}

RoadmapDialog::Density densityFromString(const QString &s) {
    if (s == QStringLiteral("compact"))     return RoadmapDialog::Density::Compact;
    if (s == QStringLiteral("comfortable")) return RoadmapDialog::Density::Comfortable;
    // Includes "cozy" + any unknown/empty value — INV-4 fallback.
    return RoadmapDialog::Density::Cozy;
}

int densityToIndex(RoadmapDialog::Density d) {
    return static_cast<int>(d);
}

// ANTS-1238 § 3.a — bounds-clamps out-of-range indices to Cozy.
// QComboBox::currentIndexChanged can fire with -1 when its model
// is cleared; defensive clamp avoids out-of-bounds access on
// kDensityTable.
RoadmapDialog::Density indexToDensity(int idx) {
    if (idx == 0) return RoadmapDialog::Density::Compact;
    if (idx == 2) return RoadmapDialog::Density::Comfortable;
    return RoadmapDialog::Density::Cozy;
}

const DensityTier &tierFor(RoadmapDialog::Density d) {
    return kDensityTable[static_cast<int>(d)];
}

// ANTS-1287: headingLevel moved to RoadmapIndex namespace. The
// using-declaration is at file scope (after the anonymous namespace
// closes) — see just before parseBullets.

QString tocAnchorAt(int index) {
    return QStringLiteral("roadmap-toc-%1").arg(index);
}

// Backtick → <code>…</code> + **bold** → <strong>…</strong>.
// ANTS-1139 (0.7.70) added the bold pass per indie-review L7
// H-6 — pre-fix code rendered the literal `**` characters in
// body prose, defeating the format-spec invariant that every
// bullet has a "**bold headline**". Order matters: htmlEscape
// first (so `&`/`<`/`>` in user content don't smuggle markup),
// then code (so `**` inside `` ` `` doesn't get bolded), then
// bold.
QString applyInline(const QString &line) {
    QString s = htmlEscape(line);
    static const QRegularExpression rxCode(QStringLiteral("`([^`]+)`"));
    s.replace(rxCode,
              QStringLiteral("<code style=\"font-family:monospace\">\\1</code>"));
    // ANTS-1547 — lazy `(.+?)` instead of `[^*]+` so the regex still
    // matches when the bold span wraps an inline-code segment that
    // itself contains a `*` (e.g. `**foo `bar_*` baz**`). The pre-1547
    // exclusion broke parsing for ANTS-1518 / 1529 -shaped bullets.
    static const QRegularExpression rxBold(QStringLiteral("\\*\\*(.+?)\\*\\*"));
    s.replace(rxBold, QStringLiteral("<strong>\\1</strong>"));
    return s;
}

// ANTS-5611 — a prose line as Markdown would show it: no leading `>` quote
// marker, and `[text](target)` as its text alone. The viewer opens no links
// (setOpenLinks(false)), so the target has nothing to do. Splitting on the
// backtick leaves a code span's text as written: the odd parts are code.
QString proseMarkdownText(const QString &line) {
    static const QRegularExpression rxQuote(QStringLiteral("^\\s*(>\\s?)+"));
    static const QRegularExpression rxLink(
        QStringLiteral("\\[([^\\]]+)\\]\\([^)\\s]+\\)"));
    QString s = line;
    s.remove(rxQuote);
    QStringList parts = s.split(QLatin1Char('`'));
    for (int p = 0; p < parts.size(); p += 2)
        parts[p].replace(rxLink, QStringLiteral("\\1"));
    return parts.join(QLatin1Char('`'));
}

// Normalise a string for fuzzy matching: lowercase, hyphens/underscores
// → space, runs of whitespace collapsed, trailing punctuation trimmed.
QString normaliseForMatch(const QString &in) {
    QString out;
    out.reserve(in.size());
    QChar last;
    for (QChar c : in) {
        QChar n = c.toLower();
        if (n == '-' || n == '_' || n == '/' || n == '\\') n = ' ';
        if (!n.isLetterOrNumber() && n != ' ') continue;
        if (n == ' ' && last == ' ') continue;
        out.append(n);
        last = n;
    }
    return out.trimmed();
}

// Strip a leading status emoji + bold marker from a bullet body. Used
// before the substring match for current-work signals so a bullet that
// starts with `✅ **State-dot palette**` matches a CHANGELOG line that
// reads "State-dot palette".
// ANTS-7341 — trims a view and copies only what it keeps.
QString bulletPayload(QStringView body) {
    auto stripPrefix = [&](const char *needle) {
        const QString glyph = QString::fromUtf8(needle);
        if (body.startsWith(glyph)) {
            body = body.mid(glyph.size());
            while (!body.isEmpty() && body.front().isSpace()) body = body.mid(1);
        }
    };
    for (size_t i = 0; i < kStatusRows; ++i) stripPrefix(kFilterRows[i].glyph);
    if (body.startsWith(u"**")) body = body.mid(2);
    // Only a closing `**` starting before column 80 cuts, and one starting at
    // column 79 ends at 80, so the first 81 characters hold every one.
    const qsizetype closeBold = body.left(81).indexOf(u"**");
    if (closeBold > 0 && closeBold < 80) body.truncate(closeBold);
    if (body.size() > 80) body.truncate(80);
    return body.toString();
}

// The current-work match. It is substring either way round, so a short
// string ("fix", "tests") would sit inside almost every bullet or signal and
// mark them all current. Both sides must be at least this long.
constexpr qsizetype kMinCurrentMatchChars = 6;

class CurrentMatcher {
public:
    explicit CurrentMatcher(const QStringList &currentWorkSignals) {
        m_signals.reserve(currentWorkSignals.size());
        for (const QString &s : currentWorkSignals) {
            const QString f = normaliseForMatch(s);
            if (f.size() >= kMinCurrentMatchChars) m_signals.append(f);
        }
    }
    bool operator()(const QString &bulletBody) const {
        if (m_signals.isEmpty()) return false;
        const QString fHay = normaliseForMatch(bulletPayload(bulletBody));
        if (fHay.size() < kMinCurrentMatchChars) return false;
        for (const QString &s : m_signals) {
            if (fHay.contains(s) || s.contains(fHay)) return true;
        }
        return false;
    }

private:
    QStringList m_signals;
};

// Read CHANGELOG.md `[Unreleased]` block bullets — first 80 characters
// of each `^- ` or `^  - ` line, no leading whitespace, no leading
// markers. Stops at the next `^## ` heading.
QStringList readUnreleasedBullets(const QString &changelogPath) {
    QStringList out;
    QFile f(changelogPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return out;
    bool inBlock = false;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        if (line.startsWith(QStringLiteral("## "))) {
            // ANTS-5088 — the heading that closes [Unreleased] ends the read;
            // every released section below it is never needed.
            if (inBlock) break;
            inBlock = line.contains(QStringLiteral("[Unreleased]"),
                                    Qt::CaseInsensitive);
            continue;
        }
        if (!inBlock) continue;
        if (!line.startsWith(QStringLiteral("- ")) &&
            !line.startsWith(QStringLiteral("* "))) continue;
        QString body = line.mid(2).trimmed();
        // Drop common emphasis markers.
        body.remove(QStringLiteral("**"));
        if (body.size() > 80) body.truncate(80);
        if (!body.isEmpty()) out.append(body);
    }
    return out;
}

// The subjects of `git log -n 5 --format=%s`, trimmed to their meaningful
// slice. ANTS-5088 — a parse of output already in hand: the dialog runs the
// process asynchronously (refreshRecentCommitsIfStale), not on the GUI thread.
QStringList recentCommitSubjectsFrom(const QByteArray &gitLogOut) {
    QStringList out;
    const QString stdoutStr = QString::fromUtf8(gitLogOut);
    for (const QString &raw : stdoutStr.split('\n', Qt::SkipEmptyParts)) {
        const QString s = raw.trimmed();
        // Skip mechanical commits (release bumps, merges, reverts).
        static const QRegularExpression rxRelease(QStringLiteral("^\\d+\\.\\d+\\.\\d+:"));
        if (rxRelease.match(s).hasMatch()) continue;
        if (s.startsWith(QStringLiteral("Merge "))) continue;
        if (s.startsWith(QStringLiteral("Revert "))) continue;
        // Trim trailing parens/citations and take the meaningful slice.
        QString slice = s;
        const int dashPos = slice.indexOf(QStringLiteral(" — "));
        const int colonPos = slice.indexOf(QStringLiteral(": "));
        int cut = -1;
        if (dashPos > 0 && (colonPos < 0 || dashPos < colonPos)) cut = dashPos + 3;
        else if (colonPos > 0) cut = colonPos + 2;
        if (cut > 0 && cut < slice.size()) slice = slice.mid(cut);
        if (slice.size() > 80) slice.truncate(80);
        if (!slice.isEmpty()) out.append(slice);
    }
    return out;
}

// Reorder a markdown document so its top-level (`## `) sections appear
// in reverse order. Preamble (everything above the first `## `) and
// per-section content stay intact; only the section sequence flips.
// Used by prepareSource() when SortOrder is DescendingChronological; the
// dialog keeps its result per read (ANTS-7316), so it needs no memo of its own.
QString reverseTopLevelSections(const QString &markdownText) {
    const QStringList lines = markdownText.split('\n');
    // ANTS-7023 — a fenced or commented `## ` is not a section, so it never
    // splits one; the slug walk's reversed order rests on this.
    const QVector<bool> quoted = RoadmapIndex::quotedLineMask(lines);
    QStringList preamble;
    QVector<QStringList> sections;
    QStringList *currentSection = nullptr;

    for (int i = 0; i < lines.size(); ++i) {
        const QString &line = lines[i];
        if (!quoted[i] && line.startsWith(QStringLiteral("## "))) {
            sections.push_back(QStringList());
            currentSection = &sections.last();
            currentSection->append(line);
            continue;
        }
        if (currentSection) {
            currentSection->append(line);
        } else {
            preamble.append(line);
        }
    }

    if (sections.isEmpty()) return markdownText;

    QStringList out;
    out.reserve(lines.size());
    out += preamble;
    for (int i = sections.size() - 1; i >= 0; --i) {
        out += sections[i];
    }
    return out.join('\n');
}

// ANTS-5088 — the current-work row tint: the ToolUse colour at 8% alpha,
// derived so it follows that colour rather than repeating it as a literal
// (dialogs.md D1).
QString currentWorkTint() {
    const QColor c =
        ClaudeTabIndicator::color(ClaudeTabIndicator::Glyph::ToolUse);
    return QStringLiteral("rgba(%1,%2,%3,0.08)")
        .arg(c.red()).arg(c.green()).arg(c.blue());
}

// If `predicate` has the form `id:NNNN` or `id:SNNNN` (case-insensitive),
// return a pattern matching the `-NNNN]` tail of an `[<prefix>-NNNN]` token,
// any leading zeros on either side ignored, so `id:512` and `id:0512` both
// find `[ANTS-0512]`. Returns an empty string otherwise.
QString idShorthandPattern(const QString &predicate) {
    if (!predicate.startsWith(QStringLiteral("id:"), Qt::CaseInsensitive))
        return QString();
    QStringView digits = QStringView{predicate}.mid(3).trimmed();
    const bool synthesis = digits.startsWith(u'S', Qt::CaseInsensitive);
    if (synthesis) digits = digits.mid(1);
    if (digits.isEmpty()) return QString();
    for (const QChar ch : digits)
        if (ch < u'0' || ch > u'9') return QString();
    while (digits.size() > 1 && digits.front() == u'0') digits = digits.mid(1);
    // The leading '-' and the closing bracket anchor it, so `-42]` won't
    // match `-142]` or `-420]`.
    return QStringLiteral("-") + (synthesis ? QStringLiteral("S") : QString())
         + QStringLiteral("0*") + digits.toString() + QStringLiteral("\\]");
}

}  // namespace

unsigned RoadmapDialog::filterFor(Preset p) {
    switch (p) {
        case Preset::Full:
            return ShowDone | ShowPlanned | ShowInProgress |
                   ShowConsidered | ShowDropped | ShowCurrent;
        case Preset::History:
            return ShowDone | ShowDropped;   // ANTS-4977 — both closed
        case Preset::Current:
            return ShowInProgress | ShowCurrent;
        case Preset::Next:
            return ShowPlanned;
        case Preset::FarFuture:
            return ShowConsidered;
        case Preset::Custom:
            return 0;
    }
    return 0;
}

RoadmapDialog::SortOrder RoadmapDialog::sortFor(Preset p) {
    if (p == Preset::History) return SortOrder::DescendingChronological;
    return SortOrder::Document;
}


QStringList RoadmapDialog::collectCurrentWorkSignals() {
    // ANTS-2012 — rebuild() runs on every search keystroke, so neither signal
    // may be recomputed per call. ANTS-5088 — the CHANGELOG half is keyed on
    // the file's stamp, and the commit half never blocks: it returns what the
    // last `git log` produced and starts the next one in the background.
    if (!m_changelogPath.isEmpty()) {
        const QFileInfo fi(m_changelogPath);
        const QString stamp = QString::number(fi.lastModified().toMSecsSinceEpoch())
                              + QLatin1Char(':') + QString::number(fi.size());
        if (stamp != m_unreleasedStamp) {
            m_unreleasedBullets = readUnreleasedBullets(m_changelogPath);
            m_unreleasedStamp = stamp;
        }
    }
    refreshRecentCommitsIfStale();
    return m_unreleasedBullets + m_recentCommits;
}

void RoadmapDialog::refreshRecentCommitsIfStale() {
    // New commits surface within this long of landing. A monotonic clock, so a
    // wall-clock step cannot hold a stale answer or force a re-run.
    constexpr qint64 kExternalSignalsTtlMs = 5000;
    if (m_commitsProc) return;                       // one at a time
    if (m_commitsAge.isValid() && m_commitsAge.elapsed() < kExternalSignalsTtlMs)
        return;
    if (m_roadmapPath.isEmpty()) return;

    auto *git = new QProcess(this);
    m_commitsProc = git;
    m_commitsAge.start();
    git->setWorkingDirectory(QFileInfo(m_roadmapPath).absolutePath());
    connect(git, &QProcess::finished, this,
            [this, git](int code, QProcess::ExitStatus status) {
        git->deleteLater();
        // Best-effort, as before: no git, not a repo → no commit signal.
        const QStringList subjects =
            (status == QProcess::NormalExit && code == 0)
                ? recentCommitSubjectsFrom(git->readAllStandardOutput())
                : QStringList();
        if (subjects == m_recentCommits) return;
        m_recentCommits = subjects;
        scheduleRebuild();
    });
    connect(git, &QProcess::errorOccurred, this, [git](QProcess::ProcessError e) {
        // A process that never started emits no finished(); release it here.
        // Any other error ends in finished(). The blame handler shares this
        // rule (ANTS-6217).
        if (e == QProcess::FailedToStart) git->deleteLater();
    });
    HostExec::start(*git, QStringLiteral("git"),
                    {QStringLiteral("log"), QStringLiteral("-n"), QStringLiteral("5"),
                     QStringLiteral("--format=%s")});
}

// ANTS-1154-INV-5: slugify a heading string for section-tracking.
// Lowercase, non-alphanumeric runs collapse to `-`, leading/trailing
// dashes trimmed. Stable across heading reorders so persisted
// expand-state survives section moves.
// ANTS-1287: headingLevel + slugifyHeading + uniqueSlug moved to
// RoadmapIndex. File-scope using-declarations preserve the unqualified
// call surface for parseBullets, extractToc, renderCardsHtml. See docs/specs/ANTS-1287-roadmap-query-indexed-parser-cache.md § 7.
using RoadmapIndex::headingLevel;
using RoadmapIndex::uniqueSlug;

namespace {
// ANTS-5213 — the slug of every `##`/`###` heading, in the order the card
// renderer's walk meets them. Slugs are given in DOCUMENT order, the order
// parseBullets and the store use, and then follow their sections when
// `reversed` flips the top-level sections the way reverseTopLevelSections
// does. Numbering the reversed text instead gave a repeated heading
// ("### Performance" under three releases) another section's slug on the
// History tab, so its cards sat under the wrong release and opening it
// opened a different section than on every other tab.
QStringList headingSlugsInWalkOrder(const QString &markdownText,
                                    bool reversed) {
    QStringList preamble;
    QVector<QStringList> sections;
    const QStringList lines = markdownText.split('\n');
    RoadmapIndex::SectionWalk walk(lines);
    for (int i = 0; i < lines.size(); ++i) {
        const int level = walk.step(i);
        if (level < 0) continue;   // a quoted line
        if (lines[i].startsWith(QStringLiteral("## "))) sections.push_back({});
        if (!RoadmapIndex::isSectionLevel(level)) continue;
        (sections.isEmpty() ? preamble : sections.last()).append(walk.slug());
    }
    QStringList out = preamble;
    if (reversed) {
        for (auto it = sections.crbegin(); it != sections.crend(); ++it)
            out += *it;
    } else {
        for (const QStringList &section : std::as_const(sections))
            out += section;
    }
    return out;
}

// ANTS-6219 — replace each `@name@` in `css` with its value. A token with
// no entry stays as written, which the card tests catch.
QString fillCssTokens(QString css,
                      std::initializer_list<std::pair<QString, QString>> vars) {
    for (const auto &[name, value] : vars)
        css.replace(QLatin1Char('@') + name + QLatin1Char('@'), value);
    return css;
}
}  // namespace

// ANTS-7316 — see roadmapdialog.h.
struct RoadmapDialog::SourcePrep {
    QStringList lines;         // the sort-ordered text, split
    // ANTS-7010, ANTS-7023 — the lines parseBullets, extractToc and the slug
    // walk skip: quotedLineMask's two halves. A commented line is hidden; a
    // fenced one is neither a heading nor a bullet, but still shows as text.
    QVector<bool> fenced;
    QVector<bool> inComment;
    // ANTS-1239 / ANTS-5213 — every h2/h3 the card walk meets takes the next
    // slug from this list, so bySection[slug] keys match in every sort order.
    QStringList walkSlugs;
    // ANTS-5213 — built from the DOCUMENT-order text, as the bullets are.
    QVector<RoadmapIndex::Section> sectionIndex;
    // extractToc() of the sort-ordered text, so its anchors match the cards'.
    QVector<TocEntry> toc;
};

namespace {
RoadmapDialog::SourcePrep prepareSource(const QString &markdownText,
                                        RoadmapDialog::SortOrder sortOrder) {
    const bool reversed =
        sortOrder == RoadmapDialog::SortOrder::DescendingChronological;
    const QString sorted =
        reversed ? reverseTopLevelSections(markdownText) : markdownText;
    RoadmapDialog::SourcePrep p;
    p.lines = sorted.split('\n');
    p.fenced = RoadmapIndex::bulletScopedFenceMask(p.lines);
    p.inComment = RoadmapIndex::commentMask(p.lines, p.fenced);
    p.walkSlugs = headingSlugsInWalkOrder(markdownText, reversed);
    p.sectionIndex = RoadmapIndex::buildIndex(markdownText);
    p.toc = RoadmapDialog::extractToc(sorted);
    return p;
}
}  // namespace

QVector<bool> RoadmapDialog::currentFlags(const QVector<BulletRecord> &bullets,
                                          const QStringList &currentWorkSignals) {
    const CurrentMatcher matches(currentWorkSignals);
    QVector<bool> flags;
    flags.reserve(bullets.size());
    for (const BulletRecord &rec : bullets) flags.append(matches(rec.body));
    return flags;
}

// ANTS-3764 — the parser moved to RoadmapParse (ants_core_lib). This
// forwarder is what keeps every existing RoadmapDialog::parseBullets() call
// site — the roadmap-query IPC verb, renderCardsHtml, the feature tests —
// compiling unchanged. The memo the old body carried moved with it.
QVector<RoadmapDialog::BulletRecord>
RoadmapDialog::parseBullets(const QString &markdownText) {
    return RoadmapParse::parseBullets(markdownText);
}

QString RoadmapDialog::storeProjectRoot() const {
    return projectRootFor(m_roadmapPath);
}

// ANTS-3793 § 2.2 — see roadmapdialog.h. The up-walk stops at the same `.git`
// boundary findRoadmapUnder()'s down-walk does, so the two are inverses on
// every layout that helper supports (`./`, `docs/`, `docs/private/`,
// `docs/internal/`, `.github/`).
QString RoadmapDialog::projectRootFor(const QString &roadmapPath) {
    if (roadmapPath.isEmpty()) return {};
    const QString canonical = QFileInfo(roadmapPath).canonicalFilePath();
    if (canonical.isEmpty()) return {};
    QString startDir = QFileInfo(canonical).path();
    QString dir = startDir;
    for (int depth = 0; depth < 64 && !dir.isEmpty(); ++depth) {
        if (QFileInfo::exists(dir + QStringLiteral("/.git"))) return dir;
        const QString parent = QFileInfo(dir).path();
        if (parent == dir) break;
        dir = parent;
    }
    return startDir;
}

// ANTS-5088 — the source is re-read only when a file it comes from moves, so a
// render per debounced keystroke or toggle reuses it. ANTS-7316 — each variant
// keeps its own read, so clearing a search does not re-read the live file, and
// the scroll anchor looks its ids up here rather than reading again on close.
// ANTS-3793 — the records resolve through the owner wrapper. ANTS-3863 —
// fromMemory, NOT fromFile: renderCardsHtml() needs this same text on every
// backend.
RoadmapDialog::SourceCache *RoadmapDialog::tabSource(QString *refusal) {
    const bool includeArchive = wantsHistoryLoad();
    SourceCache &src = m_sources[includeArchive ? 1 : 0];
    const QString stamp = sourceStamp(includeArchive);
    if (stamp == src.stamp) return &src;

    src = SourceCache{};
    QString liveError;
    QString text = loadRoadmapMarkdown(includeArchive, &liveError);
    ++m_sourceReads;
    if (!liveError.isEmpty()) {
        if (refusal) *refusal = liveError;
        return nullptr;
    }
    auto provider = RoadmapSource::RoadmapText::fromMemory(text);
    auto bullets = roadmapBullets(provider, includeArchive);
    if (!m_sourceError.isEmpty()) {
        if (refusal) *refusal = m_sourceError;
        return nullptr;
    }
    src.bullets = std::move(bullets);
    src.fromStore = m_lastReadFromStore;
    if (src.fromStore) src.legend = storeLegend();
    src.markdown = std::move(text);
    src.stamp = stamp;
    return &src;
}

// ANTS-3793 § 2.1 — the dialog's owner wrapper. Same three outcomes as
// RemoteControl's, presented differently: a refusal has no envelope to fill, so
// it lands in m_sourceError for rebuild() to render.
QVector<RoadmapDialog::BulletRecord>
RoadmapDialog::roadmapBullets(RoadmapSource::RoadmapText &text,
                              bool includeArchive) const {
    m_sourceError.clear();
    m_lastReadFromStore = false;
    const QString root = storeProjectRoot();
    // ANTS-3771 — one load per read, used on BOTH outcomes: the markdown
    // fallbacks below and the store seam. INV-13 is that they agree.
    const RoadmapParse::IdFormat idFormat = ProjectSettings::idFormatFor(root);
    // ANTS-3863 — three separate exits reach the same "not migrated, parse the
    // text" outcome and all three convert identically. Each is a full() and the
    // dispatch above them is not, which is the whole of the saving here.
    if (root.isEmpty())
        return RoadmapParse::parseBullets(text.full(), idFormat);

    if (!m_roadmapStore) {
        // § 2.2 rules 1 and 2: absent → markdown (the common case, and no
        // error); present but unopenable → refuse.
        RoadmapSource::ReadError openWhy = RoadmapSource::ReadError::None;
        QString openErr;
        m_roadmapStore = RoadmapSource::storeFor(RoadmapStore::defaultPath(),
                                                 &openWhy, &openErr);
        if (openWhy != RoadmapSource::ReadError::None) {
            m_sourceError = std::move(openErr);
            return {};
        }
    }
    if (!m_roadmapStore)
        return RoadmapParse::parseBullets(text.full(), idFormat);

    RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
    QString err;
    auto records = RoadmapSource::bulletsFor(*m_roadmapStore, root, text,
                                             includeArchive, &why, &err,
                                             idFormat);   // ANTS-3771
    if (records) {
        m_lastReadFromStore = true;
        return *records;
    }
    if (why != RoadmapSource::ReadError::None) {
        m_sourceError = std::move(err);
        return {};   // INV-1 — never the markdown behind the store's back
    }
    return RoadmapParse::parseBullets(text.full(), idFormat);
}

// ANTS-3793 § 2.3 — the stored legend, or nothing.
QHash<QString, QString> RoadmapDialog::storeLegend() const {
    QHash<QString, QString> out;
    if (!m_roadmapStore) return out;   // never opened ⇒ nothing migrated
    const QString root = storeProjectRoot();
    if (root.isEmpty()) return out;

    // The dispatch again, because migratedProject() yields only the id and
    // bulletsFor() does not hand it back — § 2.3 prices this second lookup.
    // ANTS-3863 — the dispatch alone, so the live file is read only as far as
    // the detector's window. loadMarkdown()'s own 8 MiB kPerFileCap is not lost
    // by the swap: kDetectorByteCap is stricter than the cap it replaces here,
    // and this function never calls full().
    auto text = RoadmapSource::RoadmapText::fromFile(m_roadmapPath);
    const auto projectId =
        RoadmapSource::migratedProject(*m_roadmapStore, root, text);
    if (!projectId) return out;
    const auto row = m_roadmapStore->readProject(*projectId);
    if (!row || row->legendText.isEmpty()) return out;

    // legendText is the RAW stored text — held that way so ANTS-3761's
    // byte-identity contract does not round-trip through a parse — so the
    // re-keying to status emoji happens in the seam, where a test can reach it.
    return RoadmapSource::legendByEmoji(row->legendText);
}

QVector<RoadmapDialog::TocEntry>
RoadmapDialog::extractToc(const QString &markdownText) {
    QVector<TocEntry> out;
    const QStringList lines = markdownText.split('\n');
    const QVector<bool> quoted = RoadmapIndex::quotedLineMask(lines);   // ANTS-7010, ANTS-7023
    int idx = 0;
    for (int i = 0; i < lines.size(); ++i) {
        if (quoted[i]) continue;
        QString text;
        const int level = headingLevel(lines[i], &text);
        if (level <= 0) continue;
        TocEntry e;
        e.level = level;
        e.text = text;
        e.anchor = tocAnchorAt(idx++);
        out.push_back(e);
    }
    return out;
}

RoadmapDialog::HeadingDate
RoadmapDialog::splitHeadingDate(const QString &heading) {
    // A date or a month ("2026-08"), optionally a range ("2026-05-10 →
    // 2026-05-11", "2026-04-07/08") or open-ended ("2026-04-28+").
    static const QRegularExpression rxDate(QStringLiteral(
        "(?<![\\d.])\\d{4}-\\d{2}(?:-\\d{2})?(?!\\d)"
        "(?:\\s*(?:→|–|/)\\s*(?:\\d{4}-\\d{2}-\\d{2}|\\d{2}))?\\+?"));
    // A kind is one or two plain words ("target", "user request").
    static const QRegularExpression rxKind(QStringLiteral(
        "^[A-Za-z][A-Za-z-]*(?: [A-Za-z][A-Za-z-]*)?$"));
    // Words between a dash and the date: "— shipped 2026-…".
    static const QRegularExpression rxDashKind(QStringLiteral(
        "—\\s*([A-Za-z][A-Za-z-]*(?: [A-Za-z][A-Za-z-]*)?):?\\s*$"));
    static const QRegularExpression rxSpaces(QStringLiteral("\\s{2,}"));
    static const QRegularExpression rxTrailing(QStringLiteral("[\\s—–:,-]+$"));

    // A heading's label is a version ("0.7.0", "0.7.50–0.7.59", "0.4.x")
    // or one word ("Backlog") before the first " — ".
    static const QRegularExpression rxLabel(QStringLiteral(
        "^(v?\\d+\\.\\d+(?:\\.(?:\\d+|x))?(?:\\s*[–-]\\s*\\d+\\.\\d+(?:\\.\\d+)?)?"
        "|[A-Za-z][A-Za-z-]*) — (.+)$"));
    const auto withLabel = [&](HeadingDate hd) {
        const QRegularExpressionMatch lm = rxLabel.match(hd.title);
        if (lm.hasMatch()) {
            hd.label = lm.captured(1);
            hd.title = lm.captured(2);
        }
        return hd;
    };

    HeadingDate out;
    out.title = heading;
    const QRegularExpressionMatch m = rxDate.match(heading);
    if (!m.hasMatch()) return withLabel(out);
    out.date = m.captured(0);
    const int ds = m.capturedStart(0);
    const int de = m.capturedEnd(0);

    const auto tidy = [&](QString s) {
        s.replace(rxSpaces, QStringLiteral(" "));
        s.replace(QStringLiteral(" )"), QStringLiteral(")"));
        s.replace(QStringLiteral("( "), QStringLiteral("("));
        s.replace(QStringLiteral(" — ("), QStringLiteral(" ("));
        s.remove(rxTrailing);
        return s.trimmed();
    };
    const auto strip = [](QString s) {
        while (!s.isEmpty() && (s.back().isSpace() || s.back() == u':'
                                || s.back() == u','))
            s.chop(1);
        while (!s.isEmpty() && (s.front().isSpace() || s.front() == u':'
                                || s.front() == u','))
            s.remove(0, 1);
        return s;
    };

    const int open = heading.lastIndexOf(QLatin1Char('('), ds);
    const int closedBefore = heading.lastIndexOf(QLatin1Char(')'), ds);
    const int close = heading.indexOf(QLatin1Char(')'), de);
    if (open >= 0 && open > closedBefore && close >= 0) {
        // Inside "( … )": a short word run before the date is its kind;
        // anything else stays in the parenthetical.
        const QString before = strip(heading.mid(open + 1, ds - open - 1));
        const QString after = strip(heading.mid(de, close - de));
        QString keep;
        if (rxKind.match(before).hasMatch()) {
            out.kind = before;
            keep = after;
        } else {
            keep = (before + QLatin1Char(' ') + after).trimmed();
        }
        QString rest = heading.left(open);
        if (!keep.isEmpty()) rest += QLatin1Char('(') + keep + QLatin1Char(')');
        rest += heading.mid(close + 1);
        out.title = tidy(rest);
        return withLabel(out);
    }

    QString before = heading.left(ds);
    const QRegularExpressionMatch km = rxDashKind.match(before);
    if (km.hasMatch()) {
        out.kind = km.captured(1);
        before = before.left(km.capturedStart(1));
    }
    out.title = tidy(before + QLatin1Char(' ') + heading.mid(de));
    return withLabel(out);
}

namespace {

// ANTS-1693 — one section's shown items, per status in kFilterRows' order.
// operator+= lets RoadmapIndex::rollupCounts bubble a child section's tally
// into its ancestors (the tree-walk the MCP section_index uses), so a parent
// chip sums its descendants.
struct SectionCounts {
    std::array<int, kStatusRows> byStatus{};
    int visible = 0;
    SectionCounts &operator+=(const SectionCounts &o) {
        for (size_t i = 0; i < kStatusRows; ++i) byStatus[i] += o.byStatus[i];
        visible += o.visible;
        return *this;
    }
};

// Which bullets a render shows (the status boxes, the Current signal, the
// Kind facets and the search box) and which it opens for the search.
struct CardFilter {
    unsigned filter;
    const QSet<QString> &kinds;
    // ANTS-1660 — match `[<prefix>-NNNN]` for any prefix via the `-NNNN]`
    // suffix.
    QString idPattern;
    QRegularExpression idMarker;
    QString plainSearch;
    bool plainSearchHasSpace;

    CardFilter(unsigned statusFilter, const QSet<QString> &kindFilter,
               const QString &searchPredicate)
        : filter(statusFilter), kinds(kindFilter),
          idPattern(idShorthandPattern(searchPredicate)), idMarker(idPattern),
          plainSearch(idPattern.isEmpty() ? searchPredicate.trimmed() : QString()),
          plainSearchHasSpace(plainSearch.contains(QLatin1Char(' '))) {}

    bool idSearch() const { return !idPattern.isEmpty(); }

    // `isCurrent` is asked only while the Current box is on.
    template <typename IsCurrent>
    bool passes(const RoadmapParse::BulletRecord &rec, IsCurrent &&isCurrent) const {
        // Status filter
        const int row = statusRowOf(rec.status);
        const bool statusOk = row >= 0 && (filter & kFilterRows[row].bit) != 0;
        // Current signal: rec is "current" if its body matches a
        // CHANGELOG/[Unreleased] or recent-commit fuzzy hit.
        // ANTS-1423 / ANTS-4977 — a closed status (shipped, dropped) shows as
        // current only while its own box is on. The signal includes
        // just-shipped items via CHANGELOG [Unreleased]; without the gate, ✅
        // bullets slip through the Current preset, which excludes ShowDone.
        const RoadmapParse::LifecycleStatus *ls = RoadmapParse::statusByGlyph(rec.status);
        const bool closedAndOff = row >= 0 && !statusOk && ls && !ls->open;
        const bool wantCurrent = (filter & RoadmapDialog::ShowCurrent) != 0;
        const bool isCur = wantCurrent && isCurrent(rec) && !closedAndOff;
        if (!statusOk && !isCur) return false;

        // Kind filter
        if (!kinds.isEmpty()) {
            if (rec.kind.isEmpty() || !kinds.contains(rec.kind))
                return false;
        }

        // Search predicate
        if (idSearch()) {
            if (!rec.body.contains(idMarker)) return false;
        }
        if (!plainSearch.isEmpty()) {
            // ANTS-7341 — a match across two fields holds the space joining
            // them, so a search with no space is looked for field by field.
            const bool found = plainSearchHasSpace
                ? (rec.id + QLatin1Char(' ') + rec.headline + QLatin1Char(' ')
                   + rec.layman + QLatin1Char(' ') + rec.body)
                      .contains(plainSearch, Qt::CaseInsensitive)
                : rec.id.contains(plainSearch, Qt::CaseInsensitive)
                      || rec.headline.contains(plainSearch, Qt::CaseInsensitive)
                      || rec.layman.contains(plainSearch, Qt::CaseInsensitive)
                      || rec.body.contains(plainSearch, Qt::CaseInsensitive);
            if (!found) return false;
        }
        return true;
    }

    // ANTS-1234 — auto-expand cards whose match lives in body-only
    // (continuation prose) so the matched substring is visible
    // without a manual expand click. Render-time only: never
    // mutates m_expandedItems (INV-5/INV-8 in docs/specs/ANTS-1234-roadmapdialog-v2-focus-esc-clear.md).
    // Guard: only fires when the predicate matches body but NOT
    // any of id / headline / layman — those are already visible
    // on the collapsed card so expansion would be redundant.
    bool opensForSearch(const RoadmapParse::BulletRecord &rec) const {
        const bool predicateOnlyInBody =
            !plainSearch.isEmpty() &&
            rec.body.contains(plainSearch, Qt::CaseInsensitive) &&
            !rec.id.contains(plainSearch, Qt::CaseInsensitive) &&
            !rec.headline.contains(plainSearch, Qt::CaseInsensitive) &&
            !rec.layman.contains(plainSearch, Qt::CaseInsensitive);
        const bool idJumpToThisCard = idSearch() && rec.body.contains(idMarker);
        return predicateOnlyInBody || idJumpToThisCard;
    }
};

// ANTS-1694 — duplicate [PROJ-NNNN] IDs, as the MCP flags them
// (roadmap_query's rcComputeDuplicateIds). A collision is display-harmless
// (each card's own data is correct) but makes roadmap_log flip/annotate
// locators ambiguous, so the view warns. Detected over ALL bullets — a
// duplicate is independent of the active status filter — keyed on the same
// canonical-ID predicate the MCP uses (anchors / hash nonces / hyphen-less
// legacy IDs can't collide). First-seen order keeps the banner stable across
// renders.
QStringList duplicateCanonicalIds(const QVector<RoadmapParse::BulletRecord> &bullets) {
    QHash<QString, int> idCounts;
    QStringList firstSeen;
    for (const RoadmapParse::BulletRecord &rec : bullets) {
        if (!RoadmapIndex::isCanonicalId(rec.id)) continue;
        if (!idCounts.contains(rec.id)) firstSeen.append(rec.id);
        ++idCounts[rec.id];
    }
    QStringList duplicateIds;
    for (const QString &id : firstSeen)
        if (idCounts.value(id) >= 2) duplicateIds.append(id);
    return duplicateIds;
}

// A Kind's emoji, read from kKinds (ANTS-5088 — a second list had already
// diverged from the enum).
QString kindGlyph(const QString &k) {
    for (const KindEntry &e : kKinds)
        if (k == QLatin1String(e.value))
            return QString::fromUtf8(e.labelTxt).section(QLatin1Char(' '), 0, 0);
    return QString();
}

// The view's <html><head><style> and the <body> tag: theme colours and the
// density tier's px values.
// ANTS-1238 — density-tier lookup. Cozy is the default
// (INV-1); Compact /
// Comfortable shift the body / heading / code / meta groups
// and the vertical-padding scale. Inline-spacing constants
// (e.g. `rm-state padding-right:6px`, `rm-id padding-left:8px`)
// stay fixed across all tiers per spec § 2.f.
QString cardsDocumentHead(const Theme &th, const DensityTier &t,
                          const QString &currentColor) {
    // ANTS-6219 — named @token@ slots, filled by fillCssTokens(), so a
    // new value needs no renumbering.
    return fillCssTokens(QStringLiteral(
        "<html><head><style>"
        "body{font-family:sans-serif;color:@text@;font-size:@bodyPx@px;}"
        "p{margin:@pMargin@px 0;}"
        "h1,h2,h3,h4{color:@heading@;font-weight:bold;margin:@hMarginTop@px 0 @hMarginBottom@px 0;}"
        "h1{font-size:@h1Px@px;} h2{font-size:@h2Px@px;}"
        // ANTS-5572 — h3 indents under its h2. Its cards do not: every
        // card table shares one column grid (ANTS-3762).
        "h3{font-size:@h3Px@px;margin-left:24px;} h4{font-size:@h4Px@px;}"
        "code{background:@cardBg@;padding:0 4px;border-radius:3px;font-size:@codePx@px;}"
        "a{color:@heading@;text-decoration:none;}"
        "a:hover{text-decoration:underline;}"
        // ANTS-1239 — Qt's text engine paints <a> foreground with the
        // widget's QPalette::Link role, ignoring the generic `a{color:}`
        // rule above and not propagating through `color:inherit`. We
        // also set QPalette::Link on the QTextBrowser at construction
        // (see RoadmapDialog ctor), but emit explicit class colors here
        // as belt-and-braces so dark-theme section headers stay legible
        // even if a future Qt regression flips the palette path again.
        ".rm-section-toggle{color:@heading@;font-weight:normal;font-size:@bodyPx@px;padding-right:12px;padding-left:4px;}"
        ".rm-section-state{padding-left:4px;}"
        // ANTS-1277 — the chevron and its state word stay on one line: when
        // the first column was fixed at zero, a view of collapsed sections
        // broke "closed" one letter per line.
        ".rm-col-chev{white-space:nowrap;}"
        ".rm-section-title{color:@heading@;text-decoration:none;}"
        ".rm-section-title:hover{text-decoration:underline;}"
        // ANTS-3392 / ANTS-5604 — the whole view is one
        // `<table class="rm-cards">`: a `<tr class="rm-section">` per heading
        // and a `<tr class="rm-card">` per bullet, on one column grid, so
        // headings and cards line up instead of fusing inline. Qt's rich-text engine paints cell — not
        // row — backgrounds/borders reliably, so the card background lives on
        // the bare `td` rule (the cards path emits no other table, so a bare
        // `td` selector == card cell) and the left accent lives on the first
        // cell (.rm-col-state). Density scales the cell padding (@cardPaddingY@/@cardPaddingX@) via
        // this <style> block only, so ANTS-1238 INV-6 (non-<style> HTML byte-
        // identical across tiers) still holds.
        // ANTS-3762 — the column WIDTHS are not here, deliberately. Measured
        // 2026-08-15 against Qt's rich-text engine: it ignores both
        // `table-layout:fixed` and a CSS `width` on a `td`. Two tables given
        // identical CSS widths still auto-sized from their own content, one
        // putting its summary column at x=285 and the other at x=75 — which is
        // exactly the misalignment being fixed, so a CSS fix here would have
        // looked right in the source and changed nothing on screen.
        // `applyCardColumnGrid()` sets QTextTableFormat column constraints
        // after the HTML is parsed instead. That also keeps ANTS-1238 INV-6
        // safe by construction rather than by care: no per-tier width ever
        // reaches the HTML.
        "table.rm-cards{border-collapse:collapse;margin:@cardMargin@px 0;width:100%;}"
        "td{border:none;padding:@cardPaddingY@px @cardPaddingX@px;vertical-align:top;background:@cardBg@;}"
        // ANTS-5793 — the state and kind cells wrap inside their column's
        // width (applyCardColumnGrid); a nowrap cell would widen it instead.
        ".rm-col-state{border-left:3px solid @border@;}"
        ".rm-col-meta{text-align:right;white-space:nowrap;}"
        // Expanded body row's colspan cell: the <p>s carry their own
        // rm-body-first/line spacing, so drop the cell's top padding.
        ".rm-col-body{padding-top:0;}"
        // ANTS-5604 — heading, prose and column-head rows sit on the page
        // background, not the card background the bare `td` rule paints.
        ".rm-hd{background:@pageBg@;}"
        ".rm-count{text-align:center;white-space:nowrap;font-size:@metaPx@px;color:@muted@;}"
        ".rm-totals{font-size:@metaPx@px;font-weight:normal;color:@muted@;}"
        // ANTS-5610 — no `nowrap` on the two date columns: Qt's import turns
        // a nowrap cell's spaces into no-break spaces, so they could never
        // wrap inside the width applyCardColumnGrid() gives them.
        ".rm-col-datekind{font-size:@metaPx@px;color:@muted@;}"
        // rm-current: tint every cell of the row (class beats the bare `td`
        // background by specificity) + swap the first cell's accent to the
        // current-work colour. rm-card-synthetic: dashed first-cell border
        // (ANTS-1428 INV-10 — GFM bullets with a content-hash ID).
        ".rm-cur{background:@currentTint@;}"
        ".rm-col-cur{border-left-color:@currentAccent@;}"
        ".rm-col-syn{border-left-style:dashed;}"
        ".rm-state{font-size:@bodyPx@px;padding-right:6px;}"
        ".rm-state-label{font-size:@labelPx@px;color:@muted@;padding-right:6px;}"
        ".rm-kind{font-size:@metaPx@px;color:@muted@;padding-right:6px;}"
        ".rm-summary{font-size:@bodyPx@px;}"
        ".rm-toggle{font-size:@codePx@px;color:@muted@;padding-left:12px;padding-right:4px;}"
        // ANTS-1241 — id and date are inline spans, not a wrapping `<div>`:
        // a nested block would paint a QPalette::Base frame over the card's
        // bgSecondary (the ANTS-1240 problem). `.rm-id` takes the tier's
        // codePx.
        ".rm-id{font-family:monospace;font-size:@codePx@px;color:@muted@;padding-left:8px;}"
        ".rm-date{font-size:@metaPx@px;color:@muted@;padding-left:6px;}"
        // ANTS-1240 — body paragraphs are emitted directly inside the
        // card (no wrapping <div>) so Qt's text engine doesn't paint
        // an inner block frame with `QPalette::Base`, which broke the
        // visual continuity with the card's bgSecondary on dark
        // themes. `rm-body-first` carries the divider + extra top
        // padding; `rm-body-line` is plain indent only.
        ".rm-body-first{padding-top:@bodyFirstPaddingTop@px;padding-left:20px;border-top:1px dotted @border@;margin-top:@bodyFirstMarginTop@px;font-size:@bodyPx@px;}"
        ".rm-body-line{padding-left:20px;font-size:@bodyPx@px;}"
        "</style></head><body>"),
        {
            {QStringLiteral("text"), th.textPrimary.name()},
            {QStringLiteral("heading"), th.textPrimary.name()},
            {QStringLiteral("cardBg"), th.bgSecondary.name()},
            {QStringLiteral("currentAccent"), currentColor},
            {QStringLiteral("border"), th.border.name()},
            {QStringLiteral("muted"), th.textSecondary.name()},
            {QStringLiteral("pageBg"), th.bgPrimary.name()},
            {QStringLiteral("currentTint"), currentWorkTint()},
            // Density-tier px values. QString::number, not a locale-aware
            // conversion, so a locale never changes the digits.
            {QStringLiteral("bodyPx"), QString::number(t.bodyPx)},
            {QStringLiteral("pMargin"), QString::number(t.pMargin)},
            {QStringLiteral("hMarginTop"), QString::number(t.hMarginTop)},
            {QStringLiteral("hMarginBottom"), QString::number(t.hMarginBottom)},
            {QStringLiteral("h1Px"), QString::number(t.h1Px)},
            {QStringLiteral("h2Px"), QString::number(t.h2Px)},
            {QStringLiteral("h3Px"), QString::number(t.h3Px)},
            {QStringLiteral("h4Px"), QString::number(t.h4Px)},
            {QStringLiteral("codePx"), QString::number(t.codePx)},
            {QStringLiteral("metaPx"), QString::number(t.metaPx)},
            {QStringLiteral("cardMargin"), QString::number(t.cardMargin)},
            {QStringLiteral("cardPaddingY"), QString::number(t.cardPaddingY)},
            {QStringLiteral("cardPaddingX"), QString::number(t.cardPaddingX)},
            {QStringLiteral("labelPx"), QString::number(t.labelPx)},
            {QStringLiteral("bodyFirstPaddingTop"),
             QString::number(t.bodyFirstPaddingTop)},
            {QStringLiteral("bodyFirstMarginTop"),
             QString::number(t.bodyFirstMarginTop)},
        });
}

// The warnings above the cards: duplicate IDs, and headings with no item the
// parser can read.
QString noticeBanners(const QStringList &duplicateIds, bool noItems,
                      qsizetype headingCount, const Theme &th,
                      const QString &currentColor) {
    QString html;
    // ANTS-1694 — duplicate-ID warning banner leads the body so it is
    // seen before any card. Inline style, not cardsDocumentHead's
    // stylesheet. The border is the ToolUse "current work" colour
    // (currentColor), not the theme accent; the background is the
    // theme's secondary. The ⚠ glyph carries the warning
    // semantics without needing a bespoke error colour.
    if (!duplicateIds.isEmpty()) {
        html += QStringLiteral(
            "<div style=\"margin:8px 0;padding:6px 10px;"
            "border-left:3px solid %1;background:%2;color:%3;"
            "font-weight:bold;\">⚠ Duplicate roadmap IDs: %4</div>")
            .arg(currentColor,
                 th.bgSecondary.name(),
                 th.textPrimary.name(),
                 htmlEscape(duplicateIds.join(QStringLiteral(", "))));
    }

    // ANTS-1695 — headings but no item the parser can read (a table-style
    // roadmap, say) rendered as bare sections with no explanation. Say so,
    // with the heading count, as the roadmap_query verb's header inventory
    // does. A filter hiding every item is not this case: `noItems` is about
    // the unfiltered set.
    if (noItems && headingCount > 0) {
        html += QStringLiteral(
            "<div class=\"rm-unrecognised\" style=\"margin:8px 0;"
            "padding:6px 10px;border-left:3px solid %1;background:%2;"
            "color:%3;\">%4</div>")
            .arg(th.border.name(), th.bgSecondary.name(),
                 th.textPrimary.name(),
                 headingCount == 1
                     ? RoadmapDialog::tr("No roadmap items found. This roadmap's layout is "
                                         "not one the window can turn into items; it has 1 "
                                         "section heading.")
                     : RoadmapDialog::tr("No roadmap items found. This roadmap's layout is "
                                         "not one the window can turn into items; it has %1 "
                                         "section headings.").arg(headingCount));
    }
    return html;
}

// ANTS-5604 — the status emoji head the five count columns once, above the
// first heading row.
QString columnHeadRow() {
    QString html = QStringLiteral("<tr class=\"rm-colhead\"><td class=\"rm-hd\"></td>");
    for (size_t i = 0; i < kStatusRows; ++i)
        html += QStringLiteral("<td class=\"rm-hd rm-count\">%1</td>")
                    .arg(QString::fromUtf8(kFilterRows[i].glyph));
    for (int col = kColLabel; col < kGridColumns; ++col)
        html += QStringLiteral("<td class=\"rm-hd\"></td>");
    html += QStringLiteral("</tr>");
    return html;
}

// One heading's row: collapse chevron, a count per status, the title, and
// the title's date.
QString sectionRow(int level, const QString &text, const QString &slug,
                   const SectionCounts &c, const QString &anchor, bool expanded) {
    const QString chevron = expanded
        ? QStringLiteral("▾") : QStringLiteral("▸");
    // ANTS-1277 — the state in words, inside the link, so a screen
    // reader announces it. QTextDocument drops aria-* and role
    // attributes (checked 2026-10-13), so a visible word is the carrier.
    const QString stateWord = expanded ? RoadmapDialog::tr("open")
                                       : RoadmapDialog::tr("closed");
    const QString verb = expanded
        ? QStringLiteral("collapse-section")
        : QStringLiteral("expand-section");
    // ANTS-5604 — one row of the view's table: chevron, a count per
    // status (blank when zero), the title in the card summary column,
    // then the date the title carried, split into its kind and itself.
    // The slug and the Contents pane keep the full heading text.
    const RoadmapDialog::HeadingDate hd = RoadmapDialog::splitHeadingDate(text);
    QString html = QStringLiteral(
        "<tr class=\"rm-section\"><td class=\"rm-hd rm-col-chev\">"
        "<a name=\"%1\"></a>"
        "<a class=\"rm-section-toggle\" href=\"ants://%2/%3\">%4"
        "<span class=\"rm-section-state\">%5</span></a>"
        "</td>").arg(anchor, verb, slug, chevron, htmlEscape(stateWord));
    for (const int n : c.byStatus)
        html += QStringLiteral("<td class=\"rm-hd rm-count\">%1</td>")
                    .arg(n > 0 ? QString::number(n) : QString());
    // Title is also a toggle target — clicking the heading text
    // toggles expand/collapse, not just the chevron. A11y win for
    // low-precision pointing.
    // The label ("0.7.0", "Backlog") and the rest of the title sit in
    // columns of their own, so every heading's text starts at one x.
    // The label must not wrap: its column sizes to it (measured
    // 2026-10-01, "0.7.0" otherwise broke one character per line), and
    // Qt applies white-space to the heading block, not through the cell.
    const QString titleCell = QStringLiteral(
        "<td class=\"rm-hd %1\"><h%2%6>"
        "<a class=\"rm-section-title\" href=\"ants://%3/%4\">%5</a>"
        "</h%2></td>");
    html += hd.label.isEmpty()
        ? QStringLiteral("<td class=\"rm-hd rm-col-label\"></td>")
        : titleCell.arg(QStringLiteral("rm-col-label"),
                        QString::number(level), verb, slug,
                        applyInline(hd.label),
                        QStringLiteral(" style=\"white-space:nowrap;\""));
    html += titleCell.arg(QStringLiteral("rm-col-summary"),
                          QString::number(level), verb, slug,
                          applyInline(hd.title), QString());
    html += QStringLiteral(
        "<td class=\"rm-hd rm-col-datekind\">%1</td>"
        "<td class=\"rm-hd rm-col-date\">%2</td>"
        "<td class=\"rm-hd\"></td></tr>")
        .arg(htmlEscape(hd.kind), htmlEscape(hd.date));
    return html;
}

// One card: its summary row and, when expanded, its body row.
QString cardRows(const RoadmapParse::BulletRecord &rec, bool expanded,
                 bool current, const RoadmapDialog::CardRenderOptions &opts) {
    QString html;
    const QString verb = expanded
        ? QStringLiteral("collapse")
        : QStringLiteral("expand");
    const QString chevron = expanded
        ? QStringLiteral("▴") : QStringLiteral("▾");
    // ANTS-3392 / ANTS-5604 — each card is a `<tr class="rm-card">` of
    // `<td class="rm-col-*">` cells (state, kind spanning the five count
    // columns, summary, date kind, date, meta) in the view's one
    // `<table class="rm-cards">`. rm-current / rm-card-synthetic
    // (ANTS-1428 INV-10 — GFM bullets with a content-hash ID) go on
    // the <tr> for semantics + the INV-1 grep, AND on the cells for
    // the accent/tint Qt paints reliably (cell-level, not row-level).
    QString rowClasses;
    if (current)       rowClasses += QStringLiteral(" rm-current");
    if (rec.synthetic) rowClasses += QStringLiteral(" rm-card-synthetic");
    const QString curCell =
        current ? QStringLiteral(" rm-cur") : QString();
    QString stateAccent;
    if (current)       stateAccent += QStringLiteral(" rm-col-cur");
    if (rec.synthetic) stateAccent += QStringLiteral(" rm-col-syn");
    // ANTS-1154-INV-1
    html += QStringLiteral("<tr class=\"rm-card%1\" id=\"rm-%2\">")
                .arg(rowClasses, htmlEscape(rec.id));

    // Col 1 (state) — status emoji + ANTS-1235 screen-reader label.
    // The label is empty for non-status bullets (statusAccessibleLabel
    // returns empty); skip the span rather than emit an empty one.
    html += QStringLiteral("<td class=\"rm-col-state%1%2\">")
                .arg(curCell, stateAccent);
    // ANTS-2119 (roadmapdialog L-2) — escape for consistency with the
    // other emits (rec.status is one of four hardcoded emoji today, but
    // every sibling field defensively escapes; do the same so a future
    // parser change can't turn this into a CWE-79 vector).
    // The card's scroll anchor lives here: Qt's HTML importer drops an id on a
    // <tr>, so scanRenderedCards() finds the card by this <a name> instead.
    html += QStringLiteral("<a name=\"rm-%1\"><span class=\"rm-state\">%2</span>")
                .arg(htmlEscape(rec.id), htmlEscape(rec.status));
    // ANTS-3793 § 2.3 — a store-served project shows its OWN legend, and
    // shows none when it has stored none. Every markdown-served project
    // keeps the compile-time table, which is most of them during the
    // rollout and is why this is a branch and not a replacement.
    const QString stateLabel = opts.legendFromStore
                                   ? opts.legend.value(rec.status)
                                   : RoadmapDialog::statusAccessibleLabel(rec.status);
    if (!stateLabel.isEmpty()) {
        html += QStringLiteral("<span class=\"rm-state-label\">%1</span>")
                    .arg(htmlEscape(stateLabel));
    }
    html += QStringLiteral("</a></td>");

    // Col 2 (kind) — Kind chip; empty cell when there's no Kind: line.
    html += QStringLiteral("<td colspan=\"%1\" class=\"rm-col-kind%2\">")
                .arg(kKindSpan).arg(curCell);
    if (!rec.kind.isEmpty()) {
        const QString glyph = kindGlyph(rec.kind);
        // CWE-79: rec.kind is user-supplied ROADMAP.md text (rxKind
        // [^\.\n]+? admits <, >, &, "); escape before emitting.
        html += QStringLiteral("<span class=\"rm-kind\">%1 %2</span>")
                    .arg(glyph, htmlEscape(rec.kind));
    }
    html += QStringLiteral("</td>");

    // Col 3 (summary) — layman if set, else headline with a leading
    // <prefix>-NNNN — token stripped (the ID lives in the meta cell).
    // ANTS-1660 — match any project-ID prefix, not just ANTS-.
    QString summary = rec.layman;
    if (summary.isEmpty()) {
        summary = rec.headline;
        static const QRegularExpression rxLeadId(
            QStringLiteral("^") + RoadmapParse::idTokenPattern() +
            QStringLiteral("\\s*[—-]\\s*"));
        summary.remove(rxLeadId);
    }
    html += QStringLiteral("<td class=\"rm-col-summary%1\">"
                           "<span class=\"rm-summary\">%2</span></td>")
                .arg(curCell, htmlEscape(summary));

    // ANTS-5604 — the date sits in the grid's date column, shared with
    // the heading rows; the date-kind column stays empty on a card.
    html += QStringLiteral("<td class=\"rm-col-datekind%1\"></td>"
                           "<td class=\"rm-col-date%1\">").arg(curCell);
    if (rec.status == QString::fromUtf8(kEmojiDone)) {
        const QString date = opts.shippedDates.value(rec.id);
        if (!date.isEmpty()) {
            // ANTS-2119 (roadmapdialog L-2) — escape for consistency
            // (date is a \d{4}-\d{2}-\d{2} capture today, but the sibling
            // emits all escape defensively).
            html += QStringLiteral(
                "<span class=\"rm-date\">%1</span>").arg(htmlEscape(date));
        }
    } else if (rec.status == QString::fromUtf8(kEmojiInProgress)) {
        // ANTS-1237 — "Updated Nd ago" on 🚧 cards; only when git
        // last-touch data is present (graceful on non-git checkouts).
        const auto it = opts.lastTouchDates.constFind(rec.id);
        if (it != opts.lastTouchDates.constEnd()) {
            const qint64 age =
                QDateTime::currentSecsSinceEpoch() - *it;
            html += QStringLiteral("<span class=\"rm-date\">%1</span>")
                .arg(RoadmapDialog::tr("Updated %1").arg(humanAge(age)));
        }
    }
    html += QStringLiteral("</td>");

    // Last column (meta, right-aligned) — #id + toggle.
    // ANTS-1241 — inline spans, NOT a `<div class="rm-meta">` wrapper
    // (which painted a QPalette::Base band on dark themes). ANTS
    // abbreviates to #NNNN; foreign prefixes show in full (#VEST-0042).
    html += QStringLiteral("<td class=\"rm-col-meta%1\">").arg(curCell);
    const QString hashedId = rec.id.startsWith(QStringLiteral("ANTS-"))
        ? QStringLiteral("#") + rec.id.mid(5)
        : QStringLiteral("#") + rec.id;
    html += QStringLiteral("<span class=\"rm-id\">%1</span>")
                .arg(htmlEscape(hashedId));
    html += QStringLiteral(
        "<a class=\"rm-toggle\" href=\"ants://%1/%2\">[%3]</a>")
        .arg(verb, htmlEscape(rec.id), chevron);
    html += QStringLiteral("</td></tr>");

    // Expanded body — a row beneath the summary row, its text in the
    // summary column. ANTS-5604 — not a full-width cell: Qt spreads a
    // spanning cell's width over the auto-sized columns it covers, which
    // widened every count column (measured 2026-10-01). The state cell
    // keeps the card's left accent; the other cells carry its background.
    // ANTS-1240 — body <p>s are direct children of the cell (no
    // `<div class="rm-body">` wrapper, which painted a nested
    // QPalette::Base frame over the card bg). rm-body-first carries the
    // dotted divider + top padding; rm-body-line is indent only.
    if (expanded) {
        html += QStringLiteral(
            "<tr class=\"rm-card-body\"><td class=\"rm-col-state%1%2\"></td>"
            "<td colspan=\"%3\" class=\"rm-col-kind%1\"></td>"
            "<td class=\"rm-col-body%1\">")
            .arg(curCell, stateAccent, QString::number(kKindSpan));
        const QStringList bodyLines = rec.body.split('\n');
        bool firstP = true;
        for (int bi = 0; bi < bodyLines.size(); ++bi) {
            if (bodyLines[bi].trimmed().isEmpty()) continue;
            const QString cls = firstP
                ? QStringLiteral("rm-body-first")
                : QStringLiteral("rm-body-line");
            html += QStringLiteral("<p class=\"%1\">%2</p>")
                        .arg(cls, applyInline(bodyLines[bi]));
            firstP = false;
        }
        html += QStringLiteral("</td><td class=\"rm-col-datekind%1\"></td>"
                               "<td class=\"rm-col-date%1\"></td>"
                               "<td class=\"rm-col-meta%1\"></td></tr>")
                    .arg(curCell);
    }
    return html;
}

// ANTS-5604 — the view's HTML as it is written. Every heading and card is a
// row of one table, so Qt sizes each column once for the whole view. The
// table opens at its first row, so the document's title and preamble prose
// stay above it, on the full width.
struct CardsPage {
    QString html;
    bool tableOpen = false;
    bool colHeadEmitted = false;

    void openTable() {
        if (tableOpen) return;
        tableOpen = true;
        html += QStringLiteral("<table class=\"rm-cards\">");
    }
    void section(int level, const QString &text, const QString &slug,
                 const SectionCounts &c, const QString &anchor, bool expanded) {
        openTable();
        if (!colHeadEmitted) {
            colHeadEmitted = true;
            html += columnHeadRow();
        }
        html += sectionRow(level, text, slug, c, anchor, expanded);
    }
    void card(const RoadmapParse::BulletRecord &rec, bool expanded, bool current,
              const RoadmapDialog::CardRenderOptions &opts) {
        openTable();
        html += cardRows(rec, expanded, current, opts);
    }
    // An h1, h4 or prose line before the table opens is plain text above it;
    // one inside it is a row whose text sits in the title column — a
    // full-width cell would spread its width over the auto-sized columns
    // (see the card body row).
    void fullRow(const QString &content) {
        if (!tableOpen) {
            html += content;
            return;
        }
        html += QStringLiteral("<tr>");
        for (int col = 0; col < kColSummary; ++col)
            html += QStringLiteral("<td class=\"rm-hd\"></td>");
        html += QStringLiteral("<td class=\"rm-hd\">%1</td>").arg(content);
        for (int col = kColSummary + 1; col < kGridColumns; ++col)
            html += QStringLiteral("<td class=\"rm-hd\"></td>");
        html += QStringLiteral("</tr>");
    }
};

}  // namespace

// ANTS-1154 v2 — card-style renderer, the dialog's only renderer
// since ANTS-1263 deleted the v1 renderHtml.
//
// Implementation shape:
//   1. Reorder sections if SortOrder::DescendingChronological.
//   2. Pre-walk the source to build a per-section bullet list +
//      visible-count summary under the current filter.
//   3. Main walk emits headings (with count chips + collapse anchor)
//      and, when a section is expanded, the bullets inside it as
//      cards. Prose and section intros emit only on Preset::Full.
//   4. Each card is one row of the kGridColumns-column table (ANTS-5604):
//        state icon · kind chip spanning the count and label columns ·
//        summary · date kind · date · #id + expand toggle;
//        then, expanded only, a body-prose row.
QString RoadmapDialog::renderCardsHtml(const QString &markdownText,
                                       unsigned filter,
                                       const QStringList &currentWorkSignals,
                                       const QString &themeName,
                                       SortOrder sortOrder,
                                       const QString &searchPredicate,
                                       const QSet<QString> &kindFilter,
                                       const CardRenderOptions &opts) {
    // ANTS-7316 — the dialog passes what it derived once per read; a direct
    // caller derives it here.
    const SourcePrep ownPrep =
        opts.prep ? SourcePrep{} : prepareSource(markdownText, sortOrder);
    const SourcePrep &prep = opts.prep ? *opts.prep : ownPrep;
    const CardFilter cards(filter, kindFilter, searchPredicate);

    const Theme &th = Themes::byName(themeName);
    const QString currentColor =
        ClaudeTabIndicator::color(ClaudeTabIndicator::Glyph::ToolUse).name();

    // Parse all bullets once so we can group by section and compute
    // count chips per section header. parseBullets sets sectionSlug,
    // status, kind, id, headline, layman, body for each record.
    // ANTS-3793 — unless the dialog already resolved them through its owner
    // wrapper (store or markdown) and put them in `opts`. This helper stays a
    // pure markdown→HTML function for every caller that does not.
    // ANTS-5213 — parsed in document order, as the dialog's own bullets
    // are, so slugs do not depend on the sort.
    const QVector<BulletRecord> allBullets =
        opts.bullets ? *opts.bullets : parseBullets(markdownText);

    // ANTS-7341 — the dialog's per-record matches when they fit these records;
    // otherwise each record is matched here. Every record a render asks about
    // is an element of allBullets.
    const QVector<bool> *currentOf =
        opts.current && opts.current->size() == allBullets.size() ? opts.current : nullptr;
    std::optional<CurrentMatcher> matcher;
    if (!currentOf) matcher.emplace(currentWorkSignals);
    auto isCurrent = [&](const BulletRecord &rec) {
        if (!currentOf) return (*matcher)(rec.body);
        const qsizetype i = &rec - allBullets.constData();
        Q_ASSERT(i >= 0 && i < allBullets.size());
        return currentOf->at(i);
    };

    // Group bullets by sectionSlug + count per status.
    QHash<QString, QVector<const BulletRecord *>> bySection;
    QHash<QString, SectionCounts> countsBySection;
    for (const BulletRecord &rec : allBullets) {
        const QString slug = rec.sectionSlug;
        if (!cards.passes(rec, isCurrent)) continue;
        bySection[slug].append(&rec);
        SectionCounts &c = countsBySection[slug];
        c.visible++;
        if (const int row = statusRowOf(rec.status); row >= 0) c.byStatus[row]++;
    }

    // ANTS-1693 — parent (level-2) chips previously showed only their
    // *direct* bullets, so a parent count disagreed with the MCP
    // `roadmap_query` section_index `active_count` for the same slug
    // (which rolls descendants up via RoadmapIndex::rollupCounts). Feed
    // the dialog's per-slug flat tallies through the identical tree-walk
    // so parent chips sum self + descendants. Leaf (h3) sections have no
    // descendants, so their chips are unchanged. Rollup runs on the
    // *filtered* counts, matching the dialog's "chips reflect what's
    // shown" model; in the default (unfiltered) view this reproduces the
    // MCP's rollup exactly. ANTS-5572 — the INV-12 suppression predicate
    // reads the rolled count too, so a parent with visible sub-sections
    // is never hidden above them.
    const QVector<RoadmapIndex::Section> &sectionIndex = prep.sectionIndex;
    const QHash<QString, SectionCounts> rolledCounts =
        RoadmapIndex::rollupCounts(sectionIndex, countsBySection);
    // ANTS-6960 — each level-1 heading's per-status totals: the flat (not
    // rolled-up) tallies, so each shown item counts once, under this tab's
    // filters. ANTS-7301 — only the items under that heading, up to the
    // next one. Its row is written before its sections are walked, so it
    // holds a placeholder that the loop's end fills in.
    QVector<SectionCounts> titleTotals;
    const auto totalsPlaceholder = [](qsizetype i) {
        return QStringLiteral("\x01rm-totals-%1\x01").arg(i);
    };

    CardsPage page;
    page.html += cardsDocumentHead(th, tierFor(opts.density), currentColor);
    page.html += noticeBanners(duplicateCanonicalIds(allBullets), allBullets.isEmpty(),
                               sectionIndex.size(), th, currentColor);
    auto emitCard = [&](const BulletRecord &rec) {
        const bool expanded = opts.expandedItems.contains(rec.id) || cards.opensForSearch(rec);
        page.card(rec, expanded, isCurrent(rec), opts);
    };

    const QStringList &lines = prep.lines;
    const QVector<bool> &fenced = prep.fenced;
    const QVector<bool> &inComment = prep.inComment;
    QString currentSlug;
    bool sectionVisible = true;   // section header emitted?
    bool sectionExpanded = false; // user has opened this section?
    // ANTS-5596 — a ### shows only while its ## is open, so collapsing
    // a ## folds away everything under it. True before the first ##.
    bool parentExpanded = true;
    // ANTS-5597 — advances for EVERY heading, shown or hidden, so the
    // N-th heading carries extractToc's N-th anchor.
    int headingIdx = 0;
    // The skipped "Table of Contents" h2 takes a slug from this list too.
    const QStringList &walkSlugs = prep.walkSlugs;
    int walkSlugAt = 0;
    QSet<QString> seenSlugs;   // fallback past the list's end

    // ANTS-1662 — bullets that appear before the first ##/### heading have an
    // empty section slug, so the heading-driven walk below never emits them and
    // they would vanish from the cards view. Emit the
    // unsectioned bucket here at the top of the body, preserving the INV-16
    // superset contract. No section header — these bullets have none.
    {
        const QVector<const BulletRecord *> &unsectioned =
            bySection.value(QString());
        for (const BulletRecord *rec : unsectioned)
            emitCard(*rec);
    }

    for (int i = 0; i < lines.size(); ++i) {
        // ANTS-5727 — a comment block is invisible in Markdown, its headings
        // and bullets included.
        if (inComment[i]) continue;
        const QString &raw = lines[i];

        QString hText;
        const int level = fenced[i] ? 0 : headingLevel(raw, &hText);
        const QString anchor =
            level > 0 ? tocAnchorAt(headingIdx++) : QString();

        if (level == 1) {
            // File title (large heading), on every tab, followed by the
            // per-status totals in the count columns' order (ANTS-6960).
            // The first one also counts the bullets above any section.
            titleTotals.append(titleTotals.isEmpty()
                                   ? countsBySection.value(QString())
                                   : SectionCounts{});
            page.fullRow(QStringLiteral("<a name=\"%1\"></a>").arg(anchor)
                        + QStringLiteral("<h1>") + applyInline(hText)
                        + QStringLiteral("<span class=\"rm-totals\">%1</span>")
                              .arg(totalsPlaceholder(titleTotals.size() - 1))
                        + QStringLiteral("</h1>"));
            continue;
        }
        if (RoadmapIndex::isSectionLevel(level)) {
            // ANTS-1239 — compute the slug *before* the TOC skip so
            // seenSlugs advances in lockstep with parseBullets (which
            // has no TOC skip).
            const QString slug = walkSlugAt < walkSlugs.size()
                ? walkSlugs.at(walkSlugAt++)
                : uniqueSlug(seenSlugs, hText);
            if (!titleTotals.isEmpty()) titleTotals.last() += countsBySection.value(slug);
            if (level == 2 &&
                hText.compare(QStringLiteral("Table of Contents"),
                              Qt::CaseInsensitive) == 0) {
                // Skip the "Table of Contents" h2 — the QListWidget nav
                // pane is the canonical TOC; rendering it inline is
                // duplicate noise.
                sectionVisible = false;
                sectionExpanded = false;
                parentExpanded = true;
                continue;
            }
            currentSlug = slug;
            if (level == 3 && !parentExpanded) {
                sectionVisible = false;
                sectionExpanded = false;
                continue;
            }
            sectionExpanded = opts.expandedSections.contains(slug);
            if (level == 2) parentExpanded = sectionExpanded;
            // ANTS-1693 — chips show the rolled-up (self + descendants)
            // tally to match the MCP.
            const SectionCounts rolled = rolledCounts.value(slug);
            // INV-12: on non-Full, suppress sections with 0 visible
            // bullets. ANTS-5572 — a descendant's bullets count, so a
            // parent h2 always heads its visible sub-sections.
            sectionVisible = (opts.activePreset == Preset::Full) || rolled.visible > 0;
            if (sectionVisible) {
                page.section(level, hText, slug, rolled, anchor, sectionExpanded);
                // If expanded, emit its bullets as cards.
                if (sectionExpanded) {
                    for (const auto elems = bySection.value(slug); const BulletRecord *rec : elems)
                        emitCard(*rec);
                }
            }
            continue;
        }
        if (level == 4) {
            if (opts.activePreset == Preset::Full && sectionVisible
                && sectionExpanded) {
                page.fullRow(QStringLiteral("<a name=\"%1\"></a>").arg(anchor)
                            + QStringLiteral("<h4>") + applyInline(hText)
                            + QStringLiteral("</h4>"));
            }
            continue;
        }

        // Top-level bullet — handled above via bySection map when its
        // section emits. Skip the line + its continuation here so the
        // outer walk doesn't double-emit it as prose.
        const bool isBullet = !fenced[i] &&
                              (raw.startsWith(QStringLiteral("- ")) ||
                               raw.startsWith(QStringLiteral("* ")));
        if (isBullet) {
            // Its continuation lines too, so they never render as prose
            // (RoadmapParse's body rule, INV-31).
            i = RoadmapIndex::bulletBlockEnd(lines, i) - 1;
            continue;
        }

        // ANTS-5727 — a `---` rule is invisible in Markdown.
        if (raw.trimmed() == QStringLiteral("---")) continue;

        // Prose / narration / section-intros. INV-11.
        if (opts.activePreset != Preset::Full) continue;
        // ANTS-1275 — preamble prose before the first "## " section has no
        // owning section yet (currentSlug empty), so sectionExpanded is
        // still false at this point; gating it on sectionExpanded silently
        // dropped the document intro on the Full preset (R23 / §4.1 require
        // it shown). Apply the collapse gate only to *section-intro* prose
        // (inside a section); the top-of-document preamble always shows.
        if (!currentSlug.isEmpty() && (!sectionVisible || !sectionExpanded))
            continue;
        const QString prose = proseMarkdownText(raw);
        if (prose.trimmed().isEmpty()) continue;
        page.fullRow(QStringLiteral("<p>") + applyInline(prose)
                    + QStringLiteral("</p>"));
    }

    if (page.tableOpen) page.html += QStringLiteral("</table>");
    page.html += QStringLiteral("</body></html>");
    for (qsizetype i = 0; i < titleTotals.size(); ++i) {
        QString totalsText;
        for (size_t s = 0; s < kStatusRows; ++s)
            totalsText += QStringLiteral("&nbsp;&nbsp;&nbsp;%1&nbsp;%2")
                              .arg(QString::fromUtf8(kFilterRows[s].glyph))
                              .arg(titleTotals.at(i).byStatus[s]);
        page.html.replace(totalsPlaceholder(i), totalsText);
    }
    return page.html;
}

// ANTS-1235 — screen-reader-readable label for a status emoji, from
// kFilterRows, resolved through RoadmapDialog's tr() context.
QString RoadmapDialog::statusAccessibleLabel(const QString &emoji) {
    const int row = statusRowOf(emoji);
    return row >= 0 ? tr(kFilterRows[row].label) : QString();
}

// ANTS-1236 — render the file-scope `kRoadmapShortcuts` table into the
// two-column shape the cheatsheet sub-dialog consumes. Resolves the
// action column through `RoadmapDialog::tr()` (qualified because the
// strings were extracted with QT_TR_NOOP in this TU and so belong to
// this translation context, not the sub-dialog's); the keys column is
// pass-through. See spec § 3.c / INV-2.
QVector<QPair<QString, QString>> roadmapShortcutRows() {
    QVector<QPair<QString, QString>> out;
    out.reserve(std::size(kRoadmapShortcuts));
    for (const auto &row : kRoadmapShortcuts) {
        out.append({QString::fromUtf8(row.keys),
                    RoadmapDialog::tr(row.action)});
    }
    return out;
}

// ANTS-1237 — render an age in seconds as one of the ladder strings
// documented in spec § 2.f.5. External linkage (NOT in the anonymous
// namespace) so the feature test reaches it via the forward
// declaration in roadmapdialog.h. Guard against negative ages
// (clock skew where a freshly-committed bullet's author-time
// exceeds now by a few seconds).
QString humanAge(qint64 ageSeconds) {
    if (ageSeconds < 0) ageSeconds = 0;
    const qint64 d = ageSeconds / 86400;
    if (d < 1)   return RoadmapDialog::tr("today");
    if (d < 2)   return RoadmapDialog::tr("yesterday");
    if (d < 14)  return RoadmapDialog::tr("%1d ago").arg(d);
    if (d < 60)  return RoadmapDialog::tr("%1w ago").arg(d / 7);
    if (d < 365) return RoadmapDialog::tr("%1mo ago").arg(d / 30);
    return RoadmapDialog::tr("%1y ago").arg(d / 365);
}

// ANTS-1154 — Walk CHANGELOG.md and build an ANTS-NNNN → date map.
// Section heading shape (Keep-a-Changelog convention):
//   ## [0.7.82] — 2026-05-11
//   ## [Unreleased]
// Every ANTS-NNNN token in the section body inherits that date. The
// [Unreleased] block has no date; its IDs map to an empty string and
// thus the card emits no date row (graceful for in-flight ✅).
QHash<QString, QString>
RoadmapDialog::parseShippedDates(const QString &changelogPath) {
    QHash<QString, QString> out;
    QFile f(changelogPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return out;
    static const QRegularExpression rxHeading(
        QStringLiteral("^##\\s*\\[([^\\]]+)\\]\\s*(?:[—-]\\s*(\\d{4}-\\d{2}-\\d{2}))?"));
    // ANTS-1660 — match any project-ID prefix, not just ANTS- (multi-prefix
    // repos are permitted per roadmap-format.md § 3.10.4; the viewer is reused
    // by other projects). ANTS-NNNN still matches. ANTS-1784 — token shape
    // shared with parseBullets via idTokenPattern() so they can't drift.
    static const QRegularExpression rxId(
        QStringLiteral("\\b(") + RoadmapParse::idTokenPattern() + QStringLiteral(")\\b"));
    QString currentDate;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        const auto hm = rxHeading.match(line);
        if (hm.hasMatch()) {
            currentDate = hm.captured(2);  // empty if [Unreleased]
            continue;
        }
        if (currentDate.isEmpty()) continue;
        // Match all ANTS-NNNN tokens in the line.
        auto it = rxId.globalMatch(line);
        while (it.hasNext()) {
            const auto m = it.next();
            const QString id = m.captured(1);
            // First-wins: keep the earliest shipped date for any ID
            // that appears in multiple versions (e.g. a follow-on
            // patch references the original).
            if (!out.contains(id)) out.insert(id, currentDate);
        }
    }
    return out;
}

// ANTS-4414 — the blame ARGUMENTS, in one place so the synchronous helper below
// and the dialog's asynchronous path cannot drift into blaming different things.
QStringList RoadmapDialog::lastTouchBlameArgs(const QString &fileName) {
    // ANTS-5047 — --porcelain, not --line-porcelain: a commit's headers
    // appear once, on its first group, instead of on every line, so the
    // output is about the file's own size rather than several times it.
    // lastTouchFromBlame() looks author-time up by sha. QProcess pipes
    // already suppress git's stderr progress, so no --no-progress needed.
    //
    // Deliberately NOT -L-restricted to the 🚧 blocks. Measured 2026-08-17 on
    // this project: whole-file 3.71 s, four -L ranges 3.12 s — 16%. The cost is
    // history traversal, not line count, so restricting the range buys almost
    // nothing and costs the ability to blame one file in one call.
    return {QStringLiteral("blame"), QStringLiteral("--porcelain"),
            QStringLiteral("--"), fileName};
}

// ANTS-4414 — the PARSE half, split out of parseLastTouchDates() so the
// synchronous helper (which tests drive directly) and the dialog's async path
// share one implementation. A second copy here would be a copy of the block
// walk, which is the part with the rules in it.
QHash<QString, qint64>
RoadmapDialog::lastTouchFromBlame(const QByteArray &blameOut) {
    QHash<QString, qint64> out;

    // ANTS-5047 — two things are taken from blame's own output and nothing
    // else. Author-time is looked up by sha, because --porcelain prints a
    // commit's headers only on its first group. And each line's TEXT comes
    // from blame's tab-prefixed content line, never from a re-read of the
    // file: a write between blame and the re-read used to put dates on the
    // wrong cards.
    //
    // Header: "<hash> <orig> <final> [count]", then `key value` lines, then
    // the content line prefixed with TAB. A header's first field must be a
    // whole hash — a `summary` line can have a space at column 40 too.
    const auto isHash = [](const QByteArray &s) {
        if (s.size() != 40 && s.size() != 64) return false;
        for (char c : s)
            if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        return true;
    };
    QHash<QByteArray, qint64> timeBySha;
    QVector<qint64> lineAuthorTime{0};      // index 1 == line 1
    QList<QByteArray> mdLines{QByteArray()};
    QByteArray sha;
    int finalLine = 0;
    for (const QByteArray &raw : blameOut.split('\n')) {
        if (raw.startsWith('\t')) {
            if (finalLine > 0) {
                while (lineAuthorTime.size() <= finalLine) {
                    lineAuthorTime.append(0);
                    mdLines.append(QByteArray());
                }
                lineAuthorTime[finalLine] = timeBySha.value(sha);
                mdLines[finalLine] = raw.mid(1);
            }
            continue;
        }
        const QList<QByteArray> parts = raw.split(' ');
        if (parts.size() >= 3 && isHash(parts.at(0))) {
            sha = parts.at(0);
            finalLine = parts.at(2).toInt();
            continue;
        }
        if (raw.startsWith("author-time "))
            timeBySha.insert(sha, QByteArray(raw.mid(12)).trimmed().toLongLong());
    }
    // Index 0 is a placeholder; the walk below is 0-indexed over real lines.
    mdLines.removeFirst();
    lineAuthorTime.removeFirst();

    // Walk the text, identify each `- 🚧 [ANTS-NNNN]` or `* 🚧` bullet (ANTS-7268),
    // and take MAX over its non-blank lines up to RoadmapIndex::bulletBlockEnd,
    // the parser's own body rule (ANTS-5607). See spec § 3.b.2.
    // ANTS-1660 — match any project-ID prefix, not just ANTS-.
    static const QRegularExpression rxInProgress(
        QStringLiteral("^[-*] ") + QString::fromUtf8(kEmojiInProgress) +
        QStringLiteral(" \\[(") + RoadmapParse::idTokenPattern() + QStringLiteral(")\\]"));
    QStringList text;
    text.reserve(mdLines.size());
    for (const QByteArray &line : mdLines) text << QString::fromUtf8(line);
    for (int i = 0; i < text.size(); ++i) {
        const auto m = rxInProgress.match(text.at(i));
        if (!m.hasMatch()) continue;
        qint64 maxTime = 0;
        const int end = RoadmapIndex::bulletBlockEnd(text, i);
        for (int j = i; j < end; ++j)
            if (!text.at(j).trimmed().isEmpty() && lineAuthorTime.at(j) > maxTime)
                maxTime = lineAuthorTime.at(j);
        if (maxTime > 0) out.insert(m.captured(1), maxTime);
    }
    return out;
}

QHash<QString, qint64>
RoadmapDialog::parseLastTouchDates(const QString &roadmapPath) {
    QHash<QString, qint64> out;
    const QFileInfo fi(roadmapPath);
    if (!fi.exists()) return out;

    QProcess git;
    git.setWorkingDirectory(fi.absolutePath());
    HostExec::start(git, QStringLiteral("git"), lastTouchBlameArgs(fi.fileName()));
    if (!git.waitForStarted(2000)) return out;
    // ANTS-1661 capped this at 5 s (was 30 s) because it ran on the GUI thread.
    // ANTS-4414 moved the DIALOG off this path entirely — refreshLastTouchDatesIfStale()
    // is what the dialog calls now, and it blocks on nothing. This synchronous
    // form survives for the tests that drive it directly and for any caller
    // that genuinely wants the answer before returning; the budget stays
    // because such a caller still cannot afford an unbounded blame.
    if (!git.waitForFinished(5000)) {
        git.kill();
        return out;
    }
    if (git.exitStatus() != QProcess::NormalExit
        || git.exitCode() != 0) {
        // Not a git repo, file not tracked, etc. — graceful.
        return out;
    }
    return lastTouchFromBlame(git.readAllStandardOutput());
}

RoadmapDialog::RoadmapDialog(const QString &roadmapPath,
                             const QString &themeName,
                             QWidget *parent,
                             Config *cfg)
    : QDialog(parent),
      m_roadmapPath(roadmapPath),
      m_themeName(themeName),
      m_config(cfg) {
    // ANTS-2049 — objectName hook so the e2e harness can resolve this dialog
    // via e2eResolveTarget(findChild) and confirm it opened after an
    // inject-click on the Roadmap button (smoke case 3).
    setObjectName(QStringLiteral("RoadmapDialog"));
    setWindowTitle(tr("Roadmap — %1").arg(QFileInfo(roadmapPath).fileName()));
    // ANTS-1100 spec: 1200x800 default; DialogChrome restores the
    // user's persisted SIZE below (D3) if they have resized us before.
    resize(1200, 800);
    setMinimumSize(720, 480);

    // ANTS-1242 — frameless + custom TitleBar so the dialog's chrome
    // honours the active theme (KWin draws the standard title bar
    // from the system colour scheme and ignores Qt's QPalette). The
    // shared helper installs the bar, wires the close/min/max
    // signals, and gives back a content QWidget to use as the
    // parent for the rest of the ctor's layouts.
    //
    // ANTS-2012 — resizable=true opts into dialogs.md D2–D4 via the
    // shared chrome: a QSizeGrip (D2), re-centering over the parent's
    // current frame on every open (D4), and bare-QSize persistence
    // under the "RoadmapDialog" key (D3, width/height only — position
    // is never persisted). This replaced the hand-rolled
    // save/restore-geometry round-trip, which violated D4 by restoring
    // an absolute window position.
    auto chrome = DialogChrome::install(this, m_themeName,
                                        /*resizable=*/true,
                                        QStringLiteral("RoadmapDialog"));
    QWidget *content = chrome.contentArea;

    // Find a sibling CHANGELOG.md (case-insensitive) for the
    // current-work signal set.
    const QDir dir = QFileInfo(roadmapPath).absoluteDir();
    for (const QFileInfo &fi : dir.entryInfoList(QDir::Files)) {
        if (fi.fileName().compare(QStringLiteral("CHANGELOG.md"),
                                  Qt::CaseInsensitive) == 0) {
            m_changelogPath = fi.absoluteFilePath();
            break;
        }
    }

    auto *root = new QVBoxLayout(content);

    buildTabBar(root);
    buildSearchRow(root);
    buildFilterRow(root);
    buildBody(root);
    setTabChain(buildButtonRow(root));
    watchSources();

    // Size restore (D3) is owned by DialogChrome::install's
    // "RoadmapDialog" sizeKey — see the ctor head. No hand-rolled
    // geometry round-trip here (ANTS-2012).

    // Restore this project's view; restoreViewState sits beside
    // saveViewState.
    const Preset persisted = restoreViewState();
    refreshShippedDatesIfStale();
    refreshLastTouchDatesIfStale();  // ANTS-1237

    applyPreset(persisted);   // fires rebuild
}

// The tab bar, first in the window (ANTS-1100 INV-7). Its click is wired
// after its tabs exist: adding the first tab fires currentChanged.
void RoadmapDialog::buildTabBar(QVBoxLayout *root) {
    m_tabs = new QTabBar(this);
    m_tabs->setObjectName(QStringLiteral("roadmap-tabs"));
    m_tabs->setExpanding(false);
    m_tabs->setDrawBase(false);
    for (const TabRow &tab : kTabs) m_tabs->addTab(tr(tab.label));
    root->addWidget(m_tabs);

    connect(m_tabs, &QTabBar::currentChanged, this,
            [this](int index) {
                if (m_suppressTabSignal) return;
                if (index < 0 || index >= int(std::size(kTabs))) return;
                applyPreset(kTabs[index].preset);
            });
}

// The search box, its debounce, and the density combo on its row.
void RoadmapDialog::buildSearchRow(QVBoxLayout *root) {
    // Search box. Debounced 120 ms per spec — saves a re-render per
    // keystroke during fast typing.
    auto *searchRow = new QHBoxLayout();
    auto *searchLabel = new QLabel(tr("Search:"), this);
    m_searchBox = new QLineEdit(this);
    m_searchBox->setObjectName(QStringLiteral("roadmap-search-box"));
    // Indie-review-2026-05-14 lane-6 M-4: placeholderText is not
    // guaranteed to map to AT-SPI Name; set the accessible name
    // explicitly so Orca/NVDA announce the search box.
    m_searchBox->setAccessibleName(tr("Roadmap search"));
    m_searchBox->setPlaceholderText(
        tr("Substring match (or id:NNNN to jump to a specific ID)"));
    m_searchBox->setClearButtonEnabled(true);
    // ANTS-1234 — install the dialog itself as an event filter on the
    // search box so Esc clears + blurs the box instead of closing the
    // dialog (eventFilter override below). Without this filter, the
    // unhandled Esc would bubble to QDialog::reject.
    m_searchBox->installEventFilter(this);
    searchRow->addWidget(searchLabel);
    searchRow->addWidget(m_searchBox, 1);
    root->addLayout(searchRow);

    // ANTS-1238 — density combo.
    // Order matches the Density enum (Compact=0, Cozy=1,
    // Comfortable=2). m_density is the live source of truth;
    // currentIndex is set from m_density. Combo signal flips
    // m_density, persists to Config (when present), triggers
    // rebuild(). Spec: docs/specs/ANTS-1238-roadmapdialog-v2-density-toggle-compact.md § 3.b.
    //
    // Config is optional (matches the existing `if (m_config)`
    // guard pattern in the ctor — tests construct RoadmapDialog
    // with cfg=nullptr). When null, m_density stays at its default
    // Cozy initialiser and combo changes don't persist.
    if (m_config) {
        m_density = densityFromString(m_config->roadmapDensity());
    }
    m_densityCombo = new QComboBox(this);
    m_densityCombo->setObjectName(QStringLiteral("roadmap-density-combo"));
    m_densityCombo->addItem(tr("Compact"));      // index 0
    m_densityCombo->addItem(tr("Cozy"));         // index 1 (default)
    m_densityCombo->addItem(tr("Comfortable"));  // index 2
    m_densityCombo->setCurrentIndex(densityToIndex(m_density));
    m_densityCombo->setAccessibleName(tr("Roadmap card density"));
    connect(m_densityCombo,
            QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
                m_density = indexToDensity(idx);
                if (m_config) {
                    m_config->setRoadmapDensity(densityToString(m_density));
                }
                m_lastHtml.clear();  // bust dedup cache
                rebuild();
            });
    // ANTS-4412 — density moves to the SEARCH row's trailing edge. It is a
    // view preference, not a filter, and sitting inside the filter row is
    // what made that row read as an unbounded list of toggles.
    searchRow->addWidget(m_densityCombo.data());

    // ANTS-1100: 120 ms search debounce so a fast typist doesn't
    // re-render after every keystroke.
    m_searchDebounce.setSingleShot(true);
    m_searchDebounce.setInterval(120);
    connect(&m_searchDebounce, &QTimer::timeout, this, &RoadmapDialog::rebuild);
    connect(m_searchBox, &QLineEdit::textChanged, this,
            [this]() { m_searchDebounce.start(); });
    // ANTS-4412 — the reset button reflects search too, and NOT through the
    // debounce: the button says whether the list is narrowed, and lagging
    // that by 120 ms would make it briefly lie about the state on screen.
    connect(m_searchBox, &QLineEdit::textChanged, this,
            [this]() { updateFilterSummaries(); });
}

// The filter row: the contents switch, the Status and Kind popups, and the
// reset button, with their summaries.
void RoadmapDialog::buildFilterRow(QVBoxLayout *root) {
    auto *filterRow = new QHBoxLayout();

    // ANTS-4415 — the contents pane's own switch, first in the row because it
    // controls the pane immediately below-left of it. Checkable rather than a
    // two-label toggle: the pressed state IS "the pane is showing", so the
    // control cannot disagree with what it controls.
    m_tocToggleBtn = new QToolButton(this);
    m_tocToggleBtn->setObjectName(QStringLiteral("roadmap-toc-toggle-button"));
    m_tocToggleBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_tocToggleBtn->setText(tr("Contents"));
    m_tocToggleBtn->setCheckable(true);
    m_tocToggleBtn->setFocusPolicy(Qt::StrongFocus);
    m_tocToggleBtn->setAccessibleName(tr("Show or hide the contents pane"));
    m_tocToggleBtn->setToolTip(tr("Show or hide the table of contents"));
    filterRow->addWidget(m_tocToggleBtn.data());

    // ANTS-1235 — the visible word is "Shipped" (not "Done") to match the
    // roadmap-format vocabulary; accessibleName is what Orca / NVDA speak,
    // kept terse and verb-led. Every status box starts checked.
    for (size_t i = 0; i < std::size(kFilterRows); ++i) {
        const FilterRow &row = kFilterRows[i];
        auto *cb = new QCheckBox(tr(row.boxText), this);
        cb->setObjectName(QLatin1String(row.boxName));
        cb->setAccessibleName(tr(row.boxA11y));
        cb->setChecked(true);
        m_statusBoxes[i] = cb;
    }
    // ANTS-4412 — the status boxes go into a popup instead of edge to
    // edge. They are the SAME widgets, re-parented: every connect() above and
    // below, every objectName, every accessibleName and the whole persistence
    // path are untouched, and `findChild<QCheckBox*>("roadmap-filter-done")`
    // still resolves because a QMenu owned by the dialog is in its object
    // tree. That is the whole reason this is a re-parent and not a rewrite —
    // the busy row was chrome, and only chrome should change.
    auto *statusMenu = new QMenu(this);
    statusMenu->setObjectName(QStringLiteral("roadmap-filter-status-menu"));
    const auto addToMenu = [](QMenu *menu, QCheckBox *cb) {
        auto *wa = new QWidgetAction(menu);
        wa->setDefaultWidget(cb);
        menu->addAction(wa);
    };
    for (QCheckBox *cb : statusBoxes())
        addToMenu(statusMenu, cb);

    m_statusFilterBtn = new QToolButton(this);
    m_statusFilterBtn->setObjectName(QStringLiteral("roadmap-filter-status-button"));
    m_statusFilterBtn->setPopupMode(QToolButton::InstantPopup);
    m_statusFilterBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_statusFilterBtn->setMenu(statusMenu);
    // Keyboard parity with the checkbox row it replaces: the button takes tab
    // focus, Space/Enter/Down opens the menu, and the boxes inside are
    // reachable with the arrow keys. A collapse that costs keyboard access
    // would be a regression dressed as tidying.
    m_statusFilterBtn->setFocusPolicy(Qt::StrongFocus);
    m_statusFilterBtn->setAccessibleName(tr("Status filter"));
    filterRow->addWidget(m_statusFilterBtn.data());
    // ANTS-1106 — Kind-faceted secondary filter. Empty by default
    // (no narrowing). Each checkbox toggles a Kind value in
    // m_kindFilter and triggers a re-render. Emoji prefixes are
    // visual cues — `audit-fix` ought to pop visually vs
    // `implement` so the user can distinguish at a glance which
    // categories of work are queued.
    // ANTS-4412 — the always-visible boxes become one summarising button,
    // by the same re-parent as the status set above. `kindLabel` is kept and
    // hidden rather than deleted: its objectName is a documented handle and
    // the button carries the label's text now.
    auto *kindMenu = new QMenu(this);
    kindMenu->setObjectName(QStringLiteral("roadmap-filter-kind-menu"));
    auto *kindLabel = new QLabel(tr("Kind:"), this);
    kindLabel->setObjectName(QStringLiteral("roadmap-filter-kind-label"));
    kindLabel->hide();
    // KindEntry table is at file scope (see kKinds in the anon
    // namespace) so the ctor's build loop and the ANTS-1150
    // persisted-Kind-filter restore iterate the same source-of-
    // truth table.
    for (const KindEntry &k : kKinds) {
        auto *cb = new QCheckBox(tr(k.labelTxt), this);
        cb->setObjectName(QString::fromLatin1(k.objectName));
        cb->setChecked(false);  // empty filter by default = show all
        const QString kindValue = QString::fromLatin1(k.value);
        m_kindCheckboxes.insert(kindValue, cb);
        connect(cb, &QCheckBox::toggled, this,
                [this, kindValue](bool on) {
                    if (on) m_kindFilter.insert(kindValue);
                    else    m_kindFilter.remove(kindValue);
                    m_lastHtml.clear();  // force re-render
                    // The Kind set belongs to the tab it was set on
                    // (user request 2026-09-29), saved per project.
                    const int key = static_cast<int>(m_activePreset);
                    m_tabFilters[key] = tabFiltersFor(m_activePreset);
                    m_tabFilters[key].kinds = m_kindFilter;
                    saveViewState();
                    rebuild();
                });
        addToMenu(kindMenu, cb);
    }

    m_kindFilterBtn = new QToolButton(this);
    m_kindFilterBtn->setObjectName(QStringLiteral("roadmap-filter-kind-button"));
    m_kindFilterBtn->setPopupMode(QToolButton::InstantPopup);
    m_kindFilterBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_kindFilterBtn->setMenu(kindMenu);
    m_kindFilterBtn->setFocusPolicy(Qt::StrongFocus);
    m_kindFilterBtn->setAccessibleName(tr("Kind filter"));
    filterRow->addWidget(m_kindFilterBtn.data());

    // ANTS-4412 — the affordance the collapse OWES. Two summarising buttons
    // can hide why a list looks short in a way sixteen visible checkboxes
    // never could, so a one-click restore ships in the same pass rather than
    // as a follow-up. Disabled while nothing is filtered, which doubles as
    // the at-a-glance "no filters active" signal.
    m_resetFiltersBtn = new QToolButton(this);
    m_resetFiltersBtn->setObjectName(QStringLiteral("roadmap-filter-reset-button"));
    m_resetFiltersBtn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_resetFiltersBtn->setText(tr("Reset filters"));
    m_resetFiltersBtn->setFocusPolicy(Qt::StrongFocus);
    m_resetFiltersBtn->setAccessibleName(tr("Clear all roadmap filters"));
    m_resetFiltersBtn->setToolTip(
        tr("Put this tab's filters back to its defaults and clear the search"));
    connect(m_resetFiltersBtn.data(), &QToolButton::clicked, this, [this] {
        // This tab only, back to its own defaults: a named tab's statuses
        // are what the tab is FOR, so "reset" on Far Future is not "show
        // everything".
        m_tabFilters.remove(static_cast<int>(m_activePreset));
        if (m_searchBox) m_searchBox->clear();
        applyPreset(m_activePreset);
    });
    filterRow->addWidget(m_resetFiltersBtn.data());
    filterRow->addStretch(1);
    root->addLayout(filterRow);

    // Keep the summaries honest on every toggle, whichever control moved.
    for (QCheckBox *cb : statusBoxes())
        if (cb) connect(cb, &QCheckBox::toggled, this,
                        [this] { updateFilterSummaries(); });
    for (QCheckBox *cb : std::as_const(m_kindCheckboxes))
        if (cb) connect(cb, &QCheckBox::toggled, this,
                        [this] { updateFilterSummaries(); });
    // After the summaries above: a toggle updates the summaries first.
    for (QCheckBox *cb : statusBoxes())
        connect(cb, &QCheckBox::toggled, this, &RoadmapDialog::onCheckboxToggled);
    updateFilterSummaries();
}

// The contents pane and the viewer, side by side in a splitter.
void RoadmapDialog::buildBody(QVBoxLayout *root) {
    // Body: TOC list (left) + rendered viewer (right) inside a
    // QSplitter so the user can resize the sidebar. QTextBrowser
    // (vs plain QTextEdit) for `scrollToAnchor` support — the TOC
    // entries jump to `<a name="roadmap-toc-N">` anchors emitted by
    // renderCardsHtml.
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setObjectName(QStringLiteral("roadmap-splitter"));

    m_toc = new QListWidget(splitter);
    m_toc->setObjectName(QStringLiteral("roadmap-toc"));
    // Indie-review-2026-05-14 lane-6 M-4: name the TOC + viewer.
    m_toc->setAccessibleName(tr("Roadmap table of contents"));
    m_toc->setUniformItemSizes(false);
    m_toc->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_toc->setSelectionMode(QAbstractItemView::SingleSelection);
    m_toc->setMinimumWidth(180);
    splitter->addWidget(m_toc);

    m_viewer = new QTextBrowser(splitter);
    m_viewer->setAccessibleName(tr("Roadmap content"));
    m_viewer->setReadOnly(true);
    // Internal anchors only — disable navigation on `<a href>` so a
    // stray markdown link can't replace the document.
    m_viewer->setOpenLinks(false);
    m_viewer->setOpenExternalLinks(false);
    // ANTS-1239 / ANTS-1240 — apply the active terminal theme to the
    // child widgets' palettes so the Roadmap window blends with the rest
    // of the app instead of falling through to Qt's default dark palette.
    // The ctor's DialogChrome::install has already themed the dialog
    // itself and its title bar.
    //
    // - m_viewer (QTextBrowser) gets Base/Text/Link/LinkVisited. Qt's
    //   text engine paints <a> foreground using `QPalette::Link`,
    //   *not* the CSS `color` property — on Qt 6's default palette
    //   that role is near-black against most dark themes (user report
    //   2026-05-11). Setting Link/LinkVisited to textPrimary keeps the
    //   section-header chevron + title links legible. Base = bgPrimary
    //   so the area around the cards matches the terminal background
    //   instead of Qt's generic dark gray.
    // - m_toc (QListWidget) gets Base/Text + Highlight/HighlightedText
    //   so the sidebar matches and the selection indicator stays
    //   visible on every theme.
    {
        const Theme &th = Themes::byName(m_themeName);

        QPalette vp = m_viewer->palette();
        vp.setColor(QPalette::Base, th.bgPrimary);
        vp.setColor(QPalette::Text, th.textPrimary);
        vp.setColor(QPalette::Link, th.textPrimary);
        vp.setColor(QPalette::LinkVisited, th.textPrimary);
        m_viewer->setPalette(vp);

        QPalette tp = m_toc->palette();
        tp.setColor(QPalette::Base, th.bgPrimary);
        tp.setColor(QPalette::Text, th.textPrimary);
        tp.setColor(QPalette::Highlight, th.accent);
        tp.setColor(QPalette::HighlightedText, th.bgPrimary);
        m_toc->setPalette(tp);
    }
    // ANTS-1154: card / section toggle anchors use the `ants://` URL
    // scheme. The handler dispatches by URL verb and mutates the
    // relevant Config state set.
    connect(m_viewer, &QTextBrowser::anchorClicked,
            this, &RoadmapDialog::handleAnchorClicked);
    // Custom context menu — the auto-generated one parents its popup
    // to the QTextBrowser, which on Wayland (frameless translucent
    // parent stack on this build) makes Copy a no-op and traps the
    // popup so outside-clicks don't dismiss it. See QTBUG-79126.
    m_viewer->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_viewer, &QWidget::customContextMenuRequested,
            this, &RoadmapDialog::showViewerContextMenu);
    splitter->addWidget(m_viewer);

    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({260, 940});
    root->addWidget(splitter, 1);

    // ANTS-4415 — wire the toggle now the pane it hides exists. setCollapsible
    // as well as the explicit hide: without it the splitter refuses to drag the
    // pane below m_toc's 180px minimum, so the handle and the button would
    // disagree about whether the pane can go away.
    splitter->setCollapsible(0, true);
    m_tocVisible = m_config ? m_config->roadmapTocVisible() : true;
    if (QListWidget *toc = m_toc.data())   // a bare deref trips GCC -Wnull-dereference
        toc->setVisible(m_tocVisible);
    m_tocToggleBtn->setChecked(m_tocVisible);
    connect(m_tocToggleBtn.data(), &QToolButton::toggled, this,
            [this](bool on) {
        m_tocVisible = on;
        // ANTS-4544 — the guard on this very line proves m_toc non-null, but at
        // -O3 GCC inlines the QPointer accessor through the signal dispatch that
        // calls this lambda, loses the guard, and reports a false-positive twice.
        // Same class as ANTS-1554 / ANTS-3358 / ANTS-3505, closed the same way:
        // GCC-only, scoped to the two guarded derefs. NOT ANTS-3514, which is a
        // genuinely unchecked pointer.
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
        if (m_toc) m_toc->setVisible(on);
        if (m_config) m_config->setRoadmapTocVisible(on);
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic pop
#endif
        // Showing it again has to fill it: rebuild() skips the TOC walk while
        // hidden, so the pane's contents are whatever the last visible render
        // left — stale, or empty if it started hidden.
        //
        // Dropping the cached HTML is what makes that re-render actually run.
        // rebuild() returns early when the HTML it just built equals the last
        // one, and that guard sits BEFORE the TOC block — so with the viewer
        // unchanged (which is the normal case here, since showing a pane
        // changes no card) the re-render would skip the very work it was
        // scheduled for and the pane would come back empty. Caught by
        // roadmap_toc_toggle's HiddenPaneCostsNothingAndRefillsOnReturn.
        // ANTS-7316 — forgetting what the pane was filled from refills it even
        // when the source has not moved since.
        if (on) {
            m_lastHtml.clear();
            m_tocFilledFrom.clear();
            scheduleRebuild();
        }
    });

    // Activating or clicking a contents entry scrolls the viewer to it.
    const auto jumpToEntry = [this](QListWidgetItem *item) {
        if (!item || !m_viewer) return;
        const QString anchor = item->data(Qt::UserRole).toString();
        if (anchor.isEmpty()) return;
        m_viewer->scrollToAnchor(anchor);
    };
    connect(m_toc, &QListWidget::itemActivated, this, jumpToEntry);
    connect(m_toc, &QListWidget::itemClicked, this, jumpToEntry);
    // ANTS-5610 — whether the date columns wrap depends on the viewer's
    // width, so a resize re-applies the grid once the drag settles.
    m_gridDebounce.setSingleShot(true);
    m_gridDebounce.setInterval(80);
    connect(&m_gridDebounce, &QTimer::timeout, this, [this]() {
        if (m_viewer) applyCardColumnGrid(m_viewer->document(), m_density);
    });
    m_viewer->viewport()->installEventFilter(this);
}

// Refresh, Reset View and Close. Returns them in that order.
QList<QWidget *> RoadmapDialog::buildButtonRow(QVBoxLayout *root) {
    // Plain QPushButton in an HBox row, mirroring the bg-tasks dialog
    // pattern that closes reliably on KDE/KWin + Qt 6.11 + frameless
    // translucent parent on Wayland. Earlier 0.7.43 attempt used
    // QDialogButtonBox::Close with both `rejected` and direct `clicked`
    // wiring; user reports in 0.7.49 confirmed the QDialogButtonBox
    // path still drops the click — likely the same xdg-shell modal /
    // role-dispatch interaction documented in QTBUG-79126. The plain
    // QPushButton route (no role-based dispatch) is what bg-tasks /
    // settings dialogs use successfully on this stack.
    auto *btnRow = new QHBoxLayout;
    // ANTS-1154 — Refresh button: force a re-read + rebuild. Bound to
    // F5 via QShortcut below. Live updates already fire on file
    // changes via QFileSystemWatcher, so this is the safety net for
    // cases where the watcher misses a change (atomic-rename, NFS).
    auto *refreshBtn = new QPushButton(tr("Refresh"), this);
    refreshBtn->setObjectName(QStringLiteral("roadmap-refresh-button"));
    refreshBtn->setShortcut(QKeySequence(Qt::Key_F5));
    connect(refreshBtn, &QPushButton::clicked, this, [this]() {
        m_lastHtml.clear();  // bust the dedup cache
        refreshShippedDatesIfStale();
        refreshLastTouchDatesIfStale();  // ANTS-1237
        rebuild();
    });
    btnRow->addWidget(refreshBtn);
    // ANTS-1154 — Reset View button: clear active-tab expand state
    // and search, restore filter checkboxes to the active preset's
    // default. Does not change the active tab (INV-15). Asks for
    // confirmation via a small inline label change rather than a
    // modal — partially sighted users do better without surprise
    // modals.
    auto *resetBtn = new QPushButton(tr("Reset View"), this);
    resetBtn->setObjectName(QStringLiteral("roadmap-reset-button"));
    // One timer, restarted on each arm and stopped on confirm, so the
    // timeout of an earlier arm cannot disarm a later one.
    auto *disarmTimer = new QTimer(resetBtn);
    disarmTimer->setSingleShot(true);
    disarmTimer->setInterval(3000);
    connect(disarmTimer, &QTimer::timeout, resetBtn, [resetBtn]() {
        resetBtn->setText(tr("Reset View"));
    });
    connect(resetBtn, &QPushButton::clicked, this, [this, resetBtn, disarmTimer]() {
        // First click: warn. Second click: do it.
        const QString armed = tr("Reset View (click again to confirm)");
        if (resetBtn->text() != armed) {
            resetBtn->setText(armed);
            disarmTimer->start();
            return;
        }
        disarmTimer->stop();
        resetBtn->setText(tr("Reset View"));
        m_expandedItems.clear();
        m_expandedSections.clear();
        if (m_searchBox) m_searchBox->clear();
        // Put the current tab back to its defaults. Same path as a tab
        // click, but without changing the tab.
        m_tabFilters.remove(static_cast<int>(m_activePreset));
        applyPreset(m_activePreset);
    });
    btnRow->addWidget(resetBtn);
    btnRow->addStretch();
    auto *closeBtn = new QPushButton(tr("Close"), this);
    closeBtn->setObjectName(QStringLiteral("roadmap-close-button"));
    closeBtn->setDefault(true);
    closeBtn->setAutoDefault(true);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
    btnRow->addWidget(closeBtn);
    root->addLayout(btnRow);
    return {refreshBtn, resetBtn, closeBtn};
}

void RoadmapDialog::setTabChain(const QList<QWidget *> &buttons) {
    // ANTS-1350 (lane-6 L-1) — explicit, deterministic keyboard tab order.
    // Without this the order is creation-order-incidental and shuffles silently
    // whenever a widget is inserted. Chain the focusable controls in reading
    // order. The status and Kind checkboxes live in popup menus, which are
    // other windows that setTabOrder cannot reach, so their buttons stand in
    // for them. Buttons come last.
    QList<QWidget *> tabChain;
    if (m_tabs)             tabChain << m_tabs.data();
    if (m_searchBox)        tabChain << m_searchBox.data();
    if (m_densityCombo)     tabChain << m_densityCombo.data();
    for (QToolButton *b : {m_tocToggleBtn.data(), m_statusFilterBtn.data(),
                           m_kindFilterBtn.data(), m_resetFiltersBtn.data()})
        if (b) tabChain << b;
    if (m_toc)    tabChain << m_toc.data();
    if (m_viewer) tabChain << m_viewer.data();
    tabChain << buttons;
    for (int i = 1; i < tabChain.size(); ++i)
        QWidget::setTabOrder(tabChain[i - 1], tabChain[i]);
}

// Re-render when the roadmap, the CHANGELOG or the archive folder changes.
void RoadmapDialog::watchSources() {
    // Live-update plumbing: 200 ms file-change debounce shared with
    // sibling dialogs (review-changes, bg-tasks). Kept separate from
    // m_searchDebounce (buildSearchRow) — the two have different latency budgets:
    // file-change can ride a 200 ms editor-save burst, while typing
    // search needs the snappier 120 ms feel. Merging into one timer
    // (ANTS-1123 indie-review LOW-6) would force one budget to win and
    // hurt either watch-burst coalescing or per-keystroke latency.
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(200);
    connect(&m_debounce, &QTimer::timeout, this, &RoadmapDialog::rebuild);

    m_watcher.addPath(m_roadmapPath);
    if (!m_changelogPath.isEmpty()) m_watcher.addPath(m_changelogPath);
    // Watch the archive directory too, so a /bump rotation that adds
    // a new <MAJOR>.<MINOR>.md to docs/roadmap/ triggers a rebuild
    // while the dialog is open. Per-file watches happen lazily — only
    // when an archive file is read does the user benefit from change
    // detection on it; for now, dir-watch is enough to pick up adds.
    const QString archiveDir = historyArchiveDir();
    if (!archiveDir.isEmpty()) m_watcher.addPath(archiveDir);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged,
            this, &RoadmapDialog::scheduleRebuild);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged,
            this, &RoadmapDialog::scheduleRebuild);
}

// ANTS-4414 — was `= default`, and had to stop being.
//
// The last-touch blame is a QProcess parented to this dialog, so ~QWidget's
// deleteChildren() destroys it. ~QProcess on a RUNNING process kills it and
// waits — and that wait pumps the finished signal, which reaches a lambda that
// calls scheduleRebuild() on a dialog whose derived half has already been
// destructed. Measured as heap corruption inside deleteChildren(), not as a
// clean null deref, which is what makes it worth this comment: closing the
// dialog while a blame was in flight aborted the process.
//
// Tear it down here, where `this` is still whole: disconnect first so nothing
// can call back, then kill.
RoadmapDialog::~RoadmapDialog() {
    for (QPointer<QProcess> *slot : {&m_lastTouchProc, &m_commitsProc}) {
        if (!*slot) continue;
        QProcess *git = *slot;
        *slot = nullptr;
        git->disconnect(this);
        git->kill();
        // Reap it, so the child does not outlive us as a zombie. Short budget:
        // the process has already been signalled and this runs on close.
        git->waitForFinished(2000);
    }
}

void RoadmapDialog::persistOnClose() {
    // Size is persisted by DialogChrome on close (D3, "RoadmapDialog"
    // sizeKey); ANTS-2012 dropped the hand-rolled geometry blob, which
    // also stored window position (D4 violation).
    if (!m_config) return;
    // ANTS-1154 §4.5 / INV-13 — remember where the user scrolled to, then
    // save it with the open cards and sections as this project's view state
    // (ANTS-5214). A second call with nothing changed writes nothing.
    captureScrollAnchor();
    saveViewState();
}

// ANTS-6541 — Esc and the title-bar × reach done() through reject() alone,
// never closeEvent; a close() of a hidden dialog reaches closeEvent alone.
void RoadmapDialog::done(int result) {
    persistOnClose();
    QDialog::done(result);
}

void RoadmapDialog::closeEvent(QCloseEvent *event) {
    persistOnClose();
    QDialog::closeEvent(event);
}

// ANTS-1264 — first-show restore. Deferred one event-loop turn (singleShot
// 0) so the QTextBrowser has been laid out against its real viewport size;
// restoring against a still-zero-height scrollbar in showEvent itself would
// clamp every target to 0. `this` as the timer context auto-cancels the
// callback if the dialog is destroyed before it fires.
void RoadmapDialog::showEvent(QShowEvent *event) {
    QDialog::showEvent(event);
    if (m_scrollRestored) return;
    m_scrollRestored = true;
    QTimer::singleShot(0, this, [this] { restoreScrollAnchor(); });
}

namespace {

// ANTS-1264 — scan the rendered roadmap document for card anchors
// (`rm-<id>`, emitted by renderCardsHtml as `<a name="rm-...">` in the card's first cell),
// returning each card's id and its pixel top in document coordinates (the
// vertical-scrollbar value that puts that card at the viewport top).
// Section headers carry positional `roadmap-toc-N` anchors which are not
// edit-stable, so only the id-keyed card anchors are collected — the
// section fallback is resolved via these same card anchors (the first
// rendered card of a section), not the header.
struct RenderedCard {
    QString id;
    int top = 0;
};
QVector<RenderedCard> scanRenderedCards(const QTextDocument *doc) {
    QVector<RenderedCard> cards;
    if (!doc) return cards;
    QAbstractTextDocumentLayout *layout = doc->documentLayout();
    if (!layout) return cards;
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        for (QTextBlock::iterator it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment f = it.fragment();
            if (!f.isValid()) continue;
            for (const QString &name : f.charFormat().anchorNames()) {
                if (!name.startsWith(QLatin1String("rm-"))) continue;
                cards.push_back(
                    {name.mid(3), qRound(layout->blockBoundingRect(b).top())});
            }
        }
    }
    return cards;
}

}  // namespace

// ANTS-1264 — pure INV-13 resolver: card → section → top.
RoadmapDialog::ScrollTarget
RoadmapDialog::resolveScrollAnchor(const ScrollAnchor &saved,
                                   const QSet<QString> &presentIds,
                                   const QSet<QString> &presentSlugs) {
    ScrollTarget t;
    if (!saved.id.isEmpty() && presentIds.contains(saved.id)) {
        t.kind = ScrollTarget::Card;
        t.id = saved.id;
        t.offsetPx = saved.offsetPx;
    } else if (!saved.sectionSlug.isEmpty()
               && presentSlugs.contains(saved.sectionSlug)) {
        t.kind = ScrollTarget::Section;
        t.sectionSlug = saved.sectionSlug;
    }  // else: default Top.
    return t;
}

void RoadmapDialog::captureScrollAnchor() {
    if (!m_config || !m_viewer) return;
    auto *vbar = m_viewer->verticalScrollBar();
    if (!vbar) return;
    const int scrollY = vbar->value();

    // Topmost card sitting at or above the viewport top.
    const QVector<RenderedCard> cards = scanRenderedCards(m_viewer->document());
    QString topId;
    int topCardTop = -1;
    for (const RenderedCard &c : cards) {
        if (c.top <= scrollY && c.top > topCardTop) {
            topCardTop = c.top;
            topId = c.id;
        }
    }

    // ANTS-5214 — keyed by the tab actually showing. The global active-
    // preset key this read before is a seed nothing writes any more.
    QJsonObject &anchors = m_scrollAnchors;
    const QString key = presetName(m_activePreset);

    if (topId.isEmpty()) {
        // Scrolled above the first card (header region) — drop any saved
        // anchor for this tab so the next open lands at the top.
        anchors.remove(key);
    } else {
        // ID → section slug (the edit-stable fallback key), from the tab's
        // cached records; tabSource() re-reads only if a file moved since.
        QString slug;
        const SourceCache *src = tabSource(nullptr);
        const QVector<BulletRecord> recs = src ? src->bullets : QVector<BulletRecord>{};
        for (const BulletRecord &r : recs) {
            if (r.id == topId) {
                slug = r.sectionSlug;
                break;
            }
        }
        QJsonObject a;
        a.insert(QStringLiteral("slug"), slug);
        a.insert(QStringLiteral("id"), topId);
        a.insert(QStringLiteral("offset"), scrollY - topCardTop);
        anchors.insert(key, a);
    }
}

void RoadmapDialog::restoreScrollAnchor() {
    if (!m_config || !m_viewer) return;
    const QJsonObject a = m_scrollAnchors.value(presetName(m_activePreset)).toObject();
    if (a.isEmpty()) return;

    ScrollAnchor saved;
    saved.sectionSlug = a.value(QStringLiteral("slug")).toString();
    saved.id = a.value(QStringLiteral("id")).toString();
    saved.offsetPx = a.value(QStringLiteral("offset")).toInt();

    // Present id set + per-card pixel tops from the rendered document; the
    // section-slug set is the slugs of those rendered cards (a section is
    // reachable only if at least one of its cards is on screen).
    const QVector<RenderedCard> cards = scanRenderedCards(m_viewer->document());
    if (cards.isEmpty()) return;
    QSet<QString> presentIds;
    QHash<QString, int> topById;
    for (const RenderedCard &c : cards) {
        presentIds.insert(c.id);
        topById.insert(c.id, c.top);
    }
    QHash<QString, QString> slugById;
    QSet<QString> presentSlugs;
    const SourceCache *src = tabSource(nullptr);
    const QVector<BulletRecord> recs = src ? src->bullets : QVector<BulletRecord>{};
    for (const BulletRecord &r : recs) {
        if (!presentIds.contains(r.id)) continue;
        slugById.insert(r.id, r.sectionSlug);
        presentSlugs.insert(r.sectionSlug);
    }

    const ScrollTarget t = resolveScrollAnchor(saved, presentIds, presentSlugs);
    auto *vbar = m_viewer->verticalScrollBar();
    if (!vbar) return;
    int target = -1;
    if (t.kind == ScrollTarget::Card) {
        target = topById.value(t.id, -1);
        if (target >= 0) target += t.offsetPx;
    } else if (t.kind == ScrollTarget::Section) {
        // First rendered card of the surviving section (smallest top).
        for (const RenderedCard &c : cards) {
            if (slugById.value(c.id) != t.sectionSlug) continue;
            if (target < 0 || c.top < target) target = c.top;
        }
    }
    if (target >= 0) vbar->setValue(qBound(0, target, vbar->maximum()));
}

// ANTS-1236 — Roadmap dialog keyboard cheatsheet trigger. `?` opens
// `RoadmapShortcutsDialog` (lazy + reused via QPointer per INV-6);
// pressing `?` again on the cheatsheet itself closes it. The
// search-box-focus guard (INV-4) lets the user type `?` into the
// substring filter — when the QLineEdit owns focus its own
// keyPressEvent runs first and consumes the event, so the guard is
// belt-and-braces for the case where focus has logically escaped.
//
// Layout-robust match via `event->text()` rather than `Key_Question` —
// AltGr+something on Polish layouts, dead-key sequences, etc. still
// resolve to "?" at the text() level even where Qt omits Key_Question.
void RoadmapDialog::keyPressEvent(QKeyEvent *event) {
    // ANTS-1234 — `/` focuses the search box (Linear / GitHub / Notion
    // convention). Layout-robust via event->text() so AltGr / dead-key
    // routes still hit it. Gated on !m_searchBox->hasFocus() so the
    // user can type `/` into the predicate itself (URLs, paths, etc.).
    if (event
        && event->text() == QLatin1String("/")
        && !(event->modifiers() & Qt::ControlModifier)
        && !(m_searchBox && m_searchBox->hasFocus())) {
        focusSearchBox();
        event->accept();
        return;
    }
    if (event
        && event->text() == QLatin1String("?")
        && !(event->modifiers() & Qt::ControlModifier)
        && !(m_searchBox && m_searchBox->hasFocus())) {
        if (!m_shortcutsDialog) {
            m_shortcutsDialog = new RoadmapShortcutsDialog(m_themeName, this);
        }
        m_shortcutsDialog->show();
        m_shortcutsDialog->raise();
        m_shortcutsDialog->activateWindow();
        event->accept();
        return;
    }
    QDialog::keyPressEvent(event);
}

// ANTS-1234 — focus the search box and select any pre-existing text
// so the next keystroke replaces it. Called from keyPressEvent on `/`.
void RoadmapDialog::focusSearchBox() {
    if (!m_searchBox) return;
    m_searchBox->setFocus(Qt::ShortcutFocusReason);
    m_searchBox->selectAll();
}

// ANTS-1234 — Esc handler for the search box. Consumes the event so
// QDialog::reject doesn't fire on a focused-search Esc. For every
// other key, falls through to QDialog::eventFilter so the QLineEdit
// receives PgUp / F5 / typing characters normally.
bool RoadmapDialog::eventFilter(QObject *obj, QEvent *event) {
    if (obj == m_searchBox && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if (ke->key() == Qt::Key_Escape) {
            m_searchBox->clear();
            m_searchBox->clearFocus();
            return true;
        }
    }
    if (m_viewer && obj == m_viewer->viewport()
        && event->type() == QEvent::Resize) {
        auto *re = static_cast<QResizeEvent *>(event);
        if (re->size().width() != re->oldSize().width()) m_gridDebounce.start();
    }
    return QDialog::eventFilter(obj, event);
}

void RoadmapDialog::showViewerContextMenu(const QPoint &pos) {
    if (!m_viewer) return;
    // Parent the menu to the dialog top-level (not m_viewer) so the
    // Wayland xdg_popup attaches to the dialog's surface, which has a
    // stable role. Parenting to m_viewer can produce a popup whose
    // surface the compositor never grants input to.
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const bool hasSelection = m_viewer->textCursor().hasSelection();
    auto *copyAct = menu->addAction(tr("Copy"));
    copyAct->setEnabled(hasSelection);
    copyAct->setShortcut(QKeySequence::Copy);
    connect(copyAct, &QAction::triggered, this, [this]() {
        if (m_viewer) m_viewer->copy();
    });
    auto *selectAllAct = menu->addAction(tr("Select All"));
    selectAllAct->setShortcut(QKeySequence::SelectAll);
    connect(selectAllAct, &QAction::triggered, this, [this]() {
        if (m_viewer) m_viewer->selectAll();
    });
    menu->popup(m_viewer->viewport()->mapToGlobal(pos));
}

bool RoadmapDialog::isValidAnchorTarget(const QString &target) {
    // ANTS-1276 — accept only the shape the dialog's own hrefs emit: a
    // roadmap item ID (e.g. ANTS-1145, MAME_CURATOR-7) or a section
    // slug (e.g. performance-2): letters, digits, `-` and `_`. Letters and
    // digits are any script's, as RoadmapIndex::slugifyHeading keeps them,
    // so a section headed `## Café` opens. Bound the length so a
    // pathological-but-charset-clean target can't bloat the persisted
    // config either.
    if (target.isEmpty() || target.size() > 200) return false;
    for (const QChar ch : target) {
        if (!ch.isLetterOrNumber() && ch != u'-' && ch != u'_') return false;
    }
    return true;
}

// ANTS-1154 — anchorClicked handler for `ants://` URLs emitted by
// renderCardsHtml. Dispatches by verb: expand / collapse toggle a card's
// ID in m_expandedItems;
// expand-section / collapse-section toggle a section's slug in
// m_expandedSections. Each mutation schedules a rebuild so the new state
// renders.
void RoadmapDialog::handleAnchorClicked(const QUrl &link) {
    if (link.scheme() != QLatin1String("ants")) {
        // Internal-anchor jumps (`#roadmap-toc-N`) come through here
        // too because setOpenLinks(false) routes ALL anchor clicks
        // to this signal. Pass them to scrollToAnchor.
        //
        // Indie-review-2026-05-14 lane-6 H-2: only treat the link as
        // an internal-anchor jump when it really is one — scheme +
        // host both empty, fragment non-empty. A hostile ROADMAP.md
        // shipping `[click](https://attacker.example/#evil)` would
        // otherwise feed an attacker-controlled fragment string into
        // scrollToAnchor. scrollToAnchor is safe today (no JS / no
        // IO) but accepting arbitrary external schemes silently
        // turns this handler into an attack surface the moment a
        // future maintainer extends it (e.g. logging or opening the
        // link "for convenience").
        const bool isInternalAnchor = link.scheme().isEmpty()
                                       && link.host().isEmpty();
        if (m_viewer && isInternalAnchor && !link.fragment().isEmpty()) {
            m_viewer->scrollToAnchor(link.fragment());
        }
        return;
    }
    const QString verb = link.host();
    // QUrl strips the leading `/` of the path — `ants://expand/ANTS-1145`
    // gives host="expand", path="/ANTS-1145".
    QString target = link.path();
    if (target.startsWith('/')) target.remove(0, 1);
    if (target.isEmpty()) return;

    // ANTS-1276 — validate the target before it lands in the
    // expanded-state sets, which serialise verbatim to Config on disk.
    // The hrefs this dialog renders only ever carry a roadmap item ID
    // or a section slug, both made of letters, digits, `-` and `_`. A hostile
    // ROADMAP.md shipping `ants://expand/' OR 1=1 --` (htmlEscape leaves
    // `'` alone) would otherwise persist arbitrary attacker strings
    // into the user's config. Reject anything outside that charset or
    // implausibly long.
    if (!isValidAnchorTarget(target)) return;

    if (verb == QLatin1String("expand")) {
        m_expandedItems.insert(target);
    } else if (verb == QLatin1String("collapse")) {
        m_expandedItems.remove(target);
    } else if (verb == QLatin1String("expand-section")) {
        m_expandedSections.insert(target);
    } else if (verb == QLatin1String("collapse-section")) {
        m_expandedSections.remove(target);
    } else {
        return;  // unknown verb
    }
    scheduleRebuild();
}

void RoadmapDialog::refreshShippedDatesIfStale() {
    if (m_changelogPath.isEmpty()) return;
    const QFileInfo fi(m_changelogPath);
    const qint64 mtime = fi.lastModified().toMSecsSinceEpoch();
    // ANTS-5088 — the mtime alone decides. An empty result (a CHANGELOG with
    // no dated release yet) is an answer too; keying on it re-parsed the whole
    // file on every rebuild.
    if (mtime == m_shippedDatesMtime) return;
    m_shippedDates = parseShippedDates(m_changelogPath);
    m_shippedDatesMtime = mtime;
    ++m_shippedDateParses;
}

// ANTS-4414 — starts the blame and returns immediately.
//
// This used to BE the blame: parseLastTouchDates() ran `git blame` over the
// whole roadmap synchronously, from rebuild(), on the GUI thread. Measured
// 2026-08-17 on this project it took 3.71 s of a 3.79 s open, and it ran on
// every open rather than once, because mainwindow.cpp constructs the dialog
// with WA_DeleteOnClose — so the mtime guard below was born stale every time
// and never survived a close.
//
// The dates decorate 🚧 cards only (4 of 2,031 items here), so there is nothing
// to wait for: the dialog renders without them and re-renders when they land.
void RoadmapDialog::refreshLastTouchDatesIfStale() {
    if (m_roadmapPath.isEmpty()) return;
    const qint64 mtime = QFileInfo(m_roadmapPath).lastModified()
                             .toMSecsSinceEpoch();
    // m_lastTouchRan and not `!m_lastTouchDates.isEmpty()`: an EMPTY result is
    // a real answer here — a roadmap with no 🚧 bullets, or a directory that is
    // not a git repo — and keying the guard on the hash being non-empty means
    // those two cases never satisfy it, so every render starts another blame.
    // The synchronous version had the same hole and it cost one re-parse; async
    // it would be a process storm during a typing burst.
    if (mtime == m_lastTouchDatesMtime && m_lastTouchRan) return;
    // One in flight at a time. rebuild() runs on every filter toggle and every
    // debounced search keystroke, so without this a typing burst would spawn a
    // blame per keystroke — the ANTS-2012 failure, one layer down.
    // ANTS-5047 — the parse that follows the process counts as in flight too.
    if (m_lastTouchProc || m_lastTouchParsing) return;

    const QFileInfo fi(m_roadmapPath);
    if (!fi.exists()) return;

    auto *git = new QProcess(this);
    m_lastTouchProc = git;
    git->setWorkingDirectory(fi.absolutePath());
    // Claim the mtime up front, not on completion. A blame reads the working
    // tree as it is NOW, so the answer belongs to the file this run saw; a
    // later edit bumps the mtime and the next rebuild() starts a fresh run.
    // The public accessor documents itself as the mtime that last TRIGGERED a
    // refresh, which is what this is.
    m_lastTouchDatesMtime = mtime;
    m_lastTouchRan = false;

    connect(git, &QProcess::finished, this,
            [this, git](int code, QProcess::ExitStatus status) {
        m_lastTouchProc = nullptr;
        git->deleteLater();
        if (status != QProcess::NormalExit || code != 0) {
            // Not a git repo, file not tracked — the same graceful empty the
            // synchronous path returns. No re-render: nothing moved.
            m_lastTouchRan = true;   // answered, even if the answer is "nothing"
            return;
        }
        // ANTS-5047 — the parse walks every blamed line, so it runs on a
        // worker. ANTS-7995 — a global-pool thread, which ~QCoreApplication
        // waits for and deletes; `this` as the context drops the result if
        // the dialog closes first.
        m_lastTouchParsing = true;
        auto promise = std::make_shared<QPromise<QHash<QString, qint64>>>();
        onFutureFinished(promise->future(), this,
                         [this](const QFuture<QHash<QString, qint64>> &parsed) {
            const QHash<QString, qint64> dates = parsed.result();
            m_lastTouchParsing = false;
            m_lastTouchRan = true;   // answered, even if the answer is "nothing"
            if (dates == m_lastTouchDates) return;   // nothing to repaint
            m_lastTouchDates = dates;
            // Re-render through the debounce rather than calling rebuild()
            // directly, so a blame landing mid-typing coalesces with the
            // keystroke rebuild instead of racing it.
            scheduleRebuild();
        });
        promise->start();
        QThreadPool::globalInstance()->start(
            [blameOut = git->readAllStandardOutput(), promise]() {
                promise->addResult(lastTouchFromBlame(blameOut));
                promise->finish();
            });
    });
    connect(git, &QProcess::errorOccurred, this, [this, git](QProcess::ProcessError e) {
        // ANTS-6217 — the recent-commits rule: only a process that never
        // started emits no finished(). A crash still emits it, and a read or
        // write error leaves git running, so those end in finished() above.
        if (e != QProcess::FailedToStart) return;
        m_lastTouchProc = nullptr;
        // Also "answered". git missing from PATH will not fix itself mid-
        // session, so retrying on every render would spawn a doomed process
        // per keystroke. A roadmap edit bumps the mtime and re-arms it.
        m_lastTouchRan = true;
        git->deleteLater();
    });
    HostExec::start(*git, QStringLiteral("git"), lastTouchBlameArgs(fi.fileName()));
}

// ANTS-4412 — the honesty half of the collapse. Sixteen visible checkboxes
// told you what was filtered by being visible; two buttons have to say it.
//
// The status set counts DOWN from all-on (its default is everything checked),
// the kind set counts UP from empty (an empty set means no narrowing, per
// ANTS-1106), so "all" is the right word for opposite states and neither
// summary can be derived from the other's shape.
void RoadmapDialog::updateFilterSummaries() {
    int statusOn = 0, statusTotal = 0;
    for (QCheckBox *cb : statusBoxes()) {
        if (!cb) continue;
        ++statusTotal;
        if (cb->isChecked()) ++statusOn;
    }
    const bool statusAll = statusOn == statusTotal;
    if (m_statusFilterBtn) {
        m_statusFilterBtn->setText(
            statusAll ? tr("Status: all ▾")
                      : tr("Status: %1 of %2 ▾").arg(statusOn).arg(statusTotal));
        m_statusFilterBtn->setToolTip(
            statusAll ? tr("Every status is shown")
                      : tr("%1 of %2 statuses hidden — click to change")
                            .arg(statusTotal - statusOn).arg(statusTotal));
    }

    const int kindOn    = int(m_kindFilter.size());
    const int kindTotal = int(m_kindCheckboxes.size());
    const bool kindAll  = kindOn == 0;   // empty set = no narrowing
    if (m_kindFilterBtn) {
        m_kindFilterBtn->setText(
            kindAll ? tr("Kind: all ▾")
                    : tr("Kind: %1 of %2 ▾").arg(kindOn).arg(kindTotal));
        m_kindFilterBtn->setToolTip(
            kindAll ? tr("Every kind is shown")
                    : tr("Showing only %1 of %2 kinds — click to change")
                          .arg(kindOn).arg(kindTotal));
    }

    // Enabled EXACTLY when this tab differs from its own defaults, or a
    // search is active: reset returns the tab to those defaults and clears
    // the search, so an enabled button always has something to do.
    const bool searching = m_searchBox && !m_searchBox->text().isEmpty();
    const bool atDefaults = statusMaskFromBoxes() == defaultMaskFor(m_activePreset) && kindAll;
    if (m_resetFiltersBtn)
        m_resetFiltersBtn->setEnabled(!atDefaults || searching);
}

void RoadmapDialog::applyPreset(Preset p) {
    // Each tab shows its OWN filters (user request 2026-09-29): switching
    // tabs puts that tab's saved Status and Kind sets on the controls,
    // rather than carrying the previous tab's over. A named tab takes its own
    // sort; Custom keeps whatever order the user was looking at (ANTS-1123
    // indie-review LOW-3).
    m_activePreset = p;
    if (p != Preset::Custom)
        m_sortOrder = sortFor(p);
    showTabFilters(tabFiltersFor(p));

    // Sync the tab bar selection to the preset (silent — no
    // currentChanged loop).
    if (m_tabs) {
        const int idx = tabIndexOf(p);
        if (m_tabs->currentIndex() != idx) {
            m_suppressTabSignal = true;
            m_tabs->setCurrentIndex(idx);
            m_suppressTabSignal = false;
        }
    }
    saveViewState();
    updateFilterSummaries();
    rebuild();
}

void RoadmapDialog::onCheckboxToggled() {
    // ANTS-1123 indie-review LOW-4: applyPreset's setChecked calls flip
    // real state and would re-enter here, so the guard stays.
    if (m_suppressCheckboxSignal) return;
    // A status change belongs to the tab it was made on: that tab keeps it,
    // and the user stays on it.
    m_tabFilters[static_cast<int>(m_activePreset)] = tabFiltersFor(m_activePreset);
    m_tabFilters[static_cast<int>(m_activePreset)].mask = statusMaskFromBoxes();
    saveViewState();
    rebuild();
}

// Switch-on-enum, so -Wswitch-enum flags a Preset added without a name.
QString RoadmapDialog::presetName(Preset p) {
    switch (p) {
        case Preset::Full:      return QStringLiteral("full");
        case Preset::History:   return QStringLiteral("history");
        case Preset::Current:   return QStringLiteral("current");
        case Preset::Next:      return QStringLiteral("next");
        case Preset::FarFuture: return QStringLiteral("far_future");
        case Preset::Custom:    return QStringLiteral("custom");
    }
    return QStringLiteral("full");
}

// A tab's own default statuses. Custom starts showing everything, as Full
// does; filterFor(Custom) stays 0 because Custom has no preset mask.
unsigned RoadmapDialog::defaultMaskFor(Preset p) {
    return p == Preset::Custom ? filterFor(Preset::Full) : filterFor(p);
}

RoadmapDialog::TabFilters RoadmapDialog::tabFiltersFor(Preset p) const {
    const auto it = m_tabFilters.constFind(static_cast<int>(p));
    if (it != m_tabFilters.constEnd())
        return it.value();
    TabFilters f;
    f.mask = defaultMaskFor(p);
    return f;
}

std::array<QCheckBox *, 6> RoadmapDialog::statusBoxes() const {
    static_assert(std::size(kFilterRows) == 6, "one checkbox per filter row");
    std::array<QCheckBox *, 6> boxes{};
    for (size_t i = 0; i < boxes.size(); ++i) boxes[i] = m_statusBoxes[i].data();
    return boxes;
}

unsigned RoadmapDialog::statusMaskFromBoxes() const {
    unsigned mask = 0;
    const auto boxes = statusBoxes();
    for (size_t i = 0; i < boxes.size(); ++i)
        if (boxes[i] && boxes[i]->isChecked()) mask |= kFilterRows[i].bit;
    return mask;
}

void RoadmapDialog::showTabFilters(const TabFilters &f) {
    // Two ways to silence: onCheckboxToggled checks the flag, but the kind
    // boxes' handler has no flag, so they need a QSignalBlocker. The caller
    // refreshes the summaries afterwards.
    m_suppressCheckboxSignal = true;
    const auto boxes = statusBoxes();
    for (size_t i = 0; i < boxes.size(); ++i)
        if (boxes[i]) boxes[i]->setChecked((f.mask & kFilterRows[i].bit) != 0);
    m_suppressCheckboxSignal = false;
    m_kindFilter = f.kinds;
    for (auto it = m_kindCheckboxes.constBegin(); it != m_kindCheckboxes.constEnd(); ++it) {
        QSignalBlocker block(it.value());
        it.value()->setChecked(m_kindFilter.contains(it.key()));
    }
    m_lastHtml.clear();   // the filter changed under the cache
}

// Restore this project's roadmap view: the tab last shown and each tab's
// own Status and Kind filters, saved per project (user request
// 2026-09-29, superseding ANTS-1150's single global set).
RoadmapDialog::Preset RoadmapDialog::restoreViewState() {
    Preset persisted = Preset::Full;
    if (!m_config) return persisted;
    // presetName()'s inverse, derived from it so a new preset needs no
    // edit here. An unknown name reads as Full.
    const auto presetFromName = [](const QString &name) {
        for (int i = 0; i <= static_cast<int>(Preset::Custom); ++i)
            if (presetName(static_cast<Preset>(i)) == name)
                return static_cast<Preset>(i);
        return Preset::Full;
    };
    const auto maskFrom = [](const QJsonObject &status, unsigned fallback) {
        unsigned mask = 0;
        for (const FilterRow &b : kFilterRows)
            if (status.value(QLatin1String(b.key)).toBool((fallback & b.bit) != 0))
                mask |= b.bit;
        return mask;
    };
    const QJsonObject state =
        m_config->roadmapViewState(QFileInfo(m_roadmapPath).canonicalFilePath());
    if (!state.isEmpty()) {
        persisted = presetFromName(state.value(QLatin1String("active")).toString());
        const QJsonObject tabs = state.value(QLatin1String("tabs")).toObject();
        for (auto it = tabs.constBegin(); it != tabs.constEnd(); ++it) {
            const Preset p = presetFromName(it.key());
            if (presetName(p) != it.key()) continue;   // an unknown tab name
            const QJsonObject tab = it.value().toObject();
            TabFilters f;
            // An absent status key reads as the tab's default, so a
            // status added later (as ANTS-4977's dropped was) shows.
            f.mask = maskFrom(tab.value(QLatin1String("status")).toObject(), defaultMaskFor(p));
            for (const auto elems = tab.value(QLatin1String("kinds")).toArray();
                 const auto &k : elems)
                if (m_kindCheckboxes.contains(k.toString())) f.kinds.insert(k.toString());
            m_tabFilters.insert(static_cast<int>(p), f);
        }
        // ANTS-5214 — what is open, and where each tab was scrolled to,
        // belong to the project too.
        for (const auto elems = state.value(QLatin1String("expanded_items")).toArray();
             const auto &v : elems)
            m_expandedItems.insert(v.toString());
        for (const auto elems = state.value(QLatin1String("expanded_sections")).toArray();
             const auto &v : elems)
            m_expandedSections.insert(v.toString());
        m_scrollAnchors = state.value(QLatin1String("scroll")).toObject();
    } else if (!m_config->hasRoadmapViewStates()) {
        // The first project opened after this change inherits the old
        // global settings once, so an upgrade loses nothing: the tab
        // that was showing, with the Kind set it had, and Custom's
        // saved statuses.
        persisted = presetFromName(m_config->roadmapActivePreset());
        const QJsonObject sf = m_config->roadmapStatusFilters();
        if (!sf.isEmpty())
            m_tabFilters[static_cast<int>(Preset::Custom)].mask =
                maskFrom(sf, defaultMaskFor(Preset::Custom));
        const QStringList kinds = m_config->roadmapKindFilters();
        if (!kinds.isEmpty()) {
            TabFilters f = tabFiltersFor(persisted);
            f.kinds = QSet<QString>(kinds.begin(), kinds.end());
            m_tabFilters.insert(static_cast<int>(persisted), f);
        }
        // ANTS-1154 / ANTS-5214 — the open cards and sections and the
        // scroll anchors were global before; the first project inherits
        // them once, like the filters.
        const QStringList exItems = m_config->roadmapExpandedItems();
        m_expandedItems = QSet<QString>(exItems.begin(), exItems.end());
        const QStringList exSecs = m_config->roadmapExpandedSections();
        m_expandedSections = QSet<QString>(exSecs.begin(), exSecs.end());
        m_scrollAnchors = m_config->roadmapScrollAnchors();
    }
    return persisted;
}

void RoadmapDialog::saveViewState() {
    if (!m_config) return;
    QJsonObject tabs;
    for (auto it = m_tabFilters.constBegin(); it != m_tabFilters.constEnd(); ++it) {
        QJsonObject status;
        for (const FilterRow &b : kFilterRows)
            status[QLatin1String(b.key)] = (it.value().mask & b.bit) != 0;
        QStringList kinds(it.value().kinds.begin(), it.value().kinds.end());
        kinds.sort();   // stable on disk, whatever QSet's order
        QJsonObject tab;
        tab[QLatin1String("status")] = status;
        tab[QLatin1String("kinds")]  = QJsonArray::fromStringList(kinds);
        tabs[presetName(static_cast<Preset>(it.key()))] = tab;
    }
    QJsonObject state;
    state[QLatin1String("active")] = presetName(m_activePreset);
    state[QLatin1String("tabs")]   = tabs;
    // ANTS-5214 — sorted so the saved file is stable whatever QSet's order.
    QStringList items(m_expandedItems.begin(), m_expandedItems.end());
    items.sort();
    QStringList sections(m_expandedSections.begin(), m_expandedSections.end());
    sections.sort();
    state[QLatin1String("expanded_items")]    = QJsonArray::fromStringList(items);
    state[QLatin1String("expanded_sections")] = QJsonArray::fromStringList(sections);
    state[QLatin1String("scroll")]            = m_scrollAnchors;
    m_config->setRoadmapViewState(QFileInfo(m_roadmapPath).canonicalFilePath(), state);
}

void RoadmapDialog::scheduleRebuild() {
    // Re-add the watch — QFileSystemWatcher drops watches after atomic
    // editor saves. Same dance as the review-changes / bg-tasks
    // dialogs.
    if (!m_watcher.files().contains(m_roadmapPath))
        m_watcher.addPath(m_roadmapPath);
    if (!m_changelogPath.isEmpty() &&
        !m_watcher.files().contains(m_changelogPath)) {
        m_watcher.addPath(m_changelogPath);
    }
    m_debounce.start();
}

QString RoadmapDialog::archiveDirFor(const QString &roadmapPath) {
    // ANTS-1125 INV-1 / INV-1a / INV-1b: <project root>/docs/roadmap/, the
    // root rotate_minor writes against (ANTS-5159), so an off-root
    // docs/private/ROADMAP.md still finds its archives. The directory must
    // exist, be a directory, and be readable. Empty string in *every* failure
    // mode (missing, regular-file, broken symlink, symlink cycle, unreadable,
    // non-directory).
    const QString root = projectRootFor(roadmapPath);
    if (root.isEmpty()) return QString();   // empty path / broken symlink / cycle
    const QString candidatePath = root + QStringLiteral("/docs/roadmap");
    const QFileInfo candidateInfo(candidatePath);
    if (!candidateInfo.exists()) return QString();
    if (!candidateInfo.isDir()) return QString(); // regular file shadowing
    if (!candidateInfo.isReadable()) return QString();
    QString resolved = candidateInfo.canonicalFilePath();
    if (resolved.isEmpty()) return QString();    // archive dir is itself a cycle
    return resolved;
}

QString RoadmapDialog::loadMarkdown(const QString &roadmapPath,
                                    bool includeArchive,
                                    QString *liveError) {
    // ANTS-1012 indie-review-2026-04-27 + ANTS-1125 INV-5: per-file
    // 8 MiB cap on each archive read (the live file takes the 64 MiB
    // cap below, ANTS-5088). Defends against /dev/zero symlinks and accidental binary
    // content. Real archives top out under 1 MiB.
    constexpr qint64 kPerFileCap = 8 * 1024 * 1024;
    // ANTS-1125 INV-5a: total assembled-buffer cap of 64 MiB. After
    // concatenation, if the assembled buffer would exceed this, the
    // loader stops adding archives and emits a truncation sentinel.
    constexpr qint64 kAssembledCap = 64 * 1024 * 1024;

    // ANTS-5088 — the live roadmap takes the assembled cap, not the per-file
    // one: a live ROADMAP.md past 8 MiB lost every later section silently,
    // and this project's own file is several MiB and growing.
    // A live file past that cap, or one that will not open, is reported
    // rather than rendered cut short or blank.
    QString markdown;
    QFile f(roadmapPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (liveError)
            *liveError = QStringLiteral("%1: %2").arg(roadmapPath, f.errorString());
        return markdown;
    }
    if (f.size() > kAssembledCap) {
        if (liveError)
            *liveError = QStringLiteral("%1 is larger than the %2 MiB the "
                                        "roadmap viewer reads.")
                             .arg(roadmapPath)
                             .arg(kAssembledCap / (qint64{1024} * 1024));
        return markdown;
    }
    markdown = QString::fromUtf8(f.read(kAssembledCap));
    if (!includeArchive) return markdown;

    const QString dir = archiveDirFor(roadmapPath);
    if (dir.isEmpty()) return markdown;

    // INV-4a: filter entries through the store's own archive-name rule,
    // RoadmapMigrate::parseArchiveName (<MAJOR>.<MINOR>.md, P<N>[.<sub>].md,
    // unversioned.md), so the window and the migration agree on what is an
    // archive. Non-conforming entries (latest.md, 0.7.0.md, 00.7.md, *.bak,
    // hidden, non-.md) are skipped silently.
    // INV-4 / INV-11: version archives first, then phase, then unversioned;
    // within a class, numeric descending sort by the parsed
    // (major, minor) tuple — lexical sort breaks at minor 10
    // (0.10 < 0.9 lexically).
    QDir d(dir);
    const QStringList rawEntries =
        d.entryList(QDir::Files | QDir::Readable, QDir::NoSort);
    // ANTS-4073: phase archives are a strictly older class, so every version
    // archive sorts before every phase archive; ANTS-6737: unversioned last.
    struct Entry { RoadmapMigrate::ArchiveName key; QString name; };
    QVector<Entry> entries;
    entries.reserve(rawEntries.size());
    for (const QString &name : rawEntries) {
        if (const auto parsed = RoadmapMigrate::parseArchiveName(name))
            entries.push_back({*parsed, name});
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry &a, const Entry &b) {
        if (a.key.rank != b.key.rank) return a.key.rank > b.key.rank;
        if (a.key.major != b.key.major) return a.key.major > b.key.major;
        return a.key.minor > b.key.minor;
    });

    for (const Entry &e : entries) {
        // INV-5a: stop adding archives once the assembled buffer
        // would exceed the total cap. Emit a single sentinel marking
        // the truncation point and break out of the loop.
        if (markdown.size() >= kAssembledCap) {
            markdown += QStringLiteral(
                "\n\n---\n\n<!-- archive: truncated past 64 MiB cap -->\n\n");
            break;
        }
        QFile af(d.filePath(e.name));
        if (!af.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
        // INV-4: thematic-break + HTML-comment sentinel separator
        // before each archive's content. Markdown's `---` thematic
        // break terminates any open list/heading context the prior
        // file's truncated tail might have left dangling.
        markdown += QStringLiteral("\n\n---\n\n<!-- archive: ");
        markdown += e.name;
        markdown += QStringLiteral(" -->\n\n");
        markdown += QString::fromUtf8(af.read(kPerFileCap));
    }
    return markdown;
}

bool RoadmapDialog::shouldLoadHistory(Preset activePreset,
                                      const QString &searchText) {
    // ANTS-1125 INV-6: trigger on Preset::History the *enumerator*
    // (not a tab-index literal — the array order at construction may
    // change), OR a non-empty trimmed search predicate.
    if (activePreset == Preset::History) return true;
    if (!searchText.trimmed().isEmpty()) return true;
    return false;
}

bool RoadmapDialog::wantsHistoryLoad() const {
    return shouldLoadHistory(
        m_activePreset,
        m_searchBox ? m_searchBox->text() : QString());
}

QString RoadmapDialog::sourceStamp(bool includeArchive) const {
    // Path, mtime and size of each input; "-" for one that is absent, so a
    // file appearing or vanishing moves the stamp too.
    QString s = includeArchive ? QStringLiteral("archive\n")
                               : QStringLiteral("live\n");
    const auto add = [&s](const QFileInfo &fi) {
        s += fi.filePath() + QLatin1Char(':');
        s += fi.exists()
                 ? QString::number(fi.lastModified().toMSecsSinceEpoch())
                       + QLatin1Char(':') + QString::number(fi.size())
                 : QStringLiteral("-");
        s += QLatin1Char('\n');
    };
    add(QFileInfo(m_roadmapPath));
    if (includeArchive) {
        const QString dir = archiveDirFor(m_roadmapPath);
        if (!dir.isEmpty()) {
            const auto archives = QDir(dir).entryInfoList(
                {QStringLiteral("*.md")}, QDir::Files, QDir::Name);
            for (const QFileInfo &fi : archives) add(fi);
        }
    }
    // The id format comes from here (ProjectSettings::idFormatFor).
    const QString root = storeProjectRoot();
    if (!root.isEmpty())
        add(QFileInfo(root + QStringLiteral("/.ants/project.json")));
    // A store write lands in the WAL first, and a checkpoint moves the
    // database file itself; either one moves the stamp.
    const QString store = RoadmapStore::defaultPath();
    add(QFileInfo(store));
    add(QFileInfo(store + QStringLiteral("-wal")));
    return s;
}

// ANTS-3762 — set the card table's column widths after setHtml, because
// Qt's rich-text engine honours neither `table-layout:fixed` nor a CSS
// `width` on a `td` (measured 2026-08-15); width CONSTRAINTS on the parsed
// QTextTable are honoured. Doing it here also keeps ANTS-1238 INV-6
// (non-<style> HTML byte-identical across density tiers) safe by
// construction: the per-tier widths never reach the HTML.
void RoadmapDialog::applyCardColumnGrid(QTextDocument *doc, Density density) {
    if (!doc) return;

    const DensityTier &t = kDensityTable[densityToIndex(density)];

    // ANTS-5793 — every column's width comes from the document's width, so
    // filtering the view moves no column (unless a word is wider than its
    // column; see the widest-word hold below). Until then each
    // column but the summary sized to its widest one-line content, and one
    // long status legend ("In progress (active commit work …)") pushed the
    // titles from x=290 to x=930. Now each column is a share of the width
    // with a minimum, and the state, kind and date text wraps inside it. The
    // counts and the #id are fixed: their content has a known size.
    //
    // The view is one table, so Qt gives every row the same columns (ANTS-
    // 5604). The summary column is the only auto-sized one and takes what is
    // left. Measured 2026-10-01: a PERCENTAGE summary column loses to the
    // other columns' minimum widths and the spare width is shared out evenly.
    const qreal width = qMax<qreal>(doc->textWidth(), 0);
    const auto share = [width](qreal fraction, int minPx) {
        return QTextLength(QTextLength::FixedLength,
                           std::floor(qMax(width * fraction, qreal(minPx))));
    };
    QVector<QTextLength> cols(kGridColumns);
    cols[0] = share(0.12, t.metaPx * 9);
    for (int col = kColFirstCount; col < kColLabel; ++col)
        cols[col] = QTextLength(QTextLength::FixedLength, t.metaPx * 3);
    cols[kColLabel] = share(0.06, t.metaPx * 5);
    cols[kColSummary] = QTextLength(QTextLength::VariableLength, 0);
    cols[kColDateKind] = share(0.06, t.metaPx * 6);
    cols[kColDate] = share(0.08, t.metaPx * 8);
    cols[kGridColumns - 1] = QTextLength(QTextLength::FixedLength, t.colMetaPx);

    // ANTS-5610 — a wrapping column is held at its widest word: Qt holds a
    // wrapping cell to its column's fixed width and breaks a longer word
    // anywhere ("shipped" went one letter per line at zero). So a column
    // whose width is narrower than its widest word grows to it. That width
    // includes the cell's side padding, and the state column's 3 px accent.
    constexpr qreal kSummaryFloor = 0.4;
    const int cellPaddingX = 2 * t.cardPaddingX;
    const auto widestWord = [](QTextTable *table, int col,
                               const QRegularExpression &breaks) {
        qreal widest = 0;
        for (int row = 0; row < table->rows(); ++row) {
            const QTextTableCell cell = table->cellAt(row, col);
            if (!cell.isValid() || cell.column() != col) continue;
            const int end = cell.lastCursorPosition().position();
            for (QTextBlock b = cell.firstCursorPosition().block();
                 b.isValid() && b.position() <= end; b = b.next()) {
                for (auto f = b.begin(); !f.atEnd(); ++f) {
                    const QTextFragment frag = f.fragment();
                    const QFontMetricsF fm(frag.charFormat().font().resolve(
                        table->document()->defaultFont()));
                    for (const QString &word : frag.text().split(breaks))
                        widest = qMax(widest, fm.horizontalAdvance(word));
                }
            }
        }
        return std::ceil(widest);
    };
    // A date such as "2026-05-10" cannot break at its hyphens, so these
    // columns are measured between spaces only. The state column holds no
    // date, and a legend such as "direct-to-main," wraps after its hyphens:
    // measured whole, it moved the columns on Liberation fonts (2026-10-30).
    static const QRegularExpression spaces(QStringLiteral(" "));
    static const QRegularExpression breakAfter(QStringLiteral("(?<=-)| "));
    const auto holdWords = [&](QTextTable *table) {
        QVector<QTextLength> widths = cols;
        for (const int col : {0, kColLabel, kColDateKind, kColDate}) {
            const qreal need = widestWord(table, col, col == 0 ? breakAfter : spaces)
                               + cellPaddingX + (col == 0 ? 3 : 0);
            if (widths[col].rawValue() < need)
                widths[col] = QTextLength(QTextLength::FixedLength, need);
        }
        return widths;
    };
    const auto summaryWidth = [doc](QTextTable *table) {
        const auto x = [&](int col) {
            const QTextBlock b = table->cellAt(0, col).firstCursorPosition().block();
            return doc->documentLayout()->blockBoundingRect(b).x();
        };
        return x(kColDateKind) - x(kColSummary);
    };

    // The other columns can still leave the summary narrower than its widest
    // word, and Qt then breaks the word anywhere: Mageia's fonts did, at the
    // first-run width (2026-10-12). So hold the summary at its widest word,
    // where a line may end at a space or after a hyphen, plus the cell
    // padding. Capped at the floor: a longer word breaks, as it must.
    const auto holdSummaryWords = [&](QTextTable *table, qreal cap) {
        const qreal need = qMin(
            widestWord(table, kColSummary, breakAfter) + cellPaddingX, cap);
        if (summaryWidth(table) >= need) return;
        QTextTableFormat fmt = table->format();
        QVector<QTextLength> widths = fmt.columnWidthConstraints();
        widths[kColSummary] = QTextLength(QTextLength::FixedLength, need);
        fmt.setColumnWidthConstraints(widths);
        table->setFormat(fmt);
    };

    std::function<void(QTextFrame *)> walk = [&](QTextFrame *frame) {
        for (auto it = frame->begin(); !it.atEnd(); ++it) {
            QTextFrame *child = it.currentFrame();
            if (!child) continue;
            if (auto *table = qobject_cast<QTextTable *>(child)) {
                if (table->columns() == kGridColumns) {
                    QTextTableFormat fmt = table->format();
                    // The stylesheet's `width:100%` does not reach the parsed
                    // table, so it would shrink to its content (measured
                    // 2026-10-01: 955 px of 1300) and the summary column's
                    // percentage would have no spare width to take.
                    fmt.setWidth(QTextLength(QTextLength::PercentageLength, 100));
                    fmt.setColumnWidthConstraints(holdWords(table));
                    if (fmt != table->format()) table->setFormat(fmt);
                    if (width > 0)
                        holdSummaryWords(table, width * kSummaryFloor);
                }
            }
            walk(child);
        }
    };
    walk(doc->rootFrame());
}

void RoadmapDialog::rebuild() {
    if (!m_viewer) return;

    // A refusal is shown, never served from whatever markdown is at hand
    // (ANTS-3793 INV-1). The notice is the dialog's error-presentation path.
    const auto showSourceNotice = [this](const QString &why) {
        m_viewer->setHtml(QStringLiteral(
            "<div style=\"padding:16px;font-family:sans-serif\">"
            "<b>Could not read this roadmap.</b><br><br>%1</div>")
                              .arg(htmlEscape(why)));
        m_lastHtml.clear();   // the next good render repaints
    };

    QString refusal;
    SourceCache *src = tabSource(&refusal);
    if (!src) {
        showSourceNotice(refusal);
        return;
    }
    const QString &markdown = src->markdown;
    // ANTS-5368 — say which backend this read came from. On a migrated
    // project ROADMAP.md is only the store's rendered copy, and a title
    // naming the file suggested it was the source (user request).
    setWindowTitle(src->fromStore
        ? tr("Roadmap — from the roadmap store")
        : tr("Roadmap — from %1").arg(QFileInfo(m_roadmapPath).fileName()));
    // ANTS-7316 — built once per read and sort order: a filter toggle or a
    // search keystroke changes neither. Held here, so the render keeps it
    // whatever happens to the cache meanwhile.
    if (!src->prep || src->prepOrder != m_sortOrder) {
        src->prep = std::make_shared<const SourcePrep>(
            prepareSource(markdown, m_sortOrder));
        src->prepOrder = m_sortOrder;
        ++m_sourcePreps;
    }
    const std::shared_ptr<const SourcePrep> prep = src->prep;

    const unsigned filter = statusMaskFromBoxes();

    const QStringList signals_ = collectCurrentWorkSignals();
    // ANTS-7341 — per read and signal set, as prep is per read and order. A
    // copy, held for the render as prep is.
    if (!src->current || src->currentSignals != signals_) {
        src->current = currentFlags(src->bullets, signals_);
        src->currentSignals = signals_;
        ++m_currentFlagBuilds;
    }
    const QVector<bool> current = *src->current;
    const QString predicate = m_searchBox ? m_searchBox->text() : QString();
    // ANTS-1154: refresh the shipped-date cache if CHANGELOG.md has
    // changed since the last render. Cheap stat-only check.
    refreshShippedDatesIfStale();
    refreshLastTouchDatesIfStale();  // ANTS-1237
    CardRenderOptions opts;
    opts.activePreset = m_activePreset;
    opts.expandedItems = m_expandedItems;
    opts.expandedSections = m_expandedSections;
    opts.shippedDates = m_shippedDates;
    opts.lastTouchDates = m_lastTouchDates;
    opts.density = m_density;  // ANTS-1238
    opts.bullets = src->bullets;
    opts.legendFromStore = src->fromStore;
    opts.legend = src->legend;
    opts.prep = prep.get();
    opts.current = &current;
    const QString html = renderCardsHtml(markdown, filter, signals_, m_themeName,
                                         m_sortOrder, predicate, m_kindFilter,
                                         opts);

    if (m_lastHtml == html) return;  // skip identical re-render

    auto *vbar = m_viewer->verticalScrollBar();
    const int saved = vbar ? vbar->value() : 0;
    const int oldMax = vbar ? vbar->maximum() : 0;
    const bool wasAtBottom = vbar && (oldMax - saved <= 4);

    m_viewer->setHtml(html);
    // ANTS-3762 — must follow setHtml: it constrains the PARSED tables.
    applyCardColumnGrid(m_viewer->document(), m_density);
    m_lastHtml = html;

    if (vbar) {
        if (wasAtBottom) vbar->setValue(vbar->maximum());
        else vbar->setValue(qMin(saved, vbar->maximum()));
    }

    // Refresh the TOC sidebar from the same markdown so the
    // anchor indices line up with what renderCardsHtml just emitted.
    // When the active sort reorders sections, the TOC must walk the
    // post-reorder markdown so anchor indices match.
    // ANTS-4415 — skip the whole walk while the pane is hidden. This runs on
    // every render, not just on open: a filter toggle and each debounced search
    // keystroke both land here, and populating a widget nobody can see is work
    // with no observer. The toggle's own handler re-renders when it comes back.
    // ANTS-7316 — and refill it only when the source or the sort order moved:
    // a filter toggle or a search keystroke changes no heading.
    const QString tocKey = src->stamp + QString::number(int(m_sortOrder));
    if (m_toc && m_tocVisible && tocKey != m_tocFilledFrom) {
        const QString prevAnchor =
            m_toc->currentItem()
                ? m_toc->currentItem()->data(Qt::UserRole).toString()
                : QString();
        m_toc->clear();
        ++m_tocFills;
        m_tocFilledFrom = tocKey;
        for (const TocEntry &e : prep->toc) {
            // Indent by level — flat QListWidget shows hierarchy via
            // leading spaces (two per level above 1).
            QString prefix;
            for (int i = 1; i < e.level; ++i) prefix.append(QStringLiteral("  "));
            auto *item = new QListWidgetItem(prefix + e.text, m_toc);
            item->setData(Qt::UserRole, e.anchor);
            QFont itemFont = item->font();
            itemFont.setBold(e.level == 1);
            item->setFont(itemFont);
            if (e.anchor == prevAnchor) m_toc->setCurrentItem(item);
        }
    }
}
