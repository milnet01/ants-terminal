// ANTS-6280 — see anchorhold.h.

#include "anchorhold.h"

#include "codewalk.h"
#include "gitwrap.h"
#include "mcprefusal.h"

#include <QDir>
#include <QFile>

#include <algorithm>
#include <cstring>

namespace AnchorHold {
namespace {

constexpr qsizetype kMaxHeldBytes = qsizetype{32} * 1024 * 1024;

// The simple C escapes, \uNNNN, and \xNN as a byte, so "\xE2\x80\x94" reads as the
// one character it spells. Any other escape keeps its backslash.
QString decodeEscapes(const QString &s) {
    const QByteArray in = s.toUtf8();
    QByteArray out;
    out.reserve(in.size());
    for (qsizetype i = 0; i < in.size(); ++i) {
        if (in.at(i) != '\\' || i + 1 == in.size()) {
            out += in.at(i);
            continue;
        }
        const char c = in.at(++i);
        switch (c) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case '\\': case '"': case '\'': out += c; break;
        case 'x': {
            bool ok = false;
            const int byte = in.mid(i + 1, 2).toInt(&ok, 16);
            if (ok) {
                out += char(byte);
                i += 2;
            } else {
                out += "\\x";
            }
            break;
        }
        case 'u': {
            bool ok = false;
            const ushort unit = in.mid(i + 1, 4).toUShort(&ok, 16);
            if (ok && !QChar::isSurrogate(unit)) {
                out += QString(QChar(unit)).toUtf8();
                i += 4;
            } else {
                out += "\\u";
            }
            break;
        }
        default: out += '\\'; out += c;
        }
    }
    return QString::fromUtf8(out);
}

// Git gave no answer, which is not the same as answering no.
bool noAnswer(const GitWrap::Result &r) { return !r.started || r.timedOut || r.crashed; }

} // namespace

Needle::Needle(const QString &anchor, bool regex) : m_regex(regex) {
    QStringList spellings{anchor};
    if (anchor.contains(QLatin1Char('\\'))) spellings.append(decodeEscapes(anchor));
    for (const QString &s : std::as_const(spellings)) {
        if (!regex) {
            m_literals.append(s.toUtf8());
            continue;
        }
        // One spelling compiling is enough for an answer.
        const QRegularExpression re(s, QRegularExpression::MultilineOption);
        if (re.isValid()) m_patterns.append(re);
    }
}

Texts::Text &Texts::text(const QString &rel) {
    const auto it = m_texts.find(rel);
    if (it != m_texts.end()) return *it;
    Text t;
    if (m_sha.isEmpty()) {
        QFile f(QDir(m_root).filePath(rel));
        if (f.open(QIODevice::ReadOnly)) t.bytes = f.read(CodeWalk::kMaxFileBytes + 1);
        else t.unread = f.exists();
    } else {
        const GitWrap::Result r = GitWrap::run(
            m_root, {QStringLiteral("cat-file"), QStringLiteral("blob"), m_sha + QStringLiteral(":./") + rel},
            int(CodeWalk::kMaxFileBytes) + 1);
        t.unread = noAnswer(r);   // another failure: no such file then
        if (r.exitCode == 0) t.bytes = r.stdoutBytes;
    }
    if (t.bytes.size() > CodeWalk::kMaxFileBytes) {
        t.unread = true;
        t.bytes.clear();
    }
    if (m_held + t.bytes.size() > kMaxHeldBytes) {
        m_texts.clear();
        m_held = 0;
    }
    m_held += t.bytes.size();
    return *m_texts.insert(rel, t);
}

Held Texts::holds(const QString &rel, const Needle &needle) {
    Text &t = text(rel);
    if (t.unread) return Held::Unknown;
    if (!needle.m_regex) {
        // memmem: a sweep makes tens of thousands of these searches, and
        // decoded text with QString::contains took several times as long.
        const auto in = [&t](const QByteArray &s) {
            return memmem(t.bytes.constData(), size_t(t.bytes.size()), s.constData(), size_t(s.size())) != nullptr;
        };
        return std::any_of(needle.m_literals.cbegin(), needle.m_literals.cend(), in) ? Held::Yes : Held::No;
    }
    if (t.decoded.isEmpty()) t.decoded = QString::fromUtf8(t.bytes);
    bool answered = false;
    for (const QRegularExpression &re : needle.m_patterns) {
        const QRegularExpressionMatch m = re.match(t.decoded);
        if (m.hasMatch()) return Held::Yes;
        if (m.isValid()) answered = true;   // invalid: it ran past the engine's limit
    }
    return answered ? Held::No : Held::Unknown;
}

Since since(const QString &root, const QString &ref, const QString &verb) {
    Since s;
    const auto refuse = [&s, &verb](const QString &code, const QString &message) {
        s.refusal = mcp::refusal(code, verb + QStringLiteral(": ") + message);
        return s;
    };
    const bool shaped = !ref.isEmpty() && !ref.startsWith(QLatin1Char('-'))
        && std::none_of(ref.cbegin(), ref.cend(), [](QChar c) { return c.isSpace() || !c.isPrint(); });
    if (!shaped)
        return refuse(QStringLiteral("bad_args"), QStringLiteral("\"lost_since\" must be a git revision, such as HEAD"));
    const auto broken = [&refuse](const GitWrap::Result &r) {
        return refuse(QStringLiteral("git_failed"), GitWrap::failureReason(r));
    };
    const GitWrap::Result inside = GitWrap::run(root, {QStringLiteral("rev-parse"), QStringLiteral("--git-dir")});
    if (noAnswer(inside)) return broken(inside);
    if (inside.exitCode != 0)
        return refuse(QStringLiteral("not_a_git_repo"), QStringLiteral("\"lost_since\" needs a git repository"));
    const GitWrap::Result commit = GitWrap::run(
        root, {QStringLiteral("rev-parse"), QStringLiteral("--verify"), QStringLiteral("--quiet"),
               ref + QStringLiteral("^{commit}")});
    if (noAnswer(commit)) return broken(commit);
    if (commit.exitCode != 0)
        return refuse(QStringLiteral("bad_args"), QStringLiteral("\"lost_since\": no commit \"%1\" here").arg(ref));
    s.sha = QString::fromLatin1(commit.stdoutBytes).trimmed();
    constexpr int kMaxNames = 16 * 1024 * 1024;
    const GitWrap::Result diff = GitWrap::run(
        root, {QStringLiteral("diff"), QStringLiteral("--name-only"), QStringLiteral("-z"),
               QStringLiteral("--no-renames"), QStringLiteral("--no-ext-diff"), QStringLiteral("--relative"),
               s.sha, QStringLiteral("--")},
        kMaxNames);
    if (diff.exitCode != 0 || diff.stdoutTruncated)
        return refuse(QStringLiteral("git_failed"),
                      QStringLiteral("could not list the files changed since %1: %2")
                          .arg(ref, diff.stdoutTruncated ? QStringLiteral("too many") : GitWrap::failureReason(diff)));
    const QList<QByteArray> names = diff.stdoutBytes.split('\0');
    for (const QByteArray &n : names)
        if (!n.isEmpty()) s.changed.insert(QString::fromUtf8(n));
    return s;
}

} // namespace AnchorHold
