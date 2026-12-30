#include "commandblockfile.h"

#include "cachesweep.h"
#include "secureio.h"

#include <QDateTime>
#include <QFile>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUuid>

namespace CommandBlockFile {

namespace {

QString folder() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
         + QStringLiteral("/ants-terminal/command-output");
}

// The rest of a command can hold a password, and so can what stands before the
// program, as in TOKEN=abc/def. Never `sudo`: the line is pasted, and a paste
// with that word in it is held back until the user confirms it.
QString programOf(const QString &command) {
    static const QRegularExpression kFirstWord(QStringLiteral(
        "\\A\\s*(?:sudo\\s+)?(?:[\\w.~+-]*/)*(?!sudo\\b)(\\w[\\w.+-]{0,31})(?=\\s|\\z)"));
    const QString name = kFirstWord.match(command).captured(1);
    return name.isEmpty() ? QStringLiteral("command") : name;
}

}  // namespace

QString save(const CommandBlock &block) {
    if (!ensurePrivateDir(folder())) return {};
    const QString path = folder() + QLatin1Char('/') + programOf(block.command)
        + QDateTime::currentDateTime().toString(QStringLiteral("_yyyyMMdd_HHmmss_"))
        + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8) + QStringLiteral(".txt");
    QByteArray text = block.output.toUtf8();
    if (!block.command.isEmpty()) text.prepend("$ " + block.command.toUtf8() + '\n');
    if (block.exitCode) text += "[exit " + QByteArray::number(*block.exitCode) + "]\n";
    QFile file;
    if (!openOwnerOnlyForWrite(file, path)) return {};
    const bool written = file.write(text) == text.size() && file.flush();
    file.close();
    if (written) return path;
    QFile::remove(path);
    return {};
}

QString mention(const CommandBlock &block, const QString &path) {
    const qsizetype lines = block.output.count(QLatin1Char('\n'));
    const QString exit = block.exitCode ? QStringLiteral("exit %1, ").arg(*block.exitCode) : QString();
    return QStringLiteral("[Output of %1 (%2%3): %4] ")
        .arg(programOf(block.command), exit,
             lines == 1 ? QStringLiteral("1 line") : QStringLiteral("%1 lines").arg(lines), path);
}

void tidy() {
    constexpr qint64 kKeptSecs = 7 * 24 * 60 * 60;
    CacheSweep::removeOlderThan(folder(), kKeptSecs, {QStringLiteral("*.txt")});
}

}  // namespace CommandBlockFile
