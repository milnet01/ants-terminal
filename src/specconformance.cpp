// ANTS-4108 — spec_conformance engine. See specconformance.h and
// docs/specs/ANTS-4108-spec-conformance-verb.md.
//
// Executes PATTERNS ONLY (spec § 2.2). No QProcess, no interpreter — INV-8
// scopes that claim to this TU, and it is the whole reason the verb is safe
// to point at a document.

#include "specconformance.h"
#include "markdownscan.h"
#include "mcprefusal.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStringList>

namespace SpecConformance {
namespace {

// ---------------------------------------------------------------- helpers --

void addRow(QJsonArray &a, const QJsonObject &o) { a.append(o); }

// A fence opens at column 0 (INV-1: an indented fence is not one) with a run
// of three or more backticks or tildes, under MarkdownScan's shared rule.
// Returns the fence character, null when `line` opens none; *run gets its length.
QChar fenceAt(const QString &line, int *run = nullptr) {
    return MarkdownScan::fenceOpenerChar(line, 0, run);
}

// Strip ONE layer of surrounding backticks. `` -> "" ; `a` -> "a".
QString stripTicks(const QString &raw) {
    QString s = raw.trimmed();
    if (s.size() >= 2 && s.startsWith(QLatin1Char('`')) &&
        s.endsWith(QLatin1Char('`'))) {
        return s.mid(1, s.size() - 2);
    }
    return s;
}

// A GFM table row's trimmed cells. GFM writes a pipe inside a cell, code spans
// included, as `\|`, so the shared splitter keeps it whole and it is unescaped
// here: the cell's text is the pattern input or expectation as written.
QStringList cellsOf(const QString &line) {
    QStringList out = MarkdownScan::tableCells(line);
    for (QString &c : out) c.replace(QLatin1String("\\|"), QLatin1String("|"));
    return out;
}

// The outcome a run produces, in the § 2.4 encoding: "no match",
// "no capture", or the captured/matched text (possibly empty).
QString outcomeOf(const QRegularExpression &rx, const QString &input) {
    const QRegularExpressionMatch m = rx.match(input);
    if (!m.hasMatch()) return QStringLiteral("no match");
    if (rx.captureCount() >= 1) {
        // "Did group 1 participate?" — never a string compare: Qt returns a
        // null QString for a group that did not participate and an empty one
        // for a zero-length capture, and QString() == QString("") is TRUE.
        //
        // QRegularExpressionMatch::hasCaptured() says exactly this and would
        // be the idiomatic call, but it is Qt 6.3+ and this project's floor is
        // Qt 6.2 (dependencies.md § 4, enforced by ci.yml's qt62-baseline).
        // So spell out its two clauses: capturedStart() is -1 precisely when
        // the group did not participate.
        if (m.lastCapturedIndex() < 1 || m.capturedStart(1) == -1)
            return QStringLiteral("no capture");
        return m.captured(1);
    }
    return m.captured(0);
}

}  // namespace

// -------------------------------------------------------------------- run --

QJsonObject run(const QString &absPath, const Options &opt) {
    if (opt.maxCases < 1 || opt.maxCases > kMaxCasesCeiling) {
        return mcp::refusal("bad_args",
                       QStringLiteral("max_cases must be in [1, %1]; got %2")
                           .arg(kMaxCasesCeiling)
                           .arg(opt.maxCases));
    }

    QFile f(absPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return mcp::refusal("not_found",
                       QStringLiteral("cannot read %1").arg(absPath));
    }
    // ANTS-5100 — bounded: one byte past the cap says it is over.
    const QByteArray raw = f.read(kMaxSpecBytes + 1);
    f.close();
    if (raw.size() > kMaxSpecBytes) {
        return mcp::refusal("too_large",
                       QStringLiteral("%1 is over %2 bytes")
                           .arg(absPath).arg(kMaxSpecBytes));
    }
    const QStringList lines = QString::fromUtf8(raw).split(QLatin1Char('\n'));

    QJsonArray findings, candidates, refusals, observations;
    // ANTS-4370 — every fence this verb DECLINED, with its tag and line.
    // Pointed at a spec whose patterns sit in ```python fences the verb
    // returned {findings:[], candidates:[], observations:[], refusals:[],
    // cases_run:0} — every bucket empty — which reads as a clean pass. That
    // defeats the thing the original proposal asked for ("report any fenced
    // pattern with NO table beside it — an unexercised prescription IS the
    // finding"): unexercised became silent, provided it was unexercised
    // because of the tag.
    //
    // Deliberately NOT a candidate: § 2.6 makes a foreign fence invisible to
    // the case extractor on purpose, and turning every code block in every
    // spec into a finding is the noise that rule exists to prevent. This is a
    // separate bucket saying what was looked at, which is the whole ask —
    // "6 patterns found, 0 executable, tag them ```regex" beats silence.
    QJsonArray skippedFences;
    int executableFences = 0;
    int regexNotRun = 0;   // ANTS-7281 — regex fences naming no engine, or another
    int casesRun = 0;
    // ANTS-5100 — the cap counts every row EXAMINED, malformed ones included;
    // `cases_run` still reports only the cases that ran.
    int rowsExamined = 0;
    bool truncated = false;

    for (int i = 0; i < lines.size(); ++i) {
        int delim = 0;
        const QChar fenceChar = fenceAt(lines.at(i), &delim);
        if (fenceChar.isNull()) continue;

        // ---- top-level fence: find its close, the same character in a run at
        // least as long (ANTS-6652: a ~~~ fence's body is not scanned either) --
        const QString info = lines.at(i).mid(delim).trimmed();
        int close = -1;
        for (int j = i + 1; j < lines.size(); ++j) {
            if (MarkdownScan::fenceCloses(lines.at(j), fenceChar, delim, 0)) {
                close = j;
                break;
            }
        }
        if (close < 0) {
            // ANTS-6652 — an unterminated fence runs to the end of the file,
            // so nothing after it is top-level and the scan stops. It says so
            // (§ 2.5), whatever its tag: a silent stop reads as a clean pass.
            QJsonObject c;
            c[QStringLiteral("kind")] = QStringLiteral("unterminated_fence");
            c[QStringLiteral("line")] = i + 1;   // 1-based
            addRow(candidates, c);
            break;
        }

        // Everything between i and close is INSIDE this fence, so a nested
        // ```regex fence is skipped: the loop resumes past the close. This is
        // what stops the verb extracting cases from a spec's own illustration
        // of a case (INV-1).
        const int fenceLine = i + 1;   // 1-based
        const int resumeAt  = close;
        i = resumeAt;                  // for-loop's ++i moves past the close

        const QStringList infoWords =
            info.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (infoWords.isEmpty() ||
            infoWords.first() != QLatin1String("regex")) {
            // ANTS-4370 — invisible to the extractor (§ 2.6), but no longer
            // invisible in the envelope.
            QJsonObject sf;
            sf[QStringLiteral("line")] = fenceLine;
            sf[QStringLiteral("tag")]  =
                infoWords.isEmpty() ? QString() : infoWords.first();
            addRow(skippedFences, sf);
            continue;
        }

        // ---- precedence: engine -> pattern cap -> table -> bad_pattern -> input cap
        if (infoWords.size() < 2) {
            QJsonObject c;
            c[QStringLiteral("kind")] = QStringLiteral("engine_not_declared");
            c[QStringLiteral("line")] = fenceLine;
            addRow(candidates, c);
            ++regexNotRun;
            continue;
        }
        if (infoWords.at(1) != QLatin1String("pcre2")) {
            QJsonObject r;
            r[QStringLiteral("line")] = fenceLine;
            r[QStringLiteral("code")] = QStringLiteral("unsupported_engine");
            r[QStringLiteral("engine")] = infoWords.at(1);
            addRow(refusals, r);
            ++regexNotRun;
            continue;
        }
        // ANTS-6652 — counted only once the engine is pcre2: a bare `regex`
        // or `regex python` fence runs nothing, so it is not executable.
        ++executableFences;

        QStringList body;
        for (int j = fenceLine; j < close; ++j) body << lines.at(j);
        const QString pattern = body.join(QLatin1Char('\n')).trimmed();

        if (pattern.toUtf8().size() > kMaxPatternBytes) {
            QJsonObject r;
            r[QStringLiteral("line")] = fenceLine;
            r[QStringLiteral("code")] = QStringLiteral("too_large");
            addRow(refusals, r);
            continue;
        }

        // ---- the first input/expected table before the next fence/heading --
        int hdr = -1;
        for (int j = close + 1; j < lines.size(); ++j) {
            const QString t = lines.at(j).trimmed();
            if (t.isEmpty()) continue;
            if (!fenceAt(lines.at(j)).isNull() || t.startsWith(QLatin1Char('#')))
                break;
            if (t.startsWith(QLatin1Char('|'))) {
                const QStringList c = cellsOf(t);
                if (c.size() >= 2 && c.at(0).compare(QLatin1String("input"),
                                                     Qt::CaseInsensitive) == 0 &&
                    c.at(1).compare(QLatin1String("expected"),
                                    Qt::CaseInsensitive) == 0) {
                    hdr = j;
                }
                break;
            }
            break;   // any other prose ends the search
        }
        if (hdr < 0) {
            QJsonObject c;
            c[QStringLiteral("kind")] =
                QStringLiteral("pattern_without_expectation");
            c[QStringLiteral("line")]    = fenceLine;
            c[QStringLiteral("pattern")] = pattern;
            addRow(candidates, c);
            continue;
        }

        const QRegularExpression rx(pattern);
        // ANTS-5100 — a pattern that does not compile matches nothing, so
        // every `no match` row passed against INV-3. Refused per fence, with
        // the compile error, rather than run.
        if (!rx.isValid()) {
            QJsonObject r;
            r[QStringLiteral("line")]    = fenceLine;
            r[QStringLiteral("code")]    = QStringLiteral("bad_pattern");
            r[QStringLiteral("error")]   = rx.errorString();
            r[QStringLiteral("pattern")] = pattern;
            addRow(refusals, r);
            continue;
        }
        int row = hdr + 1;
        if (row < lines.size() && MarkdownScan::isTableDelimiterRow(lines.at(row)))
            ++row;

        for (; row < lines.size(); ++row) {
            const QString t = lines.at(row).trimmed();
            if (!t.startsWith(QLatin1Char('|'))) break;
            if (rowsExamined >= opt.maxCases) { truncated = true; break; }
            ++rowsExamined;
            const QStringList c = cellsOf(t);
            if (c.size() < 2) continue;
            const int rowLine = row + 1;   // 1-based

            const QString &rawInput    = c.at(0);
            const QString &rawExpected = c.at(1);
            if (rawExpected.isEmpty()) {
                QJsonObject cd;
                cd[QStringLiteral("kind")] =
                    QStringLiteral("malformed_expectation_cell");
                cd[QStringLiteral("line")] = rowLine;
                addRow(candidates, cd);
                continue;
            }

            const QString input = stripTicks(rawInput);
            if (input.toUtf8().size() > kMaxInputBytes) {
                QJsonObject r;
                r[QStringLiteral("line")] = rowLine;
                r[QStringLiteral("code")] = QStringLiteral("too_large");
                addRow(refusals, r);
                continue;
            }

            // Sentinels are recognised BEFORE backtick stripping, so
            // `no match` is the literal and no match is the sentinel.
            const QString expected =
                (rawExpected == QLatin1String("no match") ||
                 rawExpected == QLatin1String("no capture"))
                    ? rawExpected
                    : stripTicks(rawExpected);

            QElapsedTimer timer;
            timer.start();
            const QString actual = outcomeOf(rx, input);
            const qint64 micros = timer.nsecsElapsed() / 1000;
            ++casesRun;

            QJsonObject obs;
            obs[QStringLiteral("kind")]   = QStringLiteral("timing");
            obs[QStringLiteral("line")]   = rowLine;
            obs[QStringLiteral("micros")] = static_cast<double>(micros);
            addRow(observations, obs);

            if (actual != expected) {
                QJsonObject fd;
                fd[QStringLiteral("kind")]     = QStringLiteral("mismatch");
                fd[QStringLiteral("line")]     = rowLine;
                fd[QStringLiteral("pattern")]  = pattern;
                fd[QStringLiteral("engine")]   = QStringLiteral("pcre2");
                fd[QStringLiteral("input")]    = input;
                fd[QStringLiteral("expected")] = expected;
                fd[QStringLiteral("actual")]   = actual;
                addRow(findings, fd);
            }
        }
    }

    QJsonObject out;
    out[QStringLiteral("ok")]         = true;
    out[QStringLiteral("path")]       = absPath;
    // ANTS-4370 — the counters that make a zero legible. `executable_fences`
    // counts the `regex pcre2` fences; 0 with `skipped_fences` non-empty is
    // a corpus tagged for another language, the case that read as a pass.
    out[QStringLiteral("executable_fences")] = executableFences;
    if (!skippedFences.isEmpty())
        out[QStringLiteral("skipped_fences")] = skippedFences;
    if (executableFences == 0 && skippedFences.size() + regexNotRun > 0) {
        QStringList why;
        if (!skippedFences.isEmpty())
            why << QStringLiteral("%1 carry another tag (skipped_fences)").arg(skippedFences.size());
        if (regexNotRun > 0)
            why << QStringLiteral("%1 are regex fences naming no engine or another one "
                                  "(candidates, refusals)").arg(regexNotRun);
        out[QStringLiteral("hint")] = QStringLiteral(
            "%1 fenced block(s) were found and NONE is executable by this "
            "verb — it reads ```regex pcre2 fences only; %2. This run "
            "therefore checked nothing; it is not a clean result. Retag the "
            "pattern fences, or treat this spec as outside this verb's reach.")
                .arg(skippedFences.size() + regexNotRun).arg(why.join(QStringLiteral(" and ")));
    }
    out[QStringLiteral("cases_run")]  = casesRun;
    out[QStringLiteral("findings")]   = findings;
    out[QStringLiteral("candidates")] = candidates;
    out[QStringLiteral("refusals")]   = refusals;
    out[QStringLiteral("truncated")]  = truncated;

    // The etag is computed over the envelope MINUS observations: measured µs
    // differ per run, so hashing them would make every call a cache miss
    // (INV-9).
    const QByteArray canon = QJsonDocument(out).toJson(QJsonDocument::Compact);
    out[QStringLiteral("etag")] = QString::fromLatin1(
        QCryptographicHash::hash(canon, QCryptographicHash::Sha256)
            .toHex()
            .left(16));
    out[QStringLiteral("observations")] = observations;
    return out;
}

}  // namespace SpecConformance
