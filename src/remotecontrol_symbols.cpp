// ANTS-3833 TU 15/31 — the symbol search verbs: find_definition and
// find_caller (SymbolQuery) and similar_code (SimilarCode). Cut from
// remotecontrol_state.cpp (ANTS-7431).
#include "remotecontrol.h"
#include "mcprefusal.h"
#include "remotecontrol_internal.h"
#include "config.h"
#include "readregion.h"
#include "similarcode.h"
#include <QHash>
#include <QRegularExpression>

#include <algorithm>

using namespace rcdetail;  // ANTS-3833

// ----- ANTS-1303 — find_definition / find_caller symbol queries -----

namespace rcdetail {

static QJsonObject sqArgErr(const QString &tool) {
    QJsonObject o;
    o["ok"]    = false;
    o["error"] = tool + QStringLiteral(": \"symbol\" missing, empty, or "
                                       "not a valid identifier "
                                       "(^[A-Za-z_][A-Za-z0-9_]{0,127}$)");
    o["code"]  = QStringLiteral("bad_args");
    return o;
}

static QJsonObject sqNoProject(const QString &tool) {
    QJsonObject o;
    o["ok"]    = false;
    o["error"] = tool + QStringLiteral(": project root unresolved");
    o["code"]  = QStringLiteral("no_project");
    return o;
}

// Normalised `lang` echo for the envelope ("auto" when unset).
static QString sqLangEcho(const QJsonObject &req) {
    const QString l = req.value(QStringLiteral("lang")).toString()
                          .trimmed().toLower();
    return l.isEmpty() ? QStringLiteral("auto") : l;
}

// Parse the shared `lang` + `max_results` opts from the request.
static SymbolQuery::Options sqOptions(const QJsonObject &req) {
    SymbolQuery::Options opts;
    opts.lang = SymbolQuery::parseLang(
        req.value(QStringLiteral("lang")).toString().trimmed().toLower());
    const QJsonValue mr = req.value(QStringLiteral("max_results"));
    if (mr.isDouble()) {
        const int n = mr.toInt();
        if (n > 0) opts.maxResults = n;
    }
    // ANTS-3805 — find_caller's scope filter. Read here rather than in the
    // handler so it travels with the rest of the options; findDefinition
    // ignores it, which is deliberate — a definition search returns a handful
    // of rows and has never needed narrowing.
    opts.lane = req.value(QStringLiteral("lane")).toString().trimmed();
    return opts;
}

// ANTS-5001 — a type is used, not called: its uses are declarations and
// constructions, which a call-site scan does not count. So zero callers of a
// struct / class / enum is expected, and the reply says where to look instead.
static void addTypeNoCallersHint(QJsonObject &out, const QString &symbol,
                                 const SymbolQuery::DefMatch &d, int callersTotal) {
    static const QRegularExpression rxType(
        QStringLiteral("^(?:template\\s*<[^>]*>\\s*)?(?:struct|class|enum)\\b"));
    if (callersTotal == 0 && rxType.match(d.signature).hasMatch())
        out["hint"] = QStringLiteral(
            "'%1' is a type: its uses are declarations and constructions, not "
            "calls, so find_caller finds none. Use workspace_search for its "
            "uses.").arg(symbol);
}

static QJsonObject defMatchToJson(const SymbolQuery::DefMatch &d) {
    QJsonObject o;
    o["file"]      = d.file;
    o["line"]      = d.line;
    o["signature"] = d.signature;
    o["lang"]      = d.lang;
    o["kind"]      = d.kind;
    return o;
}

// ANTS-5234 — the byte cap on each attached body: max_body_bytes, or a default
// that keeps several bodies in one reply. 0 or less leaves read_region's own.
static int bodyByteCap(const QJsonObject &req) {
    constexpr int kDefaultBodyBytes = 8192;
    return qMax(0, req.value(QStringLiteral("max_body_bytes")).toInt(kDefaultBodyBytes));
}

// ANTS-2087 — opt-in symbol body. Reuses read_region's symbol-body
// extractor (FileOutline-resolved range + head-anchored byte cap) so the
// "where is Foo and what does it do" question is one call, not a
// find_definition then read_region two-step. Silent no-op when the file's
// outline can't resolve the symbol (declaration-only match, overload
// ambiguity, generated file): the def is still returned, just without a
// body. `d.file` is project-relative; the abs path is root + '/' + file,
// trusted (it came from our own in-root scan), so no PathValidation here.
// ANTS-7016 — `redactSecrets` blanks secrets as read_region does; callers
// pass claude.mcp_redact_secrets, read once per call. `maxBytes` is
// bodyByteCap()'s.
static void sqAttachBody(QJsonObject &defJson, const QString &root,
                         const QString &symbol, bool redactSecrets,
                         int maxBytes) {
    const QString rel = defJson.value(QStringLiteral("file")).toString();
    if (rel.isEmpty() || root.isEmpty()) return;
    ReadRegion::Options o;
    o.symbol = symbol;
    o.redactSecrets = redactSecrets;
    o.maxBytes = maxBytes;
    const QJsonObject r =
        ReadRegion::extract(root + QLatin1Char('/') + rel, o);
    if (!r.value(QStringLiteral("ok")).toBool()) return;
    if (r.value(QStringLiteral("symbol_ambiguous")).toBool()) return;
    const QJsonArray lines = r.value(QStringLiteral("lines")).toArray();
    if (lines.isEmpty()) return;
    QStringList ls;
    ls.reserve(lines.size());
    for (const QJsonValue &v : lines) ls << v.toString();
    defJson[QStringLiteral("body")]            = ls.join(QChar('\n'));
    defJson[QStringLiteral("body_start_line")] = r.value(QStringLiteral("start_line"));
    defJson[QStringLiteral("body_end_line")]   = r.value(QStringLiteral("end_line"));
    if (r.value(QStringLiteral("truncated")).toBool())
        defJson[QStringLiteral("body_truncated")] = true;
    if (const QJsonValue n = r.value(QStringLiteral("redacted")); !n.isUndefined())
        defJson[QStringLiteral("redacted")] = n;   // ANTS-7127
}

// ANTS-5478 — a capped walk says what it did not reach, so an empty result is
// not read as "not here". find_definition and find_caller share it (ANTS-7003).
static void sqAddWalkCap(QJsonObject &out, const QString &symbol,
                         const QString &stoppedIn, const QStringList &unreached,
                         int filesScanned, bool nothingFound) {
    constexpr int kMaxUnreached = 20;
    if (!stoppedIn.isEmpty()) out["walk_stopped_in"] = stoppedIn;
    out["walk_unreached"] =
        QJsonArray::fromStringList(unreached.mid(0, kMaxUnreached));
    out["walk_unreached_count"] = int(unreached.size());
    if (nothingFound && !out.contains(QStringLiteral("hint")))
        out["hint"] = QStringLiteral(
            "the walk stopped at %1 files before reaching every directory; "
            "workspace_search has no file cap and finds '%2' if it is here")
            .arg(filesScanned).arg(symbol);
}

}  // namespace rcdetail

QJsonDocument RemoteControl::cmdFindDefinition(const QJsonObject &req) {
    const QString symbol = req.value(QStringLiteral("symbol")).toString().trimmed();
    if (!SymbolQuery::isValidSymbol(symbol)) {
        return QJsonDocument(sqArgErr(QStringLiteral("find_definition")));
    }
    const QString root = resolveRootCanonical(m_roots, req);
    if (root.isEmpty()) {
        return QJsonDocument(sqNoProject(QStringLiteral("find_definition")));
    }

    const SymbolQuery::DefResult res =
        SymbolQuery::findDefinition(root, symbol, sqOptions(req));

    const bool includeBody =
        req.value(QStringLiteral("include_body")).toBool();
    const bool redact = includeBody && rcRedactSecrets();  // ANTS-7016
    // ANTS-7368 — a local is a name inside a function, never the symbol's
    // home; for a common name locals filled most of the rows. They are left
    // out, and counted, when anything else names the symbol, unless asked for.
    const auto isLocal = [](const SymbolQuery::DefMatch &d) {
        return d.kind == QLatin1String("local");
    };
    const bool dropLocals =
        !req.value(QStringLiteral("include_locals")).toBool()
        && !std::all_of(res.definitions.cbegin(), res.definitions.cend(), isLocal);
    int localsOmitted = 0;
    QJsonArray defs;
    for (const SymbolQuery::DefMatch &d : res.definitions) {
        if (dropLocals && isLocal(d)) {
            ++localsOmitted;
            continue;
        }
        QJsonObject dj = defMatchToJson(d);
        if (includeBody) sqAttachBody(dj, root, symbol, redact, bodyByteCap(req));
        defs.append(dj);
    }

    QJsonObject out;
    out["ok"]                = true;
    out["symbol"]            = symbol;
    out["lang"]              = sqLangEcho(req);
    out["definitions"]       = defs;
    out["definitions_count"] = res.definitionsTotal;
    if (localsOmitted > 0) out["locals_omitted"] = localsOmitted;
    const QString lane = req.value(QStringLiteral("lane")).toString().trimmed();
    if (!lane.isEmpty()) out["lane"] = lane;   // ANTS-5712
    out["files_scanned"]     = res.filesScanned;
    out["truncated"]         = res.truncated;
    out["walk_capped"]       = res.walkCapped;
    // ANTS-1950 — zero-symbol-but-matches-a-filename nudge. Surfaced only when
    // there are no definitions and the query equals a source file's stem, so a
    // caller asking for `test_reference_harness` (a filename, not a symbol)
    // gets pointed at the file instead of a bare empty result.
    if (!res.fileStemHint.isEmpty()) {
        out["file_stem_hint"] = res.fileStemHint;
        out["hint"] = QStringLiteral("no symbol named '%1'; did you mean the "
                                     "file '%2'?").arg(symbol, res.fileStemHint);
    }
    if (res.walkCapped)
        sqAddWalkCap(out, symbol, res.walkStoppedIn, res.walkUnreached,
                     res.filesScanned, res.definitions.isEmpty());
    return QJsonDocument(out);
}

QJsonDocument RemoteControl::cmdFindCaller(const QJsonObject &req) {
    const QString symbol = req.value(QStringLiteral("symbol")).toString().trimmed();
    if (!SymbolQuery::isValidSymbol(symbol)) {
        return QJsonDocument(sqArgErr(QStringLiteral("find_caller")));
    }
    const QString root = resolveRootCanonical(m_roots, req);
    if (root.isEmpty()) {
        return QJsonDocument(sqNoProject(QStringLiteral("find_caller")));
    }

    const SymbolQuery::Options opts = sqOptions(req);
    const SymbolQuery::CallResult res =
        SymbolQuery::findCaller(root, symbol, opts);
    // ANTS-3805 — echoed on both emission paths below. Without it a scoped
    // result and a whole-project one are indistinguishable, which is the same
    // partial-reads-as-complete trap `truncated` exists for.
    const QString lane = opts.lane;

    // The fields both reply shapes carry.
    QJsonObject out;
    out["ok"]            = true;
    out["symbol"]        = symbol;
    out["lang"]          = sqLangEcho(req);
    out["callers_count"] = res.callersTotal;
    if (!lane.isEmpty()) out["lane"] = lane;   // ANTS-3805
    if (res.definition.has_value()) {
        // ANTS-2087 — the called symbol's definition (a body only when
        // include_body is set). One small object, not a context window, so
        // files_only keeps it too: the "where + who" pairing survives the trim.
        QJsonObject dj = defMatchToJson(res.definition.value());
        if (req.value(QStringLiteral("include_body")).toBool())
            sqAttachBody(dj, root, symbol,
                         rcRedactSecrets(), bodyByteCap(req));   // ANTS-7016
        out["definition"] = dj;
        addTypeNoCallersHint(out, symbol, res.definition.value(),
                             res.callersTotal);
    }
    out["files_scanned"] = res.filesScanned;
    out["truncated"]     = res.truncated;
    out["walk_capped"]   = res.walkCapped;
    if (res.walkCapped)
        sqAddWalkCap(out, symbol, res.walkStoppedIn, res.walkUnreached,
                     res.filesScanned, res.callers.isEmpty());

    // ANTS-3555 — files_only manifest mode: return the distinct set of files
    // that call the symbol (per-file call count + the exact line numbers) and
    // drop the quoted per-call `context` windows + the redundant per-row
    // `lang`. Those context lines are re-sent bytes when the caller opens the
    // file with read_region next; the manifest is what it actually needs to
    // navigate. Mirrors workspace_search's files_only (ANTS-3549). Placed
    // before the full callers[] loop so the context windows are never built.
    const bool filesOnly =
        req.value(QStringLiteral("files_only")).toBool(false);
    if (filesOnly) {
        QStringList order;               // first-seen file order (scan order)
        QHash<QString, int> idx;         // file -> index into the parallel vecs
        QVector<int> counts;
        QVector<QJsonArray> linesByFile;
        for (const SymbolQuery::CallMatch &c : res.callers) {
            const auto it = idx.constFind(c.file);
            int i;
            if (it == idx.constEnd()) {
                i = order.size();
                idx.insert(c.file, i);
                order.append(c.file);
                counts.append(0);
                linesByFile.append(QJsonArray());
            } else {
                i = it.value();
            }
            counts[i] += 1;
            linesByFile[i].append(c.line);
        }
        QJsonArray files;
        for (int i = 0; i < order.size(); ++i) {
            QJsonObject fe;
            fe["file"] = order.at(i);
            // `count` is the returned (possibly max_results-capped) call count
            // for this file and equals lines[].size(); top-level callers_count
            // carries the true pre-cap total.
            fe["count"] = counts.at(i);
            fe["lines"] = linesByFile.at(i);
            files.append(fe);
        }
        out["files"]       = files;
        out["files_count"] = static_cast<int>(order.size());
        out["files_only"]  = true;
        return QJsonDocument(out);
    }

    QJsonArray callers;
    for (const SymbolQuery::CallMatch &c : res.callers) {
        QJsonObject o;
        o["file"]    = c.file;
        o["line"]    = c.line;
        o["context"] = c.context;
        o["lang"]    = c.lang;
        callers.append(o);
    }
    out["callers"] = callers;
    return QJsonDocument(out);
}

// ----- ANTS-1305 — similar_code shape matcher -----

namespace rcdetail {

static QJsonObject scArgErr() {
    QJsonObject o;
    o["ok"]    = false;
    o["error"] = QStringLiteral("similar_code: \"shape\" missing, empty, "
                                "longer than 512 chars, or has no usable "
                                "tokens");
    o["code"]  = QStringLiteral("bad_args");
    return o;
}

static QJsonObject scNoProject() {
    QJsonObject o;
    o["ok"]    = false;
    o["error"] = QStringLiteral("similar_code: project root unresolved");
    o["code"]  = QStringLiteral("no_project");
    return o;
}

static SimilarCode::Options scOptions(const QJsonObject &req) {
    SimilarCode::Options opts;
    opts.lang = SimilarCode::parseLang(
        req.value(QStringLiteral("lang")).toString().trimmed().toLower());
    const QJsonValue mr = req.value(QStringLiteral("max_results"));
    if (mr.isDouble()) {
        const int n = mr.toInt();
        if (n > 0) opts.maxResults = n;
    }
    return opts;
}

// ANTS-2156 — derive a read_region-resolvable symbol name from a
// similar_code match's signature line: strip a leading "ReturnType "
// (keep a Class::method qualifier), and for a class/struct take the name
// after the keyword. Empty when nothing parseable (caller falls back).
static QString scSymbolFromSignature(const QString &signature, const QString &kind) {
    QString s = signature.trimmed();
    if (kind == QLatin1String("class")) {
        // "class Widget" / "struct Foo : Base" → "Widget" / "Foo".
        static const QRegularExpression rx(
            QStringLiteral("^(?:class|struct|union|namespace)\\s+([\\w:]+)"));
        const auto m = rx.match(s);
        return m.hasMatch() ? m.captured(1) : QString();
    }
    // func: name = the identifier (possibly Class::method) before '('.
    const int lp = s.indexOf(QLatin1Char('('));
    if (lp > 0) s = s.left(lp).trimmed();
    const int sp = s.lastIndexOf(QLatin1Char(' '));   // drop the return type
    if (sp >= 0) s = s.mid(sp + 1);
    // Trim leading * / & off a pointer/ref return (e.g. "*foo").
    while (!s.isEmpty() && (s.front() == QLatin1Char('*')
                            || s.front() == QLatin1Char('&')))
        s.remove(0, 1);
    return s;
}

}  // namespace rcdetail

QJsonDocument RemoteControl::cmdSimilarCode(const QJsonObject &req) {
    // ANTS-4951 — `query` is an alias for `shape`.
    //
    // A session called this as {query:...} and got bad_args naming `shape`,
    // with ignored_args:["query"]. The refusal is good and self-correcting in
    // one cycle; the guess is natural because workspace_search takes `query` as
    // an alias for `pattern`, so the two search-shaped verbs in one family took
    // different names for one idea.
    const QJsonObject clash = aliasClash(req, "similar_code", {"shape", "query"});
    if (!clash.isEmpty()) return QJsonDocument(clash);
    QString shape = req.value(QStringLiteral("shape")).toString().trimmed();
    if (shape.isEmpty())
        shape = req.value(QStringLiteral("query")).toString().trimmed();
    if (shape.isEmpty() || shape.size() > 512 ||
        SimilarCode::tokenize(shape).isEmpty()) {
        return QJsonDocument(scArgErr());
    }
    const QString root = resolveRootCanonical(m_roots, req);
    if (root.isEmpty()) {
        return QJsonDocument(scNoProject());
    }

    const SimilarCode::Result res =
        SimilarCode::findSimilar(root, shape, scOptions(req));
    if (!res.ok) {  // defensive — lib re-validates the already-checked shape
        QJsonObject o;
        o["ok"]    = false;
        o["error"] = res.error;
        o["code"]  = res.code;
        return QJsonDocument(o);
    }

    // ANTS-2156 — include_bodies returns the FULL enclosing definition for
    // each (already top-N, score-ranked) match, so a session copying an
    // in-repo idiom gets the complete exemplar in ONE call instead of N
    // follow-up Reads. Reuses ReadRegion's symbol-body extractor.
    const bool includeBodies =
        req.value(QStringLiteral("include_bodies")).toBool(false);
    // ANTS-7016 — blank secrets in each body as read_region does.
    const bool redact = includeBodies && rcRedactSecrets();

    QJsonArray matches;
    for (const SimilarCode::Match &m : res.matches) {
        QJsonObject o;
        o["file"]      = m.file;
        o["line"]      = m.line;
        o["signature"] = m.signature;
        o["kind"]      = m.kind;
        o["lang"]      = m.lang;
        o["score"]     = m.score;
        if (includeBodies) {
            const QString sym = scSymbolFromSignature(m.signature, m.kind);
            bool got = false;
            if (!sym.isEmpty()) {
                ReadRegion::Options ro;
                ro.symbol = sym;
                ro.redactSecrets = redact;
                ro.maxBytes = bodyByteCap(req);
                const QJsonObject body =
                    ReadRegion::extract(root + QLatin1Char('/') + m.file, ro);
                // An ambiguous name may resolve to another overload's body,
                // so it is refused, as sqAttachBody refuses it.
                if (body.value(QStringLiteral("ok")).toBool(false)
                    && !body.value(QStringLiteral("symbol_ambiguous")).toBool()) {
                    o["symbol"]          = sym;
                    o["body"]            = body.value(QStringLiteral("lines"));
                    o["body_start_line"] = body.value(QStringLiteral("start_line"));
                    o["body_end_line"]   = body.value(QStringLiteral("end_line"));
                    o["body_truncated"]  = body.value(QStringLiteral("truncated"));
                    if (const QJsonValue n = body.value(QStringLiteral("redacted"));
                        !n.isUndefined())
                        o["redacted"] = n;   // ANTS-7127
                    got = true;
                }
            }
            // Graceful fallback — the signature didn't resolve to an outline
            // symbol; the caller still has file:line to open it.
            if (!got) o["body_unavailable"] = true;
        }
        matches.append(o);
    }

    QJsonObject out;
    out["ok"]            = true;
    out["shape"]         = shape;
    out["lang"]          = sqLangEcho(req);
    out["matches"]       = matches;
    out["matches_count"] = res.matchesTotal;
    out["files_scanned"] = res.filesScanned;
    out["truncated"]     = res.truncated;
    out["walk_capped"]   = res.walkCapped;
    if (includeBodies) {
        out["bodies_note"] = QStringLiteral(
            "Full enclosing definitions for the top matches, ranked by "
            "structural similarity (score desc). Copy the idiom from these "
            "rather than opening each file.");
    }
    return QJsonDocument(out);
}
