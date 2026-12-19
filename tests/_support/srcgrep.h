// Tiny helpers for source-grep tests that need to assert invariants
// over a specific function body without relying on a fixed-size
// `substr(pos, N)` window (which is brittle to body growth — caught
// during ANTS-1348 when cmdGetText's body grew past the 2500-char
// window that the existing `remote_control_get_text` test slurped).
//
// Header-only. Its list readers report through gtest, which every test
// bundle links. Designed to be included from any test_*.cpp that already
// includes `<fstream>` / `<string>`.

#pragma once

#include <cstddef>
#include <fstream>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

namespace ants_test {

// Read the entire file at `path`. Returns empty string on open failure
// (callers can detect via `result.empty()`); errors don't print here so
// the test harness controls the failure message. Crucially this NEVER
// calls std::exit on a missing file (the anti-pattern ANTS-2060 removed:
// a hard exit aborts the whole shared gtest bundle, killing every sibling
// test); a missing source instead yields "" and fails just that one test.
inline std::string slurpFile(const char *path) {
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// std::string overload so call sites that pass a std::string path (the old
// per-file `slurp(const std::string&)` helpers) migrate without a .c_str().
inline std::string slurpFile(const std::string &path) {
    return slurpFile(path.c_str());
}

// ANTS-1677 — read every path in a `;`-separated source list, in order,
// joined with '\n'. Unguarded: it takes the list as an argument, so it
// compiles in every bundle.
// ANTS-5634 — a path that cannot be opened still contributes "", and is
// reported as a NON-FATAL gtest failure naming it. That fails the calling
// test and no other: an "X is absent" scrape must not pass over part of a
// class, and a hard exit would kill every sibling in the bundle (ANTS-2060).
inline std::string slurpSourceList(const char *list) {
    const std::string paths = list;
    std::string out;
    std::size_t start = 0;
    while (start <= paths.size()) {
        const std::size_t sep = paths.find(';', start);
        const std::size_t end = (sep == std::string::npos) ? paths.size() : sep;
        if (!out.empty()) out += '\n';
        const std::string path = paths.substr(start, end - start);
        if (!std::ifstream(path).is_open())
            ADD_FAILURE() << "source list names a path that cannot be opened: "
                          << path;
        out += slurpFile(path);
        if (sep == std::string::npos) break;
        start = sep + 1;
    }
    return out;
}

// ANTS-3833 — the RemoteControl implementation spans several translation units.
// A scrape that reads one of them reads a fraction of the class: a verb that
// moved to a sibling TU is indistinguishable from a verb that was deleted.
// Reads every path in ANTS_RC_SOURCES, in list order — the slices of the
// original file in cut order, then the TUs added since — joined with a
// newline, so a two-anchor window (find(A), then find(B, posA)) still sees A
// before B. An unreadable path
// fails the calling test, as slurpSourceList says.
//
// THE GUARD IS REQUIRED, NOT DEFENSIVE. This header is included by 278 test
// sources across every bundle, while ANTS_RC_SOURCES is defined for the four
// that carry a source-path definition. An unguarded body referencing the
// macro fails to compile every bundle that does not have it.
#if defined(ANTS_RC_SOURCES)
inline std::string slurpRemoteControl() { return slurpSourceList(ANTS_RC_SOURCES); }
#endif

// ANTS-1677 — the AuditDialog class's text: every file of
// ANTS_AUDITDIALOG_SOURCES, the list CMake builds from
// ANTS_AUDITDIALOG_SOURCES_REL. Guarded for the reason slurpRemoteControl is.
#if defined(ANTS_AUDITDIALOG_SOURCES)
inline std::string slurpAuditDialog() { return slurpSourceList(ANTS_AUDITDIALOG_SOURCES); }
#endif

// ANTS-1677 — the MainWindow class's text: every file of
// ANTS_MAINWINDOW_SOURCES, the list CMake builds from
// ANTS_MAINWINDOW_SOURCES_REL. Guarded for the reason slurpRemoteControl is.
// ANTS-4932 § 2.3 — followed by src/mcptoolregistry.cpp, the project-scoped
// half of the registration list setupClaudeMcpProviders() runs. It is not a
// MainWindow source, so it is not in that list.
// tools/split-motion-check.py's class_texts() copies these readers; change both.
#if defined(ANTS_MAINWINDOW_SOURCES)
inline std::string slurpMainWindow() {
    std::string text = slurpSourceList(ANTS_MAINWINDOW_SOURCES);
#if defined(ANTS_MCP_REGISTRY_SOURCE)
    text += slurpFile(ANTS_MCP_REGISTRY_SOURCE);
#endif
    return text;
}
#endif

// ANTS-1677 — the ClaudeIntegration class's text: every file of
// ANTS_CLAUDEINTEGRATION_SOURCES, the list CMake builds from
// ANTS_CLAUDEINTEGRATION_SOURCES_REL. Guarded for the reason slurpRemoteControl is.
#if defined(ANTS_CLAUDEINTEGRATION_SOURCES)
inline std::string slurpClaudeIntegration() {
    return slurpSourceList(ANTS_CLAUDEINTEGRATION_SOURCES);
}
#endif

// ANTS-7427 — the ClaudeStatusBarController class's text: every file of
// ANTS_CLAUDESTATUSWIDGETS_SOURCES, the list CMake builds from
// ANTS_CLAUDESTATUSWIDGETS_SOURCES_REL. Guarded for the reason slurpRemoteControl is.
#if defined(ANTS_CLAUDESTATUSWIDGETS_SOURCES)
inline std::string slurpClaudeStatusWidgets() {
    return slurpSourceList(ANTS_CLAUDESTATUSWIDGETS_SOURCES);
}
#endif

// Return the body of the function whose signature starts with the
// `signatureAnchor` substring (e.g. "RemoteControl::cmdGetText"). The
// scan finds the first '{' at or after the anchor, then walks forward
// counting braces with awareness of:
//   - string literals "..." (handles backslash-escaped quotes)
//   - character literals '...' (single-char; handles escapes)
//   - line comments  // ...EOL
//   - block comments /* ... */
//
// Returns the substring between (and including) the opening `{` and
// the matching closing `}`. On any failure (signature not found,
// unbalanced braces) returns the empty string.
//
// This is deliberately conservative — it doesn't try to parse
// raw-string literals, trigraphs, or weird preprocessor games. The
// goal is robustness against ordinary function-body growth, not a
// full C++ tokeniser.
// tools/split-motion-check.py ports this byte for byte; change both.
inline std::string slurpFunctionBody(const std::string &src,
                                     const std::string &signatureAnchor) {
    const std::size_t sigPos = src.find(signatureAnchor);
    if (sigPos == std::string::npos) return {};

    const std::size_t openBrace = src.find('{', sigPos);
    if (openBrace == std::string::npos) return {};

    int depth = 0;
    const std::size_t n = src.size();
    for (std::size_t i = openBrace; i < n; ++i) {
        const char c = src[i];

        // String literal: skip to closing quote, honouring backslash
        // escapes (so `"\""` is one literal, not two).
        if (c == '"') {
            ++i;
            while (i < n && src[i] != '"') {
                if (src[i] == '\\' && i + 1 < n) ++i;  // skip escaped char
                ++i;
            }
            continue;
        }
        // Character literal: same idea, single-quote.
        if (c == '\'') {
            ++i;
            while (i < n && src[i] != '\'') {
                if (src[i] == '\\' && i + 1 < n) ++i;
                ++i;
            }
            continue;
        }
        // Line comment.
        if (c == '/' && i + 1 < n && src[i + 1] == '/') {
            i += 2;
            while (i < n && src[i] != '\n') ++i;
            continue;
        }
        // Block comment.
        if (c == '/' && i + 1 < n && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) ++i;
            ++i;  // skip the '/' of the close
            continue;
        }

        if (c == '{') ++depth;
        else if (c == '}') {
            --depth;
            if (depth == 0) {
                return src.substr(openBrace, i - openBrace + 1);
            }
        }
    }
    return {};  // unbalanced
}

// ANTS-3681 — the region between two structural anchors, for a block that is
// not a function body (a registration entry, a schema block, one arm of a
// dispatch chain). `slurpFunctionBody` above covers the function case; this
// covers the rest, so a test never needs a byte count.
//
// Returns from `startAnchor` up to but excluding the next `endAnchor` after
// it. On any failure — either anchor missing — returns "" rather than a tail
// running to end-of-file: a caller asserting an ABSENCE over a region that
// silently became the whole file passes for the wrong reason, which is the
// same failure the byte windows had.
//
// Measured when this landed: every fixed-byte window converted alongside it
// was seeing a FRACTION of its target — 17% of cmdSpecLint, 20% of
// recordDispatch — so the checks were partially blind and their EXPECT_FALSE
// rows were passing because they had stopped looking.
// tools/split-motion-check.py ports this byte for byte; change both.
inline std::string regionBetween(const std::string &text,
                                 const std::string &startAnchor,
                                 const std::string &endAnchor) {
    const std::size_t s = text.find(startAnchor);
    if (s == std::string::npos) return {};
    const std::size_t e = text.find(endAnchor, s + startAnchor.size());
    if (e == std::string::npos) return {};
    return text.substr(s, e - s);
}

// ANTS-4919 — the body of each `void appendToolSchemas<Part>(QJsonArray &tools)`
// piece in `cc`, in text order, each preceded by '\n'. Every descriptor, and
// none of the branch's tail, whose lookup tables
// name every tool: a scrape anchoring on one verb's descriptor reads this, so
// its first match is that descriptor wherever the pieces' files sit in the list.
inline std::string toolSchemaPiecesText(const std::string &cc) {
    std::string out;
    const std::string sig = "\nvoid appendToolSchemas";
    for (auto p = cc.find(sig); p != std::string::npos; p = cc.find(sig, p + 1)) {
        const std::size_t paren = cc.find('(', p);
        if (paren == std::string::npos) break;
        out += '\n';
        out += slurpFunctionBody(cc, cc.substr(p + 1, paren - p));
    }
    return out;
}

// ANTS-4919 — every tools/list descriptor in ClaudeIntegration's text `cc`:
// the body of ClaudeIntegration::mcpToolsList (the piece calls and the tail
// that post-processes the array; ANTS-6223 moved it out of handleMcpRequest),
// then the body of each `void appendToolSchemas<Part>(QJsonArray &tools)`
// piece in text order (ANTS-1677 § 2.2 kind B). Found by
// definition, not by file, so it holds when a piece moves to another file of
// the class. "" when mcpToolsList is missing.
inline std::string toolsListDescriptorText(const std::string &cc) {
    std::string out =
        slurpFunctionBody(cc, "QJsonObject ClaudeIntegration::mcpToolsList(");
    if (out.empty()) return {};
    return out + toolSchemaPiecesText(cc);
}

// Convenience overload: combines slurpFile + slurpFunctionBody.
inline std::string slurpFunctionBody(const char *path,
                                     const std::string &signatureAnchor) {
    return slurpFunctionBody(slurpFile(path), signatureAnchor);
}

// Return `src` with every `//` and `/* */` comment removed, string and
// character literals left intact. ANTS-3662 — a scrape asserting that code does
// NOT do something ("this engine never spawns a subprocess") fires on a comment
// that merely names the thing, and a comment is exactly where such a rule gets
// explained: `speclint.cpp` cites `QProcess` as an example of a code span that
// is not a command, and the ban-list scrape read its own documentation as a
// violation. Forbidding the prose to name the rule is the wrong fix — same
// class as the fixed-byte scrape windows ANTS-3681 replaced.
//
// Comment bodies are replaced by a single space rather than deleted, so tokens
// on either side of a stripped comment cannot fuse into a third token that
// matches something neither of them did.
//
// Conservative in the same way slurpFunctionBody is: no raw-string literals, no
// trigraphs, no preprocessor games. Erring toward keeping text is the safe
// direction here — a leftover comment can only make a ban-list scrape stricter.
// tools/split-motion-check.py ports this byte for byte; change both.
inline std::string stripComments(const std::string &src) {
    std::string out;
    out.reserve(src.size());
    const std::size_t n = src.size();
    for (std::size_t i = 0; i < n; ++i) {
        const char c = src[i];
        if (c == '"' || c == '\'') {
            const char quote = c;
            out.push_back(c);
            ++i;
            while (i < n && src[i] != quote) {
                if (src[i] == '\\' && i + 1 < n) { out.push_back(src[i]); ++i; }
                out.push_back(src[i]);
                ++i;
            }
            if (i < n) out.push_back(src[i]);
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '/') {
            i += 2;
            while (i < n && src[i] != '\n') ++i;
            out.push_back('\n');   // keep line structure for line-based greps
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) ++i;
            ++i;                   // skip the '/' of the close
            out.push_back(' ');
            continue;
        }
        out.push_back(c);
    }
    return out;
}

// ANTS-3720 — the region of `src` describing ONE MCP tool: from that tool's
// `["name"] = "<tool>"` registration up to the next tool's, or EOF.
//
// Replaces the fixed-byte `substr(pos, N)` windows the schema scrapes used to
// take. Those had to be widened every time a SIBLING property gained a
// sentence — seven times on roadmap_query alone, each a test edit with no
// behavioural meaning, and each failure indistinguishable from the property
// genuinely having been dropped. The block bound moves with the descriptor
// instead, so only a real removal reddens the test.
//
// A missing anchor returns "" (the caller's ASSERT reports it). If the NEXT
// tool's registration is written some other way the region runs to EOF — the
// safe direction for a must-contain assertion, at the cost of the
// doesn't-bleed-into-the-next-descriptor property.
// tools/split-motion-check.py ports this byte for byte; change both.
inline std::string mcpToolDescriptor(const std::string &src,
                                     const std::string &toolName) {
    const std::string kNameAssign = "[\"name\"] = \"";
    const std::string anchor      = kNameAssign + toolName + "\"";
    const std::size_t pos = src.find(anchor);
    if (pos == std::string::npos) return {};
    const std::size_t next = src.find(kNameAssign, pos + anchor.size());
    return src.substr(pos, next == std::string::npos
                               ? std::string::npos
                               : next - pos);
}

// ANTS-6887 — whether a descriptor region's setInputSchema call lists `arg`
// as required: `setInputSchema(t, schema, {"op", "caller_cwd"})` requires
// "op" and "caller_cwd". False when the region has no such call.
inline bool mcpRequiresArg(const std::string &region, const std::string &arg) {
    const std::size_t call = region.find("setInputSchema(");
    if (call == std::string::npos) return false;
    const std::size_t open  = region.find('{', call);
    const std::size_t close = region.find('}', open);
    if (close == std::string::npos) return false;
    const std::size_t hit = region.find('"' + arg + '"', open);
    return hit < close;
}

// Count non-overlapping occurrences of `needle` in `hay`.
inline std::size_t countOccurrences(const std::string &hay,
                                    const std::string &needle) {
    if (needle.empty()) return 0;
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = hay.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

// Collapse every run of whitespace (space, tab, newline, CR, FF, VT) to a
// single space and drop leading/trailing whitespace. ANTS-2067 — match a
// whitespace-normalised source against a whitespace-normalised needle so a
// source-grep assertion stops being fragile to reindentation / wrapping
// (the failure mode where a test had to enumerate three indent variants of
// the same line, or a production-code reformat false-failed the grep).
inline std::string squashWhitespace(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    bool inWs = false;
    for (char c : s) {
        const bool ws = (c == ' ' || c == '\t' || c == '\n' ||
                         c == '\r' || c == '\f' || c == '\v');
        if (ws) {
            inWs = true;
            continue;
        }
        if (inWs && !out.empty()) out.push_back(' ');
        inWs = false;
        out.push_back(c);
    }
    return out;
}

// ANTS-6185 / ANTS-7070 — an MCP provider's body, comments stripped: the
// MainWindow method its registration calls. Empty unless the `verb`
// registration calls `method`, so a scrape cannot pass on code the verb
// never runs.
#if defined(ANTS_MAINWINDOW_SOURCES)
inline std::string providerMethodBody(const std::string &verb,
                                      const std::string &method) {
    const std::string mw = stripComments(slurpMainWindow());
    const std::string kReg = "registerToolProvider(\"" + verb + "\"";
    const std::size_t reg = mw.find(kReg);
    if (reg == std::string::npos) return {};
    const std::size_t next = mw.find("registerToolProvider(", reg + kReg.size());
    // "(args" so a provider that replies later, method(args, reply), counts.
    if (mw.substr(reg, next - reg).find(method + "(args") == std::string::npos)
        return {};
    const std::string body = slurpFunctionBody(mw, "QString MainWindow::" + method + "(");
    return body.empty() ? slurpFunctionBody(mw, "void MainWindow::" + method + "(") : body;
}

inline std::string scrollbackProviderBody() {
    return providerMethodBody("get_scrollback", "mcpGetScrollback");
}
#endif

}  // namespace ants_test
