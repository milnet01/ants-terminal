// ANTS-3757 — the roadmap migration read half: parse a hand-written markdown
// roadmap into the plan ANTS-3765 loads into the store.
//
// Contract: docs/specs/ANTS-3757-roadmap-migration-read.md. Its § 2.1
// declarations are the single statement of shape and the types below are
// those declarations; every rule is stated in one of its sections and is
// cited here rather than restated.
//
// The split is the impurity: findRoadmaps() and validatePaths() touch the
// filesystem, planFrom() does not. Qt6::Core only, in
// ants_core_lib, so the whole read half is testable without a database —
// ANTS-3765 consumes the plan and owns every write.
//
// ANTS-3766 widens this from one source per project to N: the live ROADMAP.md
// at index 0, followed by the rotated archives under docs/roadmap/ that
// roadmap-format.md § 3.9 moved out of it. Its § 2 is the contract for
// everything that carries a `sourceIndex` below; a line number is meaningless
// without the file it indexes, which is why every line-bearing carrier gained
// one rather than only the ones that looked like they needed it.
//
// The bullet grammar is NOT re-implemented here. RoadmapParse (ANTS-3764)
// classifies bullets and extracts their fields for all three formats;
// planFrom() adds the structural walk that reader never had (§ 2.11) —
// headings, tables, fences, narration, the legend, and a line span for every
// carrier. Two jobs against one reader; a second bullet parser is exactly
// what § 2.3 forbids.

#pragma once

#include "roadmapparse.h"

#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace RoadmapMigrate {

// ANTS-6737 — roadmap-format.md § 3.9's archive for closed sections that name
// no version, and the slug prefix its sections carry. Every reader of
// docs/roadmap/ accepts this one literal name.
inline constexpr char kUnversionedArchive[] = "unversioned.md";
inline constexpr char kUnversionedSlugPrefix[] = "unversioned";

// roadmap-format.md § 3.9's archive file names, read in one place: a version
// archive (`0.6.md`), a phase archive (`P07.5.md`, ANTS-4073) or
// `unversioned.md`. Discovery, planFrom() and the load's placement test all
// read names through this, so the three cannot disagree on what is an archive.
struct ArchiveName {
    // Discovery sorts by (rank, major, minor) descending: every version
    // archive, then every phase archive, then unversioned.md. A phase's
    // (phase, sub) cannot share the version key space — P01.md and 1.0.md
    // would both read (1, 0) — so the class leads the key.
    int     rank  = 0;     // 2 version, 1 phase, 0 unversioned
    int     major = 0;     // the phase number for a phase archive
    int     minor = 0;     // the phase's .<sub>; an absent sub reads 0
    QString slugPrefix;    // ANTS-3766 § 2.3: "0-6", "p07-5", "unversioned"
};
std::optional<ArchiveName> parseArchiveName(const QString &fileName);

// One item as migration will file it. Field names follow
// RoadmapStore::ItemWrite (ANTS-3756); § 2.1.1 accounts for every ItemWrite
// field and every `item` column, including the ones left empty here.
struct PlannedItem {
    QString     id;
    QString     idOrigin;      // "parsed" | "synthesised" | "quarantined"; "" while an id is owed
    QString     status;        // one of the store's five; never a source string
    QString     headline, kind, source, layman, body;
    // ANTS-8039 — the bullet's `Priority:` value. Where its line sat in the
    // trailing trailer run, `body` is without it and `bodyWithPriority` keeps
    // it, for a stored item whose value lives in its body. Otherwise the two are
    // equal and any such line is still in `body`.
    RoadmapParse::Priority priority;
    QString     bodyWithPriority;
    QStringList lanes, evidence;   // `Lanes:` / `Evidence:`
    QString     sectionSlug;   // the section this is filed under
    int         position = 0;  // § 2.11 — the ONE per-section sequence, shared
                               // with that section's PlannedElements
    QJsonObject extras;        // source_status, source_kind — verbatim (§ 2.7, § 2.8)
    // ANTS-4079 § 2.5 — the item's authored link lines, type -> ids in file
    // order, already removed from `body`. The load turns them into rows.
    QMap<QString, QStringList> links;
    QJsonObject provenance;    // per field: asserted | defaulted | migrated
                               // (roadmap-data-model.md § 7.7)
    // § 2.9 — the allocation obligation rides on the ITEM, not only on a note:
    // ANTS-3765 allocates, and a note keyed on a line number cannot be
    // correlated back to the item it belongs to.
    bool        idAllocationOwed = false;
    // ANTS-5252 — was this id ADOPTED from a bold prose lead-in rather than
    // read from a bracket the author wrote? RoadmapParse::idWasInferred()'s
    // question, carried onto the item because the BulletRecord it tests does
    // not survive planFrom() and the convert's per-bullet id report needs it.
    //
    // A sub-case of `idOrigin == "parsed"`, never a fourth origin: the id IS
    // in the file either way, which is what idOrigin answers. What this adds
    // is how firmly — and on a github-task-list roadmap that is the difference
    // that matters, because there the bold run is the bullet's TITLE, so an
    // adopted id is a title being read as an identity.
    bool        idInferred = false;
    bool        closed = false;         // roadmap-data-model.md § 3.4's sense
    int         firstLine = 0, lastLine = 0;   // 1-based, inclusive
    // ANTS-4481 — the 1-based line each path-bearing trailer sits on, so an
    // `unresolved_path` note points at the path rather than at the bullet's
    // first line (measured 1152 vs 1166 on a real 3373-line roadmap). 0 means
    // the label was not found and the note falls back to `firstLine`. Carried
    // on the ITEM for ANTS-3765 § 2.9's reason: a note keyed on a line number
    // cannot be correlated back to the item it belongs to.
    int         sourceLine = 0, evidenceLine = 0;
    // ANTS-3766 § 2.4 — which source the two line numbers above index.
    // 0 = the live roadmap.
    int         sourceIndex = 0;
};

// A `##` / `###` heading. `section` is a table of its own in ANTS-3756, not an
// element kind, so a heading line is carried here and nowhere else. Content
// preceding the first heading belongs to a synthetic section with an empty
// slug and title. § 2.11 owns detection, `parentSlug`, slug uniquing and the
// intro boundary.
struct PlannedSection {
    QString slug, title;
    QString intro;                 // § 2.11 — prose and fences between the
                                   // heading and the section's first element
    int     level = 0;             // 2 or 3; 0 for the synthetic root
    QString parentSlug;            // "" at top level
    // Spans the HEADING LINE AND ITS INTRO ONLY, never the section's items and
    // elements — those carry their own spans and INV-11 is a partition.
    int     firstLine = 0, lastLine = 0;
    // ANTS-3766 § 2.4. Also what ANTS-3782 § 2.4 resolves through
    // MigrationPlan::sources to compute this section's stored `source_path`.
    int     sourceIndex = 0;
};

// Everything inside a section that is NOT an item and NOT the intro. `kind` is
// the store's own element vocabulary minus `item`, and nothing else:
// `element.kind` CHECKs exactly ('item','narration','table').
//
// roadmap-data-model.md § 5 is explicit that a fenced block is NOT a section
// element, so a fence inside an item's span is that item's `body` and a fence
// above the first element is the section's `intro`. `narration` is
// section-summary prose after the first element; the
// `<!-- ants-roadmap-format: 1 -->` marker and any other stray line are
// narration too, since the store has no other bucket and INV-11 forbids
// dropping them.
struct PlannedElement {
    QString kind;              // "narration" | "table"
    QString payload;           // narration: verbatim source text.
                               // table: § 2.11's {header, rows} JSON — the
                               // separator row is delimiter, not content, so
                               // it is never stored.
    QString sectionSlug;
    // § 2.11 — ONE 0-based sequence per section shared with that section's
    // items, because `element` CHECKs UNIQUE (section_id, position) across
    // item and non-item rows alike.
    int     position = 0;
    int     firstLine = 0, lastLine = 0;
    int     sourceIndex = 0;   // ANTS-3766 § 2.4
};

// The roadmap-data-model.md § 5.1 status legend, which belongs to the PROJECT
// and not to any section. Two of the ten projects carry one. § 2.11 owns
// recognition and how the lines become `entries`.
struct PlannedLegend {
    QJsonObject entries;       // status value -> that project's wording
    int         firstLine = 0, lastLine = 0;
    // ANTS-3766 § 2.4 — carried because the span needs a file, NOT because the
    // value is informative: only sources[0] may plan a legend, so this is
    // always 0. An archive's own legend run is planned as `narration` in that
    // archive's section instead, which keeps every line carried and INV-5's
    // per-source partition satisfiable.
    int         sourceIndex = 0;
};

// Anything a human must see. Never a silent drop, never a stderr line: the
// report is a value, so a test can assert on it. § 2.10 fixes the code set.
struct Note {
    QString code;              // § 2.10's closed set, widened by ANTS-3766 § 2.2
    QString detail;
    int     line = 0;          // 1-based in the source file; 0 = whole-file
    // ANTS-3766 § 2.4. -1 means the note is about a file that is NOT a source:
    // `archive_unrecognised` names an entry deliberately never read, so it
    // indexes nothing, its filename lives in `detail`, and its `line` is 0
    // (there is no file here to be inside). Without the -1 it would default to
    // 0 and claim to be about the live roadmap. Every load note carries -1
    // too (ANTS-3765 § 2.11): it is about a store row, not a source line.
    int     sourceIndex = 0;
    // ANTS-4656 (ANTS-3765 § 2.11) — the item a note is about, where its
    // subject is one field of that item. Set on `field_conflict` alone, whose
    // `detail` is then the bare column, so one column's conflicts collapse
    // into one row. Empty on every other note.
    QString id = QString();
};

// ANTS-3766 § 2.1 — one file of a project, and the unit `sourceIndex` indexes.
//
// `format` lives HERE and not on the plan: detectRoadmapFormat() classifies one
// FILE, exactly as `path` names one, so a plan-level format would parse an
// archive under the live file's grammar and its bullets would vanish with no
// note — the loss class this whole lane exists to prevent, reintroduced by the
// field nobody moved.
struct Source {
    QString path, markdown;
    QString format;            // "ants-v1" | "github-task-list" | "pass-headings"

    // ANTS-4492 — the per-bullet dialect tally, filled by walkSource().
    //
    // `format` above is ONE label for the whole file, and detectRoadmapFormat
    // reaches it by PRECEDENCE rather than by majority: `hasGfm` is a boolean
    // checked before the ants-v1 default, so a single `- [ ]` line outranks any
    // number of ants-v1 bullets. It also stops scanning at 300 non-blank lines.
    // Neither fact is visible in the label, so a demonstrably mixed file was
    // reported as uniform.
    //
    // These come from parseBullets over the WHOLE source, so they are the
    // accurate answer the label cannot give.
    int bulletsTotal = 0;
    int gfmBullets   = 0;
};

// ANTS-3766 § 2.1 — what discovery returns.
//
// A struct and not a bare QVector<Source> because of `notes`: a REJECTED entry
// never becomes a Source, so without a carrier nothing downstream could report
// it. ANTS-3757 § 2.2 is explicit that a file which does not resolve "produces
// no markdown, so there is no plan for a note to ride on" — true of its three
// whole-root refusals, and NOT true here, where the call SUCCEEDS and one entry
// was dropped.
struct Discovery {
    QVector<Source> sources;   // element 0 is always the live roadmap
    QVector<Note>   notes;     // discovery-time notes (§ 2.2)
};

struct MigrationPlan {
    QString                 projectName, exportSlug;
    // ANTS-3766 § 2.1 — REPLACES `QString sourcePath` AND `QString format`.
    // Ordered and index-stable within a run: a carrier's `sourceIndex` is only
    // meaningful against the plan that produced it.
    //
    // Element 0 is always the live roadmap — planFrom() preserves Discovery's
    // order, on which the same guarantee is stated. Recorded HERE too because it
    // is the sole precondition ANTS-3815 INV-2 rests on: the store's
    // project.source_format is index 0's format, and "the live roadmap's
    // dialect" follows from reading index 0 only if this holds.
    QVector<Source>         sources;
    QVector<PlannedSection> sections;
    QVector<PlannedItem>    items;
    QVector<PlannedElement> elements;
    std::optional<PlannedLegend> legend;
    // ANTS-5638 — roadmap-format.md § 3.5.1's header mark, read from
    // sources[0] only (an archive carries none). Its line is its own INV-11
    // span, carved out of the root section's: the root's `intro` leaves it
    // out, so the render always writes the mark fresh from the store.
    // Present-but-unparseable is kept, with `valid` false, so the rebuild can
    // say the mark was ignored.
    std::optional<RoadmapParse::IdHighWaterMark> idMark;
    QVector<Note>           notes;
};

// The IMPURE half — the only function here that reads roadmap files. Resolves the live roadmap under `projectRoot` and
// every rotated archive beside it, decodes each, detects each one's format,
// and returns them; nullopt with `error` set on any § 2.2 refusal.
//
// ANTS-3766 § 2.1 — REPLACES findRoadmap(); no forwarding overload is kept. At
// the measured call-site count a second entry point costs more in ambiguity
// than it saves in churn, and coding.md § 2 prefers the single surface.
//
// `*error` receives the REFUSAL CODE alone — `not_found` | `case_ambiguous` |
// `not_utf8` | `archive_format_mismatch` | `too_large` — and no prose. ANTS-3757 INV-1
// asserts which refusal happened and free text is not assertable; a caller
// wanting a sentence composes it from the code and the root it passed, both of
// which it already holds. A refusal NAMES NO FILE, deliberately: it aborts the
// whole project, so the operator's next step is to inspect docs/roadmap/, which
// holds a handful of files. Naming the entry matters only where the call
// SUCCEEDS and one was dropped — and that case, `archive_unrecognised`, does
// name it, in a note riding on the Discovery that exists.
//
// ANTS-5086 — `too_large` when the live roadmap and its archives together
// exceed `maxSourceBytes`, decided from their sizes before any is read. The
// default is 32 MiB, five times the largest roadmap measured on this machine
// (6.2 MiB); a migration's peak RSS runs at up to ~15x its source bytes.
inline constexpr qint64 kMaxSourceBytes = 32LL * 1024 * 1024;
[[nodiscard]] std::optional<Discovery> findRoadmaps(const QString &projectRoot, QString *error,
                                                    qint64 maxSourceBytes = kMaxSourceBytes);

// The PURE half: no filesystem, no clock, no id counter (ANTS-3757 INV-9).
// `projectName` and `exportSlug` are supplied by the caller, not derived —
// `exportSlug` is ANTS-3756's `project.export_slug`, whose charset the store
// constrains and which nothing in a markdown file carries.
//
// ANTS-3766 § 2.1 — takes the whole Discovery: all sources in, ONE plan out.
// One plan per project is forced rather than chosen — RoadmapMigrateLoad::load()
// is "one plan, one project, one transaction", so per-source plans would mean N
// transactions per project and would break that spec's § 2.5 atomicity.
// The discovery NOTES arrive as part of the argument, which is what lets them
// reach the plan without planFrom() touching the filesystem: INV-9's purity is
// preserved because they are passed in, not read.
//
// ANTS-3771 — `fmt` is the project's DECLARED id format, supplied by the caller
// for the same reason `projectName` and `exportSlug` are: reading
// .ants/project.json is a filesystem touch and INV-9 makes this function pure.
// Its impure caller (roadmapmigrateverb.cpp) loads it with
// ProjectSettings::idFormatFor(). Undeclared is the default and is the
// zero-change path.
[[nodiscard]] MigrationPlan planFrom(const Discovery &discovery, const QString &projectName,
                                     const QString &exportSlug,
                                     const RoadmapParse::IdFormat &fmt = {});

// ANTS-4065 § 2.5 — resolve every `Source:` / `Evidence:` value that names a
// file, against `projectRoot`. A path that does not resolve is NOT a refusal:
// the item gains `extras.unresolved_path` (an ARRAY — one item can cite several
// paths and lose more than one) and the plan gains an `unresolved_path` note.
// Refusing would make a historical roadmap unimportable, which no reading of
// the problem asks for.
//
// A THIRD function rather than an argument to planFrom(), because resolving a
// path reads the filesystem and ANTS-3757 INV-9 makes planFrom() pure. The
// impure half of this namespace is where a filesystem touch belongs, and the
// seam is what lets the plan be inspected before anything is written.
void validatePaths(MigrationPlan &plan, const QString &projectRoot);

// Does `token` pass roadmap-format.md § 3.5.1's id grammar, or the project's
// declared `fmt.pattern`, as a whole token? planFrom() records an id that
// passes as `parsed` and one that fails as quarantined. Exported for ANTS-6724
// § 4.2: a pass-headings convert refuses while an id of the project fails it,
// and must ask the same test the re-import will, never a copy of it.
[[nodiscard]] bool isGrammaticalId(const QString &token, const RoadmapParse::IdFormat &fmt);

// TEST ONLY. When set and true, findRoadmaps() treats its read of the live
// roadmap as failed.
inline bool (*g_readFailsForTest)() = nullptr;

}  // namespace RoadmapMigrate
