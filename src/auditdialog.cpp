#include "auditdialog.h"
#include "antsversion.h"
#include "auditdialog_internal.h"
#include "auditautofix.h"
#include "auditcache.h"
#include "auditscope.h"
#include "auditcachedir.h"
#include "codewalk.h"        // ANTS-4120 — the generated-file predicate
#include "auditfpledger.h"
#include "audithygiene.h"

#include <optional>
#include "roadmapfoldin.h"
#include "dialogchrome.h"
#include "elidedlabel.h"
#include "featurecoverage.h"
#include "flowlayout.h"
#include "outlinedprogressbar.h"
#include "secureio.h"
#include "configbackup.h"  // ConfigWriteLock — ANTS-1989
#include "themes.h"
#include "toggleswitch.h"
#include "tooldetectionengine.h"
#include "workerthread.h"
#include "config.h"
#include "processdrain.h"
#include "processgroup.h"  // ANTS-5038 — stop a check's whole process tree

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QScrollArea>
#include <QTabWidget>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QHash>
#include <QFileInfo>
#include <QFont>
#include <QScrollBar>
#include <QApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonValue>
#include <QCryptographicHash>
#include <QDate>
#include <QInputDialog>
#include <QMessageBox>
#include <QUrl>
#include <QUrlQuery>
#include <QTextBrowser>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QScopeGuard>
#include <QStorageInfo>
#include <QRegularExpression>
#include <QThread>
#include <QThreadPool>
#include "secretredact.h"   // ANTS-4448 — scrub the AI-triage prompt
#include "hostexec.h"   // ANTS-5598 — git and gh run on the host inside a Flatpak

#include <algorithm>
#include <future>
#include <memory>
#include <utility>

using namespace auditdialogdetail;

// ---------------------------------------------------------------------------
// Shared constants
// ---------------------------------------------------------------------------
//
// Centralised so individual check commands don't re-list the same excludes.
// Edit once, applies everywhere.
namespace auditdialogdetail {

// find(1) / grep(1) exclude expressions. ANTS-1709: the directory set
// (VCS, vendored code, language caches, our own artifact dirs, the
// build* glob family) now lives in ONE place — AuditEngine — so the
// find / grep / trivy / cppcheck / FeatureCoverage copies can't drift.
// `external/` + `third_party/` + `vendor/` hold code we don't maintain;
// the cache/scratch dirs (__pycache__/, .venv/, target/, .tox/, …) are
// usually gitignored, but the set lists them explicitly so a non-git
// project skips them too; in a git project applyPathRules() also drops
// findings in any folder git ignores (ANTS-6894). See AuditEngine for the
// per-tool formatter rationale.
//
// These are functions, not constants, because each calls into another file:
// a constant could be built before that file's own data.
const QString &kFindExcl() {
    static const QString expr = AuditEngine::findExcludeExpr();
    return expr;
}

// grep(1) exclude-dir list (bare, no file-include filter).
const QString &kGrepExcl() {
    static const QString expr = AuditEngine::grepExcludeExpr();
    return expr;
}

// Every addGrepCheck() check skips the audit dialog's own sources: the
// catalogue holds the very patterns being searched for (unsafe function
// names, URL schemes, …), which would otherwise produce self-referential
// hits. Raw-command checks that build their own grep line do not get it.
//
// GNU grep 3.12 caveat: specifying `--exclude=<file>` BEFORE any
// `--include=<glob>` flags silently disables the --include filter (grep
// falls back to scanning every file). `--exclude-dir` doesn't trigger
// this — only the file-level `--exclude`. So these file-excludes MUST
// come *after* any --include flags. See addGrepCheck().
const QString kGrepFileExclSec =
    " --exclude=auditdialog.cpp --exclude=auditdialog.h"
    " --exclude=auditdialog_catalogue.cpp";

const QStringList &kSourceExtensions() {
    static const QStringList exts = AuditProject::extensions();
    return exts;
}

QString grepIncludes(const QStringList &exts) {
    QString out;
    for (const QString &e : exts) out += QStringLiteral(" --include='*.%1'").arg(e);
    return out;
}

QString findNames(const QStringList &exts) {
    QStringList names;
    for (const QString &e : exts) names << QStringLiteral("-name '*.%1'").arg(e);
    return QStringLiteral("-type f \\( ") + names.join(QStringLiteral(" -o ")) + QStringLiteral(" \\)");
}

// Default set of source file globs
const QString &kGrepIncludeSource() {
    static const QString includes = grepIncludes(kSourceExtensions());
    return includes;
}

// Noise substrings that almost always indicate a false positive. addGrepCheck()
// adds both lists to every grep check but todo_scan and conflict_markers, whose
// hits are real in any file and on any line. Matching is case-insensitive: the
// path words against the file path only, the others against the whole grep line.
const QStringList kCommonNoisePathExcludes = {
    "test", "mock", "example", "sample", "placeholder", "dummy",
};
const QStringList kCommonNoiseExcludes = {
    "//  removed", "// cppcheck-suppress",
};

// Filesystems that don't enforce POSIX permission bits. On these, every file
// reports as world-writable regardless of intent, so the `file_perms` check
// produces 100% false positives. Values are mount-table type names
// (QStorageInfo::fileSystemType); isPosixFilesystem() adds every FUSE type.
// "ntfs"/"ntfs3" cover the kernel drivers; NTFS-3G mounts as "fuseblk".
const QSet<QString> kNonPosixFilesystems = {
    "ntfs", "ntfs3",
    "msdos", "vfat", "exfat",
    "cifs", "smbfs", "smb2", "smb3",
    "9p",
};

// ANTS-5083 — ~QProcess kills a running child and waits for it again, and a
// child stuck on a hung mount survives the kill. So a process that may still
// be running is handed to its own finished signal rather than destroyed.
namespace {
void releaseProcess(QProcess *p) {
    if (p->state() == QProcess::NotRunning) {
        delete p;
        return;
    }
    QObject::connect(p, &QProcess::finished, p, &QObject::deleteLater);
    p->kill();
}
}  // namespace

} // namespace auditdialogdetail

namespace {
// Runs `work` on a global-pool thread; the future holds the result. For a
// read the GUI thread must not wait on. ANTS-7995 — ~QCoreApplication waits
// for the global pool and deletes its threads, so no worker outlives the
// application, and closing the dialog waits for nothing.
template <typename Work>
std::shared_future<std::invoke_result_t<Work>> runOnWorker(Work work) {
    auto promise = std::make_shared<std::promise<std::invoke_result_t<Work>>>();
    auto future = promise->get_future().share();
    QThreadPool::globalInstance()->start([promise, work = std::move(work)]() {
        promise->set_value(work());
    });
    return future;
}
}  // namespace

// The tool-health warning row: a tool problem, not a finding, so it is
// Info severity and type (it must not sort among real findings) and
// carries the warning flag. Used by the timeout, cancel, failed-to-start,
// output-cap, crash and non-zero-exit paths.
static CheckResult makeToolHealthWarning(const AuditCheck &check,
                                         const QString &message) {
    CheckResult r;
    r.checkId   = check.id;
    r.checkName = check.name;
    r.category  = check.category;
    r.type      = CheckType::Info;
    r.severity  = Severity::Info;
    r.output    = message;
    r.warning   = true;
    return r;
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

AuditDialog::AuditDialog(const QString &projectPath,
                         QWidget *parent,
                         Config *config,
                         const std::optional<AuditProject::Detection> &project)
    : QDialog(parent), m_projectPath(projectPath), m_config(config) {
    const auto checkerInputs = runOnWorker([projectPath]() {
        QStringList inputs;
        if (!AuditScope::workflowFiles(projectPath).isEmpty()) inputs << "workflows";
        if (AuditScope::hasRequirements(projectPath)) inputs << "requirements";
        return inputs;
    });
    setWindowTitle(QStringLiteral("Project Audit — ants-audit v") + ANTS_VERSION);
    setMinimumSize(900, 600);
    resize(1050, 750);

    // ANTS-1242 — frameless + theme-aware TitleBar.
    auto chrome = DialogChrome::install(this,
                                        m_config ? m_config->theme() : QString(),
                                        /*resizable=*/true, QStringLiteral("AuditDialog"));
    m_contentArea = chrome.contentArea;

    m_canonicalProjectPath = QFileInfo(m_projectPath).canonicalFilePath();
    detectProject(project ? *project : AuditProject::detect(m_projectPath));
    m_blameEnabled = m_detectedTypes.contains("Git");

    // The filesystem type from the mount table (e.g. "ext4", "btrfs",
    // "fuseblk", "vfat"). Used by populateChecks() to conditionally skip
    // POSIX-only checks on filesystems that don't enforce them. ANTS-7312 —
    // no `stat` process for the GUI thread to wait on.
    m_projectFsType = QString::fromUtf8(QStorageInfo(m_projectPath).fileSystemType());
    // ANTS-6894 — read once. ANTS-7312 — on a worker, like requestDebtScan;
    // applyPathRules waits for it, bounded by runGit's budget.
    m_gitIgnoredDirs = runOnWorker([root = m_projectPath]() {
        return AuditEngine::gitIgnoredDirs(root);
    });

    loadBaseline();
    loadSuppressions();
    loadAllowlist();
    // 0.6.31 self-learning layer — load the per-rule fire/suppression
    // history from <project>/.audit_cache/audit_rule_quality.json. Tracker
    // writes back on destruction (RAII) so save() is automatic at dialog
    // close.
    m_qualityTracker = std::make_unique<RuleQualityTracker>(m_projectPath);
    m_project.facets += checkerInputs.get();
    populateChecks();
    scaleTimeouts();
    const int userRules = loadUserRules();
    if (userRules > 0)
        m_detectedTypes << QString("User rules: %1").arg(userRules);
    if (!m_pathRules.isEmpty())
        m_detectedTypes << QString("Path rules: %1").arg(m_pathRules.size());
    if (m_skippedUntrustedRules > 0) {
        // Surface the gated-rule count so GUI users who didn't open a
        // terminal see the same signal the qWarning puts on stderr.
        // The tooltip explanation is wired onto the types label where
        // the list is rendered (see buildUI → m_typesLabel).
        m_detectedTypes << QString("Untrusted rules: %1")
                               .arg(m_skippedUntrustedRules);
    }
    buildUI();
    refreshInks();
    // ANTS-6385 — loadBaseline ran before the status label existed.
    if (m_baselineOutdated) m_statusLabel->setFullText(outdatedBaselineText());
}

AuditDialog::~AuditDialog() {
    // ANTS-6539 — closing mid-check deletes the dialog (WA_DeleteOnClose).
    // Left as children, the check and blame processes died in ~QWidget,
    // after the members, and ~QProcess emitted finished into this dialog's
    // slots. Detach them first and let each finish on its own; ~QObject drops
    // this dialog's connections before any of them can signal again.
    // ANTS-7914 — a check's process leads its own group, so it is released
    // the way a finished or cancelled check is: the group gets TERM, then KILL
    // once the leader exits or the grace runs out, without waiting here.
    for (const auto &run : m_running) {
        QProcess *process = run->process;
        releaseCheckRun(*run);
        if (process) process->setParent(nullptr);
    }
    for (QProcess *p : findChildren<QProcess *>(QString(), Qt::FindDirectChildrenOnly)) {
        p->setParent(nullptr);
        auditdialogdetail::releaseProcess(p);
    }
}

// The background the stylesheet in force gives `w`. Not the config's theme:
// an auto-profile can show another one without saving it.
QColor AuditDialog::backgroundOf(QWidget *w) {
    w->ensurePolished();
    return w->palette().color(w->backgroundRole());
}

void AuditDialog::refreshInks() {
    const QColor page = backgroundOf(this);
    m_typesLabel->setText(withReadableInks(m_typesHtml, page));
    const QString muted = readableInk("#888", page).name();
    for (ElidedLabel *label : std::as_const(m_descLabels))
        label->setStyleSheet(QStringLiteral("color: %1;").arg(muted));
    for (auto it = m_sevPills.cbegin(); it != m_sevPills.cend(); ++it) {
        const QString fill = severityColor(it.key());
        it.value()->setStyleSheet(QString(
            "QPushButton { border:1px solid %1; padding:0; "
            "  border-radius:12px; font-size:10px; font-weight:bold; }"
            "QPushButton:checked { background:%1; color:%2; }"
            "QPushButton:!checked { background:transparent; color:%3; border-color:%3; }"
        ).arg(fill, Themes::inkOn(QColor(fill)).name(), muted));
    }
}

void AuditDialog::changeEvent(QEvent *e) {
    QDialog::changeEvent(e);
    // The app's stylesheet changed: a theme switch with this window open.
    if (e->type() != QEvent::StyleChange || !m_typesLabel || !m_debtResults) return;
    // Queued: Qt restyles widgets in no fixed order, so the lists inside may
    // still have the old background, which the text colours are picked against.
    if (std::exchange(m_recolourQueued, true)) return;
    QMetaObject::invokeMethod(this, [this] {
        m_recolourQueued = false;
        refreshInks();
        if (!m_completedResults.isEmpty() && m_runBtn->isEnabled()) renderResults();
        if (!m_debtFindings.isEmpty()) renderDebtResults();
    }, Qt::QueuedConnection);
}

Config &AuditDialog::liveConfig() {
    if (m_config) return *m_config;
    if (!m_ownConfig) m_ownConfig = std::make_unique<Config>();
    return *m_ownConfig;
}

QList<AuditCheck> AuditDialog::checksForTest() const {
    return m_checks;
}

void AuditDialog::requestAiTriageForTest(const QList<CheckResult> &results,
                                         const QString &dedupKey) {
    m_completedResults = results;
    renderResults();   // builds the key lookup a click relies on
    requestAiTriage(dedupKey);
}

QString AuditDialog::claudeReviewHandoffForTest(const QList<CheckResult> &results) {
    m_completedResults = results;
    return claudeReviewHandoff();
}

// Returns false when the project lives on a filesystem that doesn't enforce
// POSIX permission bits (FAT/NTFS/FUSE/SMB/9p). On those mounts the kernel
// typically maps every file to u=rwx,g=rwx,o=rwx, so permission-based
// security checks are meaningless.
bool AuditDialog::isPosixFilesystem() const {
    if (m_projectFsType.isEmpty()) return true;  // detection failed — assume POSIX
    // Every FUSE type: "fuse", "fuseblk", "fuse.sshfs", "fuse.rclone", …
    return !kNonPosixFilesystems.contains(m_projectFsType)
        && !m_projectFsType.startsWith(QLatin1String("fuse"));
}

// ---------------------------------------------------------------------------
// Project detection (languages + frameworks)
// ---------------------------------------------------------------------------

void AuditDialog::detectProject(const AuditProject::Detection &project) {
    // ANTS-7977 — with what the project's own settings add and drop.
    m_project = AuditProject::withOwnerLanguages(project);
    if (!project.skipEre.isEmpty()) m_skipEre = project.skipEre;
    m_reSkipped.setPattern(m_skipEre);
    if (hasPath(QStringLiteral(".git"))) m_detectedTypes << "Git";
    for (const AuditProject::Language &l : m_project.languages)
        m_detectedTypes << AuditProject::displayName(l.name);

    // Lets us pick better tool flags (cppcheck --library=qt) and offer the Qt
    // checks. ANTS-4124 — the predicate audit_run shares, so the two cannot
    // disagree about what a Qt project is.
    if (AuditEngine::projectUsesQt(m_projectPath)
        || m_project.facets.contains(QStringLiteral("qmake")))
        m_detectedTypes << "Qt";

    if (m_project.facets.contains(QStringLiteral("docker"))) m_detectedTypes << "Docker";
    if (m_project.facets.contains(QStringLiteral("terraform"))) m_detectedTypes << "Terraform";
    if (hasPath(QStringLiteral(".github/workflows"))) m_detectedTypes << "GitHub Actions";
    // Kubernetes manifests: by folder name. A *-deployment.yaml glob would
    // match unrelated YAML.
    if (hasPath(QStringLiteral("k8s")) || hasPath(QStringLiteral("kubernetes"))
        || hasPath(QStringLiteral("manifests")))
        m_detectedTypes << "Kubernetes";
}

QString AuditDialog::detectedText() const {
    if (m_detectedTypes.isEmpty()) return QStringLiteral("Unknown");
    QHash<QString, QString> share;
    for (const AuditProject::Language &l : m_project.languages)
        if (l.bytes > 0)
            share.insert(AuditProject::displayName(l.name),
                         l.percent > 0 ? QStringLiteral(" %1%").arg(l.percent)
                                       : QStringLiteral(" <1%"));
    QStringList shown;
    for (const QString &t : m_detectedTypes) shown << t + share.value(t);
    // A cloned project brings its own settings, so what they change is shown.
    const auto named = [](const QStringList &names) {
        QStringList out;
        for (const QString &n : names) out << AuditProject::displayName(n);
        return out.join(QStringLiteral(", "));
    };
    if (!m_project.ownerAdds.isEmpty())
        shown << QStringLiteral("added in project settings: ") + named(m_project.ownerAdds);
    if (!m_project.ownerRemoves.isEmpty())
        shown << QStringLiteral("left out in project settings: ") + named(m_project.ownerRemoves);
    if (m_skipEre != AuditEngine::skippedPathEre())
        shown << QStringLiteral("project settings skip some paths");
    if (!m_project.quietRules.isEmpty())
        shown << QStringLiteral("project settings keep some rules quiet");
    if (m_project.partial)
        shown << QStringLiteral("only the first %1 files read").arg(m_project.fileCount);
    return shown.join(QStringLiteral(", "));
}

bool AuditDialog::hasPath(const QString &relPath) const {
    return QFileInfo::exists(m_projectPath + QLatin1Char('/') + relPath);
}

bool AuditDialog::offer(bool fits, const QString &missing, const QString &checks) {
    if (!fits)
        m_notOffered << QStringLiteral("Not offered: no %1 in this project (%2)")
                            .arg(missing, checks);
    return fits;
}

void AuditDialog::scaleTimeouts() {
    constexpr qint64 kMsPerFile = 500;
    constexpr qint64 kLongestMs = 15 * 60 * 1000;
    static const QStringList kCxx{QStringLiteral("c"), QStringLiteral("c++")};
    static const QHash<QString, QStringList> kReads = {
        {QStringLiteral("C/C++"), kCxx},
        {QStringLiteral("Qt"), kCxx},
        {QStringLiteral("Python"), {QStringLiteral("python")}},
        {QStringLiteral("JavaScript/TypeScript"),
         {QStringLiteral("javascript"), QStringLiteral("typescript")}},
        {QStringLiteral("Rust"), {QStringLiteral("rust")}},
        {QStringLiteral("Go"), {QStringLiteral("go")}},
        {QStringLiteral("Shell"), {QStringLiteral("shell")}},
        {QStringLiteral("Lua"), {QStringLiteral("lua")}},
        {QStringLiteral("Java"), {QStringLiteral("java")}},
        {QStringLiteral("Git"), {}},
    };
    for (AuditCheck &check : m_checks) {
        if (check.light) continue;
        const auto reads = kReads.constFind(check.category);
        const qint64 files = reads == kReads.cend() ? m_project.fileCount
                                                    : m_project.filesIn(*reads);
        check.timeoutMs = std::max(check.timeoutMs,
                                   int(std::min(files * kMsPerFile, kLongestMs)));
    }
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

bool AuditDialog::toolExists(const QString &tool) {
    // ANTS-1286 — delegate to process-lifetime PATH-keyed cache.
    return ToolDetectionEngine::exists(tool);
}

// ANTS-7162 — the ERE addGrepCheck hands grep, unquoted from its single-quoted
// shell word ('\'' is a literal quote). Any other shape gives an invalid
// expression, and the check keeps the whole-line test.
static QRegularExpression grepRegexFor(const QString &shellWord, bool ignoreCase) {
    if (shellWord.size() < 2 || !shellWord.startsWith(QLatin1Char('\''))
        || !shellWord.endsWith(QLatin1Char('\'')))
        return QRegularExpression(QStringLiteral("("));   // invalid on purpose
    QString pattern = shellWord.mid(1, shellWord.size() - 2);
    if (QString(pattern).remove(QStringLiteral("'\\''")).contains(QLatin1Char('\'')))
        return QRegularExpression(QStringLiteral("("));   // more than one word
    pattern.replace(QStringLiteral("'\\''"), QStringLiteral("'"));
    return QRegularExpression(pattern, ignoreCase
        ? QRegularExpression::CaseInsensitiveOption
        : QRegularExpression::NoPatternOption);
}

void AuditDialog::addGrepCheck(const QString &id, const QString &name,
                               const QString &desc, const QString &category,
                               const QString &pattern, CheckType type, Severity sev,
                               bool autoSelect, const OutputFilter &filter,
                               const QStringList &extraGrepArgs,
                               const QString &includeGlobs) {
    QString extra;
    for (const QString &a : extraGrepArgs) extra += " " + a;
    // Order matters: ALL --include flags (the standard source globs plus any
    // caller-supplied extras, which for e.g. `insecure_http` add *.json /
    // *.xml / *.toml) must precede the --exclude=<file> flags. GNU grep 3.12
    // silently disables --include when a file-level --exclude appears first.
    // See the kGrepFileExclSec comment for the regression history.
    const QString cmd =
        "grep -rnI" + kGrepExcl() +
        (includeGlobs.isEmpty() ? kGrepIncludeSource() : includeGlobs) + extra +
        kGrepFileExclSec + " -E " + pattern + " . 2>/dev/null";
    AuditCheck c{id, name, desc, category, cmd, type, sev, filter, autoSelect, true, nullptr};
    c.light = true;
    // A source pattern matched inside a comment or string is noise.
    c.codeLinesOnly = true;
    c.grepRegex = grepRegexFor(pattern, extraGrepArgs.contains(QStringLiteral("-i")));
    // Apply the common-noise filter on top of the caller's excludes.
    if (id != QLatin1String("todo_scan") && id != QLatin1String("conflict_markers")) {
        for (const QString &n : kCommonNoiseExcludes) {
            if (!c.filter.dropIfContains.contains(n))
                c.filter.dropIfContains << n;
        }
        c.filter.dropIfPathContains = kCommonNoisePathExcludes;
    }
    m_checks.append(std::move(c));
}

void AuditDialog::addFindCheck(const QString &id, const QString &name,
                               const QString &desc, const QString &category,
                               const QString &findArgs, CheckType type, Severity sev,
                               bool autoSelect, const OutputFilter &filter) {
    const QString cmd = "find ." + kFindExcl() + " " + findArgs + " 2>/dev/null";
    AuditCheck c{id, name, desc, category, cmd, type, sev, filter, autoSelect, true, nullptr};
    c.light = true;
    m_checks.append(std::move(c));
}

void AuditDialog::addToolCheck(const QString &id, const QString &name,
                               const QString &desc, const QString &category,
                               const QString &tool, const QString &commandTemplate,
                               CheckType type, Severity sev, bool autoSelect,
                               const OutputFilter &filter) {
    const bool ok = toolExists(tool);
    const QString actualDesc = ok ? desc : QString("(%1 not installed)").arg(tool);
    m_checks.append({id, name, actualDesc, category, commandTemplate, type, sev,
                     filter, autoSelect && ok, ok, nullptr});
}

// Filtering and parsing a check's output (applyFilter, parseFindings,
// capFindings, sourceForCheck) live in AuditEngine; handleCheckOutput
// calls them.

// ---------------------------------------------------------------------------
// Comment/string-aware line classification — the single biggest false-
// positive source for grep-style pattern checks. The lexer is
// AuditHygiene::lineHasCode; dropFindingsInCommentsOrStrings below reads the
// files for it.
// ---------------------------------------------------------------------------

QString AuditDialog::resolveProjectPath(const QString &maybeRelative) const {
    return AuditEngine::resolveUnderCanonicalRoot(maybeRelative, m_canonicalProjectPath);
}

void AuditDialog::dropFindingsInCommentsOrStrings(CheckResult &r,
                                                  const AuditCheck &check) const {
    // Only makes sense for checks that produce file:line findings.
    if (r.findings.isEmpty()) return;

    // A run of findings in one file reads it once, not once per finding: a
    // grep check with hundreds of hits in one file re-read and re-decoded it
    // per hit. Only the current file is held, since findings arrive grouped
    // by file and holding every file read let memory grow with the hit count.
    // Scanning arbitrary files on audit is I/O-heavy, so a file over 2 MB is
    // not read and its findings are kept, as code (the safe default).
    // ANTS-7336 — and lexes it once while its findings come in line order:
    // CodeLines resumes where the last one left it.
    QString curPath;
    std::optional<AuditHygiene::CodeLines> curLines;
    bool curReadable = false;
    QList<Finding> kept;
    for (const Finding &f : std::as_const(r.findings)) {
        if (f.file.isEmpty() || !findingHasLine(f.line)) { kept.append(f); continue; }
        // Resolve relative path against the project root. Reject
        // paths that escape the project via `..` or symlink — a
        // user-authored rule could otherwise have us open /etc/passwd
        // here to run the comment/string classifier against it.
        const QString abs = resolveProjectPath(f.file);
        if (abs.isEmpty()) continue;  // traversal or non-existent: drop
        if (abs != curPath) {
            curPath = abs;
            QFile file(abs);
            curReadable = file.open(QIODevice::ReadOnly)
                       && file.size() <= 2LL * 1024 * 1024;
            if (curReadable) curLines.emplace(QString::fromUtf8(file.readAll()), abs);
            else curLines.reset();
        }
        // ANTS-7162 — a code-construct check also asks where on the line
        // the match sits, so one in a trailing comment or a string drops.
        const bool inCode = !curReadable
            || (check.matchInCodeOnly && check.grepRegex.isValid()
                && !check.grepRegex.pattern().isEmpty()
                    ? curLines->matchIsInCode(f.line, check.grepRegex)
                    : curLines->hasCode(f.line));
        if (inCode) kept.append(f);
    }
    r.findings = std::move(kept);
}

// ---------------------------------------------------------------------------
// Inline suppression directives
// ---------------------------------------------------------------------------
//
// Recognises both ants-native markers and the de-facto conventions used by
// every mature tool. A finding is suppressed if any of these appear on the
// finding's line or the line immediately above it (or on any of the first 20
// lines for file-scope markers):
//
//   ants-native (preferred for cross-rule hits):
//     // ants-audit: disable                      — suppress everything on this line
//     // ants-audit: disable=rule-id,other-rule   — targeted
//     // ants-audit: disable-next-line[=rule-id]  — applies to the line below
//     // ants-audit: disable-file[=rule-id]       — file-scope (first 20 lines)
//
//   Passthrough (respect what the upstream tool already honors):
//     clang-tidy      : // NOLINT / NOLINT(rule)
//     clang-tidy prev : // NOLINTNEXTLINE / NOLINTNEXTLINE(rule)
//     cppcheck        : // <the cppcheck suppress token>[=id | [id1,id2]]
//     flake8          : # noqa / noqa: E501
//     bandit          : # nosec / nosec B101
//     semgrep         : # nosemgrep / nosemgrep: rule-id
//     gitleaks        : # gitleaks:allow
//     eslint          : // eslint-disable-line / -next-line [rule]
//     pylint          : # pylint: disable=code
//
// (The cppcheck example line above avoids using the bare "cppcheck-" +
// "suppress" token at the start of a comment so that cppcheck's own
// --inline-suppr parser doesn't mistake this documentation for a real
// suppression directive and emit invalidSuppression.)
//
// Parsing deliberately lenient: we extract the comment body (anything after
// //, /*, #, --, ;, <!--) and check for the tokens anywhere in it.

namespace {

// Strip any common comment-prefix from the start of a line; returns the body
// (or the original string if nothing matches). Also strips the closing `*/`
// or `-->` for block forms.
QString commentBody(const QString &rawLine) {
    QString s = rawLine.trimmed();
    // Order matters — longer tokens first.
    struct Prefix { const char *open; const char *close; };
    static const Prefix kPrefixes[] = {
        {"<!--", "-->"},
        {"/*",   "*/"},
        {"//",   nullptr},
        {"--",   nullptr},   // SQL / Lua / Haskell
        {"#",    nullptr},   // Python / shell / Perl / Ruby / YAML / make
        {";",    nullptr},   // ini / asm
    };
    for (const auto &p : kPrefixes) {
        if (s.startsWith(QLatin1String(p.open))) {
            s = s.mid(int(QLatin1String(p.open).size()));
            if (p.close) {
                const int end = s.lastIndexOf(QLatin1String(p.close));
                if (end >= 0) s = s.left(end);
            }
            return s.trimmed();
        }
    }
    // Fall back: trailing comment on a code line (e.g. `x = 1; // ...`).
    // Handle `//` and `#` and ` -- ` (SQL) specifically.
    int pos = s.indexOf("//");
    if (pos < 0) pos = s.indexOf(" #");
    if (pos < 0) pos = s.indexOf(" -- ");
    // ANTS-1647 — hoist the literal pattern out of the per-call path.
    static const QRegularExpression reLeadComment(R"(^[/#\s-]+)");
    if (pos >= 0) return s.mid(pos).replace(reLeadComment, "").trimmed();
    return {};
}

} // namespace

bool AuditDialog::inlineSuppressed(const Finding &f) const {
    if (f.file.isEmpty() || !findingHasLine(f.line)) return false;
    // Path-traversal guard: a finding whose `file` is `../../etc/hosts`
    // must not cause us to read /etc/hosts looking for suppression
    // markers.
    const QString abs = resolveProjectPath(f.file);
    if (abs.isEmpty()) return false;
    const QStringList lines = m_fileLineCache.lines(abs);
    if (lines.isEmpty()) return false;

    // 1. file-scope: scan first 20 lines for disable-file markers.
    const int fileHeaderEnd = std::min<int>(20, lines.size());
    for (int i = 0; i < fileHeaderEnd; ++i) {
        const QString body = commentBody(lines[i]);
        if (body.contains("ants-audit:", Qt::CaseInsensitive) &&
            body.contains("disable-file", Qt::CaseInsensitive)) {
            if (AuditEngine::commentSuppresses(body, f.checkId)) return true;
        }
    }

    // 2. same-line: a trailing comment on the finding's line.
    const int lineIdx = f.line - 1;
    if (lineIdx >= 0 && lineIdx < lines.size()) {
        const QString body = commentBody(lines[lineIdx]);
        if (!body.isEmpty() && AuditEngine::commentSuppresses(body, f.checkId)) return true;
    }

    // 3. previous-line: disable-next-line / NOLINTNEXTLINE / eslint-disable-next-line,
    //    and (ANTS-6382) a cppcheck-suppress or nosemgrep line above.
    const int prevIdx = f.line - 2;
    if (prevIdx >= 0 && prevIdx < lines.size()) {
        const QString &raw = lines[prevIdx];
        if (AuditEngine::lineAboveSuppresses(raw, commentBody(raw), f.checkId)) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Generated-file and audit-artifact detection & glob handling
// ---------------------------------------------------------------------------

bool AuditDialog::isGeneratedOrAuditArtifact(const QString &path) {
    if (path.isEmpty()) return false;
    const QString base = QFileInfo(path).fileName();

    // Generated source by file name — moc/uic/rcc, protobuf, flex/bison,
    // shader byte arrays, `*_generated.*` (ANTS-4120: the one shared list).
    if (CodeWalk::isGeneratedSource(base)) return true;

    // /generated/ directory anywhere in the path
    if (path.contains("/generated/", Qt::CaseInsensitive)) return true;
    if (path.contains("/__generated__/", Qt::CaseInsensitive)) return true;

    // Build dirs (defensive; populateChecks already excludes these)
    if (path.contains("/build/") || path.contains("/build-"))  return true;
    if (path.contains("/CMakeFiles/")) return true;

    // Prior in-app audit artifacts — gitleaks flags the high-entropy
    // SHA-256 dedup keys stored in AUTOMATED_AUDIT_REPORT_*.json as
    // credentials, and the audit self-test re-fires on its own rule
    // catalogue when scanning `.audit_cache/baseline.json` or
    // `audit_rule_quality.json`. These are our own outputs; auditing
    // them is circular and produces the "19 of 23 gitleaks hits are
    // our own dedup hashes" noise pattern documented in the 10th
    // audit (2026-04-19). Scoped here rather than as a per-project
    // path_rule so the skip ships built-in and doesn't require every
    // project to author the rule.
    static const QRegularExpression reAuditReport(
        R"(^(?:.*/)?(?:docs/)?AUTOMATED_AUDIT_REPORT[_\-][^/]*\.(?:json|md|html|txt)$)",
        QRegularExpression::CaseInsensitiveOption);
    if (reAuditReport.match(path).hasMatch()) return true;
    if (base == "audit_rule_quality.json")   return true;
    static const QString kCacheSegment =
        QStringLiteral("/") + QLatin1String(AuditCacheDir::kName) + QLatin1Char('/');
    if (path.contains(kCacheSegment))         return true;

    // Audit self-test fixtures — `bad.*` files are intentional trip-wires
    // for the project's own regex rule suite (every file carries an
    // `@expect <rule-id>` marker). Letting third-party tools (gitleaks
    // in particular) flag them as real findings floods the UI with
    // "secrets" that are hand-crafted test payloads. `good.*` files are
    // the negative case for the same suite and contain no real source
    // code we'd want audited. Scoped to path segments so a project
    // named "audit_fixtures" wouldn't false-match.
    if (path.contains("/audit_fixtures/")) return true;

    return false;
}

// ANTS-3615 — body moved to AuditEngine so the headless audit_run path
// compiles allowlist globs identically. Kept as a thin delegate: the
// path-rule call-sites below and the feature tests both key on this name.
QRegularExpression AuditDialog::globToRegex(const QString &glob) {
    return AuditEngine::globToRegex(glob);
}

bool AuditDialog::applyPathRules(Finding &f) const {
    if (f.file.isEmpty()) return true;

    // Generated-file skip is absolute — happens before user overrides.
    if (isGeneratedOrAuditArtifact(f.file)) return false;

    // ANTS-1271 — path-rule globs are project-relative (globToRegex of e.g.
    // "tests/audit_fixtures/**" → "^tests/audit_fixtures/.*$"). Scanners that
    // emit absolute paths (clang-tidy, semgrep, mypy on cross-cwd inputs)
    // produce f.file == "/home/.../proj/tests/…", which never matches such a
    // rule. Match against a project-relative form so the rule applies no
    // matter how the upstream tool spelled the path. Findings outside the
    // project root keep their absolute path (those rules shouldn't apply).
    QString relFile = f.file;
    if (!m_projectPath.isEmpty()) {
        const QString prefix = m_projectPath.endsWith(QLatin1Char('/'))
            ? m_projectPath : m_projectPath + QLatin1Char('/');
        if (relFile.startsWith(prefix))
            relFile = relFile.mid(prefix.size());
    }
    // ANTS-6894 — a folder git ignores (local tool copies, caches) is not
    // the project's code, whatever its name.
    if (AuditEngine::inIgnoredDir(relFile, m_gitIgnoredDirs.get())) return false;
    // ANTS-7975 — a whole-folder tool that takes no skip list (mypy, ruff,
    // clippy) still reports on third-party and generated files.
    if (m_reSkipped.match(relFile).hasMatch()) return false;

    for (const PathRule &rule : m_pathRules) {
        if (!rule.compiled.match(relFile).hasMatch()) continue;

        if (rule.skipRules.contains(f.checkId)) return false;
        if (rule.skip) return false;

        if (rule.severityShift != 0) {
            int s = static_cast<int>(f.severity) + rule.severityShift;
            s = std::clamp(s, 0, 4);
            f.severity = static_cast<Severity>(s);
        }
        // Keep evaluating — later rules can further tune severity.
    }
    return true;
}

// ---------------------------------------------------------------------------
// Code-snippet reader — ±radius lines around the finding line
// ---------------------------------------------------------------------------

QString AuditDialog::readSnippet(const QString &absPath, int line, int radius,
                                  int *startLineOut) const {
    if (absPath.isEmpty() || line <= 0) return {};
    const QStringList lines = m_fileLineCache.lines(absPath);
    if (lines.isEmpty()) return {};

    const int lineIdx = line - 1;
    const int begin = std::max<int>(0, lineIdx - radius);
    const int end   = std::min<int>(lines.size() - 1, lineIdx + radius);
    if (startLineOut) *startLineOut = begin + 1;

    QStringList out;
    out.reserve(end - begin + 1);
    for (int i = begin; i <= end; ++i) out.append(lines[i]);
    return out.join('\n');
}

// ---------------------------------------------------------------------------
// Git blame enrichment — per (file, line) cached
// ---------------------------------------------------------------------------

// ANTS-5040 — the cache half of blame enrichment. True when there is nothing
// to ask git for: blame is off, the finding has no usable location, or the
// line is cached (an empty entry records a blame that failed).
bool AuditDialog::applyCachedBlame(Finding &f) const {
    if (!m_blameEnabled) return true;
    if (f.file.isEmpty() || !findingHasLine(f.line)) return true;
    // ANTS-2003 — f.file is scanner-supplied. The `--` separator in
    // startQueuedBlame() already stops argv-injection, but refuse an absolute
    // path or a `..` traversal so `git blame` can never be pointed outside the
    // project tree.
    if (QDir::isAbsolutePath(f.file) ||
        f.file.split(QLatin1Char('/')).contains(QStringLiteral("..")))
        return true;
    const auto it = m_blameCache.constFind(blameKey(f.file, f.line));
    if (it == m_blameCache.constEnd()) return false;
    f.blameAuthor = it->author;
    f.blameDate   = it->date;
    f.blameSha    = it->sha;
    return true;
}

QString AuditDialog::blameKey(const QString &file, int line) {
    return file + QLatin1Char(':') + QString::number(line);
}

// ANTS-5040 — one `git blame --line-porcelain` per file, a few at a time,
// never waited on. A finished job caches every line it was asked about (an
// empty entry where git gave none, so no line is asked twice), and the last
// one re-renders to apply them. Mid-run it does not: the run's own final
// render applies the cache.
void AuditDialog::startQueuedBlame() {
    constexpr int kMaxBlameJobs = 4;
    constexpr int kBlameTimeoutMs = 30000;
    while (m_blameInFlight < kMaxBlameJobs) {
        // ANTS-5217 — a const iterator checked against constEnd(). begin()
        // detaches, and GCC then warned -Wnull-dereference on key() because it
        // could not tie the node to the isEmpty() check.
        const auto next = m_blameQueue.constBegin();
        if (next == m_blameQueue.constEnd()) break;
        const QString file = next.key();  // NOLINT(performance-unnecessary-copy-initialization): erased below
        QList<int> lines = next.value().values();
        m_blameQueue.erase(next);
        std::sort(lines.begin(), lines.end());

        QStringList args{QStringLiteral("blame"), QStringLiteral("--line-porcelain")};
        for (int line : std::as_const(lines))
            args << QStringLiteral("-L") << QStringLiteral("%1,%1").arg(line);
        // ANTS-6621 — no revision: findings carry working-tree line numbers,
        // so git blames the working tree.
        args << QStringLiteral("--") << file;

        auto *git = new QProcess(this);
        git->setWorkingDirectory(m_projectPath);
        ++m_blameInFlight;
        for (int line : std::as_const(lines)) m_blameInFlightLines.insert(blameKey(file, line));
        const quint64 generation = m_blameGeneration;
        auto done = [this, git, file, lines, generation](bool ok) {
            const QHash<int, BlameEntry> parsed =
                ok ? GitBlame::parseLinePorcelain(git->readAllStandardOutput())
                   : QHash<int, BlameEntry>{};
            for (int line : lines) {
                const QString key = blameKey(file, line);
                m_blameInFlightLines.remove(key);
                if (generation == m_blameGeneration)   // ANTS-6982
                    m_blameCache.insert(key, parsed.value(line));
            }
            git->deleteLater();
            --m_blameInFlight;
            startQueuedBlame();
            if (m_blameInFlight == 0 && m_blameQueue.isEmpty() &&
                m_runBtn->isEnabled() && !m_completedResults.isEmpty())
                renderResults();
        };
        connect(git, &QProcess::finished, this,
                [done](int code, QProcess::ExitStatus st) {
                    done(st == QProcess::NormalExit && code == 0);
                });
        connect(git, &QProcess::errorOccurred, this,
                [done](QProcess::ProcessError e) {
                    if (e == QProcess::FailedToStart) done(false);
                });
        QTimer::singleShot(kBlameTimeoutMs, git, [git] { git->kill(); });
        HostExec::start(*git, QStringLiteral("git"), args);
    }
}

// ---------------------------------------------------------------------------
// Confidence score — replaces the binary `highConfidence` ★
// ---------------------------------------------------------------------------
//
// ANTS-1262 — the weighted-sum logic moved to AuditEngine::computeConfidence
// (pure data-transform, no widget state) so non-GUI consumers can score a
// finding without linking Qt6::Widgets. This static method forwards so the
// existing call-sites + the public static surface are unchanged.

int AuditDialog::computeConfidence(const Finding &f) {
    return AuditEngine::computeConfidence(f);
}

// ---------------------------------------------------------------------------
// Audit state files
// ---------------------------------------------------------------------------

QString AuditDialog::suppressionPath() const {
    return m_projectPath + "/.audit_suppress";
}

using AuditEngine::readAuditStateFile;

// ---------------------------------------------------------------------------
// User-defined rule loader — <project>/audit_rules.json
// ---------------------------------------------------------------------------
//
// Schema is a thin translation of the AuditCheck struct to JSON so users
// can add project-specific checks (or tune existing ones by overriding the
// hardcoded id) without rebuilding. Rules load after populateChecks() so
// hardcoded checks remain the baseline; user rules only augment.
//
// The loader is permissive — missing fields get sensible defaults, unknown
// fields are ignored. Tool commands are NOT sandboxed (they run through
// /bin/bash like every other check), so audit_rules.json is a trust
// boundary. This is a local dev tool, so we treat it like .gitattributes
// or .git/hooks — your repo, your rules.
QString AuditDialog::userRulesPath() const {
    return m_projectPath + "/audit_rules.json";
}

int AuditDialog::loadUserRules() {
    m_skippedUntrustedRules = 0;
    QByteArray rulesBytes;
    if (!readAuditStateFile(userRulesPath(), &rulesBytes)) return 0;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(rulesBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        qWarning("audit_rules.json: %s", qPrintable(err.errorString()));
        return 0;
    }
    const QJsonArray rules = doc.object().value("rules").toArray();

    // Enum string decoders — match severityLabel / typeLabel lowercase.
    auto parseSeverity = [](const QString &s) -> Severity {
        const QString v = s.toLower();
        if (v == "blocker")  return Severity::Blocker;
        if (v == "critical") return Severity::Critical;
        if (v == "major")    return Severity::Major;
        if (v == "minor")    return Severity::Minor;
        return Severity::Info;
    };
    auto parseType = [](const QString &s) -> CheckType {
        const QString v = s.toLower();
        if (v == "smell" || v == "code_smell" || v == "codesmell") return CheckType::CodeSmell;
        if (v == "bug")      return CheckType::Bug;
        if (v == "hotspot")  return CheckType::Hotspot;
        if (v == "vuln" || v == "vulnerability") return CheckType::Vulnerability;
        return CheckType::Info;
    };

    // Load `path_rules[]` first so count-based reporting reflects both axes.
    const QJsonArray pathRules = doc.object().value("path_rules").toArray();
    m_pathRules.clear();
    for (const QJsonValue &v : pathRules) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        const QString glob = o.value("glob").toString();
        if (glob.isEmpty()) continue;
        PathRule pr;
        pr.glob          = glob;
        pr.compiled      = globToRegex(glob);
        pr.skip          = o.value("skip").toBool(false);
        pr.severityShift = o.value("severity_shift").toInt(0);
        const QJsonArray sr = o.value("skip_rules").toArray();
        for (const QJsonValue &x : sr) pr.skipRules << x.toString();
        m_pathRules.append(pr);
    }

    // Rule packs carrying a `command` field bash-exec that string verbatim.
    // A cloned-but-untrusted repo can plant a hostile audit_rules.json and
    // run arbitrary code the moment the user opens the Audit dialog. 0.7.13
    // scopes trust per-project-and-per-hash (see Config::isAuditRulePackTrusted):
    // trusting one project doesn't extend to others, and any rule-pack edit
    // invalidates trust so a silent post-trust modification is re-prompted.
    // Env-var `ANTS_AUDIT_TRUST_UNSAFE=1` remains an escape hatch for CI
    // that can't round-trip through the persisted store.
    // ANTS-2003 — reuse the live m_config so a rule-pack trusted mid-session
    // (in-memory, not yet flushed to disk) is honoured. A fresh Config would
    // re-read the on-disk store and wrongly deny the just-trusted pack.
    Config &cfg = liveConfig();
    const bool commandRulesTrusted =
        (qEnvironmentVariable("ANTS_AUDIT_TRUST_UNSAFE") == "1")
        || cfg.isAuditRulePackTrusted(m_projectPath, rulesBytes);

    int loaded = 0;
    for (const QJsonValue &v : rules) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        const QString id = o.value("id").toString();
        if (id.isEmpty()) continue;

        AuditCheck c;
        c.id          = id;
        c.name        = o.value("name").toString(id);
        c.description = o.value("description").toString();
        c.category    = o.value("category").toString("User");
        c.command     = o.value("command").toString();
        if (c.command.isEmpty()) continue;   // command is required

        // If the rule carries a `command` field and the user hasn't
        // trusted this rule-pack for this project, skip it rather than
        // execute an untrusted shell string. Counts get surfaced below.
        if (!commandRulesTrusted) {
            ++m_skippedUntrustedRules;
            continue;
        }
        c.type        = parseType(o.value("type").toString("info"));
        c.severity    = parseSeverity(o.value("severity").toString("minor"));
        c.autoSelect  = o.value("auto_select").toBool(false);
        c.available   = true;

        // Filter block.
        const QJsonArray drop = o.value("drop_if_contains").toArray();
        for (const QJsonValue &x : drop) c.filter.dropIfContains << x.toString();
        const QJsonArray keep = o.value("keep_only_if_contains").toArray();
        for (const QJsonValue &x : keep) c.filter.keepOnlyIfContains << x.toString();
        c.filter.dropIfMatches = o.value("drop_if_matches").toString();
        c.filter.maxLines = o.value("max_lines").toInt(100);

        // If a rule with this id was already added by populateChecks() we
        // replace it — user rules win. Otherwise append.
        bool replaced = false;
        for (int i = 0; i < m_checks.size(); ++i) {
            if (m_checks[i].id == id) {
                c.codeLinesOnly = m_checks[i].codeLinesOnly;
                m_checks[i] = c;
                replaced = true;
                break;
            }
        }
        if (!replaced) m_checks.append(c);
        ++loaded;
    }

    if (m_skippedUntrustedRules > 0) {
        // Mirrored on the dialog's types badge (see AuditDialog ctor);
        // the stderr copy exists for headless / CI invocations where
        // the GUI badge isn't visible.
        qWarning("audit_rules.json: skipped %d rule(s) with `command` "
                 "fields — this project's rule pack is not trusted. "
                 "Export ANTS_AUDIT_TRUST_UNSAFE=1 or call "
                 "Config::trustAuditRulePack() to opt in; editing the "
                 "rule pack re-invalidates trust.",
                 m_skippedUntrustedRules);
    }

    return loaded;
}

// ---------------------------------------------------------------------------
// External-tool calibration — wire project-local suppression configs into
// the tool invocations so each scanner doesn't re-flag findings the project
// has already accepted. Origin: RetroDB audit-hygiene report 2026-04-21.
// ---------------------------------------------------------------------------

// Parse `.semgrep.yml`'s header block:
//
//     # Excluded upstream rules
//     # -----------------------
//     #   rule.id.one
//     #     Anchor: ...
//     #   rule.id.two
//     ...
//     # RetroDB-specific custom rules
//
// Rule IDs are the comment lines inside that block that begin with `#   `
// followed by a dotted identifier (two or more dot-separated segments). The
// heuristic matches the literal shell awk-based extractor RetroDB's own
// `.semgrep.yml` header documents.
QString AuditDialog::semgrepExcludeFlags() const {
    QFile f(m_projectPath + "/.semgrep.yml");
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    // ANTS-2005 — cap the config read (1 MiB); a pathological file must not
    // be slurped whole into memory.
    const QString text = QString::fromUtf8(f.read(1 << 20));
    f.close();

    const QStringList rules = AuditHygiene::parseSemgrepExcludeRules(text);
    if (rules.isEmpty()) return {};
    QString flags;
    for (const QString &r : std::as_const(rules))
        flags += " --exclude-rule " + r;
    return flags;
}

// Parse `pyproject.toml`'s ruff `ignore` array for `S<nnn>`
// codes and emit `--skip B<nnn>,B<mmm>,...` for bandit. Ruff's `S` family
// mirrors bandit's `B` family 1:1, so the mapping is lexical.
//
// Deliberately a lightweight text scan rather than a full TOML parse:
// (1) Qt has no built-in TOML reader and we'd otherwise pull in a dep;
// (2) the shape we care about is a flat list of string literals; (3) if the
// user's pyproject.toml is non-standard enough to defeat this, they can
// fall back to path rules or the allowlist.
QString AuditDialog::banditSkipFlags() const {
    QFile f(m_projectPath + "/pyproject.toml");
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    // ANTS-2005 — cap the config read (1 MiB); a pathological file must not
    // be slurped whole into memory.
    const QString text = QString::fromUtf8(f.read(1 << 20));
    f.close();
    const QStringList bCodes = AuditHygiene::parseBanditSkipCodes(text);
    if (bCodes.isEmpty()) return {};
    return " --skip " + bCodes.join(",");
}

// ---------------------------------------------------------------------------
// Project-local grep-rule allowlist (.audit_allowlist.json)
// ---------------------------------------------------------------------------

// ANTS-3615 — loader + matcher moved to AuditEngine (Qt6::Core-only) so the
// headless `audit_run` path applies the same `.audit_allowlist.json` filter.
// These stay as the dialog's entry points; the logic has one home now.
void AuditDialog::loadAllowlist() {
    m_allowlist = AuditEngine::loadAllowlist(
        m_projectPath + "/.audit_allowlist.json");
}

bool AuditDialog::allowlisted(const Finding &f) const {
    return AuditEngine::allowlisted(m_allowlist, f.checkId, f.file, f.message);
}

// ANTS-1257 v2 — append one allowlist entry matching `f` and reload. The
// entry's triple is (rule = checkId, path_glob = exact file, line_regex =
// escaped message) so loadAllowlist()/allowlisted() drops exactly this
// finding (and others sharing all three) on the next run. INV-13.
bool AuditDialog::appendAllowlistEntry(const Finding &f, const QString &reason) {
    // Escape the message so it matches literally; an empty message falls
    // back to ".*" (allow this rule on this file regardless of message).
    using AuditEngine::AllowlistAdd;
    const AllowlistAdd added = AuditEngine::addAllowlistEntry(
        m_projectPath + "/.audit_allowlist.json",
        f.checkId.isEmpty() ? QStringLiteral("unknown") : f.checkId,
        f.file.isEmpty() ? QStringLiteral("*") : f.file,
        f.message.isEmpty() ? QStringLiteral(".*")
                            : QRegularExpression::escape(f.message.left(200)),
        reason);
    if (added != AllowlistAdd::Added && added != AllowlistAdd::AlreadyThere) return false;

    loadAllowlist();   // refresh so the running session also hides it on re-render
    return true;
}

// ANTS-5084 — one file named with different leading directories: equal, or
// the longer path ends with "/" + the shorter. A bare suffix matched a
// changed "foo.cpp" to "src/barfoo.cpp".
static bool pathSuffixMatches(const QString &a, const QString &b) {
    if (a.isEmpty() || b.isEmpty()) return false;
    if (a.size() == b.size()) return a == b;
    const QString &longer  = a.size() > b.size() ? a : b;
    const QString &shorter = a.size() > b.size() ? b : a;
    return longer.endsWith(shorter)
        && longer.at(longer.size() - shorter.size() - 1) == QLatin1Char('/');
}

static QString fileNameOf(const QString &path) {
    return path.mid(path.lastIndexOf(QLatin1Char('/')) + 1);
}

QHash<QString, QStringList> AuditDialog::indexByFileName(
    const QHash<QString, QSet<int>> &recentLines) {
    QHash<QString, QStringList> byName;
    for (auto it = recentLines.constBegin(); it != recentLines.constEnd(); ++it)
        byName[fileNameOf(it.key())].append(it.key());
    return byName;
}

// ANTS-1257 v2 — INV-11 "Since baseline" predicate. Pure + static.
bool AuditDialog::visibleSinceBaseline(
    const Finding &f,
    const QHash<QString, QSet<int>> &recentLines,
    const QSet<QString> &baselineFingerprints,
    const QHash<QString, QStringList> *byFileName) {
    // Baseline half: drop findings already present in the saved baseline.
    if (baselineFingerprints.contains(f.dedupKey)) return false;
    // Recent half: unfiled findings always pass; filed findings must sit on
    // a changed line. Match by exact path, then by path-suffix (scanner
    // output and git diff may disagree on the relative prefix).
    if (f.file.isEmpty() || !findingHasLine(f.line)) return true;
    const auto exact = recentLines.constFind(f.file);
    if (exact != recentLines.constEnd()) return exact->contains(f.line);
    if (byFileName) {
        // Paths that suffix-match end in the same file name.
        for (const QString &key : byFileName->value(fileNameOf(f.file)))
            if (pathSuffixMatches(f.file, key))
                return recentLines.constFind(key)->contains(f.line);
        return false;
    }
    for (auto it = recentLines.constBegin(); it != recentLines.constEnd(); ++it)
        if (pathSuffixMatches(f.file, it.key()))
            return it->contains(f.line);
    return false;   // file not in the changed set
}

bool AuditDialog::passesSinceBaselineFilter(const Finding &f) const {
    if (!findingIsNew(f)) return false;
    if (!m_recentScopeError.isEmpty())
        return !m_baselineFingerprints.contains(f.dedupKey);
    return visibleSinceBaseline(f, m_recentLines, m_baselineFingerprints,
                                &m_recentLinesByName);
}

void AuditDialog::setRecentLines(QHash<QString, QSet<int>> lines) {
    m_recentLines = std::move(lines);
    m_recentLinesByName = indexByFileName(m_recentLines);
}

bool AuditDialog::inBaselineView(const Finding &f) const {
    if (m_sinceBaseline) return passesSinceBaselineFilter(f);
    return !m_showNewOnly || findingIsNew(f);
}

AuditDialog::FindingFilter AuditDialog::findingFilter(const Finding &f) const {
    if (m_filterMemoOn) {
        const auto it = m_filterMemo.constFind(&f);
        if (it != m_filterMemo.constEnd()) return *it;
    }
    FindingFilter ff;
    ff.suppressed = isSuppressed(f);
    ff.shown = !ff.suppressed && inBaselineView(f);
    if (m_filterMemoOn) m_filterMemo.insert(&f, ff);
    return ff;
}

bool AuditDialog::isFindingVisible(const Finding &f) const {
    if (!findingFilter(f).shown) return false;
    if (!m_activeSeverities.contains(static_cast<int>(f.severity))) return false;
    if (m_textFilter.isEmpty()) return true;
    const QString hay = (f.file + " " + f.message + " " +
                         f.checkId + " " + f.blameAuthor).toLower();
    return hay.contains(m_textFilter);
}

namespace {
// ANTS-1257 — a finding at or above this confidence is actionable. The
// fold button's tooltip and its empty-state message quote it.
constexpr int kActionableConfidence = 70;
}  // namespace

// ANTS-1257 v2 — the visible findings that are actionable:
// aiVerdict == TRUE_POSITIVE OR confidence >= kActionableConfidence.
void AuditDialog::forEachActionable(const std::function<void(const Finding &)> &visit) const {
    for (const auto &r : m_completedResults) {
        if (r.warning) continue;
        for (const Finding &f : r.findings) {
            if (!isFindingVisible(f)) continue;
            if (f.aiVerdict == QStringLiteral("TRUE_POSITIVE")
                || f.confidence >= kActionableConfidence)
                visit(f);
        }
    }
}

QList<Finding> AuditDialog::actionableFindings() const {
    QList<Finding> out;
    forEachActionable([&out](const Finding &f) { out.append(f); });
    return out;
}

int AuditDialog::actionableCount() const {
    int n = 0;
    forEachActionable([&n](const Finding &) { ++n; });
    return n;
}

// ANTS-1257 v2 — fold orchestration. INV-14: allocateIds once, template
// once, insertBlock once. Returns false (no write) on a zero count, id-alloc
// failure, or heading-not-found; *busy says the lock was held throughout.
bool AuditDialog::foldIntoRoadmap(const QString &projectPath, int count,
                                  const QString &releaseHeading, const FoldBlock &block,
                                  bool *busy) {
    *busy = false;
    if (count <= 0 || releaseHeading.isEmpty()) return false;

    // Pre-flight: confirm the heading exists before allocating IDs.
    // allocateIds bumps .roadmap-counter atomically (crash-safety), so a
    // doomed insert against a wrong heading would otherwise leak the
    // reserved IDs on every misclick.
    const QString needle = trimmedHeading(releaseHeading);
    if (!roadmapHeadingExists(projectPath, needle)) return false;

    // ANTS-5102 — ~1 s lock wait.
    const QList<int> ids = RoadmapFoldIn::allocateIds(
        projectPath, count, RoadmapFoldIn::LockWait::Interactive, busy);
    if (ids.size() != count) return false;   // alloc failed

    // ANTS-3497 — the project's own sniffed prefix, not ANTS.
    return RoadmapFoldIn::insertBlock(projectPath, needle,
                                      block(ids, RoadmapFoldIn::sniffIdPrefix(projectPath)),
                                      RoadmapFoldIn::LockWait::Interactive, busy);
}

AuditDialog::FoldBlock AuditDialog::auditFoldBlock(QList<Finding> actionable) {
    return [actionable = std::move(actionable),
            date = QDate::currentDate().toString(Qt::ISODate)](
               const QList<int> &ids, const QString &prefix) {
        return AuditEngine::templateRoadmapFoldInBlock(actionable, ids, date, prefix);
    };
}

bool AuditDialog::foldFindingsIntoRoadmap(const QList<Finding> &actionable,
                                          const QString &releaseHeading) {
    return foldIntoRoadmap(m_projectPath, int(actionable.size()), releaseHeading,
                           auditFoldBlock(actionable), &m_foldBusy);
}

void AuditDialog::startRoadmapFold(int count, const QString &releaseHeading,
                                   FoldBlock block, std::function<void(bool ok)> done) {
    if (m_roadmapFoldInFlight) {
        // This dialog's own fold holds the roadmap: a retry once it ends works.
        m_foldBusy = true;
        done(false);
        emit roadmapFoldFinished(false);
        return;
    }
    m_roadmapFoldInFlight = true;
    struct Result { bool ok = false; bool busy = false; };
    auto result = std::make_shared<Result>();
    QThread *worker = QThread::create(
        [result, path = m_projectPath, count, releaseHeading, block = std::move(block)]() {
            result->ok = foldIntoRoadmap(path, count, releaseHeading, block, &result->busy);
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &QThread::finished, this, [this, result, done = std::move(done)]() {
        m_roadmapFoldInFlight = false;
        m_foldBusy = result->busy;
        done(result->ok);
        emit roadmapFoldFinished(result->ok);
    }, Qt::QueuedConnection);
    startWaitedForAtQuit(worker);
}

QString AuditDialog::foldBusyText() {
    return QStringLiteral("Roadmap busy — another fold-in is writing it. "
                          "Try again.");
}

void AuditDialog::refreshFoldRoadmapButton() {
    if (!m_foldRoadmapBtn) return;
    const int n = actionableCount();
    m_foldRoadmapBtn->setEnabled(n > 0);
    m_foldRoadmapBtn->setText(n > 0
        ? QString("🌳 Fold actionable (%1)").arg(n)
        : QStringLiteral("🌳 Fold actionable"));
}

void AuditDialog::onFoldRoadmapClicked() {
    const QList<Finding> actionable = actionableFindings();
    if (actionable.isEmpty()) {
        QMessageBox::information(this, "Fold into ROADMAP",
            QStringLiteral("No actionable findings (none are AI-confirmed "
                           "TRUE_POSITIVE or confidence ≥ %1).")
                .arg(kActionableConfidence));
        return;
    }

    QString heading = RoadmapFoldIn::findActiveReleaseHeading(m_projectPath);

    bool ok = false;
    heading = QInputDialog::getText(this, "Fold actionable into ROADMAP",
        QString("Insert %1 finding%2 as a new\n"
                "  ### 🔍 Audit fold-in (%3)\n"
                "subsection immediately after this ROADMAP heading "
                "(edit if wrong):")
            .arg(actionable.size())
            .arg(actionable.size() == 1 ? "" : "s")
            .arg(QDate::currentDate().toString(Qt::ISODate)),
        QLineEdit::Normal, heading, &ok);
    if (!ok || heading.trimmed().isEmpty()) return;

    // ANTS-7340 — the write runs on a worker; the result arrives below.
    const QString trimmed = heading.trimmed();
    const qsizetype n = actionable.size();
    startRoadmapFold(int(n), trimmed, auditFoldBlock(actionable),
                     [this, n, trimmed](bool written) {
        if (written) {
            if (m_statusLabel)
                m_statusLabel->setFullText(QString("Folded %1 finding%2 into ROADMAP.md")
                                               .arg(n)
                                               .arg(n == 1 ? "" : "s"));
            return;
        }
        QMessageBox::warning(this, "Fold into ROADMAP", m_foldBusy
            ? foldBusyText()
            : QString("Could not insert the fold-in block.\n\n"
                      "Check that the heading exists verbatim in ROADMAP.md:\n  %1")
                  .arg(trimmed));
    });
}

void AuditDialog::onSinceBaselineToggled(bool on) {
    m_sinceBaseline = on;
    // Recompute the changed-line sets so the pill works even when the run
    // wasn't recent-scoped. Off → leave them (the predicate is gated on
    // m_sinceBaseline, so stale data is inert).
    const auto render = [this]() {
        if (!m_completedResults.isEmpty()) renderResults();
    };
    if (!on) {
        render();
        return;
    }
    // ANTS-5084 — git runs on a worker; render now (the filter stands down
    // while it reads) and again when the sets arrive.
    requestRecentChangeSets(/*includeLines=*/true, render);
    render();
}

// ---------------------------------------------------------------------------
// ANTS-1259 — Debt Sweep tab
// ---------------------------------------------------------------------------

bool AuditDialog::roadmapHeadingExists(const QString &projectPath,
                                       const QString &heading) {
    const QString needle = trimmedHeading(heading);
    QFile rf(projectPath + "/ROADMAP.md");
    if (!rf.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    const QStringList lines = QString::fromUtf8(rf.readAll()).split(QChar('\n'));
    rf.close();
    for (const QString &ln : lines)
        if (ln == needle) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Result consolidation, suppressions and regex hardening
// ---------------------------------------------------------------------------

// Collapse mypy "Library stubs not installed" findings into a single Info
// entry listing the packages to install. Bulk-installing is deterministic
// and the stub-install nag doesn't need to consume 20 finding slots.
void AuditDialog::consolidateMypyStubHints(CheckResult &r) {
    // ANTS-1343 — body lifted to AuditEngine so the consolidator can
    // run in non-GUI contexts (test bundles, future CLI) and so the
    // pre-collapse-count authoring is co-located with the data shape.
    AuditEngine::consolidateMypyStubHints(r);
}

void AuditDialog::loadSuppressions() {
    m_suppressedKeys.clear();
    m_suppressionReasons.clear();

    // ANTS-1708 — drift-resilient learned-FP ledger, loaded alongside the
    // line-grain .audit_suppress. Keyed by content fingerprint so a learned
    // false positive stays hidden after edits shift its line number.
    m_learnedFps = ants::auditfp::Ledger::load(m_projectPath);

    QByteArray suppressBytes;
    if (!readAuditStateFile(suppressionPath(), &suppressBytes)) return;
    const QStringList lines = QString::fromUtf8(suppressBytes).split('\n', Qt::SkipEmptyParts);
    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;

        // v2 (JSONL): `{"key": "...", "rule": "...", ...}`
        if (line.startsWith('{')) {
            const QJsonDocument doc = QJsonDocument::fromJson(line.toUtf8());
            if (doc.isObject()) {
                const QJsonObject o = doc.object();
                const QString key = o.value("key").toString();
                if (!key.isEmpty()) {
                    m_suppressedKeys.insert(key, o.value("context").toString());
                    const QString reason = o.value("reason").toString();
                    if (!reason.isEmpty())
                        m_suppressionReasons.insert(key, reason);
                }
                continue;
            }
            // Malformed JSON — fall through to legacy parse as a last resort.
        }

        // v1 legacy: first whitespace-delimited token is the key.
        static const QRegularExpression reWs(R"(\s+)");  // ANTS-1647
        m_suppressedKeys.insert(line.section(reWs, 0, 0), QString());
    }
}

// ANTS-4444 — checked LIVE, for the same reason the dedupKey lookup is:
// a false positive learned after this audit ran must take effect without a
// re-run, which the cached `f.suppressed` flag cannot express.
bool AuditDialog::isSuppressed(const Finding &f) const {
    return isKeySuppressed(f) || AuditProject::isQuiet(f, m_project.quietRules)
        || m_learnedFps.hides(f.file, f.checkId, f.message, f.context);
}

bool AuditDialog::isKeySuppressed(const Finding &f) const {
    if (f.dedupKey.isEmpty() || m_suppressedKeys.isEmpty()) return false;
    // Legacy 0.7.28-and-earlier keys are 16 hex chars; new keys are 24.
    // Match the legacy prefix so existing user suppressions keep working
    // after the dedup-width upgrade.
    for (const QString &key : {f.dedupKey, f.dedupKey.left(16)}) {
        const auto held = m_suppressedKeys.constFind(key);
        if (held != m_suppressedKeys.constEnd()
            && (held->isEmpty() || *held == f.context))
            return true;
    }
    return false;
}

// AuditDialog::isCatastrophicRegex / hardenUserRegex now forward to
// the AuditEngine implementations (ANTS-1123 indie-review C1/C2/C3
// unification — was: two divergent definitions; is: one). Callers
// that look up `AuditDialog::isCatastrophicRegex` for source-grep
// stability still resolve, but the body is in `auditengine.cpp`.
bool AuditDialog::isCatastrophicRegex(const QString &pattern) {
    return AuditEngine::isCatastrophicRegex(pattern);
}

QString AuditDialog::hardenUserRegex(const QString &pattern) {
    return AuditEngine::hardenUserRegex(pattern);
}

bool AuditDialog::saveSuppression(const QString &dedupKey,
                                  const QString &ruleId,
                                  const QString &reason,
                                  const QString &context) {
    if (dedupKey.isEmpty()) return false;
    // ANTS-7976 — an entry made on other code hides nothing now, so a new one
    // supersedes it.
    if (const auto held = m_suppressedKeys.constFind(dedupKey);
        held != m_suppressedKeys.constEnd() && (held->isEmpty() || *held == context))
        return true;

    // Build the new JSONL entry.
    QJsonObject entry;
    entry["key"]       = dedupKey;
    entry["rule"]      = ruleId;
    entry["reason"]    = reason;
    entry["timestamp"] = QDateTime::currentDateTime().toString(Qt::ISODate);
    if (!context.isEmpty()) entry["context"] = context;

    const QString path = suppressionPath();
    // ANTS-5083 — lock the read and the rewrite against another instance
    // saving a suppression, as appendSnapshot does for trend.json.
    ConfigWriteLock lock(path);
    QFile f(path);

    // If the existing file is in v1 (plain-text keys) format, convert it to
    // JSONL on first write so the user sees a consistent format afterwards.
    // Detect by peeking at the first non-comment line.
    bool needsConvert = false;
    QStringList legacyKeys;
    QByteArray existingBytes;
    if (readAuditStateFile(path, &existingBytes)) {   // ANTS-5083
        const QStringList lines = QString::fromUtf8(existingBytes).split('\n', Qt::SkipEmptyParts);
        for (const QString &raw : lines) {
            const QString line = raw.trimmed();
            if (line.isEmpty() || line.startsWith('#')) continue;
            if (!line.startsWith('{')) {
                needsConvert = true;
                static const QRegularExpression reWs(R"(\s+)");  // ANTS-1647
                legacyKeys << line.section(reWs, 0, 0);
            }
            // JSONL lines are already v2 — we'll append to them as-is.
        }
    }

    bool saved = false;
    if (needsConvert) {
        // Rewrite whole file: existing JSONL lines (if any) preserved +
        // legacy keys upgraded with a migration marker.
        QStringList rebuilt;
        QByteArray rebuildBytes;
        if (readAuditStateFile(path, &rebuildBytes)) {   // ANTS-5083
            const QStringList lines = QString::fromUtf8(rebuildBytes).split('\n', Qt::SkipEmptyParts);
            for (const QString &raw : lines) {
                const QString line = raw.trimmed();
                if (line.isEmpty()) continue;
                if (line.startsWith('#') || line.startsWith('{')) {
                    rebuilt << line;
                }
            }
        }
        const QString now = QDateTime::currentDateTime().toString(Qt::ISODate);
        for (const QString &k : std::as_const(legacyKeys)) {
            QJsonObject o;
            o["key"]       = k;
            o["rule"]      = "unknown";
            o["reason"]    = "migrated from v1 plain-text format";
            o["timestamp"] = now;
            rebuilt << QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
        }
        rebuilt << QString::fromUtf8(QJsonDocument(entry).toJson(QJsonDocument::Compact));
        // Full rewrite — atomic via QSaveFile so an interrupted migration
        // can't corrupt the v1 → v2 conversion mid-flight and leave the
        // suppression list unparseable on next load.
        QSaveFile sf(path);
        if (sf.open(QIODevice::WriteOnly)) {
            if (!setOwnerOnlyPerms(sf))
                warnNotOwnerOnly(path, "audit suppressions");
            const QByteArray body = rebuilt.join('\n').toUtf8() + '\n';
            saved = sf.write(body) == body.size() && sf.commit();
        }
    } else {
        // Simple append — stays non-atomic. Each append is one JSONL line;
        // a torn write at EOF is a single bad line, and loadSuppressions()
        // already skips non-parseable lines.
        if (f.open(QIODevice::WriteOnly | QIODevice::Append)) {
            bool ok = true;
            if (f.size() == 0) {
                if (!setOwnerOnlyPerms(f))
                    warnNotOwnerOnly(f.fileName(), "audit suppressions");
                const QByteArray header =
                    "# ants-audit suppressions (JSONL). Entries hide the matching "
                    "finding by dedup key.\n";
                ok = f.write(header) == header.size();
            }
            const QByteArray line =
                QJsonDocument(entry).toJson(QJsonDocument::Compact) + '\n';
            ok = ok && f.write(line) == line.size() && f.flush();
            f.close();
            saved = ok;
        }
    }

    // ANTS-5083 — a suppression that never reached the file must not hide the
    // finding for the rest of the session as if it had been saved.
    if (!saved) {
        if (m_statusLabel)
            m_statusLabel->setFullText(
                QStringLiteral("Could not save the suppression to %1").arg(path));
        return false;
    }
    m_suppressedKeys.insert(dedupKey, context);
    if (!reason.isEmpty())
        m_suppressionReasons.insert(dedupKey, reason);
    return true;
}

void AuditDialog::onResultAnchorClicked(const QUrl &url) {
    const QString scheme = url.scheme();
    const QString key = url.host().isEmpty() ? url.path().mid(1) : url.host();
    if (key.isEmpty()) return;

    // Toggle the per-finding details expand state; cheap — no network.
    if (scheme == "ants-expand") {
        if (m_expandedKeys.contains(key)) m_expandedKeys.remove(key);
        else                              m_expandedKeys.insert(key);
        if (!m_completedResults.isEmpty()) renderResults();
        return;
    }

    // Fire an AI triage request; response lands async via requestAiTriage().
    if (scheme == "ants-triage") {
        requestAiTriage(key);
        return;
    }

    // ANTS-1257 — "Allow this finding" — write a project-local allowlist
    // entry (rule + file + message) so future runs drop this finding.
    if (scheme == "ants-allow") {
        const Finding fa = findingForKey(key);
        const QString whereA = (!fa.file.isEmpty() && findingHasLine(fa.line))
            ? QString("%1:%2").arg(fa.file, QString::number(fa.line))
            : (fa.file.isEmpty() ? QStringLiteral("(no location)") : fa.file);
        bool okA = false;
        const QString reasonA = QInputDialog::getText(
            this, "Allow finding",
            QString("Permanently allow this finding (writes "
                    ".audit_allowlist.json)?\n\n"
                    "Rule:     %1\n"
                    "Location: %2\n"
                    "Message:  %3\n\n"
                    "Optional reason:")
                .arg(fa.checkName.isEmpty() ? key : fa.checkName,
                     whereA, fa.message.left(200)),
            QLineEdit::Normal, QString(), &okA);
        if (!okA) return;
        if (appendAllowlistEntry(fa, reasonA)) {
            if (m_statusLabel)
                m_statusLabel->setFullText(
                    QString("Allowlisted %1 (%2)")
                        .arg(key.left(8),
                             fa.checkId.isEmpty() ? QStringLiteral("unknown")
                                                  : fa.checkId));
            if (!m_completedResults.isEmpty()) renderResults();
        } else if (m_statusLabel) {
            m_statusLabel->setFullText(
                QStringLiteral("Could not write .audit_allowlist.json"));
        }
        return;
    }

    if (scheme != "ants-suppress") return;
    const Finding f = findingForKey(key);
    const QString where = (!f.file.isEmpty() && findingHasLine(f.line))
        ? QString("%1:%2").arg(f.file, QString::number(f.line))
        : (f.file.isEmpty() ? QStringLiteral("(no location)") : f.file);

    const QString prompt = QString(
        "Suppress this finding from future audits?\n\n"
        "Rule:     %1\n"
        "Location: %2\n"
        "Message:  %3\n\n"
        "Optional reason (saved alongside the suppression):")
        .arg(f.checkName.isEmpty() ? key : f.checkName,
             where,
             f.message.left(200));

    bool ok = false;
    const QString reason = QInputDialog::getText(
        this, "Suppress finding", prompt,
        QLineEdit::Normal, QString(), &ok);
    if (!ok) return;

    const QString ruleId = f.checkId.isEmpty() ? QStringLiteral("unknown") : f.checkId;
    // ANTS-6384 — a failed save has already said so; record nothing more.
    if (!saveSuppression(key, ruleId, reason, f.context)) return;

    // ANTS-1708 — also record a drift-resilient learned-FP entry keyed by the
    // line-independent content fingerprint, so the suppression survives later
    // edits that shift this finding's line (the .audit_suppress key would not).
    if (!f.file.isEmpty()) {
        ants::auditfp::Entry e;
        e.fingerprint = ants::auditfp::computeFingerprint(
            f.file, f.checkId, f.message);
        e.rule   = ruleId;
        e.reason = reason;
        if (!f.context.isEmpty()) e.contexts = {f.context};
        if (ants::auditfp::appendEntry(m_projectPath, e))
            m_learnedFps.add(e.fingerprint, e.contexts);
    }

    // 0.6.31 self-learning — record the suppression in the rule-quality
    // tracker AND check whether the LCS suggester now has enough samples
    // to propose a `dropIfContains` tightening. Surface the suggestion
    // inline (status bar) so the user can act on it without leaving the
    // dialog. The proposal is informational; applying it requires the
    // user to edit `audit_rules.json` (the cross-platform user-rule pack).
    if (m_qualityTracker) {
        m_qualityTracker->recordSuppression(ruleId, key, f.message, reason);
        const QString suggestion = m_qualityTracker->suggestTightening(ruleId);
        if (!suggestion.isEmpty() && m_statusLabel) {
            m_statusLabel->setFullText(
                QString("Suppressed %1 (%2). 💡 %3 looks like a common "
                        "FP shape — consider adding it to %2's "
                        "dropIfContains in audit_rules.json.")
                    .arg(key.left(8), ruleId, suggestion));
        } else if (m_statusLabel) {
            m_statusLabel->setFullText(QString("Suppressed %1 (%2)")
                                            .arg(key.left(8), ruleId));
        }
    } else if (m_statusLabel) {
        m_statusLabel->setFullText(QString("Suppressed %1 (%2)")
                                        .arg(key.left(8), ruleId));
    }

    // Re-render results minus the suppressed finding.
    if (!m_completedResults.isEmpty()) renderResults();
}

// ---------------------------------------------------------------------------
// Trend tracking — severity-count snapshots across audit runs
// ---------------------------------------------------------------------------
//
// Stored as a JSON array of {timestamp, total, blocker, critical, major,
// minor, info} objects at <project>/.audit_cache/trend.json. Capped at
// kMaxTrendHistory entries (FIFO eviction).

QString AuditDialog::trendPath() const {
    return AuditCacheDir::path(m_projectPath) + "/trend.json";
}

AuditDialog::TrendSnapshot AuditDialog::loadLastSnapshot() const {
    TrendSnapshot s;
    QByteArray trendBytes;
    if (!readAuditStateFile(trendPath(), &trendBytes)) return s;
    const QJsonDocument doc = QJsonDocument::fromJson(trendBytes);
    if (!doc.isArray()) return s;
    const QJsonArray arr = doc.array();
    if (arr.isEmpty()) return s;
    const QJsonObject last = arr.last().toObject();
    s.timestamp     = last.value("timestamp").toString();
    s.total         = last.value("total").toInt();
    s.bySev[0]      = last.value("info").toInt();
    s.bySev[1]      = last.value("minor").toInt();
    s.bySev[2]      = last.value("major").toInt();
    s.bySev[3]      = last.value("critical").toInt();
    s.bySev[4]      = last.value("blocker").toInt();
    return s;
}

void AuditDialog::appendSnapshot(const TrendSnapshot &s) {
    ensurePrivateDir(AuditCacheDir::path(m_projectPath));   // ANTS-1988 — 0700
    // ANTS-1989 — lock the trend.json read-modify-write against a concurrent
    // Ants instance appending its own snapshot (last-writer-wins drops one run).
    ConfigWriteLock lock(trendPath());
    QJsonArray arr;
    if (QFileInfo::exists(trendPath())) {
        // ANTS-6479 — history that cannot be read is left alone, and history
        // that does not parse is kept aside before a new one starts.
        QByteArray trendBytes;
        if (!readAuditStateFile(trendPath(), &trendBytes)) return;
        const QJsonDocument doc = QJsonDocument::fromJson(trendBytes);
        if (doc.isArray()) arr = doc.array();
        else if (rotateCorruptFileAside(trendPath()).isEmpty()) return;
    }
    QJsonObject entry;
    entry["timestamp"] = s.timestamp;
    entry["total"]     = s.total;
    entry["info"]      = s.bySev[0];
    entry["minor"]     = s.bySev[1];
    entry["major"]     = s.bySev[2];
    entry["critical"]  = s.bySev[3];
    entry["blocker"]   = s.bySev[4];
    arr.append(entry);
    // Evict oldest if we've hit the cap.
    while (arr.size() > kMaxTrendHistory) arr.removeFirst();
    // Atomic write — trend history is cumulative, a torn write would
    // truncate the array and lose all prior runs.
    QSaveFile sf(trendPath());
    if (sf.open(QIODevice::WriteOnly)) {
        if (!setOwnerOnlyPerms(sf))
            warnNotOwnerOnly(trendPath(), "audit trend history");
        const QByteArray body = QJsonDocument(arr).toJson(QJsonDocument::Compact);
        if (sf.write(body) == body.size()) sf.commit();   // else discarded
    }
}

// ---------------------------------------------------------------------------
// Baseline persistence
// ---------------------------------------------------------------------------

QString AuditDialog::baselinePath() const {
    return AuditCacheDir::path(m_projectPath) + "/baseline.json";
}

QString AuditDialog::outdatedBaselineText() {
    return QStringLiteral("The saved baseline is in an old format; save a new one");
}

void AuditDialog::loadBaseline() {
    m_baselineFingerprints.clear();
    m_baselineTools.reset();
    m_hasBaseline = false;
    m_baselineOutdated = false;
    QByteArray baselineBytes;
    if (!readAuditStateFile(baselinePath(), &baselineBytes)) return;
    const QJsonDocument doc = QJsonDocument::fromJson(baselineBytes);
    if (!doc.isObject()) return;
    // ANTS-6385 — a v1 baseline (before 2026-04-13) holds per-check
    // fingerprints, which match no dedupKey: read as v2, every finding
    // would show as new. Ignore it and say so.
    m_baselineOutdated = doc.object().value("version").toInt() != 2;
    if (m_baselineOutdated) {
        if (m_statusLabel) m_statusLabel->setFullText(outdatedBaselineText());
        return;
    }
    const QJsonArray arr = doc.object().value("fingerprints").toArray();
    for (const QJsonValue &v : arr) m_baselineFingerprints.insert(v.toString());
    if (const auto tools = doc.object().value("tools"); tools.isArray()) {
        m_baselineTools.emplace();
        for (const auto list = tools.toArray(); const auto &tool : list)
            m_baselineTools->insert(tool.toString());
    }
    m_hasBaseline = !m_baselineFingerprints.isEmpty() || m_baselineTools;
}

void AuditDialog::saveBaseline() {
    ensurePrivateDir(AuditCacheDir::path(m_projectPath));   // ANTS-1988 — 0700
    QJsonArray arr, tools;
    for (const CheckResult &r : std::as_const(m_completedResults)) {
        // Per-finding fingerprints — stable across unrelated code changes,
        // because dedupKey is (file:line:checkId:title-hash). A failed check
        // counts as run: hiding what it finds later would be a false all-clear.
        tools.append(r.checkId);
        for (const Finding &f : r.findings)
            arr.append(f.dedupKey);
    }
    QJsonObject root;
    root["generated"] = QDateTime::currentDateTime().toString(Qt::ISODate);
    root["version"] = 2;               // v2 = per-finding dedupKey
    root["fingerprints"] = arr;
    root["tools"] = tools;
    // Atomic write — baseline is the anchor for "new findings only" views;
    // a torn write leaves the filter off-by-many until re-saved.
    QSaveFile f(baselinePath());
    if (f.open(QIODevice::WriteOnly)) {
        if (!setOwnerOnlyPerms(f))
            warnNotOwnerOnly(baselinePath(), "audit baseline");
        f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
        if (f.commit()) {
            loadBaseline();
            if (m_newOnlyBtn) m_newOnlyBtn->setEnabled(true);
            m_statusLabel->setFullText(QString("Baseline saved — %1 fingerprints").arg(arr.size()));
        }
    }
}

// ---------------------------------------------------------------------------
// ANTS-1719 — opt-in safe-list auto-fix. Plans behaviour-neutral repairs
// for the current findings, then applies them high-line-first per file so
// an earlier removal never shifts a later target line. Each applied repair
// is logged to .audit_cache/autofix-*.jsonl. Stale findings refresh on the
// next Run Audit — we don't auto-rerun the scan.
// ---------------------------------------------------------------------------
void AuditDialog::runAutoFix() {
    if (m_completedResults.isEmpty()) return;

    struct Candidate { QString abs; Finding f; };
    QList<Candidate> candidates;
    for (const CheckResult &r : std::as_const(m_completedResults)) {
        for (const Finding &f : r.findings) {
            // ANTS-5083 — ask now, not the flag cached when the run parsed the
            // finding: a suppression added after the run must stop the repair.
            if (isSuppressed(f)) continue;
            if (f.line < 1) continue;  // planRepair rejects it; don't read the file
            const QString abs = resolveProjectPath(f.file);
            if (!abs.isEmpty()) candidates.append({abs, f});
        }
    }
    // ANTS-7336 — by file, then line, so one CodeLines lexes each file once.
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate &a, const Candidate &b) {
                         return a.abs != b.abs ? a.abs < b.abs : a.f.line < b.f.line;
                     });

    QList<ants::autofix::Repair> repairs;
    // ANTS-5083 — planRepair needs a real line; no repairable file is this big.
    constexpr qint64 kMaxAutoFixFileBytes = 4 * 1024 * 1024;
    QString curAbs;
    std::optional<AuditHygiene::CodeLines> lines;
    for (const Candidate &c : std::as_const(candidates)) {
        if (c.abs != curAbs) {
            curAbs = c.abs;
            lines.reset();
            QFile in(c.abs);
            if (QFileInfo(c.abs).size() <= kMaxAutoFixFileBytes && in.open(QIODevice::ReadOnly)) {
                const QString body = QString::fromUtf8(in.readAll());
                if (!body.isEmpty()) lines.emplace(body, c.abs);
            }
        }
        if (!lines) continue;
        if (auto rep = ants::autofix::planRepair(c.f, c.abs, *lines,
                                                 QStringLiteral(ANTS_VERSION)))
            repairs.append(*rep);
    }

    // High-line-first within a file so a removal doesn't invalidate the
    // plan for a lower line still pending in this batch.
    std::sort(repairs.begin(), repairs.end(),
              [](const ants::autofix::Repair &a, const ants::autofix::Repair &b) {
                  if (a.file != b.file) return a.file < b.file;
                  return a.line > b.line;
              });

    const QString cacheDir = AuditCache::cacheDir(
        QFileInfo(m_projectPath).canonicalFilePath());
    int applied = 0;
    // ANTS-7336 — each file's repairs in one read and one save.
    for (qsizetype a = 0; a < repairs.size();) {
        qsizetype b = a;
        while (b < repairs.size() && repairs.at(b).file == repairs.at(a).file) ++b;
        const QList<ants::autofix::Repair> forFile = repairs.mid(a, b - a);
        const QList<bool> done = ants::autofix::applyRepairs(forFile);
        for (qsizetype k = 0; k < forFile.size(); ++k) {
            if (!done.value(k)) continue;
            ants::autofix::logRepair(cacheDir, forFile.at(k));
            ++applied;
        }
        a = b;
    }

    if (m_statusLabel) {
        m_statusLabel->setFullText(repairs.isEmpty()
            ? QStringLiteral("Auto-fix: no safe repairs in the current findings")
            : QString("Auto-fix: applied %1 of %2 safe repairs — "
                      "re-run audit to refresh").arg(applied).arg(repairs.size()));
    }
}

// ---------------------------------------------------------------------------
// Rule Quality dialog (0.6.31 self-learning surface)
// ---------------------------------------------------------------------------
void AuditDialog::showRuleQualityDialog() {
    if (!m_qualityTracker) return;

    auto *dlg = new QDialog(this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle("Rule Quality — last 30 days");
    dlg->resize(820, 540);
    // ANTS-5681 — dialogs.md D1–D4.
    auto chrome = DialogChrome::install(dlg, QString(), /*resizable=*/true,
                                        QStringLiteral("RuleQualityDialog"));

    auto *layout = new QVBoxLayout(chrome.contentArea);
    auto *header = new QLabel(
        "Per-rule fire / suppression history from "
        "<code>audit_rule_quality.json</code>. Rules with a high "
        "suppression rate are noisy — consider tightening their "
        "regex or <code>dropIfContains</code> filter in "
        "<code>audit_rules.json</code>. The 💡 column proposes a "
        "common-substring tightening when ≥ 2 suppressions share a "
        "shape.", dlg);
    header->setWordWrap(true);
    header->setTextFormat(Qt::RichText);
    layout->addWidget(header);

    auto *view = new QTextBrowser(dlg);
    view->setOpenExternalLinks(false);
    layout->addWidget(view, 1);

    const auto rows = m_qualityTracker->report();
    QString html;
    html += "<style>"
            "table{border-collapse:collapse;width:100%;font-family:monospace;font-size:11px}"
            "th,td{border:1px solid #555;padding:4px 8px;text-align:left}"
            "th{background:#222;color:#eee}"
            ".hi{background:#3a1f1f;color:#eee}.med{background:#3a311f;color:#eee}"
            ".sug{font-style:italic}"
            "</style>";
    if (rows.isEmpty()) {
        html += "<p><em>No audit runs recorded yet — run the audit at "
                "least once to populate the dashboard.</em></p>";
    } else {
        html += "<table><tr><th>Rule</th><th>Fires (30d)</th>"
                "<th>Suppressed (30d)</th><th>FP&nbsp;rate</th>"
                "<th>All-time fires</th><th>💡 Suggested tightening</th></tr>";
        for (const auto &s : rows) {
            QString rowClass;
            if (s.fpRate30d >= 50) rowClass = " class=\"hi\"";
            else if (s.fpRate30d >= 25) rowClass = " class=\"med\"";

            QString rateText;
            if (s.fpRate30d < 0) rateText = "—";
            else                  rateText = QString::number(s.fpRate30d) + "%";

            QString suggestion = m_qualityTracker->suggestTightening(s.ruleId);
            QString suggestionCell;
            if (suggestion.isEmpty()) {
                suggestionCell = "—";
            } else {
                // Show the candidate substring in monospace so the user can
                // see exact whitespace. Mark with the .sug class so it stands
                // out without forcing the user to read the full row.
                suggestionCell = QString("<code class=\"sug\">%1</code>")
                                    .arg(suggestion.toHtmlEscaped());
            }

            html += QString("<tr%1>"
                            "<td>%2</td><td>%3</td><td>%4</td><td>%5</td>"
                            "<td>%6</td><td>%7</td></tr>")
                       .arg(rowClass,
                            s.ruleId.toHtmlEscaped(),
                            QString::number(s.fires30d),
                            QString::number(s.suppressions30d),
                            rateText,
                            QString::number(s.firesAllTime),
                            suggestionCell);
        }
        html += "</table>";
    }
    view->setHtml(html);

    auto *btnBox = new QHBoxLayout;
    auto *closeBtn = new QPushButton("Close", dlg);
    btnBox->addStretch();
    btnBox->addWidget(closeBtn);
    layout->addLayout(btnBox);
    connect(closeBtn, &QPushButton::clicked, dlg, &QDialog::close);

    // Frameless-parent-friendly raise: same trick used by showDiffViewer
    // — a dialog spawned off a frameless QMainWindow can land behind on
    // KWin without an explicit raise + activate.
    dlg->show();
    dlg->raise();
    dlg->activateWindow();
}

// ---------------------------------------------------------------------------
// UI
// ---------------------------------------------------------------------------

void AuditDialog::buildUI() {
    // ANTS-1259 — the dialog hosts two tabs: the original single-pane
    // audit UI and a new Debt Sweep panel. `root` (below) lays out the
    // Audit tab exactly as before; only the outer container changed.
    auto *outer = new QVBoxLayout(m_contentArea);
    outer->setContentsMargins(0, 0, 0, 0);
    m_tabs = new QTabWidget(m_contentArea);
    outer->addWidget(m_tabs);

    auto *auditTab = new QWidget(m_tabs);
    auto *root = new QVBoxLayout(auditTab);
    root->setSpacing(8);

    m_pathLabel = new QLabel(this);
    m_pathLabel->setText("<b>Project:</b> " + m_projectPath.toHtmlEscaped());  // ANTS-6621
    m_pathLabel->setTextFormat(Qt::RichText);
    root->addWidget(m_pathLabel);

    m_typesLabel = new QLabel(this);
    m_typesHtml = "<b>Detected:</b> " + detectedText().toHtmlEscaped() +
                        "  ·  <span style='color:#888;'>ants-audit v" +
                        QString::fromLatin1(ANTS_VERSION) + "</span>";
    if (m_hasBaseline) m_typesHtml += "  ·  <i>Baseline loaded</i>";
    m_typesLabel->setTextFormat(Qt::RichText);
    if (m_skippedUntrustedRules > 0) {
        // Tooltip explains *why* the "Untrusted rules" badge appears and
        // how to opt in. Mouse-hover reveals it; the qWarning on stderr
        // carries the same message for headless invocations.
        m_typesLabel->setToolTip(
            QString("This project's audit_rules.json contains %1 rule(s) with "
                    "a `command` field. Those fields are bash-exec'd verbatim "
                    "at audit time, so Ants requires explicit trust per "
                    "(project path, rule-pack hash). Editing the rule pack "
                    "invalidates trust. To opt in: export "
                    "ANTS_AUDIT_TRUST_UNSAFE=1, or call "
                    "Config::trustAuditRulePack() from a prior session.")
                .arg(m_skippedUntrustedRules));
    }
    root->addWidget(m_typesLabel);
    root->addSpacing(4);

    // Scrollable check list
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *scrollWidget = new QWidget();
    auto *scrollLayout = new QVBoxLayout(scrollWidget);
    scrollLayout->setSpacing(6);
    scrollLayout->setContentsMargins(0, 0, 8, 0);

    QStringList categories;
    for (const auto &c : std::as_const(m_checks))
        if (!categories.contains(c.category)) categories << c.category;

    for (const QString &cat : std::as_const(categories)) {
        auto *group = new QGroupBox(cat, scrollWidget);
        auto *gLayout = new QVBoxLayout(group);
        gLayout->setSpacing(4);
        gLayout->setContentsMargins(10, 14, 10, 8);

        for (int i = 0; i < m_checks.size(); ++i) {
            auto &check = m_checks[i];
            if (check.category != cat) continue;

            auto *row = new QHBoxLayout();
            row->setSpacing(8);

            auto *nameLabel = new QLabel(check.name, group);
            QFont f = nameLabel->font();
            f.setWeight(QFont::Medium);
            nameLabel->setFont(f);
            row->addWidget(nameLabel);

            // Shortened with "…" where it does not fit, so a long one never
            // pushes the switch out of view.
            auto *descLabel = new ElidedLabel(group);
            descLabel->setFullText(check.description);
            m_descLabels << descLabel;
            row->addWidget(descLabel, 1);

            auto *toggle = new ToggleSwitch(group);
            toggle->setChecked(check.autoSelect && check.available);
            toggle->setEnabled(check.available);
            check.toggle = toggle;
            row->addWidget(toggle);

            gLayout->addLayout(row);
        }

        scrollLayout->addWidget(group);
    }
    if (!m_notOffered.isEmpty()) {
        auto *why = new QLabel(m_notOffered.join(QLatin1Char('\n')), scrollWidget);
        why->setTextFormat(Qt::PlainText);
        why->setWordWrap(true);
        scrollLayout->addWidget(why);
    }
    scrollLayout->addStretch();
    scroll->setWidget(scrollWidget);
    root->addWidget(scroll, 1);

    // Button row
    auto *btnRow = new FlowLayout(6);
    auto *allOn = new QPushButton("All On", this);
    auto *allOff = new QPushButton("All Off", this);
    allOn->setFixedHeight(32);
    allOff->setFixedHeight(32);
    connect(allOn, &QPushButton::clicked, this, [this]() {
        for (auto &c : m_checks)
            if (c.toggle && c.available) c.toggle->setChecked(true);
    });
    connect(allOff, &QPushButton::clicked, this, [this]() {
        for (auto &c : m_checks)
            if (c.toggle) c.toggle->setChecked(false);
    });
    btnRow->addWidget(allOn);
    btnRow->addWidget(allOff);

    m_newOnlyBtn = new QPushButton("New since baseline", this);
    m_newOnlyBtn->setCheckable(true);
    m_newOnlyBtn->setFixedHeight(32);
    m_newOnlyBtn->setEnabled(m_hasBaseline);
    m_newOnlyBtn->setToolTip(
        m_hasBaseline ? "Hide findings already present in the saved baseline"
                      : "No baseline saved yet — run an audit and click 'Save baseline'");
    // ANTS-1150 — connect FIRST then restore under a QSignalBlocker
    // so the blocker actually defends against the restore re-firing
    // the handler. Lazy-invalidate stickiness for the m_hasBaseline
    // gate: if baseline is later deleted, the persisted bool stays
    // through the gap; next saveBaseline re-honours the preference.
    connect(m_newOnlyBtn, &QPushButton::toggled, this, [this](bool on) {
        m_showNewOnly = on;
        if (m_config) m_config->setAuditShowNewOnly(on);
        if (!m_completedResults.isEmpty()) renderResults();
    });
    if (m_config && m_hasBaseline && m_config->auditShowNewOnly()) {
        QSignalBlocker block(m_newOnlyBtn);
        m_newOnlyBtn->setChecked(true);
        m_showNewOnly = true;
    }
    btnRow->addWidget(m_newOnlyBtn);

    // Recent-changes scope toggle (file-level).
    auto *recentBtn = new QPushButton("Recent changes only", this);
    recentBtn->setCheckable(true);
    recentBtn->setFixedHeight(32);
    recentBtn->setEnabled(m_detectedTypes.contains("Git"));
    recentBtn->setToolTip(
        m_detectedTypes.contains("Git")
        ? "Scope audit findings to files touched in the last 10 commits"
        : "Recent-changes mode requires a Git repository");

    // Stricter variant — filters by diff hunks, not just file membership.
    // Answers "what would a CI PR-review flag" without noise from pre-
    // existing issues in touched files.
    auto *linesBtn = new QPushButton("Changed lines only", this);
    linesBtn->setCheckable(true);
    linesBtn->setFixedHeight(32);
    linesBtn->setEnabled(m_detectedTypes.contains("Git"));
    linesBtn->setToolTip(
        m_detectedTypes.contains("Git")
        ? "Only findings on lines modified in the last 10 commits (vs. HEAD~N)"
        : "Changed-lines mode requires a Git repository");

    connect(recentBtn, &QPushButton::toggled, this, [this, linesBtn](bool on) {
        m_recentOnly = on;
        // Disabling file-level scope implicitly disables the stricter
        // line-level mode too.
        if (!on && linesBtn->isChecked()) linesBtn->setChecked(false);
    });
    connect(linesBtn, &QPushButton::toggled, this, [this, recentBtn](bool on) {
        m_recentLinesOnly = on;
        // Line-level is a stricter subset of file-level — keep the outer
        // toggle in sync so both behave predictably.
        if (on && !recentBtn->isChecked()) recentBtn->setChecked(true);
    });
    btnRow->addWidget(recentBtn);
    btnRow->addWidget(linesBtn);

    // From here on, the buttons a finished run adds.
    m_baselineBtn = new QPushButton("Save baseline", this);
    m_baselineBtn->setFixedHeight(32);
    m_baselineBtn->setVisible(false);
    m_baselineBtn->setToolTip("Record the current findings as a baseline. "
                              "Future runs will highlight only new findings.");
    connect(m_baselineBtn, &QPushButton::clicked, this, &AuditDialog::saveBaseline);
    btnRow->addWidget(m_baselineBtn);

    // 0.6.31 self-learning — Rule Quality dialog. Always visible (not
    // gated on a completed run) because the per-rule history persists
    // across runs and is informative even on a fresh dialog open.
    m_qualityBtn = new QPushButton("📊 Rule Quality", this);
    m_qualityBtn->setFixedHeight(32);
    m_qualityBtn->setToolTip("Show per-rule fire / suppression history "
                             "to surface noisy rules and propose tightenings");
    connect(m_qualityBtn, &QPushButton::clicked, this, &AuditDialog::showRuleQualityDialog);
    btnRow->addWidget(m_qualityBtn);

    m_runBtn = new QPushButton("Run Audit", this);
    m_runBtn->setFixedHeight(32);
    m_runBtn->setMinimumWidth(120);
    connect(m_runBtn, &QPushButton::clicked, this, &AuditDialog::runAudit);
    btnRow->addWidget(m_runBtn);

    // Cancel — appears only during a run. Placed immediately next to the
    // Run button so the user's eye is already there when they realize a
    // check is hanging (clazy can chew on compile_commands.json for
    // tens of seconds on a big project).
    m_cancelBtn = new QPushButton("Cancel", this);
    m_cancelBtn->setFixedHeight(32);
    m_cancelBtn->setMinimumWidth(100);
    m_cancelBtn->setVisible(false);
    m_cancelBtn->setToolTip("Stop the audit, kill the current tool, "
                             "and render whatever checks completed so far");
    connect(m_cancelBtn, &QPushButton::clicked, this, &AuditDialog::cancelAudit);
    btnRow->addWidget(m_cancelBtn);

    // SARIF export (industry-standard JSON, consumed by GitHub Code Scanning,
    // VSCode SARIF Viewer, SonarQube, CodeQL, etc.). Appears after a run.
    m_sarifBtn = new QPushButton("Export SARIF", this);
    m_sarifBtn->setFixedHeight(32);
    m_sarifBtn->setVisible(false);
    m_sarifBtn->setToolTip("Save findings as SARIF v2.1.0 JSON for CI / IDE viewers");
    connect(m_sarifBtn, &QPushButton::clicked, this, [this]() {
        if (m_completedResults.isEmpty()) return;
        saveReportPrivately(QStringLiteral("SARIF"), QStringLiteral("SARIF saved"),
                            QStringLiteral("sarif"), exportSarif());
    });
    btnRow->addWidget(m_sarifBtn);

    m_htmlBtn = new QPushButton("Export HTML", this);
    m_htmlBtn->setFixedHeight(32);
    m_htmlBtn->setVisible(false);
    m_htmlBtn->setToolTip("Save a single-file HTML report (browser-viewable, no external assets)");
    connect(m_htmlBtn, &QPushButton::clicked, this, [this]() {
        if (m_completedResults.isEmpty()) return;
        saveReportPrivately(QStringLiteral("HTML"), QStringLiteral("HTML report saved"),
                            QStringLiteral("html"), exportHtml());
    });
    btnRow->addWidget(m_htmlBtn);

    m_reviewBtn = new QPushButton("Review with Claude", this);
    m_reviewBtn->setFixedHeight(32);
    m_reviewBtn->setMinimumWidth(160);
    m_reviewBtn->setToolTip("Save results and ask Claude Code to review and fix findings");
    m_reviewBtn->setVisible(false);
    connect(m_reviewBtn, &QPushButton::clicked, this, [this]() {
        // ANTS-6621 — scrubbed as the AI-triage prompts are (ANTS-4448): the
        // snippets are verbatim source, and for a secrets_scan or gitleaks
        // finding the snippet is the credential.
        const QString text = SecretRedact::scrub(claudeReviewHandoff()).text;
        if (text.isEmpty()) return;

        auto *tmp = new QTemporaryFile(QDir::tempPath() + "/ants-audit-XXXXXX.txt");
        tmp->setAutoRemove(false);
        if (tmp->open()) {
            tmp->write(text.toUtf8());
            QString path = tmp->fileName();
            tmp->close();
            // ANTS-2119 — the report persists in /tmp (autoRemove off; the path is
            // handed to the external reviewer) and can contain file paths + code
            // context. Enforce owner-only perms explicitly rather than relying on
            // the platform's QTemporaryFile default.
            if (!setOwnerOnlyPerms(path)) {
                QFile::remove(path);
                delete tmp;
                m_statusLabel->setFullText("Review not started: could not make the report file private");
                return;
            }
            delete tmp;
            emit reviewRequested(path);
            close();
        } else {
            delete tmp;
        }
    });
    btnRow->addWidget(m_reviewBtn);

    // ANTS-1719 — opt-in safe-list auto-fix. Never runs implicitly on a
    // scan; the user clicks to apply behaviour-neutral repairs.
    m_autofixBtn = new QPushButton("Auto-fix safe", this);
    m_autofixBtn->setFixedHeight(32);
    m_autofixBtn->setMinimumWidth(140);
    m_autofixBtn->setToolTip("Apply mechanically-safe, behaviour-neutral "
                             "repairs (dead #include / Q_UNUSED, expired "
                             "version-TODO, comment spacing). Logged to "
                             ".audit_cache/autofix-*.jsonl.");
    m_autofixBtn->setVisible(false);
    connect(m_autofixBtn, &QPushButton::clicked, this, &AuditDialog::runAutoFix);
    btnRow->addWidget(m_autofixBtn);

    root->addLayout(btnRow);

    // Progress + results
    m_progress = new OutlinedProgressBar(this);
    m_progress->setVisible(false);
    root->addWidget(m_progress);

    m_statusLabel = new ElidedLabel(this);
    m_statusLabel->setElideMode(Qt::ElideRight);
    m_statusLabel->setVisible(false);
    root->addWidget(m_statusLabel);

    // Filter bar — severity pills + live text filter + confidence-sort toggle.
    // Hidden until the first audit run produces results. Wired to m_textFilter
    // / m_activeSeverities / m_sortByConfidence and re-renders on every change.
    m_filterBar = new QWidget(this);
    auto *filterLines = new QVBoxLayout(m_filterBar);
    filterLines->setContentsMargins(0, 0, 0, 0);
    filterLines->setSpacing(6);
    auto *filterRow = new FlowLayout(6);

    m_filterInput = new QLineEdit(m_filterBar);
    m_filterInput->setPlaceholderText("Filter by file, message, rule, author…");
    m_filterInput->setClearButtonEnabled(true);
    // ANTS-5084 — render once typing pauses, not on every keystroke: a render
    // rebuilds the whole result list.
    m_filterDebounce = new QTimer(this);
    m_filterDebounce->setSingleShot(true);
    m_filterDebounce->setInterval(200);
    connect(m_filterDebounce, &QTimer::timeout, this, [this]() {
        if (!m_completedResults.isEmpty()) renderResults();
    });
    connect(m_filterInput, &QLineEdit::textChanged, this, [this](const QString &s) {
        m_textFilter = s.trimmed().toLower();
        m_filterDebounce->start();
    });
    filterLines->addWidget(m_filterInput);
    filterLines->addLayout(filterRow);

    struct SevSpec { const char *label; Severity sev; const char *jsonKey; };
    static const SevSpec kSevs[] = {
        {"BLK", Severity::Blocker,  "blocker"},
        {"CRT", Severity::Critical, "critical"},
        {"MAJ", Severity::Major,    "major"},
        {"MIN", Severity::Minor,    "minor"},
        {"INF", Severity::Info,     "info"},
    };
    // ANTS-1150 — read persisted severity-filter pill states. Empty
    // object means "all 5 on" (matches first-launch behaviour).
    const QJsonObject persistedSev = m_config ? m_config->auditSeverityFilters()
                                              : QJsonObject{};
    for (const auto &sp : kSevs) {
        auto *pill = new QPushButton(sp.label, m_filterBar);
        pill->setCheckable(true);
        // Default checked == true (matches m_activeSeverities = {0..4}).
        // If the persisted object has an explicit key, honor it.
        const bool initial = persistedSev.isEmpty()
            ? true
            : persistedSev.value(QLatin1String(sp.jsonKey)).toBool(true);
        pill->setChecked(initial);
        pill->setFixedSize(44, 26);
        pill->setToolTip(QString("Show %1 findings").arg(sp.label));
        const int sevIndex = static_cast<int>(sp.sev);
        // Sync m_activeSeverities to the restored pill state. The
        // member-default initialiser of m_activeSeverities is
        // {0,1,2,3,4} — i.e. all on; remove the index here if the
        // persisted state had this severity off.
        if (!initial) m_activeSeverities.remove(sevIndex);
        connect(pill, &QPushButton::toggled, this, [this, sevIndex](bool on) {
            if (on) m_activeSeverities.insert(sevIndex);
            else    m_activeSeverities.remove(sevIndex);
            // ANTS-1150 — persist the full 5-key severity-filter
            // object on every toggle. storeIfChanged short-circuits
            // when nothing actually changed.
            if (m_config) {
                QJsonObject sf;
                sf[QLatin1String("blocker")]  = m_activeSeverities.contains(static_cast<int>(Severity::Blocker));
                sf[QLatin1String("critical")] = m_activeSeverities.contains(static_cast<int>(Severity::Critical));
                sf[QLatin1String("major")]    = m_activeSeverities.contains(static_cast<int>(Severity::Major));
                sf[QLatin1String("minor")]    = m_activeSeverities.contains(static_cast<int>(Severity::Minor));
                sf[QLatin1String("info")]     = m_activeSeverities.contains(static_cast<int>(Severity::Info));
                m_config->setAuditSeverityFilters(sf);
            }
            if (!m_completedResults.isEmpty()) renderResults();
        });
        filterRow->addWidget(pill);
        m_sevPills.insert(sp.sev, pill);
    }

    // ANTS-1257 — "Since baseline" pill. One toggle for the common
    // "what changed since I saved a baseline" view: only findings on
    // git-changed lines that aren't already in the saved baseline. The
    // underlying "New since baseline" / "Changed lines only" controls
    // stay available for using either mode independently.
    m_sinceBaselineBtn = new QPushButton("Since baseline", m_filterBar);
    m_sinceBaselineBtn->setCheckable(true);
    m_sinceBaselineBtn->setFixedHeight(26);
    m_sinceBaselineBtn->setEnabled(m_hasBaseline);
    m_sinceBaselineBtn->setToolTip(
        m_hasBaseline
        ? "Show only new findings on recently-changed lines (combines "
          "new-since-baseline with changed-lines-only)"
        : "Save a baseline first to use this filter");
    connect(m_sinceBaselineBtn, &QPushButton::toggled, this,
            &AuditDialog::onSinceBaselineToggled);
    filterRow->addWidget(m_sinceBaselineBtn);

    m_confidenceSortBtn = new QPushButton("Sort by confidence", m_filterBar);
    m_confidenceSortBtn->setCheckable(true);
    m_confidenceSortBtn->setFixedHeight(26);
    m_confidenceSortBtn->setToolTip("Sort findings within each check by confidence score (highest first)");
    connect(m_confidenceSortBtn, &QPushButton::toggled, this, [this](bool on) {
        m_sortByConfidence = on;
        if (!m_completedResults.isEmpty()) renderResults();
    });
    filterRow->addWidget(m_confidenceSortBtn);

    // Batch AI triage — sends every currently-visible, not-yet-triaged
    // finding to the LLM in one request (batches of ≤20). Label updates
    // with the visible count after every render; clicking it opens a
    // confirmation prompt so the user always sees how many tokens are
    // about to be spent before the POST goes out. Hidden when AI is not
    // configured — presence of the button would imply support that isn't
    // actually available.
    m_batchTriageBtn = new QPushButton(QStringLiteral("🧠 Triage visible"), m_filterBar);
    m_batchTriageBtn->setFixedHeight(26);
    m_batchTriageBtn->setToolTip(
        "Send every visible, not-yet-triaged finding to the configured "
        "AI endpoint in a single batch. Requires Settings → AI → enabled.");
    connect(m_batchTriageBtn, &QPushButton::clicked, this,
            &AuditDialog::onBatchTriageClicked);
    filterRow->addWidget(m_batchTriageBtn);

    // ANTS-1257 — "Fold actionable into ROADMAP". Allocates stable IDs and
    // inserts a templated `### 🔍 Audit fold-in (DATE)` block after the
    // active release heading. Enabled only when ≥1 visible finding is
    // actionable (AI TRUE_POSITIVE or confidence ≥ kActionableConfidence).
    m_foldRoadmapBtn = new QPushButton(QStringLiteral("🌳 Fold actionable"),
                                       m_filterBar);
    m_foldRoadmapBtn->setFixedHeight(26);
    m_foldRoadmapBtn->setEnabled(false);
    m_foldRoadmapBtn->setToolTip(
        QStringLiteral("Fold the actionable findings (AI-confirmed or "
                       "confidence ≥ %1) into ROADMAP.md as a dated audit "
                       "fold-in block with freshly-allocated IDs.")
            .arg(kActionableConfidence));
    connect(m_foldRoadmapBtn, &QPushButton::clicked, this,
            &AuditDialog::onFoldRoadmapClicked);
    filterRow->addWidget(m_foldRoadmapBtn);

    m_filterBar->setVisible(false);
    root->addWidget(m_filterBar);

    m_results = new QTextBrowser(this);
    m_results->setReadOnly(true);
    m_results->setFont(QFont("monospace", 9));
    m_results->setVisible(false);
    // Custom ants-suppress:// scheme is handled internally; tell QTextBrowser
    // not to try to open any clicked link as a navigable URL.
    m_results->setOpenLinks(false);
    m_results->setOpenExternalLinks(false);
    connect(m_results, &QTextBrowser::anchorClicked,
            this, &AuditDialog::onResultAnchorClicked);
    root->addWidget(m_results, 2);

    m_tabs->addTab(auditTab, tr("Audit"));

    // ANTS-1259 — Debt Sweep tab.
    buildDebtSweepTab();
}

// ---------------------------------------------------------------------------
// Audit execution
// ---------------------------------------------------------------------------

AuditDialog::RecentChangeSets AuditDialog::readRecentChangeSets(
    const QString &projectPath, int commits, bool includeLines) {
    RecentChangeSets out;

    // ANTS-5084 — a git run that failed or timed out left both sets empty,
    // which the filters read as "nothing changed" and hid every filed
    // finding. The reason is kept instead, and the filters stand down.
    const auto runGit = [&projectPath](const QStringList &args, int timeoutMs,
                                       QByteArray *output) -> QString {
        static constexpr qsizetype kMaxGitOutputBytes = 64 * 1024 * 1024;
        const std::unique_ptr<QProcess, void (*)(QProcess *)> p(
            new QProcess, auditdialogdetail::releaseProcess);   // ANTS-5083
        p->setWorkingDirectory(projectPath);
        HostExec::start(*p, QStringLiteral("git"), args);
        // The subcommand, past any leading `-c name=value`.
        const QString verb = args.first() == QLatin1String("-c") ? args.value(2) : args.first();
        ProcessDrain::Result read = ProcessDrain::run(
            *p, timeoutMs, kMaxGitOutputBytes, ProcessDrain::Keep::Head);
        if (p->error() == QProcess::FailedToStart)
            return QStringLiteral("git could not start");
        if (read.timedOut) return QStringLiteral("git %1 timed out").arg(verb);
        if (p->exitStatus() != QProcess::NormalExit || p->exitCode() != 0)
            return QStringLiteral("git %1 failed").arg(verb);
        if (read.truncated) return QStringLiteral("git %1 output too large").arg(verb);
        *output = std::move(read.bytes);
        return QString();
    };

    QByteArray logOut;
    // ANTS-6982 — unquoted, so a non-ASCII path matches the file on disk.
    out.error = runGit({QStringLiteral("-c"), QStringLiteral("core.quotePath=false"),
                        QStringLiteral("log"),
                        QString("-n%1").arg(commits),
                        QStringLiteral("--name-only"),
                        QStringLiteral("--format="),
                        QStringLiteral("--diff-filter=ACMR")},
                       5000, &logOut);
    if (!out.error.isEmpty()) return out;
    const QStringList lines =
        QString::fromUtf8(logOut).split('\n', Qt::SkipEmptyParts);
    QSet<QString> seen;
    for (const QString &raw : lines) {
        const QString p = raw.trimmed();
        if (p.isEmpty() || seen.contains(p)) continue;
        seen.insert(p);
        // Keep only files that still exist on disk.
        if (QFile::exists(projectPath + "/" + p))
            out.files << p;
    }
    if (!includeLines) return out;

    // Line-level scoping: ask git for the diff with zero context, parse
    // the hunk headers (`@@ -old,count +new,count @@`) and record the
    // destination line range for each file. Uses HEAD~N..HEAD so new
    // commits + uncommitted working-tree changes both land in the map.
    // A repository without HEAD~N diffs against the empty tree instead,
    // so every line counts as changed.
    QString base = QString("HEAD~%1").arg(commits);
    QByteArray probe;
    if (!runGit({QStringLiteral("rev-parse"), QStringLiteral("--verify"),
                 QStringLiteral("--quiet"), base + QStringLiteral("^{commit}")},
                2000, &probe).isEmpty()) {
        QByteArray emptyTree;
        out.error = runGit({QStringLiteral("hash-object"), QStringLiteral("-t"),
                            QStringLiteral("tree"), QStringLiteral("/dev/null")},
                           2000, &emptyTree);
        if (!out.error.isEmpty()) return out;
        base = QString::fromLatin1(emptyTree).trimmed();
    }
    QByteArray diffOut;
    // ANTS-6621 — the hunk parser below needs plain `+++ b/<path>` headers,
    // whatever the user's diff.noprefix, diff.mnemonicPrefix, color.ui,
    // diff.external or core.quotePath says.
    out.error = runGit({QStringLiteral("-c"), QStringLiteral("core.quotePath=false"),
                        QStringLiteral("diff"), QStringLiteral("--no-color"),
                        QStringLiteral("--no-ext-diff"), QStringLiteral("--src-prefix=a/"),
                        QStringLiteral("--dst-prefix=b/"), QStringLiteral("--unified=0"), base},
                       8000, &diffOut);
    if (!out.error.isEmpty()) return out;
    const QStringList dlines =
        QString::fromUtf8(diffOut).split('\n', Qt::KeepEmptyParts);
    // Local, not static: two overlapping requests can run this concurrently.
    const QRegularExpression reFileHdr(R"(^\+\+\+ b/(.+)$)");
    const QRegularExpression reHunk(R"(^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@)");
    QString curFile;
    for (const QString &dl : dlines) {
        auto mf = reFileHdr.match(dl);
        if (mf.hasMatch()) { curFile = mf.captured(1); continue; }
        auto mh = reHunk.match(dl);
        if (mh.hasMatch() && !curFile.isEmpty()) {
            const int start = mh.captured(1).toInt();
            const int count = mh.captured(2).isEmpty()
                              ? 1 : mh.captured(2).toInt();
            // count=0 means pure deletion — nothing to attribute
            // to an added line; skip.
            if (count <= 0) continue;
            auto &set = out.lines[curFile];
            for (int i = 0; i < count; ++i) set.insert(start + i);
        }
    }
    return out;
}

void AuditDialog::requestRecentChangeSets(bool includeLines,
                                          std::function<void()> then) {
    m_recentScopeWaiters.append(std::move(then));
    if (!m_detectedTypes.contains("Git")) {
        m_recentFiles.clear();
        setRecentLines({});
        m_recentScopeError.clear();
        for (const auto &waiter : std::exchange(m_recentScopeWaiters, {})) waiter();
        return;
    }
    // A request already reading what this one needs serves it too.
    if (m_recentScopeInFlight && (m_recentScopeInFlightLines || !includeLines)) return;

    // While git runs, the recent filters stand down, as they do when it fails.
    m_recentFiles.clear();
    setRecentLines({});
    m_recentScopeError = QStringLiteral("reading git history");
    m_recentScopeInFlight = true;
    m_recentScopeInFlightLines = includeLines;
    const quint64 request = ++m_recentScopeRequest;

    auto result = std::make_shared<RecentChangeSets>();
    const QString projectPath = m_projectPath;
    const int commits = m_recentCommits;
    QThread *worker = QThread::create([result, projectPath, commits, includeLines]() {
        *result = readRecentChangeSets(projectPath, commits, includeLines);
    });
    // Same shape as requestDebtScan: the worker deletes itself, and if the
    // dialog closes first the `this` context drops the delivery.
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &QThread::finished, this, [this, request, result]() {
        if (request != m_recentScopeRequest) return;   // a later request supersedes
        m_recentScopeInFlight = false;
        m_recentFiles = std::move(result->files);
        setRecentLines(std::move(result->lines));
        m_recentScopeError = std::move(result->error);
        for (const auto &waiter : std::exchange(m_recentScopeWaiters, {})) waiter();
    }, Qt::QueuedConnection);
    startWaitedForAtQuit(worker);
}

void AuditDialog::runAudit() {
    m_results->clear();
    m_results->setVisible(true);
    m_progress->setVisible(true);
    m_statusLabel->setVisible(true);
    m_completedResults.clear();
    // ANTS-5202 — expanded rows are keyed per finding; a new run's findings
    // must not inherit the last run's expansion.
    m_expandedKeys.clear();
    // ANTS-5083 — inlineSuppressed() reads source lines through this cache
    // during the run; left over from the last run, it missed an inline
    // suppression added in between.
    m_fileLineCache.clear();
    m_learnedFps.forgetFiles();   // ANTS-7976
    m_cancelled = false;
    ++m_runGeneration;  // ANTS-5067 — a lane result from an earlier run is dropped
    // ANTS-5084 — reset before the git wait too: a Cancel during it must not
    // report the previous run's check or counts.
    m_lastStarted = -1;
    m_resultsByCheck.clear();
    m_checksRun = 0;
    m_totalSelected = 0;
    m_snapshotPersisted = false;  // see m_snapshotPersisted in auditdialog.h
    // ANTS-6621 — blame is keyed by file:line, and lines move between runs.
    m_blameCache.clear();
    ++m_blameGeneration;  // ANTS-6982 — a blame job still running fills nothing
    // ANTS-7313 — the SARIF export's git provenance (three git commands),
    // read once per run on a worker instead of on the GUI thread per export.
    m_vcsProvenance = runOnWorker([root = m_projectPath]() {
        return AuditEngine::buildVcsProvenanceBlock(root);
    });
    // Cancel becomes the primary action while a run is in-flight; Run
    // button stays visible but disabled so the button-row geometry
    // doesn't jump.
    if (m_cancelBtn) m_cancelBtn->setVisible(true);

    // Compute the "recent files" list if the user opted into scoped audit.
    // ANTS-5084 — the Since baseline pill reads the changed-line sets too;
    // clearing them under it hid every filed finding and wrote that count
    // to the trend file.
    // ANTS-5084 — git runs on a worker thread; the checks start once the sets
    // arrive, unless this run was cancelled or replaced meanwhile.
    if (m_recentOnly || m_sinceBaseline) {
        const quint64 generation = m_runGeneration;
        m_statusLabel->setFullText(QStringLiteral("Reading recent changes from git…"));
        requestRecentChangeSets(m_recentLinesOnly || m_sinceBaseline,
                                [this, generation]() {
            if (generation == m_runGeneration) startSelectedChecks();
        });
        return;
    }
    m_recentFiles.clear();
    setRecentLines({});
    m_recentScopeError.clear();
    startSelectedChecks();
}

void AuditDialog::startSelectedChecks() {
    m_totalSelected = 0;
    for (const auto &c : std::as_const(m_checks))
        if (c.toggle && c.toggle->isChecked()) ++m_totalSelected;

    if (m_totalSelected == 0) {
        m_statusLabel->setFullText("No checks selected.");
        m_progress->setVisible(false);
        return;
    }

    m_progress->setRange(0, m_totalSelected);
    m_progress->setValue(0);
    m_checksRun = 0;
    m_lastStarted = -1;
    m_runBtn->setEnabled(false);

    for (auto &c : m_checks)
        if (c.toggle) c.toggle->setEnabled(false);

    runNextCheck();
}

void AuditDialog::releaseCheckRun(CheckRun &run) {
    if (run.timeout) {
        run.timeout->stop();
        disconnect(run.timeout, nullptr, this, nullptr);
    }
    QProcess *process = run.process;
    if (!process) return;
    disconnect(process, nullptr, this, nullptr);
    if (process->state() == QProcess::NotRunning) {
        process->deleteLater();
        return;
    }
    // ANTS-5038 — TERM the whole group now, and KILL it when the leader exits
    // or the grace runs out. ANTS-7313 — nothing here waits: the GUI thread
    // used to block up to 1.5 s in waitForFinished.
    const qint64 pgid = process->processId();
    ProcessGroup::signalGroup(pgid, SIGTERM);
    auto *grace = new QTimer(process);
    grace->setSingleShot(true);
    connect(grace, &QTimer::timeout, process, [process, pgid]() {
        ProcessGroup::signalGroup(pgid, SIGKILL);
        process->kill();
    });
    connect(process, &QProcess::finished, process, [process, pgid]() {
        ProcessGroup::signalGroup(pgid, SIGKILL);
        process->deleteLater();
    });
    grace->start(kStopGraceMs);
}

void AuditDialog::cancelAudit() {
    // Idempotent — double-click on Cancel (or a race between the button
    // click and the check finishing) is harmless.
    if (m_cancelled) return;
    m_cancelled = true;
    ++m_runGeneration;  // ANTS-5067 — a lane still running delivers nothing

    // Each check in flight is quieted BEFORE we render, otherwise its queued
    // signals would re-enter the pipeline; its partial output is discarded.
    // It gets a sentinel row so the report makes the truncation obvious —
    // without this, cancelling produces an empty report indistinguishable
    // from "all checks passed", which is the opposite of what happened.
    for (const auto &run : m_running) {
        releaseCheckRun(*run);
        if (!run->process) ++m_abandonedLanes;   // a lane cannot be stopped
        CheckResult r = makeToolHealthWarning(m_checks[run->check],
                                              "Cancelled by user — partial results only");
        r.source = "audit";
        m_resultsByCheck.insert(run->check, r);
    }
    m_running.clear();

    // ANTS-1136 — finishRun saves no trend snapshot when this is set: a
    // cancelled run's partial counts would show as a drop.
    m_snapshotPersisted = true;
    finishRun();
    m_statusLabel->setFullText(
        QString("Audit cancelled after %1/%2 check(s).")
            .arg(m_checksRun).arg(m_totalSelected));
}

// The end of every run, finished or cancelled: persist, score, render, and
// put the buttons back to idle.
void AuditDialog::finishRun() {
    // ANTS-7313 — checks finish in any order; the report keeps catalogue order.
    for (CheckResult &r : m_resultsByCheck) m_completedResults.append(std::move(r));
    m_resultsByCheck.clear();
    // ANTS-1136 — flush rule-quality fires to disk at the end of every run,
    // cancelled ones included, so a SIGSEGV / SIGKILL / power loss before
    // clean shutdown doesn't lose the fire records. One save() per run keeps
    // disk traffic bounded while making the data durable.
    if (m_qualityTracker) m_qualityTracker->save();
    // ANTS-5041 — the corroboration shift, once per run, over every check's
    // findings, before the first render. Never per render: it is not
    // idempotent.
    QSet<QString> noisy;
    if (m_qualityTracker)
        for (const QString &id : m_qualityTracker->noisyRuleIds()) noisy.insert(id);
    AuditEngine::applyCorroborationShiftAcross(m_completedResults, noisy);
    // ANTS-6195 — the trend line's previous snapshot, read once per run and
    // before this run's is saved. A cancelled run (ANTS-1136), a New-only or
    // Since-baseline view, or a Recent-only run saves nothing: none is a full
    // count (ANTS-6621).
    m_trendPrev = loadLastSnapshot();
    if (!m_snapshotPersisted && !m_showNewOnly && !m_sinceBaseline && !m_recentOnly) {
        const SummaryCounts c = countFindings();
        TrendSnapshot s;
        s.timestamp = QDateTime::currentDateTime().toString(Qt::ISODate);
        s.total = c.total;
        std::copy(std::begin(c.bySev), std::end(c.bySev), s.bySev);
        appendSnapshot(s);
    }
    m_snapshotPersisted = true;
    renderResults();
    m_runBtn->setEnabled(true);
    if (m_cancelBtn)  m_cancelBtn->setVisible(false);
    m_reviewBtn->setVisible(true);
    if (m_autofixBtn) m_autofixBtn->setVisible(true);
    m_baselineBtn->setVisible(true);
    if (m_sarifBtn)   m_sarifBtn->setVisible(true);
    if (m_htmlBtn)    m_htmlBtn->setVisible(true);
    if (m_filterBar)  m_filterBar->setVisible(true);
    for (auto &c : m_checks)
        if (c.toggle) c.toggle->setEnabled(c.available);
}

void AuditDialog::runNextCheck() {
    // Cancellation short-circuit — cancelAudit() already stopped every
    // check in flight and rendered whatever completed.
    if (m_cancelled) return;

    for (;;) {
        // A check that is not light only ever starts alone, so the first run
        // tells whether one holds the slot.
        if (!m_running.empty() && !m_checks[m_running.front()->check].light)
            break;
        int next = m_lastStarted + 1;
        while (next < m_checks.size()
               && !(m_checks[next].toggle && m_checks[next].toggle->isChecked()))
            ++next;
        if (next >= m_checks.size()) {
            if (!m_running.empty()) break;
            m_progress->setValue(m_totalSelected);
            finishRun();
            return;
        }
        // It waits for the running checks to finish if it is not light, or if
        // the light slots are full. A cancelled run's lane still working
        // holds a slot too.
        if (!m_running.empty()
            && (!m_checks[next].light
                || m_running.size() + m_abandonedLanes >= kMaxLightChecks))
            break;
        m_lastStarted = next;
        startCheck(next);
    }

    QStringList names;
    for (const auto &run : m_running) names << m_checks[run->check].name;
    m_statusLabel->setFullText("Running: " + names.join(QStringLiteral(", ")) + "…");
    m_progress->setValue(m_checksRun);
}

AuditDialog::CheckRun *AuditDialog::runFor(int index) {
    for (const auto &run : m_running)
        if (run->check == index) return run.get();
    return nullptr;
}

void AuditDialog::startCheck(int index) {
    const AuditCheck &check = m_checks[index];
    m_running.push_back(std::make_unique<CheckRun>());
    CheckRun &run = *m_running.back();
    run.check = index;
    const quint64 generation = m_runGeneration;
    // Each check runs once per run, so its index and the run's generation
    // name it; a signal from an ended check finds no run.
    auto runOf = [this, index, generation]() -> CheckRun * {
        return generation == m_runGeneration ? runFor(index) : nullptr;
    };

    // In-process runner path — sidesteps QProcess entirely. Used by the
    // feature-coverage lanes whose logic is awkward to express in a
    // bash/grep/awk pipeline. Output is piped through the same
    // handleCheckOutput() post-processing the QProcess path uses, so
    // suppressions / path rules / dedup behave identically.
    //
    // ANTS-5067 — the runner reads the whole project, so it runs on a worker
    // thread and the GUI keeps painting and draining terminals. A result from
    // an earlier run (cancelled, or superseded by a new Run) is dropped by
    // generation. The worker deletes itself; if the dialog closes first, the
    // `this` context drops the delivery. Pattern: requestDebtScan.
    if (check.inProcessRunner) {
        const QString projectPath = m_projectPath;
        const auto runner = check.inProcessRunner;
        auto output = std::make_shared<QString>();
        QThread *worker = QThread::create([runner, projectPath, output]() {
            *output = runner(projectPath);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        connect(worker, &QThread::finished, this, [this, generation, index, output]() {
            if (generation != m_runGeneration) {
                // Abandoned by cancelAudit: its slot frees now.
                --m_abandonedLanes;
                if (!m_running.empty()) runNextCheck();
                return;
            }
            handleCheckOutput(index, *output);
        }, Qt::QueuedConnection);
        startWaitedForAtQuit(worker);
        return;
    }

    // ANTS-7313 — a fresh process per check, so a child that outlived
    // SIGKILL (a hung mount, ANTS-6621) never blocks a later check.
    auto *process = new QProcess(this);
    run.process = process;
    process->setWorkingDirectory(m_projectPath);
    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, runOf](int exitCode, QProcess::ExitStatus exitStatus) {
        if (CheckRun *r = runOf()) onCheckFinished(*r, exitCode, exitStatus);
    });
    connect(process, &QProcess::readyReadStandardOutput, this, [this, runOf]() {
        if (CheckRun *r = runOf()) onCheckOutputReady(*r, QProcess::StandardOutput);
    });
    connect(process, &QProcess::readyReadStandardError, this, [this, runOf]() {
        if (CheckRun *r = runOf()) onCheckOutputReady(*r, QProcess::StandardError);
    });
    // ANTS-7313 — a failed start arrives as a signal, so starting a check
    // never waits (waitForStarted held the GUI thread up to 5 s). Queued:
    // start() can emit it while runNextCheck is still scanning.
    connect(process, &QProcess::errorOccurred, this, [this, runOf](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        if (CheckRun *r = runOf())
            endCheck(r->check, makeToolHealthWarning(m_checks[r->check],
                                                     "Failed to start process"));
    }, Qt::QueuedConnection);

    run.timeout = new QTimer(process);
    run.timeout->setSingleShot(true);
    connect(run.timeout, &QTimer::timeout, this, [this, runOf]() {
        if (CheckRun *r = runOf()) onCheckTimedOut(*r);
    });
    run.timeout->start(check.timeoutMs);
    ProcessGroup::startsOwnGroup(*process);
    process->start("/bin/bash", {"-c", check.command});
}

void AuditDialog::onCheckTimedOut(CheckRun &run) {
    const int index = run.check;
    if (run.process) {
        onCheckOutputReady(run, QProcess::StandardOutput);
        onCheckOutputReady(run, QProcess::StandardError);
    }
    // The last line of each stream may be cut.
    const auto wholeLines = [](const QByteArray &bytes) {
        return QString::fromUtf8(bytes.first(bytes.lastIndexOf('\n') + 1));
    };
    QString output;
    if (!run.outputOverflowed)
        output = AuditEngine::mergeToolChannels(wholeLines(run.currentOutput),
                                                wholeLines(run.currentError));

    QString why = QString("Timed out (%1s) — tool-health issue, not a finding")
                      .arg(m_checks[index].timeoutMs / 1000);
    static const QRegularExpression progress(
        QRegularExpression::escape(kFilesCheckedMarker) + QStringLiteral("(\\d+) of (\\d+) files"));
    const qsizetype last = output.lastIndexOf(progress);
    if (last >= 0) {
        const QRegularExpressionMatch m = progress.match(output, last);
        const int checked = m.captured(1).toInt();
        const int files = m.captured(2).toInt();
        why += QStringLiteral(". %1 of %2 files checked, %3 left")
                   .arg(checked).arg(files).arg(files - checked);
    }
    handleCheckOutput(index, output, why);
}

void AuditDialog::endCheck(int index, CheckResult result) {
    const auto it = std::find_if(m_running.begin(), m_running.end(),
                                 [index](const auto &run) { return run->check == index; });
    if (it == m_running.end()) return;
    releaseCheckRun(**it);
    m_running.erase(it);
    m_resultsByCheck.insert(index, std::move(result));
    ++m_checksRun;
    runNextCheck();
}

void AuditDialog::onCheckOutputReady(CheckRun &run, QProcess::ProcessChannel channel) {
    if (run.outputOverflowed) return;
    if (channel == QProcess::StandardOutput)
        run.currentOutput.append(run.process->readAllStandardOutput());
    else
        run.currentError.append(run.process->readAllStandardError());
    if (run.currentOutput.size() + run.currentError.size() > MAX_TOOL_OUTPUT_BYTES) {
        run.outputOverflowed = true;
        if (run.process->state() != QProcess::NotRunning) {
            ProcessGroup::signalGroup(*run.process, SIGKILL);
            run.process->kill();
        }
    }
}

void AuditDialog::onCheckFinished(CheckRun &run, int exitCode, QProcess::ExitStatus exitStatus) {
    // Drain any tail data the readyRead slots haven't picked up yet.
    // Qt's docs allow data to remain readable on the process even
    // after finished() fires; without these calls we'd lose the last
    // few hundred bytes from fast-exiting tools.
    if (!run.outputOverflowed) {
        run.currentOutput.append(run.process->readAllStandardOutput());
        run.currentError.append(run.process->readAllStandardError());
    }

    const int index = run.check;
    const auto &check = m_checks[index];

    // Tool-health branch 1: output-cap breached. Tool was killed by the
    // drain slot when its accumulated bytes exceeded MAX_TOOL_OUTPUT_BYTES.
    if (run.outputOverflowed) {
        const qsizetype capMiB = MAX_TOOL_OUTPUT_BYTES / (1024 * 1024);
        endCheck(index, makeToolHealthWarning(check,
            QString("Output exceeded %1 MiB cap — tool-health issue, "
                    "not a finding").arg(capMiB)));
        return;
    }

    const bool external = AuditEngine::hasCheckerReport(check.id) || check.id == "vulture";
    // Tool-health branch 2: signal exit (segfault, SIGABRT, OOM-killed).
    // Distinguishes a tool bug from "tool ran cleanly with no findings."
    if (exitStatus == QProcess::CrashExit) {
        const QString errOut = QString::fromUtf8(run.currentError).trimmed();
        QString msg = "Tool crashed (signal exit) — tool-health issue, "
                      "not a finding";
        if (!external && !errOut.isEmpty())
            msg += "\n" + errOut;
        endCheck(index, makeToolHealthWarning(check, msg));
        return;
    }

    // ANTS-7313 — each raw buffer (up to the cap) is freed as soon as it is
    // converted, before parsing builds its own copies.
    QString output = QString::fromUtf8(std::exchange(run.currentOutput, {})).trimmed();
    const QString errOutput = QString::fromUtf8(std::exchange(run.currentError, {})).trimmed();

    if (external) {
        if (exitCode != 0 && (output.isEmpty() || exitCode != AuditEngine::findingsExitCode(check.id))) {
            endCheck(index, makeToolHealthWarning(check,
                QString("Check failed with exit code %1. Check the tool configuration.").arg(exitCode)));
            return;
        }
        handleCheckOutput(index, SecretRedact::scrub(output).text);
        return;
    }

    // Tool-health branch 3: non-zero exit, empty stdout, stderr text.
    // The tool errored out before producing findings (clang-tidy
    // missing compile_commands.json, semgrep failed to parse a rule,
    // etc.). Distinct from the "stderr is just diagnostic noise"
    // success case below.
    if (exitCode != 0 && output.isEmpty() && !errOutput.isEmpty()) {
        endCheck(index, makeToolHealthWarning(check,
            QString("Tool exited %1 with no findings on stdout — "
                    "tool-health issue, not a finding\n%2")
                .arg(exitCode).arg(errOutput)));
        return;
    }

    // Success path: fold stdout + stderr into one findings stream via the
    // shared engine helper so the headless runner (auditrunner.cpp) feeds
    // byte-identical input — ANTS-2118 closed the channel-merge divergence.
    output = AuditEngine::mergeToolChannels(output, errOutput);

    handleCheckOutput(index, output);
}

void AuditDialog::runChecksForTest(const QList<AuditCheck> &checks) {
    m_checks = checks;
    for (AuditCheck &c : m_checks) {
        c.toggle = new ToggleSwitch(this);
        c.toggle->setChecked(true);
    }
    runAudit();
}

bool AuditDialog::runFinishedForTest() const {
    return m_runBtn->isEnabled();
}

QStringList AuditDialog::checksInFlightForTest() const {
    QStringList ids;
    for (const auto &run : m_running) ids << m_checks[run->check].id;
    return ids;
}

void AuditDialog::handleCheckOutput(int index, const QString &output,
                                    const QString &incomplete) {
    // Drop racy callbacks arriving after the user cancelled — otherwise
    // a late-firing in-process runner could append a CheckResult behind
    // the "cancelled" sentinel.
    if (m_cancelled) return;
    const auto &check = m_checks[index];

    // Apply declarative post-filter (noise excludes, head caps, etc).
    // Line limits would cut a JSON document in half. Cap parsed findings below.
    const bool structured = AuditEngine::hasCheckerReport(check.id);
    const FilterResult filtered = structured ? FilterResult{output}
        : AuditEngine::applyFilter(output, check.filter, m_projectPath);

    CheckResult r;
    r.checkId   = check.id;
    r.checkName = check.name;
    r.category  = check.category;
    r.type      = check.type;
    r.severity  = check.severity;
    r.source    = AuditEngine::sourceForCheck(check.id);
    if (!structured && check.id != "vulture") r.output = filtered.body;
    r.warning   = false;

    // Parse body into structured findings. Apply in order:
    //   1. Suppress any finding whose dedup hash is in .audit_suppress
    //   2. Drop generated / path-rule-skipped findings
    //   3. Drop findings matched by .audit_allowlist.json
    //   4. Drop findings suppressed by inline directive in the file
    //   5. In "recent-only" mode: drop findings whose file isn't in the
    //      recent-commits set (unfiled findings always pass)
    //   6. Dedup within this single check (exact-duplicate message lines)
    QSet<QString> seenKeys;
    bool invalidReport = false;
    QList<Finding> parsed = AuditEngine::parseFindings(filtered.body, check, &invalidReport);
    if (invalidReport) {
        endCheck(index, makeToolHealthWarning(check,
            "Could not read the report. Check the tool version and output format."));
        return;
    }
    QSet<QString> recent;
    if (m_recentOnly) for (const QString &p : std::as_const(m_recentFiles)) recent.insert(p);
    // Mark suppressed instead of dropping so the SARIF export can surface
    // them via result.suppressions[] (SARIF §3.34). All user-facing render
    // paths (results pane, HTML export, summary) continue to filter on
    // isSuppressed and never display them.
    for (Finding &f : parsed) {
        f.context = m_learnedFps.contextAt(f.file, f.line);
        f.suppressed = isKeySuppressed(f);
        if (!f.suppressed && AuditProject::isQuiet(f, m_project.quietRules)) {
            f.suppressed = true;
            f.aiReasoning = QStringLiteral("kept quiet in the project's settings");
        }
    }
    // ANTS-1708 / ANTS-1820 — also honour the drift-resilient learned-FP
    // ledger, keyed by line-independent content fingerprint. Route through
    // the shared AuditEngine filter rather than inlining its body so the
    // GUI and the headless audit_run path stay in lockstep.
    AuditEngine::applyLearnedFpSuppressions(parsed, m_learnedFps);
    for (Finding &f : parsed) {
        if (!applyPathRules(f)) continue;       // generated files + path rules
        if (allowlisted(f)) continue;           // project-local allowlist
        if (inlineSuppressed(f)) continue;      // inline // ants-audit: disable ...
        if (m_recentOnly && m_recentScopeError.isEmpty() && !f.file.isEmpty()) {
            // Match by either exact path or project-relative path suffix.
            bool isRecent = recent.contains(f.file);
            QString matchedFile = f.file;
            if (!isRecent) {
                for (const QString &rf : std::as_const(m_recentFiles)) {
                    if (pathSuffixMatches(f.file, rf)) {
                        isRecent = true;
                        matchedFile = rf;
                        break;
                    }
                }
            }
            if (!isRecent) continue;

            // Stricter: drop findings whose line isn't within a diff hunk.
            if (m_recentLinesOnly && findingHasLine(f.line)) {
                const auto it = m_recentLines.constFind(matchedFile);
                if (it == m_recentLines.constEnd() || !it->contains(f.line))
                    continue;
            }
        }
        if (seenKeys.contains(f.dedupKey)) continue;
        seenKeys.insert(f.dedupKey);
        r.findings.append(f);
    }

    // Comment/string-aware filtering, for the checks that set codeLinesOnly
    // where they register (ANTS-6196).
    if (check.codeLinesOnly) dropFindingsInCommentsOrStrings(r, check);

    // Fold mypy "Library stubs not installed" repeats into one Info hint so
    // a missing-types nag doesn't eat 20 finding slots. When the
    // consolidator collapses ≥2 entries it stamps r.findingCountAuthored
    // = true with the pre-collapse count so the post-cap arithmetic
    // below leaves that value alone (ANTS-1343).
    consolidateMypyStubHints(r);

    // ANTS-5083 — a lane left uncapped on purpose (filter.maxLines = 0, the
    // contract-doc drift lanes, ANTS-3600 INV-10) keeps every finding; the
    // per-check cap would drop the alphabetically later docs again.
    if (check.filter.maxLines > 0)
        AuditEngine::capFindings(r, kMaxFindingsPerCheck);
    if (!r.findingCountAuthored)
        r.findingCount = r.findings.size() + r.omittedCount;

    if (!incomplete.isEmpty()) {
        if (r.findings.isEmpty()) {
            endCheck(index, makeToolHealthWarning(check, incomplete));
            return;
        }
        r.incomplete = incomplete;
    }

    // 0.6.31 self-learning — record one fire per finding so the per-rule
    // dashboard can compute fires-vs-suppressions over time. Skipped
    // for the omittedCount tail since those findings never had their
    // line text materialized; the LCS suggester needs the line.
    if (m_qualityTracker) {
        for (const Finding &f : std::as_const(r.findings)) {
            if (f.suppressed) continue;
            m_qualityTracker->recordFire(check.id, f.message);
        }
    }

    endCheck(index, std::move(r));
}

// ---------------------------------------------------------------------------
// Result rendering — sort by severity, summary banner, new-since-baseline tag
// ---------------------------------------------------------------------------

namespace auditdialogdetail {

QString trimmedHeading(const QString &heading) {
    QString out = heading;
    while (out.endsWith(QChar('\n')) || out.endsWith(QChar('\r'))) out.chop(1);
    return out;
}

bool aiConfigured(const Config &cfg) {
    return cfg.aiEnabled() && !cfg.aiEndpoint().isEmpty();
}

QString aiConfirmTarget(const Config &cfg) {
    const QString host = QUrl(cfg.aiEndpoint()).host();
    return host.isEmpty() ? cfg.aiEndpoint() : host;
}

QString aiModelOrDefault(const Config &cfg) {
    return cfg.aiModel().isEmpty() ? QStringLiteral("gpt-4o-mini") : cfg.aiModel();
}

bool confirmAiSend(QWidget *parent, const QString &title, const QString &question,
                   const QString &plaintextWarning) {
    const QString text = plaintextWarning.isEmpty()
        ? question : question + QStringLiteral("\n\n") + plaintextWarning;
    return QMessageBox::question(parent, title, text,
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes)
        == QMessageBox::Yes;
}

QString severityLabel(Severity s) {
    switch (s) {
        case Severity::Blocker:  return "BLOCKER";
        case Severity::Critical: return "CRITICAL";
        case Severity::Major:    return "MAJOR";
        case Severity::Minor:    return "MINOR";
        case Severity::Info:     return "INFO";
    }
    return "?";
}

QString severityColor(Severity s) {
    switch (s) {
        case Severity::Blocker:  return "#8B0000";
        case Severity::Critical: return "#E74856";
        case Severity::Major:    return "#FFA500";
        case Severity::Minor:    return "#FFD700";
        case Severity::Info:     return "#4CAF50";
    }
    return "#888";
}

QColor readableInk(const QColor &ink, const QColor &background) {
    return Themes::readable(ink, background, 4.5);   // WCAG AA for normal text
}

QString withReadableInks(const QString &html, const QColor &background) {
    // Text is escaped, so a '>' reached without passing a '<' closes a tag: a
    // colour named in the text on show never matches.
    static const QRegularExpression inkRe(
        QStringLiteral(R"((?<![-\w])color:(#[0-9A-Fa-f]{3,6})(?=[^<>]*>))"));
    QHash<QString, QString> inks;
    QString out;
    out.reserve(html.size());
    qsizetype copied = 0;
    for (auto it = inkRe.globalMatch(html); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        QString &ink = inks[m.captured(1)];
        if (ink.isEmpty()) ink = readableInk(QColor(m.captured(1)), background).name();
        out += QStringView(html).mid(copied, m.capturedStart(1) - copied);
        out += ink;
        copied = m.capturedEnd(1);
    }
    out += QStringView(html).mid(copied);
    return out;
}

QString confidenceColor(int confidence) {
    if (confidence >= kConfidenceHigh) return QStringLiteral("#4CAF50");
    if (confidence >= kConfidenceMedium) return QStringLiteral("#FFA500");
    return QStringLiteral("#E74856");
}

QString typeLabel(CheckType t) {
    switch (t) {
        case CheckType::Info:          return "info";
        case CheckType::CodeSmell:     return "smell";
        case CheckType::Bug:           return "bug";
        case CheckType::Hotspot:       return "hotspot";
        case CheckType::Vulnerability: return "vuln";
    }
    return "?";
}

} // namespace auditdialogdetail

Finding AuditDialog::findingForKey(const QString &key) const {
    const auto it = m_findingIndexByKey.constFind(key);
    if (it == m_findingIndexByKey.constEnd()) return {};
    const auto [ri, fi] = it.value();
    if (ri >= m_completedResults.size()) return {};
    const auto &findings = m_completedResults.at(ri).findings;
    if (fi >= findings.size() || findings.at(fi).dedupKey != key) return {};
    return findings.at(fi);
}

void AuditDialog::renderResults() {
    m_findingIndexByKey.clear();
    enrichFindings();
    // ANTS-7312 — each finding's suppression and baseline view, once per
    // render. Keyed by address, so nothing below copies a finding.
    m_filterMemo.clear();
    m_filterMemoOn = true;
    const auto memoOff = qScopeGuard([this] {
        m_filterMemoOn = false;
        m_filterMemo.clear();
    });

    // ANTS-1111's corroboration shift is not applied here. This runs on
    // every filter keystroke and the shift is not idempotent, so ANTS-5041
    // moved it to the run-completion paths (cancelAudit, runNextCheck).

    // Key→finding lookup for the anchor click handler.
    for (qsizetype ri = 0; ri < m_completedResults.size(); ++ri) {
        const auto &findings = m_completedResults.at(ri).findings;
        for (qsizetype fi = 0; fi < findings.size(); ++fi)
            m_findingIndexByKey.insert(findings.at(fi).dedupKey, {ri, fi});
    }

    // Sort: highest severity first, then by category, then by name.
    std::vector<const CheckResult *> sorted;
    sorted.reserve(static_cast<size_t>(m_completedResults.size()));
    for (const CheckResult &r : std::as_const(m_completedResults)) sorted.push_back(&r);
    std::sort(sorted.begin(), sorted.end(), [](const CheckResult *a, const CheckResult *b) {
        if (a->severity != b->severity) return a->severity > b->severity;
        if (a->category != b->category) return a->category < b->category;
        return a->checkName < b->checkName;
    });

    const SummaryCounts counts = countFindings();
    const auto checkCount = static_cast<qsizetype>(sorted.size());
    // ANTS-7312 — one document write: each append parsed its HTML on its own.
    QString html = summaryBannerHtml(counts, checkCount);
    for (const CheckResult *r : sorted) html += checkSectionHtml(*r);
    m_results->setHtml(withReadableInks(html, backgroundOf(m_results->viewport())));

    auto *sb = m_results->verticalScrollBar();
    if (sb) sb->setValue(0);

    m_statusLabel->setFullText(
        (m_recentScopeError.isEmpty()
             ? QString()
             : QStringLiteral("Changed-lines filter off (%1). ").arg(m_recentScopeError))
        + QString("Audit complete — %1 findings across %2 checks%3")
                           .arg(counts.total).arg(checkCount)
                           .arg(m_hasBaseline
                                ? QString(" (%1 new since baseline)").arg(counts.fresh)
                                : QString()));

    // Keep the batch-triage button label in sync with the visible set —
    // the count changes with every filter toggle and every triage verdict
    // applied. Cheap (one scan of findings) so unconditional is fine.
    refreshBatchTriageButton();
    refreshFoldRoadmapButton();
}

void AuditDialog::enrichFindings() {
    // Multi-tool correlation: group findings by {file, line}. When a pair is
    // flagged by two or more distinct tools, mark every finding on that line
    // as high-confidence. Elevates cross-validated findings above single-
    // tool noise and answers the user question "which of these should I
    // trust?" without changing the severity ordering.
    struct Bucket { QSet<QString> sources; QList<Finding*> fs; };
    QHash<QString, Bucket> byLoc;
    for (auto &r : m_completedResults) {
        for (Finding &f : r.findings) {
            if (f.file.isEmpty() || !findingHasLine(f.line)) continue;
            const QString k = f.file + ":" + QString::number(f.line);
            auto &b = byLoc[k];
            b.sources.insert(f.source);
            b.fs.append(&f);
        }
    }
    for (auto it = byLoc.begin(); it != byLoc.end(); ++it) {
        if (it.value().sources.size() >= 2)
            for (Finding *p : std::as_const(it.value().fs)) p->highConfidence = true;
    }

    // Enrichment pass: snippet + blame + confidence score, in place. Expensive
    // operations are bounded per run (blame runs once per file, ANTS-5040;
    // snippet reads are cached in m_fileLineCache). Skip when a finding
    // has no file:line — free-form findings don't benefit from enrichment.
    m_fileLineCache.clear();   // reset on every render — files may have changed
    QHash<QString, QString> resolved;   // ANTS-7312 — each file once per render
    int enriched = 0;
    const int kSnippetBudget = 300;        // per-render cap (cheap but bounded)
    for (auto &r : m_completedResults) {
        for (Finding &f : r.findings) {
            if (f.file.isEmpty() || !findingHasLine(f.line)) continue;
            if (enriched >= kSnippetBudget) break;
            // ANTS-7312 — only the snippet read needs the path; a filled
            // snippet resolved on an earlier render. A file deleted since
            // then gets one failed blame and an empty cache entry.
            if (f.snippet.isEmpty()) {
                auto abs = resolved.constFind(f.file);
                if (abs == resolved.constEnd())
                    abs = resolved.insert(f.file, resolveProjectPath(f.file));
                if (abs->isEmpty()) continue;  // traversal: skip enrichment entirely
                f.snippet = readSnippet(*abs, f.line, 3, &f.snippetStart);
            }
            // ANTS-7312 — a line a running job holds is not queued again. A
            // job from before runAudit's generation bump still holds its
            // lines; its finish clears them and re-renders, which queues them.
            if (f.blameSha.isEmpty() && !applyCachedBlame(f)
                && !m_blameInFlightLines.contains(blameKey(f.file, f.line)))
                m_blameQueue[f.file].insert(f.line);   // ANTS-5040
            ++enriched;
        }
    }
    startQueuedBlame();
    for (auto &r : m_completedResults)
        for (Finding &f : r.findings)
            f.confidence = computeConfidence(f);
}

bool AuditDialog::findingIsNew(const Finding &f) const {
    if (!m_hasBaseline) return true;
    const bool report = AuditEngine::hasCheckerReport(f.source);
    const QString tool = report ? f.source : f.checkId;
    // A baseline without a list of checks is older than these six checkers.
    const bool ran = m_baselineTools ? m_baselineTools->contains(tool)
                                     : !report && tool != "vulture";
    return ran && !m_baselineFingerprints.contains(f.dedupKey);
}

// Counts by severity. Only isFindingVisible's suppression and baseline
// halves apply: a severity pill hidden would zero its own count, and the
// trend snapshot finishRun saves must not depend on the pills or the text
// filter.
AuditDialog::SummaryCounts AuditDialog::countFindings() const {
    SummaryCounts c;
    for (const auto &r : m_completedResults) {
        if (r.warning) continue;
        for (const Finding &f : r.findings) {
            const FindingFilter ff = findingFilter(f);
            if (ff.suppressed) { ++c.suppressed; continue; }
            if (!ff.shown) continue;
            ++c.bySev[static_cast<int>(f.severity)];
            ++c.total;
            if (findingIsNew(f)) ++c.fresh;
        }
        if (r.omittedCount > 0 && !m_showNewOnly && !m_sinceBaseline) {
            // overflow beyond per-check cap — count toward its severity
            c.bySev[static_cast<int>(r.severity)] += r.omittedCount;
            c.total += r.omittedCount;
        }
    }
    return c;
}

QString AuditDialog::summaryBannerHtml(const SummaryCounts &c, qsizetype checkCount) const {
    const QString baselineLine = c.suppressed > 0
        ? QString("<br><span style='color:#888; font-size:10px;'>"
                  "%1 finding(s) suppressed · "
                  "%2 new since baseline</span>")
              .arg(c.suppressed).arg(m_hasBaseline ? c.fresh : 0)
        : (m_hasBaseline ? QString("<br><span style='color:#888; font-size:10px;'>"
                                   "%1 new since baseline</span>").arg(c.fresh)
                         : QString());
    QStringList sevCounts;
    for (const Severity s : {Severity::Blocker, Severity::Critical, Severity::Major,
                             Severity::Minor, Severity::Info})
        sevCounts << QString("<span style='color:%1;'>%2: %3</span>")
                         .arg(severityColor(s), severityLabel(s))
                         .arg(c.bySev[static_cast<int>(s)]);
    return QString(
        "<div style='padding:6px 10px; margin-bottom:10px; font-family:monospace;'>"
        "<b>Audit Summary</b> — %1 checks, %2 findings"
        "%3"
        "<br>"
        "%4"
        "%5"
        "</div>"
    ).arg(checkCount)
     .arg(c.total)
     .arg(m_showNewOnly ? " (new since baseline only)" : "")
     .arg(sevCounts.join(QStringLiteral(" · ")))
     .arg(baselineLine + noiseFloorLineHtml(c) + trendLineHtml(c));
}

// "Trend vs <date>": these counts against the previous run's snapshot,
// which finishRun read before saving this run's. ANTS-6982 — not under a
// filtered view: its counts are not a full run's, as the snapshot's are.
QString AuditDialog::trendLineHtml(const SummaryCounts &c) const {
    const TrendSnapshot &prev = m_trendPrev;
    if (prev.timestamp.isEmpty() || m_showNewOnly || m_sinceBaseline || m_recentOnly)
        return QString();
    auto delta = [](int cur, int was) {
        if (cur == was) return QString("±0");
        const int d = cur - was;
        return QString(d > 0 ? "+%1" : "%1").arg(d);
    };
    auto deltaColor = [](int cur, int was) {
        if (cur == was) return QStringLiteral("#888");
        return cur > was ? QStringLiteral("#E74856") : QStringLiteral("#4CAF50");
    };
    auto sevTrend = [&](Severity s, const char *abbr) {
        const int i = static_cast<int>(s);
        return QString("<span style='color:%1;'>%2</span> <span style='color:%3;'>%4</span>")
            .arg(severityColor(s), QLatin1String(abbr),
                 deltaColor(c.bySev[i], prev.bySev[i]), delta(c.bySev[i], prev.bySev[i]));
    };
    return QString(
        "<br><span style='font-size:10px;'>"
        "Trend vs %1:  "
        "Total <span style='color:%2;'>%3</span>  ·  %4  ·  %5  ·  %6"
        "</span>"
    ).arg(prev.timestamp.left(10).toHtmlEscaped(),   // ANTS-6621 — read from the project
          deltaColor(c.total, prev.total),
          delta(c.total, prev.total),
          sevTrend(Severity::Blocker, "BLK"),
          sevTrend(Severity::Critical, "CRT"),
          sevTrend(Severity::Major, "MAJ"));
}

// Noise-floor stat (0.6.44) — actionable% for this run plus a rolling
// 30-day average pulled from RuleQualityTracker. Denominator is every
// finding the pipeline surfaced BEFORE suppressions + AI-FALSE_POSITIVE
// verdicts were subtracted; numerator is what's left. This is the "how
// much of the output was signal?" single-number answer users keep
// asking for during review. Anchor from the 10th audit: 0/55
// actionable = 0% signal, which is the exact regime where deeper
// scrutiny is a waste — the stat makes that visible at a glance.
QString AuditDialog::noiseFloorLineHtml(const SummaryCounts &c) const {
    const int denominator = c.total + c.suppressed;
    if (denominator <= 0) return QString();
    int aiFalsePositiveCount = 0;
    for (const auto &r : m_completedResults) {
        if (r.warning) continue;
        for (const Finding &f : r.findings) {
            if (findingFilter(f).suppressed) continue;
            if (f.aiVerdict == "FALSE_POSITIVE") ++aiFalsePositiveCount;
        }
    }
    const int signalCount = std::max(0, c.total - aiFalsePositiveCount);
    const int actionablePct = (100 * signalCount) / denominator;

    // 30-day rolling average across RuleQualityTracker — sums the last
    // 30 days of fires vs suppressions to give "how noisy has this
    // project been lately?" as a peer comparison point.
    QString historySuffix;
    if (m_qualityTracker) {
        int fires = 0, suppressed = 0;
        for (const auto &s : m_qualityTracker->report()) {
            fires      += s.fires30d;
            suppressed += s.suppressions30d;
        }
        if (fires > 0) {
            historySuffix = QString(
                "  <span style='color:#888;'>· 30d avg %1% actionable "
                "(n=%2 fires)</span>"
            ).arg((100 * std::max(0, fires - suppressed)) / fires).arg(fires);
        }
    }

    const QString actionableColor =
        actionablePct >= 60 ? QStringLiteral("#4CAF50") :
        actionablePct >= 20 ? QStringLiteral("#FFA500") :
                              QStringLiteral("#E74856");
    QString details;
    if (c.suppressed > 0)
        details += QString(" · %1 suppressed").arg(c.suppressed);
    if (aiFalsePositiveCount > 0)
        details += QString(" · %1 AI-flagged FP").arg(aiFalsePositiveCount);
    return QString(
        "<br><span style='font-size:10px;'>Signal: "
        "<span style='color:%1; font-weight:bold;'>%2% actionable</span> "
        "(%3 / %4%5)%6</span>"
    ).arg(actionableColor,
          QString::number(actionablePct))
     .arg(signalCount)
     .arg(denominator)
     .arg(details)
     .arg(historySuffix);
}

QString AuditDialog::checkSectionHtml(const CheckResult &r) const {
    if (m_showNewOnly && m_hasBaseline
        && std::none_of(r.findings.cbegin(), r.findings.cend(),
                        [this](const Finding &f) { return findingIsNew(f); }))
        return QString();
    const bool clean = r.findings.isEmpty() && r.omittedCount == 0 && !r.warning;
    const QString color = r.warning ? "#E74856" : severityColor(r.severity);

    // Corroborated-finding count — same signal as the ★ badge, summarised
    // at the category level so the reader can prioritise at a glance.
    int corroborated = 0;
    for (const Finding &f : r.findings)
        if (f.highConfidence) ++corroborated;
    const QString corroSuffix = corroborated > 0
        ? QString(" <span title='Cross-validated by ≥2 tools' "
                  "style='color:#FFD700; font-size:10px;'>"
                  "(%1 corroborated)</span>").arg(corroborated)
        : QString();

    // Header
    QString html = QString(
        "<div style='margin-bottom:4px;'>"
        "<span style='color:%1; font-weight:bold;'>[%2] %3 — %4%5</span>%8"
        "<span style='color:#888; font-size:10px;'>  · %6 · %7</span>"
        "</div>"
    ).arg(color,
          severityLabel(r.severity),
          typeLabel(r.type).toUpper(),
          r.checkName.toHtmlEscaped(),
          r.warning ? " (tool issue)" : "",  // timeout or failed start (ANTS-5084)
          r.category.toHtmlEscaped(),
          r.source,
          corroSuffix);

    if (r.warning)
        return html + QString("<pre style='margin:2px 0 10px 10px; color:#c00;'>%1</pre>")
                          .arg(r.output.toHtmlEscaped());
    if (!r.incomplete.isEmpty())
        html += QString("<div style='margin:2px 0 2px 10px; color:#c00;'>%1</div>")
                    .arg(r.incomplete.toHtmlEscaped());
    if (clean)
        return html + "<div style='margin:2px 0 10px 10px; color:#888;'>"
                      "No issues found.</div>";

    // Sorting: within a check, higher confidence first when m_sortByConfidence.
    // Filtering: respects active severity pills and the text filter input.
    std::vector<const Finding*> sortedFindings;
    sortedFindings.reserve(r.findings.size());
    for (const Finding &f : r.findings) sortedFindings.push_back(&f);
    if (m_sortByConfidence) {
        std::stable_sort(sortedFindings.begin(), sortedFindings.end(),
            [](const Finding *a, const Finding *b) {
                return a->confidence > b->confidence;
            });
    }

    QStringList rows;
    for (const Finding *pf : sortedFindings) {
        const Finding &f = *pf;
        if (!isFindingVisible(f)) continue;
        rows << findingRowHtml(f);
    }
    if (r.omittedCount > 0 && !m_showNewOnly && !m_sinceBaseline) {
        rows << QString("<span style='color:#FFA500;'>… and %1 more (capped at %2 per check)</span>")
                .arg(r.omittedCount).arg(kMaxFindingsPerCheck);
    }
    if (rows.isEmpty()) return html;  // everything filtered out — header only
    return html + "<div style='margin:0 0 10px 10px;'><div style='white-space:pre-wrap; margin:0;'>"
                + rows.join("<br>") + "</div></div>";
}

// One finding's row:
//   confidence pip + file:line · message                  (header)
//   ★ cross-tool hit · NEW · blame tag                    (inline tags)
//   [details] snippet (±3) + ai triage button             (collapsed)
QString AuditDialog::findingRowHtml(const Finding &f) const {
    const bool isNew = m_hasBaseline && findingIsNew(f);
    const QString loc = f.file.isEmpty()
                      ? QString()
                      : (findingHasLine(f.line)
                         ? QString("<span style='color:#89B4FA;'>%1:%2</span>  ")
                             .arg(f.file.toHtmlEscaped(), QString::number(f.line))
                         : QString("<span style='color:#89B4FA;'>%1</span>  ")
                             .arg(f.file.toHtmlEscaped()));

    // Confidence pip — small colored dot with the numeric score on hover.
    const QString pipColor = confidenceColor(f.confidence);
    const QString pip = QString(
        "<span title='Confidence %1/100' style='color:%2; "
        "font-family:monospace; font-size:11px; font-weight:bold;'>"
        "●</span><span style='color:#666; font-size:9px;'>%1</span>  ")
        .arg(f.confidence).arg(pipColor);

    // Dedup-key suppress anchor.
    const QString keyAnchor = QString(
        "<a href='ants-suppress://%1' style='color:#666; "
        "font-size:9px; text-decoration:none;' "
        "title='Click to suppress this finding'>%1</a>")
        .arg(f.dedupKey);
    const QString confTag = f.highConfidence
        ? QStringLiteral(" <span style='color:#FFD700; font-weight:bold;'"
                         " title='Flagged by 2+ tools'>★</span>")
        : QString();
    // Blame tag — "by <author> · <date> · <sha>"
    QString blameTag;
    if (!f.blameSha.isEmpty()) {
        QStringList parts;
        if (!f.blameAuthor.isEmpty()) parts << f.blameAuthor;
        if (!f.blameDate.isEmpty())   parts << f.blameDate;
        parts << f.blameSha;
        blameTag = QString(" <span style='color:#888; font-size:9px;' "
                           "title='git blame'>[%1]</span>")
                       .arg(parts.join(" · ").toHtmlEscaped());
    }
    // AI triage verdict badge (if previously triaged).
    QString verdictBadge;
    if (!f.aiVerdict.isEmpty()) {
        QString vc = "#888";
        if (f.aiVerdict == "TRUE_POSITIVE")  vc = "#E74856";
        if (f.aiVerdict == "FALSE_POSITIVE") vc = "#4CAF50";
        if (f.aiVerdict == "NEEDS_REVIEW")   vc = "#FFA500";
        QString verdictLabel = f.aiVerdict;
        verdictLabel.replace('_', ' ');
        // ANTS-1830 — double-quote the title attribute. toHtmlEscaped()
        // escapes " but NOT ', so the untrusted aiReasoning (from the AI
        // endpoint, reachable via prompt-injection from the audited
        // project's own source) could break out of a single-quoted
        // attribute. Double quotes + the existing escaping close that.
        verdictBadge = QString(
            " <span style=\"color:%1; font-size:9px; font-weight:bold;\" "
            "title=\"AI triage: %2/100 — %3\">%4</span>")
            .arg(vc, QString::number(f.aiConfidence),
                 f.aiReasoning.left(160).toHtmlEscaped(),
                 verdictLabel);
    }

    // Clickable "details" toggle — shows snippet + AI-triage link.
    const bool expanded = m_expandedKeys.contains(f.dedupKey);
    const QString toggleAnchor = QString(
        " <a href='ants-expand://%1' style='color:#666; font-size:9px; "
        "text-decoration:none;' title='%2 context'>%3</a>")
        .arg(f.dedupKey,
             expanded ? "Hide" : "Show",
             expanded ? "[hide]" : "[details]");

    QString header = QString("%1%2%3%4%5%6  %7%8")
                        .arg(pip, loc,
                             f.message.toHtmlEscaped(),
                             confTag, blameTag, verdictBadge,
                             keyAnchor, toggleAnchor);
    if (isNew)
        header += " <span style='color:#4CAF50; font-weight:bold;'>NEW</span>";

    if (expanded && (!f.snippet.isEmpty() || !f.aiVerdict.isEmpty())) {
        QString body;
        if (!f.snippet.isEmpty()) {
            // Render snippet with line numbers; highlight the finding line.
            QStringList lines = f.snippet.split('\n');
            QStringList numbered;
            for (int i = 0; i < lines.size(); ++i) {
                const int ln = f.snippetStart + i;
                const bool hit = (ln == f.line);
                const QString marker = hit ? "▸" : " ";
                const QString bg = hit
                    ? "font-weight:bold;"
                    : "color:#999;";
                numbered << QString(
                    "<span style='%1 font-family:monospace; "
                    "font-size:11px;'>%2 %3 %4</span>")
                    .arg(bg,
                         QString::number(ln).rightJustified(5),
                         marker,
                         lines[i].toHtmlEscaped());
            }
            body += "<div style='margin:4px 0 4px 24px; padding:6px; "
                    "border-left:2px solid #444;'>"
                    + numbered.join("<br>") + "</div>";
        }
        // AI triage action link (always shown when expanded) — sends
        // the finding to the configured AI endpoint on click.
        QString triageLink;
        if (f.aiVerdict.isEmpty()) {
            triageLink = QString(
                "<a href='ants-triage://%1' style='color:#89B4FA; "
                "font-size:10px;'>🧠 Triage with AI</a>").arg(f.dedupKey);
        } else {
            triageLink = QString(
                "<span style='color:#888; font-size:10px;'>"
                "AI triage: %1 (%2/100) — %3</span>")
                .arg(f.aiVerdict, QString::number(f.aiConfidence),
                     f.aiReasoning.left(220).toHtmlEscaped());
        }
        // ANTS-1257 — "Allow this finding" — appends a matching
        // entry to .audit_allowlist.json so future runs drop it.
        const QString allowLink = QString(
            "  <a href='ants-allow://%1' style='color:#FFA500; "
            "font-size:10px;' title='Permanently allowlist this "
            "finding (writes .audit_allowlist.json)'>📥 Allow "
            "this finding</a>").arg(f.dedupKey);
        body += "<div style='margin:2px 0 6px 24px; font-size:10px;'>"
              + triageLink + allowLink + "</div>";
        header += "<br>" + body;
    }
    return header;
}

// ---------------------------------------------------------------------------
// Feature-coverage lane runners
// ---------------------------------------------------------------------------
//
// Thin shims over featurecoverage.cpp so the inProcessRunner callable
// has the expected signature. The actual logic (file walk, token
// extraction, fuzzy match) lives in featurecoverage.cpp where it can
// be exercised by the feature test without linking QtWidgets.

QString AuditDialog::runSpecDriftCheck(const QString &projectPath) {
    return FeatureCoverage::runSpecDriftCheck(projectPath);
}

// ANTS-3600 — thin forwarder to the pure runner in ants_audit_lib, mirroring
// runSpecDriftCheck. All logic lives in FeatureCoverage so it is headless-
// testable without QtWidgets.
QString AuditDialog::runContractDocDriftStandardsCheck(const QString &projectPath) {
    return FeatureCoverage::runContractDocDriftStandardsCheck(projectPath);
}

QString AuditDialog::runContractDocDriftSpecsCheck(const QString &projectPath) {
    return FeatureCoverage::runContractDocDriftSpecsCheck(projectPath);
}

QString AuditDialog::runChangelogCoverageCheck(const QString &projectPath) {
    return FeatureCoverage::runChangelogCoverageCheck(projectPath);
}

