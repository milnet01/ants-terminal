// ANTS-1303 — find_definition / find_caller regex scanner.
//
// Bounded recursive regex scan over a project's source tree, answering
// the two most-frequent code-navigation questions — "where is `Foo`
// defined?" and "what calls `Foo`?" — without a clangd / tree-sitter /
// build-system dependency. Reads C++, Python, Lua, shell, the brace family
// (Lang::Generic), CMake, NASM, YAML and GLSL.
//
// Sibling to fileoutline.{h,cpp} (single-file outline); this one walks
// the tree. Qt6::Core only, no GUI deps — lives in ants_core_lib so it
// reaches the MCP/IPC dispatch path. The MCP/IPC caller resolves +
// anchors the project root; the lib never escapes that subtree (it
// does not follow symlinks).
//
// See docs/specs/ANTS-1303-find-definition-find-caller-mcp.md.

#ifndef ANTS_SYMBOLQUERY_H
#define ANTS_SYMBOLQUERY_H

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace SymbolQuery {

// ANTS-2150 — `Generic` is the shared brace-family family (Rust, Go, JS/TS,
// Java, C#, Kotlin, Swift, Scala, PHP); its anchors mirror FileOutline's
// generic outline regexes so find_definition / find_caller cover the same
// files codebase_index / file_outline now do.
// ANTS-3558 — `Glsl` covers shader sources (.glsl/.comp/.frag/.vert/…) so
// find_definition is not silently blind to every symbol in a Vulkan/GLSL
// project (DOOM_Ants feedback 2026-07-17). Its def anchor stops at `(`, so
// it matches both same-line and Allman (next-line `{`) function bodies —
// the Generic brace-family anchor requires the `{` on the def line and
// would miss the common next-line-brace GLSL style.
// ANTS-5544 — `Cmake` covers CMakeLists.txt and *.cmake, so an option or
// variable a document names resolves to its option()/set() line, and a name
// the build only uses comes back as a use.
// ANTS-6803 — `Asm` (NASM) and `Yaml` cover the files file_outline reads
// since ANTS-6801: a label, `%macro` or `equ` name, and a top-level key.
enum class Lang { Auto, Cpp, Py, Lua, Sh, Generic, Cmake, Asm, Yaml, Glsl };   // Glsl stays last
constexpr int kLangCount = static_cast<int>(Lang::Glsl) + 1;

// A family's name (symbolquery.cpp's langStr) → that family; "", "auto" and
// anything else → Auto (permissive — the caller's lang hint never hard-fails
// the scan).
Lang parseLang(const QString &s);

// ANTS-5669 — the absolute paths of <root>/build/_deps/<name>-src, where CMake
// FetchContent unpacks each dependency's source. Every walk skips build/, so a
// caller resolving a dependency's names walks these roots itself. Symlinks are
// not followed (walkrules.h). Empty when there are none.
QStringList dependencyRoots(const QString &rootCanonical);

// Identifier guard: ^[A-Za-z_][A-Za-z0-9_]{0,127}$ (ASCII only).
// Rejects empty, leading digit, regex metachars, and >128 chars. The
// symbol is the only caller-supplied text spliced into a regex, so
// this is the security boundary (QRegularExpression::escape is applied
// on top as defence in depth).
bool isValidSymbol(const QString &symbol);

// ANTS-6834 — true for a file the walks read: CMakeLists.txt, or an extension
// naming a language family, under no folder walkrules::skippedDirName names.
// `fileName` is a name or a root-relative path; nothing is opened.
bool isWalkedFile(const QString &fileName);

struct DefMatch {
    QString file;       // project-relative (root prefix stripped)
    int     line = 0;
    QString signature;  // trimmed matched line
    QString lang;       // "cpp" / "py" / "lua" / "sh" / "glsl" / "generic" / "cmake" / "asm" / "yaml"
    QString kind;       // "definition" | "declaration" | "namespace" | "local"
};

struct CallMatch {
    QString file;       // project-relative
    int     line = 0;
    QString context;    // trimmed matched line
    QString lang;
};

struct Options {
    // 0 is the sentinel "use the tool-specific default" (NOT "cap at
    // zero / return nothing"): maxResults → 50 (def) / 200 (call),
    // maxFiles → 5000.
    int  maxResults = 0;
    int  maxFiles   = 0;
    Lang lang       = Lang::Auto;
    // ANTS-3805 — restrict the walk to this project-relative subdirectory
    // (find_caller; find_definition since ANTS-5712; not the findDefinitions
    // batch). Empty = the whole project. Reported by Vestige:
    // find_caller {symbol:"update"} returned 360 truncated callers across four
    // unrelated subsystems with no way to narrow, so the verb silently failed
    // at its headline question for exactly the method names most likely to
    // change — update/render/init/reset dominate a real class API. Scoping the
    // WALK rather than post-filtering keeps callers_count and truncated honest.
    QString lane;
    // ANTS-5357 — findDefinitions only: also record each needle's first use
    // in code (comments and string literals excluded) in DefResult::firstUse.
    bool recordFirstUse = false;
};

struct DefResult {
    bool ok = true;
    QString error;
    QString code;
    QVector<DefMatch> definitions;
    int  definitionsTotal = 0;   // pre-cap count of all matches
    int  filesScanned     = 0;
    bool truncated  = false;     // cap dropped entries
    bool walkCapped = false;     // maxFiles cap hit
    // ANTS-5478 — on a capped walk, the top-level directory it stopped inside
    // ("" when it stopped among the root's own files) and the top-level
    // directories after it, in walk order, that it never entered.
    QString     walkStoppedIn;
    QStringList walkUnreached;
    // ANTS-1950 — when no definition matched but the query equals a source
    // file's base name, the project-relative path of that file ("" = none).
    // Lets the handler answer "no symbol X; did you mean the file X.cpp?".
    QString fileStemHint;
    // ANTS-5357 — with Options::recordFirstUse, the first line in walk order
    // where code uses the name as a whole token on a line that defines nothing.
    // A name the project uses but defines elsewhere — a library's, the build
    // file's — has this and no definitions.
    std::optional<CallMatch> firstUse;
};

struct CallResult {
    bool ok = true;
    QString error;
    QString code;
    QVector<CallMatch> callers;
    std::optional<DefMatch> definition;  // best def, for the "where + who" case
    int  callersTotal = 0;
    int  filesScanned = 0;
    bool truncated  = false;
    bool walkCapped = false;
    QString     walkStoppedIn;   // as in DefResult
    QStringList walkUnreached;
};

// Both take an already-canonical project root; both refuse with
// code "bad_args" on an invalid symbol (defensive — the MCP/IPC
// handler validates first). Empty/non-dir root yields an empty
// ok:true result (the handler is expected to gate "no_project").
DefResult  findDefinition(const QString &rootCanonical,
                          const QString &symbol,
                          const Options &opts);
// ANTS-3680 — resolve N symbols in ONE tree walk, keyed by needle. Equivalent
// to calling findDefinition per symbol, and the entry point for any sweep that
// resolves a document's worth of names: per-needle re-walking made the cost
// linear in needles when the walk is the same walk every time. A duplicate
// needle is answered once; an invalid one gets its own `bad_args` result
// without failing the batch. `maxResults` caps each needle; `maxFiles` the walk.
QHash<QString, DefResult>
           findDefinitions(const QString &rootCanonical,
                           const QStringList &symbols,
                           const Options &opts);
CallResult findCaller(const QString &rootCanonical,
                      const QString &symbol,
                      const Options &opts);

}  // namespace SymbolQuery

#endif  // ANTS_SYMBOLQUERY_H
