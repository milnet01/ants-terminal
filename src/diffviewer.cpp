#include <QCoreApplication>
#include "diffviewer.h"

#include "changesteps.h"
#include "claudetranscriptwatch.h"
#include "clipboardguard.h"
#include "config.h"
#include "dialogchrome.h"
#include "diffblocks.h"
#include "diffcommentspanel.h"
#include "diffrisks.h"
#include "filemap.h"      // countLines
#include "futurecallback.h"  // ANTS-7956 — work off the GUI thread
#include "themes.h"
#include "treewatcher.h"
#include "gitwrap.h"    // ANTS-7294 — the shared git path parsers
#include "hostexec.h"   // ANTS-5598 — git and gh run on the host inside a Flatpak
#include "reviewwip.h"  // ANTS-6806 — the Work in progress lines
#include "projectsettings.h"
#include "secretredact.h"
#include "specscan.h"

#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QDateTime>
#include <QHash>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTextBrowser>
#include <QTextDocument>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>
#include <type_traits>
#include <utility>

#ifdef __GLIBC__
#include <malloc.h>
#endif

namespace diffviewer {

// Everything between here and show() is internal to this translation unit.
// An anonymous namespace rather than `static` on each: same linkage, and it
// covers ProbeHost, which `static` cannot express for a class.
namespace {

// ANTS-1965 / ANTS-1966 — deterministic, anchor-safe id for a repo-
// relative path. Hex-encoding the UTF-8 bytes is injective (no two
// distinct paths collide) and yields only [0-9a-f], so the result is
// always a valid HTML anchor name. Both the `<a href="#…">` link in the
// Status / diffstat lists and the `<a name="…">` target at the file's
// patch are built from this, so a click always lands on the matching
// hunk.
QString fileAnchorId(const QString &path) {
    return QStringLiteral("f-") + QString::fromLatin1(path.toUtf8().toHex());
}

// Size limits shown to the user in the diff text. Each byte count and its
// label sit together, so a message cannot name a different limit than the
// code applies.
constexpr qsizetype kMaxProbeBytes = 1024LL * 1024;   // git output kept per probe
constexpr QLatin1String kMaxProbeLabel("1 MiB");
constexpr qint64 kNewFileCapBytes = 200LL * 1024;     // untracked file shown
constexpr QLatin1String kNewFileCapLabel("200 KB");

// One git child of the dialog's probes: parented to `host`, run in `cwd`
// with `env`. The caller connects its signals, then starts it.
QProcess *makeGitProcess(QObject *host, const QString &cwd,
                         const QProcessEnvironment &env,
                         const QStringList &args) {
    auto *p = new QProcess(host);
    p->setWorkingDirectory(cwd);
    p->setProcessEnvironment(env);
    p->setProgram(QStringLiteral("git"));
    p->setArguments(args);
    return p;
}

// ANTS-5128 — owner of the dialog's git probe QProcesses, which cancels
// them in its own destructor. A QProcess still running when it is
// destroyed is killed by ~QProcess, which emits finished() from inside
// that destructor — straight into the probe handlers below, which touch
// the dialog they are parented to. By then the dialog is mid-teardown:
// ~QWidget is what deletes the children, so the object has already
// degraded to QWidget and the handlers' QPointer<QDialog> downcast is
// undefined behaviour (UBSan vptr, CI run 34650028988; green locally
// only because a probe on a small repo finishes before the close).
// Cancelling here runs before any of that, on every destruction path —
// the Close button, the parent window, application exit.
class ProbeHost : public QObject {
public:
    explicit ProbeHost(QObject *parent) : QObject(parent) {}

    ~ProbeHost() override {
        const auto procs = findChildren<QProcess *>();
        for (QProcess *p : procs) {
            // Disconnect FIRST: kill() below makes the process finish, and
            // a still-connected handler would run exactly as it does in
            // the defect.
            p->disconnect();
            if (p->state() == QProcess::NotRunning) continue;
            p->kill();
            // Reap it, so ~QProcess sees a finished process and neither
            // warns nor emits. The child is already dead; this is a bound,
            // not a wait.
            p->waitForFinished(200);
        }
    }
};

// ANTS-3632 — total line count of a working-tree file, for the "(N lines)"
// suffix in the Status list. Returns -1 when the count would be absent or
// meaningless, and the caller then renders no suffix: a deleted path, an
// unreadable file, a binary, or one over countLines' size limit. Failing soft
// matters more than completeness here — a wrong number next to a filename
// is worse than no number.
int fileLineCountUncached(const QString &absPath) {
    QFile f(absPath);
    if (!f.open(QIODevice::ReadOnly)) return -1;
    return static_cast<int>(FileMap::countLines(f));
}

// ANTS-5109 — every refresh re-read every Status file in full to count its
// lines. The count is remembered per path, keyed on size and mtime, so an
// unchanged file is not read again. GUI-thread only, like its caller; the
// cache is dropped whole past kMaxCached entries rather than tracked LRU.
int fileLineCount(const QString &absPath) {
    struct Cached { qint64 size; qint64 mtimeMs; int lines; };
    static QHash<QString, Cached> cache;
    constexpr int kMaxCached = 4096;
    const QFileInfo fi(absPath);
    // Only a regular file: opening a FIFO (an untracked symlink to one)
    // blocks the GUI thread until a writer appears.
    if (!fi.isFile()) return -1;
    const qint64 size = fi.size();
    const qint64 mtimeMs = fi.lastModified().toMSecsSinceEpoch();
    const auto it = cache.constFind(absPath);
    if (it != cache.constEnd() && it->size == size && it->mtimeMs == mtimeMs)
        return it->lines;
    const int lines = fileLineCountUncached(absPath);
    if (cache.size() >= kMaxCached) cache.clear();
    cache.insert(absPath, Cached{size, mtimeMs, lines});
    return lines;
}

// " (N lines)" for a repo-relative path, or empty when the count is
// unavailable (see fileLineCount).
QString lineCountSuffix(const QString &baseDir, const QString &rel) {
    const QString key = rel.trimmed();
    if (key.isEmpty() || key.endsWith('/')) return {};
    const int n = fileLineCount(baseDir + QLatin1Char('/') + key);
    if (n < 0) return {};
    return QStringLiteral(" (%1 line%2)").arg(n).arg(n == 1 ? "" : "s");
}

// ANTS-6620 — a path as `git status --short` prints it. Git wraps a path
// holding a space, a quote, a backslash or a control byte in double quotes
// with C escapes (`\t`, `\"`, `\\`, `\ooo` octal bytes); any other path
// is returned as it stands.
QString statusPath(const QString &raw) {
    return GitWrap::unquotePath(raw.trimmed());   // ANTS-7294 — one decoder
}

// The untracked files a porcelain status lists (`?? <path>`), repo-relative.
// A directory entry (`dir/`) is left out: it gets no New-files hunk, so no
// jump target either.
QStringList untrackedFiles(const QString &status) {
    QStringList out;
    for (const QString &line : status.split('\n')) {
        if (!line.startsWith(QStringLiteral("?? "))) continue;
        const QString rel = statusPath(line.mid(3));
        if (!rel.isEmpty() && !rel.endsWith('/')) out << rel;
    }
    return out;
}

// Shared state for one refresh round's async probes. When all finish (or
// error out), finalize renders the viewer HTML from it and re-installs the
// copy handler. Held by std::shared_ptr because the probe handlers outlive
// any single QProcess callback.
//
// Each refresh round gets a fresh ProbeState, so a probe that outlives the
// next refresh can't count down the new round's `pending` and render
// half-populated HTML; the generation counter discards an older round.
struct ProbeState {
    QString cwd;
    QString status;
    QString diff;
    QByteArray rawDiff;
    QByteArray unstaged;
    bool unstagedCut = false;
    bool diffReady = false;
    bool unstagedReady = false;
    QList<diffblocks::Block> blocks;
    QString unpushed;
    QString branches;        // git for-each-ref refs/heads
    QString crossUnpushed;   // git log --branches --not --remotes
    // ANTS-6983 — git rev-parse --show-toplevel: the folder the status
    // and diff paths are relative to, so the files are read from it.
    QString topLevel;
    // The roadmap's id -> headline map, for the Work in progress section.
    QHash<QString, QString> headlines;
    QList<diffrisks::Mark> marks;
    QList<changesteps::Group> groups;
    bool byStep = false;
    bool chatCut = false;
    // One per runAsync(...) call at the end of startRound; startHeadlines
    // adds one when it has to read the roadmap.
    int pending = 7;
    quint64 generation = 0;      // ANTS-5059 — which refresh round
    bool diffTruncated = false;  // ANTS-5059 — diff cut at the cap
    // What `diff` holds: its section's title and the command that prints it
    // whole. showCommit() names its own.
    QString diffTitle = QStringLiteral("Diff");
    QString diffCommand = QStringLiteral("git diff");
};

QString reviewName(const QString &name) {
    static const QRegularExpression controls(QStringLiteral(R"([\p{Cc}\p{Cf}\p{Zl}\p{Zp}])"));
    return SecretRedact::scrub(name).text.replace(controls, QStringLiteral("�"));
}

// What to call a specification: its id where the file name starts with one.
QString specName(const QString &fileName) {
    static const QRegularExpression id(QStringLiteral("^[A-Z][A-Z0-9_]*-[0-9]+(?=-)"));
    const QString stem = SpecScan::id(fileName);
    const auto match = id.match(stem);
    return reviewName(match.hasMatch() ? match.captured() : stem);
}

// The Review Changes HTML for one finished round. `untracked` is
// untrackedFiles(state->status), which the caller has already worked out.
QString renderHtml(const ProbeState *state, const QStringList &untracked,
                   const Theme &lth) {
    QString html = QStringLiteral("<pre style='color: %1; background: %2;'>")
                       .arg(lth.textPrimary.name(), lth.bgPrimary.name());
    auto sectionHeader = [&lth](const QString &title) {
        return QStringLiteral("<span style='color: %1; font-weight:600;'>"
                              "━━ %2 ━━</span>\n")
            .arg(lth.ansi[6].name(), title.toHtmlEscaped());
    };
    auto section = [&html, &sectionHeader](const QString &title) {
        html += sectionHeader(title);
    };

    // ANTS-1965 / ANTS-1966 — paths that have a jump target (a diff
    // hunk or a New-files synthetic hunk). Only these get clickable
    // links, so there are never dead links. The key is the repo-
    // relative path, identical across the Status list, the diff
    // --stat list, and the `diff --git … b/<path>` header.
    // A combined conflict patch needs its own path or it joins the previous file's step.
    auto patchPath = [state](const QString &line) {
        if (state->byStep && (line.startsWith("diff --cc ") || line.startsWith("diff --combined ")))
            return GitWrap::unquotePath(line.mid(line.indexOf(' ', 5) + 1));
        return GitWrap::diffGitHeaderPath(line);
    };
    QSet<QString> anchoredPaths;
    for (const QString &dl : state->diff.split('\n')) {
        const QString p = patchPath(dl);
        if (!p.isEmpty()) anchoredPaths.insert(p);
    }
    // Render `shown` as a link to `path`'s target when it has one,
    // else as plain escaped text. color:inherit keeps it in the
    // section's colour; the underline signals it's clickable.
    auto fileLink = [&anchoredPaths](const QString &path,
                                     const QString &shown) -> QString {
        const QString key = path.trimmed();
        QString esc = shown.toHtmlEscaped();   // non-const: `return esc` moves
        if (!anchoredPaths.contains(key)) return esc;
        return QStringLiteral("<a href='#%1'>%2</a>")
            .arg(fileAnchorId(key), esc);
    };

    // ANTS-3632 — dimmed " (N lines)" after a Status entry, so the
    // filename stays the thing the eye lands on. Empty when the count
    // is unavailable (deleted / binary / unreadable / oversized).
    // ANTS-5109 — counted for the first kMaxCountedEntries only, so a
    // Status list of thousands does not stat and scan them all.
    constexpr int kMaxCountedEntries = 500;
    int countedEntries = 0;
    // ANTS-6983 — status and diff paths are repo-root relative.
    const QString baseDir = state->topLevel.isEmpty() ? state->cwd : state->topLevel;
    auto countSuffix = [&baseDir, &lth, &countedEntries](const QString &path) -> QString {
        if (++countedEntries > kMaxCountedEntries) return {};
        const QString s = lineCountSuffix(baseDir, path);
        if (s.isEmpty()) return {};
        return QStringLiteral("<span style='color: %1;'>%2</span>")
            .arg(lth.textSecondary.name(), s.toHtmlEscaped());
    };

    QHash<QString, QString> notes;
    for (const auto &mark : state->marks) {
        if (!mark.path.isEmpty())
            notes.insert(mark.path, QStringLiteral("<span style='color: %1;'>%2</span>\n")
                .arg(lth.ansi[6].name(), mark.text.toHtmlEscaped()));
    }

    // ANTS-1886 — new (untracked) files: render each as a synthetic
    // addition diff so their content is visible, not just a bare path.
    // A binary file gets a one-line summary; one over kNewFileCapBytes is
    // cut there and its hunk header says so.
    // ANTS-6925 — rendered before Status, so only the files it shows
    // join anchoredPaths; it is appended after Diff.
    QHash<QString, QString> patches;
    QString newFiles;
    if (!untracked.isEmpty()) {
        if (!state->byStep) newFiles += sectionHeader(QStringLiteral("New files"));
        // ANTS-6514 — the GUI thread reads and renders at most this
        // many files and about this much of their content.
        constexpr int kMaxNewFiles = 50;
        constexpr qint64 kMaxNewFileBytes = 1024LL * 1024;
        int shown = 0;
        qint64 shownBytes = 0;
        for (const QString &rel : untracked) {
            if (shown == kMaxNewFiles || shownBytes >= kMaxNewFileBytes) break;
            ++shown;
            // ANTS-1965 — jump target so the Status link for an
            // untracked file lands on its synthetic hunk.
            anchoredPaths.insert(rel);
            QString &newFilesHtml = state->byStep ? patches[rel] : newFiles;
            newFilesHtml += QStringLiteral("<a name='%1'></a>")
                        .arg(fileAnchorId(rel));
            const QString abs = baseDir + '/' + rel;
            QFile nf(abs);
            // A FIFO (via an untracked symlink) would block open()
            // on the GUI thread; read regular files only.
            if (!QFileInfo(abs).isFile() || !nf.open(QIODevice::ReadOnly)) {
                newFilesHtml += QStringLiteral("<span style='color: %1;'>%2 (unreadable)</span>\n")
                            .arg(lth.textSecondary.name(), rel.toHtmlEscaped());
                continue;
            }
            const QByteArray raw = nf.read(kNewFileCapBytes + 1);
            nf.close();
            shownBytes += raw.size();
            const bool truncated = (raw.size() > kNewFileCapBytes);
            const QByteArray body = truncated ? raw.left(kNewFileCapBytes) : raw;
            if (body.contains('\0')) {
                newFilesHtml += QStringLiteral(
                            "<span style='color: %1;'>diff --git a/%2 b/%2"
                            " (binary, %3 bytes)</span>\n")
                            .arg(lth.ansi[3].name(), rel.toHtmlEscaped())
                            .arg(QFileInfo(abs).size());
                newFilesHtml += notes.value(rel);
                continue;
            }
            QStringList bodyLines = QString::fromUtf8(body).split('\n');
            // What follows the last line break is not a line.
            if (bodyLines.last().isEmpty()) bodyLines.removeLast();
            newFilesHtml += QStringLiteral(
                        "<span style='color: %1;'>diff --git a/%2 b/%2</span>\n%3"
                        "<span style='color: %1;'>--- /dev/null</span>\n"
                        "<span style='color: %1;'>+++ b/%2</span>\n")
                        .arg(lth.ansi[3].name(), rel.toHtmlEscaped(), notes.value(rel));
            newFilesHtml += QStringLiteral(
                        "<span style='color: %1;'>@@ -0,0 +1,%2 @@%3</span>\n")
                        .arg(lth.ansi[4].name())
                        .arg(bodyLines.size())
                        .arg(truncated
                             ? QStringLiteral(" (truncated at %1)").arg(kNewFileCapLabel)
                             : QString{});
            const QString addColor = lth.ansi[2].name();
            for (const QString &ln : bodyLines)
                newFilesHtml += QStringLiteral("<span style='color: %1;'>+%2</span>\n")
                            .arg(addColor, ln.toHtmlEscaped());
        }
        if (shown < untracked.size())
            newFiles += QStringLiteral(
                "<span style='color: %1;'>… %2 more new files not shown — run "
                "git status in a terminal for the rest.</span>\n")
                .arg(lth.ansi[3].name())
                .arg(untracked.size() - shown);
    }

    // ANTS-6806 — name the uncommitted work the way its commit will be
    // named: "<ID>: <summary>" per roadmap id the diff adds.
    if (!state->headlines.isEmpty()) {
        const QStringList wip = reviewwip::lines(state->diff, state->headlines);
        if (!wip.isEmpty()) {
            section(QStringLiteral("Work in progress"));
            constexpr int kMaxWipLines = 20;
            for (int i = 0; i < wip.size() && i < kMaxWipLines; ++i) {
                const QString &w = wip.at(i);
                const qsizetype colon = w.indexOf(QStringLiteral(": "));
                html += QStringLiteral("<span style='color: %1;'>%2</span>%3\n")
                            .arg(lth.ansi[4].name(), w.left(colon).toHtmlEscaped(),
                                 w.mid(colon).toHtmlEscaped());
            }
            if (wip.size() > kMaxWipLines)
                html += QStringLiteral("<span style='color: %1;'>… %2 more</span>\n")
                            .arg(lth.textSecondary.name())
                            .arg(wip.size() - kMaxWipLines);
            html += "\n";
        }
    }
    if (!state->marks.isEmpty()) {
        section(QStringLiteral("Worth a closer look"));
        constexpr int maxRows = 12;
        for (const auto &mark : state->marks.mid(0, maxRows)) {
            if (!mark.path.isEmpty())
                html += fileLink(mark.path, reviewName(mark.path)) + " — ";
            html += mark.text.toHtmlEscaped() + "\n";
        }
        if (state->marks.size() > maxRows)
            html += QStringLiteral("<span style='color: %1;'>… %2 more</span>\n")
                .arg(lth.textSecondary.name()).arg(state->marks.size() - maxRows);
        html += "\n";
    }
    QHash<QString, QString> rows;
    if (!state->status.isEmpty()) {
        if (!state->byStep) section(QStringLiteral("Status"));
        for (const QString &line : state->status.split('\n')) {
            QString esc = line.toHtmlEscaped();
            if (line.startsWith("##")) {
                html += QStringLiteral("<span style='color: %1;'>")
                            .arg(lth.ansi[4].name()) + esc + "</span>\n";
            } else if (line.startsWith("?? ")) {
                // Untracked new file — swap the cryptic ?? for a readable
                // NF marker; the path links to its New-files hunk.
                const QString rel = statusPath(line.mid(3));   // ANTS-6620
                QString &row = state->byStep ? rows[rel] : html;
                row += QStringLiteral("<span style='color: %1;'>NF</span> ")
                            .arg(lth.ansi[2].name())
                     + fileLink(rel, line.mid(3))
                     + countSuffix(rel);
                if (!state->byStep) row += "\n";
            } else if (line.size() > 3) {
                // Porcelain short: 2 status chars + space + path. Keep the
                // status code as plain text; link the path to its diff
                // hunk. For renames ("old -> new") the target is the new
                // path, so link on that while keeping the full text shown.
                const QString code = line.left(3);
                const QString path = line.mid(3);
                const int arrow = path.indexOf(QStringLiteral(" -> "));
                const QString key =   // ANTS-6620 — unquoted
                    statusPath(arrow >= 0 ? path.mid(arrow + 4) : path);
                QString &row = state->byStep ? rows[key] : html;
                row += code.toHtmlEscaped() + fileLink(key, path);
                // ANTS-3632 — size of the file as it stands now. Keyed on
                // the NEW path so a rename reports the file that exists.
                // A staged deletion ("D ") has no working-tree file, so
                // fileLineCount fails soft and no suffix is appended.
                row += countSuffix(key);
                if (!state->byStep) row += "\n";
            } else {
                html += esc + "\n";
            }
        }
        html += "\n";
    }
    const auto listStart = html.size();
    if (!state->unpushed.isEmpty()) {
        section(QStringLiteral("Unpushed commits (current branch)"));
        for (const QString &line : state->unpushed.split('\n'))
            html += QStringLiteral("<span style='color: %1;'>")
                        .arg(lth.ansi[3].name())
                 + line.toHtmlEscaped() + "</span>\n";
        html += "\n";
    }
    if (!state->branches.isEmpty()) {
        section(QStringLiteral("Branches"));
        // Each line: "<branch>\t<upstream>\t<track>\t<subject>".
        // <track> is "[ahead 2, behind 1]" / "[gone]" / empty.
        // Render as a simple monospaced summary so the user can
        // scan ahead/behind across every local branch.
        for (const QString &line : state->branches.split('\n')) {
            if (line.trimmed().isEmpty()) continue;
            const QStringList parts = line.split('\t');
            const QString branch   = parts.value(0);
            const QString upstream = parts.value(1);
            const QString track    = parts.value(2);
            const QString subject  = parts.value(3);
            QString trackHtml;
            if (track.contains("ahead") || track.contains("behind")) {
                trackHtml = QStringLiteral(" <span style='color: %1;'>%2</span>")
                                .arg(lth.ansi[3].name(), track.toHtmlEscaped());
            } else if (track.contains("gone")) {
                trackHtml = QStringLiteral(" <span style='color: %1;'>%2</span>")
                                .arg(lth.ansi[1].name(), track.toHtmlEscaped());
            } else if (upstream.isEmpty()) {
                trackHtml = QStringLiteral(" <span style='color: %1;'>"
                                          "[no upstream]</span>")
                                .arg(lth.ansi[1].name());
            }
            html += QStringLiteral("<span style='color: %1;'>%2</span>%3 "
                                  "<span style='color: %4;'>%5</span>\n")
                        .arg(lth.ansi[4].name(), branch.toHtmlEscaped(),
                             trackHtml,
                             lth.textSecondary.name(), subject.toHtmlEscaped());
        }
        html += "\n";
    }
    if (!state->crossUnpushed.isEmpty()) {
        section(QStringLiteral("Unpushed across all branches"));
        for (const QString &line : state->crossUnpushed.split('\n'))
            html += QStringLiteral("<span style='color: %1;'>")
                        .arg(lth.ansi[3].name())
                 + line.toHtmlEscaped() + "</span>\n";
        html += "\n";
    }
    if (!state->diff.isEmpty()) {
        if (!state->byStep) section(state->diffTitle);
        QString path;
        // ANTS-1640 — normalise leading whitespace in the diffstat
        // region so the file-list block sits flush against the left
        // margin. git emits one leading space on every stat row +
        // the summary row, but QTextEdit's HTML parser collapses
        // it inconsistently inside <pre> (leading space after a
        // close tag drops, mid-block space stays) — producing the
        // ragged left edge the user reported 2026-05-19. Stripping
        // is safe: git's right-padding of the path column preserves
        // the `|` column alignment without the leading space.
        // Switch off the moment we see the first `diff --git ` so
        // patch-region context lines (which legitimately use a
        // leading space to indicate "unchanged context") keep
        // their semantics.
        bool inStatRegion = true;
        qsizetype next = 0;
        qsizetype number = -1;
        for (const QString &line : state->diff.split('\n')) {
            ++number;
            const bool isHeader = line.startsWith(state->byStep ? "diff --" : "diff --git ");
            if (inStatRegion && isHeader)
                inStatRegion = false;
            // ANTS-1965/1966 — jump-target anchor immediately before
            // each file's patch header, so Status / diffstat links
            // land on the hunk.
            if (state->byStep && inStatRegion) continue;
            if (isHeader) path = patchPath(line);
            QString &patch = state->byStep ? patches[path] : html;
            if (isHeader) {
                if (!path.isEmpty())
                    patch += QStringLiteral("<a name='%1'></a>")
                                .arg(fileAnchorId(path));
                // Before the first @@, lineAt ignores metadata. Only patch lines advance number.
                patch += QStringLiteral("<span style='color: %1;'>%2</span>\n")
                            .arg(lth.ansi[3].name(), line.toHtmlEscaped()) + notes.value(path);
                continue;
            }
            QString rendered = line;
            if (inStatRegion) {
                int i = 0;
                while (i < rendered.size()
                       && rendered.at(i) == QLatin1Char(' '))
                    ++i;
                if (i > 0) rendered = rendered.mid(i);

                // Linkify the file name in a diffstat row
                // (`path | 12 ++--`). Preserve the column padding
                // around the name so the `|` alignment is unchanged.
                const int bar = rendered.indexOf(QLatin1Char('|'));
                if (bar > 0) {
                    const QString pathPart = rendered.left(bar);
                    const QString key = pathPart.trimmed();
                    if (!key.isEmpty() && anchoredPaths.contains(key)) {
                        const int lead = pathPart.indexOf(key);
                        html += pathPart.left(lead).toHtmlEscaped()
                              + fileLink(key, key)
                              + pathPart.mid(lead + key.size())
                                    .toHtmlEscaped()
                              + rendered.mid(bar).toHtmlEscaped() + "\n";
                        continue;
                    }
                }
            }
            QString esc = rendered.toHtmlEscaped();
            if (line.startsWith('+') && !line.startsWith("+++"))
                patch += QStringLiteral("<span style='color: %1;'>").arg(lth.ansi[2].name()) + esc + "</span>\n";
            else if (line.startsWith('-') && !line.startsWith("---"))
                patch += QStringLiteral("<span style='color: %1;'>").arg(lth.ansi[1].name()) + esc + "</span>\n";
            else if (line.startsWith("@@")) {
                patch += QStringLiteral("<span style='color: %1;'>").arg(lth.ansi[4].name()) + esc + "</span>";
                if (next < state->blocks.size() && state->blocks.at(next).line == number) {
                    const bool kept = state->blocks.at(next).kept;
                    patch += QStringLiteral("   <a href='%1:%2'>%3</a>   <a href='undo:%2'>Undo</a>")
                                .arg(kept ? "unkeep" : "keep", QString::number(next), kept ? "✓ Kept" : "Keep");
                    ++next;
                }
                patch += "\n";
            }
            else if (line.startsWith("diff ") || line.startsWith("index "))
                patch += QStringLiteral("<span style='color: %1;'>").arg(lth.ansi[3].name()) + esc + "</span>\n";
            else
                patch += esc + "\n";
        }
        if (state->diffTruncated)   // ANTS-5059
            html += QStringLiteral(
                "<span style='color: %1;'>… diff truncated at %2 — run "
                "%3 in a terminal for the rest.</span>\n")
                .arg(lth.ansi[3].name(), kMaxProbeLabel, state->diffCommand.toHtmlEscaped());
    }
    if (state->byStep) {
        const auto unmatched = QStringLiteral("No matching step found in this chat");
        QString list;
        if (state->chatCut) list += QStringLiteral("Earlier steps are not shown\n\n");
        for (const auto &group : state->groups) {
            QString title = group.prompt;
            if (title.isEmpty()) title = unmatched;
            else if (group.startedMs)
                title += QDateTime::fromMSecsSinceEpoch(group.startedMs).toString(" · yyyy-MM-dd HH:mm");
            list += sectionHeader(title);
            for (const auto &file : group.files) {
                list += rows.contains(file.path) ? rows.value(file.path) : fileLink(file.path, file.path);
                if (file.kind == SessionDigest::Call::Command)
                    list += QStringLiteral("  <span title='Its last change happened while this command ran'>by a command</span>");
                if (file.kind == SessionDigest::Call::Helper)
                    list += QStringLiteral("  <span title='Its last change happened while this helper ran'>by a helper</span>");
                list += "\n";
                if (file.earlier)
                    list += QStringLiteral("<small>  Also changed in %1 earlier %2</small>\n")
                        .arg(file.earlier).arg(file.earlier == 1 ? "step" : "steps");
            }
            for (const auto &file : group.files) list += patches.take(file.path);
            list += "\n";
        }
        // Git status and diff may have seen different files during a write.
        if (!patches.isEmpty() && (state->groups.isEmpty() || !state->groups.last().prompt.isEmpty()))
            list += sectionHeader(unmatched);
        for (const auto &patch : std::as_const(patches)) list += patch;
        html.insert(listStart, list);
    }
    html += newFiles;   // rendered above, before Status

    if (state->status.isEmpty() && state->diff.isEmpty() &&
        state->unpushed.isEmpty() && state->branches.isEmpty() &&
        state->crossUnpushed.isEmpty()) {
        html += QStringLiteral(
            "<span style='color: %1;'>No status, diff, or unpushed commits "
            "to report.</span>\n"
            "<span style='color: %2;'>If you expected changes here, check "
            "that `git status` works in this directory:\n  %3</span>\n")
            .arg(lth.ansi[3].name(), lth.textSecondary.name(),
                 state->cwd.toHtmlEscaped());
    }
    html += "</pre>";
    return html;
}

// Wire the Copy button to this round's raw probe output. This runs on
// every refresh whose HTML changed, so it disconnects first: each render
// replaces the last one's handler instead of stacking.
// ANTS-5774 — only our own clicked handler: a bare disconnect() also cut
// Qt's style-cache cleanup on destroyed(), so the deleted button crashed
// the next qApp->setStyleSheet().
void wireCopyButton(QPushButton *copyBtn,
                    const std::shared_ptr<ProbeState> &state) {
    QObject::disconnect(copyBtn, &QPushButton::clicked, copyBtn, nullptr);
    QObject::connect(copyBtn, &QPushButton::clicked, copyBtn, [state]() {
        QString combined;
        if (!state->status.isEmpty())
            combined += "# Status\n" + state->status + "\n\n";
        if (!state->unpushed.isEmpty())
            combined += "# Unpushed (current branch)\n" + state->unpushed + "\n\n";
        if (!state->branches.isEmpty())
            combined += "# Branches\n" + state->branches + "\n\n";
        if (!state->crossUnpushed.isEmpty())
            combined += "# Unpushed across all branches\n"
                      + state->crossUnpushed + "\n\n";
        if (!state->diff.isEmpty())
            combined += "# " + state->diffTitle + "\n" + state->diff;
        if (state->diffTruncated)   // ANTS-5059
            combined += QStringLiteral("\n[diff truncated at %1]\n").arg(kMaxProbeLabel);
        clipboardguard::writeText(combined,
            clipboardguard::Source::Trusted);
    });
}

// Start one git probe of a refresh round. It writes its output into
// st->*slot when it finishes, then calls finalize(). No blocking on the UI
// thread.
// ANTS-5059 — parented to the dialog, not the caller: closing it kills
// the probes, and their callbacks cannot outlive it. ANTS-5128 — via
// the ProbeHost child, which does the killing before they are
// destroyed rather than leaving it to ~QProcess.
// ANTS-6515 — stdout is read as git writes it, so QProcess never holds
// a whole diff. With `cut` set, at most kMaxProbeBytes are kept, ending
// at a line boundary, and *cut says the rest was dropped.
template <typename Finalize, typename Output>
void startProbe(QDialog *dialog, QObject *probeHost, const QString &cwd,
                const QProcessEnvironment &gitEnv, const Finalize &finalize,
                QList<QPointer<QProcess>> &roundProcs,
                const QStringList &args, Output ProbeState::*slot,
                ProbeState *st, bool ProbeState::*cut) {
    QProcess *p = makeGitProcess(probeHost, cwd, gitEnv, args);
    roundProcs.append(p);
    QPointer<QProcess> pg = p;
    auto st_ptr = st;  // raw — lifetime is held by the shared_ptr
                       // captured through `finalize`
    auto out = std::make_shared<QByteArray>();
    auto over = std::make_shared<bool>(false);
    auto take = [pg, out, over, capped = cut != nullptr]() {
        if (!pg) return;
        const QByteArray chunk = pg->readAllStandardOutput();
        const qsizetype room = capped ? kMaxProbeBytes - out->size() : chunk.size();
        if (chunk.size() > room) *over = true;
        if (room > 0) out->append(chunk.constData(), std::min(room, chunk.size()));
    };
    QObject::connect(p, &QProcess::readyReadStandardOutput, dialog, take);
    QObject::connect(p,
        QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), dialog,
        [st_ptr, slot, cut, pg, out, over, take, finalize](int code, QProcess::ExitStatus status) {
            take();
            if (cut && *over) {
                const qsizetype nl = out->lastIndexOf('\n');
                if (nl > 0) out->truncate(nl);
                st_ptr->*cut = true;
            }
            if constexpr (std::is_same_v<Output, QByteArray>) {
                st_ptr->*slot = *out;
                const bool ok = code == 0 && status == QProcess::NormalExit;
                if (slot == &ProbeState::rawDiff) st_ptr->diffReady = ok;
                else st_ptr->unstagedReady = ok;
            } else if (slot == &ProbeState::topLevel) {
                if (out->endsWith('\n')) out->chop(1);
                const QString root = QString::fromUtf8(*out);
                if (code == 0 && status == QProcess::NormalExit && root.toUtf8() == *out)
                    st_ptr->topLevel = root;
            } else {
                st_ptr->*slot = QString::fromUtf8(*out).trimmed();
            }
            if (pg) pg->deleteLater();
            finalize();
        });
    // ANTS-5109 — only a failed start finishes here: that is the one error
    // after which finished() never fires. For a crash or a timeout Qt
    // emits errorOccurred AND finished, so both handlers ran finalize().
    QObject::connect(p, &QProcess::errorOccurred, dialog,
        [pg, finalize](QProcess::ProcessError e) {
            if (e != QProcess::FailedToStart) return;
            if (pg) pg->deleteLater();
            finalize();
        });
    HostExec::start(*p);
}

// The read-only diff viewer, with file names as in-document links.
QTextBrowser *makeViewer(QDialog *dialog, const QString &themeName) {
    // ANTS-1965 / ANTS-1966 — QTextBrowser (a QTextEdit subclass, so the
    // scroll-preservation + setHtml logic is unchanged) so file names can
    // be clickable in-document anchors. setOpenLinks(false) keeps a
    // `#fragment` click inside the document — we scroll to the target
    // ourselves rather than letting Qt route it to an external handler.
    auto *viewer = new QTextBrowser(dialog);
    viewer->setReadOnly(true);
    viewer->setOpenLinks(false);
    viewer->setOpenExternalLinks(false);
    viewer->setFont(QFont("Monospace", 10));
    // Theme the file-link anchors via the document's default stylesheet
    // (Qt's rich-text CSS ignores the `inherit` keyword, so an inline
    // style would fall back to the default blue link colour). Set once —
    // the dialog's theme is fixed for its lifetime.
    viewer->document()->setDefaultStyleSheet(
        QStringLiteral("a { color: %1; text-decoration: underline; }")
            .arg(Themes::byName(themeName).ansi[4].name()));
    QObject::connect(viewer, &QTextBrowser::anchorClicked, viewer,
        [viewer](const QUrl &url) {
            // Internal jump only: a fragment-only URL like `#f-…`. Anything
            // carrying a scheme is ignored (belt-and-braces alongside
            // setOpenLinks(false)).
            if (url.scheme().isEmpty() && !url.fragment().isEmpty())
                viewer->scrollToAnchor(url.fragment());
        });
    return viewer;
}

// The ▲ Top button floating over the viewer.
void installBackToTop(QTextBrowser *viewer, const QString &themeName) {
    // ANTS-1967 — back-to-top overlay. Parented to the viewer's viewport
    // so it floats over the text (viewport children don't scroll with the
    // content). Hidden until the user scrolls down, then pinned top-right.
    // Mirrors the terminal's scroll-to-bottom chip.
    auto *backToTop = new QPushButton(QStringLiteral("▲ Top"),
                                      viewer->viewport());
    backToTop->setObjectName(QStringLiteral("reviewBackToTopBtn"));
    backToTop->setCursor(Qt::PointingHandCursor);
    backToTop->hide();
    {
        const Theme &bt = Themes::byName(themeName);
        backToTop->setStyleSheet(QStringLiteral(
            "QPushButton#reviewBackToTopBtn {"
            " background: %1; color: %2; border: 1px solid %3;"
            " border-radius: 12px; padding: 3px 10px; font-size: 11px; }"
            "QPushButton#reviewBackToTopBtn:hover {"
            " background: %3; color: %1; }")
            .arg(bt.bgPrimary.name(), bt.textPrimary.name(),
                 bt.ansi[4].name()));
    }
    QPointer<QPushButton> backToTopGuard(backToTop);
    QPointer<QTextBrowser> viewerForBtn(viewer);
    auto positionBackToTop = [backToTopGuard, viewerForBtn]() {
        if (!backToTopGuard || !viewerForBtn) return;
        QWidget *vp = viewerForBtn->viewport();
        if (!vp) return;
        // ANTS-3505 — the guards above prove vp / backToTopGuard non-null, but
        // once -O3 inlines QWidget::width() through the QScrollBar signal
        // dispatch that calls this lambda, GCC loses the guard and reports a
        // false-positive -Wnull-dereference. Same class as ANTS-1554/ANTS-3358;
        // scope the suppression to just the geometry block, GCC-only.
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wnull-dereference"
#endif
        backToTopGuard->adjustSize();
        const int margin = 12;
        const int x = vp->width() - backToTopGuard->width() - margin;
        backToTopGuard->move(std::max(margin, x), margin);
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic pop
#endif
    };
    QObject::connect(viewer->verticalScrollBar(), &QScrollBar::valueChanged,
        backToTop, [backToTopGuard, positionBackToTop](int value) {
            if (!backToTopGuard) return;
            if (value > 0) {
                positionBackToTop();
                backToTopGuard->show();
                backToTopGuard->raise();
            } else {
                backToTopGuard->hide();
            }
        });
    // rangeChanged fires when the document or viewport geometry changes
    // (resize, re-render), keeping the button pinned to the corner.
    QObject::connect(viewer->verticalScrollBar(), &QScrollBar::rangeChanged,
        backToTop, [positionBackToTop](int, int) { positionBackToTop(); });
    QObject::connect(backToTop, &QPushButton::clicked, viewer, [viewer]() {
        viewer->verticalScrollBar()->setValue(0);
    });
}

// Per-dialog state shared by every refresh round, held by std::shared_ptr
// because the refresh lambdas and probe handlers outlive any one call. The
// widgets are QPointers, so a closed dialog is seen rather than dereferenced.
// A round's own state is ProbeState; this is what carries from one round to
// the next.
struct ReviewView {
    QPointer<QDialog> dialog;
    QPointer<QTextBrowser> viewer;
    QPointer<QPushButton> copyBtn;
    QPointer<QLabel> liveStatus;
    QPointer<QPushButton> undoAll;
    QPointer<QPushButton> putBack;
    QPointer<QLabel> notice;
    QPointer<QLabel> error;
    std::shared_ptr<ProbeState> lastProbe;
    std::shared_ptr<ProbeState> shown;
    QList<diffblocks::Copy> copies;
    QString copyRoot;
    bool writing = false;
    QObject *probeHost = nullptr;   // child of dialog: dies with it
    QString cwd;
    QString themeName;
    QString roadmapPath;
    std::function<QString()> currentTranscript;
    QString transcriptPath;
    QTimer *chatDelay = nullptr;
    QPointer<QComboBox> grouping;
    bool byStep = false;
    bool refreshing = false;   // Probes or their final worker are running.
    bool chatChanged = false;  // The chat delay expired during this round. Run one more when it finishes.
    SpecScan::Cache specs;
    QProcessEnvironment gitEnv;     // every probe runs with GIT_OPTIONAL_LOCKS=0
    // The HTML last put in the viewer. A new render identical to it is
    // skipped, which keeps selection, cursor and scroll untouched on an idle
    // refresh. Empty means nothing rendered yet: the first render restores
    // no scroll position.
    QString lastHtml;
    // The last round's raw probe output (plus untracked-file stats): an
    // unchanged round skips building the HTML at all. ANTS-5059
    QString lastRaw;
    // The newest refresh round, so an older round's probes finishing late
    // cannot overwrite a newer view. ANTS-5059
    quint64 generation = 0;
    // The newest render, so a large one still being built on a worker cannot
    // replace a newer view. Not `generation`: a round whose output did not
    // change renders nothing, and the build in flight is still the one to show.
    quint64 renderSeq = 0;
    // ANTS-6620 — the newest round's probe processes. A new round cancels the
    // one still running, so a change burst that outlasts a probe cannot pile
    // up git processes; its render would lose to the new round anyway.
    QList<QPointer<QProcess>> roundProcs;
};

// Kill and discard the previous round's probe processes.
void cancelRound(ReviewView &view) {
    const QList<QPointer<QProcess>> previous = view.roundProcs;
    view.roundProcs.clear();
    for (const QPointer<QProcess> &old : previous) {
        if (!old) continue;
        old->disconnect();   // first, as in ~ProbeHost
        if (old->state() != QProcess::NotRunning) {
            old->kill();
            old->waitForFinished(200);   // reap the killed child
        }
        old->deleteLater();
    }
}

// The live-status label: text in the theme's ANSI colour number ansiIndex.
// ANTS-5109 — theme colours, not literals (dialogs.md D1).
void setLiveStatus(const ReviewView &view, const QString &text, int ansiIndex) {
    if (!view.liveStatus) return;
    view.liveStatus->setText(text);
    view.liveStatus->setStyleSheet(
        QStringLiteral("color: %1; font-size: 11px;")
            .arg(Themes::byName(view.themeName).ansi[ansiIndex].name()));
}

// A string that changes whenever a probe's output, or an untracked file's
// content, changes. ANTS-7377 — an untracked file's content is read from
// disk, not from a probe, so each one's size and mtime join the key.
QString roundKey(const ProbeState &state, const QStringList &untracked) {
    QString key = state.status + QChar(0x1f) + state.diff
        + QChar(0x1f) + state.unpushed + QChar(0x1f) + state.branches
        + QChar(0x1f) + state.crossUnpushed + QChar(0x1f) + state.topLevel;
    const QString baseDir = state.topLevel.isEmpty() ? state.cwd : state.topLevel;
    for (const QString &rel : untracked) {
        const QFileInfo fi(baseDir + QLatin1Char('/') + rel);
        key += QChar(0x1f) + QString::number(fi.size()) + QChar(0x1e)
            + QString::number(fi.lastModified().toMSecsSinceEpoch());
    }
    return key;
}

// ANTS-7956 — HTML longer than this is parsed on a worker. Parsing 2 MiB on
// the GUI thread stalls the window for about 180 ms, and showing a document
// already built takes under 10 ms.
constexpr qsizetype kMaxGuiHtmlChars = 256 * 1024;

// Give the memory of a large document back to the system once it is gone.
// glibc keeps what a worker allocated for that thread's next allocation, and
// each new worker starts afresh: Ubuntu 24.04 held 224 MiB after three
// builds of a 1 MiB diff, and 29 MiB with this. Runs on a worker, as it
// takes about 8 ms.
void releaseFreedMemory() {
#ifdef __GLIBC__
    if (!qApp) return;
    // Queued, so the destructor announcing the document's end has finished.
    QMetaObject::invokeMethod(qApp, [] {
        QThreadPool::globalInstance()->start([] { malloc_trim(0); });
    }, Qt::QueuedConnection);
#endif
}

// A document holding `html`, built on a worker with `like`'s font and style
// sheet, then handed to `like`'s thread. The shared_ptr is only there because
// a future's result must be copyable; the receiver moves the document out.
QFuture<std::shared_ptr<std::unique_ptr<QTextDocument>>> buildDocument(
        const QTextDocument &like, const QString &html) {
    // ~QApplication runs this before it takes down the fonts and palette a
    // build is still using. Its own wait for the pool comes after that, and
    // quitting during a build then crashed.
    [[maybe_unused]] static const bool waitsAtExit = [] {
        qAddPostRoutine([] { QThreadPool::globalInstance()->waitForDone(); });
        return true;
    }();
    return runOnGlobalPool([html, font = like.defaultFont(),
                            css = like.defaultStyleSheet(),
                            target = like.thread()]() {
        auto doc = std::make_unique<QTextDocument>();
        doc->setDefaultFont(font);
        doc->setDefaultStyleSheet(css);
        doc->setHtml(html);
        QObject::connect(doc.get(), &QObject::destroyed, [] { releaseFreedMemory(); });
        doc->moveToThread(target);
        return std::make_shared<std::unique_ptr<QTextDocument>>(std::move(doc));
    });
}

// Makes `doc` the viewer's document. setDocument deletes only the viewer's
// own first document, so one put in by an earlier call is deleted here.
void swapDocument(QTextBrowser *viewer, std::unique_ptr<QTextDocument> doc) {
    QTextDocument *previous = viewer->document();
    const bool fromEarlierSwap = previous->parent() == viewer;
    doc->setParent(viewer);
    viewer->setDocument(doc.release());
    if (fromEarlierSwap) delete previous;
}

void updateButtons(const ReviewView &view) {
    const auto &blocks = view.shown->blocks;
    view.undoAll->setEnabled(!view.writing && std::any_of(blocks.cbegin(), blocks.cend(),
                             [](const auto &block) { return !block.kept; }));
    view.putBack->setEnabled(!view.writing);
}

// Put one render in the viewer: `built` when a worker built it, else `html`.
// Does nothing once a newer render has started.
void showRender(ReviewView &view, const std::shared_ptr<ProbeState> &state,
                quint64 renderSeq, bool isFirstRender, const QString &html,
                std::unique_ptr<QTextDocument> built) {
    if (renderSeq != view.renderSeq) return;
    if (!view.viewer) return;

    // Both paths reset the scroll bars. Read them now, not when the build
    // started, and clamp to the new maximum so a shorter render does not
    // over-scroll.
    QScrollBar *vbar = view.viewer->verticalScrollBar();
    QScrollBar *hbar = view.viewer->horizontalScrollBar();
    const int vPos = (vbar && !isFirstRender) ? vbar->value() : 0;
    const int hPos = (hbar && !isFirstRender) ? hbar->value() : 0;

    if (built) swapDocument(view.viewer, std::move(built));
    else view.viewer->setHtml(html);

    if (vbar && !isFirstRender) vbar->setValue(std::min(vPos, vbar->maximum()));
    if (hbar && !isFirstRender) hbar->setValue(std::min(hPos, hbar->maximum()));

    if (view.copyBtn) wireCopyButton(view.copyBtn, state);
    if (view.undoAll) {
        view.shown = state;
        updateButtons(view);
    }
}

// Render a finished round into the viewer. Runs once, when the round's last
// probe finishes.
void renderRound(const std::shared_ptr<ReviewView> &viewPtr,
                 const std::shared_ptr<ProbeState> &state) {
    ReviewView &view = *viewPtr;
    if (!view.dialog || !view.viewer) return;
    // ANTS-5059 — a newer round has started; its render wins.
    if (state->generation != view.generation) return;
    setLiveStatus(view, QStringLiteral("● live — auto-refresh on git changes"), 2);

    if (view.undoAll) state->diff = QString::fromUtf8(state->rawDiff);

    // ANTS-5059 — skip the build when no probe's output changed.
    const QStringList untracked = untrackedFiles(state->status);
    const QString rawKey = roundKey(*state, untracked);
    const bool sameBlocks = view.lastProbe && view.lastProbe->topLevel == state->topLevel
        && view.lastProbe->rawDiff == state->rawDiff
        && view.lastProbe->unstaged == state->unstaged && view.lastProbe->diffTruncated == state->diffTruncated
        && view.lastProbe->unstagedCut == state->unstagedCut && view.lastProbe->diffReady == state->diffReady
        && view.lastProbe->unstagedReady == state->unstagedReady;
    if (!view.lastHtml.isEmpty() && view.lastRaw == rawKey && sameBlocks
        && view.lastProbe->marks == state->marks && view.lastProbe->byStep == state->byStep
        && view.lastProbe->groups == state->groups && view.lastProbe->chatCut == state->chatCut)
        return;
    view.lastRaw = rawKey;
    view.lastProbe = state;

    if (state->diffReady && state->unstagedReady && !state->topLevel.isEmpty())
        state->blocks = diffblocks::split(state->rawDiff, state->unstaged,
                                         state->diffTruncated, state->unstagedCut);

    const QString html = renderHtml(state.get(), untracked,
                                    Themes::byName(view.themeName));

    // Keep the scroll position across live refreshes: a new document snaps
    // the scroll bar to the top, which on a long diff made the dialog
    // unscrollable. Two layers:
    //   (1) Skip the render when the HTML is byte-identical to the last one
    //       (the common case). Selection, cursor and scroll stay intact.
    //   (2) When it changed, showRender restores both scroll positions.
    //       Selection is lost here.
    if (view.lastHtml == html && sameBlocks) {
        return;
    }
    const bool isFirstRender = view.lastHtml.isEmpty();
    view.lastHtml = html;

    const quint64 renderSeq = ++view.renderSeq;
    if (html.size() <= kMaxGuiHtmlChars) {
        showRender(view, state, renderSeq, isFirstRender, html, nullptr);
        return;
    }
    onFutureFinished(buildDocument(*view.viewer->document(), html), view.viewer.data(),
                     [viewPtr, state, renderSeq, isFirstRender](const auto &future) {
        showRender(*viewPtr, state, renderSeq, isFirstRender, QString(),
                   std::move(*future.result()));
    });
}

// ANTS-7956 — the roadmap half of a round: gives `state` the headline map,
// reading the file on a worker when it changed since the last read. Then it
// counts as one more probe, so the round still renders once, with everything.
template <typename Finalize>
void startHeadlines(const ReviewView &view, const std::shared_ptr<ProbeState> &state,
                    const Finalize &finalize) {
    // GUI thread only. One entry: the dialog shows one project at a time.
    static reviewwip::Headlines cache;
    if (view.roadmapPath.isEmpty()) return;
    if (cache.isCurrentFor(view.roadmapPath)) {
        state->headlines = cache.byId;
        return;
    }
    ++state->pending;
    onFutureFinished(runOnGlobalPool([path = view.roadmapPath]() {
                         return reviewwip::readHeadlines(path);
                     }),
                     view.dialog.data(),
                     [state, finalize](const QFuture<reviewwip::Headlines> &future) {
        cache = future.result();
        state->headlines = cache.byId;
        finalize();
    });
}

void startRound(const std::shared_ptr<ReviewView> &view);

void groupByStep(ProbeState &state, const QString &transcript, const QList<diffrisks::File> &files) {
    const auto chat = SessionDigest::readSteps(transcript, state.cwd);
    QList<changesteps::File> changed;
    for (const auto &file : files) {
        const QFileInfo info(state.topLevel + '/' + file.path);
        changed.append({file.path, info.canonicalFilePath(), info.lastModified().toMSecsSinceEpoch()});
    }
    state.groups = changesteps::group(QFileInfo(state.topLevel).canonicalFilePath(), chat.steps, changed);
    state.chatCut = chat.cut;
}

// With the Git probes complete, update the choice and compute groups and risks off the GUI thread.
void startReviewAnalysis(const std::shared_ptr<ReviewView> &view, const std::shared_ptr<ProbeState> &state) {
    if (state->generation != view->generation) return;
    const bool available = !view->transcriptPath.isEmpty() && !state->topLevel.isEmpty();
    state->byStep = available && view->byStep;
    const QSignalBlocker blocker(view->grouping);
    view->grouping->setEnabled(available);
    view->grouping->setCurrentIndex(state->byStep ? 1 : 0);
    view->grouping->setToolTip(view->transcriptPath.isEmpty() ? "This tab has no Claude chat."
        : state->topLevel.isEmpty() ? "This is not a Git folder." : "");
    auto work = [state, cache = view->specs, transcript = view->transcriptPath]() mutable {
        const auto files = diffrisks::changedFiles(state->status, state->rawDiff);
        constexpr int maxPaths = 200;
        QStringList paths;
        for (const auto &file : files) {
            if (paths.size() >= maxPaths) break;
            if (file.path.endsWith('/')) continue;
            paths << file.path;
            if (!file.oldPath.isEmpty() && paths.size() < maxPaths) paths << file.oldPath;
        }
        const auto &root = state->topLevel;
        if (state->byStep) groupByStep(*state, transcript, files);
        QHash<QString, QStringList> guards;
        ProjectSettings::Settings settings;
        if (!paths.isEmpty() && !root.isEmpty()) {
            paths.sort();
            settings = ProjectSettings::load(root);
            SpecScan::scan(root, ProjectSettings::specsDirOf(root), paths,
                [&](const QString &, const QString &name, const QString &, const QStringList &hits) {
                    for (const auto &path : hits) guards[path].append(specName(name));
                }, &cache);
        }
        auto marks = diffrisks::marks(files, settings.testRoots.value_or(QStringList{}),
            settings.sourceRoots.value_or(QStringList{}), guards, state->diffTruncated);
        return std::pair{cache, marks};
    };
    onFutureFinished(runOnGlobalPool(std::move(work)), view->dialog.data(), [view, state](const auto &future) {
        if (state->generation != view->generation) return;
        const auto result = future.result();
        view->specs = result.first;
        state->marks = result.second;
        renderRound(view, state);
        view->refreshing = false;
        if (view->chatChanged) startRound(view);
    });
}

// Start one refresh round: cancel the previous one, then start the seven async
// git probes and the roadmap read, and return. Called on dialog open, on every
// watcher change, and on Refresh. Each round gets a fresh ProbeState so a slow
// probe from an earlier round cannot poison the new render.
void startRound(const std::shared_ptr<ReviewView> &view) {
    if (!view->dialog) return;
    if (view->currentTranscript) {
        view->chatDelay->stop();
        auto &watch = ClaudeTranscriptWatch::instance();
        const auto path = view->currentTranscript();
        if (path != view->transcriptPath) {
            watch.release(view->transcriptPath);
            view->transcriptPath = path;
            watch.acquire(path);
        } else {
            watch.ensure(path);
        }
    }
    view->refreshing = true;
    view->chatChanged = false;
    cancelRound(*view);
    setLiveStatus(*view, QStringLiteral("● refreshing…"), 3);

    auto state = std::make_shared<ProbeState>();
    state->cwd = view->cwd;
    state->generation = ++view->generation;   // ANTS-5059

    // finalize and runAsync are built afresh every round, around that
    // round's state. Per-dialog state goes in ReviewView.
    //
    // Only the last probe starts the lookup that finishes the round.
    auto finalize = [view, state]() {
        if (--state->pending > 0) return;
        startReviewAnalysis(view, state);
    };

    startHeadlines(*view, state, finalize);

    // Binds this round's shared pieces to startProbe; called only below.
    auto runAsync = [&](const QStringList &args, auto slot,
                        ProbeState *st, bool ProbeState::*cut = nullptr) {
        startProbe(view->dialog.data(), view->probeHost, view->cwd,
                   view->gitEnv, finalize, view->roundProcs,
                   args, slot, st, cut);
    };

    // ANTS-6620 — core.quotePath=false: a non-ASCII path is printed as it
    // is, so the Status, diffstat and `diff --git` header keys all match.
    // ANTS-6983 — status.relativePaths=false: status paths are repo-root
    // relative, as the diff's are, when the dialog opens in a subfolder.
    QStringList statusArgs{"-c", "core.quotePath=false", "-c", "status.relativePaths=false",
                           "status", "-b", "--short"};
    if (view->byStep && !view->transcriptPath.isEmpty()) statusArgs << "--untracked-files=all";
    runAsync(statusArgs, &ProbeState::status, state.get());
    runAsync({"rev-parse", "--show-toplevel"}, &ProbeState::topLevel, state.get());
    runAsync(diffblocks::diffArgs() + QStringList{"--stat", "--patch", "HEAD"},
             &ProbeState::rawDiff, state.get(), &ProbeState::diffTruncated);
    runAsync(diffblocks::diffArgs() + QStringList{"-U0"},
             &ProbeState::unstaged, state.get(), &ProbeState::unstagedCut);
    // ANTS-4745 — hash, author date in local time, refs, subject.
    const QString logFormat = QStringLiteral("--format=%h %ad%d %s");
    const QString logDate = QStringLiteral("--date=format-local:%Y-%m-%d %H:%M");
    runAsync({"log", logFormat, logDate, "@{u}..HEAD"}, &ProbeState::unpushed, state.get());

    // 0.7.32 — branch-aware sections. for-each-ref reports every
    // local branch with its upstream + ahead/behind. The
    // --branches --not --remotes log lists every commit reachable
    // from any local branch but NOT reachable from any remote-
    // tracking branch — i.e. unpushed work across every branch,
    // not just HEAD's lineage. ANTS-5109 — with no remote-tracking refs
    // at all, --not --remotes excludes nothing and the log is the whole
    // history, re-read on every refresh; the count caps it.
    runAsync({"for-each-ref", "refs/heads",
              "--format=%(refname:short)\t%(upstream:short)\t"
              "%(upstream:track)\t%(subject)"},
             &ProbeState::branches, state.get());
    runAsync({"log", "--branches", "--not", "--remotes",
              logFormat, logDate, "--max-count=200"},
             &ProbeState::crossUnpushed, state.get());
}

QString blockCount(qsizetype count) {
    return count == 1 ? QStringLiteral("1 block") : QStringLiteral("%1 blocks").arg(count);
}

QString fileCount(qsizetype count) {
    return count == 1 ? QStringLiteral("1 file") : QStringLiteral("%1 files").arg(count);
}

void runAction(const std::shared_ptr<ReviewView> &view, const QString &root,
               std::function<diffblocks::Result()> work, bool restoring = false) {
    if (view->writing) return;
    view->writing = true;
    updateButtons(*view);
    onFutureFinished(runOnGlobalPool(std::move(work)), view->dialog.data(),
                     [view, root, restoring](const QFuture<diffblocks::Result> &future) {
        const auto result = future.result();
        view->writing = false;
        view->error->setText(result.error);
        view->error->setVisible(!result.error.isEmpty());
        if (restoring) {
            view->copies.clear();
            view->notice->hide();
            view->putBack->hide();
        } else if (!result.copies.isEmpty()) {
            view->copies = result.copies;
            view->copyRoot = root;
            const QString where = result.copies.size() == 1 ? result.copies.first().path
                                                            : fileCount(result.copies.size());
            view->notice->setText(QStringLiteral("Undid %1 in %2.")
                                  .arg(blockCount(result.undone), where));
            view->notice->show();
            view->putBack->show();
        }
        updateButtons(*view);
        startRound(view);
    });
}

void askUndoAll(const std::shared_ptr<ReviewView> &view) {
    const auto shown = view->shown;
    QSet<QString> files;
    qsizetype count = 0;
    for (const auto &block : shown->blocks) {
        if (block.kept) continue;
        ++count;
        files.insert(block.path);
    }
    auto *box = new QMessageBox(QMessageBox::Question, QStringLiteral("Undo All Not Kept"),
        QStringLiteral("Undo %1 in %2? Copies will be kept. New files will not be touched.")
            .arg(blockCount(count), fileCount(files.size())),
        QMessageBox::Cancel, view->dialog);
    auto *undo = box->addButton(QStringLiteral("Undo"), QMessageBox::DestructiveRole);
    box->setDefaultButton(QMessageBox::Cancel);
    box->setAttribute(Qt::WA_DeleteOnClose);
    QObject::connect(box, &QMessageBox::buttonClicked, view->dialog, [view, shown, undo](QAbstractButton *button) {
        if (button == undo)
            runAction(view, shown->topLevel, [shown] {
                return diffblocks::undoAll(shown->topLevel, shown->blocks);
            });
    });
    box->open();
}

void installActions(const std::shared_ptr<ReviewView> &view, QVBoxLayout *layout, QHBoxLayout *buttons) {
    view->undoAll = new QPushButton(QStringLiteral("Undo All Not Kept…"), view->dialog);
    view->undoAll->setObjectName(QStringLiteral("reviewUndoAll"));
    view->undoAll->setEnabled(false);
    buttons->insertWidget(2, view->undoAll);
    auto *row = new QHBoxLayout;
    view->notice = new QLabel(view->dialog);
    view->error = new QLabel(view->dialog);
    for (QLabel *label : {view->notice.data(), view->error.data()}) {
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        label->hide();
    }
    view->putBack = new QPushButton(QStringLiteral("Put It Back"), view->dialog);
    view->putBack->setObjectName(QStringLiteral("reviewPutBack"));
    view->putBack->hide();
    row->addWidget(view->notice, 1);
    row->addWidget(view->putBack);
    layout->insertWidget(layout->count() - 1, view->error);
    layout->insertLayout(layout->count() - 1, row);

    QObject::connect(view->undoAll, &QPushButton::clicked, view->dialog, [view] { askUndoAll(view); });
    QObject::connect(view->putBack, &QPushButton::clicked, view->dialog, [view] {
        runAction(view, view->copyRoot, [root = view->copyRoot, copies = view->copies] {
            return diffblocks::Result{{}, diffblocks::putBack(root, copies)};
        }, true);
    });
    QObject::connect(view->viewer, &QTextBrowser::anchorClicked, view->dialog, [view](const QUrl &url) {
        if (view->writing || !view->shown) return;
        diffblocks::Action action;
        if (url.scheme() == "undo") action = diffblocks::Action::Undo;
        else if (url.scheme() == "keep") action = diffblocks::Action::Keep;
        else if (url.scheme() == "unkeep") action = diffblocks::Action::Unkeep;
        else return;
        bool ok;
        const int index = url.path().toInt(&ok);
        if (!ok || index < 0 || index >= view->shown->blocks.size()) return;
        const auto root = view->shown->topLevel;
        runAction(view, root, [root, action, block = view->shown->blocks.at(index)] {
            return diffblocks::change(root, block, action);
        });
    });
}

}  // namespace

QDialog *show(QWidget *parent,
              const QString &cwd,
              const QString &themeName,
              const QString &roadmapPath,
              std::function<QString(const QList<diffcomments::Comment> &)> giveToClaude,
              std::function<QString()> currentTranscript,
              Config *config,
              std::function<void()> goBack) {
    // Build the dialog BEFORE running any git command. No Qt modality:
    // ApplicationModal made the first open flaky on KWin with the frameless
    // parent. The call site instead disables the "Review Changes" button
    // until the dialog closes.
    auto *dialog = new QDialog(parent);
    // ANTS-5128 — the probes live under this host, not directly under the
    // dialog, so ProbeHost's destructor cancels them while the dialog is
    // still whole. Recursive findChildren still reports them as the
    // dialog's (ANTS-5059's parentage contract is unchanged).
    auto *probeHost = new ProbeHost(dialog);
    dialog->setObjectName(QStringLiteral("reviewChangesDialog"));
    dialog->setWindowTitle("Review Changes");
    dialog->setMinimumSize(600, 400);   // ANTS-5109 — dialogs.md D2
    dialog->resize(800, 600);
    dialog->setAttribute(Qt::WA_DeleteOnClose);

    // ANTS-1765 — frameless theme-aware chrome (D1). Pre-fix this was a
    // bare QDialog whose title bar fell through to the system colour
    // scheme. Lay the dialog's content into chrome.contentArea.
    // ANTS-1842 — resizable + re-center + size persistence (D2–D4). A
    // wide diff is the canonical case for wanting a bigger window.
    auto chrome = DialogChrome::install(dialog, themeName,
                                        /*resizable=*/true,
                                        QStringLiteral("DiffViewer"));
    QWidget *content = chrome.contentArea;

    auto *layout = new QVBoxLayout(content);
    auto *viewer = makeViewer(dialog, themeName);
    installBackToTop(viewer, themeName);

    auto *btnBox = new QHBoxLayout;
    auto *liveStatus = new QLabel(dialog);
    liveStatus->setObjectName(QStringLiteral("reviewLiveStatus"));
    liveStatus->setTextFormat(Qt::PlainText);
    liveStatus->setStyleSheet("color: gray; font-size: 11px;");
    auto *refreshBtn = new QPushButton("Refresh", dialog);
    refreshBtn->setObjectName(QStringLiteral("reviewRefreshBtn"));
    auto *closeBtn = new QPushButton("Close", dialog);
    auto *copyBtn = new QPushButton("Copy Diff", dialog);
    btnBox->addWidget(liveStatus);
    btnBox->addStretch();
    btnBox->addWidget(refreshBtn);
    btnBox->addWidget(copyBtn);
    if (goBack) {
        auto *goBackBtn = new QPushButton(QObject::tr("Go Back…"), dialog);
        goBackBtn->setObjectName(QStringLiteral("reviewGoBack"));
        goBackBtn->setToolTip(QObject::tr("Put the files back to how they were before one of Claude's steps, "
                                          "deleted and new files included."));
        btnBox->addWidget(goBackBtn);
        QObject::connect(goBackBtn, &QPushButton::clicked, dialog, std::move(goBack));
    }
    btnBox->addWidget(closeBtn);
    QObject::connect(closeBtn, &QPushButton::clicked, dialog, &QDialog::close);

    layout->addWidget(viewer);
    layout->addLayout(btnBox);

    // Show NOW. No git has run yet; the viewer carries a loading
    // placeholder so the dialog isn't empty on first paint. raise()
    // + activateWindow() bring it above the frameless parent.
    // (ANTS-1765 — removed a stale comment claiming a
    // WindowStaysOnTopHint flag was set; no such flag is set here.)
    const Theme &th = Themes::byName(themeName);
    viewer->setHtml(QStringLiteral(
        "<pre style='color: %1; background: %2;'>"
        "<span style='color: %3;'>Loading git status, diff, branches "
        "and unpushed commits for:</span>\n  %4\n\n"
        "<span style='color: %3;'>(Running git in the background…)</span>"
        "</pre>")
        .arg(th.textPrimary.name(), th.bgPrimary.name(),
             th.textSecondary.name(), cwd.toHtmlEscaped()));
    dialog->show();
    dialog->raise();
    dialog->activateWindow();

    // Per-dialog refresh state; startRound works through it.
    auto view = std::make_shared<ReviewView>();
    view->dialog = dialog;
    view->viewer = viewer;
    view->copyBtn = copyBtn;
    view->liveStatus = liveStatus;
    view->probeHost = probeHost;
    view->cwd = cwd;
    view->themeName = themeName;
    view->roadmapPath = roadmapPath;
    view->currentTranscript = std::move(currentTranscript);
    layout->insertWidget(1, new DiffCommentsPanel(viewer, content, std::move(giveToClaude)));
    installActions(view, layout, btnBox);

    auto *row = new QHBoxLayout;
    auto *choice = new QComboBox(content);
    view->grouping = choice;
    choice->setObjectName(QStringLiteral("reviewGrouping"));
    choice->addItems({"Git state", "Claude's steps"});
    choice->setEnabled(false);
    if (!view->currentTranscript) choice->setToolTip("This tab has no Claude chat.");
    auto *label = new QLabel("Group by:", content);
    label->setBuddy(choice);
    row->addWidget(label);
    row->addWidget(choice);
    row->addStretch();
    layout->insertLayout(0, row);

    // ANTS-3509 — every git command this dialog runs sets GIT_OPTIONAL_LOCKS=0
    // so a read-only probe never refreshes/rewrites the index as a side effect
    // (git's documented flag for polling tools). Without it, our own
    // `git status` could rewrite .git/index, which the inotify watcher below
    // would see as a change → re-probe → status → … an endless loop.
    const QProcessEnvironment gitEnv = GitWrap::readOnlyEnvironment();
    view->gitEnv = gitEnv;

    // Spawns one refresh round: called once on dialog open, then on every
    // DirTreeWatcher debounce and every click on Refresh.
    auto runProbes = [view]() { startRound(view); };

    if (view->currentTranscript) {
        view->byStep = config && config->reviewByStep();
        QObject::connect(choice, &QComboBox::currentIndexChanged, dialog, [view, config](int index) {
            view->byStep = index == 1;
            ++view->renderSeq;
            view->lastProbe.reset();
            if (config) config->setReviewByStep(view->byStep);
            startRound(view);
        });
        // The tool result may be appended after the working tree has settled.
        auto &watch = ClaudeTranscriptWatch::instance();
        QObject::connect(dialog, &QObject::destroyed, &watch, [&watch, view] {
            watch.release(view->transcriptPath);
        });
        view->chatDelay = new QTimer(dialog);
        view->chatDelay->setObjectName(QStringLiteral("reviewChatDelay"));
        view->chatDelay->setSingleShot(true);
        view->chatDelay->setInterval(2000);
        QObject::connect(&watch, &ClaudeTranscriptWatch::changed, dialog, [view](const QString &path) {
            if (!view->byStep || path != view->transcriptPath) return;
            view->chatChanged = false;
            // Not restarted: Claude may write without a pause for minutes.
            if (!view->chatDelay->isActive()) view->chatDelay->start();
        });
        QObject::connect(view->chatDelay, &QTimer::timeout, dialog, [view] {
            if (view->refreshing) view->chatChanged = true;
            else startRound(view);
        });
    }

    // Initial probe spawn — populates the dialog right after show().
    runProbes();

    // ANTS-3509 (supersedes the 0.7.32 QFileSystemWatcher design) — live
    // updates via a raw-inotify DirTreeWatcher. QFileSystemWatcher's directory
    // watch does NOT fire on a content EDIT of a child file (only add / remove
    // / rename), so an editor or agent modifying an existing tracked file left
    // the diff stale until a commit or a manual Refresh. Raw inotify on a
    // directory watch reports child IN_MODIFY, so we watch the gitignore-aware
    // set of working-tree directories (edits) + the .git metadata directories
    // (staging / commit / branch / fetch) and re-probe on any change. Watching
    // directories rather than one file per tracked path is ≈4× fewer watches,
    // and closing the dialog releases every one.
    auto *watcher = new DirTreeWatcher(dialog);

    // Resolve-once cache for the git dir + working-tree root (async, so a
    // sub-dir cwd / a git worktree — .git is a file — / a submodule all work).
    struct GitPaths { QString gitDir; QString topLevel; bool resolved = false; };
    auto gp = std::make_shared<GitPaths>();
    QPointer<DirTreeWatcher> watcherGuard(watcher);

    // Enumerate the (gitignore-aware) working-tree directory set and top up the
    // watch set. `git ls-files --exclude-standard` already omits ignored trees
    // (build/, node_modules/, …), so they are excluded by construction — never
    // handed to the watcher. Re-run when a change could add a directory, so
    // new non-ignored dirs start being watched (ignored ones never appear).
    auto enumerate = [dialog, probeHost, gitEnv, watcherGuard](
                                                    const QString &topLevel) {
        if (!watcherGuard || topLevel.isEmpty()) return;
        QProcess *ls = makeGitProcess(probeHost, topLevel, gitEnv,
            {QStringLiteral("ls-files"), QStringLiteral("-z"),
             QStringLiteral("--cached"), QStringLiteral("--others"),
             QStringLiteral("--exclude-standard")});
        QPointer<QProcess> lsg = ls;
        QObject::connect(ls,
            QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), dialog,
            [lsg, topLevel, watcherGuard](int code, QProcess::ExitStatus) {
                if (lsg && code == 0 && watcherGuard) {
                    watcherGuard->addDirs(DirTreeWatcher::directoriesContaining(
                        topLevel, lsg->readAllStandardOutput()));
                }
                if (lsg) lsg->deleteLater();
            });
        HostExec::start(*ls);
    };

    // Re-seed: resolve the git paths once (then cache), watch the .git
    // metadata dirs once, and (re)enumerate the working tree. Called at open,
    // on Refresh, and on a change burst that may have widened the tree.
    auto reseed = [dialog, probeHost, cwd, gitEnv, gp, watcherGuard,
                   enumerate]() {
        if (gp->resolved) { enumerate(gp->topLevel); return; }
        QProcess *rp = makeGitProcess(probeHost, cwd, gitEnv,
            {QStringLiteral("rev-parse"), QStringLiteral("--absolute-git-dir"),
             QStringLiteral("--show-toplevel")});
        QPointer<QProcess> rpg = rp;
        QObject::connect(rp,
            QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), dialog,
            [rpg, cwd, gp, watcherGuard, enumerate](int code, QProcess::ExitStatus) {
                gp->gitDir = cwd + QStringLiteral("/.git");
                gp->topLevel = cwd;
                if (rpg && code == 0) {
                    const QStringList out =
                        QString::fromUtf8(rpg->readAllStandardOutput())
                            .trimmed().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                    if (out.size() >= 1) gp->gitDir = out.at(0);
                    if (out.size() >= 2) gp->topLevel = out.at(1);
                }
                if (rpg) rpg->deleteLater();
                gp->resolved = true;
                if (watcherGuard) {
                    // .git metadata dirs: index (staging), logs/HEAD + refs/heads
                    // (commit), HEAD in .git (checkout/branch), refs/remotes
                    // (fetch). Watched as directories → a child rewrite fires.
                    watcherGuard->addDirs({ gp->topLevel, gp->gitDir,
                        gp->gitDir + QStringLiteral("/refs/heads"),
                        gp->gitDir + QStringLiteral("/refs/remotes"),
                        gp->gitDir + QStringLiteral("/logs") });
                }
                enumerate(gp->topLevel);
            });
        HostExec::start(*rp);
    };

    // Any watched change → re-probe. Re-seed only when the burst may have
    // widened the tree (ANTS-5109): `git ls-files` lists the whole tree and
    // its output is parsed on the GUI thread, so a plain edit skips it.
    // `.gitignore` and `index` can widen the set with no new directory. No
    // feedback loop: our probes are read-only (GIT_OPTIONAL_LOCKS=0 above), so
    // they never rewrite a watched path.
    watcher->setRescanNames({QStringLiteral(".gitignore"),
                             QStringLiteral("index")});
    QObject::connect(watcher, &DirTreeWatcher::changed, dialog,
                     [runProbes, reseed, watcher]() {
                         if (watcher->takeTreeMayHaveGrown()) reseed();
                         runProbes();
                     });

    // Manual Refresh — immediate re-probe + re-seed; also the fallback path if
    // inotify could not initialise (watcher->ok() == false).
    QObject::connect(refreshBtn, &QPushButton::clicked, dialog,
                     [runProbes, reseed]() { reseed(); runProbes(); });

    // Initial arm.
    reseed();

    return dialog;
}

QDialog *showCommit(QWidget *parent, const QString &cwd, const QString &commit,
                    const QString &themeName) {
    auto *dialog = new QDialog(parent);
    auto *probeHost = new ProbeHost(dialog);
    dialog->setObjectName(QStringLiteral("commitDialog"));
    dialog->setWindowTitle(QStringLiteral("Commit %1").arg(commit.left(12)));
    dialog->setMinimumSize(600, 400);
    dialog->resize(800, 600);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto chrome = DialogChrome::install(dialog, themeName, /*resizable=*/true,
                                        QStringLiteral("DiffViewer"));

    auto *layout = new QVBoxLayout(chrome.contentArea);
    auto *viewer = makeViewer(dialog, themeName);
    installBackToTop(viewer, themeName);
    auto *btnBox = new QHBoxLayout;
    auto *copyBtn = new QPushButton("Copy Commit", dialog);
    auto *closeBtn = new QPushButton("Close", dialog);
    btnBox->addStretch();
    btnBox->addWidget(copyBtn);
    btnBox->addWidget(closeBtn);
    QObject::connect(closeBtn, &QPushButton::clicked, dialog, &QDialog::close);
    layout->addWidget(viewer);
    layout->addLayout(btnBox);
    dialog->show();
    dialog->raise();
    dialog->activateWindow();

    // One round of one probe through show()'s own renderer. A commit does not
    // change, so there is no watcher and no refresh.
    auto view = std::make_shared<ReviewView>();
    view->dialog = dialog;
    view->viewer = viewer;
    view->copyBtn = copyBtn;
    view->probeHost = probeHost;
    view->cwd = cwd;
    view->themeName = themeName;
    view->gitEnv = QProcessEnvironment::systemEnvironment();
    view->gitEnv.insert(QStringLiteral("GIT_OPTIONAL_LOCKS"), QStringLiteral("0"));
    auto state = std::make_shared<ProbeState>();
    state->cwd = cwd;
    state->diffTitle = QStringLiteral("Commit %1").arg(commit);
    state->diffCommand = QStringLiteral("git show %1").arg(commit);
    const auto finalize = [view, state]() { renderRound(view, state); };
    startProbe(dialog, probeHost, cwd, view->gitEnv, finalize, view->roundProcs,
               {"-c", "core.quotePath=false", "show", "--no-color", "--stat", "--patch",
                commit, "--"},
               &ProbeState::diff, state.get(), &ProbeState::diffTruncated);
    return dialog;
}

}  // namespace diffviewer
