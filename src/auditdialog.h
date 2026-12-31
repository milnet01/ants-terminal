#pragma once

// Data types + pure-function helpers live in auditengine.h (Qt6::Core
// only) per ANTS-1119. Re-exported here transitively so existing call
// sites that include auditdialog.h continue to compile unchanged.
#include "auditengine.h"
#include "auditfpledger.h"
#include "auditlinecache.h"
#include "auditproject.h"
#include "elidedlabel.h"
#include "auditrulequality.h"
#include "debtsweepengine.h"
#include "gitblameparse.h"

#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <vector>

#include <QDialog>
#include <QTextBrowser>
#include <QPushButton>
#include <QProgressBar>
#include <QLabel>
#include <QProcess>
#include <QRegularExpression>
#include <QTimer>
#include <QTemporaryFile>
#include <QRegularExpression>
#include <QSet>
#include <QHash>
#include <QJsonArray>
#include <QMap>

class Config;
class ElidedLabel;
class ToggleSwitch;
class QTabWidget;
class LlmClient;
class QNetworkAccessManager;
class QNetworkReply;
class QJsonObject;
class QUrl;

class AuditDialog : public QDialog {
    Q_OBJECT

public:
    // ANTS-1150: third arg is `Config *config`, REQUIRED (no
    // nullptr default per cold-eyes HIGH #3 — single call site,
    // in mainwindow_menus.cpp, always has &m_config available).
    // `project` is AuditProject::detect(projectPath), read beforehand on a
    // worker; without it the constructor reads it, waiting on git and disk.
    AuditDialog(const QString &projectPath,
                QWidget *parent,
                Config *config,
                const std::optional<AuditProject::Detection> &project = std::nullopt);
    ~AuditDialog() override;   // out of line: m_ownConfig's Config is incomplete here

    // ANTS-1677 INV-5 — the check catalogue, for the case comparing the
    // audit_fixture_coverage command's rule ids with audit_self_test.sh's.
    QList<AuditCheck> checksForTest() const;
    // ANTS-7974 — one line per hidden group of checks.
    const QStringList &notOfferedForTest() const { return m_notOffered; }
    // ANTS-6894 — applyPathRules() on a copy: false when `f` would be dropped.
    bool keepsFindingForTest(Finding f) const { return applyPathRules(f); }
    bool saveSuppressionForTest(const QString &dedupKey) {
        return saveSuppression(dedupKey, QStringLiteral("rule"), QString(), QString());
    }
    bool isSuppressedForTest(const Finding &f) const { return isSuppressed(f); }
    QString sarifForTest() const { return exportSarif(); }
    QString htmlForTest() const { return exportHtml(); }
    // ANTS-6855 — the Review-with-Claude text for `results`, which replace
    // the completed results.
    QString claudeReviewHandoffForTest(const QList<CheckResult> &results);
    // ANTS-7250 — renders `results` as the completed results, then runs
    // requestAiTriage(dedupKey), as a click on a finding's triage link does.
    void requestAiTriageForTest(const QList<CheckResult> &results,
                                const QString &dedupKey);
    // ANTS-7313 — light checks (AuditCheck::light) running at once, at most.
    static constexpr std::size_t kMaxLightChecks = 4;
    // ANTS-7313 — replaces the catalogue with `checks`, each selected, and
    // runs them as a click on Run does; the rest reads or stops that run.
    void runChecksForTest(const QList<AuditCheck> &checks);
    void saveBaselineForTest() { saveBaseline(); }
    bool findingIsNewForTest(const Finding &f) const { return findingIsNew(f); }
    void cancelForTest() { cancelAudit(); }
    bool runFinishedForTest() const;
    QStringList checksInFlightForTest() const;
    const QList<CheckResult> &resultsForTest() const { return m_completedResults; }

    // ANTS-5084 — the changed files, and with includeLines the changed lines,
    // of the last `commits` commits, read from git. Touches no dialog state,
    // so it runs on a worker thread. `error` says why the sets could not be
    // read (git failed, timed out or wrote too much) and is empty when they
    // are good. Public so a test can drive it against a scratch repository.
    struct RecentChangeSets {
        QStringList files;
        QHash<QString, QSet<int>> lines;
        QString error;
    };
    static RecentChangeSets readRecentChangeSets(const QString &projectPath,
                                                 int commits, bool includeLines);

protected:
    void changeEvent(QEvent *e) override;

signals:
    // Emitted when user clicks "Review with Claude" — carries path to temp results file
    void reviewRequested(const QString &resultsFile);
    // ANTS-7340 — a fold started by startRoadmapFold() has written, or failed to.
    void roadmapFoldFinished(bool ok);

private:
    // Lifecycle
    void detectProject(const AuditProject::Detection &project);
    // The detected types as shown, each language with its share of the bytes.
    QString detectedText() const;
    bool hasCxx() const { return m_project.has(QStringLiteral("c")) || m_project.has(QStringLiteral("c++")); }
    bool hasJsOrTs() const { return m_project.has(QStringLiteral("javascript")) || m_project.has(QStringLiteral("typescript")); }
    bool hasPath(const QString &relPath) const;   // under the project folder
    // Returns `fits`. When false, records one m_notOffered line: the project
    // has no `missing`, so `checks` are not offered.
    bool offer(bool fits, const QString &missing, const QString &checks);
    // Raises each tool's timeout with the files it reads.
    void scaleTimeouts();
    void populateChecks();
    // ANTS-7413 — populateChecks' families, in the order it calls them.
    void addGeneralChecks();
    void addCoverageLaneChecks();
    void addProjectHygieneChecks();
    void addSecurityChecks();
    void addGitChecks();
    void addCppChecks();
    void addQtChecks();
    void addScannerChecks();
    void addLanguageChecks();
    void buildUI();
    void runAudit();
    // User-triggered abort of the in-progress audit. Stops every check in
    // flight without waiting (releaseCheckRun), bumps the run generation so
    // a late lane result or process signal is dropped, and renders whatever
    // has completed so far as a partial result.
    void cancelAudit();
    // ANTS-7313 — one check in flight: its process (none for an in-process
    // lane), its watchdog, and its output drained as the tool writes it.
    struct CheckRun {
        int check = -1;                 // index into m_checks
        QProcess *process = nullptr;
        QTimer *timeout = nullptr;      // a child of process
        QByteArray currentOutput;       // capped at MAX_TOOL_OUTPUT_BYTES
        QByteArray currentError;
        bool outputOverflowed = false;
    };
    // Starts every check that may start now: up to kMaxLightChecks light
    // checks side by side, any other check alone. Ends the run when none is
    // left to start or running.
    void runNextCheck();
    void startCheck(int index);
    CheckRun *runFor(int index);
    void onCheckFinished(CheckRun &run, int exitCode, QProcess::ExitStatus exitStatus);
    // Drain slot — fires on each readyReadStandardOutput /
    // readyReadStandardError. Appends `channel` to the run's buffer, kills
    // the process and flags outputOverflowed if MAX_TOOL_OUTPUT_BYTES is
    // breached.
    void onCheckOutputReady(CheckRun &run, QProcess::ProcessChannel channel);
    // Lets go of a check's watchdog and process without waiting on the GUI
    // thread; neither signals the dialog again. A process still running has
    // its whole group TERMed (ANTS-5038) and KILLed when the leader exits or
    // the grace runs out, and deletes itself once reaped.
    void releaseCheckRun(CheckRun &run);
    // Records check `index`'s result, drops its run, and starts what may
    // start next. Every finished check ends here.
    void endCheck(int index, CheckResult result);
    // Downstream half of onCheckFinished — parses `output` through the
    // filter → findings → suppress → cap pipeline, then ends the check.
    // Shared between the QProcess path (onCheckFinished) and the
    // in-process-runner path (startCheck's worker delivers here).
    // ANTS-7978 — `incomplete` says why the check stopped early; `output` is
    // then what it wrote before that.
    void handleCheckOutput(int index, const QString &output, const QString &incomplete = {});
    // Ends a check at its timeout, keeping what it found.
    void onCheckTimedOut(CheckRun &run);
    // ANTS-1681 — static: delegates to ToolDetectionEngine, no `this` access.
    static bool toolExists(const QString &tool);

    // Feature-coverage lane runners. Each is a pure C++ callable attached
    // to an AuditCheck via `inProcessRunner`. Returns `file:line: message`
    // stdout the same way a shell-based check would. Defined out-of-line
    // so populateChecks() stays focused on registration.
    static QString runSpecDriftCheck(const QString &projectPath);
    static QString runContractDocDriftStandardsCheck(const QString &projectPath);
    static QString runContractDocDriftSpecsCheck(const QString &projectPath);
    static QString runChangelogCoverageCheck(const QString &projectPath);

    // External-tool calibration helpers. Each reads a project-local config
    // file and returns the flag string to splice into the tool's command so
    // the tool doesn't re-flag findings the project has already accepted.
    //
    //   semgrepExcludeFlags() — parse `.semgrep.yml` header block
    //     `# Excluded upstream rules` and emit `--exclude-rule <id>` per entry.
    //   banditSkipFlags()     — parse `pyproject.toml` ruff `ignore`
    //     for `S<nnn>` codes, map to `B<nnn>`, emit `--skip B101,B104,...`.
    //
    // Both return an empty string if the config file is missing or has no
    // relevant entries (caller uses the raw tool invocation unchanged).
    // Instance methods read the project-local file and delegate to the pure
    // parsers in audithygiene.cpp (exposed as free functions so the feature
    // test can drive them without linking QtWidgets / the full dialog).
    QString semgrepExcludeFlags() const;
    QString banditSkipFlags() const;

    // Project-local cross-detector allowlist (`.audit_allowlist.json`).
    // Originally grep-rule-only (0.6.x); ANTS-1111 documented the
    // already-widened behaviour — `allowlisted()` is called from the
    // main per-check finding loop (handleCheckOutput) so any
    // detector's findings are filtered. The matcher keys on
    // `Finding::checkId` exact-equality, so an entry with `"rule":
    // "clazy-X"` matches that clazy rule's findings, etc. Schema:
    //   { "version": 1,
    //     "allowlist": [ { "rule": "id", "path_glob": "glob",
    //                      "line_regex": "regex", "reason": "..." } ] }
    // All four fields are required per entry except `reason` (informational).
    // ANTS-3615 — the struct + its loader/matcher moved to AuditEngine
    // (Qt6::Core-only) so the headless `audit_run` path shares them. The
    // alias keeps `AuditDialog::AllowlistEntry` valid for existing users.
    using AllowlistEntry = AuditEngine::AllowlistEntry;
    QList<AllowlistEntry> m_allowlist;
protected:
    void loadAllowlist();
    bool allowlisted(const Finding &f) const;

    // Trend tracking — save a severity-count snapshot after each run, read
    // the prior one to compute delta (shown in the summary banner). Protected
    // for the feature-test subclass (ANTS-6479).
    struct TrendSnapshot {
        QString timestamp;   // ISO 8601
        int total = 0;
        int bySev[5] = {0, 0, 0, 0, 0};
    };
    QString trendPath() const;
    TrendSnapshot loadLastSnapshot() const;
    void appendSnapshot(const TrendSnapshot &s);
    static constexpr int kMaxTrendHistory = 50;

    // ANTS-1257 v2 — testable orchestration helpers behind the new
    // AuditDialog buttons. Exposed to the feature-test subclass; the
    // QPushButton slots (onFoldRoadmapClicked / the Allow anchor) are thin
    // wrappers over these.
    //
    // appendAllowlistEntry — append one {rule, path_glob, line_regex,
    //   reason} entry matching `f` to <project>/.audit_allowlist.json
    //   (atomic QSaveFile) and reload, so the next runAudit() drops `f`.
    //   INV-13.
    bool appendAllowlistEntry(const Finding &f, const QString &reason);
    // The registered check with this id, or null (tests read its command).
    const AuditCheck *checkFor(const QString &id) const {
        for (const AuditCheck &c : m_checks)
            if (c.id == id) return &c;
        return nullptr;
    }
    // actionableFindings — currently-visible findings (same filter as the
    //   results pane) whose aiVerdict == TRUE_POSITIVE OR confidence is at
    //   least kActionableConfidence (auditdialog.cpp).
    //   Drives the "Fold actionable" button's enable state + fold set.
    QList<Finding> actionableFindings() const;
    int actionableCount() const;   // actionableFindings().size(), copying nothing
    void forEachActionable(const std::function<void(const Finding &)> &visit) const;
    // foldFindingsIntoRoadmap — allocate K ids, template the fold-in block,
    //   insert it after `releaseHeading`. Returns false (no write) on empty
    //   set, id-alloc failure, or heading-not-found. INV-14.
    bool foldFindingsIntoRoadmap(const QList<Finding> &actionable,
                                 const QString &releaseHeading);
    // ANTS-7340 — the block a fold writes, from its ids and the project's id
    //   prefix. Holds copies: it runs on a worker.
    using FoldBlock = std::function<QString(const QList<int> &ids, const QString &prefix)>;
    static FoldBlock auditFoldBlock(QList<Finding> actionable);
    static FoldBlock debtFoldBlock(QList<DebtSweepEngine::Finding> deferred);
    // ANTS-7340 — both folds' sequence, reading no member so a worker can run
    //   it: pre-flight the heading, allocate `count` ids, insert block(ids).
    //   Sets *busy as m_foldBusy is set.
    static bool foldIntoRoadmap(const QString &projectPath, int count,
                                const QString &releaseHeading, const FoldBlock &block,
                                bool *busy);
    // ANTS-7340 — foldIntoRoadmap() on a worker. On the GUI thread it then sets
    //   m_foldBusy, calls done(ok) and emits roadmapFoldFinished(). A dialog
    //   closed first drops that step. A fold asked for while one is writing
    //   fails at once as busy.
    void startRoadmapFold(int count, const QString &releaseHeading, FoldBlock block,
                          std::function<void(bool ok)> done);
    bool m_roadmapFoldInFlight = false;
    // ANTS-5102 — the last fold failed because another writer held the
    //   roadmap counter lock for the ~1 s GUI wait; set by both fold paths.
    bool m_foldBusy = false;
    static QString foldBusyText();
    // visibleSinceBaseline — INV-11 predicate: kept iff (file,line) is in
    //   `recentLines` AND dedupKey is NOT in `baselineFingerprints`. Unfiled
    //   findings (no file/line) pass the recent test. Pure + static so the
    //   feature test drives it without a GUI.
    //   `byFileName`, from indexByFileName(recentLines), replaces the scan of
    //   every changed file with a lookup of those sharing f's file name.
    static bool visibleSinceBaseline(
        const Finding &f,
        const QHash<QString, QSet<int>> &recentLines,
        const QSet<QString> &baselineFingerprints,
        const QHash<QString, QStringList> *byFileName = nullptr);
    // ANTS-7312 — recentLines' keys by file name, each list in the hash's
    //   own order, so a lookup returns the key the full scan would.
    static QHash<QString, QStringList> indexByFileName(
        const QHash<QString, QSet<int>> &recentLines);
    // ANTS-5084 — visibleSinceBaseline over this run's sets, keeping only its
    //   baseline half while m_recentScopeError says the sets are unknown.
    bool passesSinceBaselineFilter(const Finding &f) const;
    // ANTS-6191 — the results pane's row filter, shared by the pane, the
    //   Fold actionable list and Triage visible: not suppressed, inside the
    //   baseline view, an active severity pill, and matching the text filter.
    bool isFindingVisible(const Finding &f) const;
    // inBaselineView — isFindingVisible's Since baseline / New since
    //   baseline half; the summary counts apply it alone.
    bool inBaselineView(const Finding &f) const;
    // ANTS-7312 — isSuppressed(f), and inBaselineView(f) when not suppressed,
    //   computed once per finding while renderResults runs.
    struct FindingFilter {
        bool suppressed = false;
        bool shown = false;   // not suppressed and inside the baseline view
    };
    FindingFilter findingFilter(const Finding &f) const;
    mutable QHash<const Finding *, FindingFilter> m_filterMemo;
    bool m_filterMemoOn = false;

    // ANTS-1259 — Debt Sweep tab orchestration (testable seams; the
    // QTextBrowser anchors + buttons are thin wrappers over these).
    //
    // requestDebtScan — ANTS-5057: run DebtSweepEngine::scanAll on a worker,
    //   then drop entries already in the project allowlist, store the
    //   survivors (m_debtFindings) and render. One scan at a time; a request
    //   made while one runs is served by one more scan afterwards.
    void requestDebtScan();
    // debtFixInline — apply one mechanical fix via the engine; true iff
    //   the file was mutated.
    bool debtFixInline(const DebtSweepEngine::Finding &f);
    // debtDeferToRoadmap — fold `deferred` into ROADMAP.md as a
    //   ### 🧹 Debt-sweep fold-in block (allocateIds + template + insert),
    //   pre-flighting the heading so a misclick doesn't burn IDs. Runs on the
    //   calling thread; the dialog's buttons use startRoadmapFold().
    bool debtDeferToRoadmap(const QList<DebtSweepEngine::Finding> &deferred,
                            const QString &releaseHeading);
    // debtAllow — allowlist one finding (reuses the audit allowlist, keyed
    //   on detectorId as the rule) so future scans drop it.
    bool debtAllow(const DebtSweepEngine::Finding &f, const QString &reason);
    // debtTriagePrompt — DebtSweepEngine::triagePrompt over the
    //   currently-held findings that have no mechanical fix.
    QString debtTriagePrompt() const;
    // Adapt a debt finding to the audit Finding shape so it can reuse the
    //   allowlist match/write machinery (rule = detectorId).
    static Finding debtToAuditFinding(const DebtSweepEngine::Finding &d);
    // True iff a line exactly equal to `heading` exists in ROADMAP.md.
    static bool roadmapHeadingExists(const QString &projectPath, const QString &heading);
private:

    // Regex-DoS watchdog. User patterns reach two sinks: `dropIfMatches`
    // on OutputFilter (audit_rules.json) and `lineRegex` on AllowlistEntry
    // (.audit_allowlist.json). Both run in the GUI thread against scanner
    // output that may be adversarial. Defenses:
    //   isCatastrophicRegex(p) — coarse shape check; rejects nested
    //     quantifiers (`(.+)+`, `(\w*)*`, etc.) at compile time.
    //   hardenUserRegex(p)     — wraps with PCRE2's `(*LIMIT_MATCH=N)`
    //     so even a pattern that slips past the shape check has a
    //     bounded match-step budget. PCRE2 returns "no match" on
    //     overrun — fail-safe.
    static bool isCatastrophicRegex(const QString &pattern);
    static QString hardenUserRegex(const QString &pattern);

    // Mypy "Library stubs not installed" consolidation. When ≥2 findings from
    // a single mypy run are missing-stub hints, fold them into one Info-level
    // finding listing the stub packages to install. Called from
    // renderResults() before path-rule application.
    // ANTS-1681 — static: forwards to AuditEngine, no `this` access.
    static void consolidateMypyStubHints(CheckResult &r);

    // Check-definition helpers (collapse repeated boilerplate).
    // includeGlobs, when set, replaces the default source --include flags.
    void addGrepCheck(const QString &id, const QString &name,
                      const QString &desc, const QString &category,
                      const QString &pattern, CheckType type, Severity sev,
                      bool autoSelect, const OutputFilter &filter = {},
                      const QStringList &extraGrepArgs = {},
                      const QString &includeGlobs = {});
    void addFindCheck(const QString &id, const QString &name,
                      const QString &desc, const QString &category,
                      const QString &findArgs, CheckType type, Severity sev,
                      bool autoSelect, const OutputFilter &filter = {});
    void addToolCheck(const QString &id, const QString &name,
                      const QString &desc, const QString &category,
                      const QString &tool, const QString &commandTemplate,
                      CheckType type, Severity sev, bool autoSelect,
                      const OutputFilter &filter = {});

    // The pure-function helpers (applyFilter / parseFindings /
    // capFindings) now live in `auditengine.{h,cpp}` — see ANTS-1119.
    // Use `AuditEngine::applyFilter` / `AuditEngine::parseFindings` /
    // `AuditEngine::capFindings` directly for new code. The dialog
    // calls them through the namespace; no thin wrappers remain. The
    // FilterResult shape (was nested) is now `AuditEngine::FilterResult`.
    using FilterResult = AuditEngine::FilterResult;

    // Load user-defined rules from <project>/audit_rules.json. Schema:
    //   { "version": 1,
    //     "rules": [ { id, name, description, category,
    //       severity: info|minor|major|critical|blocker,
    //       type:     info|smell|bug|hotspot|vuln,
    //       command, auto_select, max_lines,
    //       drop_if_contains: [...], keep_only_if_contains: [...],
    //       drop_if_matches: "regex" } ],
    //     "path_rules": [ { glob, skip?, severity_shift?, skip_rules?[] } ]
    //   }
    // User rules are appended to m_checks after hardcoded checks and inherit
    // the same filter / parse / suppress / baseline machinery. Path rules
    // apply during the parse pipeline regardless of which check produced the
    // finding — see applyPathRules().
    int  loadUserRules();
    QString userRulesPath() const;
    // Count of rules with `command` fields that were skipped because the
    // project's rule pack isn't trusted (see Config::isAuditRulePackTrusted).
    // Surfaced on the detected-types badge with a tooltip pointing at the
    // opt-in.
    int  m_skippedUntrustedRules = 0;

    // Per-project path rule — loaded from audit_rules.json. Three effects:
    //   skip=true          — drop the finding entirely
    //   severity_shift=-N  — shift severity down N levels (+N shifts up)
    //   skip_rules=[...]   — drop finding if its checkId is in the list
    // Every matching rule is evaluated: severity shifts add up, and the
    // first matching skip or skip_rules hit drops the finding.
    struct PathRule {
        QString glob;                 // e.g. "tests/**", "**/moc_*.cpp"
        QRegularExpression compiled;  // pre-compiled from glob
        bool    skip = false;
        int     severityShift = 0;
        QStringList skipRules;
    };
    QList<PathRule> m_pathRules;
    // ANTS-6894 — AuditEngine::gitIgnoredDirs(). ANTS-7312 — read on a
    // worker started at construction; applyPathRules waits for it.
    std::shared_future<QStringList> m_gitIgnoredDirs;
    // ANTS-7313 — AuditEngine::buildVcsProvenanceBlock() for the SARIF
    // export, read on a worker as each run starts. Invalid before any run.
    std::shared_future<QJsonArray> m_vcsProvenance;
    // Apply path rules + generated-file skip to a single finding; returns
    // false if the finding should be dropped entirely.
    bool applyPathRules(Finding &f) const;
    // Generated source, build folders, and the audit's own reports, cache and
    // test fixtures: paths whose findings are never the project's own code.
    static bool isGeneratedOrAuditArtifact(const QString &path);
    // Compile a glob string (supporting ** and *) into a QRegularExpression.
    static QRegularExpression globToRegex(const QString &glob);

    // Load user-maintained dedup keys from <project>/.audit_suppress.
    // Format evolution:
    //   v1 (legacy): one dedup-key per line, '#' comments allowed.
    //   v2 (current): one JSON object per line — JSONL with fields
    //     {"key", "rule", "reason", "timestamp"} and an optional "context"
    //     (ANTS-7976). Loader auto-detects.
    void loadSuppressions();
    QString suppressionPath() const;

    // Append a suppression entry — always writes JSONL v2. If the file is
    // still in v1 format it's converted in-place on first write. `context`
    // is the finding's Finding::context.
    bool saveSuppression(const QString &dedupKey,
                         const QString &ruleId,
                         const QString &reason,
                         const QString &context);

    // Slot wired to QTextBrowser::anchorClicked in the results pane —
    // interprets ants-suppress://<key> links, shows the reason prompt, and
    // persists via saveSuppression().
    void onResultAnchorClicked(const QUrl &url);

    // Present accumulated results sorted by severity with a summary banner.
    void renderResults();
    void finishRun();   // shared end of a finished or cancelled run

    // ANTS-6195 — renderResults' parts, in the order it runs them.
    struct SummaryCounts {
        int bySev[5] = {0, 0, 0, 0, 0};
        int total = 0;       // counted findings, per-check overflow included
        int fresh = 0;       // not in the baseline
        int suppressed = 0;  // hidden by this run's suppressions (ANTS-6383)
    };
    void enrichFindings();   // cross-tool flag, snippet, blame, confidence
    SummaryCounts countFindings() const;
    bool findingIsNew(const Finding &f) const;
    QString summaryBannerHtml(const SummaryCounts &c, qsizetype checkCount) const;
    QString trendLineHtml(const SummaryCounts &c) const;
    QString noiseFloorLineHtml(const SummaryCounts &c) const;
    QString checkSectionHtml(const CheckResult &r) const;
    static QColor backgroundOf(QWidget *w);
    // Colours the window's muted text and its pills for the background on show.
    void refreshInks();
    QString findingRowHtml(const Finding &f) const;
    // The previous run's snapshot, read by finishRun before it saves this
    // run's, so a re-render never compares the run with itself.
    TrendSnapshot m_trendPrev;

    // Baseline support — store last-run findings as JSON at
    //   <projectPath>/.audit_cache/baseline.json
    // On next run, highlight new findings (not present in baseline).
    void loadBaseline();
    static QString outdatedBaselineText();
    void saveBaseline();
    // 0.6.31 self-learning — modal dialog showing the per-rule
    // fire/suppression history sorted by 30-day FP rate. Includes the
    // LCS-based tightening suggester output where available.
    void showRuleQualityDialog();
    // ANTS-1719 — opt-in safe-list auto-fix over the current findings.
    void runAutoFix();
    QString baselinePath() const;

    QString m_projectPath;
    QString m_canonicalProjectPath;   // ANTS-7312 — resolved once, at construction
    AuditProject::Detection m_project;
    // ANTS-7977 — the paths no check reports on: third-party and generated
    // ones, and the project's own audit_skip.
    QString m_skipEre = AuditEngine::skippedPathEre();
    QRegularExpression m_reSkipped;
    QStringList m_detectedTypes;   // display names: "Git", "TypeScript", "Qt", …
    QStringList m_notOffered;

    // Filesystem type of the project root (e.g. "ext4", "btrfs", "fuseblk",
    // "ntfs3", "vfat"). Read once at construction from the mount table.
    // Used to suppress POSIX-only checks (e.g. world-writable permissions)
    // when the project lives on a filesystem that doesn't enforce them — on
    // such mounts, every file appears world-writable regardless of intent.
    // Empty string if detection failed; treated as POSIX in that case.
    QString m_projectFsType;
    bool isPosixFilesystem() const;  // returns false for fuseblk/ntfs/vfat/…

    QList<AuditCheck> m_checks;
    QList<CheckResult> m_completedResults;   // for renderResults(); filled as a run ends (finishRun)
    // ANTS-7313 — the checks in flight, and each finished check's result by
    // its index, so the report keeps catalogue order however they finish.
    std::vector<std::unique_ptr<CheckRun>> m_running;
    QMap<int, CheckResult> m_resultsByCheck;
    int m_lastStarted = -1;   // the scan for the next check resumes after it
    // In-process lanes a cancelled run left working: a lane cannot be
    // stopped, so each holds a light slot until its worker finishes.
    std::size_t m_abandonedLanes = 0;
    static constexpr int kStopGraceMs = 500;
    int m_checksRun = 0;
    int m_totalSelected = 0;

    // Checks the baseline's run included; nullopt in a file without that list.
    std::optional<QSet<QString>> m_baselineTools;
    // Baseline: the per-finding dedupKeys saved by the last saveBaseline (v2).
    QSet<QString> m_baselineFingerprints;
    bool m_hasBaseline = false;
    bool m_baselineOutdated = false;   // ANTS-6385 — a pre-v2 file was found
    bool m_showNewOnly = false;  // UI toggle

    // ANTS-1150 — persisted UI state. Severity-filter pill states +
    // show-new-only restored from m_config on ctor; saved on every
    // toggle. Required (non-null) per HIGH #3.
    Config *m_config = nullptr;
    // ANTS-6386 — every read of settings goes through liveConfig(): m_config,
    // or, for a dialog given none, one Config loaded once. A fresh Config per
    // call re-reads the file and misses in-memory changes (ANTS-2003).
    Config &liveConfig();
    std::unique_ptr<Config> m_ownConfig;

    // Persistent per-project suppressions (by Finding::dedupKey) — read from
    // <project>/.audit_suppress at load time, suppressed findings are hidden
    // from results. The value is the code the entry was made on (ANTS-7976):
    // the key names a line number, so once that line's code changes the entry
    // hides nothing. Empty, as in older entries: hidden whatever the code.
    QHash<QString, QString> m_suppressedKeys;

    // Parallel map: dedupKey → user-supplied "reason" text, populated by
    // loadSuppressions / saveSuppression. SARIF v2.1.0 §3.34 requires a
    // justification on each result.suppressions[] entry; surfacing that
    // justification needs the reason in memory rather than re-scanning the
    // JSONL file at export time.
    QHash<QString, QString> m_suppressionReasons;

    // ANTS-1708 — the dismissals in <project>/.audit_cache/learned-fp.jsonl.
    // Line-INDEPENDENT (survive line shifts that break the dedupKey-grain
    // m_suppressedKeys). Loaded alongside .audit_suppress.
    ants::auditfp::Ledger m_learnedFps;

    // Whether .audit_suppress hides it. Pre-0.7.29 dedup keys were 16 hex
    // chars (64-bit SHA-256 prefix); new keys are 24 hex chars (96 bits).
    // Match either: full key (post-0.7.29 saves) OR leading-16 prefix
    // (legacy saves still in the project's .audit_suppress file).
    bool isKeySuppressed(const Finding &f) const;
    // ANTS-4444 — what every render and export path uses. The lookup above
    // cannot see the learned false-positive ledger: that is keyed by a
    // line-independent content fingerprint, so a learned FP was marked
    // `suppressed` and then rendered, exported and re-sent to the AI anyway.
    bool isSuppressed(const Finding &f) const;

    // 0.6.31 self-learning layer — tracks per-rule fire and suppression
    // counts in <project>/.audit_cache/audit_rule_quality.json. Surfaces noisy rules
    // (≥50 % suppression rate over the last 30 days) in the Rule Quality
    // dialog, and proposes one-line `dropIfContains` tightenings via
    // longest-common-substring across recent suppressions for a rule.
    // unique_ptr because RuleQualityTracker writes to disk on destruction
    // (RAII finalisation) and we want it tied to dialog lifetime.
    std::unique_ptr<RuleQualityTracker> m_qualityTracker;
    QPushButton *m_qualityBtn = nullptr;

    // Lookup table populated at render time so the anchor click handler can
    // find a finding's context (file, message, rule) from just the dedup key.
    // ANTS-5201 — it holds each finding's (result, finding) position in
    // m_completedResults, not a second copy. Positions hold until runAudit's
    // clear: results are only appended, and findings are filtered before
    // their result is stored.
    QHash<QString, std::pair<qsizetype, qsizetype>> m_findingIndexByKey;
    // The finding a dedup key names, or a default Finding (empty checkId)
    // when the key is unknown or its position is stale.
    Finding findingForKey(const QString &key) const;

    // Per-check cap to prevent one noisy check from drowning out signal.
    static constexpr int kMaxFindingsPerCheck = 100;

    // "Recent changes only" mode — scope each check to files touched in the
    // last N commits. Zero/disabled = whole-project audit.
    // When m_recentLinesOnly is also on, findings are further filtered to the
    // exact line ranges from `git diff -U0` — catches what CI would flag in
    // a PR review without the noise of pre-existing issues elsewhere in the
    // changed file.
    bool m_recentOnly = false;
    bool m_recentLinesOnly = false;
    int  m_recentCommits = 10;
    QStringList m_recentFiles;                 // computed at runAudit() start
    QHash<QString, QSet<int>> m_recentLines;   // file → {modified line numbers}
    QHash<QString, QStringList> m_recentLinesByName;   // indexByFileName(m_recentLines)
    void setRecentLines(QHash<QString, QSet<int>> lines);   // sets both above
    // ANTS-5084 — why the sets above could not be computed (git failed, timed
    // out, or wrote too much); empty when they are good. The recent filters
    // stand down while it is set.
    QString m_recentScopeError;

    // True once this run's trend snapshot is saved, or must not be: reset
    // in runAudit(), set by cancelAudit() (ANTS-1136) and by finishRun().
    bool m_snapshotPersisted = false;

    // Filter findings whose source location lives inside a comment or string
    // literal (per-file state-machine scan). Reference-tool-proven #1 source
    // of pattern-match false positives — e.g. "new" inside "// allocate with
    // new" used to flag every audit.
    void dropFindingsInCommentsOrStrings(CheckResult &r, const AuditCheck &check) const;
    // Resolve a possibly-relative path reported in a Finding (or captured
    // from scanner output) against the current project root, and reject
    // any result that escapes the project via symlink traversal or
    // `../` components. Returns the canonical absolute path on success,
    // empty QString on failure (non-existent file, resolution error,
    // or escape). Callers treat the empty return as "skip this path" —
    // readSnippet() is already empty-safe.
    //
    // Closes the Tier 1 /indie-review finding: user-supplied audit
    // rules can produce findings whose `file` field is e.g.
    // `../../etc/passwd`; unguarded concatenation with m_projectPath
    // would then let the snippet preview / blame / comment-scan machinery
    // open files outside the project.
    QString resolveProjectPath(const QString &maybeRelative) const;

    // Inline suppression directive scan. Recognises both ants-native tokens
    // and passthrough markers from other tools (clang-tidy NOLINT, cppcheck
    // suppress-comments, flake8 noqa, bandit nosec, semgrep nosemgrep,
    // gitleaks-allow, eslint-disable-*, pylint: disable). Returns true iff
    // the finding's line is explicitly suppressed for its rule id.
    // (Doc deliberately avoids putting the literal "cppcheck-" + "suppress"
    // token at the start of a comment line — cppcheck's --inline-suppr
    // parser would otherwise pick it up and emit invalidSuppression.)
    // Inline-suppress check. The suppress-token predicate itself is
    // AuditEngine::commentSuppresses (ANTS-3506 — moved to the engine lib).
    bool inlineSuppressed(const Finding &f) const;

    // Read ±radius lines around `line` from `absPath`. Returns the extracted
    // text (newline-joined) and the starting line number via out-params.
    // Used for snippet context and AI-triage payloads.
    QString readSnippet(const QString &absPath, int line, int radius,
                        int *startLineOut = nullptr) const;
    // Per-file cache — a single audit run may touch dozens of findings in the
    // same file; reading once is much cheaper than per-finding disk I/O.
    mutable AuditLineCache m_fileLineCache;   // ANTS-6520 — bounded

    // Git-blame enrichment, cached by (relPath:line). ANTS-5040 — nothing
    // here waits on the GUI thread: renderResults() applies what the cache
    // holds and queues the rest per file; startQueuedBlame() runs one
    // asynchronous `git blame --line-porcelain` per file with one -L per
    // queued line, a few at a time, and re-renders once the last finishes.
    bool applyCachedBlame(Finding &f) const;   // false: queue it
    void startQueuedBlame();
    using BlameEntry = GitBlame::Entry;
    mutable QHash<QString, BlameEntry> m_blameCache;
    QHash<QString, QSet<int>> m_blameQueue;    // relPath -> lines to blame
    int m_blameInFlight = 0;
    QSet<QString> m_blameInFlightLines;   // ANTS-7312 — blameKey()s a running job holds
    static QString blameKey(const QString &file, int line);   // m_blameCache's key
    // ANTS-6982 — bumped where runAudit clears m_blameCache; a blame job
    // started before that drops its result.
    quint64 m_blameGeneration = 0;
    bool m_blameEnabled = true;   // auto-disabled if not a git repo

    // Confidence score (0-100) computed from severity, multi-tool agreement,
    // tool class, path heuristics. Populated during renderResults() after
    // correlation. Forwards to AuditEngine::computeConfidence, whose
    // header comment documents the formula.
    static int computeConfidence(const Finding &f);

    // Fire-and-forget AI triage of a single finding. POSTs the rule +
    // snippet + blame to the project's configured OpenAI-compatible chat
    // endpoint; updates Finding::aiVerdict/aiConfidence/aiReasoning on the
    // next render. Requires Config::aiEnabled + ai_endpoint + ai_api_key.
    void requestAiTriage(const QString &dedupKey);

    // Batch variant (0.6.44) — POSTs N findings (currently-visible,
    // not-yet-triaged) in a single JSON request and unpacks an array of
    // verdicts. Per-finding cost stays similar but the HTTP round-trip
    // overhead is amortized, and the user gets one status-bar update
    // for the whole batch instead of N. Hard cap of 20 per batch so a
    // single 50-finding run doesn't pile context past the model window;
    // the caller slices above that cap. Uses the same endpoint / model
    // / auth as the single-finding path.
    void requestAiTriageBatch(const QStringList &dedupKeys);
    // ANTS-6174 — the one AI-triage POST, for both paths above. Returns
    // nullptr, with the reason on the status line, when the endpoint fails
    // the egress check.
    QNetworkReply *postTriageRequest(const QUrl &endpointUrl,
                                     const QString &apiKey,
                                     const QJsonObject &body, int timeoutMs);
    // ANTS-5084 — sends queued batches while fewer than a fixed number are
    //   in flight, and re-renders once when the last reply lands.
    void pumpTriageBatches();
    QList<QStringList> m_triageBatchQueue;
    int  m_triageBatchesInFlight = 0;
    bool m_triageRenderPending = false;
    QNetworkAccessManager *m_triageNam = nullptr;  // shared by both triage paths

    // Build the set of dedup keys currently visible under the filter bar
    // (matches text filter + active severities, not suppressed, not
    // hidden by showNewOnly). Used by the "Triage visible" button to
    // know what to batch. Excludes findings whose current result carries an
    // AI verdict, so a repeat click doesn't re-spend tokens.
    QStringList visibleUntriagedKeys() const;
    // Wired to the button's pressed signal; confirms with the user,
    // slices into batches, dispatches each.
    void onBatchTriageClicked();
    // Refresh the button's label to "🧠 Triage visible (N)".
    void refreshBatchTriageButton();
    QPushButton *m_batchTriageBtn = nullptr;

    // ANTS-1257 v2 — "Fold actionable into ROADMAP" footer button. Slot
    // gathers actionableFindings(), pops a confirmation modal (editable
    // release heading), and calls foldFindingsIntoRoadmap().
    void onFoldRoadmapClicked();
    void refreshFoldRoadmapButton();   // enable iff actionableCount() > 0
    QPushButton *m_foldRoadmapBtn = nullptr;

    // ANTS-1257 v2 — "Since baseline" filter pill. When on, the results
    // pane shows only findings passing visibleSinceBaseline() (changed
    // lines not already in the saved baseline). Toggling on recomputes the
    // recent-change sets via git diff so the pill works without a prior
    // recent-scoped run.
    void onSinceBaselineToggled(bool on);
    QPushButton *m_sinceBaselineBtn = nullptr;
    bool m_sinceBaseline = false;

    // ANTS-1259 — Debt Sweep tab. The dialog is now a two-tab QTabWidget
    // (Audit | Debt Sweep). The debt panel scans via DebtSweepEngine and
    // renders findings grouped by category with per-finding Fix / Defer /
    // Allow anchors + a Triage-with-AI button.
    QTabWidget  *m_tabs = nullptr;
    void buildDebtSweepTab();
    void onDebtScanClicked();
    void renderDebtResults();
    void onDebtAnchorClicked(const QUrl &url);   // ants-debt-fix/defer/allow
    void onDebtTriageClicked();
    QTextBrowser *m_debtResults = nullptr;
    QPushButton  *m_debtScanBtn = nullptr;
    QPushButton  *m_debtDeferAllBtn = nullptr;
    QPushButton  *m_debtTriageBtn = nullptr;
    ElidedLabel  *m_debtStatus = nullptr;
    QList<DebtSweepEngine::Finding> m_debtFindings;
    LlmClient   *m_debtLlm = nullptr;            // lazily created on first triage
    bool         m_debtScanned = false;
    bool         m_debtScanRunning = false;   // ANTS-5057
    bool         m_debtScanAgain = false;     // ANTS-5057
    // ANTS-5084 — populate m_recentFiles (+ m_recentLines when includeLines)
    // from the last m_recentCommits commits on a worker thread, then run
    // `then` and every other waiting continuation on the GUI thread. Clears
    // the sets and runs them at once outside a git repo. Shared by runAudit's
    // scope mode and the "Since baseline" pill.
    void requestRecentChangeSets(bool includeLines, std::function<void()> then);
    bool m_recentScopeInFlight = false;
    bool m_recentScopeInFlightLines = false;
    quint64 m_recentScopeRequest = 0;
    QList<std::function<void()>> m_recentScopeWaiters;
    // runAudit's work after the recent sets arrive.
    void startSelectedChecks();

    // SARIF v2.1.0 export — OASIS-standard JSON format consumed by GitHub
    // code-scanning, VSCode SARIF Viewer, SonarQube, etc.
    QString exportSarif() const;

    // Single-file HTML report — self-contained (no external CDN or JS deps)
    // with severity pills, text filter, and per-check collapsible cards.
    // Useful for attaching to bug reports or sharing with teammates.
    QString exportHtml() const;

    // ANTS-6193 — the Export SARIF and Export HTML buttons' save: `body`
    //   to .audit_cache/audit-<stamp>.<ext>, atomic and 0600 or not saved.
    //   Reports "<label> save failed: …" or "<savedLabel>: <path>".
    void saveReportPrivately(const QString &label, const QString &savedLabel,
                             const QString &ext, const QString &body);

    QLabel *m_pathLabel = nullptr;
    QLabel *m_typesLabel = nullptr;
    QPushButton *m_runBtn = nullptr;
    // Visible only while an audit is in-progress; clicking it aborts the
    // remaining checks and renders partial results.
    QPushButton *m_cancelBtn = nullptr;
    // Set true while `cancelAudit()` is unwinding. Already-sent
    // QProcess::finished signals check this before appending more
    // CheckResults — prevents post-cancel race noise.
    bool m_cancelled = false;
    // ANTS-5067 — bumped by runAudit() and cancelAudit(). An in-process
    // runner's worker delivers its result only while this still equals the
    // value it captured, so a late result never lands in a later run.
    quint64 m_runGeneration = 0;
    QPushButton *m_baselineBtn = nullptr;
    QPushButton *m_newOnlyBtn = nullptr;
    QProgressBar *m_progress = nullptr;
    QTextBrowser *m_results = nullptr;
    // "Running: <check-name>…", "SARIF saved: <path>", etc. — long paths /
    // long check names would push downstream widgets off. ElidedLabel keeps
    // the dialog footer stable-width regardless of message length.
    ElidedLabel *m_statusLabel = nullptr;
    // A check's drain buffers (CheckRun::currentOutput / currentError) are
    // accumulated by readyReadStandardOutput / readyReadStandardError as the
    // tool runs, capped at this. onCheckFinished reads from them instead of
    // the live process; overflow kills the process and surfaces a tool-
    // health warning. See
    // tests/features/audit_incremental_output_drain/spec.md.
    static constexpr qsizetype MAX_TOOL_OUTPUT_BYTES = 64LL * 1024 * 1024;

    QPushButton *m_reviewBtn = nullptr;
    QPushButton *m_autofixBtn = nullptr;
    QPushButton *m_sarifBtn = nullptr;
    QPushButton *m_htmlBtn = nullptr;
    QString claudeReviewHandoff() const;

    // Filter bar — shown once results exist. Severity pill toggles, a live
    // text filter, and a "sort by confidence" toggle. All live-re-render.
    class QLineEdit   *m_filterInput = nullptr;
    QMap<Severity, QPushButton *> m_sevPills;
    QList<ElidedLabel *> m_descLabels;     // one per check in the list
    QString m_typesHtml;                   // m_typesLabel's text, before refreshInks
    bool m_recolourQueued = false;         // a theme switch's recolouring waits
    QPushButton        *m_confidenceSortBtn = nullptr;
    QWidget            *m_filterBar = nullptr;
    // ANTS-1242 — content widget inside the custom title-bar chrome.
    // buildUI() lays out into this rather than the dialog itself so
    // the bar isn't pushed off the top by subsequent addWidget calls.
    QWidget            *m_contentArea = nullptr;
    QString             m_textFilter;                          // lowercased
    QTimer             *m_filterDebounce = nullptr;            // ANTS-5084
    QSet<int>           m_activeSeverities = {0, 1, 2, 3, 4};  // all on by default
    bool                m_sortByConfidence = false;
    // Per-finding expand state for the collapsible snippet/blame/triage
    // section. Keyed by dedupKey so toggles survive re-renders.
    QSet<QString>       m_expandedKeys;
};
