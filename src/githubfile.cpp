// ANTS-5347 — see githubfile.h.
//
// The contents API answers a folder with a list and a file with its bytes; a
// file over 1 MB comes without them, so its blob is asked for by id. The bytes
// go to a private temporary file, so ReadRegion slices them as it would a
// project file, language and all. GET only: no field is ever passed to gh,
// which would turn the call into a POST.

#include "githubfile.h"

#include "ghcli.h"
#include "mcprefusal.h"
#include "readregion.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringList>
#include <QTemporaryDir>
#include <QUrl>

#include <algorithm>
#include <limits>

namespace GithubFile {
namespace {

constexpr int kCallMs = 20 * 1000;
constexpr int kDefaultMatches = 200;
constexpr int kMaxMatches = 2000;
constexpr int kMaxContext = 20;

QJsonObject refuse(const char *code, const QString &message) {
    return mcp::refusal(QString::fromLatin1(code), QStringLiteral("github_file: ") + message);
}

bool plainText(const QString &s) {
    return std::none_of(s.cbegin(), s.cend(), [](QChar c) { return c.isSpace() || !c.isPrint(); });
}

// The path percent-encoded piece by piece, or empty where it is no plain
// relative path. "" names the repository's top folder, given as ".".
bool encodePath(const QString &path, QString *out) {
    QStringList parts;
    if (path != QLatin1String(".")) {
        for (const QString &p : path.split(QLatin1Char('/'))) {
            if (p.isEmpty() || p == QLatin1String(".") || p == QLatin1String("..")) return false;
            if (std::any_of(p.cbegin(), p.cend(), [](QChar c) { return !c.isPrint() || c == QLatin1Char('\\'); }))
                return false;
            parts.append(QString::fromLatin1(QUrl::toPercentEncoding(p)));
        }
    }
    *out = parts.join(QLatin1Char('/'));
    return true;
}

// One `gh api` GET. A failed call sets `*refusal`.
QJsonDocument get(const QString &dir, const QString &endpoint, QJsonObject *refusal) {
    const GhCli::Call c = GhCli::run(dir, {QStringLiteral("api"), endpoint}, kCallMs);
    if (!c.started) {
        *refusal = refuse("runner_missing", QStringLiteral("gh did not start; install the GitHub CLI"));
        return {};
    }
    const QJsonDocument reply = QJsonDocument::fromJson(c.out);
    if (c.exitCode == 0 && !reply.isNull()) return reply;
    // gh prints GitHub's error body on stdout. A 404 is the caller's to fix.
    if (reply.object().value(QStringLiteral("status")).toVariant().toString() == QLatin1String("404")) {
        *refusal = refuse("not_found", QStringLiteral("GitHub says \"%1\": no such repository, ref or path, or "
                                                      "a private repository this gh login cannot read")
                                           .arg(reply.object().value(QStringLiteral("message")).toString()));
        return {};
    }
    *refusal = refuse("github_unavailable",
                      c.timedOut ? QStringLiteral("the gh call ran out of time")
                                 : QStringLiteral("the gh call failed; see stderr_tail (gh auth status)"));
    (*refusal)[QStringLiteral("stderr_tail")] = GhCli::errorTail(c);
    return {};
}

QJsonObject folderReply(const QJsonArray &listed) {
    QJsonArray entries;
    for (const QJsonValue &v : listed) {
        const QJsonObject e = v.toObject();
        QJsonObject o{{QStringLiteral("name"), e.value(QStringLiteral("name"))},
                      {QStringLiteral("type"), e.value(QStringLiteral("type"))}};
        if (e.value(QStringLiteral("type")).toString() == QLatin1String("file"))
            o[QStringLiteral("size")] = e.value(QStringLiteral("size"));
        entries.append(o);
    }
    return {{QStringLiteral("ok"), true},
            {QStringLiteral("kind"), QStringLiteral("dir")},
            {QStringLiteral("count"), entries.size()},
            // The contents API lists no more, and does not say when it stops.
            {QStringLiteral("truncated"), entries.size() >= 1000},
            {QStringLiteral("entries"), entries}};
}

// Keeps the lines `re` matches, and `context` lines either side of each.
// Returns 0, or the line where the match engine gave up: a pattern that
// backtracks too far would otherwise read as no match there.
int keepMatches(QJsonObject &env, const QRegularExpression &re, int context, int maxResults) {
    const QJsonArray lines = env.take(QStringLiteral("lines")).toArray();
    const int n = int(lines.size());
    QList<int> hits;
    int total = 0;
    for (int i = 0; i < n; ++i) {
        const QRegularExpressionMatch m = re.match(lines.at(i).toString());
        if (!m.isValid()) return i + 1;
        if (!m.hasMatch()) continue;
        if (++total <= maxResults) hits.append(i);
    }
    QJsonArray matches;
    int next = 0;   // the first line not yet given
    for (qsizetype h = 0; h < hits.size(); ++h) {
        // A later match inside this one's context is a match, not context.
        const int stop = std::min(n - 1, hits.at(h) + context);
        for (int i = std::max(next, hits.at(h) - context); i <= stop; ++i) {
            QJsonObject o{{QStringLiteral("line"), i + 1}, {QStringLiteral("text"), lines.at(i)}};
            if (!std::binary_search(hits.cbegin(), hits.cend(), i)) o[QStringLiteral("context")] = true;
            matches.append(o);
        }
        next = stop + 1;
    }
    for (const char *k : {"start_line", "end_line", "returned"}) env.remove(QLatin1String(k));
    env[QStringLiteral("matches")] = matches;
    env[QStringLiteral("matches_total")] = total;
    env[QStringLiteral("lines_searched")] = n;
    if (total > maxResults) env[QStringLiteral("matches_truncated")] = true;
    return 0;
}

} // namespace

QJsonObject run(const QString &dir, const QJsonObject &args, bool redactSecrets) {
    static const QRegularExpression repoRe(
        QStringLiteral("^[A-Za-z0-9][A-Za-z0-9-]*/(?!\\.{1,2}\\z)[A-Za-z0-9._-]+\\z"));
    const QString repo = args.value(QStringLiteral("repo")).toString();
    const QString ref = args.value(QStringLiteral("ref")).toString();
    const QString path = args.value(QStringLiteral("path")).toString();
    if (!repoRe.match(repo).hasMatch())
        return refuse("bad_args", QStringLiteral("\"repo\" must be a GitHub owner/name"));
    if (args.contains(QStringLiteral("ref"))
        && (ref.isEmpty() || ref.startsWith(QLatin1Char('-')) || ref.contains(QLatin1String("..")) || !plainText(ref)))
        return refuse("bad_args", QStringLiteral("\"ref\" must be a tag, branch or commit"));
    QString encoded;
    if (path.isEmpty() || !encodePath(path, &encoded))
        return refuse(path.isEmpty() ? "bad_args" : "bad_path",
                      QStringLiteral("\"path\" must be a path from the repository's top folder, or \".\" for that folder"));

    ReadRegion::Options opts;
    opts.symbol = args.value(QStringLiteral("symbol")).toString();
    opts.section = args.value(QStringLiteral("section")).toString();
    opts.maxBytes = args.value(QStringLiteral("max_bytes")).toInt(0);
    opts.redactSecrets = redactSecrets;
    const QString pattern = args.value(QStringLiteral("pattern")).toString();
    const bool lines = args.contains(QStringLiteral("start_line")) || args.contains(QStringLiteral("end_line"));
    const int selectors =
        int(lines) + int(!opts.symbol.isEmpty()) + int(!opts.section.isEmpty()) + int(!pattern.isEmpty());
    if (selectors > 1)
        return refuse("bad_args", QStringLiteral("give one of pattern, start_line/end_line, symbol and section, or none"));
    const QRegularExpression re(pattern);
    if (!re.isValid())
        return refuse("bad_args", QStringLiteral("\"pattern\" is not a regular expression: %1").arg(re.errorString()));
    int context = 0, maxResults = 0;
    const QString verb = QStringLiteral("github_file");
    constexpr int kLastLine = std::numeric_limits<int>::max();
    for (const QJsonObject &bad :
         {mcp::boundedInt(args, verb, QStringLiteral("context"), 0, 0, kMaxContext, &context),
          mcp::boundedInt(args, verb, QStringLiteral("max_results"), kDefaultMatches, 1, kMaxMatches, &maxResults),
          mcp::boundedInt(args, verb, QStringLiteral("start_line"), 1, 1, kLastLine, &opts.startLine)})
        if (!bad.isEmpty()) return bad;
    // As read_region: start_line alone is one line. Neither is the whole file.
    const int endDefault = args.contains(QStringLiteral("start_line")) ? opts.startLine : kLastLine;
    if (const QJsonObject bad = mcp::boundedInt(args, verb, QStringLiteral("end_line"), endDefault,
                                                opts.startLine, kLastLine, &opts.endLine);
        !bad.isEmpty())
        return bad;

    QString endpoint = QStringLiteral("repos/") + repo + QStringLiteral("/contents/") + encoded;
    if (!ref.isEmpty()) endpoint += QStringLiteral("?ref=") + QString::fromLatin1(QUrl::toPercentEncoding(ref));
    QJsonObject refusal;
    const QJsonDocument got = get(dir, endpoint, &refusal);
    if (!refusal.isEmpty()) return refusal;

    const auto named = [&](QJsonObject env) {
        env[QStringLiteral("repo")] = repo;
        // Absent, GitHub read the default branch.
        env[QStringLiteral("ref")] = ref.isEmpty() ? QJsonValue() : QJsonValue(ref);
        env[QStringLiteral("path")] = path;
        return env;
    };
    if (got.isArray()) {
        if (selectors > 0)
            return refuse("bad_args", QStringLiteral("\"%1\" is a folder: give the path alone to list it").arg(path));
        return named(folderReply(got.array()));
    }

    const QJsonObject file = got.object();
    const QString type = file.value(QStringLiteral("type")).toString();
    if (type != QLatin1String("file"))
        return refuse("bad_path", QStringLiteral("\"%1\" is a %2, not a file").arg(path, type));
    const double size = file.value(QStringLiteral("size")).toDouble();
    if (size > ReadRegion::kMaxBytesCeiling)
        return refuse("too_large", QStringLiteral("\"%1\" is %2 bytes; the limit is %3")
                                       .arg(path).arg(qint64(size)).arg(ReadRegion::kMaxBytesCeiling));
    const QString sha = file.value(QStringLiteral("sha")).toString();
    QString content = file.value(QStringLiteral("content")).toString();
    if (content.isEmpty() && size > 0) {
        const QJsonDocument blob = get(dir, QStringLiteral("repos/") + repo + QStringLiteral("/git/blobs/") + sha, &refusal);
        if (!refusal.isEmpty()) return refusal;
        content = blob.object().value(QStringLiteral("content")).toString();
    }
    const QByteArray bytes = QByteArray::fromBase64(content.toLatin1());
    if (bytes.size() != qsizetype(size))
        return refuse("github_unavailable", QStringLiteral("GitHub sent %1 of the file's %2 bytes")
                                                .arg(bytes.size()).arg(qint64(size)));

    // The file's own name, so ReadRegion reads its language from it.
    QTemporaryDir tmp;
    QFile f(tmp.filePath(path.section(QLatin1Char('/'), -1)));
    if (!tmp.isValid() || !f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.flush())
        return refuse("io_error", QStringLiteral("could not write a temporary file: %1").arg(f.errorString()));
    f.close();
    opts.hasLine = opts.symbol.isEmpty() && opts.section.isEmpty();
    if (!pattern.isEmpty()) opts.maxBytes = ReadRegion::kMaxBytesCeiling;   // search it all
    QJsonObject env = ReadRegion::extract(f.fileName(), opts);
    if (!env.value(QStringLiteral("ok")).toBool()) {
        env[QStringLiteral("error")] = env.value(QStringLiteral("error")).toString()
                                           .replace(QLatin1String("read_region: "), QLatin1String("github_file: "));
        return named(env);
    }
    if (!pattern.isEmpty()) {
        // ReadRegion charges each line a little more than its bytes, so a file
        // just under the limit can still be cut: a count of part of it is wrong.
        if (env.value(QStringLiteral("truncated")).toBool())
            return refuse("too_large", QStringLiteral("\"%1\" is too long to search whole").arg(path));
        if (const int line = keepMatches(env, re, context, maxResults); line > 0)
            return refuse("bad_args", QStringLiteral("\"pattern\" backtracks too far on line %1; make it simpler")
                                          .arg(line));
    }
    env[QStringLiteral("kind")] = QStringLiteral("file");
    env[QStringLiteral("sha")] = sha;
    env[QStringLiteral("size")] = size;
    return named(env);
}

} // namespace GithubFile
