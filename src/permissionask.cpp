#include "permissionask.h"

#include "secretredact.h"

#include <QDir>
#include <QJsonObject>
#include <QObject>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>

namespace {

// Desktops cut a long notice short. An Allow on one that hides the end of the
// command would approve what the user has not read.
constexpr qsizetype kMostCommand = 160;
constexpr qsizetype kMostFolder = 80;

// Whether the notice shows `text` as it is. Plain letters only: other scripts hold
// characters that are invisible, look like another, or turn the text around them.
// A desktop that reads markup shows several spaces as one.
bool showsAsIs(const QString &text) {
    return text == text.simplified()
        && std::all_of(text.begin(), text.end(), [](QChar c) { return c >= u' ' && c <= u'~'; });
}

// One line without its secrets. What is invisible goes first, or it could split a
// secret so that it is not known as one.
QString cleaned(QString text) {
    text = text.simplified();
    text.removeIf([](QChar c) { return c.category() == QChar::Other_Control || c.category() == QChar::Other_Format; });
    return SecretRedact::scrub(text).text;
}

QString cut(const QString &text, qsizetype most) {
    const QString all = cleaned(text);
    return all.size() <= most ? all : all.left(most - 1) + u'…';
}

// Keeps both ends: a path's file name is at its end.
QString cutMiddle(const QString &text, qsizetype most) {
    const QString all = cleaned(text);
    return all.size() <= most ? all : all.left(most / 2) + u'…' + all.right(most - most / 2 - 1);
}

QString shortFolder(const QString &path) {
    const QString home = QDir::homePath();
    return path == home || path.startsWith(home + u'/') ? u'~' + path.mid(home.size()) : path;
}

// All that Bash's input may hold for the command and its folder to say it all.
// A request to leave the sandbox, say, is not among them.
bool isPlainCommand(const QJsonObject &input) {
    static const QStringList kKnown{QStringLiteral("command"), QStringLiteral("description"),
                                    QStringLiteral("timeout"), QStringLiteral("run_in_background")};
    const QStringList keys = input.keys();
    return std::all_of(keys.begin(), keys.end(), [](const QString &key) { return kKnown.contains(key); });
}

}  // namespace

QString PermissionAsk::tokenIn(const QJsonObject &event) {
    static const QRegularExpression kToken(QStringLiteral("\\A[0-9a-f-]{36}\\z"));
    const QString token = event.value(QLatin1String("ants_permission")).toString();
    return kToken.match(token).hasMatch() ? token : QString();
}

std::optional<PermissionAsk> PermissionAsk::read(const QJsonObject &event) {
    static const QRegularExpression kTool(QStringLiteral("\\A[\\w.-]{1,100}\\z"));
    PermissionAsk ask;
    ask.token = tokenIn(event);
    ask.sessionId = event.value(QLatin1String("session_id")).toString();
    const QString tool = event.value(QLatin1String("tool_name")).toString();
    if (ask.token.isEmpty() || ask.sessionId.isEmpty() || !kTool.match(tool).hasMatch())
        return std::nullopt;

    const QJsonObject input = event.value(QLatin1String("tool_input")).toObject();
    const QString command = input.value(QLatin1String("command")).toString();
    const QString folder = shortFolder(event.value(QLatin1String("cwd")).toString());
    if (tool == QLatin1String("Bash") && !command.isEmpty()) {
        ask.mayAllow = isPlainCommand(input) && !folder.isEmpty()
            && command.size() <= kMostCommand && folder.size() <= kMostFolder
            && showsAsIs(command) && showsAsIs(folder)
            && cleaned(command) == command && cleaned(folder) == folder
            // The add-on hid a secret, and what runs is not what is shown.
            && !command.contains(QLatin1String("{{ants-secret:"));
        const bool isInBackground = input.value(QLatin1String("run_in_background")).toBool();
        ask.text = (isInBackground ? QObject::tr("Claude asks to run this in the background, in %1:")
                                   : QObject::tr("Claude asks to run this in %1:")).arg(cut(folder, kMostFolder))
            + u'\n' + cut(command, kMostCommand);
    } else {
        QString about;
        for (const char *key : {"file_path", "notebook_path", "url"})
            if (about.isEmpty()) about = input.value(QLatin1String(key)).toString();
        // An MCP tool is named mcp__<server>__<tool>.
        const QString server = tool.section(QStringLiteral("__"), 1, -2);
        const QString name = tool.section(QStringLiteral("__"), -1);
        ask.text = (server.isEmpty() ? QObject::tr("Claude asks to use %1").arg(name)
                                     : QObject::tr("Claude asks to use %1 of %2").arg(name, server))
            + (about.isEmpty() ? QString() : QStringLiteral(": ") + cutMiddle(shortFolder(about), kMostCommand));
    }
    if (!ask.mayAllow) ask.text += u'\n' + QObject::tr("To read all of it or allow it, open the tab.");
    return ask;
}
