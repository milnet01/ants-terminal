#include "diffviewer.h"

#include "clipboardguard.h"
#include "dialogchrome.h"
#include "themes.h"
#include "treewatcher.h"
#include "hostexec.h"   // ANTS-5598 — git and gh run on the host inside a Flatpak
#include "reviewwip.h"  // ANTS-6806 — the Work in progress lines

#include <QDialog>
#include <QFile>
#include <QDateTime>
#include <QHash>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QStringLiteral>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>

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

// New-side path from a `diff --git a/<old> b/<new>` header line; empty if
// the line isn't a diff header. Used to key the jump-target anchors.
// ANTS-6983 — split where the two halves name the same path, so a path
// holding " b/" keys right; a rename, whose halves differ, falls back to
// the first " b/".
QString diffHeaderPath(const QString &line) {
    if (!line.startsWith(QStringLiteral("diff --git "))) return {};
    const QString rest = line.mid(11);   // "a/<p> b/<p>": 2 * size(p) + 5
    const qsizetype n = (rest.size() - 5) / 2;
    if (n > 0 && rest.size() == 2 * n + 5 && rest.startsWith(QStringLiteral("a/"))
        && rest.mid(2 + n, 3) == QStringLiteral(" b/") && rest.mid(2, n) == rest.mid(5 + n))
        return rest.mid(5 + n);
    const int b = line.indexOf(QStringLiteral(" b/"));
    if (b < 0) return {};
    return line.mid(b + 3).trimmed();
}

// ANTS-3632 — total line count of a working-tree file, for the "(N lines)"
// suffix in the Status list. Returns -1 when the count would be absent or
// meaningless, and the caller then renders no suffix: a deleted path, an
// unreadable file, a binary, or a file past kMaxScanBytes. Failing soft
// matters more than completeness here — a wrong number next to a filename
// is worse than no number.
//
// Read in fixed-size chunks rather than readAll(): the Status list routinely
// includes multi-MiB files, such as this repo's own ROADMAP.md, and the
// dialog should not hold a whole file in memory just to count newlines.
int fileLineCountUncached(const QString &absPath) {
    QFile f(absPath);
    if (!f.open(QIODevice::ReadOnly)) return -1;
    constexpr qint64 kMaxScanBytes = 64LL * 1024 * 1024;
    if (f.size() > kMaxScanBytes) return -1;

    constexpr int kChunk = 64 * 1024;
    QByteArray buf(kChunk, Qt::Uninitialized);
    qint64 lines = 0;
    bool   sawAny = false;
    char   last = '\n';
    while (true) {
        const qint64 n = f.read(buf.data(), kChunk);
        if (n <= 0) break;
        // Binary sniff on the first chunk only — same test the New-files
        // renderer uses. A NUL anywhere later is vanishingly rare in a
        // file whose head is clean, and re-checking every chunk would
        // double the scan cost for no practical gain.
        if (!sawAny && buf.left(static_cast<int>(n)).contains('\0')) return -1;
        sawAny = true;
        for (qint64 i = 0; i < n; ++i) {
            if (buf.at(static_cast<int>(i)) == '\n') ++lines;
        }
        last = buf.at(static_cast<int>(n - 1));
    }
    if (!sawAny) return 0;              // empty file
    if (last != '\n') ++lines;          // count a final unterminated line
    return static_cast<int>(lines);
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
    const QString s = raw.trimmed();
    if (s.size() < 2 || !s.startsWith(QLatin1Char('"')) || !s.endsWith(QLatin1Char('"')))
        return s;
    const QByteArray in = s.mid(1, s.size() - 2).toUtf8();
    QByteArray out;
    for (qsizetype i = 0; i < in.size(); ++i) {
        const char c = in.at(i);
        if (c != '\\' || i + 1 == in.size()) { out += c; continue; }
        const char e = in.at(++i);
        if (e >= '0' && e <= '7' && i + 2 < in.size()) {
            out += char(in.mid(i, 3).toInt(nullptr, 8));
            i += 2;
            continue;
        }
        switch (e) {
        case 'a': out += '\a'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'v': out += '\v'; break;
        default:  out += e;     break;   // `\"` and `\\`
        }
    }
    return QString::fromUtf8(out);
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

}  // namespace

QDialog *show(QWidget *parent,
              const QString &cwd,
              const QString &themeName,
              const QString &roadmapPath) {
    // Build the dialog BEFORE running any git command. Plain
    // Qt::Dialog flags — no modality (ApplicationModal was causing
    // flaky first-open on KWin when combined with the frameless
    // parent + focus-redirect lambda; the async git probes were
    // fine, but Qt's modal state transition doesn't compose well
    // with our chrome-auto-refocus path). Modality is enforced at
    // the call site by disabling the "Review Changes" button until
    // the dialog closes — simpler, no Qt modal state machine, and
    // satisfies the user spec "preventing further clicks until
    // the dialog is closed" at the binding site (the button).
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

    auto *btnBox = new QHBoxLayout;
    auto *liveStatus = new QLabel(dialog);
    liveStatus->setObjectName(QStringLiteral("reviewLiveStatus"));
    liveStatus->setStyleSheet("color: gray; font-size: 11px;");
    auto *refreshBtn = new QPushButton("Refresh", dialog);
    refreshBtn->setObjectName(QStringLiteral("reviewRefreshBtn"));
    auto *closeBtn = new QPushButton("Close", dialog);
    auto *copyBtn = new QPushButton("Copy Diff", dialog);
    btnBox->addWidget(liveStatus);
    btnBox->addStretch();
    btnBox->addWidget(refreshBtn);
    btnBox->addWidget(copyBtn);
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

    // Shared state for the async probes. When all finish (or error
    // out), we rebuild the viewer HTML with the real data and
    // re-install the copy handler. std::shared_ptr because lambdas
    // outlive any single QProcess callback.
    //
    // 0.7.32 — branches + crossUnpushed added so the dialog surfaces
    // work that lives on branches OTHER than HEAD. Pre-fix, the only
    // commit-level signal was `@{u}..HEAD` which is HEAD-only — a
    // user with five feature branches each holding unpushed commits
    // would see "no unpushed" if they happened to be on a clean
    // branch. User feedback 2026-04-25.
    //
    // 0.7.32 (live updates) — every refresh constructs a fresh
    // ProbeState so an in-flight refresh whose probes outlive the
    // next refresh can't decrement the new pending counter and
    // render half-populated HTML. Each round holds its state in a
    // shared_ptr; the generation counter discards an older round.
    struct ProbeState {
        QString cwd;
        QString status;
        QString diff;
        QString unpushed;
        QString branches;        // git for-each-ref refs/heads
        QString crossUnpushed;   // git log --branches --not --remotes
        // ANTS-6983 — git rev-parse --show-toplevel: the folder the status
        // and diff paths are relative to, so the files are read from it.
        QString topLevel;
        // One per runAsync(...) call at the end of runProbes. A new probe
        // bumps this, gets a field above, and joins rawKey, the empty
        // check and the Copy-Diff payload in finalize (topLevel joins
        // rawKey only: it is not output to show).
        int pending = 6;
        quint64 generation = 0;      // ANTS-5059 — which refresh round
        bool diffTruncated = false;  // ANTS-5059 — diff cut at the cap
    };

    QPointer<QDialog> dlgGuard(dialog);
    QPointer<QTextBrowser> viewerGuard(viewer);
    QPointer<QPushButton> copyGuard(copyBtn);
    QPointer<QLabel> liveStatusGuard(liveStatus);

    // 0.7.37 — last rendered HTML, shared across runProbes invocations.
    // Used by finalize() to (a) skip setHtml when the new render is
    // byte-identical to the last one (the common case during idle
    // live-update tics — preserves selection, cursor, AND scroll
    // byte-perfectly), and (b) detect "first render" on dialog open
    // (empty string sentinel — first render restores no scroll
    // position). User report 2026-04-25: "the constant resetting of
    // the text means that if I scroll, it resets to the beginning
    // every refresh."
    auto lastHtml = std::make_shared<QString>();
    // ANTS-5059 — the newest refresh round, so an older round's probes
    // finishing late cannot overwrite a newer view; and the last round's raw
    // probe output, so an unchanged round skips building the HTML at all.
    auto generation = std::make_shared<quint64>(0);
    auto lastRaw = std::make_shared<QString>();

    // ANTS-3509 — every git command this dialog runs sets GIT_OPTIONAL_LOCKS=0
    // so a read-only probe never refreshes/rewrites the index as a side effect
    // (git's documented flag for polling tools). Without it, our own
    // `git status` could rewrite .git/index, which the inotify watcher below
    // would see as a change → re-probe → status → … an endless loop.
    QProcessEnvironment gitEnv = QProcessEnvironment::systemEnvironment();
    gitEnv.insert(QStringLiteral("GIT_OPTIONAL_LOCKS"), QStringLiteral("0"));

    // 0.7.32 (live updates) — runProbes spawns the six async git
    // probes and fires-and-forgets. Called once on dialog open, then
    // again every time the DirTreeWatcher debounce timer fires
    // OR the user clicks Refresh. Each call constructs a fresh
    // ProbeState so concurrent in-flight probes from a previous
    // refresh can't poison the new render.
    // ANTS-6620 — the newest round's probe processes. A new round cancels
    // the one still running, so a change burst that outlasts a probe cannot
    // pile up git processes; its render would lose to the new round anyway.
    auto roundProcs = std::make_shared<QList<QPointer<QProcess>>>();
    auto runProbes = [dialog, probeHost, cwd, dlgGuard, viewerGuard, copyGuard,
                      liveStatusGuard, themeName, lastHtml, gitEnv,
                      generation, lastRaw, roadmapPath, roundProcs]() {
        if (!dlgGuard) return;
        const QList<QPointer<QProcess>> previous = *roundProcs;
        roundProcs->clear();
        for (const QPointer<QProcess> &old : previous) {
            if (!old) continue;
            old->disconnect();   // first, as in ~ProbeHost
            if (old->state() != QProcess::NotRunning) {
                old->kill();
                old->waitForFinished(200);   // reap the killed child
            }
            old->deleteLater();
        }
        if (liveStatusGuard) {
            liveStatusGuard->setText(QStringLiteral("● refreshing…"));
            // ANTS-5109 — theme colours, not literals (dialogs.md D1).
            liveStatusGuard->setStyleSheet(
                QStringLiteral("color: %1; font-size: 11px;")
                    .arg(Themes::byName(themeName).ansi[3].name()));
        }

        auto state = std::make_shared<ProbeState>();
        state->cwd = cwd;
        quint64 &currentGeneration = *generation;
        state->generation = ++currentGeneration;   // ANTS-5059

    // Still inside runProbes, though indented one level shallow: finalize
    // and runAsync are built afresh every refresh round, around that
    // round's `state`. Per-dialog state goes above runProbes. The lambda
    // closes at `};  // close runProbes lambda`.
    //
    // Finalizer: called once per probe. When pending hits 0, render
    // the full HTML.
    auto finalize = [state, dlgGuard, viewerGuard, copyGuard,
                     liveStatusGuard, themeName, lastHtml, generation,
                     lastRaw, roadmapPath]() {
        if (--state->pending > 0) return;
        if (!dlgGuard || !viewerGuard) return;
        // ANTS-5059 — a newer round has started; its render wins.
        if (state->generation != *generation) return;
        if (liveStatusGuard) {
            liveStatusGuard->setText(QStringLiteral(
                "● live — auto-refresh on git changes"));
            liveStatusGuard->setStyleSheet(
                QStringLiteral("color: %1; font-size: 11px;")
                    .arg(Themes::byName(themeName).ansi[2].name()));
        }

        // ANTS-5059 — skip the build when no probe's output changed. Not when
        // untracked files are listed: their content is read from disk below,
        // and an edit to one changes nothing a probe reports.
        const QStringList untracked = untrackedFiles(state->status);
        const bool listsUntracked = !untracked.isEmpty();
        const QString rawKey = state->status + QChar(0x1f) + state->diff
            + QChar(0x1f) + state->unpushed + QChar(0x1f) + state->branches
            + QChar(0x1f) + state->crossUnpushed + QChar(0x1f) + state->topLevel;
        if (!listsUntracked && !lastHtml->isEmpty() && *lastRaw == rawKey)
            return;
        *lastRaw = rawKey;

        // Lambda-local alias `lth` (lambda theme) — avoids shadowing the
        // outer `th` at the enclosing function scope.
        const Theme &lth = Themes::byName(themeName);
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
        QSet<QString> anchoredPaths;
        for (const QString &dl : state->diff.split('\n')) {
            const QString p = diffHeaderPath(dl);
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

        // ANTS-1886 — new (untracked) files: render each as a synthetic
        // addition diff so their content is visible, not just a bare path.
        // A binary file gets a one-line summary; one over 200 KB is cut at
        // 200 KB and its hunk header says so.
        // ANTS-6925 — rendered before Status, so only the files it shows
        // join anchoredPaths; it is appended after Diff.
        QString newFilesHtml;
        if (!untracked.isEmpty()) {
            newFilesHtml += sectionHeader(QStringLiteral("New files"));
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
                constexpr qint64 kCap = 200LL * 1024;
                const QByteArray raw = nf.read(kCap + 1);
                nf.close();
                shownBytes += raw.size();
                const bool truncated = (raw.size() > kCap);
                const QByteArray body = truncated ? raw.left(kCap) : raw;
                if (body.contains('\0')) {
                    newFilesHtml += QStringLiteral(
                                "<span style='color: %1;'>diff --git a/%2 b/%2"
                                " (binary, %3 bytes)</span>\n")
                                .arg(lth.ansi[3].name(), rel.toHtmlEscaped())
                                .arg(QFileInfo(abs).size());
                    continue;
                }
                const QStringList bodyLines = QString::fromUtf8(body).split('\n');
                newFilesHtml += QStringLiteral(
                            "<span style='color: %1;'>diff --git a/%2 b/%2</span>\n"
                            "<span style='color: %1;'>--- /dev/null</span>\n"
                            "<span style='color: %1;'>+++ b/%2</span>\n")
                            .arg(lth.ansi[3].name(), rel.toHtmlEscaped());
                newFilesHtml += QStringLiteral(
                            "<span style='color: %1;'>@@ -0,0 +1,%2 @@%3</span>\n")
                            .arg(lth.ansi[4].name())
                            .arg(bodyLines.size())
                            .arg(truncated
                                 ? QStringLiteral(" (truncated at 200 KB)")
                                 : QString{});
                const QString addColor = lth.ansi[2].name();
                for (const QString &ln : bodyLines)
                    newFilesHtml += QStringLiteral("<span style='color: %1;'>+%2</span>\n")
                                .arg(addColor, ln.toHtmlEscaped());
            }
            if (shown < untracked.size())
                newFilesHtml += QStringLiteral(
                    "<span style='color: %1;'>… %2 more new files not shown — run "
                    "git status in a terminal for the rest.</span>\n")
                    .arg(lth.ansi[3].name())
                    .arg(untracked.size() - shown);
        }

        // ANTS-6806 — name the uncommitted work the way its commit will be
        // named: "<ID>: <summary>" per roadmap id the diff adds.
        if (!roadmapPath.isEmpty()) {
            const QStringList wip = reviewwip::lines(
                state->diff, reviewwip::headlines(roadmapPath));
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
        if (!state->status.isEmpty()) {
            section(QStringLiteral("Status"));
            for (const QString &line : state->status.split('\n')) {
                QString esc = line.toHtmlEscaped();
                if (line.startsWith("##")) {
                    html += QStringLiteral("<span style='color: %1;'>")
                                .arg(lth.ansi[4].name()) + esc + "</span>\n";
                } else if (line.startsWith("?? ")) {
                    // Untracked new file — swap the cryptic ?? for a readable
                    // NF marker; the path links to its New-files hunk.
                    const QString rel = statusPath(line.mid(3));   // ANTS-6620
                    html += QStringLiteral("<span style='color: %1;'>NF</span> ")
                                .arg(lth.ansi[2].name())
                         + fileLink(rel, line.mid(3))
                         + countSuffix(rel) + "\n";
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
                    html += code.toHtmlEscaped() + fileLink(key, path);
                    // ANTS-3632 — size of the file as it stands now. Keyed on
                    // the NEW path so a rename reports the file that exists.
                    // A staged deletion ("D ") has no working-tree file, so
                    // fileLineCount fails soft and no suffix is appended.
                    html += countSuffix(key);
                    html += "\n";
                } else {
                    html += esc + "\n";
                }
            }
            html += "\n";
        }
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
            section(QStringLiteral("Diff"));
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
            for (const QString &line : state->diff.split('\n')) {
                const bool isHeader = line.startsWith("diff --git ");
                if (inStatRegion && isHeader)
                    inStatRegion = false;
                // ANTS-1965/1966 — jump-target anchor immediately before
                // each file's patch header, so Status / diffstat links
                // land on the hunk.
                if (isHeader) {
                    const QString hp = diffHeaderPath(line);
                    if (!hp.isEmpty())
                        html += QStringLiteral("<a name='%1'></a>")
                                    .arg(fileAnchorId(hp));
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
                    html += QStringLiteral("<span style='color: %1;'>").arg(lth.ansi[2].name()) + esc + "</span>\n";
                else if (line.startsWith('-') && !line.startsWith("---"))
                    html += QStringLiteral("<span style='color: %1;'>").arg(lth.ansi[1].name()) + esc + "</span>\n";
                else if (line.startsWith("@@"))
                    html += QStringLiteral("<span style='color: %1;'>").arg(lth.ansi[4].name()) + esc + "</span>\n";
                else if (line.startsWith("diff ") || line.startsWith("index "))
                    html += QStringLiteral("<span style='color: %1;'>").arg(lth.ansi[3].name()) + esc + "</span>\n";
                else
                    html += esc + "\n";
            }
            if (state->diffTruncated)   // ANTS-5059
                html += QStringLiteral(
                    "<span style='color: %1;'>… diff truncated at 1 MiB — run "
                    "git diff in a terminal for the rest.</span>\n")
                    .arg(lth.ansi[3].name());
        }
        html += newFilesHtml;   // rendered above, before Status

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

        // 0.7.37 — preserve scroll position across live refreshes. The
        // 0.7.32 live-update path called setHtml unconditionally on every
        // probe completion (every git change, every 300ms debounce
        // window), which resets the QTextEdit document and snaps the
        // scroll bar back to the top. On a long diff with active live
        // updates the dialog became unscrollable — every flick of the
        // wheel races with the next refresh. User report 2026-04-25:
        // "the constant resetting of the text means that if I scroll, it
        // resets to the beginning every refresh."
        //
        // Two-layer fix:
        //   (1) Skip setHtml entirely when the rendered HTML is byte-
        //       identical to the last render (the common case — branch
        //       metadata refreshes that don't change anything visible).
        //       Preserves selection, cursor, AND scroll byte-perfectly.
        //   (2) When content does change, capture vertical/horizontal
        //       scroll positions before setHtml and restore them
        //       (clamped to the new max so a shorter render after a
        //       commit doesn't over-scroll). Selection is lost in this
        //       branch — Qt re-parses HTML into a fresh QTextDocument —
        //       but the dialog still feels stable.
        if (*lastHtml == html) {
            return;
        }
        const bool isFirstRender = lastHtml->isEmpty();
        *lastHtml = html;

        QScrollBar *vbar = viewerGuard->verticalScrollBar();
        QScrollBar *hbar = viewerGuard->horizontalScrollBar();
        const int vPos = (vbar && !isFirstRender) ? vbar->value() : 0;
        const int hPos = (hbar && !isFirstRender) ? hbar->value() : 0;

        viewerGuard->setHtml(html);

        if (vbar && !isFirstRender) vbar->setValue(std::min(vPos, vbar->maximum()));
        if (hbar && !isFirstRender) hbar->setValue(std::min(hPos, hbar->maximum()));

        if (copyGuard) {
            // Wire the Copy button now that the data is known. This runs on
            // every refresh whose HTML changed, so disconnect first: each
            // render replaces the last one's handler instead of stacking.
            // ANTS-5774 — only our own clicked handler: a bare disconnect()
            // also cut Qt's style-cache cleanup on destroyed(), so the
            // deleted button crashed the next qApp->setStyleSheet().
            QObject::disconnect(copyGuard, &QPushButton::clicked, copyGuard, nullptr);
            QObject::connect(copyGuard, &QPushButton::clicked, copyGuard, [state]() {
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
                    combined += "# Diff\n" + state->diff;
                if (state->diffTruncated)   // ANTS-5059
                    combined += QStringLiteral("\n[diff truncated at 1 MiB]\n");
                clipboardguard::writeText(combined,
                    clipboardguard::Source::Trusted);
            });
        }
    };

    // Spawn one async QProcess per probe (still inside runProbes, so one
    // runAsync per refresh round). Each one writes into its
    // slot on the shared ProbeState when it finishes, then calls
    // finalize(). No blocking on the UI thread.
    // ANTS-5059 — parented to the dialog, not the caller: closing it kills
    // the probes, and their callbacks cannot outlive it. ANTS-5128 — via
    // the ProbeHost child, which does the killing before they are
    // destroyed rather than leaving it to ~QProcess.
    // ANTS-6515 — stdout is read as git writes it, so QProcess never holds
    // a whole diff. With `cut` set, at most kMaxProbeBytes are kept, ending
    // at a line boundary, and *cut says the rest was dropped.
    auto runAsync = [dialog, probeHost, cwd, gitEnv, finalize, roundProcs](
                                                    const QStringList &args,
                                                    QString ProbeState::*slot,
                                                    ProbeState *st,
                                                    bool ProbeState::*cut = nullptr) {
        constexpr qsizetype kMaxProbeBytes = 1024LL * 1024;
        auto *p = new QProcess(probeHost);
        roundProcs->append(p);
        p->setWorkingDirectory(cwd);
        p->setProcessEnvironment(gitEnv);
        p->setProgram("git");
        p->setArguments(args);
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
            [st_ptr, slot, cut, pg, out, over, take, finalize](int /*code*/,
                                                              QProcess::ExitStatus /*es*/) {
                take();
                if (cut && *over) {
                    const qsizetype nl = out->lastIndexOf('\n');
                    if (nl > 0) out->truncate(nl);
                    st_ptr->*cut = true;
                }
                st_ptr->*slot = QString::fromUtf8(*out).trimmed();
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
    };

    // ANTS-6620 — core.quotePath=false: a non-ASCII path is printed as it
    // is, so the Status, diffstat and `diff --git` header keys all match.
    // ANTS-6983 — status.relativePaths=false: status paths are repo-root
    // relative, as the diff's are, when the dialog opens in a subfolder.
    runAsync({"-c", "core.quotePath=false", "-c", "status.relativePaths=false",
              "status", "-b", "--short"},
             &ProbeState::status, state.get());
    runAsync({"rev-parse", "--show-toplevel"}, &ProbeState::topLevel, state.get());
    runAsync({"-c", "core.quotePath=false", "diff", "--stat", "--patch", "HEAD"},
             &ProbeState::diff, state.get(),
             &ProbeState::diffTruncated);
    runAsync({"log", "--oneline", "--decorate", "@{u}..HEAD"},   &ProbeState::unpushed, state.get());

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
              "--oneline", "--decorate", "--max-count=200"},
             &ProbeState::crossUnpushed, state.get());
    };  // close runProbes lambda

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
        auto *ls = new QProcess(probeHost);
        ls->setWorkingDirectory(topLevel);
        ls->setProcessEnvironment(gitEnv);
        ls->setProgram(QStringLiteral("git"));
        ls->setArguments({QStringLiteral("ls-files"), QStringLiteral("-z"),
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
        auto *rp = new QProcess(probeHost);
        rp->setWorkingDirectory(cwd);
        rp->setProcessEnvironment(gitEnv);
        rp->setProgram(QStringLiteral("git"));
        rp->setArguments({QStringLiteral("rev-parse"),
                          QStringLiteral("--absolute-git-dir"),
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

}  // namespace diffviewer
