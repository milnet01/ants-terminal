#include "shellhistory.h"

#include <QFile>
#include <QSet>

namespace shellhistory {

QByteArray readTail(const QString &path, qint64 maxBytes) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const qint64 size = file.size();
    if (size <= maxBytes) return file.readAll();
    // One byte before the cut is read too, so a cut that falls exactly on a
    // line start keeps that line.
    if (!file.seek(size - maxBytes - 1)) return {};
    const QByteArray window = file.read(maxBytes + 1);
    const qsizetype newline = window.indexOf('\n');
    return newline < 0 ? QByteArray() : window.mid(newline + 1);
}

QStringList parse(const QByteArray &content) {
    QStringList entries;
    const QStringList lines = QString::fromUtf8(content).split('\n', Qt::SkipEmptyParts);

    // ANTS-1841 — O(1) dedup via a seen-set. A linear membership scan over
    // the list cost O(n²) on a large history. ANTS-6815 — the lines are read
    // newest first, so a repeated command ranks by its most recent use.
    QSet<QString> seen;
    seen.reserve(lines.size());
    for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
        QString cmd = it->trimmed();
        // zsh extended history format: ": timestamp:0;command"
        if (cmd.startsWith(": ")) {
            int semi = cmd.indexOf(';');
            if (semi >= 0) cmd = cmd.mid(semi + 1);
            else continue;
        }
        // fish history format: "- cmd: command"
        if (cmd.startsWith("- cmd: ")) {
            cmd = cmd.mid(7);
        }
        if (!cmd.isEmpty() && !seen.contains(cmd)) {
            seen.insert(cmd);
            entries.append(cmd);
        }
    }
    return entries;
}

QStringList parseZsh(const QByteArray &content) {
    // zsh writes the newline inside a command as backslash, newline. A
    // suggestion is one line, so a command of several is left out whole.
    QByteArray commands;
    bool continued = false;
    for (const QByteArray &line : content.split('\n')) {
        const bool more = line.endsWith('\\');
        if (!continued && !more) commands += line + '\n';
        continued = more;
    }
    // zsh writes some bytes, those of accented letters among them, as 0x83 and
    // then the byte with bit 5 flipped.
    QByteArray plain;
    plain.reserve(commands.size());
    for (qsizetype i = 0; i < commands.size(); ++i) {
        const bool coded = static_cast<unsigned char>(commands.at(i)) == 0x83
                           && i + 1 < commands.size();
        plain += coded ? static_cast<char>(commands.at(++i) ^ 0x20) : commands.at(i);
    }
    return parse(plain);
}

QStringList parseFish(const QByteArray &content) {
    QByteArray commands;
    for (const QByteArray &line : content.split('\n'))
        if (line.trimmed().startsWith("- cmd: ")) commands += line + '\n';
    return parse(commands);
}

QStringList load(const QString &homeDir) {
    if (const QStringList zsh = parseZsh(readTail(homeDir + "/.zsh_history")); !zsh.isEmpty())
        return zsh;
    if (const QStringList bash = parse(readTail(homeDir + "/.bash_history")); !bash.isEmpty())
        return bash;
    return parseFish(readTail(homeDir + "/.local/share/fish/fish_history"));
}

}  // namespace shellhistory
