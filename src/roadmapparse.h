// ANTS-3764: the roadmap markdown reader, lifted out of
// src/roadmapdialog.cpp so a headless caller can share it.
//
// It was three per-format readers plus a dispatcher with internal linkage in
// an anonymous namespace, returning a record nested inside a QDialog subclass
// — reachable only from ants_dialogs_lib. The roadmap migration (ANTS-3757)
// needs the same reader from ants_core_lib, and the two alternatives were both
// bad: link Widgets into a headless bulk import, or write a SECOND parser for
// the same three formats, whose disagreements would be silent and would be
// about the corpus itself.
//
// Qt6::Core only; lives in ants_roadmapparse_lib so RoadmapDialog, the remotecontrol
// handlers, the feature tests and the migration all share one implementation.
// Mirrors the call ANTS-2126 already made in the other direction for the
// pass-headings WRITER (src/passheadingwrite.{h,cpp}).
//
// RoadmapDialog keeps its widget code and calls in: RoadmapDialog::BulletRecord
// is an alias for RoadmapParse::BulletRecord and RoadmapDialog::parseBullets()
// forwards here, so no existing call site changed.

#pragma once

#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <iterator>
#include <optional>

class QRegularExpression;

namespace RoadmapParse {

// The five status markers roadmap-format.md § 3.3 defines. They are the
// FORMAT's vocabulary rather than the dialog's, so they live with the parser
// and RoadmapDialog uses them from here — one definition, which is the same
// argument ANTS-3764 makes for one reader. The dialog keeps kStatusLabels,
// which is display text and genuinely its own.
inline constexpr const char *kEmojiDone       = "✅";
inline constexpr const char *kEmojiPlanned    = "📋";
inline constexpr const char *kEmojiInProgress = "🚧";
inline constexpr const char *kEmojiConsidered = "💭";
// ANTS-4977 — closed, deliberately not done. U+1F6AB, F0 9F 9A AB.
inline constexpr const char *kEmojiDropped    = "🚫";

// ANTS-6215 — the five lifecycle statuses, in roadmap-data-model.md § 7.3's
// declared order, which is the order a legend is rendered and exported in.
// Each carries its § 3.3 marker, the Status keyword a pass block spells it
// with (ANTS-2126), the word a § 5.1 legend line opens with, whether § 3.4
// counts it open, and whether roadmap_query's `active` filter takes it
// (ANTS-6242: considered is open but not active work). A new status is added
// here; every table keyed by status reads this one, except item.status's
// CHECK constraint in roadmapstore.cpp, which lists the same words: a new
// one is a schema change.
struct LifecycleStatus {
    const char *word;
    const char *glyph;
    const char *passKeyword;
    const char *legendWord;
    bool open;
    bool active;
};
inline constexpr LifecycleStatus kStatuses[] = {
    {"planned",     kEmojiPlanned,    "todo",        "Planned",     true,  true},
    {"in-progress", kEmojiInProgress, "in-progress", "In progress", true,  true},
    {"shipped",     kEmojiDone,       "done",        "Done",        false, false},
    {"considered",  kEmojiConsidered, "deferred",    "Considered",  true,  false},
    {"dropped",     kEmojiDropped,    "dropped",     "Dropped",     false, false},
};

// The row for a lifecycle word or a status glyph, or nullptr.
inline const LifecycleStatus *statusByWord(const QString &word) {
    for (const LifecycleStatus &st : kStatuses)
        if (word == QLatin1String(st.word)) return &st;
    return nullptr;
}
inline const LifecycleStatus *statusByGlyph(const QString &glyph) {
    for (const LifecycleStatus &st : kStatuses)
        if (glyph == QString::fromUtf8(st.glyph)) return &st;
    return nullptr;
}

// The status glyphs in kStatuses order, for a pattern or a message that
// lists every marker.
inline QStringList statusGlyphs() {
    QStringList out;
    for (const LifecycleStatus &st : kStatuses) out.append(QString::fromUtf8(st.glyph));
    return out;
}

// The lifecycle words as a schema description lists them:
// "planned, in-progress, shipped, considered or dropped" (ANTS-6907).
inline QString statusWordsProse() {
    QString out;
    const qsizetype last = qsizetype(std::size(kStatuses)) - 1;
    for (qsizetype i = 0; i <= last; ++i) {
        if (i > 0) out += i == last ? QStringLiteral(" or ") : QStringLiteral(", ");
        out += QLatin1String(kStatuses[i].word);
    }
    return out;
}

// A legend line's wording: it opens with a legendWord, case-insensitively.
// The migration lifts such a line out of the intro (looksLikeLegendLine);
// set_legend refuses a wording that would not come back as one.
const QRegularExpression &legendLinePattern();

// ANTS-3771 — a project's DECLARED id format, as read from
// .ants/project.json's `id_format` (docs/specs/ANTS-3771-id-format-declaration.md).
// Default-constructed means UNDECLARED, which is every project that ships no
// key and is the zero-change path (INV-1).
//
// It arrives here as a VALUE, never as a path this namespace resolves. That is
// what keeps the reader Qt6::Core-only and free of ProjectSettings: the single
// load is ProjectSettings::idFormatFor(), in ants_core_lib, and every
// project-scoped caller passes the result down (INV-13).
struct IdFormat {
    QString prefix;    // canonical prefix grammar; empty = undeclared. Generative
                       // half — allocation and written-id refusal (§ 2.3). Never
                       // affects reading.
    QString pattern;   // PCRE2, matched against extractBoldId()'s output — the
                       // bold span with its one trailing `.` already chopped and
                       // trimmed, NOT the raw span (§ 2.2). Empty = undeclared.
                       // Recognitional half; never affects allocation.
    bool isDeclared() const { return !prefix.isEmpty() || !pattern.isEmpty(); }
};

// ANTS-3771 § 2.5 — the cap on a declared `pattern`, in bytes of UTF-8. Matches
// the cap spec_conformance already applies to a pattern (ANTS-4108 § 2.4) so
// the two agree on what an over-long pattern is. Exported because
// ProjectSettings::load() and project_settings op:set both enforce it and a
// second literal is a second answer.
inline constexpr int kIdFormatPatternMaxBytes = 512;
// The declared pattern is a repository's text and runs once per bullet, so
// every site that compiles it prepends this PCRE match limit: a backtracking
// pattern is cut short, and the cut reads as a non-match.
inline constexpr char kIdFormatMatchLimit[] = "(*LIMIT_MATCH=100000)";

// ANTS-8038 — what a `Source:` value says about where an item came from, by
// roadmap-format.md § 3.5.3. The name is the text before the first space,
// comma, bracket, colon, plus or date, lower-cased; the tail never decides.
struct SourceOrigin {
    bool    fromReview = false;
    QString name;        // the origin as written, lower-cased
    QString canonical;   // its canonical name; empty when not from a review
    bool    exactAlias = false;   // an old spelling a write corrects
    // Not a known spelling, but it looks like a review: a write keeps it and
    // warns. True for every uncorrected review name and for a name outside the
    // vocabulary that holds the word review or audit.
    bool    unrecognised = false;
};
SourceOrigin sourceOrigin(const QString &source);

// `source` with an exact old spelling replaced by its canonical name, its date
// and tail kept; any other value unchanged. For writes, never for an import.
QString correctedSource(const QString &source);

// The canonical review names, for a warning that lists them.
const QStringList &canonicalReviewSources();

// `review-fix` and `audit-fix` are read on old items and no longer written:
// a review finding takes its natural Kind (§ 3.5.3).
bool isRetiredReviewKind(const QString &kind);

// ANTS-5359 — the text fields of a roadmap_log request that hold a literal
// backslash-n and no real newline: `note`, `body`, `new_text`,
// `bullets[i].body` and `locators[i].note`, named in that form. A scalar
// string reaches the verb with the escape unexpanded, while the same spelling
// inside a JSON array arrives as a line break, so the first is almost always
// a mistake. Returns the decision only; the caller builds the warning.
QStringList literalEscapeFields(const QJsonObject &req);

// ANTS-5393 — the text fields of a roadmap_log request holding a closing tag
// named after a roadmap_log argument (`</layman>`) with more text after it:
// the harness folded the next argument into this one. Each entry is the field
// name and the tag, `layman (</layman>)`. A tag inside a `code span` is prose
// about the tag; one ending the field is left to rcScrubLeakedToolXml's edge
// strip, as before.
QStringList argumentClosingTagFields(const QJsonObject &req);

// Characters of a headline kept for display (BulletRecord::headline).
inline constexpr int kHeadlineDisplayCap = 120;

// Bullet record surfaced via the `roadmap-query` IPC verb (ANTS-1117).
// One entry per top-level status-emoji-prefixed bullet in document
// order; plain narration bullets without an emoji are omitted (they
// don't have stable IDs and so are out of contract). See
// `docs/specs/ANTS-1117-claude-code-running-ants-gui.md` § Acceptance criteria.
// ANTS-8039 — a `Priority:` value (roadmap-format.md § 3.5.2): the band, 1
// highest to 5, and its optional one-line reason without the closing stop.
// A band of 0 is no priority.
struct Priority {
    int     band = 0;
    QString reason;
    bool operator==(const Priority &) const = default;
};

struct BulletRecord {
    // The first of: a declared-pattern match, a `[<PREFIX>-NNNN]` token
    // (ANTS-1405), a bold lead-in read as an id, a head bracket such as
    // `[Cl9]`, or on a GFM bullet a content hash of the headline. Empty if none.
    QString id;
    QString status;      // one of the kEmoji* glyphs above
    QString headline;    // first **bold** chunk after the emoji; cut at kHeadlineDisplayCap plus "…"
    QString headlineFull; // ANTS-2075 — untruncated headline for locator use
    QString kind;        // value from `Kind:` line; "" if absent
    QStringList lanes;   // values from `Lanes:` line; [] if absent
    QStringList evidence; // ANTS-3382 — file paths from `Evidence:` line; [] if absent
    // ANTS-1154 v2 card-renderer extensions. Additive — older
    // callers that only inspect id/status/headline/kind/lanes
    // see no behaviour change.
    QString layman;      // value from `Layman:` line; "" if absent
    QString body;        // full bullet body (post-emoji, pre-continuation-join)
    // ANTS-4557 / ANTS-4558 — `body` WITHOUT its head line, dedented by the
    // continuation block's common indent. What roadmap_query emits as `body`:
    // the head line is already returned as `headline` / `headline_oneline`,
    // and the indent below the common one is the author's structure.
    QString bodyProse;
    // ANTS-4813 — which trailer keys in `bodyProse` were COMPOSED by the render
    // from their own columns rather than written by an author, lowercased
    // ("layman", "kind", "source", "lanes", "evidence").
    //
    // The two halves of a bullet are edited by different ops — amend_body for
    // stored prose, amend_field for a column — and until this existed a reader
    // could not tell them apart in the text they had just been handed. Passing
    // a composed line back as amend_body's old_text refuses on a string the
    // caller has read verbatim, which two sessions hit independently.
    //
    // Store path only. On the markdown path every line WAS written by an
    // author, so the list is empty and its emptiness is the true answer rather
    // than a missing one.
    QStringList composedTrailers;
    QString sectionHeading;  // text of the most recent ## or ### heading
    int sectionLevel = 0;    // 2 for `##`, 3 for `###`, 0 if no section
    QString sectionSlug;     // sectionHeading → lowercase, non-alnum→`-`
    // ANTS-1428 (adapter mode) — fields populated when the parser
    // engages the GFM-task-list branch. native parses leave them
    // at default (empty/false).
    QString anchor;        // ^prefix-NNNN caret anchor; "" if absent
    bool    synthetic = false;  // id was content-hash-derived, not from a token
    QString format;        // "ants-v1" (default) | "github-task-list"
    // ANTS-1438 — bold-ID token, populated when the GFM-adapter
    // matched a `**...**` prefix at the start of the head. Distinct
    // from `id` because id may be a synthetic content-hash when
    // boldId is empty; when boldId is non-empty, id == boldId.
    // Surfaced through the envelope as `bold_id` so callers can
    // correlate with commit-message prefixes explicitly.
    QString boldId;        // "FW W5 (cont.)", "Sh4", "Audit/FW X2", …
    // ANTS-3764 step 2 — the five fields the roadmap migration needs and the
    // card renderer never did (docs/specs/ANTS-3757-roadmap-migration-read.md
    // § 2.3). Each would otherwise be re-derived by hand from `body`, which is
    // the second bullet parser § 2.3 exists to forbid. Additive: no existing
    // caller reads a field that does not yet exist, so RoadmapDialog,
    // roadmap_query and roadmap_log see no behaviour change.
    // Contract + measurements: tests/features/roadmap_parse_widening/spec.md.
    QString sourceStatus;  // pass-headings: the whole remainder of the winning
                           // `- **Status**:` line, VERBATIM — qualifier tail
                           // and asterisks kept. Matching folds case and
                           // absorbs a leading `*`; storage strips nothing.
                           // "" on the emoji / checkbox paths, where the
                           // marker itself is the status.
    QString source;        // value from `Source:` line; "" if absent
    Priority priority;     // ANTS-8039 — the `Priority:` line; band 0 if absent
    QString idToken;       // the leading-slot id token AS WRITTEN, without its
                           // brackets and before any acceptance test — so an
                           // off-grammar `[Cl9]` can be quarantined rather
                           // than issued a second identity. Distinct from
                           // `id`, which is positionless (it takes the first
                           // `[<PREFIX>-NNNN]` anywhere in the body) and which
                           // conflates conforming with off-grammar ids. "" if
                           // the leading slot holds no token, or holds a
                           // markdown link (`[Doc](x)` / `[ref]:`).
    QString passDesignator;  // "43.5" / "43.5.B" — the pass heading's own
                             // designator, which the heading regex otherwise
                             // consumes and drops. The one field here with no
                             // consumer, kept because it is the only one
                             // unobtainable after the fact and it makes
                             // ANTS-3757 INV-10 assertable directly:
                             // passIdFromDesignator(passDesignator) == id.
                             // "" off the pass path.
    // ANTS-3808 — the offset into `body` just past the text this parse
    // CONSUMED to build the head line's id and headline; equivalently, the
    // first character of the head line the render will NOT reconstruct.
    // QString positions (UTF-16 code units), as TrailerMatch::offset is.
    // -1 when no headline was assigned OR when the consumed text is not a
    // PREFIX of the body (a bold span sitting mid-prose), which the migration
    // reads as "strip nothing" — see docs/specs/ANTS-3808-*.md § 2.1.
    int headlineEnd = -1;
    // 1-based inclusive span of the source lines this record was built from:
    // the bullet line through its last continuation line, or the `####`
    // heading through the last non-blank line of its block. Trailing blanks
    // are outside the span and two records never overlap — ANTS-3757's INV-11
    // is a partition over these.
    int firstLine = 0, lastLine = 0;
};
// ANTS-4575 — did the reader ADOPT this record's id from a bold prose
// lead-in, rather than read it from a bracket token the author wrote?
//
// Surfaced by roadmap_query as a gated `id_inferred: true`. The
// discriminator is `id == boldId`: that is exactly the branch in
// fillBulletRecord that adopts a bold span as the id, and it holds on the
// native branch too, where ANTS-1987 adopts a head-anchored ID-shaped bold
// token (`- 📋 **Cl9.**`). An adoption is an inference on either branch, so
// this deliberately does NOT test `format`.
//
// It is NOT a test on `idToken`: that field is filled FROM boldId when the
// leading slot holds no bracket, so it cannot separate the two cases.
//
// A synthetic content-hash id reads false — `synthetic` already says that id
// was manufactured, and the two answer different questions.
bool idWasInferred(const BulletRecord &rec);

// The `[PROJ-NNNN]` token shape, as a bare regex fragment (no anchors, no
// capture group). ANTS-1784 — exported rather than file-static because
// roadmapdialog.cpp's CHANGELOG scanner shares it with the bullet parser
// "so they can't drift"; that contract predates this extraction and has to
// survive it.
QString idTokenPattern();

// The id prefix alone, as a bare fragment: a letter somewhere (ANTS-3492), not
// led by `_` or `-`. `tail` counts the characters after the first ("*", "+",
// "{0,15}"). Build every id-shaped regex from this rather than copying it.
QString idPrefixPattern(QLatin1String tail = QLatin1String("*"));

// ANTS-1987 — a project-local id bracket at the very start of a headline
// (`[Cl9] **Headline**`): an id-shaped token, not a markdown link. Capture 1
// is the id. The reader and roadmap_log's ants-v1 walker share it (ANTS-7271).
const QRegularExpression &leadBracketIdPattern();

// ANTS-1428 — the synthetic-id hash and its headline normaliser: lowercase,
// collapse whitespace, drop trailing punctuation. The roadmap_log flip
// locator and the duplicate detector hash with the same pair.
quint64 fnv1a64(const QString &normalised);
QString normaliseHeadline(const QString &raw);

// The bold span leading `lineHead`, its one trailing `.` chopped and trimmed
// (`**Sh4.**` gives "Sh4"); false when there is none.
bool extractBoldId(const QString &lineHead, QString *id);
// The trimmed text after `head`'s first ` — ` (or ` -- `); empty when neither.
QString splitOnEmDash(const QString &head);

// ANTS-5087 — the fold the roadmap store's id_fold column holds: SQLite's
// lower(), which on ASCII changes only A-Z. QString::toLower() also folds
// non-ASCII letters, so a key built with it misses the row the column holds.
// Above ASCII lower() depends on the SQLite build (an ICU one folds accented
// letters), which is why the store admits only ids isAsciiId() accepts.
inline QString foldId(const QString &id) {
    QString out = id;
    for (QChar &c : out)
        if (c.unicode() >= u'A' && c.unicode() <= u'Z')
            c = QChar(c.unicode() + (u'a' - u'A'));
    return out;
}

// ANTS-5304 — whether the store may hold `id`: every character is ASCII, so
// foldId() and SQLite's lower() agree on every build. Every store write point
// that sets an id or a cross-project id fold checks it. Empty passes: whether
// an id may be empty is the caller's question.
inline bool isAsciiId(const QString &id) {
    for (QChar c : id)
        if (c.unicode() > 0x7F)
            return false;
    return true;
}

// The one refusal text for a non-ASCII id, so every write point says the same.
inline QString nonAsciiIdError(const QString &id) {
    return QStringLiteral("id '%1' holds a non-ASCII character; the roadmap store "
                          "accepts only ASCII ids (ANTS-5304)").arg(id);
}

// Classify a roadmap document: "ants-v1" | "github-task-list" |
// "pass-headings". Answers "ants-v1" for input it does not recognise,
// INCLUDING an empty file — so a returned format is no evidence that anything
// was understood (ANTS-3757 § 2.3 relies on this and reports zero items).
//
// ANTS-3766 § 2.1.1 — `sawSignal` reports whether the answer rested on
// EVIDENCE. That the return value alone cannot say so is the whole reason this
// out-parameter exists: a genuine ants-v1 file and a file with no signal at all
// return the identical string, and the caller has to tell them apart to decide
// which sources may take part in the archive_format_mismatch comparison.
//
// `false` ONLY when the scan fell through EVERY classification signal to the
// default. Matching any one of them — the `<!-- ants-roadmap-format: 1 -->`
// marker, a GFM checkbox, an ants-v1 emoji bullet, a `#### Pass N` heading, a
// `- **Status**:` marker — sets it true, whatever is returned. Writing the
// predicate as "matched no bullet" instead would report *no evidence* for a
// bullet-less file that explicitly DECLARES its format, and § 2.1.1's
// inheritance rule would then override that declaration.
//
// Out-parameter rather than a wider return type: RoadmapDialog and
// parseBullets() ask only for the format, and nullptr is the whole cost of
// leaving them untouched.
//
// It examines at most kDetectorLineBudget NON-BLANK lines.
// RoadmapSource::kDetectorLineCap is defined from it, so the store path and
// the markdown path cut the head at the same place.
inline constexpr int kDetectorLineBudget = 300;
QString detectRoadmapFormat(const QStringList &lines, bool *sawSignal = nullptr);
// The ants-v1 format marker detectRoadmapFormat() looks for, and the one the
// render writes. kFormatMarkerName is its name alone: the render's head scans
// match it, so they count a marker of any version as present.
inline constexpr QLatin1String kFormatMarker("<!-- ants-roadmap-format: 1 -->");
inline constexpr QLatin1String kFormatMarkerName("ants-roadmap-format");

// ANTS-5638 — roadmap-format.md § 3.5.1's header id high-water mark. Here, in
// the reader's library, because both halves need it and neither can see the
// other's: the render (ants_roadmapstore_lib) writes the line and the
// migration's read half (ants_core_lib) reads it back.
//
// § 3.5.1's **Prefix** grammar: [A-Za-z0-9_-], 1-16 characters, a letter
// somewhere, not led by `_` or `-`. RoadmapFoldIn::isValidIdPrefix() asks this.
bool isIdPrefix(const QString &prefix);

// The prefix guessed from a project folder's name when nothing else names one:
// its first four letters, digits, `_` or `-` (a leading `_` or `-` skipped),
// uppercased. Other characters are dropped, so `PC Games` gives `PCGA`. A
// result isIdPrefix() refuses, such as `2026`, gives `ROOT`.
QString leafIdPrefix(const QString &leaf);

// `pairs` keys are prefixes or `<prefix>#S` synthesis keys. QMap's order is the
// line's order: QString compares UTF-16 code units, which for the ASCII the
// grammar admits is byte order. Empty in, empty out — no pair, no line.
QString formatIdHighWaterMark(const QMap<QString, qint64> &pairs);

struct IdHighWaterMark {
    bool present = false;   // a line opening with the mark's tag sits directly
                            // under the generated-file notice
    bool valid   = false;   // ...and it parsed; `pairs` is empty otherwise
    int  line    = 0;       // 1-based; 0 when !present
    QMap<QString, qint64> pairs;
};
// ANTS-4555 — the text that identifies a rendered file's generated notice
// (RoadmapRender::generatedNotice()), and how many opening lines every
// search for it, or for the format marker above it, reads.
inline constexpr QLatin1String kGeneratedNoticeTag("Generated from the Ants Terminal roadmap store");
inline constexpr int kGeneratedNoticeWindow = 6;
// ANTS-7417 (F171) — the index of the first of `lines`' opening
// kGeneratedNoticeWindow lines that contains `needle`, or -1. Every search of
// a file's head for the notice or the format marker asks this.
int headLineWith(const QStringList &lines, QLatin1String needle);
// Looks for the notice in the file's first kGeneratedNoticeWindow lines and
// reads the line after it.
IdHighWaterMark findIdHighWaterMark(const QStringList &lines);

// ANTS-3808 § 2.2 — the trailer matchers, asked rather than duplicated. INV-2
// is phrased as "RoadmapParse remains the only bullet grammar", and that is
// this namespace: a consumer that needs a trailer value calls in here instead
// of growing its own regex.
//
// Per key: the value as parseBullets() derives it (§ 2.2.1 pins each
// normalisation step), plus where the match sat and whether it began a line —
// its MATCH POSITION. Deliberately not called "provenance": the store already
// uses that word for per-field write origin, and one term with two meanings is
// how an implementer conflates them. The match position is not decoration —
// ANTS-3809's `body_shadowed` refusal has to name the shadowing sentence, and a
// bare value cannot answer "was this an un-anchored mid-prose match?".
struct TrailerMatch {
    QString value;         // empty when the key is absent
    // ANTS-4542 — `value` with code spans blanked, built by the same steps.
    // It exists because `value` stopped being a contiguous slice of `body`
    // when a WRAPPED value gained its continuation: callers that re-scanned
    // `masked.mid(offset, value.size())` were then reading a window of the
    // wrong length. Same string when the value did not wrap, so the
    // unwrapped path is byte-identical to what it was.
    QString maskedValue;
    // Index of the CAPTURE (`capturedStart(1)`) into `body`, in QString
    // positions — UTF-16 code units, NOT bytes. -1 when absent. Converting
    // this to a UTF-8 offset breaks ANTS-3809's sentence extraction on the
    // first non-ASCII bullet.
    int     offset   = -1;
    // True when the MATCH — `capturedStart(0)`, not `offset` — begins a line.
    //
    // The distinction is the whole field. Every one of the five patterns puts
    // literal text between the line start and group 1 (`^\s*Kind:\s*(…)`,
    // `Lanes:\s*(…)`), so computed off `offset` the field would be false on
    // essentially every key of every bullet.
    bool    anchored = false;
};
struct TrailerValues {
    TrailerMatch layman, kind, source;
    // `value` for these two is the text the split is applied TO: `lanes` is cut
    // at the next trailer key and at the end of its sentence, then trimmed;
    // `evidence` is trimmed and loses one trailing period. § 2.2.1 pins both.
    TrailerMatch lanes, evidence;
    QStringList  lanesList, evidenceList;   // the split forms parseBullets() assigns
};
// The kind vocabulary (ANTS-4086). It lives here rather than in the migrator
// because trailerValuesIn() applies it, and applying it there is what lets
// every consumer inherit the guard without threading a predicate through five
// call sites — one of which would eventually be missed.
//
// `mappedKind()` keys on a LOWERCASED value and returns "" when unmapped.
// `isRecognisedKind()` is the test trailerValuesIn() uses: canonical or
// mappable, after a trim and a fold.
const QSet<QString> &canonicalKinds();
QString mappedKind(const QString &lower);
bool isRecognisedKind(const QString &raw);

// The five trailer keys as they appear in `body`. parseBullets() assigns its
// own record fields from this call, so the equality INV-4 asserts holds by
// construction rather than by two implementations agreeing.
//
// ANTS-4086: `kind` is resolved against isRecognisedKind(); a capture that is
// not recognised is no candidate, so prose that wraps onto the label cannot
// displace a real declaration. When NO capture is recognised the last match is
// returned raw, so makeItem()'s unmapped branch still sees it.
TrailerValues trailerValuesIn(const QString &body);

// ANTS-8039 — the `Priority:` line `body` declares, the last where it has
// several. Only a line of its own counts, outside a code span or fence: the
// label, a digit 1 to 5, then the end, one full stop, or a dash and a reason.
// A severity word (`Priority: LOW`) is prose. Kept out of trailerFields(),
// whose keys are read anywhere in a sentence.
Priority priorityIn(const QString &body);
// `body` without the lines priorityIn() reads, nor blank lines left at its end.
// Nothing where such a line is directly followed by text that is not a trailer:
// that text may be the rest of a wrapped reason, or would run on into the line
// above.
std::optional<QString> withoutPriorityLines(const QString &body);

// ANTS-7400 — the five trailer columns, lowercased, in the order
// op:"amend_field" lists them. The one list of their names: amend_field's
// accepted fields and the continuation-stop keys both read it.
const QStringList &trailerFields();

// ANTS-4079 § 2.5 — the four authored link lines: `Splits-from:`,
// `Blocked-by:`, `Duplicate-of:`, `Supersedes:`, as `Key:` or `**Key:**` after
// indentation, or `- **Key**:` on pass-headings. A line is a link declaration
// only when its WHOLE value is a comma-separated list of id tokens, with at
// most one closing period. Anything else starting with the key — `Blocked-by:
// nothing.`, a value carrying a parenthetical, a list wrapped onto the next
// line — is prose and stays prose: the corpus holds such lines, and treating
// them as links would lift one line of a sentence out of its paragraph.
struct LinkLines {
    QMap<QString, QStringList> byType;   // relationship type -> ids, file order
    QString body;                        // the input with those lines removed
};
// `keepFirstLine` leaves line 0 alone: on a bullet it is the head line.
LinkLines extractLinkLines(const QString &body, bool keepFirstLine);
// True when any line of `text` is a link declaration by that test.
bool declaresLinkLine(const QString &text);
// `s` without a trailing caret anchor (`^vest-0042`) and the whitespace
// around it. The parser's one statement of the anchor grammar.
QString stripTrailingCaretAnchor(QString s);
// The body of a trailing caret anchor (`^vest-0042` gives `vest-0042`), or
// an empty string when the line ends in none. Same grammar as above.
QString extractCaretAnchor(const QString &line);

// The four link types in the order the render writes them, and each one's
// line key (`blocked-by` -> `Blocked-by`).
const QStringList &authoredLinkTypes();
QString linkKeyForType(const QString &type);

// ANTS-4079 § 2.6 — the two CONVERTED link types, read from the body lines that
// stay in it: every `Dependencies:` value (comma-separated, one closing period
// dropped, `none` meaning no dependency) and every `….md` path on a `Spec:`
// line. Both keys are read at a line start, plain or `**Key:**`.
struct ConvertedLinks {
    QStringList dependencies;
    QStringList specPaths;
};
ConvertedLinks convertedLinksIn(const QString &body);

// ANTS-3808 § 2.1 (ANTS-4506) — `body` with its TRAILING run of trailer-only
// lines removed: the block § 2.4's render appends, which the next parse would
// otherwise file back into the body. Owned here rather than at the migration's
// call site because INV-2 makes this namespace the only bullet grammar in
// `src/`. A line is dropped only when it is one whole trailer declaration AND
// the only LINE-INITIAL declaration of its key in `body` — that second
// condition is what stops a migrated item rewriting its own column (§ 2.3.1).
// Case-sensitive: these lines are the render's own output.
//
// ANTS-8039 — the render writes a `Priority:` line only for an item whose
// priority column is set, so only a caller holding that value strips one;
// otherwise the line is body text and ends the run.
enum class PriorityLines { Keep, Strip };
QString stripTrailingTrailerLines(const QString &body,
                                  PriorityLines priority = PriorityLines::Keep);

// ANTS-6640 — the one GFM table-cell spelling, shared by bundle_row's file
// writer, the store render and the migration's reader. A `|` is spelled `\|`
// and a `\` before a `\` or a `|` is doubled, so a cell holding `a\|b` keeps
// its backslash. Any other `\` stays single, so a lone one round-trips as
// written.
QString escapeTableCell(const QString &text);

// The inverse over one row: cells split on unescaped pipes, `\\` reads as `\`,
// `\|` as `|`, any other `\` is kept. The outer pipes are dropped and every
// cell is trimmed.
QStringList tableRowCells(const QString &line);

// Pure helper: parse `markdownText` into top-level status-emoji bullets.
// Dispatches on detectRoadmapFormat(). Result is read-only; used by the
// `roadmap-query` IPC verb to feed Claude a structured snapshot without
// re-burning the file content as tokens.
// ANTS-3771 — `fmt` is the project's DECLARED id format. The default argument
// keeps a caller that holds no project root (a fixture, an ad-hoc string)
// working, and it is the hazard INV-13 names: a caller that HOLDS a root and
// omits it reads that project's roadmap as undeclared, so one bullet resolves
// to two ids depending on which path reached it. Pass
// ProjectSettings::idFormatFor(root) wherever a root is in hand.
QVector<BulletRecord> parseBullets(const QString &markdownText,
                                   const IdFormat &fmt = {});

// ANTS-5086 — parseBullets() over lines the caller has already split on '\n'.
// The migration walk holds that split for its own pass, and handing it the
// text instead made a second full copy of every line: a quarter of the
// migration's peak heap. Not memoised; parseBullets() is this plus the memo.
QVector<BulletRecord> parseBulletLines(const QStringList &lines,
                                       const IdFormat &fmt = {});

// ANTS-5087 — drop this thread's parse memo, returning whether it held
// anything. parseBullets memoises the last document parsed on each thread, text
// and records both; on the GUI thread that is re-hit on every keystroke, and on
// a dispatch worker it is dead weight the moment the call returns. Call it where
// a thread's work ends, never between two parses that might repeat.
bool releaseParseMemo();

// ANTS-5087 — one `#### Pass` block's record, the pass-headings sibling of
// parseAntsV1Bullet() below and for the same caller: the store-built read seam,
// which renders one item and parses it back. Engaged only when the block yields
// exactly one record. The .cpp says why parseBullets() cannot do this job.
std::optional<BulletRecord> parsePassHeadingBlock(const QStringList &lines);

// ANTS-7417 (F149) — the one spelling of a pass designator,
// `<major><sep><minor>[<sep><SUB>]` with SUB letter-led alphanumeric, as regex
// text. Groups 1-3: major, minor, SUB. `sep` is regex text: `\.` in a
// heading or designator, `-` in a PASS- id.
QString passDesignatorRegex(QLatin1String sep);

// The pass-headings grammar, shared by this reader and PassHeadingWrite so a
// change lands in both.
// `#### Pass <major>.<minor>[.<sub>] (meta) <tail>`: groups 1-5 in that order.
const QRegularExpression &passHeadingPattern();
// A `- **Status**:` line: group 1 the marker through `:` and its spaces,
// group 2 the value.
const QRegularExpression &passStatusLinePattern();
// A Status value: group 1 a leading glyph run (✅, `**`), group 2 the keyword.
// ANTS-5761 — `in progress` is one keyword.
const QRegularExpression &passStatusValuePattern();
// ANTS-6215 — the keyword a Status value is classified on: group 2,
// simplified and lowercased, or, for a bare glyph (ANTS-2039), that glyph's
// passKeyword. Empty for a content-free value. The reader and the migration
// both call this, so they cannot disagree on which word was written.
QString passStatusKeywordIn(const QString &statusValue);
// ANTS-7272 — the Status line a pass block is classified on: the first line in
// [from, to) matching passStatusLinePattern() whose value passStatusKeywordIn()
// classifies, or -1. A content-free `- **Status**:` line is skipped. `to` < 0
// is lines.size(). The reader and every PassHeadingWrite writer call this.
int passClassifyingStatusLine(const QStringList &lines, int from = 0, int to = -1);
// The lifecycle word a pass Status keyword names, or an empty string when the
// reader does not name it and the block falls back to `planned`.
QString passKeywordStatus(const QString &keyword);
// A heading of level 1-4 closes a pass block; `#####` does not.
bool isPassBlockEnd(const QString &line);
// The index of the line that closes the pass block headed at `head`: the next
// isPassBlockEnd() line, or lines.size(). The reader and PassHeadingWrite
// both bound a block with this, so they read the same span.
int passBlockEnd(const QStringList &lines, int head);
// `PASS-<major>-<minor>[-<sub>]`, the id a pass heading synthesises.
QString passId(int major, int minor, const QString &sub);

// ANTS-3793 § 2.1.1 — the record parseBullets() would build for ONE ants-v1
// bullet, given exactly that bullet's text. The read seam's normative rule is
// "fill each record with what parseBullets() would assign if it parsed
// RoadmapRender::bulletText(item)", and this is the function that makes that
// literally true instead of approximately so: the store reader runs the same
// grammar rather than a second copy of it (ANTS-3808 INV-2).
//
// `bulletText` is one bullet: its `- <emoji> …` line plus any two-space-
// indented continuation lines. Trailing lines beyond the bullet are ignored.
//
// nullopt when the text is not an ants-v1 bullet — no `- `/`* ` marker, or no
// status emoji after it. The second case is load-bearing rather than defensive:
// a bullet with no status marker produces no record here, exactly as it
// produces none in a document walk. A `dropped` item renders as 🚫 (ANTS-4977)
// and stripInlineEmoji accepts it, so it does produce a record.
//
// Two groups of fields are NOT set, because a bullet in isolation cannot
// decide them and the caller can: `sectionHeading` / `sectionLevel` /
// `sectionSlug` (the document's, and the store walk's own — its slugger is
// stateful across sections), and `firstLine` / `lastLine` (a store has no
// lines, which is ANTS-3793 INV-2's one declared field difference). `anchor`
// is empty too, as parseBullets() leaves it on every ants-v1 bullet.
//
// ANTS-3771 — takes the declaration for symmetry with parseBullets() and so
// INV-6 is TESTABLE rather than asserted: the store path can be driven with a
// declaration in hand and shown to produce the same records. It cannot change
// them — this text is RoadmapRender::bulletText()'s output, which is ants-v1,
// so `gfmHere` is false and the branch the declaration governs never runs.
std::optional<BulletRecord> parseAntsV1Bullet(const QString &bulletText,
                                              const IdFormat &fmt = {});
// The same, given the bullet already split into lines (ANTS-6163).
std::optional<BulletRecord> parseAntsV1Bullet(const QStringList &lines,
                                              const IdFormat &fmt = {});

}  // namespace RoadmapParse
