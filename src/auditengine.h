#pragma once

// AuditEngine — Qt6::Core-only data types + pure-function helpers
// extracted from auditdialog.cpp per ANTS-1119. The audit dialog is
// a thin presentation layer over this module; non-GUI consumers
// (CI runners, future ants-helper audit-run, MCP server) link
// auditengine.cpp directly without dragging Qt6::Widgets in.
//
// All types and functions in this header are usable with Qt6::Core
// only; no QWidget, QPainter, QDialog references.

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace ants::auditfp { class Ledger; }

class ToggleSwitch;  // Forward decl only — declared here for the
                     // AuditCheck.toggle pointer field. The widget
                     // type itself is GUI-side; engine consumers
                     // never dereference it.

// SonarQube-style taxonomy (informational tag for the UI + summary). A single
// check is exactly one of these — the category string (General, Security,
// C/C++, …) is orthogonal and groups checks for display.
enum class CheckType {
    Info,          // Informational counter (line count, large files, …)
    CodeSmell,     // Maintainability concern; not a bug per se
    Bug,           // Code that is demonstrably wrong or likely wrong
    Hotspot,       // Security-sensitive; needs human judgement
    Vulnerability, // Exploitable flaw
};

// SARIF-compatible severity; matches SonarQube's ordering.
enum class Severity {
    Info     = 0,  // FYI, no expected impact
    Minor    = 1,  // Low impact
    Major    = 2,  // Medium impact
    Critical = 3,  // High impact or a security flaw
    Blocker  = 4,  // Severe unintended consequences — fix immediately
};

// Declarative, line-level output filtering. Applied in C++ AFTER the shell
// command returns so filter logic stays in the source instead of buried in
// six-grep pipelines. Keeps individual checks readable and testable.
struct OutputFilter {
    QStringList dropIfContains;
    QString dropIfMatches;
    QStringList keepOnlyIfContains;
    int maxLines = 100;
    QStringList dropIfContextContains{};
    int contextWindow = 5;
    // Tested against the path of a `path:LINE:` line only, never its text,
    // and only where a word of the path starts.
    QStringList dropIfPathContains{};
};

struct AuditCheck {
    QString id;
    QString name;
    QString description;
    QString category;
    QString command;
    CheckType type = CheckType::CodeSmell;
    Severity severity = Severity::Minor;
    OutputFilter filter;
    bool autoSelect = false;
    bool available = true;
    ToggleSwitch *toggle = nullptr;  // GUI-side; engine never derefs
    std::function<QString(const QString & /*projectPath*/)> inProcessRunner{};
    // A slow tool sets more on the line after its registration; at the
    // default it times out into a tool-health warning instead of findings.
    int timeoutMs = 30000;
    // Drop findings on a line holding no code outside comments and strings
    // (AuditDialog::dropFindingsInCommentsOrStrings). Set where the check
    // registers; addGrepCheck sets it. AST-aware tools leave it false.
    bool codeLinesOnly = false;
    // ANTS-7162 — a grep check's pattern, as addGrepCheck hands it to grep -E
    // (case-insensitive under -i). Empty when the check is not a grep check.
    QRegularExpression grepRegex{};
    // ANTS-7162 — set on a grep check whose pattern is a code construct (a
    // call, an allocation): a finding is kept only where grepRegex matches
    // outside the line's comments and strings (AuditHygiene::matchIsInCode).
    // Off for a check whose target is itself a literal, such as a secret.
    bool matchInCodeOnly = false;
    // ANTS-7313 — a grep, find or in-process check: light on cores, so the
    // dialog runs it beside other light checks. Any other check runs alone.
    bool light = false;
};

struct Finding {
    QString checkId;
    QString checkName;
    QString category;
    CheckType type = CheckType::Info;
    Severity severity = Severity::Info;
    QString source;
    QString file;
    int     line = -1;
    // ANTS-7976 — auditfp::Ledger::contextAt() of file and line, as the scan
    // read them. The Audit dialog sets it once the finding is parsed.
    QString context;
    QString message;
    QString dedupKey;
    // Cross-tool corroboration flag: AuditDialog::enrichFindings sets it
    // when two sources report the same file and line. Drives the ★ tag in
    // the summary table, the +20 in `computeConfidence`, and the SARIF
    // property emit.
    bool    highConfidence = false;
    bool    suppressed = false;
    int     confidence = -1;
    QString snippet;
    int     snippetStart = 0;
    QString blameAuthor;
    QString blameDate;
    QString blameSha;
    QString aiVerdict;
    int     aiConfidence = -1;
    QString aiReasoning;
};

struct CheckResult {
    QString checkId;
    QString checkName;
    QString category;
    CheckType type = CheckType::Info;
    Severity severity = Severity::Info;
    QString source;
    QList<Finding> findings;
    int omittedCount = 0;
    QString output;
    int findingCount = 0;
    bool warning = false;
    // ANTS-7978 — set when the check stopped before its end: why, and how far
    // it got. `findings` then holds what it found by then.
    QString incomplete{};
    // ANTS-1343 — set by a consolidator that authors findingCount
    // out of band (e.g. consolidateMypyStubHints, which collapses N→1
    // and wants findingCount to reflect the pre-collapse N). The
    // dispatcher in auditdialog.cpp gates the post-cap arithmetic
    // overwrite on this flag.
    bool findingCountAuthored = false;
};

namespace AuditEngine {

// FilterResult mirrors the AuditDialog::FilterResult shape (was a
// nested struct before extraction). Returned by applyFilter.
struct FilterResult {
    QString body;
    int count = 0;
};

// Apply a check's OutputFilter to its raw output. Not pure: the
// context-window filter reads the project files named by
// `./relative.cpp:LINE:` references, under `projectPath`. The
// audit_rule_fixtures suite exercises this path end-to-end.
FilterResult applyFilter(const QString &raw,
                         const OutputFilter &f,
                         const QString &projectPath);

// Parse a filtered check output. invalidReport flags malformed non-empty structured output.
QList<Finding> parseFindings(const QString &body, const AuditCheck &check,
                             bool *invalidReport = nullptr);

// A tool's `file:line[:col]: message` line, split. parseFindings and the
// headless runner both read tool lines with it, so a false positive learned
// in one fingerprints the same in the other (ANTS-6586). The line is trimmed
// first; the path may contain spaces.
struct LocatedLine {
    QString file;
    int     line = 0;
    QString message;
};
std::optional<LocatedLine> parseLocatedLine(const QString &line);

// ANTS-2118 — single source of truth for folding a tool's stdout + stderr
// into the one `raw` string that applyFilter/parseFindings consume. stdout
// is the findings stream; stderr is used alone when stdout is blank (cppcheck
// / clazy / clang-tidy emit findings on stderr) and APPENDED when stdout also
// has content (a tool that splits findings across both channels, e.g.
// clang-tidy under a wrapper). The GUI dialog (auditdialog.cpp) and the
// headless runner (auditrunner.cpp) used to disagree here — the runner dropped
// stderr whenever stdout was non-blank — so a both-channels tool produced a
// different finding set in CI than in the dialog. That is exactly the
// ANTS-1123 silent-divergence class the engine extraction (ANTS-1119) was
// meant to close, migrated up into the un-extracted merge step. Both callers
// now route through this helper for byte-identical input.
QString mergeToolChannels(const QString &stdoutStr, const QString &stderrStr);

// Cap a check's findings at `cap`.
void capFindings(CheckResult &r, int cap);

// `sourceForCheck` — map a check-id to the canonical "source" tool
// label that gets written to `Finding::source` (and onto SARIF
// `result.runIndex`). One implementation, two callers (engine for
// the parseFindings path, dialog for the per-CheckResult `r.source`
// stamp at populateChecks time). Unifying via the header closes the
// silent-divergence vector ANTS-1123 indie-review C-cluster flagged.
QString sourceForCheck(const QString &checkId);

// The canonical absolute path of `maybeRelative` (absolute, or relative
// to `projectPath`), or empty when it does not exist or resolves outside
// the project. Symlinks and `..` are resolved before the check. The one
// resolver for the engine and AuditDialog::resolveProjectPath.
QString resolveProjectPath(const QString &maybeRelative,
                           const QString &projectPath);
// ANTS-7312 — resolveProjectPath for a caller holding the project root's
// canonical path already, so the root is not resolved again per call.
QString resolveUnderCanonicalRoot(const QString &maybeRelative,
                                  const QString &canonProject);

// Compute a stable 24-hex-char (96-bit) dedup key for a finding.
// Promoted to the public header so a future synthetic-finding site
// (e.g. consolidateMypyStubHints) doesn't have to re-implement it.
QString computeDedup(const QString &file, int line,
                     const QString &checkId, const QString &title);

// ANTS-1262 — confidence score (0-100) for a finding. Pure data-transform
// (reads only Finding fields), moved out of AuditDialog so non-GUI consumers
// (ants-helper, the MCP last_audit_summary verb, headless CI runners) compute
// it without linking Qt6::Widgets or re-implementing the formula (drift risk).
// AuditDialog::computeConfidence forwards here. Weighting: floor +10,
// severity×15, +20 cross-tool corroboration, +10 external AST/semantic tool,
// −20 test path, −5 short grep finding; AI triage caps FALSE_POSITIVE ≤30 /
// TRUE_POSITIVE ≥80; clamped to [0, 100].
int computeConfidence(const Finding &f);

// ANTS-1708 — mark findings a dismissal in the learned-FP ledger hides
// (ants::auditfp::Ledger::hides) as `suppressed = true`, recording `aiReasoning` as a "learned FP" note when it
// is otherwise empty. Mirrors the .audit_suppress mark semantics (surfaces in
// SARIF suppressions[] rather than dropping). Returns the count newly marked.
// Shared by the GUI dialog and the headless audit_run path (ANTS-1706).
int applyLearnedFpSuppressions(QList<Finding> &findings,
                               const ants::auditfp::Ledger &learnedFps);

// ANTS-3506 — pure inline-suppress-token predicate (moved here from
// AuditDialog, where it was trapped in the QDialog TU). Does
// `commentText` (an already-stripped "// ..." comment body) contain a
// suppression token matching `ruleId`? true if: a bare suppress (no rule
// list) / the rule list contains ruleId / a glob 'rule-*' matches ruleId.
// Recognises the ants-audit / `audit: drop` / NOLINT / cppcheck-suppress /
// noqa / nosec / nosemgrep / gitleaks-allow / eslint-disable / pylint
// families. Stateless (QString + QRegularExpression only, no `this`/GUI) —
// shared by AuditDialog::inlineSuppressed and callable directly from
// engine-only tests (test_audit).
bool commentSuppresses(const QString &commentText, const QString &ruleId);

// ANTS-6400 — the line-above step of AuditDialog::inlineSuppressed. Does
// line N-1 (`rawLine` as written, `commentText` its comment body) suppress
// `ruleId` on line N? A next-line marker counts wherever its comment sits.
// A `cppcheck-suppress` or `nosemgrep` marker counts only on a line that
// holds nothing but the comment: both tools apply a trailing marker to its
// own line, not the next.
bool lineAboveSuppresses(const QString &rawLine, const QString &commentText,
                         const QString &ruleId);

// ANTS-1343 — mypy "Library stubs not installed" consolidator. When
// `r.checkId == "mypy"` and ≥ 2 distinct missing stub packages are
// present, collapse the per-package findings into a single synthetic
// Info hint ("N missing stub package(s): pip install …") and stamp
// the pre-collapse count onto `r.findingCount` with
// `findingCountAuthored=true`. No-op for non-mypy checks or single-
// package mypy runs. Pure function — no `this` state required, no GUI
// dependencies. Test access without instantiating AuditDialog.
void consolidateMypyStubHints(CheckResult &r);

// Catastrophic-regex shape detector. Rejects patterns whose AST
// shape is known to backtrack pathologically — quantifier inside a
// quantified group `(.+)+`, alternation under a quantifier
// `(a|b)+`, etc. The detector is conservative; it errs on the side
// of rejecting safe-but-suspicious patterns rather than admitting
// adversarial ones. Used as the first line of defense before
// `hardenUserRegex`'s PCRE2 step-limit.
bool isCatastrophicRegex(const QString &pattern);

// Wrap a user-supplied regex with PCRE2's inline `(*LIMIT_MATCH=N)`
// option so a pattern that slips past `isCatastrophicRegex` still
// has a bounded match-step budget. Empty input → empty output;
// patterns already starting with `(*LIMIT_` → returned unchanged
// (avoids double-prefix); else prepends the canonical
// `(*LIMIT_MATCH=100000)` limit. Single source of truth — both the
// engine's `applyFilter` path and the dialog's `audit_rules.json`
// ingest go through this function.
QString hardenUserRegex(const QString &pattern);

// ANTS-3615 — project-local cross-detector allowlist
// (`<root>/.audit_allowlist.json`). Lives here rather than on AuditDialog
// so the headless `audit_run` path gets the SAME filter as the GUI: the
// loader + matcher were GUI-only, which is why a `.audit_allowlist.json`
// entry silently did nothing under MCP/CI. AuditDialog now delegates here,
// so there is one implementation and one place for the regex hardening.
//
// Schema (unchanged):
//   { "version": 1,
//     "allowlist": [ { "rule": "id", "path_glob": "glob",
//                      "line_regex": "regex", "reason": "…" } ] }
// All fields required except `reason` (informational). An entry whose
// `line_regex` trips `isCatastrophicRegex`, or fails to compile after
// `hardenUserRegex`, is dropped with a qWarning — one bad entry never
// voids the rest of the file.
struct AllowlistEntry {
    QString            rule;       // audit check id, matched exact-equality
    QRegularExpression pathRegex;  // compiled from path_glob
    QRegularExpression lineRegex;  // compiled from line_regex (hardened)
    QString            reason;     // informational only
};

// Read + compile the allowlist. `allowlistPath` is the file to read;
// callers that want the project default pass
// `<projectPath>/.audit_allowlist.json`. A missing or malformed file
// yields an empty list (never an error) — an allowlist is an optional
// noise filter, not a contract.
QList<AllowlistEntry> loadAllowlist(const QString &allowlistPath);

// ANTS-6363 — adds one entry to the file, for the Audit dialog and
// audit_dismiss. Every other field and entry of the file is kept.
enum class AllowlistAdd {
    Added,        // written; on a dry run, would be
    AlreadyThere, // an entry with the same rule, glob and regex exists
    BadPattern,   // loadAllowlist would drop this line_regex
    Unreadable,   // too large, not the JSON object loadAllowlist reads, or a
                  // link that leaves the file's own folder
    WriteFailed,  // includes another writer holding the file's lock
};
AllowlistAdd addAllowlistEntry(const QString &allowlistPath, const QString &rule,
                               const QString &pathGlob, const QString &lineRegex,
                               const QString &reason, bool dryRun = false);

// ANTS-5083 — a project controls its audit state files (audit_rules.json,
// .audit_suppress, .audit_allowlist.json, the .audit_cache ones), and each is
// read whole. False for one that cannot be opened, is no regular file or is past
// a generous size cap; callers treat it as absent.
bool readAuditStateFile(const QString &path, QByteArray *out);

// True when `checkId`/`file`/`message` match any entry. Empty list → false.
// `file` is matched as the tool spelled it (the GUI's path-rule
// normalisation is a separate, path_rules-only concern).
bool allowlisted(const QList<AllowlistEntry> &allowlist,
                 const QString &checkId,
                 const QString &file,
                 const QString &message);

// Minimal glob→regex used by the allowlist and the dialog's path rules:
// `**` → `.*`, `*` → `[^/]*`, `?` → `[^/]`, everything else escaped;
// anchored `^…$`. Moved off AuditDialog by ANTS-3615 (the dialog method
// now delegates) so the engine-side allowlist compiles globs identically.
QRegularExpression globToRegex(const QString &glob);

// ANTS-1709 — single source of truth for the directory names every
// audit scanner must skip (VCS, dependency vendoring, language caches,
// our own artifact dirs). `build` is deliberately NOT in this list: it
// expands to a glob family (build, build-asan, build-fast,
// build-workstation, …) and each scanner accepts globs differently, so
// the per-tool formatters below prepend the build family in the right
// syntax. Centralised here so the historical copies (find -not -path,
// grep --exclude-dir, trivy --skip-dirs, cppcheck -i, FeatureCoverage's
// walk) can no longer drift — the drift that let trivy keep scanning
// build-fast / build-workstation after ANTS-1707 fixed the same class
// for cppcheck. The headless audit_run starts from excludedDirGlobs()
// (ANTS-6199).
const QStringList &excludedDirNames();

// excludedDirNames() with the build family first, as shell-style globs
// (`build`, `build-*`), for a consumer whose syntax takes globs.
const QStringList &excludedDirGlobs();

// find(1): a run of `-not -path` clauses. The build glob family comes
// first, anchored top-level (`./build/*`); every excludedDirNames() entry
// matches at any depth (`*/<dir>/*`), as grep's --exclude-dir does.
// Leading space; append after the find predicate.
QString findExcludeExpr();

// grep(1): a run of `--exclude-dir=<dir>` flags, build glob first.
// Leading space. `--exclude-dir` is position-safe (unlike file
// `--exclude`, which silently disables a later `--include`).
QString grepExcludeExpr();

// ANTS-7200 — one formatter per tool for "skip these folders", as argv. The
// audit dialog feeds it excludedDirGlobs() (shell-joined below); audit_run
// feeds it a wider set (AuditRunner's toolExclusionArgs). The two sets differ
// on purpose; the syntax is this one.
//
// semgrep `--exclude <dir>`, once per entry; semgrep matches each against
// every path component.
QStringList semgrepExcludeArgs(const QStringList &dirs);

// bandit `-x` with one comma-joined list. bandit -x drops a file when an
// entry is a SUBSTRING of its path, so a bare `env` would drop
// src/environment.py (ANTS-6899). A name becomes `*/<d>/*` (under the
// folder) and `*/<d>` (the entry itself): bandit fnmatches each against a
// `./`-prefixed path, where `*` crosses `/`, so both match at a path-segment
// boundary at any depth. An entry holding a `/` is a caller's path and goes
// as given: bandit turns an existing dir into `<d>/*`, and a glob would miss
// `src/<x>` when bandit scans `src` (its paths then carry no leading segment).
QStringList banditExcludeArgs(const QStringList &dirs);

// The audit dialog's semgrep, bandit, trufflehog and checkov skip lists
// (ANTS-7176): the formatters above over excludedDirGlobs(), as a shell
// fragment with a leading space and each value single-quoted, so the shell
// expands no glob.
QString semgrepExcludeExpr();
QString banditExcludeArg();

// One regular expression per excludedDirGlobs() entry, matching the folder
// as a whole path component (`(^|/)\.git(/|$)`; `build-*` as
// `build-[^/]*`). For trufflehog --exclude-paths and checkov --skip-path,
// which search each path with a regex, so a bare `dist` would also skip
// `distance.py`. None holds a single quote.
const QStringList &excludedDirRegexes();

// ESLint `--ignore-pattern '**/<dir>/'` per folder, matched at any depth.
QStringList eslintExcludeArgs(const QStringList &dirs);

// Native exclusions for vulture, typos and deptry, and their shell spelling.
QStringList checkerExclusions(const QString &tool, const QStringList &dirs, const QString &root = {});
QString checkerExcludeExpr(const QString &tool, const QString &root = {});

// The exit accepted with findings, or zero when only success is valid.
int findingsExitCode(const QString &tool);

// Scrub decoded fields before they reach the dialog or MCP reply.
QString checkerText(QString text);

// Convert structured reports before filtering. unchecked collects skipped pip-audit packages.
bool hasCheckerReport(const QString &tool);
QJsonDocument checkerReport(const QString &tool, const QString &raw,
                            QJsonArray *unchecked = nullptr);

// ANTS-7975 — the same folders for ESLint (eslintExcludeArgs) and ast-grep (`--globs '!**/<dir>/**'`), one flag per entry, leading space.
QString eslintIgnoreExpr();
QString astGrepGlobsExpr();

// One expression, for grep -E and QRegularExpression alike, matching a path
// that is third-party or generated: inside an excludedDirGlobs(),
// `CMakeFiles` or `generated` folder at any depth, or a file Qt's tools
// wrote (`moc_*.cpp`, `ui_*.h`, `qrc_*.cpp`). For a list of paths, and for
// the findings of a tool that takes no skip list. Holds no quote.
const QString &skippedPathEre();
// ANTS-7977 — the same, with a project's own `audit_skip` paths added
// (ProjectSettings::Settings::auditSkip, whose entries hold no quote).
QString skippedPathEre(const QStringList &projectPaths);
// The project's paths alone; `projectPaths` is not empty.
QString projectSkipEre(const QStringList &projectPaths);

// trivy `--skip-dirs`: comma-joined dir list, build glob first. trivy's
// skip-dirs honours shell-style globs, so `build-*` covers every preset.
QString trivySkipDirsCsv();

// trivy's JSON `Results[]` entries are per-target containers holding
// `Vulnerabilities[]`, `Secrets[]` and `Misconfigurations[]`. Flattens each
// finding into one entry the generic JSON parser reads — `File` (the
// target), `check_id`, `Description`, `severity`, `line_number` when known.
// A container with none of the three arrays passes through unchanged, so a
// clean scan's empty target is still dropped as a non-finding (ANTS-3590).
QJsonArray flattenTrivyResults(const QJsonArray &results);

// ANTS-7860 — ESLint's `--format json` holds one entry per file, with its
// `messages[]` nested. Flattens each message into the same shape, plus
// `fatal` for a file ESLint could not parse, or `ignored` for a "File
// ignored" message: a named file ESLint did not lint.
QJsonArray flattenEslintResults(const QJsonArray &results);

// cppcheck `-i`: cppcheck can't glob a -i prefix, so emit a shell
// snippet that expands `build*` at run time and prints one `-i <dir>`
// per existing match. Leading space; embed inside the cppcheck command.
QString cppcheckIgnoreShellExpr();

// ANTS-6894 — impure: the folders git ignores under `root`, each
// root-relative with a trailing '/' (`git ls-files --others --ignored
// --exclude-standard --directory`). Empty for a non-git project or when git
// fails, so excludedDirNames() alone filters there.
QStringList gitIgnoredDirs(const QString &root);

// True when root-relative `relPath` (a leading "./" allowed) lies inside
// one of `dirs`, as gitIgnoredDirs() returns them.
bool inIgnoredDir(const QString &relPath, const QStringList &dirs);

// ANTS-2182 — locate the project's compile_commands.json by probing the
// canonical build-dir variants (build, build-fast, build-asan,
// build-workstation, build-release, build-debug, build-test, in that
// order). Returns the absolute path to the first one found, else an empty
// string. The MCP audit_run path (auditrunner.cpp::toolArgv) feeds it to
// cppcheck (`--project`) / clazy / clang-tidy (`-p`) so they resolve Qt
// system headers + per-TU compile flags from the build DB instead of
// flooding `missingIncludeSystem` noise or returning 0 findings when the
// DB lives in a non-`build/` tree.
QString resolveCompileCommands(const QString &projectRoot);

// ANTS-3367 — sibling of resolveCompileCommands that returns the build
// dir NAME relative to projectRoot (e.g. "build-fast"), not the full
// compile_commands.json path. The in-app AuditDialog feeds this name into
// its clang-tidy / clazy `-p <dir>` shell strings. Both share one
// candidate list + probe (resolveCompileCommands composes its path on top
// of this), so a new build-preset name is added in exactly one place.
QString resolveBuildDir(const QString &projectRoot);

// ANTS-4094 — does this project use Qt? Decides whether cppcheck may be
// given `--library=qt`, which teaches it that `emit` / `signals` / `slots`
// are Qt keywords. That is required on a Qt codebase and actively harmful
// off one: a non-Qt project with an ordinary identifier named `emit` fails
// to parse the whole translation unit, losing all coverage for it.
// Two signals, cheapest first: a Qt marker in CMakeLists.txt, else Q_OBJECT
// in an early header under src/ (or the project root on a flat layout).
bool projectUsesQt(const QString &projectRoot);

// ANTS-1254 — wire-shape view of a single SARIF finding for the
// last_audit_summary MCP tool. Distinct from `Finding` (the audit
// dialog's in-memory parse target) because the wire needs the
// SARIF `level` string AND the resolved 5-level severity string,
// neither of which `Finding` carries (it has only the `Severity`
// enum).
struct AuditSummaryFinding {
    QString level;            // "error" / "warning" / "note"
    QString severity;         // BLOCKER/CRITICAL/MAJOR/MINOR/INFO
    QString ruleId;
    QString file;             // SARIF artifactLocation.uri (as-is; INV-7)
    int     line           = 0;
    QString message;
    int     confidence     = -1;
    bool    highConfidence = false;
};

struct AuditSummary {
    // The file the summary was read from: SARIF, cppcheck XML, clang-tidy
    // text or semgrep JSON (see sourceFormat). Wire key: `sarif_path`.
    QString sourcePath;
    QString htmlPath;         // "" if no sibling within ±60 s
    QString runAtIso;         // empty if SARIF lacks invocations
    int     countError      = 0;
    int     countWarning    = 0;
    int     countNote       = 0;
    int     countSuppressed = 0;
    QList<AuditSummaryFinding> topFindings;
    // ANTS-1459 — echoes the source format the summary was parsed
    // from. "sarif" for the SARIF path, "cppcheck-xml" for the
    // native cppcheck XML fallback. Empty when set by an older
    // call site (defaults to "sarif" in the envelope when blank).
    QString sourceFormat;
    // ANTS-1539 — capture-time git provenance, scraped from SARIF
    // run.versionControlProvenance (§ 3.14.18). Empty when the SARIF
    // omits the block or the source format doesn't carry it (every
    // non-SARIF format today — they have no equivalent surface). The
    // envelope-builder omits the fields when empty so callers can
    // distinguish "unknown" from "main" / "abc123".
    QString branch;        // versionControlDetails.branch
    QString commit;        // versionControlDetails.revisionId
    QString repositoryUri; // versionControlDetails.repositoryUri
    // ANTS-1576 — provenance origin tag. Set by cmdLastAuditSummary
    // after parser-side scrape: "file_provenance" when branch/commit
    // arrived from the source file's metadata, "read_time" when the
    // handler back-filled from a live `git rev-parse` against the
    // project root, "" when no provenance is available.
    QString branchSource;
};

// ANTS-1254 — read SARIF at `sarifPath`, return compact summary.
// Caller decides path discovery + caching. No Qt6::Widgets. Besides the
// read, it probes for the run's HTML report: the `.html` sibling, else
// a listing of the SARIF's folder.
//   `topN`       — server-clamped by caller (this fn trusts the input).
//   `levelFloor` ∈ {"error","warning","note"} (caller-validated).
// Returns nullopt on read or parse failure (caller distinguishes by
// checking QFile::exists() before calling). When `emptyRuns` is given, it
// is set true only for a well-formed report whose `runs` is `[]` (INV-10:
// nothing was audited), so the caller can tell that from a malformed one.
std::optional<AuditSummary> summariseSarif(
    const QString &sarifPath,
    int topN,
    const QString &levelFloor,
    bool *emptyRuns = nullptr);

// ANTS-1459 — parse cppcheck's native XML output (--xml --xml-version=2)
// and return the same AuditSummary shape so last_audit_summary callers
// don't have to branch on source format. Discovered separately from
// SARIF; the result's `sourcePath` holds the XML path.
// Severity mapping:
//   cppcheck "error"        → level="error"   severity="MAJOR"
//   cppcheck "warning"      → level="warning" severity="MAJOR"
//   "style"/"performance"/
//   "portability"           → level="note"    severity="MINOR"
//   "information"           → level="note"    severity="INFO"
// Returns nullopt on read or malformed XML (caller distinguishes by
// checking QFile::exists() before calling).
std::optional<AuditSummary> summariseCppcheckXml(
    const QString &xmlPath,
    int topN,
    const QString &levelFloor);

// ANTS-1494 — parse clang-tidy's native text output (one finding per
// line, `file.cpp:LINE:COL: warning|error|note: message [check-name]`).
// Map clang-tidy severities to SARIF levels 1:1 (warning→warning,
// error→error, note→note). topN + levelFloor mirror summariseSarif.
// Returns nullopt on read failure or zero parseable findings.
std::optional<AuditSummary> summariseClangTidyText(
    const QString &textPath,
    int topN,
    const QString &levelFloor);

// ANTS-1494 — parse semgrep's native JSON output (`semgrep --json`).
// Each finding sits under `results[]` with `path`, `start.line`,
// `check_id`, and `extra.severity` ∈ {ERROR, WARNING, INFO}. Mapped to
// SARIF levels error|warning|note. Returns nullopt on read failure or
// malformed JSON.
// ANTS-2123 — a `# nosemgrep`-ignored finding (extra.is_ignored=true) is
// tallied into countSuppressed in parallel (not excluded), matching the SARIF
// suppressions[] path (ANTS-1254 INV-3).
std::optional<AuditSummary> summariseSemgrepJson(
    const QString &jsonPath,
    int topN,
    const QString &levelFloor);

// ANTS-1576 — capture best-effort VCS state for the project at
// `rootCanonical` (canonical, symlink-resolved). Returns a SARIF
// versionControlProvenance array (§ 3.14.18) suitable for
// `run["versionControlProvenance"] = ...`. Empty array when
// `git rev-parse HEAD` returns empty (non-git tree, missing binary,
// canonical path empty) — callers omit the block in that case.
// Forks at most three git subprocesses (rev-parse, symbolic-ref,
// remote.origin.url), each through AuditScope::runGit (1.5 s cap).
QJsonArray buildVcsProvenanceBlock(const QString &rootCanonical);

// ANTS-5084 — the SARIF artifactLocation (§ 3.4) for a finding's file. A
// relative path is percent-encoded and carries uriBaseId "%SRCROOT%"; an
// absolute path becomes a percent-encoded file:// URI with no base.
QJsonObject sarifArtifactLocation(const QString &file);

// ANTS-5084 — the file:// URI, ending in '/', that "%SRCROOT%" names in
// run["originalUriBaseIds"] for a project root.
QString sarifSrcRootUri(const QString &projectPath);

// ANTS-5084 — the file path an artifactLocation names. A location this
// codebase encoded (a file:// uri, or uriBaseId "%SRCROOT%") is decoded; any
// other uri is returned as-is, since the headless runner writes raw paths.
QString sarifLocationPath(const QJsonObject &artifactLocation);

// ANTS-1111 — severity-tier shift on cross-tool corroboration. In-place
// mutation of `findings[].severity`:
//   coverageCount(f) = number of distinct CheckIds whose findings cite
//                      the same (f.file, f.line) pair.
//   shift = +1 if coverageCount >= 2     (clamp to Blocker)
//   shift = -1 if coverageCount == 1 AND f.checkId in noisyRules
//                                        (clamp to Info)
//   shift =  0 otherwise
// The +20 confidence-score bump in computeConfidence is unchanged —
// this complements rather than replaces it.
void applyCorroborationShift(QList<Finding> &findings,
                             const QSet<QString> &noisyRules);

// ANTS-5041 — the shift over a whole run: every check's findings at
// once, so two tools flagging one line corroborate each other. Call it
// once per run, never per render: the shift is not idempotent.
void applyCorroborationShiftAcross(QList<CheckResult> &results,
                                   const QSet<QString> &noisyRules);

// ANTS-1111 — render a single ROADMAP fold-in subsection block, ready
// to splice into ROADMAP.md by RoadmapFoldIn::insertBlock. Subsection
// shape per roadmap-format.md § 3.8; per-bullet fields per § 3.5.
//   `actionable`     — findings the user confirmed as actionable.
//   `allocatedIds`   — pre-allocated `[ANTS-N]` IDs (size must equal
//                      actionable.size()).
//   `dateIso`        — YYYY-MM-DD for the heading + Source line.
//   `idPrefix`       — the roadmap's id prefix; RoadmapFoldIn::renderId
//                      joins it with each allocated number.
// Output begins with `### 🔍 Audit fold-in (DATE)`; each finding maps
// to one bullet:
//   - 📋 [ID] **TITLE.**
//     At `FILE:LINE` (rule `RULE`).
//     Kind: fix.
//     Source: check-code-DATE.
//     Lanes: <derived from finding.file>.
// TITLE is the message's first sentence, cut to 80 characters and
// markdown-escaped. With no location the second line is `Rule `RULE`.`,
// and with no rule either it is left out.
// Empty input, or a size mismatch with allocatedIds -> empty string.
QString templateRoadmapFoldInBlock(const QList<Finding> &actionable,
                                   const QList<int> &allocatedIds,
                                   const QString &dateIso,
                                   const QString &idPrefix);

}  // namespace AuditEngine
