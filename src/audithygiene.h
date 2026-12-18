// Audit helpers that need no dialog: two pure parsers that turn
// project-local tool-calibration files into suppression tokens for the
// scanner tool; framework detection, which reads project marker files,
// and the semgrep packs it selects; and the lineHasCode comment/string
// lexer.
//
// Split out from auditdialog.cpp so unit tests can exercise them without
// linking QtWidgets / network / the full dialog machinery. The AuditDialog
// methods `semgrepExcludeFlags()` / `banditSkipFlags()` delegate here.
//
// Origin: RetroDB audit-hygiene report 2026-04-21 — 1.3% signal rate on a
// codebase whose threat model was already documented in .semgrep.yml +
// pyproject.toml, because the runner wasn't reading those files.

#pragma once

#include <QList>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <memory>

namespace AuditHygiene {

// `.semgrep.yml` header block parser. Looks for a comment line containing
// "Excluded upstream rules", then collects any `#   <dotted.id>` comment
// lines that follow, stopping at the first non-comment line.
QStringList parseSemgrepExcludeRules(const QString &ymlText);

// `pyproject.toml` ruff `ignore` parser. Finds the ruff section
// (prefers `[tool.ruff.lint]` over `[tool.ruff]`), locates its `ignore = [...]`
// (or `extend-ignore = [...]`) array, extracts `S<nnn>` codes, and maps them
// to `B<nnn>` codes (bandit's equivalent family).
QStringList parseBanditSkipCodes(const QString &pyprojectText);

// ANTS-1111 — probe `<projectPath>` for framework markers and return
// the list of recognised frameworks (in detection order, deduped).
// Currently recognised:
//   "flask"   — requirements.txt or pyproject.toml mentions "flask" on a line
//   "django"  — manage.py at projectPath OR "django" in those files
//   "react"   — package.json dependencies.react / .react-dom
//   "vue"     — package.json dependencies.vue
//   "qt6"     — CMakeLists.txt at root mentions Qt6:: or find_package(Qt6
//   "rust"    — Cargo.toml at root
//   "go"      — go.mod at root
// Empty list when none match. Pure file IO bounded to projectPath.
QStringList detectProjectFrameworks(const QString &projectPath);

// ANTS-1111 — map detected frameworks to the semgrep rule-pack args
// to splice into a QProcess::start argv list. Each framework
// contributes TWO consecutive entries (`{"--config", "p/flask"}`) so
// the caller can splice without re-tokenising. Unknown framework
// names contribute nothing. Recognised mappings: flask, django,
// react, vue.
QStringList semgrepRulePacks(const QStringList &frameworks);

// ANTS-2210 — classify whether line `line` (1-based) of `source` contains
// real code, as opposed to being entirely inside a comment or string
// literal. The comment/string syntax is selected from `path`'s extension
// (ANTS-1270): C-style (`//`, `/* */`, `"`, `'`, C++ raw strings) by
// default; `#` line comments + Python triple-quotes for `.py`/`.sh`/`.yaml`/
// …; Lua `--`, `--[[ ]]`, `[[ ]]` for `.lua`. Pure — no file IO; the GUI
// `AuditDialog::dropFindingsInCommentsOrStrings()` reads + 2 MB-caps each file
// and asks CodeLines::hasCode, so test_audit can exercise the lexer without
// linking the QDialog TU.
// `line <= 0` returns true (safe default: treat as code, preserve findings).
bool lineHasCode(const QString &source, const QString &path, int line);

// ANTS-7162 — `line` of `source` with every character inside a comment or
// string, and each comment or string delimiter, replaced by a space, so a
// column in it is the same column in the line. Same lexer as lineHasCode.
// Empty for `line <= 0` or a line past the end.
QString codeTextOfLine(const QString &source, const QString &path, int line);

// ANTS-7162 — true when `line` holds code (lineHasCode) and `re` matches it
// outside its comments and strings (codeTextOfLine): a match that sits only
// in a trailing comment or a string literal does not count.
bool matchIsInCode(const QString &source, const QString &path, int line,
                   const QRegularExpression &re);

// ANTS-7336 — the three questions above for many lines of one file, lexing
// it once: the lexer resumes where the last line asked left it, so lines
// asked in order cost one pass in all, and an earlier line restarts it. The
// functions above each build one for a single line.
class CodeLines {
public:
    CodeLines(const QString &source, const QString &path);
    ~CodeLines();
    CodeLines(const CodeLines &) = delete;
    CodeLines &operator=(const CodeLines &) = delete;

    int lineCount() const;
    QString lineText(int line) const;   // without its newline; empty past the end
    bool hasCode(int line);             // lineHasCode
    QString codeText(int line);         // codeTextOfLine
    bool matchIsInCode(int line, const QRegularExpression &re);
    // ANTS-6622 — whether the lexer is in code where `line` begins, rather
    // than inside a string or block comment that an earlier line opened.
    bool startsInCode(int line);

private:
    struct Lexer;
    void lex(int line);

    QString m_source;
    QString m_path;
    QList<qsizetype> m_lineStarts;
    std::unique_ptr<Lexer> m_lexer;
    int m_walkedThrough = 0;   // the last line the lexer has stepped past
    int m_line = 0;            // the line the fields below describe
    bool m_hasCode = false;
    bool m_startsInCode = false;
    QString m_codeText;
};

} // namespace AuditHygiene
