#include "proctree.h"

#include "procstat.h"

#include <QDir>
#include <QFile>

namespace proctree {

QByteArray read(const QString &path, int limit) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto bytes = file.read(limit + 1);
    return bytes.size() <= limit ? bytes : QByteArray();
}

QMap<pid_t, Process> scan(const QString &procRoot) {
    QMap<pid_t, Process> all;
    const QDir proc(procRoot);
    for (const auto &name : proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Unsorted)) {
        const pid_t pid = name.toInt();
        if (pid <= 0) continue;
        const auto fields = procstat::fieldsAfterComm(
            QString::fromUtf8(read(proc.filePath(name + QStringLiteral("/stat")))));
        if (fields.size() < 13) continue;
        Process p;
        p.zombie = fields[0] == QLatin1String("Z");
        p.ppid = fields[1].toInt();
        p.session = fields[3].toInt();
        p.tty = fields[4].toInt();
        bool userOk, systemOk;
        const auto user = fields[11].toLongLong(&userOk);
        const auto system = fields[12].toLongLong(&systemOk);
        if (userOk && systemOk) p.cpuTicks = user + system;
        p.start = fields.value(19).toULongLong();
        all.insert(pid, p);
    }
    return all;
}

}  // namespace proctree
