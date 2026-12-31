#include "specscan.h"

#include <QDir>

#include <utility>

namespace SpecScan {

// Stops one byte past the limit, so a file that grows, or a link to a device, is
// never held whole (ANTS-6498).
bool readSpecFile(QFile &file, QString &body) {
    const QByteArray bytes = file.read(kMaxSpecFileBytes + 1);
    if (bytes.size() > kMaxSpecFileBytes) return false;
    body = QString::fromUtf8(bytes);
    return true;
}

QString decisionsDir() { return QStringLiteral("docs/decisions"); }

QString id(const QString &fileName) {
    return fileName.endsWith(".md") ? fileName.chopped(3) : fileName;
}

namespace {

QFileInfoList files(const QString &absDir, const QString &glob, bool skipDecisionsIndex) {
    auto list = QDir(absDir).entryInfoList({glob}, QDir::Files | QDir::Readable, QDir::Name);
    if (skipDecisionsIndex)   // README.md there is the index, not a decision
        list.removeIf([](const QFileInfo &file) {
            return file.fileName().compare("README.md", Qt::CaseInsensitive) == 0;
        });
    return list;
}

bool read(const QFileInfo &info, QString &text) {
    QFile file(info.filePath());
    return file.open(QIODevice::ReadOnly | QIODevice::Text) && readSpecFile(file, text);
}

}  // namespace

void forEachSpecFile(const QString &absDir, const QString &glob, bool skipDecisionsIndex,
                     const std::function<void(const QString &, const QString &)> &onFile) {
    for (const auto &file : files(absDir, glob, skipDecisionsIndex)) {
        QString body;
        if (read(file, body)) onFile(file.fileName(), body);
    }
}

Counts scan(const QString &root, const QString &specsDir, const QStringList &terms,
            const Match &onMatch, Cache *cache) {
    const Cache previous = cache && cache->terms == terms ? *cache : Cache{};
    Cache next;
    next.terms = terms;
    auto folder = [&](const QString &dir, const QString &glob) {
        const auto entries = files(root + '/' + dir, glob, dir == decisionsDir());
        for (const auto &info : entries) {
            const auto path = info.filePath();
            QString body;
            QStringList hits;
            const auto it = previous.files.constFind(path);
            if (it != previous.files.cend() && it->modified == info.lastModified()
                && it->size == info.size()) {
                hits = it->hits;
            } else {
                if (!read(info, body)) continue;
                for (const auto &term : terms)
                    if (body.contains(term, Qt::CaseSensitive) && !hits.contains(term))
                        hits.append(term);
            }
            if (cache) next.files.insert(path, {info.lastModified(), info.size(), hits});
            if (!hits.isEmpty()) onMatch(dir, info.fileName(), body, hits);
        }
        return static_cast<int>(entries.size());
    };
    Counts counts;
    counts.specsScanned = folder(specsDir, "*.md");
    counts.phasesScanned = folder("docs/phases", "phase_*.md");
    counts.decisionsScanned = folder(decisionsDir(), "*.md");
    if (cache) *cache = std::move(next);
    return counts;
}

}  // namespace SpecScan
