// ANTS-1250 — gitwrap implementation. See gitwrap.h.

#include "gitwrap.h"
#include "processdrain.h"
#include "hostexec.h"   // ANTS-5527 — tools run on the host inside a Flatpak

#include <QProcess>
#include <QRegularExpression>

#include <algorithm>

namespace GitWrap {

namespace {
constexpr int kStartWaitMs = 5000;  // ANTS-6650 — the longest wait for exec
}  // namespace

Result run(const QString &workingDir, const QStringList &argv,
           int maxStdoutBytes) {
    // ANTS-1250-INV-12: wall-clock kill at kWallBudgetMs.
    return runWithin(workingDir, argv, maxStdoutBytes, kWallBudgetMs, false);
}

Result runWithin(const QString &workingDir, const QStringList &argv,
                 int maxStdoutBytes, int budgetMs, bool cLocale) {
    Result r;
    QProcess p;
    p.setWorkingDirectory(workingDir);
    p.setProcessChannelMode(QProcess::SeparateChannels);
    QProcessEnvironment env = readOnlyEnvironment();   // ANTS-4999
    if (cLocale) env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    p.setProcessEnvironment(env);
    // ANTS-1250-INV-6: argv form of QProcess::start. Never the
    // shell-interpolated single-string form.
    HostExec::start(p, QStringLiteral("git"), argv);
    // ANTS-6650 — a missing git fails at once; a slow start on a loaded
    // machine is not a missing git, so wait up to the run's own budget.
    if (!p.waitForStarted(std::clamp(budgetMs, 1, kStartWaitMs))) {
        r.started = false;
        return r;
    }
    r.started = true;

    // ANTS-6512 — ProcessDrain reads both channels as git writes them, so
    // QProcess never holds more than one read and the caps bound memory. Past
    // a cap the bytes are dropped and git runs on to its own exit code. A
    // negative maxStdoutBytes keeps all of stdout (ANTS-1839).
    // ANTS-1250-INV-12: wall-clock kill at budgetMs, SIGTERM, kKillGraceMs
    // grace, then SIGKILL.
    ProcessDrain::Result out = ProcessDrain::run(
        p, std::max(budgetMs, 0), maxStdoutBytes, ProcessDrain::Keep::Head,
        kKillGraceMs, kStderrCapBytes);
    r.stdoutBytes = std::move(out.bytes);
    r.stdoutTruncated = out.truncated;
    r.stderrTail = std::move(out.stderrBytes);
    r.timedOut = out.timedOut;
    r.exitCode = p.exitCode();
    r.crashed  = (p.exitStatus() != QProcess::NormalExit) && !r.timedOut;
    // ANTS-7028 — inside a Flatpak, flatpak-spawn starts even when the host
    // has no git; its refusal means git is missing, not that git failed.
    if (HostExec::hostStartFailed(HostExec::inFlatpak(), r.exitCode, r.stderrTail))
        r.started = false;
    return r;
}

QVector<DiffFile> parseDiffHunks(const QByteArray &unifiedDiff,
                                 bool includeLines) {
    QVector<DiffFile> out;
    // "@@ -oldStart[,oldCount] +newStart[,newCount] @@ [section]"
    static const QRegularExpression hunkRe(
        QStringLiteral("^@@ -(\\d+)(?:,(\\d+))? \\+(\\d+)(?:,(\\d+))? @@"));

    DiffFile cur;
    bool haveFile = false;
    auto flush = [&]() {
        // Emit only files that carry a content hunk — a pure rename / mode
        // change has a `diff --git` header but no `@@`, and numstat mode
        // already reports those.
        if (haveFile && !cur.path.isEmpty() && !cur.hunks.isEmpty())
            out.append(cur);
        cur = DiffFile();
        haveFile = false;
    };

    const QList<QByteArray> raw = unifiedDiff.split('\n');
    for (const QByteArray &lb : raw) {
        const QString line = QString::fromUtf8(lb);
        if (line.startsWith(QLatin1String("diff --git "))) {
            flush();
            haveFile = true;
            continue;
        }
        // ANTS-5111 — a merge-conflict combined diff (`diff --cc` /
        // `diff --combined`) starts a new file too. Its `@@@` hunks are not
        // two-way hunks this parser understands, so the section is skipped;
        // before, its lines were attributed to the PREVIOUS file.
        if (line.startsWith(QLatin1String("diff --cc "))
            || line.startsWith(QLatin1String("diff --combined "))) {
            flush();
            continue;   // haveFile stays false until the next `diff --git`
        }
        if (!haveFile) continue;
        // The `--- ` / `+++ ` path headers precede the first `@@`; once a hunk
        // has opened, a line starting `+++ ` / `--- ` is body content (an
        // added / removed line whose text begins with `+` / `-`), so gate the
        // path parse on "no hunk yet" to resolve that unified-diff ambiguity.
        if (cur.hunks.isEmpty()
            && (line.startsWith(QLatin1String("--- "))
                || line.startsWith(QLatin1String("+++ ")))) {
            const QString p = diffHeaderPath(line);
            if (!p.isEmpty()) cur.path = p;
            continue;
        }
        if (line.startsWith(QLatin1String("@@ "))) {
            const QRegularExpressionMatch m = hunkRe.match(line);
            if (!m.hasMatch()) continue;
            DiffHunk h;
            h.header   = line;
            h.oldStart = m.captured(1).toInt();
            h.oldCount = m.captured(2).isEmpty() ? 1 : m.captured(2).toInt();
            h.newStart = m.captured(3).toInt();
            h.newCount = m.captured(4).isEmpty() ? 1 : m.captured(4).toInt();
            cur.hunks.append(h);
            continue;
        }
        if (includeLines && !cur.hunks.isEmpty()
            && (line.startsWith(QLatin1Char(' '))
                || line.startsWith(QLatin1Char('+'))
                || line.startsWith(QLatin1Char('-'))
                || line.startsWith(QLatin1Char('\\')))) {  // "\ No newline…"
            cur.hunks.last().lines.append(line);
        }
    }
    flush();
    return out;
}

QString unquotePath(const QString &path) {
    if (path.size() < 2 || !path.startsWith(QLatin1Char('"')) || !path.endsWith(QLatin1Char('"')))
        return path;
    // git's quote.c: \a \b \t \n \v \f \r \" \\ and \ooo, one byte each.
    const QByteArray q = path.mid(1, path.size() - 2).toUtf8();
    QByteArray raw;
    for (qsizetype i = 0; i < q.size(); ++i) {
        const char c = q.at(i);
        if (c != '\\' || i + 1 == q.size()) { raw += c; continue; }
        const char e = q.at(++i);
        const auto octal = [](char d) { return d >= '0' && d <= '7'; };
        if (octal(e) && i + 2 < q.size() && octal(q.at(i + 1)) && octal(q.at(i + 2))) {
            raw += char(((e - '0') << 6) | ((q.at(i + 1) - '0') << 3) | (q.at(i + 2) - '0'));
            i += 2;
            continue;
        }
        switch (e) {
        case 'a': raw += '\a'; break;
        case 'b': raw += '\b'; break;
        case 't': raw += '\t'; break;
        case 'n': raw += '\n'; break;
        case 'v': raw += '\v'; break;
        case 'f': raw += '\f'; break;
        case 'r': raw += '\r'; break;
        default:  raw += e;    break;   // a quote or a backslash
        }
    }
    return QString::fromUtf8(raw);
}

QString diffGitHeaderPath(const QString &line) {
    if (!line.startsWith(QStringLiteral("diff --git "))) return {};
    const QString rest = line.mid(11);   // "a/<p> b/<p>": 2 * size(p) + 5
    // ANTS-7117 — git quotes a path holding a quote, a backslash, a control
    // or a non-ASCII byte; a quote inside one is escaped, so the new side is
    // what follows the last space-quote.
    const qsizetype quoted = rest.lastIndexOf(QStringLiteral(" \"b/"));
    if (quoted >= 0 && rest.endsWith(QLatin1Char('"')))
        return unquotePath(rest.mid(quoted + 1)).mid(2);
    // ANTS-6983 — split where the two halves name the same path, so a path
    // holding " b/" keys right; a rename, whose halves differ, falls back to
    // the first " b/".
    const qsizetype n = (rest.size() - 5) / 2;
    if (n > 0 && rest.size() == 2 * n + 5 && rest.startsWith(QStringLiteral("a/"))
        && rest.mid(2 + n, 3) == QStringLiteral(" b/") && rest.mid(2, n) == rest.mid(5 + n))
        return rest.mid(5 + n);
    const qsizetype b = line.indexOf(QStringLiteral(" b/"));
    if (b < 0) return {};
    return line.mid(b + 3).trimmed();
}

QString diffHeaderPath(const QString &line) {
    const QLatin1String prefix(line.startsWith(QLatin1Char('-')) ? "a/" : "b/");
    QString p = line.mid(4);
    if (p.endsWith(QLatin1Char('\t'))) p.chop(1);   // a name with a space
    p = unquotePath(p);
    if (p == QLatin1String("/dev/null")) return {};
    if (p.startsWith(prefix)) p = p.mid(2);
    return p;
}

QVector<AddedLine> addedLines(const DiffFile &file, const QString &match) {
    QVector<AddedLine> out;
    for (const DiffHunk &h : file.hunks) {
        int newLine = h.newStart;
        for (const QString &l : h.lines) {
            if (l.startsWith(QLatin1Char(' '))) {
                ++newLine;
            } else if (l.startsWith(QLatin1Char('+'))) {
                const QString text = l.mid(1);
                if (match.isEmpty() || text.contains(match))
                    out.append({newLine, text});
                ++newLine;
            }
            // `-` lines and "\ No newline" do not exist in the new file.
        }
    }
    return out;
}

QVector<NumstatRow> parseNumstatZ(const QByteArray &gitOutput) {
    // "<added>\t<removed>\t<path>\0", or for a rename
    // "<added>\t<removed>\t\0<old>\0<new>\0"; a binary file shows "-\t-".
    QVector<NumstatRow> rows;
    QList<QByteArray> parts = gitOutput.split('\0');
    parts.removeLast();   // what follows the last NUL is no whole entry
    for (qsizetype i = 0; i < parts.size(); ++i) {
        QByteArray head = parts.at(i);
        while (head.startsWith('\n')) head.remove(0, 1);
        const qsizetype t1 = head.indexOf('\t');
        const qsizetype t2 = t1 < 0 ? -1 : head.indexOf('\t', t1 + 1);
        if (t2 < 0) continue;   // the empty entry git puts between commits
        NumstatRow row;
        bool ok = false;
        const int a = head.left(t1).toInt(&ok);
        if (ok) row.added = a;
        const int d = head.mid(t1 + 1, t2 - t1 - 1).toInt(&ok);
        if (ok) row.removed = d;
        row.path = QString::fromUtf8(head.mid(t2 + 1));
        if (row.path.isEmpty()) {
            if (i + 2 >= parts.size()) break;
            row.oldPath = QString::fromUtf8(parts.at(i + 1));
            row.path    = QString::fromUtf8(parts.at(i + 2));
            i += 2;
        }
        rows.append(row);
    }
    return rows;
}

QVector<LogRecord> parseLogNumstat(const QByteArray &gitOutput) {
    QVector<LogRecord> records;
    for (const QByteArray &rec : gitOutput.split('\x1e')) {
        const qsizetype end = rec.indexOf('\x1d');
        if (end < 0) continue;   // a record cut by the stdout cap
        records.append({QString::fromUtf8(rec.left(end)).split(QChar(0x1f)),
                        parseNumstatZ(rec.mid(end + 1))});
    }
    return records;
}

QVector<GrepHit> parseGrepZ(const QByteArray &gitOutput, const QString &rev) {
    QVector<GrepHit> hits;
    const QString prefix = rev.isEmpty() ? QString() : rev + QLatin1Char(':');
    for (const QByteArray &lb : gitOutput.split('\n')) {
        // "<path>\0<line>\0<text>"; the text may hold NULs of its own.
        const int a = lb.indexOf('\0');
        const int b = a < 0 ? -1 : lb.indexOf('\0', a + 1);
        if (b < 0) continue;
        GrepHit h;
        h.path = QString::fromUtf8(lb.left(a));
        if (!prefix.isEmpty() && h.path.startsWith(prefix))
            h.path.remove(0, prefix.size());
        h.line = lb.mid(a + 1, b - a - 1).toInt();
        h.text = QString::fromUtf8(lb.mid(b + 1));
        hits.append(h);
    }
    return hits;
}

QString rangeTip(const QString &range) {
    const int dots = range.lastIndexOf(QLatin1String(".."));
    if (dots < 0) return range;
    const QString tip = range.mid(dots + 2);
    return tip.isEmpty() ? QStringLiteral("HEAD") : tip;
}

QString failureReason(const Result &r) {
    if (!r.started) return QStringLiteral("did not start");
    if (r.timedOut) return QStringLiteral("ran past its time limit and was stopped");
    if (r.crashed)  return QStringLiteral("crashed");
    const QString said = QString::fromUtf8(r.stderrTail).trimmed().left(200);
    return said.isEmpty() ? QStringLiteral("exit %1").arg(r.exitCode)
                          : QStringLiteral("exit %1: %2").arg(QString::number(r.exitCode), said);
}

}  // namespace GitWrap
