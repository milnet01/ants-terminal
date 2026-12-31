#include "diffblocks.h"

#include "gitwrap.h"
#include "hostexec.h"
#include "secureio.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QHash>
#include <QMutex>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>

#include <algorithm>

namespace diffblocks {

QStringList diffArgs() {
    return {"-c", "diff.noprefix=false",
            "-c", "diff.mnemonicPrefix=false", "-c", "diff.suppressBlankEmpty=false",
            "-c", "core.quotePath=false", "--literal-pathspecs", "diff",
            "--no-ext-diff", "--no-textconv", "--no-color", "--no-relative",
            "--src-prefix=a/", "--dst-prefix=b/", "-U3"};
}

namespace {

struct File {
    QString path;
    qsizetype line;
    QByteArray bytes;
};

QList<File> files(const QByteArray &diff) {
    QList<File> result;
    QSet<QString> seen, repeated;
    qsizetype pos = 0;
    qsizetype line = 0;
    while (pos < diff.size()) {
        auto end = diff.indexOf("\ndiff --", pos);
        end = end < 0 ? diff.size() : end + 1;
        const auto bytes = diff.mid(pos, end - pos);
        const auto firstLine = bytes.left(bytes.indexOf('\n'));
        const auto header = QString::fromUtf8(firstLine);
        QString path = GitWrap::diffGitHeaderPath(header);
        if (header.startsWith("diff --cc ") || header.startsWith("diff --combined "))
            path = GitWrap::unquotePath(header.mid(header.indexOf(' ', 5) + 1));
        if (!path.isEmpty() && header.toUtf8() == firstLine) {
            if (seen.contains(path)) repeated.insert(path);
            seen.insert(path);
            result.append({path, line, bytes});
        }
        line += bytes.count('\n');
        pos = end;
    }
    // Git reports a type change as a deletion and an addition at the same path.
    for (auto &file : result)
        if (repeated.contains(file.path)) file.bytes.clear();
    return result;
}

bool regular(const QByteArray &header) {
    static const QRegularExpression format(QStringLiteral(
        R"(^diff --git [^\n]+\n(?:(?:new file|deleted file) mode 100(?:644|755)\nindex [^\n ]+|index [^\n ]+ 100(?:644|755))\n--- [^\n]+\n\+\+\+ [^\n]+\n$)"));
    return format.match(QString::fromUtf8(header)).hasMatch();
}

enum class Side { Head, Working };

// A deletion occupies the gap after its start, including the gap before line 1.
bool overlaps(const GitWrap::DiffHunk &block, const QList<GitWrap::DiffHunk> &changes, Side side) {
    const auto count = [side](const auto &h) { return side == Side::Working ? h.newCount : h.oldCount; };
    const auto start = [&](const auto &h) -> qint64 {
        return (side == Side::Working ? h.newStart : h.oldStart) - (count(h) > 0);
    };
    const auto before = [&](const auto &a, const auto &b) {
        const auto end = start(a) + count(a);
        return end < start(b) || (end == start(b) && count(a) && count(b));
    };
    const auto first = std::lower_bound(changes.cbegin(), changes.cend(), block, before);
    return first != changes.cend() && !before(block, *first);
}

}  // namespace

QList<Block> split(const QByteArray &head, const QByteArray &unstaged, bool cut, bool unstagedCut) {
    QHash<QString, QByteArray> byPath;
    for (const auto &file : files(unstaged)) byPath.insert(file.path, file.bytes);

    QList<Block> result;
    for (const auto &file : files(head)) {
        const auto &bytes = file.bytes;
        qsizetype pos = bytes.indexOf("\n@@ ") + 1;
        if (!pos || !regular(bytes.left(pos))) continue;
        const auto raw = byPath.value(file.path);
        if (raw.isEmpty() && (unstagedCut || byPath.contains(file.path))) continue;
        if (!raw.isEmpty() && !regular(raw.left(raw.indexOf("\n@@ ") + 1))) continue;
        const auto displayed = GitWrap::parseDiffHunks(bytes, false);
        if (displayed.size() != 1 || displayed.first().path != file.path) continue;
        const auto changes = GitWrap::parseDiffHunks(raw, false).value(0).hunks;
        const auto header = bytes.left(pos);
        qsizetype line = file.line + header.count('\n');
        for (const auto &hunk : displayed.first().hunks) {
            qsizetype end = bytes.indexOf("\n@@ ", pos) + 1;
            if (!end) {
                if (cut && head.endsWith(bytes)) break;
                end = bytes.size();
            }
            const auto text = bytes.mid(pos, end - pos);
            const bool staged = !overlaps(hunk, changes, Side::Working);
            if (!(staged && unstagedCut && unstaged.endsWith(raw)))
                result.append({file.path, line, header, text, raw, staged});
            line += text.count('\n');
            pos = end;
        }
    }
    return result;
}

QString copyFolder(const QString &root) {
    const QString data = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    if (data.isEmpty()) return {};
    const auto id = QCryptographicHash::hash(root.toUtf8(), QCryptographicHash::Sha256).toHex().left(8);
    return data + "/ants-terminal/undone/" + QString::fromLatin1(id);
}

namespace {

const QString changed = QStringLiteral("This file changed. Refresh and try again.");
const QString partial = QStringLiteral("Part of this block is kept. Take the mark off first.");
QMutex writes;

void prune(const QFileInfo &latest) {
    const QDir folder = latest.dir();
    constexpr int limit = 200;
    static const QRegularExpression name(QStringLiteral(R"(^[0-9]{8}-[0-9]{6}-[0-9]{3}-.+\.patch$)"),
                                         QRegularExpression::DotMatchesEverythingOption);
    int pairs = 1;   // Keep the new copy even if the clock moved back.
    const auto patches = folder.entryList({"*.patch"}, QDir::Files | QDir::NoSymLinks,
                                          QDir::Name | QDir::Reversed);
    for (const auto &patch : patches) {
        if (!name.match(patch).hasMatch()) continue;
        const QFileInfo file(folder.filePath(patch.chopped(6)));
        if (file == latest || file.isSymLink() || !file.isFile() || ++pairs <= limit) continue;
        if (QFile::remove(file.filePath())) QFile::remove(folder.filePath(patch));
    }
}

bool saved(QFile &file) {
    return setOwnerOnlyPerms(file) && file.flush() && ::fsync(file.handle()) == 0;
}

bool saveCopy(const QString &root, Copy &copy) {
    const QString dir = copyFolder(root);
    const QFileInfo folder(dir);
    if (dir.isEmpty() || (folder.exists() && !folder.permission(QFile::WriteOwner))
        || !ensurePrivateDir(dir)) return false;
    const QFileInfo source(root + '/' + copy.path);
    const bool deleted = copy.patch.contains("\ndeleted file mode ");
    if (source.isSymLink() || (deleted ? source.exists() : !source.isFile())) return false;
    QFile input(source.filePath());
    if (!deleted && !input.open(QIODevice::ReadOnly)) return false;

    const auto stamp = QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss-zzz");
    copy.file = dir + '/' + stamp + '-' + source.fileName();
    QFile file, patch;
    if (!openOwnerOnlyForWrite(file, copy.file, O_EXCL)) return false;
    const auto patchPath = copy.file + ".patch";
    if (!openOwnerOnlyForWrite(patch, patchPath, O_EXCL)) {
        QFile::remove(copy.file);
        return false;
    }
    const auto size = source.size();
    constexpr int chunk = 64 * 1024;
    while (file.pos() < size) {
        const auto bytes = input.read(std::min<qint64>(chunk, size - file.pos()));
        if (bytes.isEmpty() || file.write(bytes) != bytes.size()) break;
    }
    if (file.pos() != size || (!deleted && input.size() != size) || !saved(file)
        || patch.write(copy.patch) != copy.patch.size() || !saved(patch) || !fsyncParentDir(copy.file)) {
        QFile::remove(copy.file);
        QFile::remove(patchPath);
        return false;
    }
    prune(QFileInfo(copy.file));
    return true;
}

QByteArray patchAt(const Block &block, const GitWrap::DiffHunk &hunk, qint64 start) {
    // An empty side names a gap, not a line. Keep git's offsets for new and deleted files.
    if (!hunk.oldCount || !hunk.newCount) return block.header + block.text;

    // Git tries the result line first, so both directions must point at the same copy.
    QByteArray text = block.text;
    const auto line = QByteArray::number(start);
    text.replace(text.indexOf('+') + 1, QByteArray::number(hunk.newStart).size(), line);
    text.replace(text.indexOf('-') + 1, QByteArray::number(hunk.oldStart).size(), line);
    return block.header + text;
}

// A write belongs to the worker. Closing the dialog only drops its callback.
bool apply(const QString &root, const QByteArray &patch, bool reverse, bool cached, bool check) {
    QStringList args{"-c", "apply.ignoreWhitespace=false", "apply", "--whitespace=nowarn"};
    if (reverse) args << "-R";
    if (cached) args << "--cached";
    if (check) args << "--check";
    QProcess process;
    process.setWorkingDirectory(root);
    process.setProcessEnvironment(GitWrap::readOnlyEnvironment());
    HostExec::start(process, "git", args);
    if (!process.waitForStarted(GitWrap::kWallBudgetMs)) return false;
    const auto sent = process.write(patch);
    process.closeWriteChannel();
    return process.waitForFinished(-1) && sent == patch.size()
        && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

bool checkBoth(const QString &root, const Copy &copy, bool reverse) {
    return apply(root, copy.patch, reverse, false, true)
        && (copy.indexPatch.isEmpty() || apply(root, copy.indexPatch, reverse, true, true));
}

bool applyBoth(const QString &root, const Copy &copy, bool reverse) {
    if (!copy.indexPatch.isEmpty() && !apply(root, copy.indexPatch, reverse, true, false)) return false;
    if (apply(root, copy.patch, reverse, false, false)) return true;
    if (!copy.indexPatch.isEmpty()) apply(root, copy.indexPatch, !reverse, true, false);
    return false;
}

bool ok(const GitWrap::Result &result) {
    return result.started && !result.crashed && !result.timedOut && result.exitCode == 0;
}

Result undo(const QString &root, Copy copy) {
    if (!checkBoth(root, copy, true)) return {{}, changed};
    if (!saveCopy(root, copy))
        return {{}, "Could not save a copy. Check free space and folder permissions."};
    if (!applyBoth(root, copy, true)) return {{}, changed};
    return {{copy}, {}, 1};
}

}  // namespace

Result change(const QString &root, const Block &block, Action action) {
    QMutexLocker lock(&writes);
    const auto head = GitWrap::run(root, diffArgs() + QStringList{"HEAD", "--", block.path});
    const auto work = GitWrap::run(root, diffArgs() + QStringList{"-U0", "--", block.path});
    if (!ok(head) || !ok(work)) return {{}, changed};
    const auto blocks = split(head.stdoutBytes, work.stdoutBytes, head.stdoutTruncated, work.stdoutTruncated);
    for (const auto &fresh : blocks) {
        if (fresh.path != block.path || fresh.text != block.text || fresh.kept != block.kept)
            continue;
        const auto hunk = GitWrap::parseDiffHunks(fresh.header + fresh.text, false).first().hunks.first();
        qint64 indexStart = hunk.newStart;
        const auto unstaged = GitWrap::parseDiffHunks(fresh.unstaged, false).value(0).hunks;
        for (const auto &above : unstaged) {
            if (qint64(above.newStart) + std::max(1, above.newCount) > hunk.newStart) break;
            indexStart -= above.newCount - above.oldCount;
        }
        const auto indexPatch = patchAt(fresh, hunk, indexStart);
        if (!fresh.kept) {
            // Git can find identical context elsewhere and pass --check there.
            const auto staged = GitWrap::run(root, diffArgs() + QStringList{"--cached", "-U0", "--", block.path});
            if (!ok(staged) || staged.stdoutTruncated) return {{}, changed};
            const auto changes = GitWrap::parseDiffHunks(staged.stdoutBytes, false).value(0).hunks;
            if (overlaps(hunk, changes, Side::Head) || !apply(root, indexPatch, false, true, true))
                return {{}, partial};
        }
        if (action == Action::Undo)
            return undo(root, {fresh.path, {}, patchAt(fresh, hunk, hunk.newStart),
                               fresh.kept ? indexPatch : QByteArray{}});
        if ((action == Action::Unkeep) != fresh.kept
            || (fresh.kept && !apply(root, indexPatch, true, true, true))
            || !apply(root, indexPatch, fresh.kept, true, false)) return {{}, changed};
        return {};
    }
    return {{}, changed};
}

Result undoAll(const QString &root, const QList<Block> &blocks) {
    QMutexLocker lock(&writes);
    Result result;
    QStringList failures;
    for (qsizetype i = 0; i < blocks.size();) {
        const Block &first = blocks.at(i);
        const auto &path = first.path;
        qsizetype count = 0;
        QByteArray reviewed = first.header;
        while (i < blocks.size() && blocks.at(i).path == path) {
            const auto &block = blocks.at(i++);
            reviewed += block.text;
            if (!block.kept) ++count;
        }
        if (!count) continue;

        // A whole-file reverse must never include a block cut off the display.
        const auto patch = GitWrap::run(root, diffArgs() + QStringList{"--binary", "--", path});
        const auto head = GitWrap::run(root, diffArgs() + QStringList{"HEAD", "--", path});
        const auto work = GitWrap::run(root, diffArgs() + QStringList{"-U0", "--", path});
        Result one{{}, changed};
        if (ok(head) && !head.stdoutTruncated && head.stdoutBytes == reviewed
            && ok(work) && !work.stdoutTruncated && work.stdoutBytes == first.unstaged
            && ok(patch) && !patch.stdoutTruncated && !patch.stdoutBytes.isEmpty())
            one = undo(root, {path, {}, patch.stdoutBytes, {}});
        if (!one.error.isEmpty()) failures.append(path + " — " + one.error);
        else {
            result.copies.append(one.copies);
            result.undone += count;
        }
    }
    result.error = failures.join('\n');
    return result;
}

QString putBack(const QString &root, const QList<Copy> &copies) {
    QMutexLocker lock(&writes);
    for (const auto &copy : copies) {
        if (!checkBoth(root, copy, false) || !applyBoth(root, copy, false))
            return QStringLiteral("Could not put back %1. Copy in %2.")
                .arg(copy.path, QFileInfo(copy.file).absolutePath());
    }
    return {};
}

}  // namespace diffblocks
