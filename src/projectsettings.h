// ANTS-2160 — per-project settings file (.ants/project.json) loader.
// Qt6::Core-only and no widgets. It reads the file system, and detect() also
// runs `git check-ignore` (gitIgnoredPaths). Lets a project declare where its
// source / docs / roadmap / changelog / specs live so the MCP read verbs
// stop guessing on a non-src/ layout. See docs/specs/ANTS-2160-per-project-ants-settings-file.md.

#ifndef ANTS_PROJECTSETTINGS_H
#define ANTS_PROJECTSETTINGS_H

#include "roadmapparse.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <optional>

namespace ProjectSettings {

// ANTS-8101 — one `audit_quiet_rules` entry: the checker's name in lower case,
// such as "ruff", and its own name for the rule, such as "UP031".
struct QuietRule {
    QString checker;
    QString rule;
};

// ANTS-1108 — the project's own release script, for the Workflow window: a
// rehearsal that publishes nothing, and the release. "{VERSION}" in either is
// the version the user types.
struct ReleaseCommands {
    QString rehearse;
    QString publish;
};
inline constexpr int kMaxReleaseCommandChars = 1000;

// All keys optional. A nullopt field means "no override" → the consumer
// uses its existing heuristic (so an absent / partial file is zero-change
// for projects that don't ship one).
struct Settings {
    std::optional<QStringList> sourceRoots;   // dirs; codebase_index
    std::optional<QStringList> testRoots;     // dirs; codebase_index
    std::optional<QString>     docsDir;       // dir;  docs_index / project_layout
    std::optional<QString>     roadmap;       // file; roadmap_query / _log / project_layout
    std::optional<QString>     changelog;     // file; changelog_log / project_layout
    std::optional<QString>     specsDir;      // dir;  read through specsDirOf
    // ANTS-3771 — the project's DECLARED id format. The first non-path member
    // here, and the reason this header now includes roadmapparse.h: parsing and
    // validating the declaration in ONE place is what makes idFormatFor() a
    // thin accessor rather than a second reader. nullopt when the key is
    // absent, or when every member of it was dropped by validation.
    std::optional<RoadmapParse::IdFormat> idFormat;
    // ANTS-5667 — the folder the roadmap store and git know this project by,
    // for an outer folder holding its clone one level down. Read through
    // repoRootOf(); the path keys above stay relative to this folder.
    std::optional<QString>     repoRoot;      // dir;  repoRootOf
    // ANTS-4890 — an invariant's *Test:* clause counts as coverage for
    // spec_lint's test_coverage_gap. A bool, not a path; a non-bool is dropped.
    std::optional<bool>        specTestClauseCoverage;  // spec_lint
    // ANTS-5728 — Ants starts this project's Claude Code sessions with
    // --chrome. A bool, not a path; a non-bool is dropped.
    std::optional<bool>        claudeChrome;            // claudeChromeFor
    // ANTS-5705 — globs naming the project's machine-made files. An entry
    // that is not a usable glob is dropped. Read through generatedGlobs().
    std::optional<QStringList> generated;
    // ANTS-7977 — what the project's owner tells every audit tool that reading
    // the files cannot: more third-party or generated paths (relative, a
    // folder ending in '/'), rules not to show, and languages to add to or
    // drop from the detected ones. A malformed entry is dropped.
    QStringList auditSkip;
    QList<QuietRule> auditQuietRules;
    QStringList languagesAdd;
    QStringList languagesRemove;
    // ANTS-1108 — nullopt unless both commands are usable.
    std::optional<ReleaseCommands> release;          // ReleaseBox
};

// ANTS-7977 — the most entries `audit_skip` and `audit_quiet_rules` may hold.
inline constexpr int kMaxAuditEntries = 500;

// Reads + parses <rootCanonical>/.ants/project.json on every call (no
// cache — the file is tiny and read at points that already touch the FS).
// Returns an all-nullopt Settings on an absent / unreadable / malformed /
// non-object file (fail-safe). Per entry: a JSON null, an empty/blank
// string, a wrong-typed value, or a path that fails
// PathValidation::isInsideProject (root-escape OR a canonicalisation miss,
// i.e. does not exist) is DROPPED — not the whole file. An array emptied
// by dropping becomes nullopt. The dir-vs-file type check is left to the
// consumer.
// ANTS-6509 — a cloned repository supplies the file, so one over
// kMaxFileBytes counts as malformed and is never read whole.
inline constexpr qint64 kMaxFileBytes = 64 * 1024;
// ANTS-6797 — the same trust boundary for the repository's .gitattributes:
// one larger than this declares no generated globs.
inline constexpr qint64 kMaxGitattributesBytes = qint64{1024} * 1024;
Settings load(const QString &rootCanonical);

// The folders a walk descends for one roots key: the declared entries that
// exist as directories under `rootCanonical`, else `{fallback}` (key absent,
// or every entry dropped). Shared by codebase_index and find_sources.
QStringList resolveRoots(const QString &rootCanonical,
                         const std::optional<QStringList> &declared,
                         const QString &fallback);

// ANTS-3771 — the SINGLE load of a project's declared id format
// (docs/specs/ANTS-3771-id-format-declaration.md § 2.2, user decision
// 2026-08-21). Every project-scoped roadmap read calls this and passes the
// result down to parseBullets() / bulletsFor(); nothing else reads the key.
//
// It lives here, and not in the read seam, because of the build graph:
// RoadmapSource::bulletsFor() is in ants_roadmapstore_lib, whose link list is
// `Qt6::Core Qt6::Sql ants_roadmapparse_lib` under the comment "the reader, NOT
// ants_core_lib" — and ProjectSettings is in ants_core_lib, which links the
// store PRIVATE. Reading .ants/project.json inside the seam would invert that
// edge. So the declaration travels as a VALUE and the load happens core-side.
//
// Default-constructed (undeclared) for a project with no file, no key, or a
// key whose every member load() dropped — which is the zero-change path INV-1
// asserts. Uncached, like load() itself.
RoadmapParse::IdFormat idFormatFor(const QString &rootCanonical);

// ANTS-5667 — the folder `dirCanonical` stands for in the roadmap store: the
// canonical directory its .ants/project.json `repo_root` names, or
// `dirCanonical` unchanged when the key is absent, dropped, or names something
// that is not a directory. Reads only that folder's file; it never walks, so
// each caller keeps its own rule for reaching the folder it passes.
// docs/specs/ANTS-5667-outer-folder-repo-root.md § 2.2.
QString repoRootOf(const QString &dirCanonical);

// ANTS-5728 — whether a Claude Code session started in `dir` gets --chrome:
// the `claude_chrome` of the nearest .ants/project.json at `dir` or above it.
// The nearest file decides, even when it leaves the key out. False when no
// file is found. A file not owned by `trustedUid` (the running user, in the
// one-argument form) is skipped (ANTS-6629): the walk reaches `/`, and
// another user's file must not decide our launch.
bool claudeChromeFor(const QString &dir, uint trustedUid);
bool claudeChromeFor(const QString &dir);

// ANTS-5705 — the globs naming this project's machine-made files: the
// `generated` key of .ants/project.json, then each .gitattributes pattern set
// `linguist-generated` (or `=true`). Root-relative, in ripgrep's `--glob`
// grammar: a glob with no `/` matches at any depth, one with a `/` is
// anchored at the root. Empty when the project marks nothing. Uncached.
inline constexpr int kMaxGeneratedGlobs = 200;
inline constexpr int kGeneratedGlobMaxChars = 256;
QStringList generatedGlobs(const QString &rootCanonical);

// True when root-relative `relPath` matches one of `globs`, under the grammar
// generatedGlobs() states. A glob naming a directory covers what is below it.
bool isGeneratedPath(const QString &relPath, const QStringList &globs);

// ANTS-2160 — the specs folder every consumer reads, relative to the root: the
// declared `specs_dir` when it names a directory, else `docs/specs`. One rule
// for every verb, so two verbs never read different folders (ANTS-6131).
QString specsDirOf(const QString &rootCanonical);

// ANTS-2161 / ANTS-3393 — true for a top-level directory name the source
// walk should neither descend nor index: any dot-dir (.git/.ants/.venv),
// build*, a *-deps / *-prefix staging dir, and the conventional vendored /
// build-output / Python-virtualenv trees (node_modules, dist, target,
// vendor, venv, env, __pycache__, …). The single source of truth shared by
// op:detect (projectsettings.cpp) and codebase_index's walkSubtree
// (codebaseindex.cpp) so both prune the same set — a committed virtualenv
// no longer drowns a flat-root source_roots=["."] index.
bool isNoiseDir(const QString &name);

// ANTS-4092/4809 — which of `relPaths` git itself ignores, answered by one
// `git check-ignore --stdin` from `rootCanonical`. isNoiseDir knows the
// CONVENTIONAL exclusions; only the repository knows its own, and a walk that
// consults neither disagrees with workspace_search about what the project
// contains. Paths are repository-relative and may be nested.
//
// Fails OPEN, deliberately: a repo-less root, an absent git, an unexpected
// exit or a timeout all yield an empty set, so a caller behaves exactly as it
// did before consulting it. This narrows a walk; it must never block one.
//
// Exported from projectsettings.cpp's anonymous namespace by ANTS-4809, whose
// second caller is the review partition — which had been offering lanes over
// a gitignored data tree, where a lane is a subagent told to go and read it.
QSet<QString> gitIgnoredPaths(const QString &rootCanonical,
                              const QStringList &relPaths);

// ANTS-2161 — layout-suggestion detector. See docs/specs/ANTS-2161-auto-detect-non-standard-layout.md § 2.1.
struct Suggestion {
    bool                       present = false;   // .ants/project.json already on disk
    std::optional<QStringList> sourceRoots;       // suggested dirs, when the layout looks misplaced
    QString                    reason;            // human string incl. counts; ALWAYS non-empty after a walk/short-circuit (ANTS-3369). nullopt sourceRoots — not an empty reason — is the "no suggestion" signal.
    int                        defaultSourceCount = 0;  // admitted files under literal src/+tests/
    int                        totalSourceCount   = 0;  // admitted files repo-wide (bounded)
    // ANTS-4648 — true only once the directory walk has actually run. The
    // present:true short-circuit (INV-2) returns before it, leaving both counts
    // at their initialiser; 0 there is not a measurement of nothing, and a
    // caller reading it "fixes" a declaration that was already correct.
    bool                       countsComputed = false;
    std::optional<QStringList> wouldUseRoots;     // ANTS-3369: roots already in effect — declared source_roots when present:true, else whichever of src/ or tests/ actually hold source on the no-override path. Echoed so a caller can confirm the layout even when nothing is suggested.
    QStringList                excluded;          // ANTS-3369: every isNoiseDir match present on disk and skipped, minus dot-dirs (build* + vendored names listed; .git/.ants not). Names only, no descent.
    // ANTS-3588 (INV-19): conventional auxiliary layout keys that EXIST on disk,
    // so a single op:init writes the whole block. detect() proposes them on
    // every path except an already-configured project, an empty repo, and a
    // miss with no subdir to suggest (ANTS-4093). Each is nullopt when its
    // conventional path is absent — NEVER a present-but-empty value.
    std::optional<QStringList> testRoots;         // subset of {tests, test} present as dirs, tests-then-test
    std::optional<QString>     docsDir;           // "docs" if docs/ is a dir
    std::optional<QString>     specsDir;          // "docs/specs" if that dir exists
    std::optional<QString>     roadmap;           // "ROADMAP.md" if that file exists
    std::optional<QString>     changelog;         // "CHANGELOG.md" if that file exists
};

// Bounded shallow analysis of <rootCanonical>. If .ants/project.json
// already exists → {present:true} with NO directory walk — but loads the
// file to echo its declared source_roots in `wouldUseRoots` + a `reason`
// (ANTS-3369; an unparseable file → wouldUseRoots nullopt, reason still
// non-empty). Else counts source files (CodebaseIndex::isIndexableFile)
// per top-level dir (skipping the isNoiseDir set, capped at
// kDetectFileCeiling) and, when the default src/+tests/ walk would miss
// more than kMissRatio of the repo's source, suggests `sourceRoots` = ALL
// first-party source subdirs (every counted dir except the tests default,
// sorted count desc / name asc) — not a dominant-cover subset, so a
// low-count entry-point dir and a spread layout are both covered
// (ANTS-3369). Where source sits loose at the repo root, suggests the
// whole-root walk ["."] instead (ANTS-3390). `reason`
// is ALWAYS non-empty; `excluded`/`wouldUseRoots` echo what was skipped /
// already in effect.
// ANTS-3353 — the aux paths another engine has already RESOLVED, injected.
//
// `proposeAuxLayout` proposes a CONVENTIONAL path that exists, so a project
// whose roadmap really is `docs/ROADMAP.md` was told nothing: its layout is
// exactly the non-standard case the settings file exists for, and it was the
// one case that never heard about it.
//
// The resolution already exists in ProjectLayoutEngine, and this module does
// NOT call it. That engine reads ProjectSettings, so closing the loop would
// leave two modules with no order between them. Injected instead — the shape
// SpecLint's `requiredSections` and DocSymbols' `excludedNames` use, for the
// same reason: the engine cannot reach the input, so the caller supplies it.
//
// Empty means "not resolved / not asked", never "resolved to nothing", so an
// absent field leaves the conventional probe exactly as it was.
struct ResolvedAux {
    QString specsDir;
    QString roadmap;
    QString changelog;
};

Suggestion detect(const QString &rootCanonical, const ResolvedAux &aux = {});

// ANTS-4815 — partition the recognised keys a project has NOT declared.
//
// `undeclared` is a to-do list: a candidate path is on disk, so op:set will
// accept a declaration for that key. `unavailable` is not a to-do list: no
// candidate exists, and op:set refuses `bad_path` for a path that is not
// there, so such an entry could only ever be cleared by creating a directory
// the project has chosen not to have. Reporting both in one array is what
// makes the array ignorable — and a caller who learns to ignore it also
// ignores it in the cases where it IS actionable.
//
// A key counts as having a candidate when `s` already proposes one — which
// also carries an injected ResolvedAux path that differs from the convention
// — or, failing that, when the CONVENTIONAL path for that key exists. The
// second half matters because detect returns early on a configured project
// (INV-2) and on an empty one, having proposed nothing at all; classifying
// from the suggestion alone would call every key unavailable there.
//
// Limitation, stated rather than hidden: a project keeping (say) its docs
// somewhere unconventional and passing no ResolvedAux is reported
// `unavailable` though the key is declarable by hand. Widening that means
// searching for the layout rather than probing it, which is a different job.
struct UndeclaredSplit {
    QStringList undeclared;    // a path exists; op:set would accept it
    QStringList unavailable;   // nothing to point at; op:set would refuse
};
UndeclaredSplit splitUndeclared(const QString &rootCanonical,
                                const Suggestion &s,
                                const QStringList &recognisedKeys,
                                const QStringList &declaredKeys);

// ANTS-6593 — the layout keys: the path keys with a conventional path, which
// detect can find on disk and init proposes. repo_root is a path key with no
// convention, so it is set-only.
QStringList layoutKeys();

// Merge `changes` into `existing` for an op:"set"/"init" write. `changes`
// carries only the caller-supplied keys; a JSON-null value REMOVES the key.
// Recognised keys are validated at write-time under the canonical root
// (source_roots/test_roots/docs_dir/specs_dir/repo_root must be existing dirs;
// roadmap/changelog existing files) — STRICT, unlike load()'s lenient
// read-time drop. Unrecognised keys already in `existing` are preserved.
// On a validation failure returns nullopt and sets *errCode ("bad_args"
// for a wrong-typed/shape value, "bad_path" for an escaping / non-existent
// / wrong-type path) + *errKey + *errVal. nullptr out-params are tolerated.
std::optional<QJsonObject> applyWrite(const QJsonObject &existing,
                                      const QJsonObject &changes,
                                      const QString &rootCanonical,
                                      QString *errCode, QString *errKey,
                                      QString *errVal);

// ANTS-8106 — put entries into, or take them out of, the list settings:
// source_roots, test_roots, generated, audit_skip, audit_quiet_rules, and
// `languages`' two lists. `changes` holds the entries under their key; any
// other key but `_comment` refuses. An entry already there is left as it is, a
// missing one is not an error, and a list left empty is cleared. Adding to
// undeclared source_roots or test_roots keeps the default folder where the
// project has one. Refuses as
// applyWrite() does.
enum class ListEdit { Add, Remove };
std::optional<QJsonObject> applyListEdit(const QJsonObject &existing, const QJsonObject &changes,
                                         ListEdit how, const QString &rootCanonical,
                                         QString *errCode, QString *errKey, QString *errVal);

}  // namespace ProjectSettings

#endif  // ANTS_PROJECTSETTINGS_H
