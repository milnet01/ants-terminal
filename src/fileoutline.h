// ANTS-1249 — file_outline regex scanner. Reads a file line-by-line
// via QFile::readLine() and extracts a structured outline (header doc
// + symbol list), one scanner per Mode below. Used by the
// `file_outline` MCP tool and IPC verb so Claude can orient on a
// 5 000-line file at ~1 K tokens instead of a 30 K full Read.
//
// No clangd / no tree-sitter — line regexes cover the 90% case
// per Karpathy §2. PCRE2 JIT + possessive quantifiers + 1024-byte
// per-line cap bound the worst case (INV-8).
//
// See docs/specs/ANTS-1249-file-outline-mcp-tool.md.

#ifndef ANTS_FILEOUTLINE_H
#define ANTS_FILEOUTLINE_H

#include <QByteArray>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace FileOutline {

// ANTS-3839 — the hard ceiling on `symbols[]`, exposed because the
// `file_outline` verb needs the same number: with a `filter=` in play it must
// ask for the WHOLE file (the budget is enforced during collection, so a
// filter applied to a pre-capped list silently misses matches past the cap)
// and then apply the caller's own `max_symbols` to the filtered set. It was
// file-local in fileoutline.cpp; two copies of a cap is how they diverge.
constexpr int kMaxSymbolsCap = 1000;

// ANTS-2159 — net `{` minus `}` on a line, ignoring braces inside string /
// char literals, line comments, and block comments, so the scope counter
// doesn't drift on `"{"` or `// {`. `inBlock` carries block-comment state
// across lines, and `rawClose` the text that ends an open raw string.
// ANTS-3735 — `lastCodeIdxOut` optionally reports the index of the line's
// last non-space CODE character (comments excluded), which is what the
// declaration-vs-definition terminator test needs.
int netBraceDelta(const QString &line, bool &inBlock, QString &rawClose,
                  int *parenDeltaOut = nullptr, int *lastCodeIdxOut = nullptr);

// Mode hint matches the MCP tool surface — "auto" + the explicit
// languages. Unknown extensions fall through to a byte-count-only
// envelope (still useful for orientation).
//
// ANTS-2150 — `Generic` is one shared brace-family regex set (Rust, Go,
// JS/TS, Java, C#, Kotlin, Swift, Scala, PHP, Ruby, UnrealScript). It is auto-detected from
// the file extension (pickModeByExt); the response `language` field still
// reports the precise language name (rust / go / typescript …) so the map
// stays useful. One mode covers many languages because their top-level
// declaration syntax overlaps enough that a keyword/method/arrow regex
// trio extracts the 90% case — the same Karpathy §2 bet the C++/Py set makes.
enum class Mode {
    Auto,
    Cpp,
    Py,
    Md,
    Json,
    Generic,
    // ANTS-4361 — a single self-contained HTML page, which is the normal
    // shape for a small local tool and was the LARGEST file in the reporting
    // project: 828 lines returning language:"unknown" and no symbols at all,
    // so learning where things were cost a full native Read (~10k tokens) —
    // the verb's own 13-39× saving forgone on the one file that most needed
    // it.
    //
    // Structural LANDMARKS, never a DOM parse: each <style>/<script> block as
    // a region with its start line, and every element carrying an `id=` as an
    // anchor. The valuable half is nearly free — the JS inside a <script> IS
    // the brace family this outliner already parses well, so its top-level
    // declarations come from the existing parser run over those lines with an
    // offset. Only the extension ever routed it to the fallback.
    Html,
    // ANTS-3800 — GLSL / Vulkan shader stages. Extracted through the Cpp path
    // (the declaration grammar is the same shape: `<type> <name>(<args>)` at
    // file scope followed by `{`), but reported as its own language so the
    // three verbs that name a language set finally agree. find_definition and
    // find_caller have advertised `glsl` since ANTS-3558 while this verb
    // answered {language:"unknown"} with no symbols at all — which also broke
    // read_region's symbol mode, since it resolves through this outline.
    Glsl,
    // ANTS-4826 — shell. The same drift ANTS-3800/ANTS-4096 fixed for shaders
    // and ANTS-4425 for HTML, a third time: SymbolQuery::langForExt has mapped
    // `.sh` and `.bash` to Lang::Sh all along, so find_definition and
    // workspace_search advertise `sh` while this verb answered
    // {language:"unknown"} with no symbols at all.
    //
    // Reported independently by three projects. Shell is where a project's
    // release and launcher logic lives — the files a session most wants to
    // orient in without a full Read — and all three fell back to grep or cat.
    //
    // Landmarks, not a parse: the two function spellings and top-level
    // assignments. A script is also routinely EXTENSIONLESS (a hook, a
    // launcher), so the shebang promotes one when the extension says nothing.
    Sh,
    // ANTS-6801 — NASM, CMake and YAML, landmarks only: global labels,
    // macros and `equ` constants; function(), macro() and build targets;
    // top-level keys. Without them CodebaseIndex::isIndexableFile, which
    // follows this outliner, left them out of the review partition,
    // function_sizes and comment_claims.
    Asm,
    Cmake,
    Yaml,
    // ANTS-6804 — container build files: each FROM stage and the ENTRYPOINT.
    Dockerfile,
};

Mode parseMode(const QString &s);

// True for a GLSL / Vulkan shader-stage extension (lowercase, no dot).
// ANTS-4096 — exported so CodebaseIndex::isIndexableSuffix keys on the same
// set ANTS-3558 (find_definition) and ANTS-3800 (this verb) already share,
// rather than a fourth copy that can drift out of step with them.
bool isGlslExt(const QString &ext);
// The same set as a list, for the trace verb's extension table.
const QStringList &glslExtensions();

// True for an HTML extension (lowercase, no dot).
// ANTS-4425 — exported for the same reason isGlslExt is: this verb has outlined
// HTML since ANTS-4361 while CodebaseIndex::isIndexableSuffix did not admit it,
// so a site project's pages were invisible to the index and to the
// indie_review computed partition that walks by that predicate. Shared rather
// than re-listed, so the two cannot drift.
bool isHtmlExt(const QString &ext);

// True for a shell extension (lowercase, no dot).
// ANTS-4826 — exported for the reason isGlslExt and isHtmlExt are: the in-step
// rule in codebaseindex.cpp is that count → outline → symbol query cover the
// same files, and a second list there is that drift with an extra step.
bool isShExt(const QString &ext);

// ANTS-6801 — exported for the reason isShExt is. CMake is also known by
// the file name CMakeLists.txt, whose `.txt` would otherwise read as md.
bool isAsmExt(const QString &ext);
bool isCmakeExt(const QString &ext);
bool isCmakeFileName(const QString &fileName);
bool isYamlExt(const QString &ext);
// ANTS-6804 — Containerfile or Dockerfile, with a tag after it
// (Containerfile.android) or a name before it (web.Dockerfile).
bool isContainerFileName(const QString &fileName);

// True for a C or C++ extension (lowercase, no dot): outlined by the C++ set.
// True for a brace-family extension (Rust, Go, JS/TS, … — genericLangName).
// Exported for the reason isShExt is.
bool isCFamilyExt(const QString &ext);
bool isGenericExt(const QString &ext);

// The interpreter a shebang names, by basename, empty when `firstLine` is not
// one. Under `env` it is the first word that is not a `-` flag, so
// `#!/usr/bin/env -S bash` gives `bash`. The trace verb reads scripts with
// it too, so the outline and the trace agree on what a script is.
QByteArray shebangInterpreter(const QByteArray &firstLine);

// True when `firstLine` is a shebang naming a shell interpreter.
// ANTS-4826 — a script is routinely EXTENSIONLESS (a git hook, a launcher, a
// CI gate), and those are the files a session most wants outlined. The
// extension is the only signal pickModeByExt has, so the file's own
// declaration of its language is the one left.
bool isShShebang(const QByteArray &firstLine);

// True when `firstLine` is a shebang naming a Python interpreter. ANTS-6352.
bool isPythonShebang(const QByteArray &firstLine);

// ANTS-4827 — a `.spec` file is Python when PyInstaller reads it, an RPM
// package's or something else otherwise, and only the text says which: a
// PyInstaller spec makes its Analysis( call at the start of a line.
constexpr qint64 kSpecSniffBytes = 256 * 1024;
bool isPyInstallerSpec(const QByteArray &body);
bool isPyInstallerSpec(const QFileInfo &file);   // by name, then text

// How a body ends in a language, by the outline's `language` string: Python
// by indentation, Ruby by the keyword `end`, assembly at the next symbol (a
// label has no closing mark), CMake at its endfunction() or endmacro(), the
// rest by a closing brace. read_region and function_sizes both decide by it.
enum class BodyEnd { Brace, Indent, Keyword, NextSymbol, EndCommand };
BodyEnd bodyEndFor(const QString &language);

// ANTS-7443 — true for the line that closes a BodyEnd::EndCommand body.
bool isEndCommand(const QString &line);

// Compute the outline for a single file. `absPath` MUST be a
// canonical filesystem path under the project root (the caller is
// responsible for the path-escape check; ANTS-1249-INV-1 lives at
// the call site, not here).
//
// On success the returned object is the spec § 2 response shape
// (ok/path/language/header_doc/symbols/truncated/total_bytes/
//  total_lines). Errors return {ok:false, error, code} mirrored
// from the IPC convention.
// ANTS-4384 — `withSizes` adds `bytes` + `lines` to each symbol: its extent
// from its start line to the line before the next symbol at the SAME OR
// HIGHER level (EOF for the last). Level is heading depth in md mode and
// uniform elsewhere, so a `##` section's size includes its `###` children —
// without that rule the reply answers "how long is this paragraph" rather
// than "where do I split this file", which is the question it exists for.
// Opt-in: the default envelope stays byte-identical, and the only cost when
// asked for is a per-line offset table.
// ANTS-4396 — `maxHeadingLevel` (md mode, 0 = no filter) drops headings
// deeper than N. Outlining a 532-line append-only log returned ~85 symbols
// dominated by `###` titles that are themselves full sentences, when the
// question — "what is still open?" — needed only the `##` day headings.
//
// `maxSymbols` was not a substitute and made it worse: it truncates from the
// TOP, so on an append-only log it keeps the OLDEST entries and drops the
// newest, which is the opposite of what such a file wants.
// ANTS-6454 — `containRoot`, when set, opens the file through
// PathValidation::openInsideProject: a file that is not inside it reads as
// not found. For a caller that walked the tree earlier and opens the file now.
QJsonObject compute(const QString &absPath,
                    Mode mode,
                    bool includeDocComment,
                    int maxSymbols,
                    bool withSizes = false,
                    int maxHeadingLevel = 0,
                    const QString &containRoot = QString());

}  // namespace FileOutline

#endif
