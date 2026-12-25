#pragma once

// Status-bar Roadmap viewer.
// User request 2026-04-27 (initial); ANTS-1100 redesign 2026-04-30.
// See `tests/features/roadmap_viewer/spec.md` (original) +
// `tests/features/roadmap_viewer_tabs/spec.md` (ANTS-1100).
//
// Surface: a status-bar button labelled "Roadmap" appears whenever the
// active terminal tab's working directory contains a ROADMAP.md
// (case-insensitive). Clicking opens this dialog. The header has, in
// vertical order: a faceted tab strip (Full / History / Current /
// Next / Far Future / Custom — each a (filter, sort) preset), a
// debounced search box (substring + `id:NNNN` shorthand), then the
// Contents toggle, a Status button and a Kind button (each opens a menu of
// checkable categories: ✅ Done / 📋 Planned / 🚧 In progress /
// 💭 Considered / 🚫 Dropped / Currently being tackled), and a Reset filters
// button (ANTS-4412). The body splits a TOC
// sidebar from the rendered viewer. Current-work bullets get a
// border-left highlight derived from the local CHANGELOG.md
// [Unreleased] block + recent git commit subjects.
//
// Live updates: a QFileSystemWatcher on the canonical roadmap path and
// the local CHANGELOG.md re-render the body on change events. Update
// path mirrors the 0.7.37 / 0.7.38 scroll-preservation pattern shared
// with ReviewChangesDialog and ClaudeBgTasksDialog (capture vbar
// before setHtml, restore with qMin clamp; was-at-bottom pin).
//
// Geometry: persists the user's resize SIZE only (dialogs.md D3) via
// DialogChrome's "RoadmapDialog" sizeKey; the dialog re-centers over
// the parent on every open (D4) rather than restoring a window
// position. Default 1200x800 on first open, minimum 720x480.
// (ANTS-2012 migrated this off the legacy saveGeometry blob.)
//
// Renderer: the dialog's rebuild() chain uses `renderCardsHtml` (the
// v2 card renderer) to compose signal-set discovery + parsing + HTML
// emission into the QTextBrowser. It is a static pure helper, so tests
// drive it without a widget tree. (The v1 `renderHtml` it replaced was
// deleted under ANTS-1263; the `roadmap-query` IPC verb uses
// parseBullets + RoadmapIndex, not a renderer.)

#include "roadmapparse.h"

#include <QJsonObject>   // ANTS-3764 — BulletRecord + the reader
#include <QDialog>
#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QHash>
#include <QPair>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <array>
#include <memory>
#include <optional>

// ANTS-3793 § 4 — the read seam by forward declaration, not #include:
// roadmapstore.h pulls <QSqlDatabase>, ants_dialogs_lib links the store
// PRIVATE, and this header is included by widgets that have no Sql include path.
class QTextDocument;
class RoadmapStore;
// ANTS-3863 — RoadmapText joins them, and by declaration for the same reason:
// roadmapBullets() takes it by reference, so no definition is needed here.
namespace RoadmapSource { enum class ReadError; class RoadmapText; }

class Config;
class QCheckBox;
class QComboBox;
class QVBoxLayout;
class QLineEdit;
class QListWidget;
class QTabBar;
class QTextBrowser;
class RoadmapShortcutsDialog;

// ANTS-1236 — accessor for the file-scope `kRoadmapShortcuts[]` table
// living in `roadmapdialog.cpp`. Returns one (keys, action) pair per
// row in declaration order. The action column is resolved through
// `RoadmapDialog::tr()` so a future translation pass works; the keys
// column is pass-through (key glyphs are layout-invariant). See spec
// `docs/specs/ANTS-1236-roadmapdialog-v2-keyboard-shortcut.md` § 3.c.
QVector<QPair<QString, QString>> roadmapShortcutRows();

// ANTS-1237 — render an age in seconds as a "today" / "yesterday" /
// "Nd ago" / "Nw ago" / "Nmo ago" / "Ny ago" string. Lives at file
// scope in `roadmapdialog.cpp` (outside the anonymous namespace) so
// the feature test can link against it. See spec § 2.f.5.
QString humanAge(qint64 ageSeconds);

class RoadmapDialog : public QDialog {
    Q_OBJECT

public:
    // ANTS-1276 — anchor-target validator (exposed static so the
    // feature test can exercise it without a dialog instance). The
    // expanded-state sets persisted to Config only ever hold a roadmap
    // item ID or a section slug; reject anything but letters, digits, - and _
    // or implausibly long so a hostile ROADMAP.md anchor can't inject
    // arbitrary strings into the user's config.
    static bool isValidAnchorTarget(const QString &target);

    // ANTS-5604 — a section heading's date moves out of its title into the
    // card grid's own two columns. `splitHeadingDate` takes the first date
    // (or date range) out of `heading` and names its kind where the heading
    // gives one: "Foo (target: 2026-05-21)" → {"Foo", "target",
    // "2026-05-21"}; "Foo — shipped 2026-05-10 → 2026-05-11" → {"Foo",
    // "shipped", "2026-05-10 → 2026-05-11"}; "Foo — 2026-08-18 triage" →
    // {"Foo — triage", "", "2026-08-18"}. A heading with no date comes back
    // unchanged with empty kind and date.
    // `label` is a leading version or single word before " — " ("0.7.0 —
    // he can see who is reading" → label "0.7.0", title "he can see who
    // is reading"), else empty; it is split after the date comes out.
    struct HeadingDate {
        QString label;
        QString title;
        QString kind;
        QString date;
    };
    static HeadingDate splitHeadingDate(const QString &heading);

    // Filter mask. Each bit is a *peer* category checkbox in the
    // dialog header. A bullet renders iff at least one of its
    // category memberships is enabled (inclusive OR). Plain
    // narration bullets (no status emoji, no current-work match)
    // always render — they carry document context, not status.
    //
    // ShowCurrent is an additive category: a bullet's "currently
    // being tackled" membership is derived from CHANGELOG.md
    // [Unreleased] + recent commit subjects. Checked alone (with
    // everything else off), the dialog shows just in-flight items.
    // Highlighting on matched bullets is independent of the
    // filter — see renderCardsHtml.
    enum Filter : unsigned {
        ShowDone        = 1u << 0,  // ✅
        ShowPlanned     = 1u << 1,  // 📋
        ShowInProgress  = 1u << 2,  // 🚧
        ShowConsidered  = 1u << 3,  // 💭
        ShowCurrent     = 1u << 4,  // CHANGELOG/commits-derived
        ShowDropped     = 1u << 5,  // 🚫 ANTS-4977
    };

    // ANTS-1100: Faceted preset tabs above the existing checkbox row.
    // Each preset is a (filter, sort) tuple. `Custom` is the implicit
    // tab the dialog switches to when the user diverges from any
    // named preset via the checkbox row.
    enum class Preset {
        Full,        // every Show* bit; document order
        History,     // ShowDone | ShowDropped; descending chronological
        Current,     // ShowInProgress | ShowCurrent; document order
        Next,        // ShowPlanned only; document order
        FarFuture,   // ShowConsidered only; document order
        Custom,      // user-tuned via checkboxes — no preset match
    };

    enum class SortOrder {
        Document,                 // top-to-bottom as authored
        DescendingChronological,  // top-level `## ` sections reversed
    };

    // ANTS-1238: card-density tier. Selects the per-CSS-class px
    // values + vertical-padding scale that `renderCardsHtml` emits.
    // Cozy is the default (INV-1). Spec:
    // docs/specs/ANTS-1238-roadmapdialog-v2-density-toggle-compact.md § 2.f.
    enum class Density {
        // Per-tier px live in kDensityTable (roadmapdialog.cpp);
        // ANTS-2211 floored the Compact/Cozy meta+label rows at 11/12px
        // (was a 9px floor). Values below are body/h1 landmarks only.
        Compact,      // -2px tier; body 11 / h1 14; meta+label floor 11px
        Cozy,         // current default; body 13 / h1 16; meta+label 12px
        Comfortable,  // +2px tier; body 15 / h1 18; label held at 12px
    };

    // Pure helpers — preset → filter mask and preset → sort. Custom's mask is
    // 0 (no preset mask); defaultMaskFor() gives a tab's default statuses.
    static unsigned filterFor(Preset p);
    static SortOrder sortFor(Preset p);

    // `roadmapPath` is the canonical absolute path to the file. The
    // owning project root for CHANGELOG / git lookups is the directory
    // containing `roadmapPath`. `cfg` (optional) is consulted for the
    // dialog's persisted UI state (expanded items/sections, table
    // sections, filters); the persisted SIZE is handled by
    // DialogChrome via the "RoadmapDialog" sizeKey (ANTS-2012).
    RoadmapDialog(const QString &roadmapPath,
                  const QString &themeName,
                  QWidget *parent = nullptr,
                  Config *cfg = nullptr);
    ~RoadmapDialog() override;
    // ANTS-6541 — Esc and the title-bar × close through here, not closeEvent.
    void done(int result) override;

    // ANTS-7882 — show the one item `id`, opened: the Full tab, every status
    // and kind on, searched by its number. Archived items are included.
    void showItem(const QString &id);
    // Whether the roadmap or its archives have an item `id`. Reads the files,
    // so call it on a worker.
    static bool hasItem(const QString &roadmapPath, const QString &id);

    // ANTS-7316 — what the renderer and the contents pane derive from the
    // source text and the sort order alone, never from a filter or the search
    // box: the line split and its masks, the walk-order slugs, the section
    // index and the contents entries. Defined in the .cpp.
    struct SourcePrep;

    // ANTS-1154 v2 card-renderer state, packed into one struct so the
    // new `renderCardsHtml` signature stays manageable. Default-
    // constructed values produce a "first open, no persisted state"
    // render — all sections collapsed, no expanded cards, no table
    // sections, no shipped-date cache. Declared as a forward-friendly
    // nested type without default member initializers (clang's nested-
    // class rules forbid initializing `Preset activePreset = Preset::Full`
    // inline before the enclosing class definition closes — set the
    // value at construction or via explicit assignment instead).
    struct CardRenderOptions {
        Preset activePreset;
        QSet<QString> expandedItems;
        QSet<QString> expandedSections;
        // ANTS-NNNN → shipped date (parsed from CHANGELOG ## [X.Y.Z] —
        // YYYY-MM-DD blocks). Populated by the dialog before render;
        // renderCardsHtml just looks up.
        QHash<QString, QString> shippedDates;
        // ANTS-1237 — ANTS-NNNN → Unix author-time of the most
        // recent touch to that bullet's block in ROADMAP.md, per
        // `git blame`. Populated by the dialog before render;
        // renderCardsHtml renders the human-readable string on
        // 🚧 cards only.
        QHash<QString, qint64> lastTouchDates;

        // ANTS-1238 — selects the per-CSS-class px values
        // emitted by renderCardsHtml. Default-constructed
        // CardRenderOptions{} renders Cozy (INV-1).
        Density density;

        // ANTS-3793 § 2.1 — the records, already resolved by the dialog's
        // owner wrapper (the store when this project is migrated, the markdown
        // when it is not). ABSENT means "parse `markdownText` yourself", which
        // is what every test driving this static helper directly does and what
        // keeps them all unchanged. Same pattern as shippedDates above: the
        // dialog computes, the renderer looks up.
        // (spelled through RoadmapParse:: — the BulletRecord alias below is
        // declared after this nested struct.)
        std::optional<QVector<RoadmapParse::BulletRecord>> bullets;

        // ANTS-3793 § 2.3 — the migrated project's OWN legend, status emoji →
        // label, parsed from ProjectRow::legendText. Consulted only when
        // `legendFromStore` is set, and then it is the whole vocabulary: a
        // status the stored legend does not name renders no label, per that
        // section's second row. On every other path the dialog's compile-time
        // kFilterRows table is used, unchanged — which is the third row, and
        // the one a careless implementation of the first two deletes.
        QHash<QString, QString> legend;
        bool legendFromStore;

        // ANTS-7316 — the dialog's SourcePrep for `markdownText` and this sort
        // order, so a filter or search render does not walk the text again.
        // Null means "derive it yourself", as every direct caller does. One
        // built from other text or another order renders wrong HTML, and
        // nothing checks for it.
        const SourcePrep *prep;

        // ANTS-7341 — currentFlags() over these same `bullets` and the signals
        // the render is given, so a render looks each match up instead of
        // working it out. Null, or a size other than the records', means
        // "work it out"; flags from other records render wrong tints.
        const QVector<bool> *current = nullptr;

        CardRenderOptions() : activePreset(Preset::Full),
                              density(Density::Cozy),
                              legendFromStore(false),
                              prep(nullptr) {}
    };

    // ANTS-1154 — new card-style renderer. Walks `markdownText` and
    // emits an HTML document where each top-level status-emoji bullet
    // becomes a `<tr class="rm-card" id="rm-ANTS-NNNN">` row of the
    // view's one `table.rm-cards`, with state icon, kind chip,
    // layman/headline summary, date, and meta cell (ID + toggle).
    // ANTS-5604 — section headings (`##`/`###`) are rows of the same
    // table: a collapse chevron, one count per status, the title, and
    // the title's date split into its kind and itself. Click-to-toggle
    // anchors use the `ants://expand/` / `ants://collapse/` /
    // `ants://expand-section/` / `ants://collapse-section/` URL
    // schemes, handled by the dialog's anchorClicked slot.
    //
    // Tab-relevance: on every preset except `Full`, prose narration
    // bullets (no status emoji) and section-intro paragraphs are
    // dropped (INV-11); section headers with zero visible bullets
    // under the active filter are suppressed (INV-12).
    //
    // `currentWorkSignals` is a set of substrings; a bullet whose first 80
    // characters (post-emoji-strip, normalised) contain one is current
    // work. `sortOrder` DescendingChronological reverses the top-level
    // sections. `searchPredicate` is a case-insensitive substring
    // filter over each bullet's id, headline, layman and body; the
    // `id:NNNN` shorthand keeps the bullet whose body holds `[…-NNNN]`.
    // `kindFilter` (ANTS-1106): empty keeps every Kind; non-empty keeps
    // only bullets whose `Kind:` is in it, dropping bullets with none.
    // Each heading is preceded by `<a name="roadmap-toc-N"></a>`, N being
    // its entry in extractToc() of the SORT-ORDERED text — under
    // DescendingChronological that is reverseTopLevelSections(markdownText)
    // — so the TOC sidebar can `scrollToAnchor` to it (ANTS-5597).
    static QString renderCardsHtml(const QString &markdownText,
                                   unsigned filter,
                                   const QStringList &currentWorkSignals,
                                   const QString &themeName,
                                   SortOrder sortOrder = SortOrder::Document,
                                   const QString &searchPredicate = QString(),
                                   const QSet<QString> &kindFilter = {},
                                   const CardRenderOptions &opts = {});

    // ANTS-3762 — pin every card table's columns to ONE grid, so the state,
    // kind and id columns sit at the same x in every section.
    //
    // Must run AFTER the HTML is parsed into `doc`, and it cannot be done in
    // the stylesheet at all: measured 2026-08-15, Qt's rich-text engine
    // honours neither `table-layout:fixed` nor a CSS `width` on a `td` — two
    // tables given identical CSS widths still auto-sized from their own
    // content. Column width CONSTRAINTS on the parsed QTextTable are honoured.
    //
    // Static and public so the conformance test drives the same code the
    // dialog runs, rather than a copy of its logic. Keeping the per-tier
    // widths out of the HTML also preserves ANTS-1238 INV-6 (non-<style> HTML
    // byte-identical across density tiers) by construction.
    static void applyCardColumnGrid(QTextDocument *doc, Density density);

    // ANTS-1154 — build the `shippedDates` map from a CHANGELOG.md
    // file by walking `^## [X.Y.Z] — YYYY-MM-DD` headings and
    // attributing every `[ANTS-NNNN]` token in the section body to
    // that date. Returns empty map on read failure (graceful — cards
    // just don't show a date row). Cache-keyed by file mtime is the
    // caller's responsibility.
    static QHash<QString, QString>
    parseShippedDates(const QString &changelogPath);

    // ANTS-1237 — return ANTS-NNNN → MAX(author-time) over the
    // bullet's block (the `- 🚧 [ANTS-NNNN]` line + every
    // continuation line until next-bullet/EOF, or a blank line not
    // followed by an indented one — ANTS-5607). Spawns
    // `git blame --porcelain` (ANTS-5047) once in roadmapPath's dir;
    // returns an empty hash on any failure (not a git repo, file
    // not tracked, git not on PATH, file does not exist, empty
    // blame output). See spec `docs/specs/ANTS-1237-roadmapdialog-updated-n-days-ago.md` § 3.b.2.
    static QHash<QString, qint64>
    parseLastTouchDates(const QString &roadmapPath);

    // ANTS-4414 — the two halves parseLastTouchDates() was split into, so the
    // synchronous form above and the dialog's asynchronous path share one
    // argument list and one parser rather than drifting apart.
    static QStringList lastTouchBlameArgs(const QString &fileName);
    // ANTS-5047 — a pure function of blame's output: line text comes from
    // its content lines, so no file is read.
    static QHash<QString, qint64>
    lastTouchFromBlame(const QByteArray &blameOut);

    // ANTS-1237 — refresh m_lastTouchDates from m_roadmapPath when
    // its mtime has changed since the last call. Public (diverges
    // from `refreshShippedDatesIfStale` which is private) so the
    // feature test can drive it directly. Idempotent and cheap
    // when mtime is unchanged. See spec § 3.a.3.
    //
    // ANTS-4414 — starts the blame and returns. The hash is populated when the
    // process finishes and the dialog re-renders itself.
    // A test wanting the value synchronously should call parseLastTouchDates().
    void refreshLastTouchDatesIfStale();

    // ANTS-1237 INV-5 test hook — returns the file mtime
    // (ms-resolution) that last triggered a blame refresh.
    // -1 before the first refresh.
    qint64 lastTouchDatesMtime() const noexcept {
        return m_lastTouchDatesMtime;
    }

    // ANTS-4414 test hooks. The async move made "has the answer arrived yet?"
    // the whole question, and none of it was observable: the hash had no
    // accessor and the in-flight process none either, so a test could not tell
    // a non-blocking refresh from a blocking one. Siblings of the mtime hook
    // above, which ANTS-1237 added for the same reason.
    const QHash<QString, qint64> &lastTouchDates() const noexcept {
        return m_lastTouchDates;
    }
    bool lastTouchBlameInFlight() const noexcept {
        return !m_lastTouchProc.isNull() || m_lastTouchParsing;   // ANTS-5047
    }
    // Re-arms the guard so a test can observe a dispatch it owns, rather than
    // racing the one the constructor's first rebuild() already started.
    void resetLastTouchForTest() {
        m_lastTouchDates.clear();
        m_lastTouchDatesMtime = -1;
        m_lastTouchRan = false;
    }

    // ANTS-5088 test hooks. rebuild() runs per keystroke, so what it re-reads
    // is the whole question, and a count is the only way to observe it.
    int sourceReadsForTest() const noexcept { return m_sourceReads; }
    int tocFillsForTest() const noexcept { return m_tocFills; }
    int sourcePrepsForTest() const noexcept { return m_sourcePreps; }
    int shippedDateParsesForTest() const noexcept { return m_shippedDateParses; }
    int currentFlagBuildsForTest() const noexcept { return m_currentFlagBuilds; }   // ANTS-7341
    bool recentCommitsInFlight() const noexcept { return !m_commitsProc.isNull(); }
    const QStringList &recentCommitSubjects() const noexcept {
        return m_recentCommits;
    }

    // ANTS-1235 — return the screen-reader-readable label
    // ("shipped" / "in progress" / …) for one status emoji. Returns an
    // empty QString if `emoji` is not a recognised status glyph. Lookup
    // is a linear scan over the file-scope `kFilterRows` table; tr()-resolved at call time so future translations work.
    static QString statusAccessibleLabel(const QString &emoji);

    // Heading entry surfaced in the TOC sidebar. `level` is 1..4,
    // `text` is the raw heading text post-`#` strip (no inline
    // expansion), `anchor` is the same name renderCardsHtml emits.
    struct TocEntry {
        int level = 0;
        QString text;
        QString anchor;
    };

    // Pure helper: walk `markdownText` and return its `# `..`#### `
    // headings in document order. renderCardsHtml numbers every heading
    // the same way, shown or hidden, so the indices line up when both
    // see the same sort-ordered text.
    static QVector<TocEntry> extractToc(const QString &markdownText);

    // ANTS-3764 — the record and the parser moved to RoadmapParse
    // (src/roadmapparse.{h,cpp}, ants_core_lib) so the headless roadmap
    // migration can share the one reader instead of linking Widgets or
    // growing a second parser. The alias keeps every existing
    // `RoadmapDialog::BulletRecord` call site compiling unchanged; the field
    // documentation lives with the struct in roadmapparse.h.
    using BulletRecord = RoadmapParse::BulletRecord;

    // ANTS-7341 — for each record, whether it matches a current-work signal,
    // as a card's current tint does. Matching every record against every
    // signal is most of a render's cost, so the dialog works it out once per
    // read and signal set.
    static QVector<bool> currentFlags(const QVector<BulletRecord> &bullets,
                                      const QStringList &currentWorkSignals);

    // Pure helper: parse `markdownText` into top-level status-emoji
    // bullets. renderCardsHtml groups these by section. Result is
    // read-only; used by the
    // `roadmap-query` IPC verb to feed Claude a structured snapshot
    // without re-burning the file content as tokens.
    static QVector<BulletRecord> parseBullets(const QString &markdownText);

    // ANTS-1125: split-by-version archive helpers. Public-static so the
    // feature test (`tests/features/roadmap_viewer_archive/`) can drive
    // them without instantiating a dialog.
    //
    // `archiveDirFor(roadmapPath)` returns
    // `<projectRootFor(roadmapPath)>/docs/roadmap/` iff that path exists, is
    // a directory, and is readable. Returns the empty string in every other
    // case (missing, regular file, broken symlink, symlink cycle,
    // unreadable, non-directory). Spec INVs 1, 1a, 1b.
    static QString archiveDirFor(const QString &roadmapPath);

    // The project root of the canonical (symlink-followed) roadmapPath: the
    // nearest ancestor directory holding a `.git`, which is the same boundary
    // findRoadmapUnder()'s up-walk stops at, so a roadmap found at
    // `<root>/docs/ROADMAP.md` resolves back to `<root>`. Falls back to the
    // roadmap's own directory outside a git tree; empty for an empty path or
    // a broken symlink.
    static QString projectRootFor(const QString &roadmapPath);

    // `loadMarkdown(roadmapPath, includeArchive)` reads the file at
    // `roadmapPath` (capped at 64 MiB; each archive at 8 MiB) and, if
    // `includeArchive` is true and `archiveDirFor` returns non-empty,
    // appends each `*.md` archive, case-sensitive, in three classes: version
    // archives `^[0-9]+\.[0-9]+\.md$` first, sorted numerically descending by
    // the `(major, minor)` tuple parsed from the filename; then phase archives
    // `P<N>[.<sub>].md`; then `unversioned.md` last. Each
    // archive is preceded by a thematic-break + HTML-comment sentinel
    // separator. Total assembled-buffer cap is 64 MiB; once exceeded
    // the loader emits a single truncation sentinel and stops.
    // Spec INVs 2, 3, 3b, 4, 4a, 5, 5a, 11.
    //
    // ANTS-5088 — the live file shares the 64 MiB assembled cap. A live file
    // that cannot be opened, or is larger than that cap, returns empty and
    // sets `*liveError` to a sentence naming the path, so the caller can show
    // why instead of rendering a blank or truncated roadmap.
    static QString loadMarkdown(const QString &roadmapPath, bool includeArchive,
                                QString *liveError = nullptr);

    // `shouldLoadHistory(activePreset, searchText)` returns true iff
    // the dialog should pull archives for the next render. Triggers:
    // `Preset::History` enumerator OR a non-empty trimmed search
    // predicate. Spec INV-6.
    static bool shouldLoadHistory(Preset activePreset,
                                  const QString &searchText);

    // ANTS-1264 (spec ANTS-1154 §4.5, INV-13) — scroll-position
    // persistence. The dialog records the topmost visible card per tab on
    // close and restores it on the next open. The anchor is ID-keyed (not
    // a raw pixel offset) so it survives roadmap edits between sessions.
    struct ScrollAnchor {
        QString sectionSlug;  // section of the captured card (fallback key)
        QString id;           // captured card id (`<PREFIX>-NNNN`)
        int offsetPx = 0;     // pixels the card had scrolled above the top
    };

    // Outcome of resolving a saved ScrollAnchor against freshly-rendered
    // content. Card: the id still exists, restore to it + offset. Section:
    // the id is gone but its section survives, scroll to that section.
    // Top: neither survives, leave at the top.
    struct ScrollTarget {
        enum Kind { Top, Section, Card };
        Kind kind = Top;
        QString id;           // Card only
        QString sectionSlug;  // Section only
        int offsetPx = 0;     // Card only
    };

    // Pure + static (the feature test drives it without a dialog) — decide
    // what to scroll to from a saved anchor and the ids / section slugs
    // present in the freshly-rendered document. Implements the INV-13
    // three-case resolver: card → section → top. Empty saved fields are
    // treated as "not present".
    static ScrollTarget resolveScrollAnchor(const ScrollAnchor &saved,
                                            const QSet<QString> &presentIds,
                                            const QSet<QString> &presentSlugs);

protected:
    void closeEvent(QCloseEvent *event) override;
    // ANTS-1264 — restore the persisted scroll anchor on the first show,
    // once the viewport has a real size (a ctor-time restore would clamp
    // to a zero-height scrollbar). Deferred one event-loop turn so the
    // QTextBrowser layout has settled.
    void showEvent(QShowEvent *event) override;
    // ANTS-1236 — open / toggle the keyboard-shortcut cheatsheet on
    // `?` (Shift+/), gated by §3.d's search-box-focus guard so the
    // user can type `?` into the substring filter. Layout-robust:
    // matches `event->text() == "?"` rather than Key_Question so
    // AltGr-on-Polish / dead-key sequences still hit it.
    // ANTS-1234 — extends the override to also handle `/` (focus
    // search box) by the same layout-robust path.
    void keyPressEvent(QKeyEvent *event) override;
    // ANTS-1234 — installed as event filter on m_searchBox so Esc on
    // the focused search predicate clears + blurs instead of bubbling
    // to QDialog::reject. Falls through for every non-Escape key.
    bool eventFilter(QObject *obj, QEvent *event) override;

private slots:
    void rebuild();
    // ANTS-1154: handle clicks on the card / section toggle anchors
    // emitted by renderCardsHtml. URL scheme `ants://<verb>/<slug>`
    // where verb is one of {expand, collapse, expand-section,
    // collapse-section}.
    void handleAnchorClicked(const QUrl &link);
    // ANTS-1154 — custom context menu on the QTextBrowser. The default
    // context menu Qt provides parents the popup to the viewer widget,
    // which on Wayland (+ frameless translucent parent on this stack)
    // can desync — the popup shows but Copy is a no-op and outside-
    // clicks don't dismiss it. Same family of bugs as QTBUG-79126. We
    // build the menu ourselves parented to the dialog top-level.
    void showViewerContextMenu(const QPoint &pos);

private:
    // The ctor's steps, top to bottom: each builds one part of the window
    // and wires its signals.
    void buildTabBar(QVBoxLayout *root);
    void buildSearchRow(QVBoxLayout *root);
    void buildFilterRow(QVBoxLayout *root);
    void buildBody(QVBoxLayout *root);
    QList<QWidget *> buildButtonRow(QVBoxLayout *root);
    void setTabChain(const QList<QWidget *> &buttons);
    void watchSources();

    void scheduleRebuild();
    void applyPreset(Preset p);
    void onCheckboxToggled();
    // ANTS-1234 — focus m_searchBox and select any pre-existing text
    // (so the next keystroke replaces it). Called from keyPressEvent
    // when `/` arrives without the search box already focused.
    void focusSearchBox();
    // CHANGELOG `[Unreleased]` lines plus recent commit subjects, both
    // cached. renderCardsHtml() takes them as `currentWorkSignals` to mark
    // rm-current.
    QStringList collectCurrentWorkSignals();
    // ANTS-5088 — starts `git log` for the recent-commit signal and returns.
    // The subjects land in m_recentCommits and re-render through the debounce.
    void refreshRecentCommitsIfStale();
    // ANTS-1154 — refresh m_shippedDates from m_changelogPath when its
    // mtime has changed since the last call. No-op if path empty.
    void refreshShippedDatesIfStale();

    // ANTS-1264 — capture the topmost visible card to
    // Config::roadmapScrollAnchors (keyed by the active preset tab) on
    // close; restore it on first show. Both no-op without a Config or a
    // live viewer. See spec ANTS-1154 §4.5.
    void captureScrollAnchor();
    void restoreScrollAnchor();

    // Each roadmap tab owns its Status and Kind filters, and the set is
    // saved per project, keyed by the roadmap's canonical path (user
    // request 2026-09-29). A tab absent from m_tabFilters is at its
    // defaults: its preset's mask, and no Kind narrowing.
    struct TabFilters {
        unsigned mask = 0;
        QSet<QString> kinds;
    };
    TabFilters tabFiltersFor(Preset p) const;
    static unsigned defaultMaskFor(Preset p);
    // Put `f` on the checkboxes and into m_kindFilter without firing their
    // handlers.
    void showTabFilters(const TabFilters &f);
    unsigned statusMaskFromBoxes() const;
    // The six status checkboxes in kFilterRows order (the .cpp checks the
    // count). Every loop over them uses this list.
    std::array<QCheckBox *, 6> statusBoxes() const;
    // Write the active tab and every tab's filters to Config.
    void saveViewState();
    // saveViewState()'s counterpart, run once by the ctor: load this
    // project's per-tab filters, open cards and scroll anchors, and return
    // the tab to show.
    Preset restoreViewState();
    // ANTS-6541 — capture the scroll anchor and save the view state; called
    // from both done() and closeEvent(), since each misses one way out.
    void persistOnClose();
    static QString presetName(Preset p);

    // ANTS-1125 instance wrappers — bind the active dialog state
    // (`m_roadmapPath`, `m_activePreset`, `m_searchBox->text()`) to
    // the public-static helpers above so `rebuild()` can call them
    // without threading the state through manually.
    QString historyArchiveDir() const { return archiveDirFor(m_roadmapPath); }
    QString loadRoadmapMarkdown(bool includeArchive,
                                QString *liveError = nullptr) const {
        return loadMarkdown(m_roadmapPath, includeArchive, liveError);
    }
    bool wantsHistoryLoad() const;

    // ANTS-5088 — the stamp every file the roadmap source is built from:
    // the live file, the archives when included, the project's
    // `.ants/project.json` and the store with its WAL. Stat calls only. Two
    // equal stamps mean tabSource() may reuse its cached read.
    QString sourceStamp(bool includeArchive) const;

    // ANTS-5088 — what tabSource() last read for one variant, kept while its
    // stamp holds. Held for the dialog's life: the markdown (~2 bytes per
    // character), its parsed records, and a SourcePrep, which is another
    // split copy of the text. So several times the roadmap's size, for each
    // variant.
    struct SourceCache {
        QString stamp;                    // empty = nothing cached
        QString markdown;
        QVector<RoadmapParse::BulletRecord> bullets;
        bool fromStore = false;
        QHash<QString, QString> legend;
        // Built by the first render that needs it, for one sort order; a
        // change of order rebuilds it. A shared_ptr because SourcePrep is
        // incomplete here, and its deleter is fixed where it is made.
        std::shared_ptr<const SourcePrep> prep;
        SortOrder prepOrder = SortOrder::Document;
        // ANTS-7341 — currentFlags() over `bullets` and these signals.
        std::optional<QVector<bool>> current;
        QStringList currentSignals;
    };
    // ANTS-7316 — [0] the live file alone, [1] with its archives. A search
    // switches between the two, so each keeps its own read.
    std::array<SourceCache, 2> m_sources;
    int m_sourceReads = 0;
    int m_tocFills = 0;
    int m_sourcePreps = 0;
    int m_currentFlagBuilds = 0;   // ANTS-7341 — currentFlags() runs
    // The source stamp and sort order the contents pane was last filled from;
    // empty = refill on the next render that shows it.
    QString m_tocFilledFrom;

    // ANTS-3793 § 2.1 — the dialog's owner wrapper. Returns this project's
    // records: from the store when it is migrated, from `markdown` when it is
    // not. It takes no project root because the dialog has exactly one project
    // — storeProjectRoot() derives it from m_roadmapPath.
    //
    // A refusal returns an empty vector AND sets m_sourceError, which rebuild()
    // renders as a notice instead of an empty roadmap. That is the dialog's
    // half of "never fall back silently": the markdown is right there and the
    // wrapper deliberately does not read it.
    QVector<BulletRecord> roadmapBullets(RoadmapSource::RoadmapText &text,
                                         bool includeArchive) const;

    // The source the current tab reads: the live file alone, or with every
    // archive on a tab that wants history. Re-read only when its stamp moved.
    // Null on a refusal,
    // with the reason in `refusal`. rebuild() renders from it; the scroll
    // anchor's capture and restore look ids up in its bullets.
    SourceCache *tabSource(QString *refusal);

    // The project root ANTS-3756 INV-8 keys a project on:
    // projectRootFor(m_roadmapPath).
    QString storeProjectRoot() const;

    // § 2.3 — this project's STORED legend as status emoji → label, empty on
    // every path but a migrated project that has one. Costs the one extra
    // readProject() that section prices, and the parse it names: legendText is
    // the raw stored JSON and no declared reader returns it parsed.
    QHash<QString, QString> storeLegend() const;

    // § 2.2's last rule — one long-lived Access::Interactive connection,
    // opened on the first dispatch that finds a store file. The MARKER is
    // still resolved per read.
    mutable std::unique_ptr<RoadmapStore> m_roadmapStore;
    // Set by roadmapBullets() on a refusal, cleared on every successful read.
    mutable QString m_sourceError;
    // Which backend answered the LAST roadmapBullets() call. § 2.3's table
    // turns on it: "store, no stored legend" shows no legend while "markdown"
    // keeps the compile-time one, and an empty legend map cannot tell those
    // two apart on its own.
    mutable bool m_lastReadFromStore = false;

    QString m_roadmapPath;
    QString m_changelogPath;
    QString m_themeName;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QTimer m_searchDebounce;
    // ANTS-5610 — re-applies the column grid once a viewer resize settles.
    QTimer m_gridDebounce;
    QPointer<QTextBrowser> m_viewer;
    QPointer<QListWidget> m_toc;
    QPointer<QTabBar> m_tabs;
    QPointer<QLineEdit> m_searchBox;
    // ANTS-6908 — in kFilterRows order; read them through statusBoxes().
    std::array<QPointer<QCheckBox>, 6> m_statusBoxes;
    // ANTS-1106 — Kind-faceted secondary filter. Empty set = no
    // narrowing (current behaviour). Populated from the Kind row's
    // checkboxes; passed through to renderCardsHtml on every rebuild().
    QSet<QString> m_kindFilter;
    QHash<int, TabFilters> m_tabFilters;   // keyed by int(Preset)
    // ANTS-1150 — keyed by KindEntry value (matches m_kindFilter
    // entries). Populated during ctor's Kind-row build loop;
    // re-iterated during the persisted-Kind-filter restore so we
    // don't have to walk findChildren<QCheckBox*>() and parse
    // objectName prefixes. Same-life as the dialog.
    QHash<QString, QCheckBox *> m_kindCheckboxes;
    // ANTS-4412 — the filter chrome collapsed to three controls. The
    // checkboxes above are UNCHANGED and still own the state; they are
    // re-parented into these buttons' popup menus rather than laid out
    // edge to edge, so every existing signal, objectName, accessibleName
    // and persistence path keeps working and `findChild` still reaches
    // them. Sixteen always-visible boxes became two summarising buttons.
    QPointer<class QToolButton> m_statusFilterBtn;
    QPointer<class QToolButton> m_kindFilterBtn;
    QPointer<class QToolButton> m_resetFiltersBtn;
    // ANTS-4415 — the contents pane's switch, and the state it drives.
    // m_tocVisible is held rather than read back from m_toc->isVisible()
    // because a widget inside a not-yet-shown dialog reports false regardless,
    // which would make the first rebuild() skip a pane the user wants.
    QPointer<class QToolButton> m_tocToggleBtn;
    bool m_tocVisible = true;
    // Recomputes both buttons' text and the reset button's enabled state
    // from the live checkboxes. A collapsed control that hides WHY the
    // list is short is worse than the busy row it replaces, so this is
    // called from every filter toggle and is not optional.
    void updateFilterSummaries();
    QString m_lastHtml;   // last rendered HTML; skips an identical re-render
    Config *m_config = nullptr;
    SortOrder m_sortOrder = SortOrder::Document;
    // ANTS-1125 INV-6: track the active preset by enumerator so
    // wantsHistoryLoad() doesn't depend on a tab-index literal.
    // Set in applyPreset(); read in wantsHistoryLoad().
    Preset m_activePreset = Preset::Full;
    bool m_suppressCheckboxSignal = false;
    bool m_suppressTabSignal = false;
    // ANTS-1264 — guard so the deferred scroll-anchor restore fires only
    // on the first show (the dialog is WA_DeleteOnClose, so this is
    // belt-and-braces against a re-show).
    bool m_scrollRestored = false;
    // ANTS-1154 v2 card-renderer in-memory state. Loaded from Config
    // in the ctor, mutated by handleAnchorClicked, persisted back to
    // Config by persistOnClose().
    QSet<QString> m_expandedItems;
    QSet<QString> m_expandedSections;
    // ANTS-5214 — per-tab scroll anchors for THIS project, keyed by preset
    // name; saved with the rest of the project's view state.
    QJsonObject m_scrollAnchors;
    QHash<QString, QString> m_shippedDates;
    qint64 m_shippedDatesMtime = -1;
    // ANTS-1237 — last-touch (git author-time) per ANTS-NNNN.
    // Refreshed by refreshLastTouchDatesIfStale() when m_roadmapPath
    // mtime changes. Default-constructed empty; mtime -1 before
    // first refresh.
    QHash<QString, qint64> m_lastTouchDates;
    qint64 m_lastTouchDatesMtime = -1;
    // ANTS-4414 — the in-flight blame, or null. Non-owning: the QProcess is
    // parented to this dialog and deleteLater()s itself on finish, so closing
    // the dialog mid-blame destroys it with the parent. Guards against
    // rebuild() — which fires per filter toggle and per debounced keystroke —
    // starting a second blame while the first is still running.
    QPointer<class QProcess> m_lastTouchProc;
    // ANTS-4414 — has a blame COMPLETED for m_lastTouchDatesMtime? Distinct
    // from m_lastTouchDates being non-empty, because "no 🚧 bullets" and "not a
    // git repo" are both real answers that produce an empty hash, and a guard
    // keyed on the hash would re-run forever on either.
    bool m_lastTouchRan = false;
    // ANTS-5047 — the blame's output is being parsed on a worker.
    bool m_lastTouchParsing = false;
    // ANTS-2012 / ANTS-5088 — the two external signals collectCurrentWorkSignals()
    // feeds the current-work highlight. The CHANGELOG's [Unreleased] bullets
    // are re-read only when its mtime or size moves. The commit subjects come
    // from an asynchronous `git log`, re-run at most every
    // kExternalSignalsTtlMs on a monotonic clock, one at a time.
    QString m_unreleasedStamp;
    QStringList m_unreleasedBullets;
    QStringList m_recentCommits;
    QPointer<class QProcess> m_commitsProc;
    QElapsedTimer m_commitsAge;          // invalid until the first run starts
    int m_shippedDateParses = 0;
    // ANTS-1238 — selected card-density tier, Cozy by default (INV-1).
    // Loaded from
    // Config::roadmapDensity() in the ctor; written back on every
    // QComboBox::currentIndexChanged from the density combo.
    Density m_density = Density::Cozy;
    QPointer<QComboBox> m_densityCombo;
    // ANTS-1236 — lazily-constructed cheatsheet overlay. Held by
    // QPointer so the parent's child-destruction sets us back to
    // null on close. INV-6 contract: reuse the same instance across
    // re-opens.
    QPointer<RoadmapShortcutsDialog> m_shortcutsDialog;
};
