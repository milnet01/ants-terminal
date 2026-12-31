// Memory use and parking of Claude sessions in terminal tabs.
#pragma once

#include "claudetabtracker.h"
#include "config.h"

#include <stop_token>

class SessionManagerDialog;
class QWidget;

namespace sessionmemory {

struct Helpers {
    pid_t pid = 0;
    qulonglong start = 0;
    QSet<QByteArray> commands;
};

struct TreeSample {
    qint64 pssKb = 0;
    qint64 cpuTicks = 0;
    int processes = 0;
    bool capped = false;
    bool approximate = false;
    bool otherDescendant = false;
    // Keep only the latest counters. An exiting child must not hide a busy sibling.
    QHash<pid_t, qint64> counters;
    Helpers helpers;
};
constexpr int kMaxTreePids = 256;
QHash<pid_t, TreeSample> sampleTrees(const QList<pid_t> &roots, const QString &procRoot = "/proc",
                                     const QHash<pid_t, pid_t> &claudes = {},
                                     const QHash<pid_t, Helpers> &known = {});
qint64 memAvailableKb(const QString &procRoot = "/proc");

enum class ParkVerdict { Ok, NotRunning, NoSession, Busy, WaitingOnUser,
                         DraftInComposer, ChildrenBusy, Unconfirmed, Measuring, TooRecent, Focused };
struct ParkInput {
    ClaudeState state;
    bool awaitingInput;
    bool resumableId;
    qint64 idleMs;
    bool composerEmpty;
    qint64 cpuMsLastMinute;
    bool focusedTab;
    bool backgroundPending = false;
    bool otherDescendant = false;
    bool confirmed = false;
    int cpuIntervals = 0;
};
ParkVerdict parkVerdict(const ParkInput &in, bool automatic, qint64 minIdleMs,
                        int busyCpuMs = Config::SessionManagerSettings{}.busyCpuMs);

enum class MemLevel { Ok, Low, Critical };
MemLevel nextLevel(MemLevel current, qint64 availKb, qint64 warnKb, qint64 criticalKb);

struct ParkedRecord {
    QString sessionId, cwd;
    QStringList flags;
    pid_t claudePid = 0;
    qulonglong startTicks = 0;
    qint64 lastInputMs = -1;
    qint64 waitUntilMs = 0;
};
QStringList allowedFlags(const QStringList &arguments);
QString resumeCommand(const ParkedRecord &record);
enum class ParkResult { Exited, StillRunning, NoSuchProcess };
ParkResult terminateAndWait(pid_t pid, int timeoutMs, std::optional<qulonglong> expected = {},
                            std::stop_token stop = {});

}  // namespace sessionmemory

class SessionMonitor : public QObject {
    Q_OBJECT
public:
    using Facts = ClaudeTabTracker::SessionFacts;
    struct Tab {
        Facts facts;
        ClaudeTabTracker::ShellState state;
        QString title;
        qint64 lastKeystrokeMs = -1;
        bool focused = false;
        TerminalWidget *terminal = nullptr;
        bool mayHoldDraft = false;  // A paste need not involve a key.
    };
    using Tabs = std::function<QList<Tab>()>;
    struct Actions {
        std::function<sessionmemory::ParkedRecord(const Facts &)> prepare;
        std::function<sessionmemory::ParkResult(pid_t, int, qulonglong)> terminate;
        std::function<ClaudeIntegration::RecordedSession(pid_t)> readSession;
        QString procRoot;   // Empty selects /proc.
    };
    struct Row {
        Tab tab;
        sessionmemory::ParkInput input;
        sessionmemory::TreeSample memory;
        QString project;
        bool parked;
        bool waiting;
    };

    explicit SessionMonitor(Tabs tabs, Actions actions = {}, QObject *parent = nullptr);
    ~SessionMonitor() override { m_stop.request_stop(); }
    // One observation of this exact session. An incomplete walk resets the CPU baseline.
    void recordSample(const Facts &facts, const sessionmemory::TreeSample &tree,
                      const ClaudeIntegration::RecordedSession &live, const QString &project = {});
    void configure(const Config::SessionManagerSettings &settings);
    void sample();
    QString procRoot() const { return m_actions.procRoot; }
    bool active() const { return m_timer.isActive(); }
    qint64 availableKb() const { return m_available; }
    QList<Row> rows() const;
    sessionmemory::ParkVerdict verdict(const Row &row, bool automatic) const;
    void observe(qint64 available, qint64 nowMs, const std::function<void(const Facts &)> &park);
    bool parking() const { return m_parking != 0; }
    void park(const Facts &facts, bool automatic);
    const sessionmemory::ParkedRecord *parkedRecord(pid_t shell) const;
    void forget(pid_t shell);
    void reconcile(pid_t shell, qint64 nowMs = QDateTime::currentMSecsSinceEpoch());

signals:
    void sampled();
    void recordsChanged();
    void parkFinished(pid_t shell, sessionmemory::ParkResult result);
    void message(const QString &text);
    void pressure(bool low);

private:
    void dropRecord(pid_t shell);
    bool eligible(const Facts &facts, bool automatic, const sessionmemory::TreeSample &fresh) const;
    void finish(const Facts &facts, const QString &title, sessionmemory::ParkResult result);

    struct History {
        Facts facts;
        bool confirmed = false;
        sessionmemory::TreeSample last;
        struct Sample { qint64 pssKb, cpuTicks, delta; };
        QList<Sample> samples;
        QString project;
        qint64 cpuMs(const sessionmemory::TreeSample &fresh = {}) const;
    };
    Tabs m_tabs;
    Actions m_actions;
    Config::SessionManagerSettings m_settings;
    std::stop_source m_stop;
    QTimer m_timer;
    qint64 m_sampleTime = 0;
    bool m_sampling = false;
    QHash<pid_t, History> m_history;
    QHash<pid_t, Facts> m_failed;
    QHash<pid_t, sessionmemory::ParkedRecord> m_parked;
    pid_t m_parking = 0;
    bool m_cancelled = false;
    qint64 m_available = -1;
    sessionmemory::MemLevel m_level = sessionmemory::MemLevel::Ok;
    qint64 m_nextPark = 0;
    bool m_announced = false;
};

// Lives with the window, including while the feature is switched off.
class SessionManagerController : public QObject {
    Q_OBJECT
public:
    SessionManagerController(SessionMonitor::Tabs tabs, SessionMonitor::Actions actions = {}, QWidget *parent = nullptr);
    void applyConfig(const Config &cfg);
    void setEnabled(bool on);
    SessionMonitor *monitor() const { return m_monitor; }
    SessionManagerDialog *open();
    void resume(pid_t shell);

signals:
    void enabledChanged(bool enabled);
    void message(const QString &text);
    void pressure(bool low);
    void recordsChanged();
    void goToTab(QObject *terminal);

private:
    SessionMonitor::Tabs m_tabs;
    SessionMonitor::Actions m_actions;
    Config::SessionManagerSettings m_settings;
    QString m_theme;
    SessionMonitor *m_monitor = nullptr;
    QPointer<SessionManagerDialog> m_dialog;
};
