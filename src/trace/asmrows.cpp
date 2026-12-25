// ANTS-6779 — see asmrows.h.

#include "trace/asmrows.h"
#include "utf8cut.h"

#include <QSet>

#include <cctype>
#include <cstring>

namespace trace {

namespace {

bool isNameByte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           (c != '\0' && std::strchr("_$#@~.?", c));
}

bool isJump(const QByteArray &word) {
    static const QSet<QByteArray> jumps = {
        "call", "jmp", "ja", "jae", "jb", "jbe", "jc", "je", "jg", "jge", "jl", "jle",
        "jna", "jnae", "jnb", "jnbe", "jnc", "jne", "jng", "jnge", "jnl", "jnle", "jno",
        "jnp", "jns", "jnz", "jo", "jp", "jpe", "jpo", "js", "jz", "jcxz", "jecxz",
        "jrcxz", "loop", "loope", "loopne", "loopnz", "loopz"};
    return jumps.contains(word);
}

bool isDataDirective(const QByteArray &word) {
    static const QSet<QByteArray> data = {
        "db", "dw", "dd", "dq", "dt", "do", "dy", "dz", "incbin",
        "resb", "resw", "resd", "resq", "rest", "reso", "resy", "resz"};
    return data.contains(word);
}

// Words that sit between a jump and its target.
bool isTargetPrefix(const QByteArray &word) {
    static const QSet<QByteArray> prefixes = {
        "short", "near", "far", "strict", "word", "dword", "qword", "rel", "abs"};
    return prefixes.contains(word);
}

bool isDataSection(const QByteArray &name) {
    for (const char *p : {".data", ".rodata", ".bss", ".tdata", ".tbss", ".ldata",
                          ".lrodata", ".lbss", ".note", ".comment"})
        if (name.startsWith(p)) return true;
    return false;
}

struct Word {
    QByteArray text;
    int start = 0;
    int end = 0;
    QByteArray lower() const { return text.toLower(); }
};

class Reader {
public:
    explicit Reader(const QByteArray &text)
        : m_text(text), m_rows(std::make_shared<FileRows>()) {}

    std::shared_ptr<const FileRows> read() {
        const int size = int(m_text.size());
        for (int start = 0; start < size;) {
            int end = int(m_text.indexOf('\n', start));
            if (end < 0) end = size;
            ++m_line;
            m_codeEnd = markCommentAndStrings(start, end);
            const bool continues = m_codeEnd > start && m_text.at(m_codeEnd - 1) == '\\';
            if (m_continued) {
                if (m_openDefine >= 0) extend(m_openDefine);
            } else {
                m_openDefine = -1;
                statement(start);
            }
            m_continued = continues;
            start = end + 1;
        }
        return m_rows;
    }

private:
    // Records the line's strings and comment; returns where its code ends.
    int markCommentAndStrings(int start, int end) {
        int codeEnd = end;
        for (int i = start; i < end; ++i) {
            const char c = m_text.at(i);
            if (c == ';') {
                m_rows->comments.append({uint32_t(i), uint32_t(end)});
                codeEnd = i;
                break;
            }
            if (c != '"' && c != '\'' && c != '`') continue;
            const int open = i++;
            while (i < end && m_text.at(i) != c)
                i += (c == '`' && m_text.at(i) == '\\') ? 2 : 1;   // only `…` has escapes
            i = qMin(i, end - 1);
            m_rows->strings.append({uint32_t(open), uint32_t(i + 1)});
        }
        while (codeEnd > start && isspace(uchar(m_text.at(codeEnd - 1)))) --codeEnd;
        return codeEnd;
    }

    int skipBlanks(int i) const {
        while (i < m_codeEnd && (m_text.at(i) == ' ' || m_text.at(i) == '\t')) ++i;
        return i;
    }

    // The name at `i`, or an empty Word. A leading `$` only marks the word as
    // a name (`$eax`), so it is left off.
    Word wordAt(int i) const {
        Word w;
        w.start = skipBlanks(i);
        if (w.start + 1 < m_codeEnd && m_text.at(w.start) == '$' &&
            isNameByte(m_text.at(w.start + 1)))
            ++w.start;
        w.end = w.start;
        while (w.end < m_codeEnd && isNameByte(m_text.at(w.end))) ++w.end;
        w.text = m_text.mid(w.start, w.end - w.start);
        return w;
    }

    // True for `db 0` and `times 64 db 0`, where `first` starts the text.
    bool isData(const Word &first) const {
        if (first.lower() != "times") return isDataDirective(first.lower());
        for (int i = first.end; i < m_codeEnd;) {
            const Word w = wordAt(i);
            if (isDataDirective(w.lower())) return true;
            i = qMax(w.end, i + 1);
        }
        return false;
    }

    int define(const Word &name, const char *kind, int from, bool isDeclaration = false) {
        if (name.text.isEmpty()) return -1;
        DefRow d;
        d.name = QString::fromUtf8(name.text);
        d.kind = QString::fromLatin1(kind);
        d.isDeclaration = isDeclaration;
        d.line = d.endLine = m_line;
        const int lineStart = int(m_text.lastIndexOf('\n', from)) + 1;
        d.column = from - lineStart;
        d.node = {uint32_t(from), uint32_t(m_codeEnd)};
        d.nameRange = {uint32_t(name.start), uint32_t(name.end)};
        QByteArray signature = m_text.mid(from, m_codeEnd - from).simplified();
        if (signature.size() > kSignatureMax) signature = Utf8Cut::prefix(signature, kSignatureMax);
        d.signature = QString::fromUtf8(signature);
        m_rows->defs.append(d);
        return int(m_rows->defs.size()) - 1;
    }

    // Makes the current line the last one of definition `index`.
    void extend(int index) {
        m_rows->defs[index].endLine = m_line;
        m_rows->defs[index].node.end = uint32_t(m_codeEnd);
    }

    void call(const Word &name) {
        if (name.text.isEmpty() || isdigit(uchar(name.text.at(0))) ||
            name.text.at(0) == '.' || name.text.at(0) == '%')
            return;   // a number, a local label or a macro's own label
        CallRow c;
        c.name = QString::fromUtf8(name.text);
        c.line = m_line;
        c.column = name.start - (int(m_text.lastIndexOf('\n', name.start)) + 1);
        c.nameRange = {uint32_t(name.start), uint32_t(name.end)};
        m_rows->calls.append(c);
    }

    void statement(int start) {
        int at = skipBlanks(start);
        if (at >= m_codeEnd) return;
        if (m_text.at(at) == '%') {
            // `%%name:` is a label local to its macro; `%1` is a parameter.
            const bool label = at + 1 < m_codeEnd &&
                (m_text.at(at + 1) == '%' || isdigit(uchar(m_text.at(at + 1))));
            if (!label) return preprocessor(at);
            const qsizetype colon = m_text.indexOf(':', at);
            if (colon >= 0 && colon < m_codeEnd) instruction(wordAt(int(colon) + 1));
            return;
        }
        if (m_text.at(at) == '[') ++at;   // `[section .text]`, the primitive form
        const Word first = wordAt(at);
        if (first.text.isEmpty() || directive(first, at)) return;

        const int after = skipBlanks(first.end);
        const bool colon = after < m_codeEnd && m_text.at(after) == ':';
        const Word next = wordAt(colon ? after + 1 : after);
        if (next.lower() == "equ") {
            define(first, "constant", at);
            return;
        }
        const bool data = isData(next);
        // `msg db 0` and `buf times 64 db 0` name data with no colon.
        if (!colon && !(data && !isDataDirective(first.lower()))) {
            instruction(first);
            return;
        }
        const bool local = first.text.at(0) == '.';
        if (!local && m_openBlock < 0)
            m_openLabel = define(first, data || m_dataSection ? "variable" : "function", at);
        if (!next.text.isEmpty() && !data) instruction(next);
        else if (m_openLabel >= 0) extend(m_openLabel);
    }

    // `%macro`, `%define` and the rest of the lines the preprocessor reads.
    void preprocessor(int at) {
        const Word verb = wordAt(at + 1);
        const QByteArray v = verb.lower();
        static const QSet<QByteArray> defines = {"define", "idefine", "xdefine", "ixdefine",
                                                 "defstr", "idefstr", "deftok", "ideftok",
                                                 "defalias", "idefalias"};
        if (v == "macro" || v == "imacro" || v == "rmacro" || v == "irmacro") {
            m_openLabel = -1;
            m_openBlock = define(wordAt(verb.end), "macro", at);
        } else if (v == "endmacro" || v == "endm") {
            closeBlock();
        } else if (defines.contains(v)) {
            m_openDefine = define(wordAt(verb.end), "macro", at);
        } else if (v == "assign" || v == "iassign") {
            m_openDefine = define(wordAt(verb.end), "constant", at);
        } else if (v == "include" || v == "use" || v == "pathsearch") {
            m_rows->imports.append({uint32_t(at), uint32_t(m_codeEnd)});
        }
    }

    void closeBlock() {
        if (m_openBlock >= 0) extend(m_openBlock);
        m_openBlock = -1;
    }

    // An assembler directive that ends a label's body. False for any other word.
    bool directive(const Word &first, int at) {
        const QByteArray d = first.lower();
        if (d == "section" || d == "segment") {
            m_dataSection = isDataSection(wordAt(first.end).lower());
        } else if (d == "extern" || d == "required") {
            // `extern a, b:function`: one declaration a name.
            for (int i = first.end; i < m_codeEnd;) {
                define(wordAt(i), "function", at, true);
                const qsizetype comma = m_text.indexOf(',', i);
                if (comma < 0 || comma >= m_codeEnd) break;
                i = int(comma) + 1;
            }
        } else if (d == "struc") {
            m_openBlock = define(wordAt(first.end), "type", at);
        } else if (d == "endstruc") {
            closeBlock();
        } else if (d != "global" && d != "common" && d != "static") {
            return false;
        }
        m_openLabel = -1;
        return true;
    }

    void instruction(const Word &first) {
        if (m_openLabel >= 0) extend(m_openLabel);
        const QByteArray mnemonic = first.lower();
        if (mnemonic == "bnd" || mnemonic == "notrack") {
            instruction(wordAt(first.end));
            return;
        }
        if (!isJump(mnemonic)) {
            if (!isDataDirective(mnemonic)) call(first);
            return;
        }
        Word target = wordAt(first.end);
        while (true) {
            if (target.text.isEmpty()) {
                if (target.start >= m_codeEnd || m_text.at(target.start) != '[') return;
                target = wordAt(target.start + 1);
            } else if (isTargetPrefix(target.lower())) {
                target = wordAt(target.end);
            } else {
                break;
            }
        }
        call(target);
    }

    const QByteArray &m_text;
    std::shared_ptr<FileRows> m_rows;
    int m_line = 0;
    int m_codeEnd = 0;           // of the current line
    bool m_dataSection = false;
    bool m_continued = false;    // the line before ended in a backslash
    // Indexes into defs of what is still open, -1 for none.
    int m_openLabel = -1;
    int m_openBlock = -1;        // a %macro or struc
    int m_openDefine = -1;
};

}  // namespace

std::shared_ptr<const FileRows> readAsmRows(const QByteArray &text) {
    return Reader(text).read();
}

}  // namespace trace
