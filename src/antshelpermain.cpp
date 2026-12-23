// ants-helper command-line entry point (ANTS-1116 v1).
//
// Usage:
//   ants-helper drift-check [request-json | -] [--repo-root <path>]
//   ants-helper list
//   ants-helper --help | -h
//
// Reads optional JSON request from argv (the first argument after the
// subcommand that is not `--repo-root <path>`; a stray flag counts) or
// from stdin if argv is `-` / absent.
// Writes one JSON object per invocation to stdout. Exit codes per
// `docs/specs/ANTS-1116-stateless-local-subagent-cli-re.md` § INV-8: 0=success, 1=handler error,
// 2=usage error, 3=drift detected.

#include "antshelper.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringConverter>
#include <QStringList>
#include <QTextStream>

#include <unistd.h>

namespace {

void writeStderr(const QString &msg) {
    // INV-7: lock UTF-8 at the output boundary. Qt6 QTextStream already
    // defaults to UTF-8 (Qt5 used the locale codec), but stating it makes
    // the pipe contract explicit and regression-proof. ANTS-2013.
    QTextStream ts(stderr);
    ts.setEncoding(QStringConverter::Utf8);
    ts << msg << '\n';
}

void writeStdout(const QString &msg) {
    QTextStream ts(stdout);
    ts.setEncoding(QStringConverter::Utf8);   // INV-7 (ANTS-2013)
    ts << msg << '\n';
}

QJsonObject parseRequest(const QString &raw, QString *errMsg) {
    if (raw.trimmed().isEmpty()) return {};
    QJsonParseError err;
    const QJsonDocument doc =
        QJsonDocument::fromJson(raw.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError) {
        if (errMsg) *errMsg = err.errorString();
        return {};
    }
    // ANTS-1123 indie-review F6: a non-object payload (`[]`, `42`,
    // `"foo"`) used to silently degrade to an empty `{}`. That hid
    // shape errors from upstream callers — callers must learn that
    // the contract is "object or nothing." Surface as a usage error.
    if (!doc.isObject()) {
        if (errMsg) *errMsg = QStringLiteral(
            "request body must be a JSON object");
        return {};
    }
    return doc.object();
}

QString readStdin(bool *opened, bool *tooLarge) {
    *tooLarge = false;
    // If stdin is a TTY (interactive run, no pipe), reading would block
    // until the user hits Ctrl-D. The helper's INV-10 contract treats
    // "no piped input" the same as "empty {} input", so short-circuit.
    if (::isatty(fileno(stdin))) {
        *opened = false;
        return {};
    }
    QFile f;
    *opened = f.open(stdin, QIODevice::ReadOnly);
    if (!*opened) return {};
    return QString::fromUtf8(AntsHelper::readRequest(f, tooLarge));
}

// A usage error: the failure envelope on stdout, the message alone on
// stderr for a human, exit code 2.
int usageFail(const QString &msg, const QString &code) {
    writeStdout(AntsHelper::jsonToCompactString(AntsHelper::errorObj(msg, code)));
    writeStderr(msg);
    return 2;
}

void printHelp() {
    writeStdout(QStringLiteral(
        "ants-helper — local-subagent CLI for Claude Code "
        "(ANTS-1116 v1).\n\n"
        "Usage:\n"
        "  ants-helper drift-check [request-json | -] [--repo-root <path>]\n"
        "  ants-helper list\n"
        "  ants-helper --help | -h\n\n"
        "Subcommands:\n"
        "  drift-check   Run packaging/check-version-drift.sh, return "
        "structured\n"
        "                JSON. Exit 0 = clean, 3 = drift detected, "
        "1 = handler error.\n"
        "  list          Print the v1 subcommand list as JSON.\n"
        "\n"
        "Response shape:\n"
        "  { \"ok\": true,  \"data\": { ... } }   on success\n"
        "  { \"ok\": false, \"error\": \"...\", \"code\": \"...\" }   "
        "on handler error\n"
        "\n"
        "Request input is optional JSON; pass it on argv after the "
        "subcommand,\nor pipe it on stdin (or pass `-` as the argv "
        "to force stdin).\n"));
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments();

    // ANTS-6620 — no subcommand is a usage error, so it gets the JSON
    // envelope every other usage error gets.
    if (args.size() < 2)
        return usageFail(QStringLiteral("missing subcommand; see ants-helper --help"),
                         QStringLiteral("usage_error"));
    if (args[1] == QStringLiteral("-h") || args[1] == QStringLiteral("--help")) {
        printHelp();
        return 0;
    }

    const QString cmd = args[1];

    QString repoRoot = QDir::currentPath();
    QString jsonArg;
    for (int i = 2; i < args.size(); ++i) {
        if (args[i] == QStringLiteral("--repo-root")) {
            if (i + 1 >= args.size())
                return usageFail(QStringLiteral("--repo-root needs a path"),
                                 QStringLiteral("usage_error"));
            repoRoot = args[++i];
        } else if (jsonArg.isEmpty()) {
            jsonArg = args[i];
        }
    }
    // ANTS-5109: only a subcommand that takes a request reads stdin, so
    // `list` cannot wait on a caller's open, never-closed stdin.
    const bool explicitStdin = jsonArg == QStringLiteral("-");
    const bool wantsStdin = explicitStdin || jsonArg.isEmpty();
    if (wantsStdin && !AntsHelper::subcommandTakesRequest(cmd)) {
        jsonArg.clear();
    } else if (wantsStdin) {
        bool stdinOpened = true;
        bool tooLarge = false;
        jsonArg = readStdin(&stdinOpened, &tooLarge);
        if (tooLarge) {
            return usageFail(QStringLiteral("request exceeds %1 bytes")
                                 .arg(AntsHelper::kMaxRequestBytes),
                             QStringLiteral("request_too_large"));
        }
        // ANTS-1123 indie-review F7: a stdin open failure used to
        // silently produce empty input, masquerading as "no request
        // body." Surface it on the explicit `-` path (where the
        // user opted into stdin) so a missing-stdin scenario doesn't
        // get confused with a default empty request.
        // ANTS-6620 — `-` in any position, not only argv[2].
        if (!stdinOpened && explicitStdin) {
            return usageFail(QStringLiteral("stdin not readable"),
                             QStringLiteral("stdin_unreadable"));
        }
    }

    QString parseErr;
    const QJsonObject request = parseRequest(jsonArg, &parseErr);
    if (!parseErr.isEmpty()) {
        // Stay in the unified envelope shape on the stdout side so
        // Claude consumers parsing JSON don't have to special-case
        // usage errors. Stderr line stays for human users.
        // ANTS-1123 indie-review F1.
        return usageFail(QStringLiteral("invalid JSON: %1").arg(parseErr),
                         QStringLiteral("usage_error"));
    }

    int exitCode = 0;
    QJsonObject response;
    if (cmd == QStringLiteral("drift-check")) {
        response = AntsHelper::driftCheck(request, repoRoot, &exitCode);
    } else if (cmd == QStringLiteral("list")) {
        response = AntsHelper::listSubcommands();
        exitCode = 0;
    } else {
        // Same unified-envelope discipline on the unknown-subcommand
        // path. ANTS-1123 indie-review F1.
        return usageFail(QStringLiteral("unknown subcommand: %1").arg(cmd),
                         QStringLiteral("usage_error"));
    }

    writeStdout(AntsHelper::jsonToCompactString(response));
    return exitCode;
}
