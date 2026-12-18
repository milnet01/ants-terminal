// ANTS-1295 — central cwd-anchor validator for path-accepting tools.
// Every MCP/IPC handler that consumes a path-typed argument routes
// through PathValidation::validatePath before any filesystem call,
// so the "is this path inside the focused project root" check lives
// in one place. Spec: docs/specs/ANTS-1295-per-tool-cwd-anchor-enforcement.md.

#ifndef ANTS_PATHVALIDATION_H
#define ANTS_PATHVALIDATION_H

#include <QFile>
#include <QJsonObject>
#include <QString>

namespace PathValidation {

// The cross-session feedback file's name ends with this (ANTS-3430).
inline constexpr char kFeedbackSuffix[] = "_Ants_MCP_Feedback.md";

// Result of a single validation call.
//   bad=true   → caller returns `err` as the response envelope.
//   bad=false  → argvForm is the safe-for-argv form of the path
//                (as given when that names an existing file, else
//                NFC-normalised; `./` prefix when starts with `-`).
//                resolved is the canonical-filesystem form if the
//                path exists, or an empty string if it does not.
//                Callers that require existence check resolved.isEmpty().
//   Empty rawPath returns bad=false with everything empty; caller
//   decides whether absence of a path is itself an error.
struct Check {
    bool        bad = false;
    QJsonObject err;
    QString     argvForm;
    QString     resolved;
};

// Validate `rawPath` against `rootCanonical` (the canonicalised
// focused-project root). On reject, `err` carries the envelope
// {ok:false, error:"<tool>: \"<paramName>\" <reason>", code:"bad_path"}.
//
// Reject reasons:
//   - rawPath contains a control char (U+0000..U+001F) or backslash.
//   - rootCanonical is empty: there is no root to anchor against.
//   - the path is outside rootCanonical. An existing path is judged by
//     its canonical form; a missing one by its deepest existing folder,
//     canonicalised, with the missing part re-attached. A feedback file
//     in an ancestor folder of the root is admitted.
//   - a missing path has a dangling symlink on its way (RC-43).
//
// ANTS-1455 — opt-in escape hatch. When allowOutsideRoot=true, the
// project-root anchor check is skipped (the NFC + control-char +
// backslash + canonicalisation steps still run). It is for verbs
// whose `allow_outside_project:true` reads a path outside the project.
Check validatePath(const QString &rawPath,
                   const QString &rootCanonical,
                   const QString &toolName,
                   const QString &paramName = QStringLiteral("path"),
                   bool allowOutsideRoot = false);

// ANTS-1832 — shared boolean anchor check for *disk-derived* paths that
// never pass through an MCP arg (override-config entries read off disk).
// Canonicalises both `projectPath` and `candidate`, then accepts only if
// the candidate stays within the project root. Builds no error envelope.
// NFC-aware (ANTS-1837): a composed/decomposed spelling of the same
// accented path compares equal. Returns false on either canonicalisation
// miss (e.g. a non-existent candidate). Extracted from coldeyesengine's
// file-local helper once a third call-site (indiereviewengine) appeared.
bool isInsideProject(const QString &projectPath, const QString &candidate);

// ANTS-7401 — the one filter for a path entry read from a review tool's
// partition override (.cold-eyes/ and .indie-review/partition.json). Keeps a
// non-empty relative path that is not .git or under .git/ and that
// isInsideProject accepts, so it must exist.
bool isSafeOverrideEntry(const QString &projectPath, const QString &rel);

// ANTS-1435 INV-4b — the check for a verb that anchors to caller_cwd itself:
// it must canonicalise AND be a directory. canonicalFilePath accepts any
// existing path (file, FIFO, device), so without the directory test a read
// against /etc/passwd would resolve to a real project key. Sets `canon`
// whenever the path exists. Each caller words its own refusal.
enum class CallerDir { Ok, Missing, NotDir };
CallerDir canonicalCallerDir(const QString &raw, QString *canon);

// ANTS-6449..6463 — open `path` read-only, and keep it open only if what was
// opened is a regular file inside `projectPath`. The check runs on the open
// descriptor's real location (/proc/self/fd), not on the path beforehand, so
// a symlink swapped in after an earlier check cannot redirect the read. A
// symlink that stays inside the project is still followed. A FIFO is refused
// without blocking. False leaves `file` closed.
[[nodiscard]] bool openInsideProject(QFile &file, const QString &projectPath,
                                     const QString &path);

}  // namespace PathValidation

#endif  // ANTS_PATHVALIDATION_H
