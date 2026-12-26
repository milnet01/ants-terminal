#pragma once

// source_scrapes (ANTS-6280) — does a file's text hold the string or regex a
// test searches for, now and at a git revision. Contract:
// tests/features/mcp_source_scrapes/spec.md, invariants 28 and 29.

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QString>

namespace AnchorHold {

// Unknown: a regex this engine cannot compile or finish, or a file it could
// not read whole.
enum class Held { No, Yes, Unknown };

// One anchor made ready to look for in many files. Tried as written, then with
// C escapes decoded: a row's anchor is the text between the quotes, and
// whether the literal was raw is not kept.
class Needle {
public:
    Needle(const QString &anchor, bool regex);

private:
    friend class Texts;
    bool m_regex;
    QList<QByteArray> m_literals;
    QList<QRegularExpression> m_patterns;
};

// The project's files now, or at a revision. Text is kept up to a budget, so a
// sweep does not hold every source file at once.
class Texts {
public:
    // `sha` empty reads the working tree.
    explicit Texts(const QString &root, const QString &sha = {}) : m_root(root), m_sha(sha) {}
    Held holds(const QString &rel, const Needle &needle);

private:
    struct Text {
        QByteArray bytes;
        bool unread = false;   // too large, or git or the disk gave no answer
        QString decoded;   // filled when the first regex needs it
    };
    Text &text(const QString &rel);

    QString m_root, m_sha;
    QHash<QString, Text> m_texts;
    qsizetype m_held = 0;
};

// What differs between `ref` and the working tree, tracked files only.
struct Since {
    QString sha;             // empty when no ref was asked for
    QSet<QString> changed;   // root-relative, deleted files included
    QJsonObject refusal;     // non-empty on a bad ref, no repository, or a failed git
};
Since since(const QString &root, const QString &ref, const QString &verb);

} // namespace AnchorHold
