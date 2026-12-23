// function_sizes (ANTS-5787) — the longest functions in the given paths.

#include "functionsizes.h"
#include "pathvalidation.h"

#include "codewalk.h"
#include "digitseparator.h"
#include "mcprefusal.h"
#include "fileoutline.h"
#include "readregion.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>

#include <algorithm>
#include <limits>
#include <tuple>

namespace FunctionSizes {

namespace {

int indentOf(const QString &line) {
    int n = 0;
    for (const QChar c : line) {
        if (c == QLatin1Char(' ')) ++n;
        else if (c == QLatin1Char('\t')) n += 8;
        else break;
    }
    return n;
}

// `code` without its `//` and `/* */` comments. Quoted text is kept, so a
// comment opener inside it is not one.
QString withoutComments(const QString &code) {
    QString out;
    QChar quote;
    for (qsizetype i = 0; i < code.size(); ++i) {
        const QChar c = code.at(i);
        const QChar next = i + 1 < code.size() ? code.at(i + 1) : QChar();
        if (!quote.isNull()) {
            if (c == QLatin1Char('\\')) {
                out += c;
                ++i;
                out += next;
                continue;
            }
            if (c == quote) quote = QChar();
        } else if (c == QLatin1Char('/') && next == QLatin1Char('/')) {
            break;
        } else if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
            const qsizetype end = code.indexOf(QLatin1String("*/"), i + 2);
            if (end < 0) break;
            i = end + 1;
            continue;
        } else if (c == QLatin1Char('"')
                   || (c == QLatin1Char('\'') && CharLiteral::opensAt(code, i))) {
            quote = c;
        }
        out += c;
    }
    return out;
}

bool isBlankOrComment(const QString &line) {
    const QString t = line.trimmed();
    return t.isEmpty() || t.startsWith(QLatin1Char('#'));
}

// Python has no closing brace: a body ends at its last non-blank line before
// the next line indented no deeper than the `def`. Nesting counts the
// distinct deeper indentation levels open at once.
int pythonEnd(const QStringList &lines, int defLine, int *maxDepth) {
    const int defIndent = indentOf(lines.at(defLine - 1));
    int end = 0;
    QList<int> open;
    int deepest = 0;
    for (int n = defLine + 1; n <= lines.size(); ++n) {
        const QString &line = lines.at(n - 1);
        if (isBlankOrComment(line)) continue;
        const int indent = indentOf(line);
        if (indent <= defIndent) break;
        while (!open.isEmpty() && open.last() >= indent) open.removeLast();
        open.append(indent);
        deepest = qMax(deepest, int(open.size()));
        end = n;
    }
    *maxDepth = deepest;
    return end;
}

} // namespace

TopLevel topLevelCode(const QStringList &lines, const QList<Function> &measured) {
    QList<bool> inFunction(lines.size() + 1, false);
    for (const Function &f : measured)
        for (int n = f.bodyStart; n <= f.bodyEnd && n <= lines.size(); ++n) inFunction[n] = true;
    TopLevel t;
    for (int n = 1; n <= lines.size(); ++n) {
        if (inFunction.at(n) || isBlankOrComment(lines.at(n - 1))) continue;
        ++t.lines;
        if (t.firstLine == 0) t.firstLine = n;
        t.lastLine = n;
    }
    return t;
}

QList<Function> measure(const QString &absPath, const QStringList &lines,
                        QList<Unmeasured> *unmeasured, QString *languageOut,
                        const QString &containRoot) {
    QList<Function> out;
    const QJsonObject outline = FileOutline::compute(
        absPath, FileOutline::Mode::Auto, /*includeDocComment=*/false,
        FileOutline::kMaxSymbolsCap, /*withSizes=*/false, /*maxHeadingLevel=*/0,
        containRoot);
    const QString language = outline.value(QStringLiteral("language")).toString();
    if (languageOut) *languageOut = language;
    const FileOutline::BodyEnd bodyEnd = FileOutline::bodyEndFor(language);
    const bool python = bodyEnd == FileOutline::BodyEnd::Indent;
    // Ruby closes a body with `end`, which the brace scan cannot see.
    const bool keywordDelimited = bodyEnd == FileOutline::BodyEnd::Keyword;
    const QJsonArray symbols = outline.value(QStringLiteral("symbols")).toArray();
    // Every symbol's line, sorted once: the next-symbol lookup below was a
    // scan of the whole outline per function, quadratic in the file's symbols.
    QList<int> symbolLines;
    symbolLines.reserve(symbols.size());
    for (const QJsonValue other : symbols)
        symbolLines.append(other.toObject().value(QStringLiteral("line")).toInt());
    std::sort(symbolLines.begin(), symbolLines.end());
    for (qsizetype i = 0; i < symbols.size(); ++i) {
        const QJsonObject s = symbols.at(i).toObject();
        if (s.value(QStringLiteral("kind")).toString() != QLatin1String("func")) continue;
        // A declaration has no body. The signature is the raw line, so its
        // comments come off before the `;` test.
        if (withoutComments(s.value(QStringLiteral("signature")).toString())
                .trimmed().endsWith(QLatin1Char(';')))
            continue;
        Function f;
        f.symbol = s.value(QStringLiteral("name")).toString();
        f.bodyStart = s.value(QStringLiteral("line")).toInt();
        if (f.bodyStart < 1 || f.bodyStart > lines.size()) continue;
        if (keywordDelimited) {
            unmeasured->append({f.symbol, f.bodyStart, QStringLiteral("closes with `end`, not a brace")});
            continue;
        }
        if (python) {
            f.bodyEnd = pythonEnd(lines, f.bodyStart, &f.nestingDepth);
        } else if (bodyEnd == FileOutline::BodyEnd::NextSymbol) {
            // ANTS-6801 — a label has no closing mark: its code runs until the
            // next symbol, less the blank lines before it.
            const auto next = std::upper_bound(symbolLines.cbegin(),
                                               symbolLines.cend(), f.bodyStart);
            f.bodyEnd = next != symbolLines.cend() ? qMin(*next - 1, int(lines.size()))
                                                   : int(lines.size());
            while (f.bodyEnd > f.bodyStart && lines.at(f.bodyEnd - 1).trimmed().isEmpty())
                --f.bodyEnd;
        } else if (bodyEnd == FileOutline::BodyEnd::EndCommand) {
            for (int n = f.bodyStart + 1; n <= lines.size() && f.bodyEnd == 0; ++n)
                if (FileOutline::isEndCommand(lines.at(n - 1))) f.bodyEnd = n;
        } else {
            // A body's opening brace comes before the next symbol starts. An
            // expression-bodied function (`fun f() = x`) has none, and the
            // scan would otherwise take the next function's braces as its own.
            const auto next = std::upper_bound(symbolLines.cbegin(),
                                               symbolLines.cend(), f.bodyStart);
            const int nextSymbol = next != symbolLines.cend()
                                       ? qMin(*next, int(lines.size()) + 1)
                                       : int(lines.size()) + 1;
            int openLine = 0;
            f.bodyEnd = ReadRegion::braceBalancedEndLine(
                lines, f.bodyStart, &f.nestingDepth, &openLine,
                language == QLatin1String("sh") ? ReadRegion::BraceLexis::Shell
                                                : ReadRegion::BraceLexis::CFamily);
            if (openLine >= nextSymbol) f.bodyEnd = 0;
        }
        if (f.bodyEnd < f.bodyStart) {
            unmeasured->append({f.symbol, f.bodyStart, QStringLiteral("no body the scan could find")});
            continue;
        }
        out.append(f);
    }
    return out;
}

QJsonObject run(const QString &rootCanonical, const QJsonObject &args) {
    const QString verb = QStringLiteral("function_sizes");
    int top = 0;
    const QJsonObject bad =
        mcp::boundedInt(args, verb, QStringLiteral("top"), kDefaultTop, 1, kMaxTop, &top);
    if (!bad.isEmpty()) return bad;
    // ANTS-7872, ANTS-6429 — only functions this long, and pages past `top`.
    int minLines = 1, offset = 0;
    for (const auto &[key, from, value] : {std::tuple("min_lines", 1, &minLines),
                                           std::tuple("offset", 0, &offset)}) {
        const QJsonObject wrong = mcp::boundedInt(args, verb, QLatin1String(key), from, from,
                                                  std::numeric_limits<int>::max(), value);
        if (!wrong.isEmpty()) return wrong;
    }
    // ANTS-7305 — per_path: top applies to each paths entry, not to the whole set.
    const bool perPath = args.value(QStringLiteral("per_path")).toBool();
    QList<QPair<QString, QString>> groups;   // {entry as given, its root-relative path}
    if (perPath) {
        const QDir rootDir(rootCanonical);
        for (const QJsonValue v : args.value(QStringLiteral("paths")).toArray()) {
            const QString raw = v.toString();
            const QFileInfo fi(QDir::isAbsolutePath(raw) ? raw : rootCanonical + QLatin1Char('/') + raw);
            groups.append({raw, rootDir.relativeFilePath(fi.canonicalFilePath())});
        }
        if (groups.isEmpty())
            return mcp::refusal(QStringLiteral("bad_args"),
                                QStringLiteral("%1: \"per_path\" needs \"paths\"").arg(verb));
    }
    const CodeWalk::Result files = CodeWalk::collectFromArgs(rootCanonical, args, verb);
    if (!files.refusal.isEmpty()) return files.refusal;

    struct Row {
        QString file;
        Function f;
        int lines() const { return f.bodyEnd - f.bodyStart + 1; }
    };
    struct TopRow {
        QString file;
        TopLevel t;
    };
    QList<TopRow> topRows;
    int topLevelLines = 0;
    QList<Row> rows;
    QJsonArray unmeasuredRows;
    int unmeasured = 0;
    int unmeasuredSeen = 0;
    int grewTooLarge = 0;
    const QDir root(rootCanonical);
    for (const QString &abs : files.files) {
        QFile in;   // ANTS-6454 — re-checked at the open, not only at the walk
        if (!PathValidation::openInsideProject(in, rootCanonical, abs)) continue;
        // ANTS-6501 — the walk's size check can be stale; stop at the limit.
        QStringList lines;
        qint64 bytesRead = 0;
        while (!in.atEnd() && bytesRead <= CodeWalk::kMaxFileBytes) {
            const QByteArray line = in.readLine(CodeWalk::kMaxFileBytes + 1);
            bytesRead += line.size();
            lines.append(QString::fromUtf8(line));
        }
        if (bytesRead > CodeWalk::kMaxFileBytes) {
            ++grewTooLarge;
            continue;
        }
        const QString rel = root.relativeFilePath(abs);
        QList<Unmeasured> skipped;
        QString language;
        // ANTS-7371 — the outline re-opens the file, so it re-checks too.
        const QList<Function> measured = measure(abs, lines, &skipped, &language,
                                                 rootCanonical);
        for (const Function &f : measured)
            rows.append({rel, f});
        // Only where a file's top level runs as a program. A C++ file's is
        // declarations, which would crowd out the rows this reports.
        if (language == QLatin1String("sh") || language == QLatin1String("py")) {
            const TopLevel t = topLevelCode(lines, measured);
            topLevelLines += t.lines;
            if (t.lines > 0) topRows.append({rel, t});
        }
        unmeasured += int(skipped.size());
        for (const Unmeasured &u : std::as_const(skipped)) {
            if (++unmeasuredSeen <= offset) continue;
            if (unmeasuredRows.size() >= top) break;
            unmeasuredRows.append(QJsonObject{{QStringLiteral("file"), rel},
                                              {QStringLiteral("symbol"), u.symbol},
                                              {QStringLiteral("line"), u.line},
                                              {QStringLiteral("why"), u.why}});
        }
    }
    const int measuredTotal = int(rows.size());
    rows.removeIf([minLines](const Row &r) { return r.lines() < minLines; });
    std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) {
        if (a.lines() != b.lines()) return a.lines() > b.lines();
        if (a.file != b.file) return a.file < b.file;
        return a.f.bodyStart < b.f.bodyStart;
    });

    // The first paths entry holding a file is its group; "." holds every file.
    const auto groupOf = [&groups](const QString &file) -> int {
        for (int g = 0; g < groups.size(); ++g) {
            const QString &rel = groups.at(g).second;
            if (rel == QLatin1String(".") || file == rel
                || file.startsWith(rel + QLatin1Char('/')))
                return g;
        }
        return -1;
    };
    // Rows seen so far in each group; one group for all of them without per_path.
    QList<qsizetype> seen(qMax<qsizetype>(1, groups.size()), 0);
    const qsizetype pageEnd = qsizetype(offset) + top;
    bool more = unmeasured > pageEnd;
    QJsonArray functions;
    for (const Row &r : std::as_const(rows)) {
        const int g = perPath ? groupOf(r.file) : -1;
        if (perPath && g < 0) continue;
        const qsizetype at = seen[qMax(g, 0)]++;
        more = more || at >= pageEnd;
        if (at < offset || at >= pageEnd) continue;
        QJsonObject o;
        if (g >= 0) o[QStringLiteral("path")] = groups.at(g).first;
        o[QStringLiteral("id")] =
            QStringLiteral("%1:%2:%3").arg(r.file).arg(r.f.bodyStart).arg(r.f.symbol);
        o[QStringLiteral("file")] = r.file;
        o[QStringLiteral("symbol")] = r.f.symbol;
        o[QStringLiteral("lines")] = r.lines();
        o[QStringLiteral("body_start")] = r.f.bodyStart;
        o[QStringLiteral("body_end")] = r.f.bodyEnd;
        o[QStringLiteral("nesting_depth")] = r.f.nestingDepth;
        functions.append(o);
    }

    std::sort(topRows.begin(), topRows.end(), [](const TopRow &a, const TopRow &b) {
        if (a.t.lines != b.t.lines) return a.t.lines > b.t.lines;
        return a.file < b.file;
    });
    QJsonArray topLevel;
    more = more || topRows.size() > pageEnd;
    for (const TopRow &r : topRows.mid(offset, top))
        topLevel.append(QJsonObject{{QStringLiteral("file"), r.file},
                                    {QStringLiteral("lines"), r.t.lines},
                                    {QStringLiteral("first_line"), r.t.firstLine},
                                    {QStringLiteral("last_line"), r.t.lastLine}});

    QJsonObject scanned = CodeWalk::scannedSummary(files);
    scanned[QStringLiteral("files")] = int(files.files.size()) - grewTooLarge;
    scanned[QStringLiteral("skipped_too_large")] = files.skippedTooLarge + grewTooLarge;
    scanned[QStringLiteral("functions_measured")] = measuredTotal;
    if (minLines > 1) scanned[QStringLiteral("functions_at_min_lines")] = int(rows.size());
    scanned[QStringLiteral("unmeasured")] = unmeasured;
    scanned[QStringLiteral("top_level_lines")] = topLevelLines;
    QJsonObject env;
    env[QStringLiteral("ok")] = true;
    env[QStringLiteral("functions")] = functions;
    env[QStringLiteral("top")] = top;
    if (more) env[QStringLiteral("next_offset")] = double(pageEnd);
    env[QStringLiteral("scanned")] = scanned;
    env[QStringLiteral("unmeasured")] = unmeasuredRows;
    env[QStringLiteral("top_level")] = topLevel;
    env[QStringLiteral("not_covered")] = QJsonArray{QStringLiteral(
        "a language file_outline does not read, such as Lua or an extensionless script with a "
        "shebang other than shell or Python, whose functions and top-level code are not "
        "measured even when named")};
    return env;
}

} // namespace FunctionSizes
