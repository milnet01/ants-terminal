#include "mainwindow.h"
#include "antsversion.h"
#include "appimagedesktop.h"
#include "appimageenv.h"
#include "claudesessionrequest.h"  // ANTS-7912 — --claude-session
#include "claudeupdatewrapper.h"
#include "remotecontrol.h"
#include "terminalaccessible.h"  // ANTS-1078 — screen-reader factory
#include "dialogshowtracer.h"
#include "diewithparent.h"   // ANTS-7890 — an --e2e instance stops with its launcher
#include "roadmapexport.h"
#include "roadmapstore.h"
#include "terminalgrid.h"  // ANTS-3792 — ensureUtf8CType

#include <QApplication>
#include <QCoreApplication>
#include <QJsonObject>
#include <QJsonDocument>
#include "debuglog.h"
#include <QCommandLineParser>
#include <QSocketNotifier>
#include <QTimer>
#include <QFont>
#include <QSurfaceFormat>
#include <QStringList>
#include <QStandardPaths>
#include <QIcon>
#include <QFile>
#include <QDir>
#include <QRegularExpression>
#include <QTextStream>
#include <QProxyStyle>
#include <QStyle>
#include <QStyleFactory>

#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#include <cstdio>

namespace {
// QProxyStyle that reports every style-hint animation duration as 0
// and every `SH_Widget_Animate` as false. Installed globally on the
// QApplication to neutralise Fusion's 60 Hz style-driven
// QPropertyAnimation(target=QWidget, prop=geometry) cycle, which
// cascades a full LayoutRequest → UpdateRequest → paint pass every
// frame and surfaces as the dropdown-menu flicker the user reported
// 2026-04-20.  `setEffectEnabled(UI_AnimateMenu, false)` only covers
// menu show/hide; the per-style `SH_Widget_Animation_Duration` hint
// is what drives the persistent QWidgetAnimator loop.
class NoAnimStyle : public QProxyStyle {
public:
    explicit NoAnimStyle(QStyle *base) : QProxyStyle(base) {}
    int styleHint(StyleHint hint, const QStyleOption *option = nullptr,
                  const QWidget *widget = nullptr,
                  QStyleHintReturn *returnData = nullptr) const override {
        switch (hint) {
        case SH_Widget_Animation_Duration:
        case SH_Widget_Animate:
            return 0;
        default:
            return QProxyStyle::styleHint(hint, option, widget, returnData);
        }
    }
};

}  // namespace

namespace {

// `ants-terminal --new-plugin <name>` — scaffold a plugin skeleton.
// Returns the process exit code (0 on success). Prints status to stdout/stderr.
int scaffoldPlugin(const QString &name) {
    static const QRegularExpression validName(R"(^[a-zA-Z][\w-]{0,63}$)");
    if (!validName.match(name).hasMatch()) {
        std::fprintf(stderr, "Invalid plugin name: %s\n"
                     "Use [A-Za-z][A-Za-z0-9_-]{0,63} (letters/digits/underscore/hyphen).\n",
                     qUtf8Printable(name));
        return 2;
    }

    QString base = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation)
                   + "/ants-terminal/plugins";
    QString dir = base + "/" + name;
    if (QFile::exists(dir)) {
        std::fprintf(stderr, "Plugin already exists: %s\n", qUtf8Printable(dir));
        return 3;
    }
    if (!QDir().mkpath(dir)) {
        std::fprintf(stderr, "Failed to create plugin dir: %s\n", qUtf8Printable(dir));
        return 4;
    }

    auto writeFile = [&](const QString &relPath, const QString &content) -> bool {
        QFile f(dir + "/" + relPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
        QTextStream out(&f);
        out << content;
        out.flush();   // ANTS-6620 — a short write must not read as success
        return out.status() == QTextStream::Ok && f.flush();
    };

    QString initLua = QString(
        "-- %1/init.lua\n"
        "-- Plugin entry point. Runs once per terminal launch in a sandboxed Lua VM.\n"
        "-- See https://github.com/milnet01/ants-terminal/blob/main/PLUGINS.md for the full API.\n"
        "\n"
        "ants.log('loaded %1 (ants ' .. (ants._version or '?') .. ')')\n"
        "\n"
        "-- Example: greet on each new prompt\n"
        "ants.on('prompt', function(_)\n"
        "    -- ants.set_status('hello from %1')\n"
        "end)\n"
    ).arg(name);

    QString manifest = QString(
        "{\n"
        "  \"name\": \"%1\",\n"
        "  \"version\": \"0.1.0\",\n"
        "  \"description\": \"Describe your plugin in one line.\",\n"
        "  \"author\": \"Your Name <you@example.com>\",\n"
        "  \"permissions\": []\n"
        "}\n"
    ).arg(name);

    QString readme = QString(
        "# %1\n"
        "\n"
        "Ants Terminal plugin. Edit `init.lua` and reload the terminal\n"
        "(or set `ANTS_PLUGIN_DEV=1` for hot-reload).\n"
        "\n"
        "## API\n"
        "\n"
        "See [PLUGINS.md](https://github.com/milnet01/ants-terminal/blob/main/PLUGINS.md)\n"
        "for the full `ants.*` surface.\n"
    ).arg(name);

    if (!writeFile("init.lua", initLua) ||
        !writeFile("manifest.json", manifest) ||
        !writeFile("README.md", readme)) {
        std::fprintf(stderr, "Failed to write plugin files in %s\n", qUtf8Printable(dir));
        // ANTS-6983 — the folder is new (checked above), so remove it: a
        // half-written one would block the next attempt as "already exists".
        QDir(dir).removeRecursively();
        return 5;
    }

    std::printf("Created plugin scaffold:\n  %s\n\n"
                "Next steps:\n"
                "  1. Edit %s/init.lua\n"
                "  2. Enable the plugin in Settings → Plugins (or set `enabled_plugins`)\n"
                "  3. Set ANTS_PLUGIN_DEV=1 during development for verbose logging\n",
                qUtf8Printable(dir), qUtf8Printable(dir));
    return 0;
}

// The remote-control client (rc_protocol, Kitty-style): --remote or
// --remote-json connects to the running instance's Unix socket, sends one
// command, prints the JSON reply and exits, with no GUI. Each --remote-*
// option is read by the commands it names and ignored by the rest, so --help
// stays short rather than growing an option per command.
struct RemoteCli {
    QCommandLineOption cmdOpt{"remote",
        "Send a remote-control command to the running Ants Terminal and "
        "exit. Commands include `ls`, `tab-list`, `new-tab`, `send-text` "
        "and `get-text`; an unknown one is answered with an error. "
        "Socket path: $ANTS_REMOTE_SOCKET "
        "or $XDG_RUNTIME_DIR/ants-terminal.sock.",
        "cmd"};
    QCommandLineOption socketOpt{"remote-socket",
        "Override the remote-control socket path "
        "(else $ANTS_REMOTE_SOCKET or the XDG default).",
        "path"};
    QCommandLineOption tabOpt{"remote-tab",
        "Target tab index (0-based). Used by tab-scoped commands "
        "(`send-text`, `select-window`, `get-text`, ...); omit to target "
        "the active tab.",
        "index"};
    QCommandLineOption textOpt{"remote-text",
        "Text payload for commands like `send-text`. When omitted, "
        "`send-text` reads stdin until EOF instead — lets shell pipes "
        "feed commands into the terminal.",
        "string"};
    QCommandLineOption cwdOpt{"remote-cwd",
        "Working directory for `new-tab` / `launch`. When omitted, "
        "inherits from the currently focused terminal.",
        "path"};
    QCommandLineOption commandOpt{"remote-command",
        "Command string for `new-tab` / `launch` to run in the new "
        "shell after it starts. Caller is responsible for any "
        "trailing newline — matches `send-text` semantics.",
        "string"};
    QCommandLineOption titleOpt{"remote-title",
        "Title for `set-title`. Empty string clears the pin and lets "
        "the auto-title path take over again.",
        "string"};
    QCommandLineOption linesOpt{"remote-lines",
        "Number of trailing lines for `get-text` (scrollback + screen). "
        "Default 100, capped at 10 000 server-side.",
        "n"};
    // ANTS-2049 — a raw `{cmd, ...args}` object for the e2e harness, so a
    // verb with a new argument shape (inject-key/click, resize-window,
    // grab-image) needs no --remote-* option of its own. No --remote needed.
    QCommandLineOption jsonOpt{"remote-json",
        "Send a raw JSON verb object to the RemoteControl socket and print "
        "the JSON reply. The object must carry a string \"cmd\" field; the "
        "rest become the verb's args. Honours --remote-socket / "
        "ANTS_REMOTE_SOCKET. Exit 0 on ok, 2 on a verb refusal, 1 on a "
        "transport error.",
        "json"};

    void addTo(QCommandLineParser &parser) const {
        parser.addOptions({cmdOpt, socketOpt, tabOpt, textOpt, cwdOpt,
                           commandOpt, titleOpt, linesOpt, jsonOpt});
    }

    bool requested(const QCommandLineParser &p) const {
        return p.isSet(jsonOpt) || p.isSet(cmdOpt);
    }

    // --remote-json wins over --remote. Both end in runClient, which gives
    // the exit codes and the SO_PEERCRED server check (INV-9).
    int run(const QCommandLineParser &p) const {
        const QString socketPath = p.isSet(socketOpt)
            ? p.value(socketOpt)
            : RemoteControl::defaultSocketPath();
        return p.isSet(jsonOpt) ? runJson(p.value(jsonOpt), socketPath)
                                : runRemote(p, socketPath);
    }

private:
    static int runJson(const QString &value, const QString &socketPath) {
        const QJsonDocument doc = QJsonDocument::fromJson(value.toUtf8());
        if (!doc.isObject()) {
            std::fprintf(stderr,
                "ants-terminal --remote-json: value is not a JSON object\n");
            return 1;
        }
        QJsonObject obj = doc.object();
        const QString cmd = obj.value(QStringLiteral("cmd")).toString();
        if (cmd.isEmpty()) {
            std::fprintf(stderr,
                "ants-terminal --remote-json: missing string \"cmd\" field\n");
            return 1;
        }
        // runClient puts cmd back into the envelope (remotecontrol.cpp).
        obj.remove(QStringLiteral("cmd"));
        return RemoteControl::runClient(cmd, obj, socketPath);
    }

    // The --remote command, its args taken from the --remote-* options it
    // reads. Exit 1, after printing why, on a bad value.
    int runRemote(const QCommandLineParser &p, const QString &socketPath) const {
        const QString cmd = p.value(cmdOpt);
        QJsonObject args;
        if (p.isSet(tabOpt)) {
            bool ok = false;
            const int idx = p.value(tabOpt).toInt(&ok);
            if (!ok || idx < 0) {
                std::fprintf(stderr,
                    "ants-terminal --remote: invalid --remote-tab value: %s\n",
                    qUtf8Printable(p.value(tabOpt)));
                return 1;
            }
            args["tab"] = idx;
        }
        if (cmd == QLatin1String("send-text")) {
            QString text;
            if (p.isSet(textOpt)) text = p.value(textOpt);
            else if (!readStdin(&text)) return 1;
            args["text"] = text;
        } else if (cmd == QLatin1String("new-tab")
                || cmd == QLatin1String("launch")) {
            // launch is new-tab that requires a command and appends `\n`;
            // the server's cmdLaunch enforces that, the client forwards.
            if (p.isSet(cwdOpt)) args["cwd"] = p.value(cwdOpt);
            if (p.isSet(commandOpt)) args["command"] = p.value(commandOpt);
        } else if (cmd == QLatin1String("set-title")) {
            // isSet, not !value().isEmpty(): an empty title clears the pin.
            if (p.isSet(titleOpt)) args["title"] = p.value(titleOpt);
        } else if (cmd == QLatin1String("get-text") && p.isSet(linesOpt)) {
            bool ok = false;
            const int n = p.value(linesOpt).toInt(&ok);
            if (!ok || n < 0) {
                std::fprintf(stderr,
                    "ants-terminal --remote get-text: invalid "
                    "--remote-lines value: %s\n",
                    qUtf8Printable(p.value(linesOpt)));
                return 1;
            }
            args["lines"] = n;
        }
        return RemoteControl::runClient(cmd, args, socketPath);
    }

    // send-text with no --remote-text reads stdin to EOF, so
    //   echo -ne 'ls\n' | ants-terminal --remote send-text
    // needs no shell quoting. ANTS-1169: capped at 1 MiB, so a runaway
    // producer cannot exhaust the client's memory before the server's own
    // size cap would refuse it.
    static bool readStdin(QString *out) {
        QFile in;
        if (!in.open(stdin, QIODevice::ReadOnly)) {
            std::fprintf(stderr,
                "ants-terminal --remote send-text: cannot read stdin\n");
            return false;
        }
        constexpr qint64 kMaxStdinBytes = qint64{1} * 1024 * 1024;
        QByteArray buf;
        while (!in.atEnd()) {
            buf += in.read(qint64{64} * 1024);
            if (buf.size() > kMaxStdinBytes) {
                std::fprintf(stderr,
                    "ants-terminal --remote send-text: stdin "
                    "exceeds %lld bytes; aborting\n",
                    static_cast<long long>(kMaxStdinBytes));
                return false;
            }
        }
        *out = QString::fromUtf8(buf);
        return true;
    }
};

}  // namespace

int main(int argc, char *argv[]) {
    // ANTS-5574 — the loader has already read AppRun's OpenSSL 3 shim from
    // LD_LIBRARY_PATH; drop it so the shells in our tabs never inherit it.
    AppImageEnv::dropOpenSsl3Shim();

    // Ignore SIGPIPE — writing to a closed PTY delivers SIGPIPE which would
    // terminate the process.  Qt handles write errors via return codes.
    std::signal(SIGPIPE, SIG_IGN);

    // ANTS-3794 § 2.1 — --export-roadmaps runs before QApplication exists, so
    // a systemd user service with no display can run it. QApplication would
    // connect to a window system; the export needs none. ANTS-6620 — honoured
    // as the first argument only, so another option's value never runs it.
    if (argc > 1 && qstrcmp(argv[1], "--export-roadmaps") == 0) {
        const int i = 1;
        QCoreApplication core(argc, argv);
        if (i + 1 >= argc) {
            std::fputs("usage: ants-terminal --export-roadmaps <dir>\n", stderr);
            return 2;
        }
        QTextStream out(stdout);
        return RoadmapExport::runExportCommand(RoadmapStore::defaultPath(),
                                               QString::fromLocal8Bit(argv[i + 1]), out);
    }
    // ANTS-5244 — --import-roadmap, its restore, needs no display either.
    if (argc > 1 && qstrcmp(argv[1], "--import-roadmap") == 0) {
        const int i = 1;
        QCoreApplication core(argc, argv);
        if (i + 2 >= argc) {
            std::fputs("usage: ants-terminal --import-roadmap <export.jsonl> <project-root>\n",
                       stderr);
            return 2;
        }
        QTextStream out(stdout);
        return RoadmapExport::runImportCommand(RoadmapStore::defaultPath(),
                                               QString::fromLocal8Bit(argv[i + 1]),
                                               QString::fromLocal8Bit(argv[i + 2]), out);
    }

    // Set default surface format with alpha for per-pixel transparency.
    // Do NOT set Core Profile here — it breaks QPainter's GL paint engine
    // font scaling on displays where physical DPI differs from logical DPI.
    QSurfaceFormat fmt;
    fmt.setAlphaBufferSize(8);
    fmt.setDepthBufferSize(24);
    // Opt into GL_ARB_robustness: driver delivers GL_*_RESET_* errors instead
    // of silently killing the process when the GPU context is lost (VT switch,
    // driver update, GPU hang, suspend/resume). Without this, a context-loss
    // event terminates Ants with no recovery path.
    fmt.setOption(QSurfaceFormat::ResetNotification);
    QSurfaceFormat::setDefaultFormat(fmt);

    // Escape hatch for broken GPU drivers: `ANTS_SOFTWARE_GL=1` forces Mesa's
    // llvmpipe software rasterizer. Must be set before QApplication is
    // constructed, otherwise the attribute is ignored.
    if (qEnvironmentVariableIntValue("ANTS_SOFTWARE_GL") > 0) {
        QApplication::setAttribute(Qt::AA_UseSoftwareOpenGL);
    }

    QApplication app(argc, argv);
    // ANTS-3792 — QApplication just re-read the locale from the environment;
    // under LC_ALL=C that leaves wcwidth() unable to size CJK or combining
    // marks. Must run after the line above. setlocale() is not thread-safe,
    // so keep it here, ahead of anything that starts a thread.
    if (!TerminalGrid::ensureUtf8CType())
        std::fprintf(stderr, "ants-terminal: no UTF-8 locale available; "
                             "wide and combining characters may misalign\n");
    app.setApplicationName("Ants Terminal");
    app.setApplicationVersion(ANTS_VERSION);
    // ANTS-1078 — register the screen-reader adapter for every TerminalWidget.
    installTerminalAccessibilityFactory();
    // ANTS-7844 — before the first tab starts, so every tab reaches it.
    ClaudeUpdateWrapper::installForTabs();
    // Wrap Fusion in NoAnimStyle so SH_Widget_Animation_Duration reports 0.
    // QProxyStyle takes ownership of the inner QStyle. See note on the
    // NoAnimStyle class for rationale. The application owns the style; the
    // analyzer cannot see that and reports a leak further down.
    // NOLINTBEGIN(clang-analyzer-cplusplus.NewDeleteLeaks)
    app.setStyle(new NoAnimStyle(QStyleFactory::create("Fusion")));

    // Disable Qt's built-in UI animations. These animate menu show/
    // hide, combobox dropdown, tooltip fade, and toolbox expand as
    // QPropertyAnimation(target=QWidget, prop=geometry) at ~60 Hz,
    // and each animation frame drives a LayoutRequest cascade that
    // repaints every widget in the main window. On Ants that
    // surfaces as visible dropdown flicker any time a menu is open
    // (root cause of the 2026-04-20 user report). We have zero use
    // cases for animated menus — the terminal is a precision tool,
    // not a presentation app.
    QApplication::setEffectEnabled(Qt::UI_AnimateMenu, false);
    // NOLINTEND(clang-analyzer-cplusplus.NewDeleteLeaks)
    QApplication::setEffectEnabled(Qt::UI_FadeMenu, false);
    QApplication::setEffectEnabled(Qt::UI_AnimateCombo, false);
    QApplication::setEffectEnabled(Qt::UI_AnimateTooltip, false);
    QApplication::setEffectEnabled(Qt::UI_FadeTooltip, false);
    QApplication::setEffectEnabled(Qt::UI_AnimateToolBox, false);

    // Debug-mode bootstrap — see src/debuglog.h. When ANTS_DEBUG is
    // set, we start logging immediately to ~/.local/share/ants-terminal/
    // debug.log and also mirror to stderr so `2>` redirects still
    // capture. Runtime toggles via Tools → Debug Mode only write to
    // the file.
    //   ANTS_DEBUG=all
    //   ANTS_DEBUG=paint,events,vt
    //   ANTS_DEBUG=1          # legacy: == paint
    const QByteArray debugSpec = qgetenv("ANTS_DEBUG");
    if (!debugSpec.isEmpty()) {
        const quint32 mask = DebugLog::parseCategories(
            QString::fromLocal8Bit(debugSpec));
        DebugLog::setActive(mask);
        // ANTS-1170: when ANTS_DEBUG is honored, print a one-line
        // stderr banner so a forgotten env var (CI image, .envrc,
        // sourced helper) is visible at startup rather than
        // silently capturing PTY input into the log file.
        if (mask != 0) {
            fprintf(stderr,
                    "Ants: debug log active (ANTS_DEBUG=%s) -> %s\n",
                    debugSpec.constData(),
                    qPrintable(DebugLog::logFilePath()));
        }
    }

    // Dialog spawn tracer — install at startup only when the env var
    // says so. The runtime menu toggle (Tools → Debug Mode → Trace
    // dialog show events) calls the same setActive() entry point, so
    // the user can also flip it after launch without a restart. See
    // src/dialogshowtracer.h for context (ANTS-1054 diagnostic).
    if (qEnvironmentVariableIntValue("ANTS_TRACE_DIALOGS") > 0)
        DialogShowTracer::setActive(true);

    // CLI parsing — handles --help / --version / --new-plugin before GUI init.
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Ants Terminal — a modern, themeable terminal emulator.\n\n"
        "Ants Terminal is an independent project. It is not made by, "
        "affiliated with or endorsed by Anthropic, the maker of Claude Code.");
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption quakeOpt({"quake", "dropdown"}, "Run in Quake / drop-down mode.");
    parser.addOption(quakeOpt);
    QCommandLineOption newPluginOpt("new-plugin",
        "Create a new plugin skeleton in the user's plugin dir and exit.",
        "name");
    parser.addOption(newPluginOpt);
    // ANTS-2049 — E2E test mode. Forces the remote-control socket open past
    // the default-false config gate and enables the socket-only inject verbs
    // (inject-key / inject-click / resize-window / grab-image). Intended for a
    // throwaway test instance driven by tools/e2e/; never for normal use.
    QCommandLineOption e2eOpt("e2e",
        "Enable end-to-end test mode (forces remote-control on + enables "
        "synthetic input-injection verbs). For the tools/e2e/ harness.");
    parser.addOption(e2eOpt);
    const RemoteCli remoteCli;
    remoteCli.addTo(parser);
    // ANTS-7912 — the client Ants' copy of Intelligent UI runs from a code
    // block's Resume in new session button.
    QCommandLineOption claudeSessionOpt("claude-session",
        "Open a new tab in --remote-cwd (else this folder) and start Claude "
        "with the file's text as its first message. Needs \"Draw Claude's "
        "answers as pages\" on in Settings. Exit 0 opened, 2 refused, "
        "3 nothing listening, 1 another failure.",
        "file");
    parser.addOption(claudeSessionOpt);
    parser.process(app);

    if (parser.isSet(newPluginOpt)) {
        return scaffoldPlugin(parser.value(newPluginOpt));
    }
    if (parser.isSet(claudeSessionOpt))
        return ClaudeSessionRequests::runClient(parser.value(claudeSessionOpt),
                                                parser.value(remoteCli.cwdOpt),
                                                ClaudeSessionRequests::socketPath());
    if (remoteCli.requested(parser)) return remoteCli.run(parser);
    bool quakeMode = parser.isSet(quakeOpt);
    const bool e2eMode = parser.isSet(e2eOpt);
    // ANTS-7890 — a killed harness run skips its EXIT trap, so a throwaway
    // --e2e instance must not outlive the process that launched it.
    if (e2eMode && !ants::dieWithParent())
        return 0;

    // Application icon (taskbar, window manager, dialogs)
    QIcon appIcon = QIcon::fromTheme("ants-terminal");
    if (appIcon.isNull()) {
        // Fallback: load from assets/ next to the executable
        QString base = QApplication::applicationDirPath() + "/../assets/ants-terminal";
        for (int sz : {16, 32, 48, 64, 128, 256})
            appIcon.addFile(QString("%1-%2.png").arg(base).arg(sz), QSize(sz, sz));
    }
    app.setWindowIcon(appIcon);
    // On Wayland the panel finds a window's icon through its menu entry,
    // which a downloaded AppImage lacks; this writes one pointing at it.
    AppImageDesktop::integrateFromEnvironment();

    QFont font("Monospace", 11);
    font.setStyleHint(QFont::Monospace);
    font.setFixedPitch(true);
    app.setFont(font);

    MainWindow window(quakeMode, e2eMode);
    window.show();

    // ANTS-5655 — a reboot or logout ends the process with SIGTERM, which
    // skips closeEvent and its save; so does Ctrl+C in the terminal that
    // launched it (SIGINT, ANTS-7308). Either signal reaches the event loop
    // through a self-pipe, as in ants-mcpd. The first window saves last:
    // tab_order.txt leads with the saving window's tabs, and restore
    // reopens them in that order.
    static int sigPipe[2] = {-1, -1};
    if (::pipe2(sigPipe, O_CLOEXEC | O_NONBLOCK) == 0) {
        struct sigaction sa {};
        sa.sa_handler = [](int) {
            const char c = 1;
            [[maybe_unused]] const ssize_t n = ::write(sigPipe[1], &c, 1);
        };
        sigemptyset(&sa.sa_mask);
        ::sigaction(SIGTERM, &sa, nullptr);
        ::sigaction(SIGINT, &sa, nullptr);
        auto *sigNotifier = new QSocketNotifier(sigPipe[0], QSocketNotifier::Read, &app);
        QObject::connect(sigNotifier, &QSocketNotifier::activated, &app, [&window] {
            for (QWidget *top : QApplication::topLevelWidgets()) {
                auto *other = qobject_cast<MainWindow *>(top);
                if (other && other != &window) other->saveSessionsForShutdown();
            }
            window.saveSessionsForShutdown();
            QCoreApplication::quit();
        });
    }

    // Debug-only graceful auto-quit. Env-gated, no production effect.
    // Kept in tree for future LSan / shutdown-ordering investigations
    // — without it, signals bypass QApplication's atexit teardown and
    // LSan can't flush its report. See
    // docs/journal/2026-05-14-mainwindow-ctor-16byte-leak.md.
    if (const int ms = qEnvironmentVariableIntValue("ANTS_DEBUG_QUIT_AFTER_INIT_MS"); ms > 0) {
        QTimer::singleShot(ms, qApp, &QCoreApplication::quit);
    }

    return app.exec();
}
