#include "claudebgtasksdialog.h"

#include "claudebgtasks.h"
#include "dialogchrome.h"
#include "themes.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSet>
#include <QTextEdit>
#include <QTextStream>
#include <QVBoxLayout>
#include <QtMath>

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace {

// ANTS-1144 — strip ANSI control sequences (CSI/SGR) from tail
// output. Pre-fix code rendered raw bytes, so a build log full of
// ncurses-style progress bars (`make -j$(nproc)` with colored
// output, claude-code's status bar, etc.) showed literal `^[[2J`
// and similar escape sequences in the dialog. The terminal proper
// has VtParser/TerminalGrid for this, but
// running a full VT state machine for tail rendering is overkill —
// a regex pass that drops the common CSI form (ESC `[` params
// `@-~` final byte) covers ~99% of in-the-wild noise without
// pulling in the parser link footprint.
QString stripAnsi(const QString &input) {
    static const QRegularExpression re(
        QStringLiteral("\x1B\\[[\\x20-\\x3f]*[\\x40-\\x7e]"));
    QString s = input;
    s.remove(re);
    // Also strip OSC sequences (ESC ] ... BEL) which command tools
    // sometimes emit for window-title updates. ESC 7-bit + ST or
    // BEL terminator.
    static const QRegularExpression osc(
        QStringLiteral("\x1B\\][^\x07\x1B]*(?:\x07|\x1B\\\\)"));
    s.remove(osc);
    return s;
}

// The folder a session's agents write their transcripts in: subagents, under
// the folder named for the session's own transcript. Empty when there is none.
QString agentFolder(const QString &transcript) {
    const QLatin1String suffix(".jsonl");
    if (!transcript.endsWith(suffix)) return {};
    return QFileInfo(transcript.chopped(suffix.size())
                     + QStringLiteral("/subagents")).canonicalFilePath();
}

// An agent's output file is a symlink to its transcript. Only this session's
// agents are read: the path comes from the transcript's own records.
bool isAgentTranscript(const QString &canonical, const QString &agents) {
    return !agents.isEmpty()
        && canonical.startsWith(agents + QLatin1Char('/'))
        && canonical.endsWith(QLatin1String(".jsonl"));
}

// What the agent wrote and which tools it called, one entry per line.
QString transcriptText(const QString &jsonl) {
    QString out;
    const auto lines = QStringView(jsonl).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QStringView line : lines) {
        const QJsonObject ev = QJsonDocument::fromJson(line.toUtf8()).object();
        if (ev.value(QStringLiteral("type")).toString() != QLatin1String("assistant"))
            continue;
        const QJsonArray content = ev.value(QStringLiteral("message")).toObject()
                                       .value(QStringLiteral("content")).toArray();
        for (const QJsonValue &v : content) {
            const QJsonObject block = v.toObject();
            const QString type = block.value(QStringLiteral("type")).toString();
            if (type == QLatin1String("text"))
                out += block.value(QStringLiteral("text")).toString() + QLatin1Char('\n');
            else if (type == QLatin1String("tool_use"))
                out += QStringLiteral("> ")
                     + block.value(QStringLiteral("name")).toString() + QLatin1Char('\n');
        }
    }
    return out;
}

// Validate `path` is inside the legitimate task-output tree
// (`/tmp/claude-$UID/`), or is one of `agents`' transcripts, and points at a
// regular file before opening.
// Without this, a hostile transcript event (LLM01-reachable) can set
// `outputPath` to `~/.ssh/id_ed25519` or `/etc/shadow` (when readable
// by uid) and have its contents rendered into the dialog.
// canonicalFilePath() is the defence: it resolves every symlink and
// `..`. The lstat below only checks that the result is a regular file.
//
// ANTS-5092 — returns the canonical path it validated, and tailFile opens
// THAT. Opening the original path let a symlink swapped in after the check
// point the read somewhere else.
QString tailPathSafe(const QString &path, const QString &agents) {
    if (path.isEmpty()) return {};
    const QString canonical = QFileInfo(path).canonicalFilePath();
    if (canonical.isEmpty()) return {};
    const QString base = QStringLiteral("/tmp/claude-%1/")
                             .arg(static_cast<uint>(::getuid()));
    if (!canonical.startsWith(base) && !isAgentTranscript(canonical, agents))
        return {};
    struct stat st{};
    if (::lstat(canonical.toLocal8Bit().constData(), &st) != 0) return {};
    return S_ISREG(st.st_mode) ? canonical : QString();
}

// Read up to `maxBytes` from the tail of `path` and return as UTF-8. We
// scope the read because some background tasks (e.g. a long `make
// -j$(nproc)`) can fill the .output file with megabytes of compiler
// noise and rendering all of that into a QTextEdit costs more than the
// user wants to pay every refresh.
QString tailFile(const QString &path, const QString &agents,
                 qint64 maxBytes = 32 * 1024) {
    const QString safe = tailPathSafe(path, agents);
    if (safe.isEmpty()) return {};
    QFile f(safe);
    if (!f.open(QIODevice::ReadOnly)) return {};
    // A transcript record can be far longer than the text drawn from it, so
    // more of the file is read and the text is cut afterwards.
    const bool transcript = isAgentTranscript(safe, agents);
    const qint64 size = f.size();
    // A window holding no text (one record or line longer than it) is widened
    // up to this, which bounds the work done on each refresh.
    constexpr qint64 kMaxWindow = 8 * 1024 * 1024;
    qint64 start = 0;
    QString s;
    for (qint64 window = transcript ? 16 * maxBytes : maxBytes;; window *= 4) {
        window = qMin(window, kMaxWindow);
        start = qMax<qint64>(0, size - window);
        f.seek(start);
        s = QString::fromUtf8(f.readAll());
        if (start > 0) {
            // Drop any partial line at the head of the window.
            const int firstNl = s.indexOf('\n');
            if (firstNl >= 0) s = s.mid(firstNl + 1);
        }
        if (transcript) s = transcriptText(s);
        if (!s.isEmpty() || start == 0 || window == kMaxWindow) break;
    }
    bool truncated = start > 0;
    if (transcript && s.size() > maxBytes) {
        s = s.right(maxBytes);
        s = s.mid(s.indexOf(QLatin1Char('\n')) + 1);
        truncated = true;
    }
    if (truncated)
        s.prepend(QStringLiteral("… (older output truncated)\n"));
    // ANTS-1144 — ANSI strip happens before the caller HTML-escapes.
    return stripAnsi(s);
}

QString humanAge(const QDateTime &start) {
    if (!start.isValid()) return {};
    const qint64 secs = start.secsTo(QDateTime::currentDateTimeUtc());
    if (secs < 0) return {};
    if (secs < 60) return QStringLiteral("%1s").arg(secs);
    if (secs < 3600) return QStringLiteral("%1m").arg(secs / 60);
    if (secs < 86400) return QStringLiteral("%1h%2m").arg(secs / 3600).arg((secs % 3600) / 60);
    return QStringLiteral("%1d").arg(secs / 86400);
}

} // namespace

ClaudeBgTasksDialog::ClaudeBgTasksDialog(ClaudeBgTaskTracker *tracker,
                                         const QString &themeName,
                                         QWidget *parent)
    : QDialog(parent),
      m_tracker(tracker),
      m_themeName(themeName) {
    setObjectName(QStringLiteral("claudeBgTasksDialog"));
    setWindowTitle(tr("Background Tasks"));
    setMinimumSize(600, 400);
    resize(900, 600);
    setAttribute(Qt::WA_DeleteOnClose);

    // ANTS-1242 — frameless + theme-aware TitleBar.
    auto chrome = DialogChrome::install(this, m_themeName, /*resizable=*/true,
                                        QStringLiteral("ClaudeBgTasksDialog"));
    QWidget *content = chrome.contentArea;

    auto *layout = new QVBoxLayout(content);
    auto *viewer = new QTextEdit(this);
    viewer->setReadOnly(true);
    viewer->setFont(QFont(QStringLiteral("Monospace"), 10));
    m_viewer = viewer;

    auto *btnBox = new QHBoxLayout;
    auto *liveStatus = new QLabel(this);
    liveStatus->setObjectName(QStringLiteral("bgTasksLiveStatus"));
    liveStatus->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));
    m_liveStatus = liveStatus;
    auto *refreshBtn = new QPushButton(tr("Refresh"), this);
    refreshBtn->setObjectName(QStringLiteral("bgTasksRefreshBtn"));
    auto *closeBtn = new QPushButton(tr("Close"), this);
    btnBox->addWidget(liveStatus);
    btnBox->addStretch();
    btnBox->addWidget(refreshBtn);
    btnBox->addWidget(closeBtn);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
    connect(refreshBtn, &QPushButton::clicked, this, &ClaudeBgTasksDialog::rebuild);

    layout->addWidget(viewer);
    layout->addLayout(btnBox);

    // Mirror Review Changes' debounce: coalesce bursts of fileChanged
    // signals (e.g. a tight write loop in the backgrounded process)
    // into one render every 200 ms.
    m_debounce.setInterval(200);
    m_debounce.setSingleShot(true);
    connect(&m_debounce, &QTimer::timeout, this, &ClaudeBgTasksDialog::rebuild);

    connect(&m_watcher, &QFileSystemWatcher::fileChanged,
            this, &ClaudeBgTasksDialog::scheduleRebuild);

    if (tracker) {
        connect(tracker, &ClaudeBgTaskTracker::tasksChanged,
                this, &ClaudeBgTasksDialog::scheduleRebuild);
        // ANTS-5049 — close with the tracker: every refresh path reads it.
        connect(tracker, &QObject::destroyed, this, &QDialog::close);
    }

    rewatch();
    rebuild();
}

void ClaudeBgTasksDialog::scheduleRebuild() {
    // A pending render is not restarted: a task writing output more often
    // than every 200 ms would otherwise push the render back forever.
    if (!m_debounce.isActive()) {
        if (m_liveStatus) {
            m_liveStatus->setText(QStringLiteral("● refreshing…"));
            m_liveStatus->setStyleSheet(QStringLiteral("color: #e0a020; font-size: 11px;"));
        }
        m_debounce.start();
    }
    rewatch();
}

void ClaudeBgTasksDialog::rewatch() {
    const ClaudeBgTaskTracker *const tracker = m_tracker.data();
    if (!tracker) return;
    QStringList wanted;
    if (!tracker->transcriptPath().isEmpty())
        wanted << tracker->transcriptPath();
    const auto tasks = tracker->tasks();
    for (const auto &t : tasks) {
        // ANTS-5092 — a finished task's output no longer changes.
        if (!t.finished && !t.outputPath.isEmpty() && QFileInfo::exists(t.outputPath))
            wanted << t.outputPath;
    }
    const QStringList have = m_watcher.files();
    QStringList toAdd, toRemove;
    for (const QString &p : wanted) if (!have.contains(p)) toAdd << p;
    for (const QString &p : have) if (!wanted.contains(p)) toRemove << p;
    if (!toRemove.isEmpty()) m_watcher.removePaths(toRemove);
    if (!toAdd.isEmpty()) m_watcher.addPaths(toAdd);
}

void ClaudeBgTasksDialog::rebuild() {
    const ClaudeBgTaskTracker *const tracker = m_tracker.data();
    if (!m_viewer || !tracker) return;
    const Theme &th = Themes::byName(m_themeName);

    const auto tasks = tracker->tasks();
    int running = 0;
    QSet<QString> liveIds;
    for (const auto &t : tasks) {
        if (!t.finished) ++running;
        liveIds.insert(t.id);
    }
    // ANTS-5203 — forget the output of tasks the tracker no longer lists.
    m_outputTails.removeIf([&liveIds](QHash<QString, OutputTail>::iterator it) {
        return !liveIds.contains(it.key());
    });

    QString html;
    html += QStringLiteral("<pre style='color: %1; background: %2; "
                          "font-family: Monospace; font-size: 10pt;'>")
                .arg(th.textPrimary.name(), th.bgPrimary.name());

    if (tasks.isEmpty()) {
        html += QStringLiteral("<span style='color: %1;'>No background tasks "
                              "in the active Claude Code session.</span>")
                    .arg(th.textSecondary.name());
    } else {
        html += QStringLiteral("<span style='color: %1;'>%2 task%3 "
                              "(%4 running)</span>\n\n")
                    .arg(th.textSecondary.name())
                    .arg(tasks.size())
                    .arg(tasks.size() == 1 ? QString() : QStringLiteral("s"))
                    .arg(running);

        for (const auto &t : tasks) {
            const QString stateColor = t.finished
                ? th.ansi[8].name()             // bright black — finished
                : th.ansi[2].name();            // green — running
            const QString stateText = t.finished ? QStringLiteral("finished")
                                                  : QStringLiteral("running");
            const QString age = humanAge(t.startedAt);

            html += QStringLiteral(
                "<span style='color: %1;'>=== %2 (%3) "
                "<span style='color: %4;'>[%5%6]</span></span>\n")
                .arg(th.ansi[6].name())   // cyan header
                .arg(t.id.toHtmlEscaped(),
                     t.tool.toHtmlEscaped())
                .arg(stateColor,
                     stateText,
                     age.isEmpty() ? QString() : (QStringLiteral(" · ") + age));

            if (!t.description.isEmpty() && t.description != t.command) {
                html += QStringLiteral("<span style='color: %1;'>%2</span>\n")
                            .arg(th.textSecondary.name(),
                                 t.description.toHtmlEscaped());
            }
            if (!t.command.isEmpty()) {
                html += QStringLiteral("<span style='color: %1;'>$ %2</span>\n")
                            .arg(th.textSecondary.name(),
                                 t.command.toHtmlEscaped());
            }
            html += QStringLiteral("<span style='color: %1;'>--- output (%2)</span>\n")
                        .arg(th.textSecondary.name(),
                             t.outputPath.toHtmlEscaped());

            // ANTS-7345 — stat the output file and read it only when its size
            // or time moved. A missing file stats as -1, the never-read value,
            // so it is not read: tailFile would return nothing anyway.
            // ANTS-5092 — once a finished task has had that check, its output
            // is kept as it is. A resumed task runs again and is checked again.
            OutputTail &tail = m_outputTails[t.id];
            if (!t.finished || !tail.settled) {
                const QFileInfo fi(t.outputPath);
                const qint64 size = fi.exists() ? fi.size() : -1;
                const qint64 mtimeMs = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : -1;
                if (size != tail.size || mtimeMs != tail.mtimeMs) {
                    tail.html = tailFile(t.outputPath,
                                         agentFolder(tracker->transcriptPath()))
                                    .toHtmlEscaped();
                    tail.size = size;
                    tail.mtimeMs = mtimeMs;
                }
                tail.settled = t.finished;
            }
            if (tail.html.isEmpty()) {
                // A monitor has no output file (ClaudeBackgroundTask::outputPath).
                const bool monitor = t.kind == ClaudeBackgroundTask::Kind::Monitor;
                html += QStringLiteral("<span style='color: %1;'>%2</span>\n")
                            .arg(th.textSecondary.name(),
                                 monitor ? QStringLiteral("(a monitor keeps no output here)")
                                         : QStringLiteral("(no output yet)"));
            } else {
                html += tail.html;
                if (!html.endsWith('\n')) html += '\n';
            }
            html += '\n';
        }
    }
    html += QStringLiteral("</pre>");

    // 0.7.37 scroll-preservation pattern: skip identical renders, then
    // capture vbar/hbar before setHtml, restore after with qMin
    // clamp. The hash is per-dialog (member, not static) so multiple
    // dialogs don't fight over the cache. ANTS-5203 — a hash, not a second
    // copy of the page beside the viewer's own document.
    const size_t htmlHash = qHash(html);
    if (m_rendered && m_lastHtmlHash == htmlHash) {
        if (m_liveStatus) {
            m_liveStatus->setText(QStringLiteral("● live"));
            m_liveStatus->setStyleSheet(
                QStringLiteral("color: %1; font-size: 11px;").arg(th.ansi[2].name()));
        }
        return;
    }
    const bool isFirstRender = !m_rendered;
    m_rendered = true;
    m_lastHtmlHash = htmlHash;

    QScrollBar *vbar = m_viewer->verticalScrollBar();
    QScrollBar *hbar = m_viewer->horizontalScrollBar();
    const int vPos = (vbar && !isFirstRender) ? vbar->value() : 0;
    const int hPos = (hbar && !isFirstRender) ? hbar->value() : 0;
    const bool wasAtBottom = vbar && (vbar->value() >= vbar->maximum() - 4);

    m_viewer->setHtml(html);

    if (vbar && !isFirstRender) {
        // If the user was tailing the bottom (auto-scroll behavior
        // most users expect from a "live tail" pane), keep them there.
        // Otherwise restore their absolute position.
        if (wasAtBottom) {
            vbar->setValue(vbar->maximum());
        } else {
            vbar->setValue(qMin(vPos, vbar->maximum()));
        }
    }
    if (hbar && !isFirstRender) hbar->setValue(qMin(hPos, hbar->maximum()));

    if (m_liveStatus) {
        m_liveStatus->setText(QStringLiteral("● live"));
        m_liveStatus->setStyleSheet(
            QStringLiteral("color: %1; font-size: 11px;").arg(th.ansi[2].name()));
    }
}
