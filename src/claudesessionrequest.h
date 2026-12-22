#pragma once

// ANTS-7912 — the session socket. Ants' copy of the Intelligent UI add-on
// sends one narrow request through `ants-terminal --claude-session`: open a
// new tab in this folder and start Claude with this message. Ants listens
// only while claude.reply_pages_enabled is on, which the Settings switch
// (ReplyPagesSwitch) sets. Remote control is not used.
// See docs/specs/ANTS-7912-claude-reply-pages-plugin.md.

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>

#include <sys/types.h>

class Config;
class QLocalServer;
class QLocalSocket;
class QProcess;
class QTimer;

class ClaudeSessionRequests : public QObject {
public:
    // § 3.4 bounds.
    static constexpr qint64 kMaxMessageBytes = 102400;
    static constexpr qint64 kBusyMs = 1000;
    static constexpr int kMaxPending = 8;
    static constexpr qint64 kExpiryMs = 600 * 1000;

    // What the window does for a request. `openTab` opens a tab in `cwd`,
    // types `line` into it and returns its index, with whether its shell
    // started and the shell's pid. `visible` says whether the window is on
    // screen; `tabShell` is the shell a new tab runs.
    struct Window {
        std::function<int(const QString &cwd, const QString &line,
                          bool *started, pid_t *shellPid)> openTab;
        std::function<bool()> visible;
        std::function<QString()> tabShell;
    };

    ClaudeSessionRequests(Window window, QObject *parent);
    ~ClaudeSessionRequests() override;

    // $XDG_RUNTIME_DIR/ants-terminal-session.sock, else
    // /tmp/ants-<uid>/ants-terminal-session.sock.
    static QString socketPath();

    // Attach this window to the socket, or let go of it; the socket file
    // goes when the last window lets go. True when attached afterwards.
    bool setListening(bool on);
    bool isListening() const { return !m_server.isNull(); }

    // Checks 2 to 5 of § 3.4, in order: the refusal code, or "" when the
    // request passes them. `shell` is the tab shell's path.
    static QString refusalCode(const QJsonObject &req, const QString &shell);
    // The line typed into the new tab for the message file at `path`.
    static QString commandLine(const QString &path);
    // One request line; the reply.
    QJsonObject handleRequest(const QByteArray &line);

    // The message files still pending, shared by every window: Claude seen
    // running in a tab deletes its file; so do 600 s and Ants' exit.
    static void noteClaudeRunning(pid_t shellPid);
    static void sweepExpired();
    static void deleteAllPending();
    static int pendingCount();
    // Test seam: the clock the busy check and the expiry read, in ms. Setting
    // it forgets the last accepted request.
    static void setClockForTest(std::function<qint64()> nowMs);

    // The client, run as `ants-terminal --claude-session <file>`: send the
    // file's text with `cwd`, print the reply, exit 0 (tab opened), 2
    // (refused), 3 (no listener) or 1 (another user's listener, no reply).
    static int runClient(const QString &messageFile, const QString &cwd,
                         const QString &socketPath);

private:
    void onNewConnection();
    void handleSocketLine(QLocalSocket *socket, QTimer *idleTimer, QByteArray &buf);

    Window m_window;
    QPointer<QLocalServer> m_server;
    QString m_path;
    int m_liveConnections = 0;
};

// § 3.5 — the Settings switch's claude plugin commands, run one after
// another with QProcess so the GUI never waits. `finished` gives the
// switch's state afterwards and the status text.
class ReplyPagesSwitch : public QObject {
    Q_OBJECT

public:
    static constexpr const char *kMarketplace = "ants-terminal";
    static constexpr const char *kOurs = "ants-intelligent-ui@ants-terminal";
    static constexpr const char *kUpstream = "cc-intelligent-ui@razorback16";

    ReplyPagesSwitch(Config *config, QObject *parent);
    void turnOn();
    void turnOff();
    bool isRunning() const { return m_running; }

signals:
    void finished(bool on, const QString &status);

private:
    using Next = std::function<void(int exitCode, const QByteArray &out,
                                    const QByteArray &err)>;
    void run(const QStringList &args, Next next);
    void finish(bool on, const QString &status);

    Config *m_config;
    bool m_running = false;
};
