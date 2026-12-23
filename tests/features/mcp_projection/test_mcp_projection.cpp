// ANTS-1720 — feature-conformance test for MCP `fields=` response
// projection. Behavioural coverage of mcp::projectFields (pure, Qt6::Core)
// and of the compaction table (mcp::isDefaultCompactTool), plus source-scrapes of the dispatch ordering
// invariant and of `fields=`' universality in claudeintegration.cpp.
// See tests/features/mcp_projection/spec.md.

#include "mcpprojection.h"
#include "mcpquerymatch.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <iterator>  // std::size — INV-10 derives its count

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

namespace {

QJsonObject parse(const QString &s) {
    return QJsonDocument::fromJson(s.toUtf8()).object();
}

QJsonArray fields(std::initializer_list<const char *> names) {
    QJsonArray a;
    for (const char *n : names) a.append(QString::fromUtf8(n));
    return a;
}

const QString kBody = QStringLiteral(
    "{\"ok\":true,\"bullets\":[1,2,3],\"count\":3,"
    "\"path\":\"/x/ROADMAP.md\",\"etag\":\"abc123\"}");

}  // namespace

// INV-1 — empty fields returns the body unchanged, byte-for-byte.
TEST(McpProjection, Inv1EmptyFieldsPassthrough) {
    EXPECT_EQ(mcp::projectFields(kBody, QJsonArray{}), kBody);
}

// INV-2 — single field subset returns exactly that key, value verbatim.
TEST(McpProjection, Inv2SingleFieldSubset) {
    const QJsonObject o = parse(mcp::projectFields(kBody, fields({"bullets"})));
    EXPECT_EQ(o.size(), 1);
    ASSERT_TRUE(o.contains("bullets"));
    EXPECT_TRUE(o.value("bullets").isArray());
    EXPECT_EQ(o.value("bullets").toArray().size(), 3);
    // ANTS-2112 — the refusal floor adds no `ok` to a successful read.
    EXPECT_FALSE(o.contains("ok"));
}

// INV-3 — multi-field subset keeps only the named keys, verbatim.
TEST(McpProjection, Inv3MultiFieldSubset) {
    const QJsonObject o =
        parse(mcp::projectFields(kBody, fields({"ok", "count"})));
    EXPECT_EQ(o.size(), 2);
    EXPECT_TRUE(o.value("ok").toBool());
    EXPECT_EQ(o.value("count").toInt(), 3);
    EXPECT_FALSE(o.contains("bullets"));
}

// INV-4 — unknown field yields {}; known+unknown yields only the known.
TEST(McpProjection, Inv4UnknownFieldEmptyNotError) {
    // ANTS-4567 re-fixture. The contract is "not an error", and that is
    // unchanged; what moved is that the reply now SAYS which names it could
    // not find, because an all-unknown request used to return `{}` — the same
    // shape a correct request for entirely inapplicable fields returns, and a
    // caller could not tell those apart from a misspelling.
    const QJsonObject none =
        parse(mcp::projectFields(kBody, fields({"nonexistent"})));
    EXPECT_FALSE(none.contains(QStringLiteral("error")))
        << "an unknown name is still not an error";
    EXPECT_EQ(none.value(QStringLiteral("fields_unmatched")).toArray(),
              (QJsonArray{QStringLiteral("nonexistent")}))
        << "…and the reply names what it could not find";

    const QJsonObject o =
        parse(mcp::projectFields(kBody, fields({"count", "nope"})));
    EXPECT_EQ(o.value("count").toInt(), 3) << "the known field survives";
    EXPECT_EQ(o.value(QStringLiteral("fields_unmatched")).toArray(),
              (QJsonArray{QStringLiteral("nope")}))
        << "only the unmatched name is listed";

    // An exactly-matching request is byte-identical to before: the field is
    // emitted only when it says something.
    const QJsonObject exact =
        parse(mcp::projectFields(kBody, fields({"count"})));
    EXPECT_EQ(exact.size(), 1)
        << "a request that matches everything must not grow";
    EXPECT_FALSE(exact.contains(QStringLiteral("fields_unmatched")));
}

// ANTS-4979 — a refusal names no unmatched fields. feedback_query against a
// wrong path with a `fields` list returned code:"not_found" AND
// fields_unmatched listing every name passed, which pointed at the field
// names instead of at the missing file.
TEST(McpProjection, Ants4979RefusalListsNoUnmatchedFields) {
    const QString refusal = QStringLiteral(
        "{\"ok\":false,\"code\":\"not_found\",\"error\":\"no such file\"}");
    const QJsonObject o =
        parse(mcp::projectFields(refusal, fields({"delta", "mapped_ids"})));
    EXPECT_FALSE(o.contains(QStringLiteral("fields_unmatched")))
        << "no field can match on a refusal, so naming them all is noise";
    EXPECT_FALSE(o.contains(QStringLiteral("fields_available")));
    EXPECT_FALSE(o.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(o.value(QStringLiteral("code")).toString(),
              QStringLiteral("not_found"))
        << "the refusal floor still carries the real cause";

    // A success with the same unknown names still reports them.
    const QJsonObject ok =
        parse(mcp::projectFields(kBody, fields({"delta"})));
    EXPECT_EQ(ok.value(QStringLiteral("fields_unmatched")).toArray(),
              (QJsonArray{QStringLiteral("delta")}));
}

// ANTS-4877 — a success narrowed to nothing still says it succeeded.
TEST(McpProjection, AllUnmatchedSuccessKeepsOk) {
    // The defect: `{"fields_unmatched":["nope"]}` alone carries no `ok`, so a
    // caller cannot tell a working call whose names were all wrong from a call
    // that produced no envelope at all. Measured against read_spill.
    const QJsonObject none =
        parse(mcp::projectFields(kBody, fields({"nonexistent"})));
    ASSERT_TRUE(none.contains(QStringLiteral("ok")))
        << "an all-unmatched success must still say it succeeded";
    EXPECT_TRUE(none.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(none.value(QStringLiteral("fields_unmatched")).toArray(),
              (QJsonArray{QStringLiteral("nonexistent")}))
        << "and must still name what it could not find";

    // The floor is not a licence to re-add `ok` everywhere: a PARTIAL match
    // already proves the call succeeded, so it stays byte-identical.
    const QJsonObject partial =
        parse(mcp::projectFields(kBody, fields({"count", "nope"})));
    EXPECT_FALSE(partial.contains(QStringLiteral("ok")))
        << "a matched field is its own proof; do not add ok as well";

    // A caller who asks for `ok` by name gets it once, not twice.
    const QJsonObject asked =
        parse(mcp::projectFields(kBody, fields({"ok", "nope"})));
    EXPECT_TRUE(asked.value(QStringLiteral("ok")).toBool());
}

// INV-5 — non-string / empty entries are ignored, not faulted.
// ANTS-7816 — a name that is a key of a list's rows, not of the reply, is
// still unmatched, and a hint names the list it lives in. A name found
// nowhere gets no hint.
TEST(McpProjection, Ants7816RowKeyNamedInFieldsGetsAHint) {
    const QString body = QStringLiteral(
        "{\"ok\":true,\"count\":1,"
        "\"bullets\":[{\"id\":\"A-1\",\"headline\":\"h\"}]}");
    const QJsonObject o =
        parse(mcp::projectFields(body, fields({"id", "count", "nope", "id"})));
    EXPECT_EQ(o.value(QStringLiteral("count")).toInt(), 1);
    EXPECT_EQ(o.value(QStringLiteral("fields_unmatched")).toArray(),
              QJsonArray({QStringLiteral("id"), QStringLiteral("nope"), QStringLiteral("id")}));
    const QString hint = o.value(QStringLiteral("fields_hint")).toString();
    EXPECT_EQ(hint.count(QStringLiteral("id in bullets[]")), 1) << hint.toStdString();
    EXPECT_TRUE(hint.contains(QStringLiteral("id"))) << hint.toStdString();
    EXPECT_TRUE(hint.contains(QStringLiteral("bullets[]"))) << hint.toStdString();
    EXPECT_FALSE(hint.contains(QStringLiteral("nope"))) << hint.toStdString();

    const QJsonObject none = parse(mcp::projectFields(body, fields({"nope"})));
    EXPECT_FALSE(none.contains(QStringLiteral("fields_hint")));
}

// ANTS-7816 — compaction keeps an empty field the caller named in fields, so
// "empty" and "not in this reply" stay apart; an unnamed empty still goes.
TEST(McpProjection, Ants7816NamedEmptyFieldSurvivesCompaction) {
    const QString body = QStringLiteral(
        "{\"ok\":true,\"check_errors\":[],\"skipped\":[],\"note\":\"\","
        "\"stats\":{\"empty\":\"\"}}");
    const QJsonObject o =
        parse(mcp::compactEnvelope(body, fields({"check_errors", "stats", "check_errors"})));
    EXPECT_TRUE(o.value(QStringLiteral("check_errors")).isArray());
    // A named value comes back pruned: {} here, not {"empty":""}.
    EXPECT_EQ(o.value(QStringLiteral("stats")).toObject(), QJsonObject());
    EXPECT_TRUE(o.contains(QStringLiteral("stats")));
    EXPECT_FALSE(o.contains(QStringLiteral("skipped")));
    EXPECT_FALSE(o.contains(QStringLiteral("note")));
    // The dispatcher hands compaction the caller's fields.
    const std::string ci = ants_test::slurpClaudeIntegration();
    EXPECT_NE(ci.find("mcp::compactEnvelope(responseText, fieldsNamed)"),
              std::string::npos);
}

TEST(McpProjection, Inv5NonStringEntriesIgnored) {
    QJsonArray mixed;
    mixed.append(QStringLiteral("count"));
    mixed.append(42);                 // non-string
    mixed.append(QStringLiteral(""));  // empty
    const QJsonObject o = parse(mcp::projectFields(kBody, mixed));
    EXPECT_EQ(o.size(), 1);
    EXPECT_EQ(o.value("count").toInt(), 3);
}

// INV-6 — a non-object body passes through unchanged.
TEST(McpProjection, Inv6NonObjectPassthrough) {
    const QString raw = QStringLiteral("not json at all");
    EXPECT_EQ(mcp::projectFields(raw, fields({"x"})), raw);
    const QString arr = QStringLiteral("[1,2,3]");
    EXPECT_EQ(mcp::projectFields(arr, fields({"x"})), arr);
}

// INV-7 — etag survives only when explicitly requested (canonical body
// behaviour: the dispatch computes the etag pre-projection, so listing
// "etag" carries the same value a full call returns).
TEST(McpProjection, Inv7EtagRetainedOnlyWhenListed) {
    const QJsonObject without =
        parse(mcp::projectFields(kBody, fields({"bullets"})));
    EXPECT_FALSE(without.contains("etag"));

    const QJsonObject with =
        parse(mcp::projectFields(kBody, fields({"bullets", "etag"})));
    ASSERT_TRUE(with.contains("etag"));
    EXPECT_EQ(with.value("etag").toString(), QStringLiteral("abc123"));
}

// ANTS-2112 — a refusal envelope is never blanked by fields=. A narrowed
// read that hits a rate-limit / validation refusal carries its error in
// ok/code/error/retry_after_ms, none of which the caller's fields= names; the
// projection must still surface that floor so the model sees the error +
// retry hint instead of an empty {}.
TEST(McpProjection, Ants2112RefusalFloorSurvivesNarrowing) {
    const QString refusal = QStringLiteral(
        "{\"ok\":false,\"code\":\"rate_limited\","
        "\"error\":\"slow down\",\"retry_after_ms\":5000}");
    // Caller asked for an unrelated field that a refusal never carries.
    const QJsonObject o = parse(mcp::projectFields(refusal, fields({"bullets"})));
    EXPECT_FALSE(o.value("ok").toBool());
    EXPECT_EQ(o.value("code").toString(), QStringLiteral("rate_limited"));
    EXPECT_EQ(o.value("error").toString(), QStringLiteral("slow down"));
    EXPECT_EQ(o.value("retry_after_ms").toInt(), 5000);
    EXPECT_FALSE(o.contains("bullets"));
}

// The verbs in the compaction table, named ONCE. INV-11 asserts the ones
// exempt from the DEFAULT answer mcp::isDefaultCompactTool differently. An
// explicit `compact` is honoured on every verb (ANTS-4659,
// mcp_undeclared_args_refused INV-4).
//
// ANTS-4524 — this array used to be the `fields=` allowlist as well, and the
// two questions are no longer the same one. `fields=` is universal: gated by
// no predicate, declared on every schema by the tools/list injection, and
// asserted by Ants4524FieldsIsUniversal below. Compaction did not follow it
// because compaction has a DEFAULT, and a transform nobody asked for is what
// shipped ANTS-4673.
constexpr const char *kCompactArgTools[] = {
    "roadmap_query", "changelog_query", "project_layout", "file_outline",
    "get_environment", "tab_list", "subsystem", "git_state", "read_log",
    "model_switch_stats", "read_region", "codebase_index", "docs_index",
    "co_change_family", "session_orient",
    // ANTS-6871 — a one-symbol reply was three times the grep that finds it;
    // its false truncated/walk_capped flags carry no meaning a caller branches
    // on, since only their true values do.
    "find_definition",
    // ANTS-4429 — the migrate envelope is the largest a project-adoption
    // session sees, and none of it was narrowable. Measured on this project:
    // a no-op dry run returns ~25 KB, of which `notes` (~150 rows, mostly
    // per-id `field_conflict`) and `updated_items` (capped, truncated) are
    // the bulk — while the answer a caller wants is a handful of counters.
    // `additionalProperties:false` meant it could not even be asked for.
    "roadmap_migrate",
    // The two rows that answer the columns differently — see
    // kNoDefaultCompactTools.
    "spec_lint",
    "feedback_query",
    "doc_integrity",
    "doc_citations",
    "colony",
    "colony_spawn"};

// ANTS-4524 — the verbs on the list above that are NOT compacted by default.
// The table's whole purpose is that this set can differ from that one, so a
// test asserting it must name the difference rather than derive it.
// ANTS-4858 — doc_integrity joins them. Three projects reached for `compact`
// here out of habit; all three read the ignored_args reply as correct, so it
// is parity rather than a defect. Membership only: its zeroed counts and
// heading_sequence_suppressed are the shape ANTS-4673 folded away from a
// caller who never asked.
// ANTS-7819 — doc_citations joins doc_integrity, its sibling, for parity: a
// caller passing compact to the family's citation reader was refused by a
// client that checks the schema.
constexpr const char *kNoDefaultCompactTools[] = {"spec_lint", "feedback_query",
                                                  "doc_integrity", "doc_citations",
                                                  "colony", "colony_spawn"};

// INV-8 — `fields=` is UNIVERSAL: no allowlist, no predicate, and the verbs
// that were once outside the list are the proof. Behavioural half — the pure
// transform never asked which verb it was serving; the gate lived at the
// dispatch site, which Ants4524FieldsIsUniversal scrapes.
TEST(McpProjection, Inv8NoFieldsAllowlist) {
    // The verbs the old allowlist excluded by name. Narrowing works on their
    // envelopes exactly as on roadmap_query's, which is why gating it was
    // never about safety.
    const QString body = QStringLiteral(
        "{\"ok\":true,\"lines\":[\"a\"],\"count\":1}");
    const QJsonObject o = parse(mcp::projectFields(body, fields({"count"})));
    EXPECT_EQ(o.size(), 1);
    EXPECT_EQ(o.value("count").toInt(), 1);

    // And the predicate that used to gate it is gone rather than dormant: a
    // dormant one is what the next verb-author would reach for.
    QFile mp(QString::fromUtf8(SRC_MCPPROJECTION_CPP_PATH));
    ASSERT_TRUE(mp.open(QIODevice::ReadOnly));
    EXPECT_FALSE(mp.readAll().contains("isFieldProjectionTool"))
        << "the `fields=` allowlist must not come back — every verb honours it";
}

// ANTS-7991 — floors 3 and 4 copy their keys through the shared helper, not
// by hand.
TEST(McpProjection, Ants7991FloorsUseSharedPresentKeys) {
    QFile mp(QString::fromUtf8(SRC_MCPPROJECTION_CPP_PATH));
    ASSERT_TRUE(mp.open(QIODevice::ReadOnly));
    const QByteArray src = mp.readAll();
    EXPECT_TRUE(src.contains("jsonpresentkeys.h"));
    EXPECT_EQ(src.count("ants::copyPresentKeys("), 2);
    EXPECT_FALSE(src.contains("if (src.contains(key)) out.insert(key"))
        << "a floor copies its keys by hand again";
}

// ANTS-4524 — a 304 is never narrowed. The dispatcher skips projection on the
// CENTRAL etag short-circuit, but a verb carrying per-run measurements owns
// its own 304 (mcp-tools.md step 7, spec_conformance) and that one is
// invisible to the dispatcher. While `fields=` was allowlisted such a verb was
// told to decline the argument; there is nothing to decline now, so the floor
// has to be here.
TEST(McpProjection, Ants4524NeverNarrowsA304) {
    const QString body = QStringLiteral(
        "{\"ok\":true,\"unchanged\":true,\"etag\":\"abc\"}");
    EXPECT_EQ(mcp::projectFields(body, fields({"ok"})), body)
        << "narrowing a 304 drops the `unchanged` that IS the answer";
}

// INV-11 — the compaction table. Membership says an EXPLICIT `compact` is
// honoured; the column says whether an ABSENT one falls back to
// mcp::terseDefault(). `fields=` used to share this predicate, so a verb added
// for narrowing began compacting for every caller: that is how ANTS-4663
// shipped ANTS-4673.
TEST(McpProjection, Inv11CompactArgAndDefaultAreSeparate) {
    const auto exempt = [](const QString &tool) {
        for (const char *e : kNoDefaultCompactTools)
            if (tool == QString::fromUtf8(e)) return true;
        return false;
    };

    for (const char *t : kCompactArgTools) {
        const QString tool = QString::fromUtf8(t);
        EXPECT_EQ(mcp::isDefaultCompactTool(tool), !exempt(tool))
            << t << " answers the compaction column wrongly";
    }

    // The two answers must stay REAL rather than collapsing into one: at least
    // one verb declares `compact` and is still not compacted by default. If
    // none does, membership has silently become the default again.
    static_assert(std::size(kNoDefaultCompactTools) > 0,
                  "the split is only meaningful while some verb differs");
    for (const char *t : kNoDefaultCompactTools) {
        const QString tool = QString::fromUtf8(t);
        EXPECT_FALSE(mcp::isDefaultCompactTool(tool))
            << t << " must NOT be compacted for a caller who never asked: "
                    "its false/empty fields carry meaning a caller branches on";
    }

    for (const char *t : {"get_scrollback", ""}) {
        EXPECT_FALSE(mcp::isDefaultCompactTool(QString::fromUtf8(t)))
            << t << " is not in the table at all";
    }
}

// ANTS-4524 — and the dispatcher must consult the new answer, not the old one.
// ANTS-6850 — the decision lives in mcp::wantsCompact, which ants-mcpd shares.
TEST(McpProjection, Ants4524DispatchGatesTheDefaultSeparately) {
        const QByteArray s = QByteArray::fromStdString(ants_test::slurpClaudeIntegration());
    EXPECT_TRUE(s.contains("mcp::wantsCompact(toolName, argsObj)"))
        << "the dispatcher must take its compact decision from mcp::wantsCompact";
    mcp::setTerseDefault(true);
    EXPECT_TRUE(mcp::wantsCompact(QStringLiteral("changelog_query"), QJsonObject{}));
    for (const char *t : kNoDefaultCompactTools) {
        EXPECT_FALSE(mcp::wantsCompact(QString::fromUtf8(t), QJsonObject{}))
            << t << ": the terseDefault fallback must be gated on the compaction "
                    "answer, not on the `fields=` allowlist it used to share";
    }
    mcp::setTerseDefault(false);   // restore module default for siblings
}

// ANTS-5585 — INV-12. changelog_query is compacted by default, and its lint
// mode promises `findings` "always present, empty when clean". Compaction
// dropped the empty list (and the empty `counts`), so an MCP caller saw a clean
// check as a reply with no findings key at all. The exemption is per CALL: the
// verb's other modes keep the default, and an empty `findings` from any other
// verb is still dead weight (Ants4673KeepsDidNotRunFlags).
TEST(McpProjection, Ants5585LintCallIsNotCompactedByDefault) {
    const QString cq = QStringLiteral("changelog_query");
    QJsonObject lint;
    lint[QStringLiteral("mode")] = QStringLiteral("lint");
    QJsonObject entries;
    entries[QStringLiteral("mode")] = QStringLiteral("entries");

    EXPECT_TRUE(mcp::isDefaultCompactExemptCall(cq, lint))
        << "a lint call's empty findings list is its answer and must survive "
           "for a caller who never asked for compaction";
    EXPECT_FALSE(mcp::isDefaultCompactExemptCall(cq, entries))
        << "the other modes keep the default";
    EXPECT_FALSE(mcp::isDefaultCompactExemptCall(cq, QJsonObject{}))
        << "an absent mode is `entries`";
    EXPECT_FALSE(mcp::isDefaultCompactExemptCall(QStringLiteral("roadmap_query"), lint))
        << "the exemption names the verb, not the argument";
    EXPECT_TRUE(mcp::isDefaultCompactTool(cq))
        << "the verb itself stays on the default";
}

// ...and the dispatcher must consult it, beside the per-verb answer.
TEST(McpProjection, Ants5585DispatchConsultsTheCallExemption) {
    mcp::setTerseDefault(true);
    const QString cq = QStringLiteral("changelog_query");
    EXPECT_FALSE(mcp::wantsCompact(cq, QJsonObject{{QStringLiteral("mode"), QStringLiteral("lint")}}))
        << "the terseDefault fallback must skip a call the exemption names";
    EXPECT_TRUE(mcp::wantsCompact(cq, QJsonObject{{QStringLiteral("mode"), QStringLiteral("entries")}}));
    mcp::setTerseDefault(false);   // restore module default for siblings
}

// INV-9 — dispatch ordering: projectFields is called after
// applyEtagPattern and before wrapMcpData, and skipped on the etag
// short-circuit. Source-scrape (the dispatch path is GUI-coupled).
TEST(McpProjection, Inv9DispatchOrdering) {
    const QByteArray s = QByteArray::fromStdString(ants_test::slurpFunctionBody(
        ants_test::slurpClaudeIntegration(), "ClaudeIntegration::transformReply("));

    const int etag = s.indexOf("applyEtagPattern(");
    const int proj = s.indexOf("mcp::projectFields(");
    const int wrap = s.indexOf("wrapMcpData(toolName, responseText)");
    ASSERT_GT(etag, 0) << "applyEtagPattern call site not found";
    ASSERT_GT(proj, 0) << "mcp::projectFields call site not found";
    ASSERT_GT(wrap, 0) << "wrapMcpData call site not found";
    EXPECT_LT(etag, proj) << "projection must run after the etag step";
    EXPECT_LT(proj, wrap) << "projection must run before the wrap";

    // Guarded against the etag short-circuit so {ok,unchanged,etag} is
    // never narrowed.
    EXPECT_TRUE(s.contains("!etagUnchanged"))
        << "projection must be guarded by !etagUnchanged";

    // ANTS-4524 — and by NOTHING ELSE. The pure transform cannot tell whether
    // the dispatcher gates it, so without this the allowlist could come back
    // at the one site that decides, with every behavioural test still green.
    const int fv = s.indexOf("const QJsonValue fv =");
    ASSERT_GT(fv, 0) << "the `fields` argument read was not found";
    EXPECT_TRUE(s.mid(fv, proj - fv).contains("if (fv.isArray()"))
        << "a `fields` that is not an array must not reach the projection";
    const QByteArray guard = s.mid(fv - 90, 90);
    EXPECT_TRUE(guard.contains("!etagUnchanged"))
        << "expected the projection guard immediately above the argument read";
    EXPECT_FALSE(guard.contains("mcp::is"))
        << "the projection must not be gated on any tool-name predicate: "
           "every verb honours `fields=`";
}

// INV-10 — the schema declares `fields` on EVERY verb, because the dispatcher
// projects for every verb. ANTS-4624 is the reason this invariant exists at
// all: session_orient joined the old allowlist without the property, so the
// client had no type to marshal to, `fields` arrived as a string,
// `fv.isArray()` was false, and the narrowing was skipped in silence on the
// largest response in the session. Under ANTS-4524 the same gap is possible
// for ~150 verbs at once, so the declaration is injected in the tools/list
// loop rather than hand-written per verb — and asserted here.
TEST(McpProjection, Inv10SchemaDeclaresFieldsUniversally) {
        const QByteArray s = QByteArray::fromStdString(ants_test::slurpClaudeIntegration());
    EXPECT_TRUE(s.contains("QJsonObject makeFieldsProp()"))
        << "the shared `fields` schema fragment must be defined once";

    const int inject = s.indexOf("props[QStringLiteral(\"fields\")] = p;");
    ASSERT_GT(inject, 0)
        << "every verb's schema must have `fields` injected in the tools/list "
           "loop — a declared dispatcher behaviour no client can address is "
           "the ANTS-4624 defect at ~150x the scale";
    const int guard = s.lastIndexOf("!props.contains(QStringLiteral(\"fields\"))",
                                    inject);
    EXPECT_GT(guard, 0)
        << "the injection must skip a schema that declares its own `fields`, "
           "or the high-volume read verbs lose their full description";

    // Before the snapshot, or tool_info and the ignored_args cache serve a
    // schema the dispatcher does not honour.
    const int snapshot = s.indexOf("m_lastToolsList = tools;");
    ASSERT_GT(snapshot, 0) << "tools/list snapshot not found";
    EXPECT_LT(inject, snapshot)
        << "the injection must run before the snapshot tool_info serves";
}

// ───────────────────────────────────────────────────────────────────
// ANTS-2081 + ANTS-2086 — mcp::appendReadHints: etag-reuse + leaner-mode
// nudges on large successful read responses.
// ───────────────────────────────────────────────────────────────────

namespace {
QString bigBodyWithEtag() {
    QString filler;
    while (filler.size() < 5000) filler += QChar('x');
    return QStringLiteral("{\"ok\":true,\"etag\":\"abc123\",\"pad\":\"")
         + filler + QStringLiteral("\"}");
}
QString bigBodyNoEtag() {
    QString filler;
    while (filler.size() < 5000) filler += QChar('x');
    return QStringLiteral("{\"ok\":true,\"pad\":\"")
         + filler + QStringLiteral("\"}");
}
}  // namespace

// Large roadmap_query body gets BOTH the etag-reuse + leaner-mode nudges.
TEST(McpReadHints, Ants2081And2086RoadmapQueryLargeBody) {
    const QJsonObject o = parse(mcp::appendReadHints(
        QStringLiteral("roadmap_query"), QJsonObject{}, bigBodyWithEtag(),
        /*etagUnchanged=*/false));
    ASSERT_TRUE(o.contains("next_call_hint"));
    EXPECT_NE(o.value("next_call_hint").toString().indexOf("abc123"), -1);
    ASSERT_TRUE(o.contains("leaner_call_hint"));
    EXPECT_NE(o.value("leaner_call_hint").toString().indexOf("headline_only"),
              -1);
}

// Below the leaner-byte threshold AND no etag → untouched, byte-for-byte.
TEST(McpReadHints, Ants2086SmallBodyNoEtagUntouched) {
    const QString body =
        QStringLiteral("{\"ok\":true,\"count\":3}");
    EXPECT_EQ(mcp::appendReadHints(QStringLiteral("roadmap_query"),
                                   QJsonObject{}, body, false),
              body);
}

// ANTS-2180 — a small (< 4 KiB) etag-bearing body STILL gets the
// etag-reuse nudge (a 304 next call saves the full body regardless of
// this slice's size — the read_region / file_outline re-read loop), but
// NOT the leaner nudge, which keeps its worthwhile-body gate.
TEST(McpReadHints, Ants2180SmallEtagBodyGetsReuseHintOnly) {
    const QString body =
        QStringLiteral("{\"ok\":true,\"etag\":\"abc123\"}");
    const QJsonObject o = parse(mcp::appendReadHints(
        QStringLiteral("file_outline"), QJsonObject{}, body,
        /*etagUnchanged=*/false));
    ASSERT_TRUE(o.contains("next_call_hint"));
    EXPECT_NE(o.value("next_call_hint").toString().indexOf("abc123"), -1);
    EXPECT_FALSE(o.contains("leaner_call_hint"))
        << "the byte-gated leaner nudge must not fire on a small body";
}

// A 304 (etagUnchanged) never gets nudges.
TEST(McpReadHints, Ants2081NoHintsOn304) {
    const QString body = bigBodyWithEtag();
    EXPECT_EQ(mcp::appendReadHints(QStringLiteral("roadmap_query"),
                                   QJsonObject{}, body, /*etagUnchanged=*/true),
              body);
}

// A caller already narrowing with fields= is left alone.
TEST(McpReadHints, Ants2081NoHintsWhenFieldsPresent) {
    QJsonObject args;
    args["fields"] = QJsonArray{QStringLiteral("etag")};
    const QString body = bigBodyWithEtag();
    EXPECT_EQ(mcp::appendReadHints(QStringLiteral("roadmap_query"),
                                   args, body, false),
              body);
}

// Refusals (ok:false) are never nudged.
TEST(McpReadHints, Ants2086NoHintsOnRefusal) {
    QString filler;
    while (filler.size() < 5000) filler += QChar('x');
    const QString body = QStringLiteral("{\"ok\":false,\"error\":\"")
                       + filler + QStringLiteral("\"}");
    EXPECT_EQ(mcp::appendReadHints(QStringLiteral("roadmap_query"),
                                   QJsonObject{}, body, false),
              body);
}

// A caller already threading etag_match doesn't get the reuse nudge.
TEST(McpReadHints, Ants2081EtagMatchSuppressesReuseHint) {
    QJsonObject args;
    args["etag_match"] = QStringLiteral("old");
    const QJsonObject o = parse(mcp::appendReadHints(
        QStringLiteral("roadmap_query"), args, bigBodyWithEtag(), false));
    EXPECT_FALSE(o.contains("next_call_hint"));
}

// workspace_search names its own cheaper knob. ANTS-3548 made the
// max_match_bytes clip default-ON, so the hint no longer nudges it —
// the remaining levers are a narrower search / a leaner row shape.
TEST(McpReadHints, Ants2086WorkspaceSearchLeanerHint) {
    const QJsonObject o = parse(mcp::appendReadHints(
        QStringLiteral("workspace_search"), QJsonObject{}, bigBodyNoEtag(),
        false));
    ASSERT_TRUE(o.contains("leaner_call_hint"));
    EXPECT_NE(o.value("leaner_call_hint").toString().indexOf("narrower lane"),
              -1);
}

// roadmap_query already in a lean mode → no leaner nudge (etag hint only).
TEST(McpReadHints, Ants2086NoLeanerHintWhenAlreadyLean) {
    QJsonObject args;
    args["mode"] = QStringLiteral("headline_only");
    const QJsonObject o = parse(mcp::appendReadHints(
        QStringLiteral("roadmap_query"), args, bigBodyWithEtag(), false));
    EXPECT_FALSE(o.contains("leaner_call_hint"));
    EXPECT_TRUE(o.contains("next_call_hint"));
}

// ───────────────────────────────────────────────────────────────────
// ANTS-3550 — the advisory-hint "already-taught" latch. Once enabled, a
// (tool, hint-kind) pair emits its nudge once per process, then is
// suppressed. Module default OFF (existing McpReadHints tests above run
// with the latch off, so they see a hint on every call). The fixture's
// TearDown always restores the module default (OFF + empty set) so a
// failing assertion can't leak latch state into a sibling test.
// ───────────────────────────────────────────────────────────────────
namespace {
class McpHintLatch : public ::testing::Test {
protected:
    void SetUp() override { mcp::resetHintLatch(); }
    void TearDown() override {
        mcp::setHintLatchEnabled(false);
        mcp::resetHintLatch();
    }
};
}  // namespace

// Getter/setter round-trip; the module default is OFF (mirrors terseDefault).
TEST_F(McpHintLatch, Ants3550GetterSetterDefaultOff) {
    EXPECT_FALSE(mcp::hintLatchEnabled());  // OFF at rest (TearDown restores it)
    mcp::setHintLatchEnabled(true);
    EXPECT_TRUE(mcp::hintLatchEnabled());
    mcp::setHintLatchEnabled(false);
    EXPECT_FALSE(mcp::hintLatchEnabled());
}

// Enabled: the first emission of each kind passes, the identical repeat is
// dropped — and a body with both nudges suppressed returns unchanged.
TEST_F(McpHintLatch, Ants3550SuppressesRepeatWhenEnabled) {
    mcp::setHintLatchEnabled(true);
    const QJsonObject first = parse(mcp::appendReadHints(
        QStringLiteral("roadmap_query"), QJsonObject{}, bigBodyWithEtag(), false));
    ASSERT_TRUE(first.contains("next_call_hint"));
    ASSERT_TRUE(first.contains("leaner_call_hint"));
    const QJsonObject second = parse(mcp::appendReadHints(
        QStringLiteral("roadmap_query"), QJsonObject{}, bigBodyWithEtag(), false));
    EXPECT_FALSE(second.contains("next_call_hint"))
        << "the etag-reuse nudge must be taught once per process";
    EXPECT_FALSE(second.contains("leaner_call_hint"))
        << "the leaner nudge must be taught once per process";
}

// Keyed per (tool, kind): a DISTINCT verb's own nudge is never hidden by
// another verb having been taught — only exact (tool, kind) repeats drop.
TEST_F(McpHintLatch, Ants3550PerToolKeyingKeepsDistinctTip) {
    mcp::setHintLatchEnabled(true);
    // roadmap_query claims both its kinds.
    parse(mcp::appendReadHints(QStringLiteral("roadmap_query"), QJsonObject{},
                               bigBodyWithEtag(), false));
    // workspace_search's own (different) leaner tip still emits.
    const QJsonObject ws = parse(mcp::appendReadHints(
        QStringLiteral("workspace_search"), QJsonObject{}, bigBodyNoEtag(), false));
    ASSERT_TRUE(ws.contains("leaner_call_hint"));
    EXPECT_NE(ws.value("leaner_call_hint").toString().indexOf("narrower lane"),
              -1);
    // file_outline's etag-reuse nudge still emits (roadmap_query's claim is
    // its own key, not a global next_call_hint latch).
    const QString etagBody = QStringLiteral("{\"ok\":true,\"etag\":\"zzz\"}");
    const QJsonObject fo = parse(mcp::appendReadHints(
        QStringLiteral("file_outline"), QJsonObject{}, etagBody, false));
    EXPECT_TRUE(fo.contains("next_call_hint"));
}

// The two kinds latch independently: teaching next_call_hint for a tool does
// not consume that tool's leaner_call_hint slot.
TEST_F(McpHintLatch, Ants3550KindsLatchIndependently) {
    mcp::setHintLatchEnabled(true);
    // Small etag-only body: eligible for next_call_hint only (below the
    // leaner byte gate) → claims file_outline|next_call_hint.
    const QString small = QStringLiteral("{\"ok\":true,\"etag\":\"e1\"}");
    const QJsonObject a = parse(mcp::appendReadHints(
        QStringLiteral("file_outline"), QJsonObject{}, small, false));
    ASSERT_TRUE(a.contains("next_call_hint"));
    ASSERT_FALSE(a.contains("leaner_call_hint"));
    // A big file_outline body now: next_call_hint suppressed (already taught),
    // but leaner_call_hint is a fresh kind and still emits.
    const QJsonObject b = parse(mcp::appendReadHints(
        QStringLiteral("file_outline"), QJsonObject{}, bigBodyWithEtag(), false));
    EXPECT_FALSE(b.contains("next_call_hint")) << "next kind already taught";
    ASSERT_TRUE(b.contains("leaner_call_hint")) << "leaner kind is independent";
    EXPECT_NE(b.value("leaner_call_hint").toString().indexOf("filter="), -1);
}

// Disabled (module default): repeats are never suppressed — byte-for-byte the
// pre-ANTS-3550 behaviour.
TEST_F(McpHintLatch, Ants3550DisabledNeverSuppresses) {
    mcp::setHintLatchEnabled(false);
    const QJsonObject a = parse(mcp::appendReadHints(
        QStringLiteral("roadmap_query"), QJsonObject{}, bigBodyWithEtag(), false));
    const QJsonObject b = parse(mcp::appendReadHints(
        QStringLiteral("roadmap_query"), QJsonObject{}, bigBodyWithEtag(), false));
    EXPECT_TRUE(a.contains("next_call_hint"));
    EXPECT_TRUE(b.contains("next_call_hint")) << "latch off: no suppression";
    EXPECT_TRUE(a.contains("leaner_call_hint"));
    EXPECT_TRUE(b.contains("leaner_call_hint"));
}

// resetHintLatch() forgets the taught set, so the next call re-teaches.
TEST_F(McpHintLatch, Ants3550ResetReteaches) {
    mcp::setHintLatchEnabled(true);
    parse(mcp::appendReadHints(QStringLiteral("roadmap_query"), QJsonObject{},
                               bigBodyWithEtag(), false));
    const QJsonObject suppressed = parse(mcp::appendReadHints(
        QStringLiteral("roadmap_query"), QJsonObject{}, bigBodyWithEtag(), false));
    EXPECT_FALSE(suppressed.contains("next_call_hint"));
    mcp::resetHintLatch();
    const QJsonObject reTaught = parse(mcp::appendReadHints(
        QStringLiteral("roadmap_query"), QJsonObject{}, bigBodyWithEtag(), false));
    EXPECT_TRUE(reTaught.contains("next_call_hint")) << "reset must re-teach";
}

// Wiring: config exposes the off-switch key (default ON) and the app publishes
// it to the module flag at load / external reload.
TEST(McpHintLatchWiring, Ants3550ConfigAndAppPublish) {
    QFile cfg(QString::fromUtf8(SRC_CONFIG_CPP_PATH));
    ASSERT_TRUE(cfg.open(QIODevice::ReadOnly));
    const QByteArray c = cfg.readAll();
    EXPECT_TRUE(c.contains("value(\"claude.mcp_hint_latch\").toBool(true)"))
        << "config getter must expose claude.mcp_hint_latch defaulting true";
    const QByteArray m = QByteArray::fromStdString(ants_test::slurpMainWindow());
    ASSERT_FALSE(m.isEmpty());
    EXPECT_TRUE(m.contains("mcp::setHintLatchEnabled("))
        << "mainwindow must publish the latch flag";
    EXPECT_TRUE(m.contains("claudeMcpHintLatch()"))
        << "mainwindow must read the claude.mcp_hint_latch getter";
}

// ───────────────────────────────────────────────────────────────────
// ANTS-2091 — mcp::compactEnvelope: drop dead-weight fields, keep the
// protected branch-on keys, recurse.
// ───────────────────────────────────────────────────────────────────

// Dead-weight scalars/collections are dropped; live values are kept.
TEST(McpCompact, Ants2091DropsDeadWeightKeepsLive) {
    const QString body = QStringLiteral(
        "{\"ok\":true,\"truncated\":false,\"walk_capped\":false,"
        "\"scope\":\"\",\"skipped\":[],\"meta\":{},\"nullish\":null,"
        "\"count\":3,\"matches\":[1,2]}");
    const QJsonObject o = parse(mcp::compactEnvelope(body));
    EXPECT_TRUE(o.value("ok").toBool());
    EXPECT_EQ(o.value("count").toInt(), 3);
    EXPECT_EQ(o.value("matches").toArray().size(), 2);
    // All the dead weight is gone.
    for (const char *k : {"truncated", "walk_capped", "scope", "skipped",
                          "meta", "nullish"})
        EXPECT_FALSE(o.contains(k)) << k << " should be dropped";
}

// A numeric 0 is load-bearing and kept (flipped_count:0 etc.).
TEST(McpCompact, Ants2091KeepsZero) {
    const QJsonObject o =
        parse(mcp::compactEnvelope(QStringLiteral("{\"flipped_count\":0}")));
    ASSERT_TRUE(o.contains("flipped_count"));
    EXPECT_EQ(o.value("flipped_count").toInt(), 0);
}

// Protected keys survive at the top level even when false / empty.
TEST(McpCompact, Ants2091ProtectsBranchKeys) {
    const QString body = QStringLiteral(
        "{\"ok\":false,\"found\":false,\"unchanged\":false,"
        "\"code\":\"bad_args\",\"error\":\"\",\"etag\":\"\"}");
    const QJsonObject o = parse(mcp::compactEnvelope(body));
    ASSERT_TRUE(o.contains("ok"));
    EXPECT_FALSE(o.value("ok").toBool());
    ASSERT_TRUE(o.contains("found"));
    EXPECT_FALSE(o.value("found").toBool());
    EXPECT_TRUE(o.contains("unchanged"));
    EXPECT_EQ(o.value("code").toString(), QStringLiteral("bad_args"));
    // error/etag are protected even though empty (verbatim).
    EXPECT_TRUE(o.contains("error"));
    EXPECT_TRUE(o.contains("etag"));
}

// ANTS-4673 — a `*_checked:false` says the check DID NOT RUN, so dropping it
// inverts the result's meaning exactly as a dropped `found:false` would. It is
// the same class isProtectedCompactKey already exists for.
//
// Shipped as a regression by ANTS-4663 and predicted by ANTS-4524 before it.
// Adding spec_lint to the `fields=` allowlist bought narrowing, and the
// dispatcher gated COMPACTION on that same predicate — falling back to
// mcp::terseDefault(), which config defaults TRUE. So the verb was silently
// compacted for every caller, and spec_lint's own contract (ANTS-4373: treat a
// skipped run as SILENT about section structure, never as a clean structural
// result) was the casualty: sections_checked:false folded away and the envelope
// read as a clean pass.
//
// skipped[] is NOT an adequate fallback here: ANTS-4666 has it naming checks
// that demonstrably ran, so the array cannot stand in for the boolean.
TEST(McpCompact, Ants4673KeepsDidNotRunFlags) {
    const QString body = QStringLiteral(
        "{\"ok\":true,\"sections_checked\":false,\"surfaces_checked\":false,"
        "\"findings\":[],\"line_count\":40}");
    const QJsonObject o = parse(mcp::compactEnvelope(body));
    ASSERT_TRUE(o.contains("sections_checked"))
        << "sections_checked:false means the check did not run and must survive "
           "compaction; dropped, a skipped run is indistinguishable from a clean one";
    EXPECT_FALSE(o.value("sections_checked").toBool());
    ASSERT_TRUE(o.contains("surfaces_checked"))
        << "surfaces_checked:false must survive compaction for the same reason";
    EXPECT_FALSE(o.value("surfaces_checked").toBool());
    // Unrelated dead weight still folds — this is a targeted carve-out, not an
    // opt-out of compaction for the verb.
    EXPECT_FALSE(o.contains("findings")) << "an empty array is still dead weight";
    EXPECT_EQ(o.value("line_count").toInt(), 40) << "numbers are kept as before";
}

// ANTS-4677 — the same class, in a second verb, and already live rather than
// predicted. roadmap_query sets sync_checked:false to say NOBODY LOOKED, is on
// the compaction list, and its own schema tells callers to branch on that
// field — so every real session was having it dropped, and the answer read as
// a clean bill of health.
//
// ANTS-4673 fixed its instance by naming two keys. Protection is by SUFFIX so
// that the next verb to emit such a flag does not depend on its author
// remembering this list exists.
TEST(McpCompact, Ants4677ProtectsEveryCheckedSuffix) {
    const QString body = QStringLiteral(
        "{\"ok\":true,\"sync_checked\":false,\"bullets\":[],\"total\":3}");
    const QJsonObject o = parse(mcp::compactEnvelope(body));
    ASSERT_TRUE(o.contains("sync_checked"))
        << "sync_checked:false means nobody looked; dropped, it is "
           "indistinguishable from a checked-and-in-sync answer";
    EXPECT_FALSE(o.value("sync_checked").toBool());
    EXPECT_FALSE(o.contains("bullets")) << "an empty array is still dead weight";
    EXPECT_EQ(o.value("total").toInt(), 3);
}

// ANTS-4956 — the third instance of one class, and the first where the
// PAYLOAD is the false rather than a "nobody looked" admission.
//
// Reported independently by two projects on the same day, both saying
// check_sync omits file_in_sync on the DRIFTED arm. It does not: the verb sets
// it on both arms. Compaction drops it, because `false` is dead weight and this
// key was not protected — and claude.mcp_terse_responses DEFAULTS TRUE, so both
// reporters were compacted without passing `compact` and correctly said they
// had not.
//
// Self-concealing, which is why it survived: `if (r.file_in_sync)` gets the
// right answer by accident, since undefined is falsy. `=== false` never fires
// and `"file_in_sync" in r` says the check did not run. The field's PRESENCE
// ends up encoding the answer it is supposed to carry.
//
// The suffix rule cannot reach these three — they share no suffix — so they are
// named, and the comment on the list says what to ask of a new one.
TEST(McpCompact, Ants4956ProtectsBooleansWhoseFalseIsThePayload) {
    // file_in_sync — roadmap_query check_sync. The reported case.
    {
        const QString body = QStringLiteral(
            "{\"ok\":true,\"sync_checked\":true,\"file_in_sync\":false,"
            "\"drift_lines\":38}");
        const QJsonObject o = parse(mcp::compactEnvelope(body));
        ASSERT_TRUE(o.contains("file_in_sync"))
            << "the drifted arm is the arm the question is asked for";
        EXPECT_FALSE(o.value("file_in_sync").toBool());
        EXPECT_EQ(o.value("drift_lines").toInt(), 38);
    }

    // store_backed — roadmap_migrate. ANTS-4490 made it a field precisely so a
    // caller could branch instead of reading prose, and `false` is the answer
    // that changes what happens next: this project stays markdown-served.
    // markdown_rewritten — ANTS-4482, and worse: INV-11 makes it ALWAYS false,
    // so under the default it never appeared at all. Three sessions had already
    // read a byte-identical ROADMAP.md as a migration that did not run, which
    // is the exact misreading that field was added to prevent.
    {
        const QString body = QStringLiteral(
            "{\"ok\":true,\"store_backed\":false,\"markdown_rewritten\":false,"
            "\"items_inserted\":12}");
        const QJsonObject o = parse(mcp::compactEnvelope(body));
        ASSERT_TRUE(o.contains("store_backed"))
            << "false is the answer a caller acts on: still served from markdown";
        EXPECT_FALSE(o.value("store_backed").toBool());
        ASSERT_TRUE(o.contains("markdown_rewritten"))
            << "a constant false that is dropped is a field that never ships";
        EXPECT_FALSE(o.value("markdown_rewritten").toBool());
        EXPECT_EQ(o.value("items_inserted").toInt(), 12);
    }

    // Still a targeted carve-out. An ordinary false is dead weight and folds.
    {
        const QString body = QStringLiteral(
            "{\"ok\":true,\"file_in_sync\":true,\"truncated\":false,\"total\":3}");
        const QJsonObject o = parse(mcp::compactEnvelope(body));
        EXPECT_TRUE(o.value("file_in_sync").toBool());
        EXPECT_FALSE(o.contains("truncated"))
            << "protecting a named key must not turn compaction off";
        EXPECT_EQ(o.value("total").toInt(), 3);
    }
}

// Recurses into nested objects AND array elements; a child emptied by
// pruning is itself dropped.
TEST(McpCompact, Ants2091RecursesAndPrunesEmptiedChildren) {
    const QString body = QStringLiteral(
        "{\"ok\":true,"
        "\"bullets\":[{\"id\":\"A-1\",\"kind\":\"\",\"lanes\":[]},"
        "             {\"id\":\"A-2\",\"kind\":\"fix\",\"lanes\":[]}],"
        "\"deep\":{\"a\":false,\"b\":\"\"}}");
    const QJsonObject o = parse(mcp::compactEnvelope(body));
    // deep became empty after pruning → dropped entirely.
    EXPECT_FALSE(o.contains("deep"));
    const QJsonArray b = o.value("bullets").toArray();
    ASSERT_EQ(b.size(), 2);
    const QJsonObject b0 = b.at(0).toObject();
    EXPECT_EQ(b0.value("id").toString(), QStringLiteral("A-1"));
    EXPECT_FALSE(b0.contains("kind"));   // "" dropped
    EXPECT_FALSE(b0.contains("lanes"));  // [] dropped
    const QJsonObject b1 = b.at(1).toObject();
    EXPECT_EQ(b1.value("kind").toString(), QStringLiteral("fix"));
}

// A scalar array (e.g. a list of booleans) is preserved element-for-element
// — array membership is meaningful, so a `false` element is NOT dropped.
TEST(McpCompact, Ants2091KeepsScalarArrayElements) {
    const QJsonObject o = parse(mcp::compactEnvelope(
        QStringLiteral("{\"flags\":[true,false,true]}")));
    ASSERT_TRUE(o.contains("flags"));
    EXPECT_EQ(o.value("flags").toArray().size(), 3);
}

// Non-object body passes through unchanged.
TEST(McpCompact, Ants2091NonObjectPassthrough) {
    const QString raw = QStringLiteral("not json");
    EXPECT_EQ(mcp::compactEnvelope(raw), raw);
    const QString arr = QStringLiteral("[1,2,3]");
    EXPECT_EQ(mcp::compactEnvelope(arr), arr);
}

// Dispatch wiring: compactEnvelope runs after fields= projection, gated on
// the allowlist + the compact arg, and each in-scope tool declares the prop.
TEST(McpCompact, Ants2091DispatchAndSchemaWiring) {
        const QByteArray s = QByteArray::fromStdString(ants_test::slurpClaudeIntegration());
    const QByteArray reply = QByteArray::fromStdString(ants_test::slurpFunctionBody(
        s.toStdString(), "ClaudeIntegration::transformReply("));
    const int proj = reply.indexOf("mcp::projectFields(");
    const int comp = reply.indexOf("mcp::compactEnvelope(");
    EXPECT_GT(proj, 0) << "projectFields call site not found";
    EXPECT_GT(comp, 0) << "compactEnvelope dispatch call site not found";
    EXPECT_LT(proj, comp) << "compaction must run after fields= projection";
    EXPECT_TRUE(s.contains("mcp::wantsCompact(toolName, argsObj)"))
        << "compaction must be decided by mcp::wantsCompact";
    // An explicit compact wins either way, on any verb (ANTS-4659).
    EXPECT_TRUE(mcp::wantsCompact(QStringLiteral("get_scrollback"),
                                  QJsonObject{{QStringLiteral("compact"), true}}))
        << "compaction must read the compact arg";
    mcp::setTerseDefault(true);
    EXPECT_FALSE(mcp::wantsCompact(QStringLiteral("changelog_query"),
                                   QJsonObject{{QStringLiteral("compact"), false}}));
    mcp::setTerseDefault(false);   // restore module default for siblings
    // ANTS-2085 — when the compact arg is absent the dispatcher falls back
    // to the session/user terse default.
    EXPECT_FALSE(mcp::wantsCompact(QStringLiteral("changelog_query"), QJsonObject{}))
        << "an absent compact falls back to mcp::terseDefault()";
    // ANTS-4657 — one `compact` schema declaration per verb that honours the
    // argument. The count is derived from kCompactArgTools, so a declaration
    // outside that list fails here; Ants4657EveryCompactArgToolDeclaresIt
    // below names any listed verb whose schema lacks one.
    int count = 0, idx = 0;
    const QByteArray needle = "makeCompactProp();";
    while ((idx = s.indexOf(needle, idx)) != -1) { ++count; idx += needle.size(); }
    EXPECT_EQ(count, static_cast<int>(std::size(kCompactArgTools)))
        << "expected one makeCompactProp() call site per kCompactArgTools "
           "entry, got " << count;
}

// ───────────────────────────────────────────────────────────────────
// ANTS-2085 — terse-by-default flag. setTerseDefault/terseDefault is the
// process-global the dispatcher reads when a call omits `compact`. The
// behaviour (compactEnvelope applied on the fallback) is covered by the
// McpCompact transform tests above + the dispatch-wiring grep; here we
// pin the getter/setter contract and the default.
// ───────────────────────────────────────────────────────────────────
TEST(McpTerseDefault, Ants2085GetterSetterRoundTrips) {
    // Module default is false (conservative for direct library/test use;
    // the application turns it on via the claude.mcp_terse_responses config
    // key, default true).
    EXPECT_FALSE(mcp::terseDefault());
    mcp::setTerseDefault(true);
    EXPECT_TRUE(mcp::terseDefault());
    mcp::setTerseDefault(false);
    EXPECT_FALSE(mcp::terseDefault());   // restore module default for siblings
}

// ───────────────────────────────────────────────────────────────────
// ANTS-3532 — "auto-compact large replies by default" is DELIVERED by
// ANTS-2085's terse-default path, NOT by a separate config key (the
// roadmap item predated ANTS-2085 and its premise — "compact is opt-in
// per call" — was already stale). These guards lock in the three
// load-bearing facts that make the saving default-ON, so a future edit
// can't silently disable it:
//   (1) the config key defaults to true,
//   (2) startup publishes it into the dispatch-read global, and
//   (3) compaction is ordered BEFORE the offload/spill step (so a body
//       that compacts under the spill threshold skips the round-trip).
// ANTS-3532 closed as satisfied-by-ANTS-2085; see the ROADMAP note.
// ───────────────────────────────────────────────────────────────────
TEST(McpTerseDefault, Ants3532DefaultOnAndOrderedBeforeOffload) {
    // (1) claude.mcp_terse_responses defaults to true — the source of the
    // default-ON compaction. If this flips, every session loses the
    // no-opt-in saving with no other test catching it.
    QFile cfg(QString::fromUtf8(SRC_CONFIG_CPP_PATH));
    ASSERT_TRUE(cfg.open(QIODevice::ReadOnly));
    const QByteArray cfgSrc = cfg.readAll();
    EXPECT_TRUE(cfgSrc.contains(
        "m_data.value(\"claude.mcp_terse_responses\").toBool(true)"))
        << "claude.mcp_terse_responses must default to true — default-ON "
           "compaction (ANTS-3532's goal) depends on it";

    // (2) startup wires the config value into mcp::setTerseDefault so the
    // dispatch-read process-global reflects it.
    const QByteArray mwSrc = QByteArray::fromStdString(ants_test::slurpMainWindow());
    ASSERT_FALSE(mwSrc.isEmpty());
    EXPECT_TRUE(mwSrc.contains(
        "setTerseDefault(m_config.claudeMcpTerseResponses())"))
        << "startup must publish the terse-default config into the "
           "dispatch-read global";

    // (3) compaction runs BEFORE the offload/spill step: a body that
    // compacts under the spill threshold skips the read_spill round-trip
    // (ANTS-3532's ordering requirement — already satisfied).
        const QByteArray ciSrc = QByteArray::fromStdString(ants_test::slurpClaudeIntegration());
    const int comp = ciSrc.indexOf("mcp::compactEnvelope(");
    const int offl = ciSrc.indexOf("mcp::offloadBody(");
    ASSERT_GT(comp, 0) << "compactEnvelope dispatch call site not found";
    ASSERT_GT(offl, 0) << "offloadBody dispatch call site not found";
    EXPECT_LT(comp, offl)
        << "compaction must run before offload so a compacted body can "
           "skip the spill round-trip";
}

// ───────────────────────────────────────────────────────────────────
// ANTS-2090 — mcp::tabularize: pack homogeneous top-level arrays-of-objects
// into a columnar {__cols__, __rows__} form. See docs/specs/ANTS-2090-tabular-columnar-encoding-homogeneous.md.
// ───────────────────────────────────────────────────────────────────

namespace {

// Decode a tabularized field back to the array of objects (the consuming
// session's recipe): zip __cols__ with each __rows__ entry; a null cell
// means the key was absent on that element (missing-key ⟺ null — INV-3).
QJsonArray detabularize(const QJsonObject &tab) {
    const QJsonArray cols = tab.value("__cols__").toArray();
    const QJsonArray rows = tab.value("__rows__").toArray();
    QJsonArray out;
    for (const QJsonValue &rv : rows) {
        const QJsonArray row = rv.toArray();
        QJsonObject o;
        for (int i = 0; i < cols.size(); ++i) {
            const QJsonValue cell = row.at(i);
            if (!cell.isNull()) o.insert(cols.at(i).toString(), cell);
        }
        out.append(o);
    }
    return out;
}

// A roadmap-ish envelope of `n` bullet objects with longish, repeated keys
// (so the columnar header is amortised and the form is strictly smaller).
QString bulletBody(int n) {
    QJsonArray bullets;
    for (int i = 0; i < n; ++i) {
        QJsonObject b;
        b["headline_oneline"] = QStringLiteral("bullet number %1").arg(i);
        b["id"] = QStringLiteral("ANTS-%1").arg(2000 + i);
        b["section_slug"] = QStringLiteral("some-section-slug");
        b["status"] = QStringLiteral("📋");
        bullets.append(b);
    }
    QJsonObject env;
    env["ok"] = true;
    env["bullets"] = bullets;
    env["count"] = n;
    return QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
}

}  // namespace

// INV-2/INV-3 — an eligible homogeneous array becomes columnar, and zipping
// __cols__ with __rows__ reconstructs the original array (length-preserving:
// __rows__.length == element count, and the sibling `count` stays consistent).
TEST(McpTabular, Ants2090TransformAndRoundTrip) {
    const QJsonObject before = parse(bulletBody(5));
    const QJsonObject o = parse(mcp::tabularize(bulletBody(5)));

    // The array field is now an object carrying the columnar discriminators.
    ASSERT_TRUE(o.value("bullets").isObject());
    const QJsonObject tab = o.value("bullets").toObject();
    ASSERT_TRUE(tab.contains("__cols__"));
    ASSERT_TRUE(tab.contains("__rows__"));
    EXPECT_EQ(tab.value("__rows__").toArray().size(), 5);
    EXPECT_EQ(o.value("count").toInt(), 5);
    EXPECT_EQ(o.value("count").toInt(), tab.value("__rows__").toArray().size());
    // Scalars untouched.
    EXPECT_TRUE(o.value("ok").toBool());

    // Round-trip equals the original parsed array, element order preserved.
    EXPECT_EQ(detabularize(tab), before.value("bullets").toArray());
}

// INV-2 — ineligible top-level arrays are left unchanged: empty, single
// element, a scalar array, and an array with a non-object element.
TEST(McpTabular, Ants2090EligibilitySkips) {
    for (const char *body : {
             "{\"ok\":true,\"a\":[]}",                       // empty
             "{\"ok\":true,\"a\":[{\"id\":\"x\",\"k\":1}]}", // single element
             "{\"ok\":true,\"a\":[1,2,3]}",                  // scalars
             "{\"ok\":true,\"a\":[{\"id\":1},[9,9]]}"}) {     // a non-object elem
        const QString s = QString::fromUtf8(body);
        EXPECT_EQ(mcp::tabularize(s), s) << "should be inert on: " << body;
    }
}

// INV-4 — never costs bytes: a 2-element array of disjoint short keys does
// not shrink in columnar form, so the original array is kept verbatim.
TEST(McpTabular, Ants2090NeverCostsBytes) {
    const QString s = QStringLiteral("{\"ok\":true,\"a\":[{\"x\":1},{\"y\":2}]}");
    EXPECT_EQ(mcp::tabularize(s), s);
}

// INV-5 — nested object/array cell values are carried verbatim into the row.
TEST(McpTabular, Ants2090NestedValuesPreserved) {
    QJsonArray rows;
    for (int i = 0; i < 4; ++i) {
        QJsonObject b;
        b["id"] = QStringLiteral("ANTS-%1").arg(i);
        b["lanes"] = QJsonArray{QStringLiteral("core"), QStringLiteral("vt")};
        b["headline_oneline"] = QStringLiteral("a fairly long headline here");
        rows.append(b);
    }
    QJsonObject env; env["ok"] = true; env["bullets"] = rows;
    const QString s =
        QString::fromUtf8(QJsonDocument(env).toJson(QJsonDocument::Compact));
    const QJsonObject o = parse(mcp::tabularize(s));
    ASSERT_TRUE(o.value("bullets").isObject());
    const QJsonArray back = detabularize(o.value("bullets").toObject());
    ASSERT_EQ(back.size(), 4);
    EXPECT_EQ(back.at(0).toObject().value("lanes").toArray().size(), 2);
    EXPECT_EQ(back, rows);  // full nested fidelity
}

// INV-6 — refusal (ok:false) and non-object bodies are returned unchanged.
TEST(McpTabular, Ants2090RefusalAndNonObjectFloor) {
    const QString refusal = QStringLiteral(
        "{\"ok\":false,\"code\":\"bad_args\","
        "\"items\":[{\"a\":1,\"b\":2},{\"a\":3,\"b\":4}]}");
    EXPECT_EQ(mcp::tabularize(refusal), refusal);
    const QString raw = QStringLiteral("not json at all");
    EXPECT_EQ(mcp::tabularize(raw), raw);
    const QString arr = QStringLiteral("[{\"a\":1},{\"a\":2}]");
    EXPECT_EQ(mcp::tabularize(arr), arr);  // top-level array is not an object
}

// INV-7 — determinism + lexicographic __cols__ independent of element order.
// The first element introduces keys out of alphabetical order, so a naive
// first-seen accumulator would differ from the sorted union.
TEST(McpTabular, Ants2090DeterministicLexicographicColumns) {
    // Long keys so the columnar form actually shrinks (and INV-4 lets it pass).
    const QString s = QStringLiteral(
        "{\"rows\":["
        "{\"zeta_field\":\"v1\",\"alpha_field\":\"v2\",\"middle_field\":\"v3\"},"
        "{\"zeta_field\":\"v4\",\"alpha_field\":\"v5\",\"middle_field\":\"v6\"},"
        "{\"zeta_field\":\"v7\",\"alpha_field\":\"v8\",\"middle_field\":\"v9\"}]}");
    const QString a = mcp::tabularize(s);
    const QString b = mcp::tabularize(s);
    EXPECT_EQ(a, b) << "identical input must yield byte-identical output";
    const QJsonObject tab = parse(a).value("rows").toObject();
    const QJsonArray cols = tab.value("__cols__").toArray();
    ASSERT_EQ(cols.size(), 3);
    EXPECT_EQ(cols.at(0).toString(), QStringLiteral("alpha_field"));
    EXPECT_EQ(cols.at(1).toString(), QStringLiteral("middle_field"));
    EXPECT_EQ(cols.at(2).toString(), QStringLiteral("zeta_field"));
}

// INV-3 — missing-key ⟺ explicit-null: an element missing a key and one
// carrying an explicit null decode identically. The union column gets a null
// cell for the missing key; both reconstruct to "key absent" on decode.
TEST(McpTabular, Ants2090MissingVsExplicitNull) {
    // Elements 2 (explicit null) and 3 (missing key) carry identical OTHER
    // values, so the collapse is observable as exact equality on decode.
    // Long keys + 3 elements so the sparse columnar form still shrinks.
    const QString s = QStringLiteral(
        "{\"rows\":["
        "{\"common_one\":\"aaaa\",\"common_two\":\"bbbb\",\"sometimes_here\":\"c\"},"
        "{\"common_one\":\"xxxx\",\"common_two\":\"yyyy\",\"sometimes_here\":null},"
        "{\"common_one\":\"xxxx\",\"common_two\":\"yyyy\"}]}");
    const QJsonObject o = parse(mcp::tabularize(s));
    ASSERT_TRUE(o.value("rows").isObject());
    const QJsonArray back = detabularize(o.value("rows").toObject());
    ASSERT_EQ(back.size(), 3);
    // Element 2 (explicit null) and element 3 (missing) both decode without
    // the `sometimes_here` key — the documented collapse — and, since their
    // other values match, decode to byte-identical objects.
    EXPECT_FALSE(back.at(1).toObject().contains("sometimes_here"));
    EXPECT_FALSE(back.at(2).toObject().contains("sometimes_here"));
    EXPECT_EQ(back.at(1).toObject(), back.at(2).toObject());
}

// INV-1/INV-8/INV-9 — dispatch ordering + the encoding guard. Source-scrape
// asserted BY SYMBOL (never line number): appendReadHints < tabularize <
// offloadBody, and the encoding:"tabular" guard precedes the tabularize call.
TEST(McpTabular, Ants2090DispatchOrderingAndGuard) {
        const QByteArray s = QByteArray::fromStdString(ants_test::slurpClaudeIntegration());

    const int hints = s.indexOf("mcp::appendReadHints(");
    const int tab   = s.indexOf("mcp::tabularize(");
    const int off   = s.indexOf("mcp::offloadBody(");
    ASSERT_GT(tab, 0) << "mcp::tabularize call site not found";
    ASSERT_GT(hints, 0) << "mcp::appendReadHints call site not found";
    ASSERT_GT(off, 0) << "mcp::offloadBody call site not found";
    EXPECT_LT(hints, tab) << "tabularize must run after appendReadHints";
    EXPECT_LT(tab, off)   << "tabularize must run before offloadBody";

    // INV-1 — gated on encoding:"tabular".
    const int guard = s.indexOf("argsObj.value(QStringLiteral(\"encoding\"))");
    ASSERT_GT(guard, 0) << "the encoding-arg guard must be present";
    EXPECT_LT(guard, tab) << "the encoding guard must precede the tabularize call";
    EXPECT_TRUE(s.contains("QStringLiteral(\"tabular\")"))
        << "the guard must compare against \"tabular\"";
}

// §2.4 — each list-shaped read verb declares the `encoding` prop.
TEST(McpTabular, Ants2090SchemaDeclaresEncoding) {
        const QByteArray s = QByteArray::fromStdString(ants_test::slurpClaudeIntegration());
    EXPECT_TRUE(s.contains("QJsonObject makeEncodingProp()"))
        << "the shared `encoding` schema fragment must be defined once";
    // One call site per advertised verb: roadmap_query, find_sources,
    // workspace_search, file_outline, codebase_index, docs_index, find_caller,
    // and doc_citations (ANTS-3636 — citations[] / unparsed[] are both
    // list-shaped, so the columnar repack applies).
    int count = 0, idx = 0;
    const QByteArray needle = "makeEncodingProp();";
    while ((idx = s.indexOf(needle, idx)) != -1) { ++count; idx += needle.size(); }
    EXPECT_EQ(count, 8) << "expected 8 makeEncodingProp() call sites, got "
                        << count;
}

// ANTS-4382 — the leaner nudge stays quiet on a TARGETED fetch. On
// `{ids:[…], include_body:true}` it used to recommend headline_only /
// status / section_index: all three discard the bodies, which is the one
// thing the call explicitly opted into, and two cannot combine with `ids`
// at all — so it partly recommended a refusal. Cosmetic on its own; taken
// because a hint contradicting the call's stated intent trains a caller to
// stop reading hints, which costs more where they are right.
TEST(McpReadHints, Ants4382NoLeanerNudgeOnATargetedFetch) {
    QJsonObject ids;
    ids["ids"] = QJsonArray{QStringLiteral("ANTS-1"), QStringLiteral("ANTS-2")};
    ids["include_body"] = true;
    const QJsonObject o = parse(mcp::appendReadHints(
        QStringLiteral("roadmap_query"), ids, bigBodyWithEtag(), false));
    EXPECT_FALSE(o.contains("leaner_call_hint"))
        << "every option it names would drop the bodies the call asked for";
    // The etag nudge is unrelated and must survive — this narrows one hint,
    // it does not silence the verb.
    EXPECT_TRUE(o.contains("next_call_hint"));

    // include_body alone (no ids) is equally targeted.
    QJsonObject body;
    body["include_body"] = true;
    EXPECT_FALSE(parse(mcp::appendReadHints(QStringLiteral("roadmap_query"),
                                            body, bigBodyWithEtag(), false))
                     .contains("leaner_call_hint"));

    // Control: an UNTARGETED list query still gets the nudge, which is where
    // it is genuinely useful.
    EXPECT_TRUE(parse(mcp::appendReadHints(QStringLiteral("roadmap_query"),
                                           QJsonObject{}, bigBodyWithEtag(),
                                           false))
                    .contains("leaner_call_hint"));
}

// ANTS-4367 — a short query needs a narrowing knob.
//
// `query:"CI"` over 175 bullets returned 20 hits, truncated:true, and the
// first matched only because its body says "decision". "specific",
// "efficiency", "precision" and "facing" all do the same. The damage is
// REORDERING rather than padding: genuine hits are pushed off page one by
// substring noise, and truncated:true gives no clue the answer is in the
// tail — so a session trusting page one concludes the roadmap has no CI
// items. The documented recovery (raise `limit`, page with `offset`) grows
// the payload while the signal-to-noise stays identical.
TEST(McpProjection, Ants4367WholeWordAndRegexNarrowTheQuery) {
    const auto bullet = [](const char *headline, const char *body) {
        QJsonObject o;
        o[QStringLiteral("headline")] = QString::fromUtf8(headline);
        o[QStringLiteral("body")]     = QString::fromUtf8(body);
        return o;
    };
    const QJsonObject noise = bullet("A design decision about efficiency",
                                     "precision matters, facing specifics");
    const QJsonObject real  = bullet("CI is red on main",
                                     "ripgrep is installed by no job");
    const QJsonObject lower = bullet("ci runs on every push", "");

    // Default is unchanged — every existing caller sees the same answers.
    EXPECT_TRUE(mcp::bulletMatchesQuery(noise, QStringLiteral("CI")));
    EXPECT_TRUE(mcp::bulletMatchesQuery(real,  QStringLiteral("CI")));

    // whole_word — the substring noise goes, the genuine hits stay, and the
    // match stays case-insensitive like the default.
    EXPECT_FALSE(mcp::bulletMatchesQuery(noise, QStringLiteral("CI"),
                                         mcp::QueryMode::WholeWord))
        << "\"decision\" / \"efficiency\" / \"precision\" / \"facing\" must not "
           "match a whole-word CI";
    EXPECT_TRUE(mcp::bulletMatchesQuery(real, QStringLiteral("CI"),
                                        mcp::QueryMode::WholeWord));
    EXPECT_TRUE(mcp::bulletMatchesQuery(lower, QStringLiteral("CI"),
                                        mcp::QueryMode::WholeWord))
        << "whole_word narrows the boundary, not the casing";

    // A hyphenated occurrence IS a whole word — `-` is a boundary. Stated as a
    // test because it is the one case where the fix looks wrong at a glance.
    EXPECT_TRUE(mcp::bulletMatchesQuery(bullet("the CI-parity script", ""),
                                        QStringLiteral("CI"),
                                        mcp::QueryMode::WholeWord));

    // regex — the same knob workspace_search spells the same way.
    EXPECT_TRUE(mcp::bulletMatchesQuery(real, QStringLiteral("^CI is"),
                                        mcp::QueryMode::Regex));
    EXPECT_FALSE(mcp::bulletMatchesQuery(noise, QStringLiteral("^CI is"),
                                         mcp::QueryMode::Regex));

    // An invalid pattern must not silently match everything — that would turn
    // a typo into "the roadmap is entirely about X".
    EXPECT_FALSE(mcp::bulletMatchesQuery(real, QStringLiteral("CI("),
                                         mcp::QueryMode::Regex));
}

// ANTS-5104 — one QueryMatcher is built per filter and reused for every
// haystack, so it must carry no state between calls: each answer here is the
// one a fresh match gives.
TEST(QueryMatcher, Ants5104OneMatcherAnswersEveryHaystack) {
    const QString real   = QStringLiteral("CI is red on main");
    const QString noise  = QStringLiteral("A design decision about efficiency");
    const QString hyphen = QStringLiteral("the CI-parity script");
    const QString lower  = QStringLiteral("ci runs on every push");

    const mcp::QueryMatcher sub(QStringLiteral("CI"), mcp::QueryMode::Substring);
    EXPECT_TRUE(sub.matches(real));
    EXPECT_TRUE(sub.matches(noise));

    const mcp::QueryMatcher word(QStringLiteral("CI"), mcp::QueryMode::WholeWord);
    EXPECT_TRUE(word.matches(real));
    EXPECT_FALSE(word.matches(noise));
    EXPECT_TRUE(word.matches(hyphen));
    EXPECT_TRUE(word.matches(lower));
    EXPECT_FALSE(word.matches(noise)) << "a reused matcher changed its answer";

    const mcp::QueryMatcher rx(QStringLiteral("^CI is"), mcp::QueryMode::Regex);
    EXPECT_TRUE(rx.matches(real));
    EXPECT_FALSE(rx.matches(noise));
    EXPECT_TRUE(rx.matches(real)) << "a reused matcher changed its answer";

    const mcp::QueryMatcher bad(QStringLiteral("CI("), mcp::QueryMode::Regex);
    EXPECT_FALSE(bad.matches(real));
    EXPECT_FALSE(bad.matches(noise));
}

// ANTS-5257 — on a github-task-list roadmap the bold title is parsed into
// `id`, so a query that ignores `id` cannot find a bullet by its own title
// (Vestige: "Surround output" missed AX8). A real id never contains a space,
// so `id` is searched only when it does: `query:"ants"` must not start
// matching every ANTS-NNNN item on an ants-v1 roadmap.
TEST(QueryMatcher, Ants5257TitleParsedIntoIdIsSearched) {
    QJsonObject titled;
    titled[QStringLiteral("id")] = QStringLiteral("AX8. Surround output");
    titled[QStringLiteral("headline")] = QStringLiteral("5.1 and 7.1 speaker layouts");
    titled[QStringLiteral("body")] = QStringLiteral("Uses ALC_SOFT_output_mode.");

    const mcp::QueryMatcher title(QStringLiteral("surround output"),
                                  mcp::QueryMode::Substring);
    EXPECT_TRUE(title.matchesBullet(titled));
    const mcp::QueryMatcher titleRx(QStringLiteral("^AX8\\b"), mcp::QueryMode::Regex);
    EXPECT_TRUE(titleRx.matchesBullet(titled));

    QJsonObject plain;
    plain[QStringLiteral("id")] = QStringLiteral("ANTS-1234");
    plain[QStringLiteral("headline")] = QStringLiteral("A headline.");
    plain[QStringLiteral("body")] = QStringLiteral("Nothing here.");
    const mcp::QueryMatcher ants(QStringLiteral("ants"), mcp::QueryMode::Substring);
    EXPECT_FALSE(ants.matchesBullet(plain));
}


// ANTS-4698 — the DIAGNOSTIC floor. `warning` and `parseable_bullets` survive
// a `fields` narrowing that does not name them.
//
// ANTS-3583 added both so that count:0 on a prose / id-less roadmap could not
// be misread as "nothing outstanding". They are ordinary top-level keys, so a
// narrowing dropped them and handed back exactly the bare zero that fix
// exists to prevent — and the caller most likely to narrow is the
// token-careful one the adopt-project skill sends down that path.
TEST(McpProjection, Inv10WarningSurvivesFieldsNarrowing) {
    const QString body = QStringLiteral(
        "{\"ok\":true,\"count\":0,\"source\":\"markdown\","
        "\"parseable_bullets\":0,"
        "\"warning\":\"format not recognised — 0 bullets carry an id\"}");

    // The minimal claim-read: neither diagnostic is named.
    const QJsonObject o = parse(mcp::projectFields(body, fields({"count",
                                                                "source"})));
    EXPECT_EQ(o.value("count").toInt(), 0);
    EXPECT_EQ(o.value("source").toString(), QStringLiteral("markdown"));
    EXPECT_TRUE(o.contains("warning"))
        << "a narrowed reply must not lose the field that says how to READ "
           "the fields it kept";
    EXPECT_EQ(o.value("parseable_bullets").toInt(), 0)
        << "the datum the warning explains rides along with it";
}

// The floor is a floor, not a rewrite: an envelope carrying no diagnostic is
// narrowed exactly as before, so the common case is byte-identical.
TEST(McpProjection, Inv10NoDiagnosticLeavesNarrowingUnchanged) {
    const QJsonObject o =
        parse(mcp::projectFields(kBody, fields({"count"})));
    EXPECT_EQ(o.size(), 1) << "no warning present, so nothing is added";
    EXPECT_EQ(o.value("count").toInt(), 3);
}

// ANTS-4930 — `fields_unmatched` collapsed three different facts into one
// array, and its documentation ("names the envelope does not carry") reads as
// the caller-error one, which is only the first of them: a name the verb never
// carries, a name it carries only on another backend, and a name it carries
// only when there is something to report.
//
// It cost a live defect in a shipped skill. A diagnostic branched on
// `warning`'s presence, was written and verified against a markdown project,
// and everywhere else read the field's absence as a clean parse — so the check
// could not fire, and the reporter concluded `warning` was backend-specific. It
// is not; it is conditionally populated. Naming the keys the envelope DOES
// carry makes that branch mechanical without inventing an output schema.
TEST(McpProjection, Ants4930UnmatchedNamesWhatIsAvailable) {
    const QJsonObject o =
        parse(mcp::projectFields(kBody, fields({"count", "nope"})));

    const QJsonArray avail =
        o.value(QStringLiteral("fields_available")).toArray();
    ASSERT_FALSE(avail.isEmpty())
        << "ANTS-4930: an unmatched name must come with the envelope's actual "
           "shape, or the caller can only infer from an absence";
    EXPECT_TRUE(avail.contains(QJsonValue(QStringLiteral("count"))))
        << "ANTS-4930: the keys the envelope really carries are listed";
    EXPECT_FALSE(avail.contains(QJsonValue(QStringLiteral("nope"))))
        << "ANTS-4930: and a name it does not carry is not";

    // The misspelling case is now readable directly: ask for a near-miss and
    // the correct spelling is sitting in the available list.
    const QJsonObject typo =
        parse(mcp::projectFields(kBody, fields({"cont"})));
    EXPECT_EQ(typo.value(QStringLiteral("fields_unmatched")).toArray(),
              (QJsonArray{QStringLiteral("cont")}));
    EXPECT_TRUE(typo.value(QStringLiteral("fields_available")).toArray()
                    .contains(QJsonValue(QStringLiteral("count"))))
        << "ANTS-4930: `count` is right there, so the typo is self-evident "
           "rather than inferred";
}

// It rides the same rule as `fields_unmatched`: emitted only when something is
// missing. An exactly-matching request must not grow, or every token-careful
// caller pays for a diagnostic that has nothing to diagnose.
TEST(McpProjection, Ants4930ExactRequestDoesNotGrow) {
    const QJsonObject exact =
        parse(mcp::projectFields(kBody, fields({"count"})));
    EXPECT_FALSE(exact.contains(QStringLiteral("fields_available")))
        << "ANTS-4930: nothing was unmatched, so there is nothing to explain";
    EXPECT_EQ(exact.size(), 1);
}

// ───────────────────────────────────────────────────────────────────
// ANTS-5072 — appendReadHints parsed and re-serialised EVERY successful
// body on the GUI thread, with no upper bound, just to decide whether to
// add an advisory string. read_region and workspace_search allow multi-MiB
// replies. Both nudges are advisory and emitted at most once per tool, so
// the giant reply is precisely the one where that parse is not worth it.
// ───────────────────────────────────────────────────────────────────

namespace {
// Comfortably past the parse gate, with an etag so the nudge would
// otherwise fire regardless of size (ANTS-2180).
QString oversizedBodyWithEtag() {
    QString filler;
    filler.reserve(400 * 1024);
    while (filler.size() < 400 * 1024) filler += QChar('x');
    return QStringLiteral("{\"ok\":true,\"etag\":\"abc123\",\"pad\":\"")
         + filler + QStringLiteral("\"}");
}
}  // namespace

TEST(McpReadHints, Ants5072OversizedBodyIsNotParsed) {
    const QString body = oversizedBodyWithEtag();
    EXPECT_EQ(mcp::appendReadHints(QStringLiteral("read_region"),
                                   QJsonObject{}, body,
                                   /*etagUnchanged=*/false),
              body)
        << "an oversized body must come back byte-for-byte, unparsed";
}

// Skipping must not burn the latch: the tool has not been taught, so a
// later ordinary reply from it still carries the nudge.
TEST(McpReadHints, Ants5072SkipDoesNotBurnTheLatch) {
    mcp::resetHintLatch();
    mcp::setHintLatchEnabled(true);

    (void)mcp::appendReadHints(QStringLiteral("read_region"), QJsonObject{},
                               oversizedBodyWithEtag(), false);

    const QString small = QStringLiteral("{\"ok\":true,\"etag\":\"abc123\"}");
    const QJsonObject o = parse(mcp::appendReadHints(
        QStringLiteral("read_region"), QJsonObject{}, small, false));

    mcp::setHintLatchEnabled(false);
    mcp::resetHintLatch();

    ASSERT_TRUE(o.contains("next_call_hint"))
        << "the skipped oversized reply consumed the tool's one nudge";
}

// ANTS-4657 — every verb that honours `compact` declares it in its schema.
// The dispatcher compacts on the table, not the schema, so an undeclared verb
// was compacted while a caller could not pass compact:false to tell an empty
// field from an absent one. Each registration runs from its name to the
// `tools.append(` that publishes it.
TEST(McpCompact, Ants4657EveryCompactArgToolDeclaresIt) {
        const QByteArray s = QByteArray::fromStdString(ants_test::slurpClaudeIntegration());
    for (const char *t : kCompactArgTools) {
        const QByteArray name = QByteArray("[\"name\"] = \"") + t + "\";";
        const int pos = s.indexOf(name);
        ASSERT_GT(pos, 0) << t << " registration not found";
        const int end = s.indexOf("tools.append(", pos);
        ASSERT_GT(end, pos) << t << " registration has no tools.append";
        EXPECT_TRUE(s.mid(pos, end - pos).contains("makeCompactProp();"))
            << t << " honours `compact` but its schema does not declare it";
    }
}

// ANTS-7322 — a shaper handed the text the step before wrote reuses that
// step's object; appendReadHints does not parse once both hints are taught.
TEST(McpProjection, Ants7322ReplyTailParsesOnce) {
    QJsonArray items;
    for (int i = 0; i < 200; ++i)
        items.append(QJsonObject{{QStringLiteral("n"), i}, {QStringLiteral("pad"), QString(20, QLatin1Char('x'))}});
    const QJsonObject o{{QStringLiteral("ok"), true}, {QStringLiteral("etag"), QStringLiteral("abc")},
                        {QStringLiteral("items"), items}, {QStringLiteral("empty"), QJsonArray{}}};
    const QString text = mcp::rememberReply(o);
    const int start = mcp::replyParsesForTest();
    const QString compacted = mcp::compactEnvelope(text);
    EXPECT_EQ(start, mcp::replyParsesForTest()) << "compact parsed the text the step before wrote";
    const QString fresh(text.constData(), text.size());   // equal text, other data
    EXPECT_EQ(compacted, mcp::compactEnvelope(fresh)) << "the reused object shaped differently";
    EXPECT_EQ(start + 1, mcp::replyParsesForTest()) << "equal content from other data must parse";

    const bool wasOn = mcp::hintLatchEnabled();
    mcp::setHintLatchEnabled(true);
    mcp::resetHintLatch();
    const QJsonObject args;
    const QString first = mcp::appendReadHints(QStringLiteral("roadmap_query"), args,
                                               QString(text.constData(), text.size()), false);
    ASSERT_NE(first, text) << "the first call should teach both hints";
    const int taught = mcp::replyParsesForTest();
    const QString again(text.constData(), text.size());
    EXPECT_EQ(mcp::appendReadHints(QStringLiteral("roadmap_query"), args, again, false), again);
    EXPECT_EQ(taught, mcp::replyParsesForTest()) << "hints parsed after both were taught";
    mcp::resetHintLatch();
    mcp::setHintLatchEnabled(wasOn);
}
