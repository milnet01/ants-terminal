// ANTS-3661 — see docsymbols.h for the design constraint (report-only) and
// docs/specs/ANTS-3661-doc-symbols-resolve-identifiers-doc.md for the contract.

#include "docsymbols.h"
#include "digitseparator.h"

#include <QElapsedTimer>
#include <QHash>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <utility>

#include "markdownscan.h"

namespace DocSymbols {
namespace {

// candidate := ident ( "::" ident )* "()"?   (spec § 2.1, whole-span)
//
// The "no `/` and no `.`" exclusion is this production rather than a separate
// filter: a path cannot match it. Paths belong to doc_citations (ANTS-3636) and
// doc_integrity (ANTS-3601), and one `src/foo.cpp` must not be reported by two
// verbs with two vocabularies.
const QRegularExpression &candidateRe() {
    static const QRegularExpression re(
        QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*(?:::[A-Za-z_][A-Za-z0-9_]*)*(?:\\(\\))?$"));
    return re;
}

// A doc backticks these while explaining code; none is a symbol anyone
// declared. Union across the families SymbolQuery resolves, which is why `nil`,
// `elif` and `fi` sit beside `constexpr`.
const QSet<QString> &keywords() {
    static const QSet<QString> k = {
        QStringLiteral("if"),       QStringLiteral("else"),     QStringLiteral("elif"),
        QStringLiteral("for"),      QStringLiteral("while"),    QStringLiteral("do"),
        QStringLiteral("done"),     QStringLiteral("then"),     QStringLiteral("fi"),
        QStringLiteral("case"),     QStringLiteral("esac"),     QStringLiteral("switch"),
        QStringLiteral("return"),   QStringLiteral("break"),    QStringLiteral("continue"),
        QStringLiteral("class"),    QStringLiteral("struct"),   QStringLiteral("union"),
        QStringLiteral("enum"),     QStringLiteral("namespace"),QStringLiteral("template"),
        QStringLiteral("typename"), QStringLiteral("typedef"),  QStringLiteral("using"),
        QStringLiteral("public"),   QStringLiteral("private"),  QStringLiteral("protected"),
        QStringLiteral("virtual"),  QStringLiteral("override"), QStringLiteral("final"),
        QStringLiteral("static"),   QStringLiteral("const"),    QStringLiteral("constexpr"),
        QStringLiteral("inline"),   QStringLiteral("explicit"), QStringLiteral("friend"),
        QStringLiteral("operator"), QStringLiteral("new"),      QStringLiteral("delete"),
        QStringLiteral("this"),     QStringLiteral("self"),     QStringLiteral("nullptr"),
        QStringLiteral("null"),     QStringLiteral("nil"),      QStringLiteral("none"),
        QStringLiteral("true"),     QStringLiteral("false"),    QStringLiteral("bool"),
        QStringLiteral("int"),      QStringLiteral("float"),    QStringLiteral("double"),
        QStringLiteral("char"),     QStringLiteral("void"),     QStringLiteral("auto"),
        QStringLiteral("def"),      QStringLiteral("lambda"),   QStringLiteral("import"),
        QStringLiteral("from"),     QStringLiteral("global"),   QStringLiteral("local"),
        QStringLiteral("function"), QStringLiteral("end"),      QStringLiteral("repeat"),
        QStringLiteral("until"),    QStringLiteral("try"),      QStringLiteral("catch"),
        QStringLiteral("throw"),    QStringLiteral("raise"),    QStringLiteral("except"),
        QStringLiteral("finally"),  QStringLiteral("yield"),    QStringLiteral("async"),
        QStringLiteral("await"),    QStringLiteral("pass"),     QStringLiteral("and"),
        QStringLiteral("or"),       QStringLiteral("not"),      QStringLiteral("in"),
        QStringLiteral("is"),       QStringLiteral("with"),     QStringLiteral("as"),
    };
    return k;
}

// ANTS-5470 — a document names these to describe how code is written; none is
// a symbol anyone declared, even where a project happens to define one.
const QSet<QString> &namingConventionNames() {
    static const QSet<QString> names = {
        QStringLiteral("camelCase"),       QStringLiteral("lowerCamelCase"),
        QStringLiteral("PascalCase"),      QStringLiteral("UpperCamelCase"),
        QStringLiteral("TitleCase"),       QStringLiteral("snake_case"),
        QStringLiteral("SCREAMING_SNAKE"), QStringLiteral("SCREAMING_SNAKE_CASE"),
    };
    return names;
}

// ANTS-5470 — one capitalised word with nothing marking it as an identifier:
// `PARTIAL`, `S110`, `Kind`. Field values, verdict bands and lint codes take
// these shapes, so the span reads as prose unless it resolves. A second hump
// (`RemoteControl`) or an underscore (`Q_OBJECT`) marks somebody's identifier.
bool isSingleCapitalisedWord(const QString &span) {
    static const QRegularExpression re(QStringLiteral("^[A-Z](?:[A-Z0-9]*|[a-z0-9]*)$"));
    return re.match(span).hasMatch();
}

// CommonMark § 6.1: one leading AND one trailing space are stripped from a code
// span's content when both are present and the content is not all spaces.
QString stripOneSpace(const QString &content) {
    if (content.size() >= 2 && content.startsWith(QLatin1Char(' '))
        && content.endsWith(QLatin1Char(' ')) && !content.trimmed().isEmpty())
        return content.mid(1, content.size() - 2);
    return content;
}

struct Candidate {
    QString span;    // verbatim span content, echoed as Symbol::symbol
    QString needle;  // what the resolver is asked for
    int     line = 0;    // 1-based
    int     col = 0;     // 0-based
    bool    ambiguous = false;  // one word, lowercase or capitalised — see the emission rule
};

// The candidates in one document, in document order.
QVector<Candidate> candidatesOf(const QString &text, const Options &opts) {
    QStringList lines = text.split(QLatin1Char('\n'));
    for (QString &l : lines)
        if (l.endsWith(QLatin1Char('\r'))) l.chop(1);

    const QVector<bool> fence   = MarkdownScan::fenceMask(lines);
    const QVector<bool> example = MarkdownScan::exampleMask(lines, fence);
    const QVector<MarkdownScan::CodeSpan> spans = MarkdownScan::codeSpans(lines, fence);

    QVector<Candidate> cands;
    for (const MarkdownScan::CodeSpan &s : spans) {
        // A span crossing a newline cannot match the production whole-span
        // (CommonMark folds the line ending to a space, and a space fails it),
        // so skipping one is equivalent to joining and re-testing it.
        if (s.startLine != s.endLine) continue;
        // A doc teaching symbol resolution names fictional symbols on purpose,
        // exactly as it writes fictional paths (ANTS-3659). Honouring the
        // region is this verb's own decision, not an inheritance.
        if (example.value(s.startLine)) continue;

        const QString span =
            stripOneSpace(lines.at(s.startLine).mid(s.startCol, s.endCol - s.startCol));
        if (!candidateRe().match(span).hasMatch()) continue;
        // ANTS-7804 — an excluded name hides its call form too; a scoped span
        // (`Foo::spec_query()`) is a C++ member, so it stays a candidate.
        if (opts.excludedNames.contains(span)
            || (span.endsWith(QLatin1String("()"))
                && opts.excludedNames.contains(span.chopped(2))))
            continue;
        if (keywords().contains(span)) continue;
        if (namingConventionNames().contains(span)) continue;
        // ANTS-5669 — the standard library is defined by no project, so a
        // `std::` span could only ever come back unresolved.
        if (span.startsWith(QLatin1String("std::"))) continue;

        // The length floor is a real trade: it also drops `emit`, `exec`,
        // `main` and `open`. Accepted, because a doc asserting something about
        // one of those almost always writes it with `()` or a scope, and the
        // alternative is a list dominated by prose emphasis.
        const bool scopedOrCall = span.contains(QLatin1String("::"))
                                  || span.endsWith(QLatin1String("()"));
        const bool bareLowercase = !scopedOrCall && span == span.toLower();
        if (bareLowercase && span.size() < opts.minIdentChars) continue;
        const bool ambiguous =
            bareLowercase || (!scopedOrCall && isSingleCapitalisedWord(span));

        // Two reductions, IN THIS ORDER: `Foo::bar()` must become `bar`, never
        // `bar()`. Unstripped, the corpus's commonest candidate shape fails
        // SymbolQuery::isValidSymbol and turns into a verb refusal.
        QString needle = span;
        if (needle.endsWith(QLatin1String("()"))) needle.chop(2);
        const int scope = needle.lastIndexOf(QLatin1String("::"));
        if (scope >= 0) needle = needle.mid(scope + 2);
        if (!SymbolQuery::isValidSymbol(needle)) continue;  // >128 chars, etc.

        cands.push_back({span, needle, s.startLine + 1, s.startCol, ambiguous});
    }

    std::stable_sort(cands.begin(), cands.end(), [](const Candidate &a, const Candidate &b) {
        return a.line != b.line ? a.line < b.line : a.col < b.col;
    });
    return cands;
}

struct NeedleOrder {
    QStringList needles;
    qsizetype   unambiguous = 0;   // how many of the leading ones are
};

// Distinct needles in first-appearance order across `docs` — the set that
// costs a walk — but UNAMBIGUOUS ones first (ANTS-3692). Bare lowercase spans
// outnumber `()`/`::`/mixed-case ones about 17:1 across docs/*.md, and most
// are dropped unreported by the emission rule in scan(), so in document order
// the budget is spent on names nobody will be told about while the symbols the
// check exists for come back not_checked. A needle reachable by both shapes is
// claimed by the first pass, which is the stronger of its two claims.
NeedleOrder needleOrder(const QList<QVector<Candidate>> &docs) {
    NeedleOrder order;
    QSet<QString> seen;
    for (const bool ambiguousPass : {false, true}) {
        for (const QVector<Candidate> &cands : docs)
            for (const Candidate &c : cands)
                if (c.ambiguous == ambiguousPass && !seen.contains(c.needle)) {
                    seen.insert(c.needle);
                    order.needles << c.needle;
                }
        if (!ambiguousPass) order.unambiguous = order.needles.size();
    }
    return order;
}

// ANTS-6834 — last, a literal lookup for the names both walks left unresolved.
// An ambiguous span is dropped unless it resolved, so it is not asked about.
// ANTS-4917 — asked once per run, not once per document: each call greps the
// whole tree, and no deadline covers it. A batch keeps the names, at most 128
// characters each, inside one command-line argument.
void lookUpLiteralUses(const NeedleOrder &order, const Options &opts, Resolutions &out) {
    if (!opts.literalUses) return;
    constexpr qsizetype kLiteralBatch = 512;
    QStringList unwalked;
    for (qsizetype i = 0; i < order.unambiguous; ++i)
        if (out.state.value(order.needles.at(i)) == Resolution::Unresolved)
            unwalked << order.needles.at(i);
    for (qsizetype from = 0; from < unwalked.size(); from += kLiteralBatch) {
        const QStringList batch = unwalked.mid(from, kLiteralBatch);
        const LiteralUses literal = opts.literalUses(batch);
        for (const QString &needle : batch)
            if (const auto it = literal.found.constFind(needle); it != literal.found.cend()) {
                out.state[needle] = Resolution::Referenced;
                out.uses[needle]  = *it;
            } else if (!literal.complete) {
                out.state[needle] = Resolution::NotChecked;   // INV-7
            }
    }
}

// Resolves `order` in chunked walks of the project, then of each dependency,
// within opts' needle budget and deadline, then asks opts.literalUses about
// the rest. A needle the budget or deadline stops short of is NotChecked
// (INV-7).
Resolutions resolveNeedles(const NeedleOrder &order, const Options &opts) {
    Resolutions out;
    auto &state = out.state;
    auto &defs  = out.defs;
    auto &uses  = out.uses;   // ANTS-5357
    QElapsedTimer clock;
    clock.start();
    // ANTS-3680 — resolve a CHUNK of needles per tree walk instead of one, the
    // walk being the same walk every time. Between chunks is the only point at
    // which the deadline can fire and report the rest NotChecked honestly.
    // ANTS-4917 — a walk's cost is the tree's, not the chunk's: 1024 needles
    // take the CPU 128 do. Much larger chunks cost memory and CPU both (spec
    // § 4 has the figures).
    constexpr int kResolveChunk = 1024;
    QStringList pending;
    pending.reserve(kResolveChunk);

    QStringList depCandidates;   // ANTS-5669 — unresolved after the project walk

    auto flush = [&]() {
        if (pending.isEmpty()) return;
        SymbolQuery::Options so;
        so.maxResults = 50;
        so.recordFirstUse = true;   // ANTS-5357
        const QHash<QString, SymbolQuery::DefResult> batch =
            SymbolQuery::findDefinitions(opts.rootCanonical, pending, so);
        for (const QString &needle : std::as_const(pending)) {
            const SymbolQuery::DefResult r = batch.value(needle);
            ++out.needlesLookedUp;
            if (r.ok && !r.definitions.isEmpty()) {
                state[needle] = Resolution::Resolved;
                defs[needle]  = r.definitions;
                if (r.truncated) out.cut.insert(needle);
            } else if (r.ok && r.firstUse) {
                state[needle] = Resolution::Referenced;
                uses[needle]  = *r.firstUse;
            } else {
                state[needle] = Resolution::Unresolved;
                if (r.ok) depCandidates << needle;
            }
        }
        pending.clear();
    };

    for (const QString &needle : order.needles) {
        const bool outOfBudget =
            out.needlesLookedUp + pending.size() >= opts.maxSymbolsPerRun
            || opts.rootCanonical.isEmpty()
            || (opts.resolveDeadlineMs > 0 && clock.elapsed() >= opts.resolveDeadlineMs);
        if (outOfBudget) {
            state[needle] = Resolution::NotChecked;
            continue;
        }
        pending << needle;
        if (pending.size() >= kResolveChunk) flush();
    }
    flush();

    // ANTS-5669 — a name the project neither defines nor uses may come from a
    // FetchContent dependency, whose source sits under build/, which the
    // project walk skips. One walk per dependency, for those names only, after
    // every chunk: a walk per chunk spent Vestige's whole deadline. A name the
    // deadline stops short of was never looked up there, so it is NotChecked
    // (INV-7), not Unresolved.
    // A name the dependency's own code uses is `referenced`, as a project use
    // is (INV-12); a later dependency that DEFINES it still upgrades it.
    SymbolQuery::Options depOpts;
    depOpts.maxResults = 50;
    depOpts.recordFirstUse = true;
    for (const QString &dep : SymbolQuery::dependencyRoots(opts.rootCanonical)) {
        if (depCandidates.isEmpty()) break;
        if (opts.resolveDeadlineMs > 0 && clock.elapsed() >= opts.resolveDeadlineMs) {
            for (const QString &needle : std::as_const(depCandidates))
                if (state.value(needle) == Resolution::Unresolved)
                    state[needle] = Resolution::NotChecked;
            break;
        }
        const QString prefix = dep.mid(opts.rootCanonical.size() + 1) + QLatin1Char('/');
        const QHash<QString, SymbolQuery::DefResult> found =
            SymbolQuery::findDefinitions(dep, depCandidates, depOpts);
        for (qsizetype i = depCandidates.size() - 1; i >= 0; --i) {
            const QString &needle = depCandidates.at(i);
            const SymbolQuery::DefResult r = found.value(needle);
            QVector<SymbolQuery::DefMatch> d = r.definitions;
            if (d.isEmpty()) {
                if (r.firstUse && !uses.contains(needle)) {
                    state[needle] = Resolution::Referenced;
                    uses[needle]  = *r.firstUse;
                    uses[needle].file.prepend(prefix);
                }
                continue;
            }
            uses.remove(needle);
            for (SymbolQuery::DefMatch &m : d) m.file.prepend(prefix);
            state[needle] = Resolution::Resolved;
            defs[needle]  = d;
            if (r.truncated) out.cut.insert(needle);
            depCandidates.removeAt(i);
        }
    }
    lookUpLiteralUses(order, opts, out);
    return out;
}

}  // namespace

QString spanShape(const QString &span) {
    if (span.contains(QStringLiteral("()"))) return QStringLiteral("call");
    if (span.contains(QStringLiteral("::"))) return QStringLiteral("qualified");
    return QStringLiteral("bare");
}

QString resolutionStr(Resolution r) {
    switch (r) {
    case Resolution::Resolved:   return QStringLiteral("resolved");
    case Resolution::Unresolved: return QStringLiteral("unresolved");
    case Resolution::NotChecked: return QStringLiteral("not_checked");
    case Resolution::Referenced: return QStringLiteral("referenced");
    }
    return QString();
}

Resolutions resolveRun(const QStringList &texts, const Options &opts) {
    QList<QVector<Candidate>> docs;
    docs.reserve(texts.size());
    for (const QString &text : texts) docs << candidatesOf(text, opts);
    return resolveNeedles(needleOrder(docs), opts);
}

ScanResult scan(const QString &text, const QString &relPath, const Options &opts) {
    ScanResult res;
    const QVector<Candidate> cands = candidatesOf(text, opts);
    const NeedleOrder order = needleOrder({cands});

    // ANTS-7362 — a run's shared walks where the caller made them, else this
    // document's own.
    Resolutions own;
    if (!opts.resolved) {
        own = resolveNeedles(order, opts);
        res.needlesLookedUp = own.needlesLookedUp;
    }
    const Resolutions &found = opts.resolved ? *opts.resolved : own;
    const QHash<QString, Resolution> &state = found.state;
    const QHash<QString, QVector<SymbolQuery::DefMatch>> &defs = found.defs;
    const QHash<QString, SymbolQuery::CallMatch> &uses = found.uses;
    // Tracked over NEEDLES, not over emitted occurrences: an elided ambiguous
    // needle never reaches symbols[] (ANTS-3692), so deriving `truncated` from
    // notChecked > 0 would report a complete run over an incomplete one.
    bool anyNeedleElided = false;
    for (const QString &needle : order.needles)
        if (state.value(needle, Resolution::NotChecked) == Resolution::NotChecked)
            anyNeedleElided = true;

    for (const Candidate &c : std::as_const(cands)) {
        const Resolution r = state.value(c.needle, Resolution::NotChecked);

        // ANTS-3692 — an ambiguous span earns its place in the response only by
        // resolving. Sampled across docs/*.md, 60 of 100 bare lowercase spans
        // failed to resolve and every one was a JSON response key, a config key
        // or a refusal code (`counts`, `dry_run`, `truncated`); 7 resolved and
        // were real (`cmd_promote`, `redispatch`). Nothing here can tell an
        // unresolved key from genuine rot, so the engine stays silent instead of
        // guessing — § 2.3's report-never-judge rule, one level earlier.
        //
        // Resolution is the discriminator, deliberately NOT shape: requiring a
        // `::`/`()`/mixed-case span would drop shell, Python and Lua symbols
        // wholesale, since bare lowercase is those languages' naming convention.
        // ANTS-5470 — one capitalised word follows the same rule (isSingleCapitalisedWord).
        if (c.ambiguous && r != Resolution::Resolved) continue;

        Symbol sym;
        sym.symbol     = c.span;
        sym.docLine    = c.line;
        sym.docCol     = c.col;
        sym.resolution = r;
        sym.docFile    = relPath;
        if (sym.resolution == Resolution::Resolved) {
            sym.definitions = defs.value(c.needle);
            sym.definitionsCut = found.cut.contains(c.needle);
        }
        if (sym.resolution == Resolution::Referenced) sym.usedAt = uses.value(c.needle);
        res.symbols.push_back(sym);

        switch (sym.resolution) {
        case Resolution::Resolved:   ++res.resolved;   break;
        case Resolution::NotChecked: ++res.notChecked; break;
        case Resolution::Referenced: ++res.referenced; break;
        case Resolution::Unresolved: {
            ++res.unresolved;
            // ANTS-4359 — the SHAPE of the span the document wrote: `()` is
            // a claim about a function ("call"), `::` is "qualified", anything
            // else is "bare" (see ScanResult in docsymbols.h; the history is
            // ANTS-4359's).
            const QString shape = spanShape(c.span);
            if (shape == QLatin1String("call"))           ++res.unresolvedCall;
            else if (shape == QLatin1String("qualified")) ++res.unresolvedQualified;
            else                                          ++res.unresolvedBare;
            // ANTS-7158 — a bare name stays in symbols[] but raises no finding:
            // an environment variable or an outside library's type
            // (`SSL_CERT_FILE`, `QNetworkAccessManager`) reads exactly like rot.
            if (shape == QLatin1String("bare")) break;
            DocFinding::Finding f;
            f.verb = QStringLiteral("doc_symbols");
            f.kind = QStringLiteral("unresolved_symbol");
            f.file = relPath;
            f.line = c.line;
            f.message = c.span == c.needle
                            ? QStringLiteral("no definition found for `%1`").arg(c.needle)
                            : QStringLiteral("no definition found for `%1` (from `%2`)")
                                  .arg(c.needle, c.span);
            f.extra[QStringLiteral("shape")] = shape;
            // autoFixable stays false: a reader decides whether this is rot or
            // a forward reference, so there is nothing here to repair.
            f.emissionIndex = res.findings.size();
            res.findings.push_back(f);
            break;
        }
        }
    }

    res.total     = res.symbols.size();
    res.truncated = anyNeedleElided;
    return res;
}

namespace {

// ANTS-5313 INV-9 — the class, struct and namespace names enclosing `line`
// (1-based) in a C-family file, outermost first. Strings and comments are
// skipped so a brace inside one opens nothing; a brace whose head carries no
// class-key or `namespace` opens an unnamed scope (a function body, an
// initialiser), which still has to be popped.
//
// ANTS-6723 — `rust` names Rust's scopes instead: `mod`, `trait`, a type
// declaration, and an `impl` block, which names the type after any `for`.
// There a `'` opens a character literal only as `'x'` or `'\…'`; anything
// else is a lifetime (`impl<'a> Foo<'a>`), which would otherwise swallow the
// type name up to the next `'`.
QStringList enclosingScopes(const QStringList &lines, int line, bool rust = false) {
    static const QRegularExpression cNamed(QStringLiteral(
        "\\b(?:class|struct|union|namespace)\\s+(?:[A-Z_][A-Z0-9_]*\\s+)?"
        "([A-Za-z_]\\w*)[^;{()]*$"));
    static const QRegularExpression rustNamed(QStringLiteral(
        "^(?:#\\[[^\\]]*\\]\\s*)*(?:pub(?:\\([^)]*\\))?\\s+)?(?:unsafe\\s+)?"
        "(?:impl\\b(?:\\s*<.*?>)?\\s+(?:.*?\\bfor\\s+)?(?:[A-Za-z_]\\w*::)*"
        "|(?:mod|trait|struct|enum|union)\\s+)([A-Za-z_]\\w*)"));
    const QRegularExpression &named = rust ? rustNamed : cNamed;
    QStringList stack;
    QString head;
    bool inComment = false;
    for (int li = 0; li < line - 1 && li < lines.size(); ++li) {
        const QString &l = lines.at(li);
        for (qsizetype i = 0; i < l.size(); ++i) {
            const QChar c = l.at(i);
            if (inComment) {
                if (c == QLatin1Char('*') && i + 1 < l.size() && l.at(i + 1) == QLatin1Char('/')) {
                    inComment = false;
                    ++i;
                }
                continue;
            }
            if (c == QLatin1Char('/') && i + 1 < l.size()) {
                if (l.at(i + 1) == QLatin1Char('/')) break;
                if (l.at(i + 1) == QLatin1Char('*')) { inComment = true; ++i; continue; }
            }
            // A character literal is skipped like a string: `QLatin1Char('{')`
            // would otherwise open a scope. A digit separator (`1'000`) is
            // not a quote.
            bool quote = c == QLatin1Char('"');
            if (c == QLatin1Char('\'') && rust) {
                quote = (i + 1 < l.size() && l.at(i + 1) == QLatin1Char('\\'))
                        || (i + 2 < l.size() && l.at(i + 2) == QLatin1Char('\''));
                if (!quote) { head += c; continue; }
            } else if (c == QLatin1Char('\'')) {
                quote = !DigitSeparator::at(l, i);
            }
            if (quote) {
                qsizetype j = i + 1;
                while (j < l.size() && l.at(j) != c) j += (l.at(j) == QLatin1Char('\\')) ? 2 : 1;
                i = j;
                continue;
            }
            if (c == QLatin1Char('{')) {
                const auto m = named.match(head.trimmed());
                stack << (m.hasMatch() ? m.captured(1) : QString());
                head.clear();
            } else if (c == QLatin1Char('}')) {
                if (!stack.isEmpty()) stack.removeLast();
                head.clear();
            } else if (c == QLatin1Char(';')) {
                head.clear();
            } else {
                head += c;
            }
        }
        head += QLatin1Char(' ');
    }
    stack.removeAll(QString());
    return stack;
}

// Python: the `class` lines above `line` that each indent less than the last.
QStringList enclosingPyClasses(const QStringList &lines, int line) {
    static const QRegularExpression cls(QStringLiteral("^(\\s*)class\\s+([A-Za-z_]\\w*)"));
    if (line < 1 || line > lines.size()) return {};
    const QString &at = lines.at(line - 1);
    qsizetype indent = at.size() - at.trimmed().size();
    QStringList out;
    for (int li = line - 2; li >= 0 && indent > 0; --li) {
        const auto m = cls.match(lines.at(li));
        if (m.hasMatch() && m.captured(1).size() < indent) {
            out.prepend(m.captured(2));
            indent = m.captured(1).size();
        }
    }
    return out;
}

// ANTS-6723 — a Rust file is a module named by its path below `src/`:
// src/psn/utils.rs is `psn::utils`, src/net/mod.rs is `net`, and lib.rs and
// main.rs are the crate root, which adds nothing.
QStringList rustModulePath(const QString &file) {
    QString rel = file;
    const qsizetype src = rel.lastIndexOf(QLatin1String("src/"));
    if (src == 0 || (src > 0 && rel.at(src - 1) == QLatin1Char('/')))
        rel = rel.mid(src + 4);
    rel.chop(3);   // ".rs"
    QStringList parts = rel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (!parts.isEmpty()
        && (parts.last() == QLatin1String("mod") || parts.last() == QLatin1String("lib")
            || parts.last() == QLatin1String("main")))
        parts.removeLast();
    return parts;
}

// Does candidate `d` live inside `qual`? Its own signature decides when it
// is written qualified (`void Alpha::fire(`); otherwise the scopes enclosing
// its line do, and for a Rust file the module its path names. No root means
// only the signature or the path can confirm.
bool inQualifier(const SymbolQuery::DefMatch &d, const QString &qual, const QString &leaf,
                 const SourceLines &sourceLines, QHash<QString, QStringList> &fileCache) {
    const QRegularExpression written(
        QStringLiteral("([A-Za-z_]\\w*)\\s*(?:::|\\.)\\s*~?") + QRegularExpression::escape(leaf)
        + QStringLiteral("\\b"));
    const auto m = written.match(d.signature);
    if (m.hasMatch()) return m.captured(1) == qual;
    const bool rust = d.file.endsWith(QLatin1String(".rs"));
    if (rust && rustModulePath(d.file).contains(qual)) return true;
    if (!sourceLines) return false;
    auto it = fileCache.find(d.file);
    if (it == fileCache.end()) it = fileCache.insert(d.file, sourceLines(d.file));
    const QStringList chain = d.file.endsWith(QLatin1String(".py"))
                                  ? enclosingPyClasses(*it, d.line)
                                  : enclosingScopes(*it, d.line, rust);
    return chain.contains(qual);
}

}  // namespace

// ANTS-5313 — see docsymbols.h. Occurrences of one span share a resolution
// (scan() caches per needle), so the first occurrence decides — except that a
// resolved occurrence outranks an unresolved or unchecked one, should a future
// scan ever split them.
Locators locate(const QVector<Symbol> &symbols, const SourceLines &sourceLines) {
    QHash<QString, QStringList> fileCache;
    QHash<QString, const Symbol *> first;
    QStringList order;
    for (const Symbol &s : symbols) {
        auto it = first.find(s.symbol);
        if (it == first.end()) {
            first.insert(s.symbol, &s);
            order << s.symbol;
        } else if (s.resolution == Resolution::Resolved
                   && (*it)->resolution != Resolution::Resolved) {
            *it = &s;
        }
    }

    Locators out;
    for (const QString &name : std::as_const(order)) {
        // Never null: every name in `order` was inserted into `first` above.
        // The check is for GCC's -Wnull-dereference, which cannot see that.
        const Symbol *sp = first.value(name);
        if (!sp) continue;
        const Symbol &s = *sp;
        if (s.resolution == Resolution::NotChecked) { out.notChecked << name; continue; }
        if (s.resolution == Resolution::Unresolved) { out.unresolved << name; continue; }
        if (s.resolution == Resolution::Referenced) {
            if (s.usedAt)
                out.referenced.insert(name, s.usedAt->file + QLatin1Char(':')
                                                + QString::number(s.usedAt->line));
            continue;
        }

        // Distinct file:line per kind — a repeated match is one candidate.
        // A `local` row and a forward declaration are real declarations but
        // no place to send a reader (spec INV-8), so they are not candidates.
        static const QRegularExpression forwardDecl(QStringLiteral(
            "^(?:template\\s*<[^>]*>\\s*)?(?:class|struct|union|enum(?:\\s+class|\\s+struct)?)"
            "\\s+(?:[A-Z_][A-Z0-9_]*\\s+)?[A-Za-z_]\\w*\\s*;"));
        // INV-9 — `A::b` keeps only the candidates that live inside `A`;
        // with several qualifiers the innermost is checked. The default mode
        // resolves on the leaf (ANTS-3661 INV-2), which suits a candidate
        // list; a single answer must not cross into another class.
        QString bare = name;
        if (bare.endsWith(QLatin1String("()"))) bare.chop(2);
        const qsizetype sep = bare.lastIndexOf(QLatin1String("::"));
        QString qual;
        if (sep > 0) {
            qual = bare.left(sep);
            qual = qual.section(QStringLiteral("::"), -1);  // the innermost qualifier
        }
        const QString leaf = sep > 0 ? bare.mid(sep + 2) : bare;

        QStringList defs, decls;
        bool declaredElsewhere = false;
        for (const SymbolQuery::DefMatch &d : s.definitions) {
            if (!qual.isEmpty() && !inQualifier(d, qual, leaf, sourceLines, fileCache))
                continue;
            if (d.kind == QLatin1String("local")
                || forwardDecl.match(d.signature).hasMatch()) {
                declaredElsewhere = true;
                continue;
            }
            const QString loc = d.file + QLatin1Char(':') + QString::number(d.line);
            QStringList &bucket =
                d.kind == QLatin1String("definition") ? defs : decls;
            if (!bucket.contains(loc)) bucket << loc;
        }
        const QStringList &pick = defs.isEmpty() ? decls : defs;
        if (pick.size() == 1)      out.located.insert(name, pick.first());
        else if (pick.size() > 1) {
            out.ambiguous.insert(name, int(pick.size()));
            // The resolver keeps definitions ahead of the rest, so a kept
            // declaration or local shows that every definition was kept.
            const bool countedCut = s.definitionsCut
                && (defs.isEmpty()
                    || std::none_of(s.definitions.cbegin(), s.definitions.cend(),
                                    [](const SymbolQuery::DefMatch &d) {
                        return d.kind == QLatin1String("declaration")
                            || d.kind == QLatin1String("local");
                    }));
            if (countedCut) out.ambiguousAtLeast << name;
        }
        else if (declaredElsewhere) out.declaredOnly << name;
        else                       out.unresolved << name;  // resolved with no match
    }
    return out;
}

}  // namespace DocSymbols
