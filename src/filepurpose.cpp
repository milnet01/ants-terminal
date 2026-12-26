// ANTS-4914 — see filepurpose.h.

#include "filepurpose.h"

#include "fileoutline.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

namespace FilePurpose {

namespace {

bool matches(const QRegularExpression &rx, const QString &text) {
    return rx.match(text).hasMatch();
}

// What a line comment starts with in this file; empty for a language not read.
QString lineMarker(const QFileInfo &file, const QByteArray &head) {
    const QString ext = file.suffix().toLower();
    const QString name = file.fileName();
    if (FileOutline::isCmakeFileName(name) || FileOutline::isContainerFileName(name)
        || FileOutline::isCmakeExt(ext)
        || FileOutline::isShExt(ext) || FileOutline::isYamlExt(ext)
        || ext == QLatin1String("py") || ext == QLatin1String("rb")
        || ext == QLatin1String("toml") || ext == QLatin1String("spec"))   // RPM or PyInstaller
        return QStringLiteral("#");
    if (FileOutline::isCFamilyExt(ext) || FileOutline::isGenericExt(ext)
        || FileOutline::isGlslExt(ext) || ext == QLatin1String("qml")
        || ext == QLatin1String("css"))
        return QStringLiteral("//");
    if (ext == QLatin1String("lua")) return QStringLiteral("--");
    if (FileOutline::isAsmExt(ext)) return QStringLiteral(";");
    // A script with no extension, such as a git hook.
    return head.startsWith("#!") ? QStringLiteral("#") : QString();
}

// A line of code that may stand before the opening comment: a shebang, a header
// guard, a GLSL #version, YAML's "---".
bool isPreamble(const QString &line) {
    static const QRegularExpression rx(QStringLiteral(
        R"(^(#!|<\?php|---$|#\s*version\b|#\s*pragma\s+once|)"
        R"(#\s*(ifndef|define)\s+\w+_H(H|PP|XX)?(_\w*)?\s*$))"));
    return matches(rx, line);
}

// "-*- coding: utf-8 -*-", for Emacs.
bool isEditorLine(const QString &line) {
    static const QRegularExpression rx(QStringLiteral(R"(-\*-.*-\*-)"));
    return matches(rx, line);
}

// A line written for another editor, a linter or a documentation tool.
bool isDirective(const QString &line) {
    static const QRegularExpression rx(
        QStringLiteral(R"(^(vim?|ex):|^coding[:=]|^shellcheck \w+=|)"
                       R"(^(syntax|escape|check)\s*=|^clang-format (on|off)|^eslint-|^NOLINT|^\$Id|^go:|^\+build |)"
                       R"(^(pylint|mypy|flake8|ruff|pyright|type|fmt|isort): |)"
                       R"(^(authors?|date|version): |^[@\\]\w+)"),
        QRegularExpression::CaseInsensitiveOption);
    return matches(rx, line);
}

// One line that names the owner or the licence.
bool isLicenceTag(const QString &line) {
    static const QRegularExpression rx(
        QStringLiteral(R"(^(copyright\b|\(c\)|©|SPDX-)|copyright \(c\)|all rights reserved)"),
        QRegularExpression::CaseInsensitiveOption);
    return matches(rx, line);
}

// The start of a licence text, which fills the rest of its paragraph.
bool isLicenceText(const QString &line) {
    static const QRegularExpression rx(
        QStringLiteral(R"(is free software|licensed under|under the terms of|)"
                       R"(distributed in the hope|received a copy of|redistribut|)"
                       R"(permission is hereby|subject to the terms|is governed by|)"
                       R"(above copyright|software is provided)"),
        QRegularExpression::CaseInsensitiveOption);
    return matches(rx, line);
}

// Takes the opening comment line by line and splits it into paragraphs,
// without comment marks, tool lines or licences.
class Paragraphs {
public:
    explicit Paragraphs(const QString &fileName) : m_fileName(fileName) {}

    void breakHere() {
        m_inLicence = false;
        if (!m_all.last().isEmpty()) m_all << QStringList();
    }

    void add(QString line) {
        line = line.trimmed();
        // The marks of "///", "//!" and " * ", a rule such as "=====", and the
        // right edge of a box. "C#" and "~/.config" keep theirs.
        static const QRegularExpression marks(QStringLiteral(
            R"(^[/*!#;]+(?=\s|$)|^[=~*#/;-]{3,}|[=~*#/;-]{3,}$|\s[*#;/]+$)"));
        static const QRegularExpression brief(QStringLiteral(R"(^[@\\]brief\s+)"));
        static const QRegularExpression letters(QStringLiteral(R"(\w)"));
        if (isEditorLine(line)) return;   // before its -*- goes as a mark
        line = line.remove(marks).trimmed();
        if (const auto m = brief.match(line); m.hasMatch()) {
            m_all.last() = {line.mid(m.capturedLength())};
            return;
        }
        if (!matches(letters, line)) {
            breakHere();
            return;
        }
        if (isLicenceText(line)) m_inLicence = true;
        if (m_inLicence || isLicenceTag(line) || isDirective(line) || line == m_fileName) return;
        m_all.last() << line;
    }

    const QList<QStringList> &all() const { return m_all; }

private:
    QString m_fileName;
    QList<QStringList> m_all{{}};
    bool m_inLicence = false;
};

// The closing mark when `line` opens a comment of several lines, else empty.
// Takes the opening mark off `line`.
QString openBlock(QString &line, const QString &marker, bool python) {
    static const QRegularExpression docstring(QStringLiteral(R"rx(^[rRuU]?("""|'''))rx"));
    // Lua's --[[ ]] and CMake's #[[ ]], with any number of = between.
    static const QRegularExpression bracket(QStringLiteral(R"(^(--|#)\[(=*)\[(\.rst:)?)"));
    if (python) {
        if (const auto m = docstring.match(line); m.hasMatch()) {
            line.remove(0, m.capturedLength());
            return m.captured(1);
        }
    }
    if (marker == QLatin1String("//") && line.startsWith(QLatin1String("/*"))) {
        line.remove(0, 2);
        return QStringLiteral("*/");
    }
    if (const auto m = bracket.match(line); m.hasMatch() && m.captured(1) == marker) {
        line.remove(0, m.capturedLength());
        return QLatin1Char(']') + m.captured(2) + QLatin1Char(']');
    }
    return {};
}

// Reads `head` up to the first line of code.
QList<QStringList> openingComment(const QString &head, const QString &fileName,
                                  const QString &marker, bool python) {
    Paragraphs out(fileName);
    QString blockEnd;   // set inside a comment of several lines
    const QStringList lines = head.split(QLatin1Char('\n'));
    for (const QString &raw : lines) {
        QString line = raw.trimmed();
        if (blockEnd.isEmpty()) {
            if (line.isEmpty()) {
                out.breakHere();
                continue;
            }
            if (isPreamble(line)) continue;
            blockEnd = openBlock(line, marker, python);
            if (blockEnd.isEmpty()) {
                if (!line.startsWith(marker)) break;
                out.add(line.mid(marker.size()));
                continue;
            }
            out.breakHere();
        }
        const qsizetype end = line.indexOf(blockEnd);
        if (end < 0) {
            out.add(line);
            continue;
        }
        out.add(line.left(end));
        if (!line.mid(end + blockEnd.size()).trimmed().isEmpty()) break;   // code after it
        out.breakHere();
        blockEnd.clear();
    }
    return out.all();
}

QString firstSentence(const QString &text) {
    static const QRegularExpression stop(QStringLiteral(
        R"((?<=[^\s.])(?<!\be\.g)(?<!\bi\.e)(?<!\betc)(?<!\bvs)(?<!\bcf)[.!?](?=\s|$))"));
    const auto m = stop.match(text);
    if (!m.hasMatch()) return text;
    // A question keeps its mark.
    const bool question = m.captured() == QLatin1String("?");
    return text.left(question ? m.capturedEnd() : m.capturedStart());
}

QString cut(const QString &text) {
    if (text.size() <= kMaxChars) return text;
    const qsizetype space = text.lastIndexOf(QLatin1Char(' '), kMaxChars - 1);
    return text.left(space > 0 ? space : kMaxChars - 1) + QChar(0x2026);
}

QString lineFrom(const QStringList &paragraph, const QString &fileName) {
    QString text = paragraph.join(QLatin1Char(' ')).simplified();
    // "foo.cpp — ", "foo.cpp (ANTS-12) — ", "ANTS-12 § 2.1 — ", in either order.
    // The excluded names look like an item id and are not one.
    static const QRegularExpression dash(
        QStringLiteral(R"(^(\s*\([^)]*\))?\s*(—|–|--?|:)\s+)"));
    static const QRegularExpression id(QStringLiteral(
        R"(^(?!(UTF|SHA|ISO|IEC|IEEE|RFC|CVE|AES|ECMA|CP|VT|X|H)-)[A-Z][A-Z0-9_]*-\d+)"
        R"([^—:]{0,60}?(\s*[—–]\s*|:\s+|\s--?\s+))"));
    for (int i = 0; i < 2; ++i) {
        if (text.startsWith(fileName)) {
            const auto m = dash.match(text.mid(fileName.size()));
            if (m.hasMatch()) text.remove(0, fileName.size() + m.capturedLength());
        }
        text.remove(id);
    }
    text = firstSentence(text);
    // A capital for a word, not for a name such as doc_lint or main.cpp.
    static const QRegularExpression word(QStringLiteral(R"(^[a-z]+(?=[\s,:;]|$))"));
    if (matches(word, text)) text[0] = text.at(0).toUpper();
    return cut(text);
}

QString markdownTitle(const QString &head) {
    bool fenced = false;
    const QStringList lines = head.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (line.startsWith(QLatin1String("```")) || line.startsWith(QLatin1String("~~~")))
            fenced = !fenced;
        else if (!fenced && line.startsWith(QLatin1String("# ")))
            return cut(line.mid(2).simplified());
    }
    return {};
}

QString htmlTitle(const QString &head) {
    static const QRegularExpression rx(QStringLiteral("<title>([^<]+)"),
                                       QRegularExpression::CaseInsensitiveOption);
    QString title = rx.match(head).captured(1).simplified();
    return cut(title.replace(QLatin1String("&amp;"), QLatin1String("&")));
}

}  // namespace

QString fromHead(const QString &path, const QByteArray &head) {
    const QFileInfo file(path);
    const QString ext = file.suffix().toLower();
    const QString text = QString::fromUtf8(head.left(kHeadBytes));
    if (ext == QLatin1String("md") || ext == QLatin1String("markdown")) return markdownTitle(text);
    if (FileOutline::isHtmlExt(ext)) return htmlTitle(text);
    const QString marker = lineMarker(file, head);
    if (marker.isEmpty()) return {};
    // A PyInstaller .spec may open with a docstring; an RPM one never does.
    const bool python = ext == QLatin1String("py") || ext == QLatin1String("spec")
        || FileOutline::isPythonShebang(head.left(head.indexOf('\n')));
    const QList<QStringList> all = openingComment(text, file.fileName(), marker, python);
    for (const QStringList &paragraph : all) {
        const QString line = lineFrom(paragraph, file.fileName());
        if (!line.isEmpty()) return line;
    }
    return {};
}

QString resolved(const QString &path, const QString &own,
                 const std::function<QString(const QString &path)> &purposeOf) {
    static const QRegularExpression source(QStringLiteral(R"(\.(c|cc|cpp|cxx)$)"));
    // "See foo.h", "Implementation", "Foo implementation — see foo.h".
    static const QRegularExpression pointsAtHeader(
        QStringLiteral(R"(^(see\b|(\S+\s+)?implementation\b(?!\s+of\b)))"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = source.match(path);
    if (!m.hasMatch() || (!own.isEmpty() && !matches(pointsAtHeader, own))) return own;
    for (const char *ext : {".h", ".hpp", ".hh", ".hxx"}) {
        const QString line = purposeOf(path.left(m.capturedStart()) + QLatin1String(ext));
        if (!line.isEmpty()) return line;
    }
    return own;
}

}  // namespace FilePurpose
