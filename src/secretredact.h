// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

// OWASP LLM06 defense: regex-scrub well-known secret shapes from any
// string before it leaves the process via an AI request.
//
// Contract: tests/features/ai_context_redaction/spec.md.
//
// Header-only because a .cpp would buy us nothing the compiler's COMDAT
// dedup doesn't already give us, however many files include it. The
// regex objects are static-initialised once per
// process (C++11 magic-statics).

#pragma once

#include <QByteArray>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <algorithm>
#include <vector>

namespace SecretRedact {

struct Result {
    QString text;
    int redactedCount = 0;
};

// ANTS-4448 — remove credentials carried in a URL's userinfo.
//
// `https://user:token@host/owner/repo.git` is an ordinary git remote form,
// and a remote URL reaches shareable artifacts (SARIF provenance) and the
// wire (last_audit_summary). scrub() cannot help here: it matches secret
// SHAPES, and a plain password matches none of them.
//
// Only a URL with a scheme is touched, so an scp-style remote
// (`git@host:owner/repo.git`) — which parses with no scheme, and whose
// `git@` is a username rather than a secret — is returned unchanged. The
// whole userinfo goes, not just the password: a bare token is routinely
// placed in the username slot.
inline QString stripUrlCredentials(const QString &url)
{
    QUrl u(url);
    if (u.scheme().isEmpty() || u.userInfo().isEmpty()) return url;
    u.setUserInfo(QString());
    return u.toString();
}

// The marker of a private-key block's `kind` edge (a regex alternation such
// as "BEGIN", "END" or "(BEGIN|END)"): an OpenSSH or PEM key, or (with
// " BLOCK") an armoured PGP private key. The one definition every scanner
// of key-block markers builds from.
inline QString keyMarkerPattern(const QString &kind)
{
    return QStringLiteral("-----%1 [^\\-\\n]*PRIVATE KEY(?: BLOCK)?-----").arg(kind);
}

inline const QRegularExpression &keyBeginMarker()
{
    static const QRegularExpression re(keyMarkerPattern(QStringLiteral("BEGIN")));
    return re;
}

inline const QRegularExpression &keyEndMarker()
{
    static const QRegularExpression re(keyMarkerPattern(QStringLiteral("END")));
    return re;
}

namespace detail {

struct Rule {
    QRegularExpression re;
    QString kind;
    // Which capture group's range is replaced with `[REDACTED:<kind>]`.
    // 0 = whole match (the default — used when the whole shape is secret,
    // e.g. a GitHub PAT). For patterns whose literal prefix should be
    // kept (e.g. "Bearer ...", "api_key=..."), the relevant capture
    // group narrows the redaction to just the sensitive substring.
    int captureGroup = 0;
};

inline const std::vector<Rule> &rules()
{
    // Priority order (earlier beats later on overlap at the same start):
    //   1. Multi-line blocks (PEM) first so their matches swallow any
    //      sub-matches inside the block body.
    //   2. High-specificity prefixed tokens (GitHub fine-grained PAT,
    //      github_pat_, sk-ant-, sk-proj-) before their less-specific
    //      cousins (ghp_, sk-).
    //   3. Concrete provider shapes (AWS, Slack, Stripe, JWT) next.
    //   4. Context-wrapping patterns (Bearer header, generic secret
    //      assignment) last. Generic secret captures only the value, so a
    //      specific shape inside it wins; a Bearer match starts before its
    //      token, so it wins and labels the whole header `bearer`.
    static const std::vector<Rule> kRules = {
        // PEM private-key block — multi-line. DotMatchesEverythingOption
        // lets `.` cross newlines; the non-greedy `.*?` is anchored by
        // the END marker so we don't swallow neighbouring blocks. With no
        // END (`head -20 id_rsa`), the header lines and base64 lines after
        // BEGIN, their line breaks real or written \n.
        { QRegularExpression(
              keyMarkerPattern(QStringLiteral("BEGIN")) + QStringLiteral("(?:.*?")
                  + keyMarkerPattern(QStringLiteral("END"))
                  + QStringLiteral("|(?:\\s|\\\\[nr]|[A-Za-z0-9-]+: [^\\n]*\\n)*+"
                                   "(?:[A-Za-z0-9+/=]{16,}+(?:\\s|\\\\[nr])*+)++)"),
              QRegularExpression::DotMatchesEverythingOption),
          QStringLiteral("private_key"), 0 },

        // GitHub fine-grained PAT: `github_pat_` prefix + 82 chars.
        // Must precede the classic `ghp_` pattern so the longer label
        // is applied when both could match (they can't, but it keeps
        // priority ordering coherent across adjacent shapes).
        { QRegularExpression(QStringLiteral("\\bgithub_pat_[A-Za-z0-9_]{82,}")),
          QStringLiteral("github_fine_grained_pat"), 0 },
        // GitHub classic PAT.
        { QRegularExpression(QStringLiteral("\\bghp_[A-Za-z0-9]{36,}")),
          QStringLiteral("github_pat"), 0 },
        // GitHub OAuth access token.
        { QRegularExpression(QStringLiteral("\\bgho_[A-Za-z0-9]{36,}")),
          QStringLiteral("github_oauth"), 0 },
        // GitHub app installation / user-to-server / refresh.
        { QRegularExpression(QStringLiteral("\\bgh[sur]_[A-Za-z0-9]{36,}")),
          QStringLiteral("github_app"), 0 },
        // GitLab personal/project/group access token: `glpat-` + 20+ chars
        // (length has grown across GitLab versions; lower-bound on the opaque
        // payload rather than an exact count). indie-review #8 (2026-06-26).
        { QRegularExpression(QStringLiteral("\\bglpat-[A-Za-z0-9_\\-]{20,}")),
          QStringLiteral("gitlab_pat"), 0 },

        // AWS access key ID. AKIA = long-lived, ASIA = STS temp
        // credential. 16 uppercase alphanum suffix is the documented
        // AWS format.
        { QRegularExpression(QStringLiteral("\\b(?:AKIA|ASIA)[0-9A-Z]{16}\\b")),
          QStringLiteral("aws_access_key"), 0 },

        // Anthropic API key. 90+ chars of opaque payload after the
        // `sk-ant-` prefix. Must precede the OpenAI-legacy `sk-` shape
        // so the Anthropic label wins.
        { QRegularExpression(QStringLiteral("\\bsk-ant-[A-Za-z0-9_\\-]{90,}")),
          QStringLiteral("anthropic"), 0 },
        // OpenAI project-scoped key (current format). 80+ chars after
        // `sk-proj-`. Must precede the legacy `sk-` shape.
        { QRegularExpression(QStringLiteral("\\bsk-proj-[A-Za-z0-9_\\-]{80,}")),
          QStringLiteral("openai_project"), 0 },
        // ANTS-5104 — OpenAI service-account and admin keys, issued beside
        // `sk-proj-` with the same base64url body. Neither matches the legacy
        // shape, whose run of alphanumerics stops at the second `-`.
        { QRegularExpression(QStringLiteral("\\bsk-svcacct-[A-Za-z0-9_\\-]{80,}")),
          QStringLiteral("openai_service_account"), 0 },
        { QRegularExpression(QStringLiteral("\\bsk-admin-[A-Za-z0-9_\\-]{80,}")),
          QStringLiteral("openai_admin"), 0 },
        // OpenAI legacy key: `sk-` + 48 alphanum. The priority-resolve
        // step drops this when `sk-ant-` or `sk-proj-` already covered
        // the range.
        { QRegularExpression(QStringLiteral("\\bsk-[A-Za-z0-9]{48}\\b")),
          QStringLiteral("openai"), 0 },

        // Slack tokens: xoxb/xoxa/xoxp/xoxr/xoxo/xoxs.
        { QRegularExpression(QStringLiteral("\\bxox[abpros]-[A-Za-z0-9-]{10,}")),
          QStringLiteral("slack"), 0 },
        // Slack app-level token (`xapp-1-...`) — distinct prefix from the
        // `xox*-` workspace tokens above, so it needs its own rule.
        // indie-review #8 (2026-06-26).
        { QRegularExpression(QStringLiteral("\\bxapp-[A-Za-z0-9-]{10,}")),
          QStringLiteral("slack_app"), 0 },

        // Google API keys — `AIza` prefix + 35 chars (39 total).
        // Documented shape per Google Cloud's API-key format.
        // ANTS-1184.
        { QRegularExpression(QStringLiteral("\\bAIza[A-Za-z0-9_\\-]{35}(?![A-Za-z0-9_\\-])")),
          QStringLiteral("google_api_key"), 0 },
        // Google OAuth 2.0 access token — `ya29.` prefix + opaque
        // base64url-ish payload. Length varies; 20+ is a safe lower
        // bound that doesn't false-positive on `ya29.` words.
        // ANTS-1184.
        { QRegularExpression(QStringLiteral("\\bya29\\.[A-Za-z0-9_\\-]{20,}")),
          QStringLiteral("google_oauth"), 0 },

        // Stripe live secret/restricted keys. 24+ alphanum payload.
        { QRegularExpression(QStringLiteral("\\b(?:sk|rk)_live_[A-Za-z0-9]{24,}\\b")),
          QStringLiteral("stripe"), 0 },

        // JWT: three base64url segments separated by dots. First two
        // segments start with `eyJ` (base64 of `{"`). Third segment is
        // the signature. Every `eyJ` in one run of these characters shares
        // the run's end, so when one fails there the rest would too:
        // (*SKIP) moves past the run instead of rescanning it from each.
        { QRegularExpression(QStringLiteral(
              "\\beyJ[A-Za-z0-9_\\-]{10,}+(*SKIP)\\.eyJ[A-Za-z0-9_\\-]{10,}\\.[A-Za-z0-9_\\-]{10,}\\b")),
          QStringLiteral("jwt"), 0 },

        // Bearer header — redact the whole `Bearer <token>` so the
        // output preserves the context word ("Authorization:
        // [REDACTED:bearer]") rather than a half-scrubbed
        // "Authorization: Bearer [REDACTED:bearer]".
        // The token ends at a quote or a backslash, so the text after it stays.
        { QRegularExpression(QStringLiteral("\\b[Bb]earer\\s+[^\\s\"'`\\\\]{20,}")),
          QStringLiteral("bearer"), 0 },
        // ANTS-6638 — Basic header, redacted whole as Bearer is.
        { QRegularExpression(QStringLiteral("\\b[Bb]asic\\s+[A-Za-z0-9+/]{16,}={0,2}")),
          QStringLiteral("basic_auth"), 0 },
        // ANTS-6638 — the password in a URL's `user:password@`; the user
        // name and host are kept. The match starts at `://`: looking for the
        // scheme first took quadratic time on a long run of letters and dots.
        // ANTS-8140 — it runs to the last @ before a slash, since a user name
        // or a password can hold one, and never past a double quote.
        { QRegularExpression(QStringLiteral(
              "://[^\\s/:\"]*:([^\\s/\"]+)@")),
          QStringLiteral("url_credentials"), 1 },

        // Generic secret assignment. Redacts only the value (capture
        // group 1) so `API_KEY=xxx` becomes `API_KEY=[REDACTED:...]`,
        // preserving the variable name. A quoted value runs to its closing
        // quote, and one straight after `=` to a space, a quote or a
        // character that ends a shell word, so punctuation in a password
        // stays inside it; a value that is a variable or a placeholder
        // (`$X`, `{{x}}`, `<x>`) is not one. Elsewhere the class
        // (`A-Za-z0-9+/=_\-.`) keeps prose and code out.
        // ANTS-6638 — a quote may close the keyword,
        // so the JSON form `"password": "…"` matches too.
        // ANTS-8052 — AWS_SECRET_ACCESS_KEY, SECRET_KEY, SECRET_KEY_BASE.
        // ANTS-8140 — also _PWD and _PASS (PWD alone is the shell's folder),
        // the separators := and =>, quotes written \", and a 12|x token.
        // (?| numbers every alternative's value group 1.
        { QRegularExpression(QStringLiteral(
              "(?i)(?:api[_-]?key|token|password|passwd|passphrase|[_-](?:pwd|pass)"
              "|secret(?:[_-]?(?:access[_-]?)?key(?:[_-]?base)?)?)\\\\?['\"]?"
              "(?|\\s*(?::=|=>|[:=])\\s*(?:\"(?!\\$[{(a-z_]|\\{\\{|<)((?:[^\"\\\\\\s]|\\\\\\S){8,})\"|'(?!\\$[{(a-z_]|\\{\\{|<)((?:[^'\\\\\\s]|\\\\\\S){8,})')"
              "|=(?!\\$[{(a-z_]|\\{\\{)((?:\\d+\\|)?[^\\s'\"`;&|<>()\\\\,]{8,})"
              "|\\s*(?::=|=>|[:=])\\s*\\\\?['\"]?([a-z0-9+/=_\\-\\.]{8,}))")),
          QStringLiteral("generic_secret"), 1 },
    };
    return kRules;
}

} // namespace detail

// `text` with each half of a broken surrogate pair replaced by U+FFFD: Qt
// matches no pattern at all in a string that is not valid UTF-16, so one such
// character would let every secret through.
inline QString validUtf16(const QString &text)
{
    return text.isValidUtf16() ? text : QString::fromUtf8(text.toUtf8());
}

inline Result scrub(const QString &raw)
{
    const QString input = validUtf16(raw);
    Result out{input, 0};
    if (input.isEmpty()) return out;

    struct Match {
        int start = 0;
        int length = 0;
        int priority = 0; // lower = higher priority; ties lose to later
        QString kind;
    };

    std::vector<Match> matches;
    const auto &rr = detail::rules();
    for (std::size_t i = 0; i < rr.size(); ++i) {
        const auto &rule = rr[i];
        auto it = rule.re.globalMatch(input);
        while (it.hasNext()) {
            const auto m = it.next();
            const int s = m.capturedStart(rule.captureGroup);
            const int l = m.capturedLength(rule.captureGroup);
            if (s < 0 || l <= 0) continue;
            matches.push_back({s, l, static_cast<int>(i), rule.kind});
        }
    }

    if (matches.empty()) return out;

    // Sort by start ascending; at the same start, higher priority wins.
    std::sort(matches.begin(), matches.end(), [](const Match &a, const Match &b) {
        if (a.start != b.start) return a.start < b.start;
        return a.priority < b.priority;
    });

    // Extend each overlapping range so no tail survives, keeping the first label.
    std::vector<Match> kept;
    kept.reserve(matches.size());
    for (const auto &m : matches) {
        if (!kept.empty()) {
            auto &last = kept.back();
            if (m.start < last.start + last.length) {
                last.length = std::max(last.length, m.start + m.length - last.start);
                continue;
            }
        }
        kept.push_back(m);
    }

    QString result;
    result.reserve(input.size());
    int cursor = 0;
    for (const auto &m : kept) {
        if (m.start > cursor) result.append(input.mid(cursor, m.start - cursor));
        result.append(QStringLiteral("[REDACTED:"));
        result.append(m.kind);
        result.append(QLatin1Char(']'));
        cursor = m.start + m.length;
    }
    if (cursor < input.size()) result.append(input.mid(cursor));

    out.text = std::move(result);
    out.redactedCount = static_cast<int>(kept.size());
    return out;
}

// ANTS-5623 — text whose head was cut off can start inside a private-key
// block: the END marker survived, the BEGIN did not, and scrub()'s PEM rule
// needs both. Replace everything from the start through the first END
// marker when no BEGIN marker precedes it. Call it only on text whose head
// was cut. Returns the number of blocks replaced (0 or 1).
inline int scrubCutPemHead(QString &text)
{
    text = validUtf16(text);
    const QRegularExpressionMatch end = keyEndMarker().match(text);
    if (!end.hasMatch()) return 0;
    // A QString, not a QStringView: match(QStringView) is deprecated from Qt
    // 6.5 and its replacement, matchView, is missing on the 6.2 floor.
    if (keyBeginMarker().match(text.left(end.capturedStart())).hasMatch())
        return 0;   // a whole block: scrub() matches it
    text.replace(0, end.capturedEnd(), QStringLiteral("[REDACTED:private_key]"));
    return 1;
}

// ANTS-7138 — the first match of key-block marker `re` in one line, from
// `from`, that is not inside a markdown inline code span: an odd number of
// backticks before it and one after it. Such a marker is prose naming a
// key, which a line-by-line tracker must not read as opening or closing a
// block. A real key's markers stand on lines of their own. One pass: the
// backtick count runs forward with the matches (ANTS-7153).
inline QRegularExpressionMatch unquotedMarker(const QRegularExpression &re,
                                              const QString &line, qsizetype from = 0)
{
    const qsizetype lastTick = line.lastIndexOf(QLatin1Char('`'));
    qsizetype counted = 0, ticks = 0;
    QRegularExpressionMatch m = re.match(line, from);
    while (m.hasMatch()) {
        for (; counted < m.capturedStart(); ++counted)
            if (line.at(counted) == QLatin1Char('`')) ++ticks;
        if (ticks % 2 == 0 || lastTick < m.capturedEnd()) break;
        // The first match checked the line is valid UTF-16; re-checking the
        // whole line on every match is quadratic too.
        m = re.match(line, m.capturedEnd(), QRegularExpression::NormalMatch,
                     QRegularExpression::DontCheckSubjectStringMatchOption);
    }
    return m;
}

// ANTS-7146 — where the last match of `re` that unquotedMarker would find
// starts, or -1. One pass: the backtick count runs forward with the matches.
inline qsizetype lastUnquotedMarker(const QRegularExpression &re, const QString &line)
{
    const qsizetype lastTick = line.lastIndexOf(QLatin1Char('`'));
    qsizetype at = -1, counted = 0, ticks = 0;
    for (auto it = re.globalMatch(line); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        for (; counted < m.capturedStart(); ++counted)
            if (line.at(counted) == QLatin1Char('`')) ++ticks;
        if (ticks % 2 == 0 || lastTick < m.capturedEnd()) at = m.capturedStart();
    }
    return at;
}

// ANTS-7148 — the key-block markers of a line read in pieces, fed in order;
// read_region's CutMarkers and read_log's PieceMarkers both scan with it. A
// marker split between two pieces is found in the tail carried from the
// first; a marker still open at a piece's end is carried in short form, so
// one of any length is found (ANTS-7125). `onMarker` gets each marker once.
class KeyMarkerScanner {
public:
    template <typename OnMarker>
    void feed(const QByteArray &piece, OnMarker &&onMarker) {
        static const QRegularExpression kMarker(
            keyMarkerPattern(QStringLiteral("(BEGIN|END)")));
        const qsizetype carry = m_carry.size();
        const QByteArray window = m_carry.isEmpty() ? piece : m_carry + piece;
        qsizetype counted = 0;  // bytes of `piece` whose backticks m_ticks holds
        const auto countTo = [&](qsizetype end) {
            for (; counted < end; ++counted)
                if (piece.at(counted) == '`') ++m_ticks;
        };
        if (window.contains("PRIVATE KEY")) {
            for (auto it = kMarker.globalMatch(QString::fromLatin1(window)); it.hasNext();) {
                const QRegularExpressionMatch m = it.next();
                if (m.capturedEnd() > carry) {  // not found last piece
                    countTo(qMax<qsizetype>(0, m.capturedStart() - carry));
                    onMarker(m);
                }
            }
        }
        countTo(piece.size());
        // A deep copy: a piece may borrow a read buffer the next read
        // overwrites.
        m_carry = openMarker(window);
        if (m_carry.isEmpty()) {
            const qsizetype n = qMin<qsizetype>(window.size(), kCarry);
            m_carry = QByteArray(window.constData() + window.size() - n, n);
        }
    }
    // ANTS-7147 — the backticks fed so far on this line; onMarker reads the
    // count up to its marker.
    qsizetype ticks() const { return m_ticks; }
    void clear() { m_carry.clear(); m_ticks = 0; }

private:
    // A marker the window ends inside: its head, the last bytes of its
    // label and any closing dashes so far; else empty. The label holds no
    // '-' or newline, so only its last kLabelTail bytes decide a match.
    static QByteArray openMarker(const QByteArray &w) {
        const qsizetype b = w.lastIndexOf("-----BEGIN ");
        const qsizetype e = w.lastIndexOf("-----END ");
        const qsizetype at = qMax(b, e);
        if (at < 0) return {};
        const qsizetype labelAt = at + (at == b ? 11 : 9);
        qsizetype labelEnd = labelAt;
        while (labelEnd < w.size() && w[labelEnd] != '-' && w[labelEnd] != '\n') ++labelEnd;
        for (qsizetype i = labelEnd; i < w.size(); ++i)
            if (w[i] != '-' || i - labelEnd >= 4) return {};  // closed or broken
        const qsizetype from = qMax(labelAt, labelEnd - kLabelTail);
        return w.mid(at, labelAt - at) + w.mid(from);
    }

    static constexpr int kLabelTail = 17;  // "PRIVATE KEY BLOCK"
    static constexpr int kCarry = 128;
    QByteArray m_carry;
    qsizetype m_ticks = 0;
};

// ANTS-7147, ANTS-7152 — the key-block markers of a line read in pieces, as
// the short line read_region's KeyBlockTracker and read_log's PemTracker
// classify. A marker in an inline code span, by unquotedMarker's rule read
// across pieces, is dropped. Of the rest it keeps the first, the first BEGIN
// and the latest, joined by spaces: all a tracker asks of a line is which
// marker comes first, whether it holds a BEGIN and which kind is last. So a
// line packed with markers stays bounded.
class KeyMarkerLine {
public:
    void feed(const QByteArray &piece) {
        m_scanner.feed(piece, [this](const QRegularExpressionMatch &m) {
            const qsizetype ticks = m_scanner.ticks();
            // A backtick since the pending markers closed their span.
            if (ticks > m_pendingTicks) m_pending = {};
            if (ticks % 2) {
                m_pending.keep(m.captured());
                m_pendingTicks = ticks;
            } else {
                m_kept.keep(m.captured());
            }
        });
    }
    // Once the line's last piece is fed: a pending marker with no backtick
    // after it was in no span.
    QString line() const {
        Few all = m_kept;
        if (m_scanner.ticks() == m_pendingTicks) all.merge(m_pending);
        return all.join();
    }
    void clear() {
        m_scanner.clear();
        m_kept = {};
        m_pending = {};
        m_pendingTicks = 0;
    }

private:
    struct Few {
        QString first, firstBegin, latest;
        void keep(const QString &marker) {
            const QLatin1String kBegin("-----BEGIN");
            if (first.isEmpty()) {
                first = marker;
            } else if (firstBegin.isEmpty() && !first.startsWith(kBegin)
                       && marker.startsWith(kBegin)) {
                firstBegin = marker;
                latest.clear();
            } else {
                latest = marker;
            }
        }
        void merge(const Few &o) {
            for (const QString *s : {&o.first, &o.firstBegin, &o.latest})
                if (!s->isEmpty()) keep(*s);
        }
        QString join() const {
            QStringList l;
            for (const QString *s : {&first, &firstBegin, &latest})
                if (!s->isEmpty()) l << *s;
            return l.join(QLatin1Char(' '));
        }
    };

    KeyMarkerScanner m_scanner;
    Few m_kept, m_pending;
    qsizetype m_pendingTicks = 0;
};

} // namespace SecretRedact
