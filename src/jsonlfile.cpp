// ANTS-2119 — see jsonlfile.h.
#include "jsonlfile.h"

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include "configbackup.h"   // ConfigWriteLock — ANTS-1989
#include "secureio.h"       // setOwnerOnlyPerms, ensurePrivateDir

namespace JsonlFile {

QList<QByteArray> readLines(const QString &path, bool *readOk) {
    QList<QByteArray> out;
    QFile f(path);
    if (readOk) *readOk = true;
    if (!f.open(QIODevice::ReadOnly)) {
        if (readOk) *readOk = !f.exists();
        return out;
    }
    const QByteArray all = f.readAll();
    if (readOk && f.error() != QFileDevice::NoError) *readOk = false;
    for (const QByteArray &ln : all.split('\n'))
        if (!ln.trimmed().isEmpty()) out.append(ln);
    return out;
}

bool writeLinesAtomic(const QString &path, const QList<QByteArray> &lines) {
    const QFileInfo fi(path);
    // ANTS-1988 — private (0700) cache dir, no world-readable mkpath window.
    if (!ensurePrivateDir(fi.absolutePath())) return false;
    QSaveFile sf(path);
    if (!sf.open(QIODevice::WriteOnly)) return false;
    for (const QByteArray &ln : lines) {
        if (sf.write(ln) != ln.size() || sf.write("\n", 1) != 1) {
            sf.cancelWriting();
            return false;
        }
    }
    // Tighten perms on the temp file before the atomic rename so the final
    // file is never briefly group/world-readable (no create-then-chmod window).
    // ANTS-5151 — warns and writes. The callers are the model-switch, model
    // near-miss and undeclared-argument ledgers: their lines hold timestamps,
    // tiers, flags, a project name, and tool and argument NAMES (never values),
    // so a file left readable leaks no project content. A caller whose lines
    // carry project content needs the fail-closed half of secureio.h's policy.
    if (!setOwnerOnlyPerms(sf))
        warnNotOwnerOnly(path, "JSONL ledger");
    return sf.commit();
}

QList<QByteArray> dropOldestToCap(QList<QByteArray> lines, qint64 capBytes) {
    // ANTS-2119 — track the running byte total and drop the oldest lines in a
    // single erase, so a heavy eviction is O(N) rather than O(N²).
    qint64 total = 0;
    for (const QByteArray &l : lines) total += l.size() + 1;   // + '\n'
    int drop = 0;
    while (total > capBytes && lines.size() - drop > 1) {
        total -= lines.at(drop).size() + 1;
        ++drop;
    }
    if (drop > 0) lines.erase(lines.begin(), lines.begin() + drop);
    return lines;
}

bool appendLine(const QString &path, const QByteArray &line, const Evict &evict) {
    ConfigWriteLock lock(path, ConfigWriteLock::kGuiTimeoutMs);
    bool readOk = true;
    QList<QByteArray> lines = readLines(path, &readOk);
    if (!readOk) return false;
    lines.append(line);
    return writeLinesAtomic(path, evict(std::move(lines)));
}

}  // namespace JsonlFile
