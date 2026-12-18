// ANTS-1295 — central cwd-anchor validator. See header for contract.
// The body is the production-tested logic previously sitting at file
// scope in remotecontrol.cpp (ANTS-1250); promoted here so every
// path-accepting MCP/IPC handler calls a single chokepoint.

#include "pathvalidation.h"

#include <QChar>
#include <QDir>
#include <QFileInfo>
#include <QLatin1Char>
#include <QStringLiteral>

#include <climits>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace PathValidation {

namespace {

bool hasControlOrBackslash(const QString &s) {
    for (QChar c : s) {
        if (c.unicode() < 0x20 || c == QLatin1Char('\\')) return true;
    }
    return false;
}

bool hasFeedbackSuffix(const QString &path) {
    return QFileInfo(path).fileName().endsWith(QLatin1String(kFeedbackSuffix));
}

// The hint, when one applies, is chosen in a fixed order, first match wins:
// `lane`, then an absolute path handed to a read verb, then a feedback file.
// A new hint goes in its place in that order, not at the end.
QJsonObject makeErr(const QString &toolName, const QString &paramName,
                    const QString &reason,
                    const QString &absPath = QString(),
                    // ANTS-4899 — whether the CALLER wrote an absolute path.
                    // `absPath` is the resolved form, so a relative `../`
                    // traversal reaches here looking absolute; the two cases
                    // get different answers and cannot be told apart
                    // downstream.
                    bool callerWroteAbsolute = false) {
    QJsonObject o;
    o[QStringLiteral("ok")]    = false;
    o[QStringLiteral("error")] =
        QStringLiteral("%1: \"%2\" %3").arg(toolName, paramName, reason);
    o[QStringLiteral("code")]  = QStringLiteral("bad_path");
    // ANTS-4569 — the `lane` case, and only it. A lane is a search SCOPE
    // selector, so `lane:".."` is a caller asking to search a wider tree
    // rather than attempting a traversal — and there is a sanctioned route
    // for that: point caller_cwd at the tree's own root and confine with
    // `glob`.
    // The refusal stays correct; what was missing was naming the knob. The
    // description reads as session identity ("Your $PWD"), which is why a
    // session wanting another tree reaches for `lane` and concludes the file
    // is unreachable.
    //
    // Deliberately NOT generalised to `path`: ANTS-4421 keeps that refusal
    // hint-free unless the target is a feedback file, on the grounds that an
    // ordinary out-of-root path has no legitimate route and handing it a
    // working caller_cwd reads as an invitation to re-issue and escape. A
    // lane is bounded by the root it is anchored to either way.
    if (paramName == QStringLiteral("lane")) {
        o[QStringLiteral("hint")] = QStringLiteral(
            "\"lane\" is a subdirectory of the project root and cannot "
            "escape it. To search a DIFFERENT tree, set caller_cwd to that "
            "tree's root and confine the sweep with \"glob\".");
        return o;
    }
    // ANTS-4899 — an ABSOLUTE path to a file that exists, on a READ verb, is a
    // handover rather than a traversal: the user (or another session on this
    // machine) named a location, and there is a sanctioned route to it —
    // caller_cwd at that file's own directory. Without
    // the route the fallback is `cat` on an unfamiliar file, which is what
    // outline and read_region exist to avoid, and it scales badly: a
    // handed-over report of a few thousand lines enters context whole.
    //
    // Three conditions, and each is doing work. ABSOLUTE, because ANTS-4421's
    // reasoning below holds for a relative `../` — a session already anchored
    // here, reaching out, is attempting a traversal and gets no recipe.
    // EXISTS, because the hint claims the file is readable from another root;
    // for a path naming nothing that is false, and a hint would confirm an
    // absence to a prober. And READ-ONLY verbs, because the boundary on a
    // write is not a convenience and this must not read as one.
    static const QStringList kReadOnlyVerbs = {
        QStringLiteral("file_outline"), QStringLiteral("read_region"),
        QStringLiteral("read_regions")};
    if (!absPath.isEmpty() && callerWroteAbsolute
        && kReadOnlyVerbs.contains(toolName)
        && QFileInfo::exists(absPath) && !hasFeedbackSuffix(absPath)) {
        const QString dir = QFileInfo(absPath).absolutePath();
        if (!dir.isEmpty()) {
            o[QStringLiteral("hint")] = QStringLiteral(
                "that file is outside this project, and the boundary stands. "
                "If it was handed to you deliberately, read it as its own "
                "project: re-issue with caller_cwd:\"%1\" and "
                "path:\"%2\". Reads only — the write verbs keep the boundary "
                "whatever caller_cwd says.")
                    .arg(dir, QFileInfo(absPath).fileName());
            return o;
        }
    }
    // ANTS-4421 — name the call that WOULD work when the rejected path is a
    // cross-session feedback file. The refusal itself is correct and stays:
    // ANTS-3430's exception admits such a file only from an ANCESTOR of the
    // project root, and a session whose project lives elsewhere entirely
    // (~/.claude, whose parent is /home/ants, reading a report under
    // /mnt/Games/Scripts/Linux) is legitimately outside it. No widening can
    // serve that session, so what was missing was the route out.
    //
    // Every session on this machine carries a standing instruction to read
    // these files via Ants MCP, and the workflow is cross-project BY
    // CONSTRUCTION — the file never lives under the project it is about. The
    // envelope already knows the path it rejected, so it can name the working
    // form (caller_cwd at the file's own directory, plus a bare relative
    // filename). Same shape as ANTS-4373's skipped_hint.
    //
    // The asymmetry that made this surprising is real and worth the words:
    // feedback_log takes an absolute path happily, so the WRITE verb works
    // where the READ verbs refuse.
    if (!absPath.isEmpty() && hasFeedbackSuffix(absPath)) {
        const QString dir = QFileInfo(absPath).absolutePath();
        if (!dir.isEmpty())
            o[QStringLiteral("hint")] = QStringLiteral(
                "this is a cross-session feedback file outside your project "
                "root. Re-issue with caller_cwd:\"%1\" and path:\"%2\" (a "
                "bare relative filename). feedback_query / feedback_log "
                "accept the absolute path directly.")
                    .arg(dir, QFileInfo(absPath).fileName());
    }
    return o;
}

// ANTS-1837 — NFC-insensitive anchor test; defined below, declared here so
// isFeedbackFile (ANTS-3616) can reuse it rather than hand-roll the same
// prefix comparison.
bool anchoredUnder(const QString &candidate, const QString &root);

// ANTS-3430 — the conventional cross-session feedback file lives one level
// ABOVE the project root (<shared>/<proj>_Ants_MCP_Feedback.md). It is a
// world-readable shared coordination file that legitimately lives outside
// every project dir, so the general project-scoped verbs (read_region,
// file_outline, read_regions, workspace_search, apply_edits) are permitted
// to reach it. Supersedes ANTS-3419, which kept the bad_path refusal and
// only added a redirecting hint to feedback_query / feedback_log.
//
// ANTS-3616 — the exception is now anchored to a DIRECTORY as well as a
// basename suffix. It used to key on the suffix alone, with no anchoring
// of any kind, so it admitted the suffix at any depth from any directory:
// `../../../anywhere/X_Ants_MCP_Feedback.md` passed. Since apply_edits
// runs through this same chokepoint, that made "ends with
// _Ants_MCP_Feedback.md" a filesystem-wide WRITE primitive.
//
// The bound is "the file sits in an ANCESTOR directory of the project
// root" — not, as first written, "the root's immediate parent". The
// convention names the parent, but `rootCanonical` here is the caller's
// cwd (resolveRootCanonical returns rr.cwd; it does NOT walk up to a git
// root), so a session invoked from a SUBDIRECTORY of its project has a
// root one or more levels below the shared dir. A parent-only rule would
// lock exactly those sessions out of their own feedback file. The
// ancestor chain keeps them working while still excluding every sibling
// and unrelated tree — `<shared>/elsewhere/deep/` is not an ancestor of
// `<shared>/project`, so it stays refused.
//
// `absPath` must be the resolved/cleaned absolute path, NOT the caller's
// raw string: the directory test is meaningless on `../x.md`.
bool isFeedbackFile(const QString &absPath, const QString &rootCanonical) {
    if (!hasFeedbackSuffix(absPath)) return false;
    if (rootCanonical.isEmpty()) return false;   // fail closed, as elsewhere
    const QString dir = QFileInfo(absPath).absolutePath()
                            .normalized(QString::NormalizationForm_C);
    const QString root = rootCanonical.normalized(QString::NormalizationForm_C);
    if (dir.isEmpty()) return false;
    // `dir` must be root itself or one of its ancestors — i.e. root lies
    // at or beneath dir. anchoredUnder() is exactly that test, inverted.
    return anchoredUnder(root, dir);
}

// ANTS-1837 — NFC-insensitive anchor test. Both arguments are expected to
// be canonical or cleaned absolute paths. Normalise BOTH sides to NFC
// before comparing: `validatePath` already NFC-normalises its input, so
// without normalising the root too a decomposed (NFD) accented home dir
// false-rejects a composed (NFC) candidate that genuinely lives inside
// it. ASCII paths are unaffected (NFC == NFD == identity).
bool anchoredUnder(const QString &candidate, const QString &root) {
    const QString c = candidate.normalized(QString::NormalizationForm_C);
    const QString r = root.normalized(QString::NormalizationForm_C);
    return c == r || c.startsWith(r + QLatin1Char('/'));
}

// The one anchor rule: inside root, or a feedback file in an ancestor of it.
bool admitted(const QString &path, const QString &root) {
    return anchoredUnder(path, root) || isFeedbackFile(path, root);
}

// RC-43 (audit 2026-09-26) — where a write to the missing path `cleaned`
// would land: its deepest EXISTING ancestor canonicalised, with the missing
// tail re-attached. A lexical check alone let a missing leaf under a
// symlinked ancestor (`root/link/new`, link → /etc) pass. Empty when a
// dangling symlink is on the way, since a write through it lands wherever
// it points.
QString landingPath(const QString &cleaned) {
    QString probe = cleaned;
    QString tail;
    while (!probe.isEmpty() && probe != QLatin1String("/")) {
        const QFileInfo fi(probe);
        const QString canon = fi.canonicalFilePath();
        if (!canon.isEmpty())
            return tail.isEmpty() ? canon : canon + QLatin1Char('/') + tail;
        if (fi.isSymLink()) return {};
        tail = tail.isEmpty() ? fi.fileName()
                              : fi.fileName() + QLatin1Char('/') + tail;
        probe = fi.path();
    }
    return cleaned;
}

}  // namespace

Check validatePath(const QString &rawPath,
                   const QString &rootCanonical,
                   const QString &toolName,
                   const QString &paramName,
                   bool allowOutsideRoot) {
    Check pc;
    if (rawPath.isEmpty()) return pc;

    const QString nfc = rawPath.normalized(QString::NormalizationForm_C);
    if (hasControlOrBackslash(nfc)) {
        pc.bad = true;
        pc.err = makeErr(toolName, paramName,
            QStringLiteral("contains control or backslash characters"));
        return pc;
    }

    // ANTS-6650 — the name as given first: a file stored decomposed (NFD)
    // exists under that form only. NFC is the fallback.
    const auto joinedOf = [&rootCanonical](const QString &p) {
        return QFileInfo(p).isAbsolute() ? p : QDir(rootCanonical).filePath(p);
    };
    QString chosen = rawPath;
    QString joined = joinedOf(rawPath);
    QString resolved = QFileInfo(joined).canonicalFilePath();
    if (resolved.isEmpty() && nfc != rawPath) {
        chosen = nfc;
        joined = joinedOf(nfc);
        resolved = QFileInfo(joined).canonicalFilePath();
    }

    // ANTS-1455 — allowOutsideRoot=true skips the project-root anchor
    // check but still applies the NFC + control-char + backslash +
    // canonicalisation pipeline above. `resolved` is still set when
    // the path canonicalises so callers can sanity-check existence.
    if (!allowOutsideRoot) {
        // ANTS-1805 — fail CLOSED on an empty root. Otherwise the anchor
        // check below collapses to `resolved.startsWith("/")`, which is true
        // for every absolute path — the single project-wide path chokepoint
        // would silently accept /etc/passwd if any caller forgot its own
        // empty-root guard.
        if (rootCanonical.isEmpty()) {
            pc.bad = true;
            pc.err = makeErr(toolName, paramName,
                QStringLiteral("no project root to anchor against"));
            return pc;
        }
        // If the path canonicalises, the canonical form is the source of
        // truth — symlink escapes from inside the tree to outside get
        // caught. If it doesn't (e.g. a git pathspec for a deleted file),
        // landingPath() stands in for it so non-existent escapes still
        // reject. ANTS-3430 — a cross-session feedback file may escape the
        // root: its suffix AND a directory that is an ancestor of the root
        // admit it (isFeedbackFile).
        if (!resolved.isEmpty()) {
            if (!admitted(resolved, rootCanonical)) {
                pc.bad = true;
                pc.err = makeErr(toolName, paramName,
                    QStringLiteral("escapes project root"), resolved,
                    QDir::isAbsolutePath(nfc));   // ANTS-4899
                return pc;
            }
            pc.resolved = std::move(resolved);
        } else {
            const QString cleaned = QDir::cleanPath(joined);
            const QString landing = landingPath(cleaned);
            // ANTS-6458 — the text cleanup folds `link/..` away before any
            // symlink is seen; the kernel resolves `link` first. Judge the
            // uncleaned path too, its existing part canonicalised as is.
            const QString walked = landingPath(joined);
            if (landing.isEmpty() || !admitted(landing, rootCanonical) ||
                walked.isEmpty() ||
                !admitted(QDir::cleanPath(walked), rootCanonical)) {
                pc.bad = true;
                pc.err = makeErr(toolName, paramName,
                    QStringLiteral("escapes project root"), cleaned);
                return pc;
            }
        }
    } else {
        // allowOutsideRoot=true: caller accepts paths anywhere
        // readable. Still surface the canonical form when available.
        if (!resolved.isEmpty()) pc.resolved = std::move(resolved);
    }

    // ANTS-1250-INV-5: prefix `./` when leading char is `-` so the
    // value cannot be misread as a CLI flag when passed positionally.
    QString form = chosen;
    if (form.startsWith(QLatin1Char('-'))) {
        form = QStringLiteral("./") + form;
    }
    pc.argvForm = std::move(form);
    return pc;
}

bool isInsideProject(const QString &projectPath, const QString &candidate) {
    const QString rootCanon = QFileInfo(projectPath).canonicalFilePath();
    if (rootCanon.isEmpty()) return false;
    const QString candCanon = QFileInfo(candidate).canonicalFilePath();
    if (candCanon.isEmpty()) return false;
    return anchoredUnder(candCanon, rootCanon);
}

bool isSafeOverrideEntry(const QString &projectPath, const QString &rel) {
    if (rel.isEmpty() || QFileInfo(rel).isAbsolute()) return false;
    if (rel == QLatin1String(".git") || rel.startsWith(QLatin1String(".git/")))
        return false;
    return isInsideProject(projectPath, projectPath + QLatin1Char('/') + rel);
}

CallerDir canonicalCallerDir(const QString &raw, QString *canon) {
    *canon = QFileInfo(raw).canonicalFilePath();
    if (canon->isEmpty()) return CallerDir::Missing;
    if (!QFileInfo(*canon).isDir()) return CallerDir::NotDir;
    return CallerDir::Ok;
}

bool openInsideProject(QFile &file, const QString &projectPath,
                       const QString &path) {
    const QString rootCanon = QFileInfo(projectPath).canonicalFilePath();
    if (rootCanon.isEmpty()) return false;
    // O_NONBLOCK so a FIFO planted in the tree cannot hang the open; it is
    // cleared again once the file is known to be a regular one.
    const int fd = ::open(QFile::encodeName(path).constData(),
                          O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    const auto refuse = [fd] { ::close(fd); return false; };
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return refuse();
    char real[PATH_MAX];
    const QByteArray link = "/proc/self/fd/" + QByteArray::number(fd);
    const ssize_t n = ::readlink(link.constData(), real, sizeof real);
    if (n <= 0 || n >= ssize_t(sizeof real)) return refuse();
    if (!anchoredUnder(QFile::decodeName(QByteArray(real, int(n))), rootCanon))
        return refuse();
    if (::fcntl(fd, F_SETFL, 0) != 0) return refuse();
    if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
        return refuse();
    return true;
}

}  // namespace PathValidation
