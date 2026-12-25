// ANTS-7882 — a commit hash or a roadmap id in terminal text, opened by
// Ctrl+click. Finding one is a guess from its shape; whether it names a real
// commit or item is checked when it is opened.

#pragma once

#include <QString>

#include <optional>

namespace terminalref {

struct Reference {
    enum class Kind { Commit, RoadmapItem };
    Kind kind;
    QString text;   // the hash or the id, as written
};

// The reference covering UTF-16 offset `at` of `line`: 7 to 40 lower-case hex
// digits, or an id such as ANTS-1234, standing alone.
std::optional<Reference> referenceAt(const QString &line, qsizetype at);

// True when the roadmap at `roadmapPath`, or a file in `archiveDir` (empty for
// none), has an item `id`. Reads the files, so call it on a worker.
bool roadmapHasItem(const QString &roadmapPath, const QString &archiveDir, const QString &id);

}  // namespace terminalref
