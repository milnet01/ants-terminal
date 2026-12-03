#include "mcpprojection.h"
#include "regexharden.h"   // ANTS-6641 — QueryMatcher's Regex mode
#include <QRegularExpression>

#include <algorithm>
#include <atomic>
#include <optional>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QMutex>

namespace mcp {

// ANTS-2085 — see header. Read on every dispatch, written from the GUI
// thread (config load / Settings Apply); atomic so the cross-thread
// publish is a plain relaxed flag flip, no lock.
namespace {
std::atomic<bool> g_terseDefault{false};

// A refusal envelope: `ok` present and false. A missing `ok` is not one.
bool isRefusal(const QJsonObject &o) {
    return o.contains(QStringLiteral("ok")) && !o.value(QStringLiteral("ok")).toBool();
}

// The reply as a JSON object, or nothing. Every shaper below returns a
// reply that is not an object as it came.
std::optional<QJsonObject> replyObject(const QString &responseText) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(responseText.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return std::nullopt;
    return doc.object();
}
}  // namespace

void setTerseDefault(bool terse) {
    g_terseDefault.store(terse, std::memory_order_relaxed);
}

bool terseDefault() {
    return g_terseDefault.load(std::memory_order_relaxed);
}

// ANTS-3550 — the advisory-hint "already-taught" latch (see header). The enable
// flag is published cross-thread like g_terseDefault (GUI writes, dispatch
// reads) so it's atomic; the taught-set is mutated on the dispatch path and
// guarded by a mutex (a request may run concurrently with a sibling subagent's).
namespace {
std::atomic<bool> g_hintLatchEnabled{false};  // module default OFF (mirror terse)
QMutex g_hintLatchMutex;
QSet<QString> g_taughtHints;

// Test-and-set: true the FIRST time (tool, field) is seen while the latch is
// enabled, marking it taught; false on every repeat. Latch disabled → always
// true and records nothing, so appendReadHints emits exactly as pre-ANTS-3550.
bool claimHint(const QString &tool, const QString &field) {
    if (!g_hintLatchEnabled.load(std::memory_order_relaxed)) return true;
    const QString key = tool + QChar(u'\x1f') + field;  // unit-separator delim
    QMutexLocker lock(&g_hintLatchMutex);
    if (g_taughtHints.contains(key)) return false;
    g_taughtHints.insert(key);
    return true;
}
}  // namespace

void setHintLatchEnabled(bool enabled) {
    g_hintLatchEnabled.store(enabled, std::memory_order_relaxed);
}

bool hintLatchEnabled() {
    return g_hintLatchEnabled.load(std::memory_order_relaxed);
}

void resetHintLatch() {
    QMutexLocker lock(&g_hintLatchMutex);
    g_taughtHints.clear();
}

namespace {

// ANTS-4524 — the COMPACTION table. `fields=` used to share it and no longer
// does: it is honoured on every verb, declared on every schema, and gated by
// nothing (see the header). Compaction cannot follow it, because it has a
// DEFAULT — claude.mcp_terse_responses sets mcp::terseDefault() ON at startup
// — and a transform nobody asked for is what shipped ANTS-4673, folding away
// spec_lint's flag saying a check had never run.
//
// So one row per verb, and the row answers two questions:
//
//   membership     — the verb's own schema writes `compact`. An EXPLICIT
//                    compact is honoured on every verb, listed or not
//                    (ANTS-4659).
//   defaultCompact — an ABSENT `compact` falls back to mcp::terseDefault().
//                    isDefaultCompactTool. Do not answer it by copying the
//                    row above: a false/empty field a caller BRANCHES on
//                    (spec_lint's sections_checked, feedback_query's
//                    delta_present) must survive for a caller who never asked.
struct DispatchProjection {
    const char *tool;
    bool defaultCompact;
};

const DispatchProjection kDispatchProjection[] = {
    //  tool                  defaultCompact
    { "roadmap_query",          true  },
    { "changelog_query",        true  },  // ANTS-3533
    { "project_layout",         true  },
    { "file_outline",           true  },
    { "get_environment",        true  },
    { "tab_list",               true  },
    { "subsystem",              true  },
    { "git_state",              true  },
    { "read_log",               true  },  // ANTS-1855
    { "read_region",            true  },  // ANTS-2021
    { "codebase_index",         true  },  // ANTS-1637
    { "docs_index",             true  },  // ANTS-2139
    { "co_change_family",       true  },  // ANTS-3368
    { "model_switch_stats",     true  },  // ANTS-1735
    { "session_orient",         true  },  // ANTS-4523
    // ANTS-6871 — only a TRUE truncated/walk_capped means anything (walk_capped
    // brings walk_unreached and a hint with it), so folding the false pair
    // loses nothing a caller branches on.
    { "find_definition",        true  },
    // ANTS-4429 — a WRITE verb here is deliberate and safe: compaction runs
    // after the handler returns, so it narrows the REPORT and never the work.
    // isCompactDroppable keeps every number, so `items_inserted:0` survives.
    { "roadmap_migrate",        true  },
    // ANTS-4663 / ANTS-4673 — the row this table exists for. Compaction BY
    // DEFAULT no: the bulk is findings[], whose rows are live and which
    // compaction cannot touch, so the default saved almost nothing here while
    // folding away sections_checked/surfaces_checked:false — the fields that
    // say the check never ran. A caller who passes compact:true still gets it;
    // what is withdrawn is doing it to callers who did not ask.
    { "spec_lint",              false },
    // ANTS-4665 — the same shape. `delta_present:false` is the answer "nothing
    // is pending", and folding it away leaves that indistinguishable from a
    // field the caller forgot to read.
    { "feedback_query",         false },
    // ANTS-4826's sibling, ANTS-4858 — noticed independently by three
    // projects, and all three called the existing behaviour CORRECT:
    // `ignored_args` announced the drop, so nothing was silently lost and no
    // answer was wrong. What they were asking for is parity, since `compact`
    // reads as a dispatcher-wide convenience from the schema and this was the
    // one verb in its family that did not take it.
    //
    // Membership only. Compaction BY DEFAULT no, for the reason the two rows
    // above give: the bulk is findings[], whose rows compaction cannot touch,
    // and the envelope's zeroed counts and heading_sequence_suppressed are
    // exactly the shape ANTS-4673 folded away — a caller who did not ask must
    // keep them.
    { "doc_integrity",          false },
};

const DispatchProjection *lookupDispatchProjection(const QString &toolName) {
    for (const auto &row : kDispatchProjection)
        if (toolName == QLatin1String(row.tool)) return &row;
    return nullptr;
}

}  // namespace

bool isDefaultCompactTool(const QString &toolName) {
    const DispatchProjection *row = lookupDispatchProjection(toolName);
    return row && row->defaultCompact;
}

bool isDefaultCompactExemptCall(const QString &toolName, const QJsonObject &args) {
    return toolName == QLatin1String("changelog_query")
        && args.value(QStringLiteral("mode")).toString() == QLatin1String("lint");
}

bool wantsCompact(const QString &toolName, const QJsonObject &args) {
    const QJsonValue compactArg = args.value(QStringLiteral("compact"));
    if (compactArg.isBool()) return compactArg.toBool();
    return isDefaultCompactTool(toolName)
        && !isDefaultCompactExemptCall(toolName, args)
        && terseDefault();
}

// ANTS-2094 — offload-eligible read verbs (see header).
bool isOffloadEligible(const QString &toolName) {
    return toolName == QStringLiteral("get_scrollback")
        || toolName == QStringLiteral("get_text")
        || toolName == QStringLiteral("read_log")
        || toolName == QStringLiteral("read_region")
        // ANTS-2219 — read_regions: a 64-slice batch can be large; spill it
        // like any other read body, re-read verbatim via read_spill.
        || toolName == QStringLiteral("read_regions")
        || toolName == QStringLiteral("workspace_search")
        || toolName == QStringLiteral("codebase_index")
        || toolName == QStringLiteral("docs_index")
        || toolName == QStringLiteral("find_sources")
        || toolName == QStringLiteral("roadmap_query")
        || toolName == QStringLiteral("changelog_query")   // ANTS-3533
        // ANTS-2093 — project_query: a large snippet result spills like any
        // other read body (INV-9), re-read verbatim via read_spill.
        || toolName == QStringLiteral("project_query")
        // ANTS-6351 / ANTS-5292 — replies that grow with the project, each
        // measured over the threshold. docs/standards/mcp-tools.md step 5b.
        || toolName == QStringLiteral("source_scrapes")
        || toolName == QStringLiteral("comment_claims")
        || toolName == QStringLiteral("doc_lint")
        || toolName == QStringLiteral("doc_symbols")
        || toolName == QStringLiteral("doc_integrity")
        || toolName == QStringLiteral("duplicate_blocks")
        || toolName == QStringLiteral("trace")
        || toolName == QStringLiteral("find_caller")
        || toolName == QStringLiteral("subsystem");
}

// ANTS-2218 — read verbs that honour `raw:true` (see header). The content
// reads an agent edits from: a file slice (read_region / read_regions) or a
// code search (workspace_search). Kept == the advertised `raw` schema set so
// the contract has no hidden behaviour.
bool isRawEligible(const QString &toolName) {
    return toolName == QStringLiteral("read_region")
        || toolName == QStringLiteral("read_regions")
        || toolName == QStringLiteral("workspace_search")
        // ANTS-4365 — file_outline returns `header_doc` (and `signature`) as
        // file bytes, so it is a content read by exactly the test the other
        // three pass. Without the escape, a Markdown file whose header IS an
        // HTML comment — every `*_Ants_MCP_Feedback.md`, whose version marker
        // lives there — could not report its own first line truthfully, and a
        // caller building an Edit from `header_doc` wrote the mangled
        // spelling back and broke the marker the feedback verbs key on. That
        // is the hazard raw:true was added to read_region for.
        || toolName == QStringLiteral("file_outline");
}

QString projectFields(const QString &responseText, const QJsonArray &fields) {
    if (fields.isEmpty()) return responseText;

    const std::optional<QJsonObject> parsed = replyObject(responseText);
    if (!parsed) return responseText;
    const QJsonObject &src = *parsed;
    // The rules below are the header's contract; each id's commit holds its
    // reason. A 304 has no content to narrow, and a verb's own 304 never
    // reaches the dispatcher's skip (ANTS-4524).
    if (src.value(QStringLiteral("unchanged")).toBool()) return responseText;

    QJsonObject out;
    for (const QJsonValue &f : fields) {
        if (!f.isString()) continue;
        const QString name = f.toString();
        if (!name.isEmpty() && src.contains(name))
            out.insert(name, src.value(name));
    }
    // Read before `fields_unmatched` lands: "no requested field matched".
    const bool matchedNothing = out.isEmpty();
    QJsonArray unmatched;
    for (const QJsonValue &f : fields) {
        if (!f.isString()) continue;
        const QString name = f.toString();
        if (!name.isEmpty() && !src.contains(name)) unmatched.append(name);
    }
    const bool refusal = isRefusal(src);
    // Floor 1 — name the missing fields and the keys the envelope does carry,
    // so an absence or a misspelling can be read (ANTS-4567, ANTS-4930). Not
    // on a refusal, where every name is unmatched by construction (ANTS-4979).
    if (!unmatched.isEmpty() && !refusal) {
        out.insert(QStringLiteral("fields_unmatched"), unmatched);
        QStringList present = src.keys();
        present.sort();
        QJsonArray available;
        for (const QString &k : present) available.append(k);
        out.insert(QStringLiteral("fields_available"), available);
    }
    // Floor 2 — a reply where no requested field matched still carries `ok`;
    // a matched field already proves success (ANTS-4877).
    if (matchedNothing && src.contains(QStringLiteral("ok")))
        out.insert(QStringLiteral("ok"), src.value(QStringLiteral("ok")));
    // Floor 3 — a refusal keeps its error and retry hint (ANTS-2112).
    if (refusal) {
        for (const QString &key : {QStringLiteral("ok"), QStringLiteral("code"),
                                   QStringLiteral("error"),
                                   QStringLiteral("retry_after_ms")}) {
            if (src.contains(key)) out.insert(key, src.value(key));
        }
    }
    // Floor 4 — a diagnostic, and the datum it explains, outrank the caller's
    // narrowing (ANTS-4698).
    for (const QString &key : {QStringLiteral("warning"),
                               QStringLiteral("parseable_bullets")}) {
        if (src.contains(key)) out.insert(key, src.value(key));
    }
    return QString::fromUtf8(
        QJsonDocument(out).toJson(QJsonDocument::Compact));
}

namespace {

// ANTS-2086 — name the cheaper mode available on `tool`, given the args
// the caller actually sent (so the nudge isn't shown when they already
// use the lean path). Empty string = no leaner mode to suggest.
QString leanerModeHintFor(const QString &tool, const QJsonObject &args) {
    if (tool == QStringLiteral("roadmap_query")) {
        // ANTS-4382 — say nothing on a TARGETED fetch. On
        // `{ids:[…], include_body:true}` the hint below recommended
        // headline_only / status / section_index: all three discard the
        // bodies, which is the one thing the call explicitly opted into, and
        // two of them cannot combine with `ids` at all (bad_mode_combo). So on
        // that shape it partly recommended a refusal. Cosmetic on its own —
        // filed because a hint that contradicts the call's stated intent
        // trains a caller to stop reading hints, which costs more where they
        // are right. The nudge stays valuable on an untargeted list query,
        // where a caller may not know the lean modes exist.
        if (args.contains(QStringLiteral("id")) ||
            args.contains(QStringLiteral("ids")) ||
            args.value(QStringLiteral("include_body")).toBool()) {
            return QString();
        }
        const QString mode = args.value(QStringLiteral("mode")).toString();
        if (mode.isEmpty() || mode == QStringLiteral("bullets")) {
            if (args.value(QStringLiteral("status")).toString()
                    != QStringLiteral("active"))
                return QStringLiteral(
                    "pass mode=\"headline_only\" (id+status+headline) or "
                    "status=\"active\" / mode=\"section_index\" for a "
                    "much smaller payload");
            return QStringLiteral(
                "pass mode=\"headline_only\" for a ~10x smaller payload");
        }
        return QString();
    }
    if (tool == QStringLiteral("workspace_search"))
        // ANTS-3548 — long lines are clipped by default now (512 B), so
        // the remaining levers are a narrower search or a leaner row
        // shape; don't nudge max_match_bytes (already default-ON).
        return QStringLiteral(
            "pass a narrower lane=/glob= to cut the result set, or "
            "headline_only=/count_only=/files_only= for a leaner shape");
    if (tool == QStringLiteral("file_outline") &&
        !args.contains(QStringLiteral("filter")))
        return QStringLiteral(
            "pass filter=<substr> to scan only matching symbols");
    // Generic fallback: any verb the caller isn't yet narrowing (ANTS-1720
    // fields=). No tool-name gate since ANTS-4524 — every verb honours it, so
    // suggesting it on one and not another was the allowlist leaking into a
    // hint. appendReadHints still gates on a worthwhile body size.
    if (!args.contains(QStringLiteral("fields")))
        return QStringLiteral(
            "pass fields=[…] to return only the fields you need");
    return QString();
}

}  // namespace

QString appendReadHints(const QString &tool, const QJsonObject &args,
                        const QString &responseText, bool etagUnchanged) {
    // ANTS-2086 — the leaner-mode nudge only pays on a sizeable body.
    // ANTS-2180 — the etag-reuse nudge does NOT share that gate: a 304 on the
    // next call saves the FULL body regardless of how small THIS slice was,
    // and the highest-churn re-read targets (read_region / file_outline
    // symbol slices across an edit loop) are usually < 4 KiB. So parse every
    // non-304, non-fields, ok:true body and decide the two nudges
    // independently.
    constexpr int kLeanerThresholdBytes = 4096;  // leaner-nudge gate only
    if (etagUnchanged) return responseText;
    if (args.contains(QStringLiteral("fields"))) return responseText;
    const QByteArray utf8 = responseText.toUtf8();
    // ANTS-5072 — upper bound on the parse. Everything below parses the
    // whole body and re-serialises it, on the GUI thread, to decide whether
    // to add one advisory string; read_region and workspace_search allow
    // multi-MiB replies, so that cost is unbounded and paid per call. Both
    // nudges are advisory and emitted at most once per tool, which makes the
    // giant reply exactly the one not worth parsing for them. Skipping does
    // NOT burn the latch — claimHint is only reached on an emission — so a
    // later ordinary reply from the same tool still teaches the hint.
    constexpr int kMaxHintParseBytes = 256 * 1024;
    if (utf8.size() > kMaxHintParseBytes) return responseText;
    QJsonParseError pe{};
    const QJsonDocument d = QJsonDocument::fromJson(utf8, &pe);
    if (pe.error != QJsonParseError::NoError || !d.isObject())
        return responseText;
    QJsonObject env = d.object();
    if (!env.value(QStringLiteral("ok")).toBool()) return responseText;
    bool changed = false;
    // etag-reuse nudge — any body size (ANTS-2180). ANTS-3550 — claimHint
    // last (test-and-set) so it only marks taught when we'd actually emit.
    if (env.contains(QStringLiteral("etag")) &&
        !args.contains(QStringLiteral("etag_match")) &&
        !env.contains(QStringLiteral("next_call_hint")) &&
        claimHint(tool, QStringLiteral("next_call_hint"))) {
        env[QStringLiteral("next_call_hint")] = QStringLiteral(
            "pass etag_match=\"%1\" next call to skip an unchanged "
            "re-read (304 Not Modified)")
                .arg(env.value(QStringLiteral("etag")).toString());
        changed = true;
    }
    // leaner-mode nudge — only worth surfacing on a worthwhile body.
    if (utf8.size() >= kLeanerThresholdBytes &&
        !env.contains(QStringLiteral("leaner_call_hint"))) {
        const QString lean = leanerModeHintFor(tool, args);
        // ANTS-3550 — claimHint after !lean.isEmpty() so an absent leaner tip
        // never burns the latch slot; only a real emission marks it taught.
        if (!lean.isEmpty() &&
            claimHint(tool, QStringLiteral("leaner_call_hint"))) {
            env[QStringLiteral("leaner_call_hint")] = lean;
            changed = true;
        }
    }
    if (!changed) return responseText;
    return QString::fromUtf8(
        QJsonDocument(env).toJson(QJsonDocument::Compact));
}

// ANTS-2091 — keys kept at every level regardless of value. These are the
// fields callers branch on; a dropped `ok:false` / `found:false` would
// silently invert the result's meaning.
// ANTS-4692 — published on the header so the offload path uses this same
// predicate as its preserved-field floor. One definition, two callers, so
// compact mode and offload cannot drift apart on which fields invert a
// result's meaning when dropped.
bool isProtectedCompactKey(const QString &key) {
    // ANTS-4677 — a `*_checked:false` reports that a check DID NOT RUN, so
    // dropping it inverts the meaning exactly as a dropped `found:false`
    // would: the envelope then reads as a clean pass when nothing was
    // examined. Protected by SUFFIX rather than by name. ANTS-4673 named
    // spec_lint's sections_checked and surfaces_checked after that verb was
    // bitten; roadmap_query's `sync_checked` was already being dropped by the
    // same mechanism in every session, while its own schema tells callers to
    // branch on it. A name list needs each verb's author to remember this
    // one; a suffix does not.
    if (key.endsWith(QLatin1String("_checked"))) return true;
    // ANTS-4956 — the same class where the PAYLOAD is the false, rather than an
    // admission that nothing was examined. Two projects reported the same day
    // that roadmap_query's check_sync omits `file_in_sync` on the DRIFTED arm.
    // It does not: the verb sets it on both arms and this dropped it, because
    // claude.mcp_terse_responses DEFAULTS TRUE — so both were compacted without
    // passing `compact`, and correctly said they had not.
    //
    // The failure is self-concealing. `if (r.file_in_sync)` is right by
    // accident (undefined is falsy); `=== false` never fires and a presence
    // test reports the check as not run. The field's PRESENCE ends up encoding
    // the answer it exists to carry.
    //
    // Found by the same mechanism while verifying, and fixed here rather than
    // separately, because it is one defect: roadmap_migrate's `store_backed`
    // (ANTS-4490 — false says the project stays markdown-served, which is the
    // arm a caller acts on) and `markdown_rewritten` (ANTS-4482 — INV-11 makes
    // it ALWAYS false, so under the default it never shipped at all, and three
    // sessions had already read a byte-identical ROADMAP.md as a migration that
    // did not run).
    //
    // NAMED rather than matched, unlike the suffix above: these three share no
    // suffix and inventing one would be a rename in three verbs to serve this
    // list. The question to ask of a new flag is whether its FALSE is an answer
    // a caller acts on; if so it belongs here.
    if (key == QStringLiteral("file_in_sync")
        || key == QStringLiteral("store_backed")
        || key == QStringLiteral("markdown_rewritten")) return true;
    return key == QStringLiteral("ok")
        || key == QStringLiteral("code")
        || key == QStringLiteral("error")
        || key == QStringLiteral("etag")
        || key == QStringLiteral("found")
        || key == QStringLiteral("unchanged");
}

namespace {

// A value is "dead weight" when it equals its zero/default form: null,
// false, "", [], {}. Numbers (including 0) are kept — a 0 count is often
// load-bearing (flipped_count:0, files:0) and cheap.
bool isCompactDroppable(const QJsonValue &v) {
    switch (v.type()) {
    case QJsonValue::Null:   return true;
    case QJsonValue::Bool:   return v.toBool() == false;
    case QJsonValue::String: return v.toString().isEmpty();
    case QJsonValue::Array:  return v.toArray().isEmpty();
    case QJsonValue::Object: return v.toObject().isEmpty();
    default:                 return false;  // Double / Undefined
    }
}

QJsonValue compactValue(const QJsonValue &v);

QJsonObject compactObject(const QJsonObject &in) {  // NOLINT(misc-no-recursion): JSON nesting; QJsonDocument refuses more than 1024 levels
    QJsonObject out;
    for (auto it = in.begin(); it != in.end(); ++it) {
        const QString key = it.key();
        if (isProtectedCompactKey(key)) {
            out.insert(key, it.value());  // verbatim, never recursed/pruned
            continue;
        }
        const QJsonValue cv = compactValue(it.value());
        // Re-test after recursion: an object/array that became empty by
        // pruning its children is itself dead weight.
        if (!isCompactDroppable(cv)) out.insert(key, cv);
    }
    return out;
}

QJsonValue compactValue(const QJsonValue &v) {  // NOLINT(misc-no-recursion): JSON nesting; QJsonDocument refuses more than 1024 levels
    if (v.isObject()) return compactObject(v.toObject());
    if (v.isArray()) {
        QJsonArray out;
        const QJsonArray in = v.toArray();
        for (const QJsonValue &e : in) {
            // Recurse into element objects; scalars pass through (array
            // membership is itself meaningful — don't drop a `false`
            // element from a list of booleans).
            out.append(e.isObject() ? QJsonValue(compactObject(e.toObject()))
                                    : e);
        }
        return out;
    }
    return v;
}

}  // namespace

QString compactEnvelope(const QString &responseText) {
    const std::optional<QJsonObject> parsed = replyObject(responseText);
    if (!parsed) return responseText;
    return QString::fromUtf8(
        QJsonDocument(compactObject(*parsed)).toJson(QJsonDocument::Compact));
}

QString tabularize(const QString &responseText) {
    const std::optional<QJsonObject> parsed = replyObject(responseText);
    if (!parsed) return responseText;  // INV-6 — non-object floor
    const QJsonObject &src = *parsed;
    // INV-6 — never restructure a refusal envelope (ok present and false).
    if (isRefusal(src))
        return responseText;

    QJsonObject out = src;
    bool changed = false;
    for (auto it = src.constBegin(); it != src.constEnd(); ++it) {
        if (!it.value().isArray()) continue;
        const QJsonArray arr = it.value().toArray();
        // INV-2 — eligibility: ≥2 elements, every element a JSON object.
        if (arr.size() < 2) continue;
        bool allObjects = true;
        for (const QJsonValue &e : arr) {
            if (!e.isObject()) { allObjects = false; break; }
        }
        if (!allObjects) continue;

        // INV-7 / §2.3 step 2 — column set = union of element keys,
        // drained into a LEXICOGRAPHICALLY sorted list (a single
        // QJsonObject's keys are already sorted in Qt6, but the union
        // across elements only inherits that if the accumulator sorts).
        QSet<QString> colSet;
        for (const QJsonValue &e : arr) {
            const QJsonObject o = e.toObject();
            for (auto ko = o.constBegin(); ko != o.constEnd(); ++ko)
                colSet.insert(ko.key());
        }
        QStringList cols(colSet.constBegin(), colSet.constEnd());
        cols.sort();

        QJsonArray colsJson;
        for (const QString &c : cols) colsJson.append(c);

        // INV-3 — one row per element, value at its column index, `null`
        // where the element lacks that key (missing-key ⟺ explicit-null).
        // INV-5 — nested object/array cell values are carried verbatim.
        QJsonArray rows;
        for (const QJsonValue &e : arr) {
            const QJsonObject o = e.toObject();
            QJsonArray row;
            for (const QString &c : cols)
                row.append(o.contains(c) ? o.value(c) : QJsonValue());
            rows.append(row);
        }

        QJsonObject tab;
        tab.insert(QStringLiteral("__cols__"), colsJson);
        tab.insert(QStringLiteral("__rows__"), rows);

        // INV-4 — never costs bytes: emit the columnar form only when it
        // is strictly smaller (compact UTF-8) than the original array.
        const int origBytes =
            QJsonDocument(arr).toJson(QJsonDocument::Compact).size();
        const int tabBytes =
            QJsonDocument(tab).toJson(QJsonDocument::Compact).size();
        if (tabBytes < origBytes) {
            out.insert(it.key(), tab);
            changed = true;
        }
    }
    // INV-1 — inert when nothing eligible: byte-identical passthrough.
    if (!changed) return responseText;
    return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact));
}

namespace {

// universalDispatchArgs() — the args ignoredArgs accepts on EVERY verb, each
// for a stated reason.
// Every verb reads `caller_cwd`. `encoding` is applied by the
// dispatcher with no tool-name predicate (tabularize self-guards per array),
// so it is honoured wherever it is sent.
//
// `fields` (ANTS-4524) and `compact` (ANTS-4659) joined them: the dispatcher
// applies each for every verb and declares the property on every schema. The
// other two — offload, etag_match — are honoured only for the verbs on the
// dispatcher's allowlists, so they arrive per call as `honoured`.
bool isUniversalDispatchArg(const QString &key) {
    return universalDispatchArgs().contains(key);
}

}  // namespace

const QStringList &universalDispatchArgs() {
    static const QStringList args = {
        QStringLiteral("caller_cwd"), QStringLiteral("encoding"),
        QStringLiteral("fields"), QStringLiteral("compact")};
    return args;
}

QJsonObject coerceArgTypes(const QJsonObject &args, const QJsonObject &properties) {
    QJsonObject out = args;
    for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
        if (!it.value().isString()) continue;
        const QString text = it.value().toString();
        const QString type = properties.value(it.key()).toObject()
                                 .value(QStringLiteral("type")).toString();
        if (type == QLatin1String("integer")) {
            bool ok = false;
            const qlonglong n = text.toLongLong(&ok);
            if (ok) out[it.key()] = n;
        } else if (type == QLatin1String("number")) {
            bool ok = false;
            const double n = text.toDouble(&ok);
            if (ok) out[it.key()] = n;
        } else if (type == QLatin1String("boolean")) {
            if (text == QLatin1String("true")) out[it.key()] = true;
            else if (text == QLatin1String("false")) out[it.key()] = false;
        } else if (type == QLatin1String("array") || type == QLatin1String("object")) {
            const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8());
            if (type == QLatin1String("array") && doc.isArray()) out[it.key()] = doc.array();
            else if (type == QLatin1String("object") && doc.isObject()) out[it.key()] = doc.object();
        }
    }
    return out;
}

QStringList ignoredArgs(const QJsonObject &args, const QSet<QString> &known,
                        const QSet<QString> &honoured) {
    QStringList out;
    for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
        const QString &key = it.key();
        if (known.contains(key) || isUniversalDispatchArg(key) ||
            honoured.contains(key))
            continue;
        out.append(key);
    }
    out.sort();  // deterministic order for callers and the feature test
    return out;
}

bool bulletMatchesQuery(const QJsonObject &bullet, const QString &needle,
                        QueryMode mode) {
    return QueryMatcher(needle, mode).matchesBullet(bullet);
}

bool textMatchesQuery(const QString &hayRaw, const QString &needle,
                      QueryMode mode) {
    return QueryMatcher(needle, mode).matches(hayRaw);
}

QStringList QueryMatcher::bulletFields() {
    return {QStringLiteral("id (when it contains a space)"),
            QStringLiteral("headline"), QStringLiteral("headline_full"),
            QStringLiteral("body")};
}

bool QueryMatcher::matchesBullet(const QJsonObject &bullet) const {
    // headline + headline_full + body — the text surfaces the list emits.
    // headline_full is present only when a long headline was capped; absent
    // keys stringify to "" and drop out harmlessly. body is present at the
    // pre-pagination filter point (rcStripBodyFields runs post-slice), so
    // the match works even when include_body is false.
    //
    // ANTS-5257 — `id` too, but only when it contains whitespace. On a
    // github-task-list roadmap the bold title is parsed into `id`, so a bullet
    // could not be found by its own title. A real id never contains a space,
    // and searching one would make `query:"ants"` match every ANTS-NNNN item.
    const QString id = bullet.value(QStringLiteral("id")).toString();
    const bool idIsTitle =
        std::any_of(id.cbegin(), id.cend(), [](QChar c) { return c.isSpace(); });
    return matches(
        (idIsTitle ? id + QChar('\n') : QString()) +
        bullet.value(QStringLiteral("headline")).toString() + QChar('\n') +
        bullet.value(QStringLiteral("headline_full")).toString() +
        QChar('\n') + bullet.value(QStringLiteral("body")).toString());
}

bool QueryMatcher::matches(const QString &hayRaw) const {
    const QString hay = hayRaw.toLower();
    if (m_mode == QueryMode::Substring) return hay.contains(m_needleLower);
    // An invalid pattern matches NOTHING rather than everything: a typo that
    // returned every bullet would read as "the roadmap is entirely about X",
    // which is the more expensive wrong answer. The caller-facing refusal for
    // a malformed pattern is the verb's job, not this predicate's.
    if (!m_re.isValid()) return false;
    return m_re.match(hay).hasMatch();
}

// ANTS-5104 — the needle is lowercased and the pattern compiled HERE, once,
// rather than once per bullet: roadmap_query filters every bullet with the
// same query, and a caller's regex was recompiled for each of them.
QueryMatcher::QueryMatcher(const QString &needle, QueryMode mode)
    : m_mode(mode), m_needleLower(needle.toLower()) {
    if (mode == QueryMode::Substring) return;

    // ANTS-4367 — the two narrowing modes. Both are case-insensitive, like
    // the default: what they narrow is the BOUNDARY (or the pattern), never
    // the casing, and a caller reaching for whole_word to find "CI" still
    // wants the bullet that writes it "ci".
    //
    // A hyphenated occurrence (`CI-parity`) matches under WholeWord, because
    // `-` is a word boundary. That is correct and is the one case where the
    // rule looks wrong at a glance — the noise this exists to remove is
    // "decision" / "efficiency" / "precision" / "facing", where the term sits
    // INSIDE a word.
    // ANTS-6641 — a caller's own pattern takes PCRE2's match-step limit, so a
    // backtracking pattern aborts as a miss instead of hanging the verb.
    const QString pattern =
        (mode == QueryMode::WholeWord)
            ? QStringLiteral("\\b") + QRegularExpression::escape(needle) +
                  QStringLiteral("\\b")
            : ants::regex::hardenUserRegex(needle);
    m_re = QRegularExpression(pattern,
                              QRegularExpression::CaseInsensitiveOption);
    m_re.optimize();
}

}  // namespace mcp
