// ANTS-7223 — see envsecret.h.

#include "envsecret.h"

#include "gitwrap.h"
#include "pathvalidation.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>
#include <optional>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace EnvSecret {

namespace {

constexpr qint64 kMaxFileBytes = 1024 * 1024;

Result failure(const char *code, const QString &error) {
    return {QLatin1String(code), error};
}

// Holds a folder locked, so two windows do not lose each other's line. The
// kernel drops the lock with the descriptor. Never held two at a time: a
// second descriptor on the same folder would wait for the first.
class FolderLock {
public:
    explicit FolderLock(const QString &folder)
        : m_fd(::open(QFile::encodeName(folder).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)),
          m_held(m_fd >= 0 && ::flock(m_fd, LOCK_EX) == 0) {}
    ~FolderLock() { if (m_fd >= 0) ::close(m_fd); }
    Q_DISABLE_COPY_MOVE(FolderLock)
    bool held() const { return m_held; }

private:
    const int m_fd;
    const bool m_held;
};

enum class Kind { Missing, Regular, Other };

struct Entry {
    Kind kind = Kind::Missing;
    uid_t owner = 0;
    gid_t group = 0;
};

// Of the entry itself: a symbolic link is Other.
Entry entryOf(const QString &path) {
    struct stat st {};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0) return {};
    return {S_ISREG(st.st_mode) ? Kind::Regular : Kind::Other, st.st_uid, st.st_gid};
}

// --- git ----------------------------------------------------------------------

// An empty .git folder is no repository to git either. The sandbox that other
// AI helpers run in leaves one in /tmp while it works. One that cannot be read
// counts as a repository, so that a secret is not saved where git might take it.
bool isRepositoryMark(const QString &path) {
    const QFileInfo info(path);
    if (!info.isDir() || !info.isReadable()) return info.exists();
    return !QDir(path).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
}

bool inRepository(const QString &folder) {
    QDir d(folder);
    do {
        if (isRepositoryMark(d.filePath(QStringLiteral(".git")))) return true;
    } while (d.cdUp());
    return false;
}

// The exit status, or -1 when git did not run to its end: a git that was
// stopped can leave 0 behind, which would read as "yes, ignored".
int exitOf(const GitWrap::Result &r) {
    return r.started && !r.timedOut && !r.crashed ? r.exitCode : -1;
}

// git's yes (0) or no (1); nullopt for anything else.
std::optional<bool> gitSays(const Place &at, const QStringList &args) {
    const int status = exitOf(GitWrap::run(
        at.folder, args + QStringList{QStringLiteral("--"), QFileInfo(at.path).fileName()}));
    if (status != 0 && status != 1) return std::nullopt;
    return status == 0;
}

std::optional<bool> tracked(const Place &at) {
    return gitSays(at, {QStringLiteral("ls-files"), QStringLiteral("--error-unmatch")});
}

std::optional<bool> ignored(const Place &at) {
    return gitSays(at, {QStringLiteral("check-ignore"), QStringLiteral("-q")});
}

Result gitFailed(const Place &at) {
    return failure("git_failed", QStringLiteral("git did not say whether it holds or ignores %1").arg(at.rel));
}

// The folder whose .gitignore takes the line: the root, or the top of the
// file's own repository where that lies below the root. git reads no
// .gitignore above a repository's top.
QString ignoreFolder(const QString &root, const Place &at) {
    const GitWrap::Result r =
        GitWrap::run(at.folder, {QStringLiteral("rev-parse"), QStringLiteral("--show-toplevel")});
    if (exitOf(r) != 0) return {};
    QByteArray out = r.stdoutBytes;
    if (out.endsWith('\n')) out.chop(1);
    const QString top = QFileInfo(QFile::decodeName(out)).canonicalFilePath();
    if (top.isEmpty()) return {};
    return top.startsWith(root + QLatin1Char('/')) ? top : root;
}

QByteArray ignoreLine(const QString &folder, const Place &at) {
    QString pattern = QDir(folder).relativeFilePath(at.path);
    static const QRegularExpression special(QStringLiteral("([\\\\*?\\[])"));
    pattern.replace(special, QStringLiteral("\\\\1"));
    return QFile::encodeName(QLatin1Char('/') + pattern) + '\n';
}

// Replaces the file whole, or makes it. One that is there keeps its mode, by
// QSaveFile, and its group; a new one takes `mode` before a byte is written.
bool replaceFile(const QString &path, const QByteArray &bytes, QFileDevice::Permissions mode) {
    const Entry was = entryOf(path);
    if (was.kind == Kind::Other) return false;   // QSaveFile would follow a link
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    if (was.kind == Kind::Missing) {
        if (!f.setPermissions(mode)) return false;
    } else {
        struct stat now {};
        if (::fstat(f.handle(), &now) != 0) return false;
        if (now.st_gid != was.group && ::fchown(f.handle(), uid_t(-1), was.group) != 0) return false;
    }
    return f.write(bytes) == bytes.size() && f.commit();
}

// Makes git ignore the file; success only once git says that it does.
Result ignoreFile(const QString &root, const Place &at) {
    std::optional<bool> is = ignored(at);
    if (!is) return gitFailed(at);
    if (*is) return {};

    const QString folder = ignoreFolder(root, at);
    if (folder.isEmpty()) return gitFailed(at);
    const QString path = folder + QStringLiteral("/.gitignore");
    const Result failed = failure("gitignore_failed",
        QStringLiteral("git could not be made to ignore %1, so nothing was saved").arg(at.rel));
    const FolderLock lock(folder);
    const Kind kind = entryOf(path).kind;
    QByteArray before;
    if (!lock.held() || kind == Kind::Other) return failed;
    if (kind == Kind::Regular) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return failed;
        before = f.readAll();
        if (f.error() != QFileDevice::NoError) return failed;
    }
    QByteArray after = before;
    if (!after.isEmpty() && !after.endsWith('\n')) after += '\n';
    after += ignoreLine(folder, at);
    constexpr QFileDevice::Permissions kShared = QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                                 | QFileDevice::ReadGroup | QFileDevice::ReadOther;
    if (!replaceFile(path, after, kShared)) return failed;

    is = ignored(at);
    if (is && *is) {
        Result done;
        done.gitignoreAdded = true;
        return done;
    }
    if (kind == Kind::Missing) QFile::remove(path);
    else replaceFile(path, before, kShared);
    return is ? failed : gitFailed(at);
}

// --- The file's lines ---------------------------------------------------------

// The code of one line, up to a comment, with every quoted or escaped byte
// shown as 'q', so what is left of it is the shell's own. `quote` is the quote
// still open from the line above, or 0, and is left as this line leaves it.
QByteArray codeOf(const QByteArray &line, char &quote, bool *continues) {
    QByteArray code;
    for (qsizetype i = 0; i < line.size(); ++i) {
        const char c = line.at(i);
        const bool afterBlank = i == 0 || line.at(i - 1) == ' ' || line.at(i - 1) == '\t';
        if (quote == '\'' ? c != '\'' : c == '\\') {
            code += 'q';
            if (quote == '\'') continue;
            if (++i < line.size()) code += 'q';
            else *continues = true;
        } else if (c == '\'' || c == '"') {
            if (!quote) quote = c;
            else if (quote == c) quote = 0;
            code += 'q';
        } else if (!quote && c == '#' && afterBlank) {
            break;
        } else {
            code += quote ? 'q' : c;
        }
    }
    return code;
}

struct Edited {
    QByteArray bytes;
    bool replaced = false;
    QString problem;    // why the file cannot be edited by line
};

// `contents` with every assignment of `name` set to `written`, or one added.
Edited withValue(const QByteArray &contents, const QString &name, const QByteArray &written) {
    const QRegularExpression assigns(QStringLiteral("^([ \\t]*(?:export[ \\t]+)?)%1[ \\t]*=").arg(name));
    const QRegularExpression later(QStringLiteral("[ \\t;&|(]%1=").arg(name));
    // After a value: another command, or another name.
    static const QRegularExpression more(QStringLiteral("[;&|]|[ \\t][A-Za-z_][A-Za-z0-9_]*="));
    Edited out;
    char quote = 0;
    bool openLine = false;
    bool sharedLine = false;
    bool crlf = false;
    for (qsizetype at = 0; at < contents.size();) {
        const qsizetype nl = contents.indexOf('\n', at);
        const qsizetype next = nl < 0 ? contents.size() : nl + 1;
        QByteArray line = contents.mid(at, next - at);
        at = next;
        QByteArray end;
        for (const char c : {'\n', '\r'})
            if (line.endsWith(c)) {
                end.prepend(c);
                line.chop(1);
            }
        crlf = crlf || end == "\r\n";

        bool continues = false;
        const QByteArray code = codeOf(line, quote, &continues);
        openLine = openLine || quote || continues;
        // Latin-1 keeps one character per byte, so offsets hold in `line`.
        const QString text = QString::fromLatin1(code);
        const QRegularExpressionMatch m = assigns.match(text);
        if (!m.hasMatch()) {
            sharedLine = sharedLine || later.match(text).hasMatch();
            out.bytes += line + end;
            continue;
        }
        out.replaced = true;
        sharedLine = sharedLine || more.match(text.mid(m.capturedEnd())).hasMatch();
        out.bytes += line.left(m.capturedLength(1)) + name.toLatin1() + '=' + written;
        if (code.size() < line.size()) {   // a comment, and the blanks before it
            qsizetype from = code.size();
            while (from > m.capturedEnd() && (line.at(from - 1) == ' ' || line.at(from - 1) == '\t')) --from;
            out.bytes += line.mid(from);
        }
        out.bytes += end;
    }
    if (quote || (out.replaced && openLine)) {
        out.problem = QStringLiteral("has a value that runs over more than one line, or a quote that is never closed");
    } else if (sharedLine) {
        out.problem = QStringLiteral("sets %1 and something else on one line").arg(name);
    } else if (!out.replaced) {
        const QByteArray eol = crlf ? "\r\n" : "\n";
        if (!out.bytes.isEmpty() && !out.bytes.endsWith('\n')) out.bytes += eol;
        out.bytes += name.toLatin1() + '=' + written + eol;
    }
    return out;
}

// `value` in quotes that the shell and .env readers take the same way;
// valueProblem() refuses the values where they differ.
QByteArray quoted(const QString &value) {
    static const QRegularExpression bare(QStringLiteral("^[A-Za-z0-9_./:@%+=,-]+$"));
    const QByteArray bytes = value.toUtf8();
    if (bare.match(value).hasMatch()) return bytes;
    const char mark = value.contains(QLatin1Char('\'')) ? '"' : '\'';
    return mark + bytes + mark;
}

Result unusable(const Place &at, const QString &why) {
    return failure("file_unusable", QStringLiteral("%1 %2").arg(at.rel, why));
}

// Whether the file as it is now can take the name. On success `contents` holds
// it, and `replaced` says whether the name is there.
Result readPlace(const Place &at, const QString &name, QByteArray *contents) {
    contents->clear();
    const Entry entry = entryOf(at.path);
    if (entry.kind == Kind::Other) return unusable(at, QStringLiteral("is a link or not a regular file"));
    if (entry.kind == Kind::Regular) {
        // A replaced file would become ours.
        if (entry.owner != ::geteuid()) return unusable(at, QStringLiteral("belongs to another user"));
        QFile f(at.path);
        if (!f.open(QIODevice::ReadOnly)) return unusable(at, QStringLiteral("cannot be read"));
        *contents = f.read(kMaxFileBytes + 1);
        if (f.error() != QFileDevice::NoError) return unusable(at, QStringLiteral("cannot be read"));
        if (contents->size() > kMaxFileBytes) return unusable(at, QStringLiteral("is over 1 MiB"));
        if (contents->contains('\0')) return unusable(at, QStringLiteral("is not a text file"));
    }
    const Edited edited = withValue(*contents, name, {});
    if (!edited.problem.isEmpty()) return unusable(at, edited.problem);
    Result ok;
    ok.replaced = edited.replaced;
    return ok;
}

// § 2.4 step 1.
Result checkPlace(const Place &at, const QString &name) {
    if (inRepository(at.folder)) {
        const std::optional<bool> held = tracked(at);
        if (!held) return gitFailed(at);
        if (*held)
            return failure("file_tracked", QStringLiteral(
                "git tracks %1, so a value saved there would go into the history").arg(at.rel));
    }
    QByteArray contents;
    return readPlace(at, name, &contents);
}

Result badRequest(const QString &file, const QString &name) {
    if (!nameOk(name)) return failure("bad_args", QStringLiteral("not a variable name"));
    if (!fileNameOk(file)) return failure("bad_args", QStringLiteral("not a .env file"));
    return {};
}

}  // namespace

bool nameOk(const QString &name) {
    static const QRegularExpression shape(QStringLiteral("\\A[A-Za-z_][A-Za-z0-9_]{0,127}\\z"));
    return shape.match(name).hasMatch();
}

bool fileNameOk(const QString &file) {
    static const QRegularExpression shape(
        QStringLiteral("\\A\\.env(?:\\.[A-Za-z0-9_-][A-Za-z0-9._-]*)?\\z"));
    static const QRegularExpression example(QStringLiteral("\\.(?:example|sample|template|dist)\\z"));
    const QString last = file.section(QLatin1Char('/'), -1);
    return shape.match(last).hasMatch() && !example.match(last).hasMatch();
}

QString oneLine(const QString &text) {
    QString out;
    const QList<uint> points = text.toUcs4();
    for (const uint cp : points) {
        const QChar::Category cat = QChar::category(char32_t(cp));
        const bool plain = cat != QChar::Other_Control && cat != QChar::Other_Format
                           && cat != QChar::Other_Surrogate && cat != QChar::Separator_Line
                           && cat != QChar::Separator_Paragraph;
        out += plain ? QString::fromUcs4(reinterpret_cast<const char32_t *>(&cp), 1) : QStringLiteral(" ");
    }
    return out.trimmed();
}

Place locate(const QString &root, const QString &file) {
    const qsizetype slash = file.lastIndexOf(QLatin1Char('/'));
    const QString folder = slash < 0 ? QStringLiteral(".") : file.left(std::max<qsizetype>(slash, 1));
    const auto check = PathValidation::validatePath(
        folder, root, QStringLiteral("request_secret"), QStringLiteral("file"));
    Place at;
    if (check.bad) {
        at.code = check.err.value(QStringLiteral("code")).toString();
        at.error = check.err.value(QStringLiteral("error")).toString();
        return at;
    }
    at.folder = QDir(root).filePath(folder);
    at.folder = QFileInfo(at.folder).canonicalFilePath();
    if (at.folder.isEmpty() || !QFileInfo(at.folder).isDir()) {
        at.code = QStringLiteral("bad_path");
        at.error = QStringLiteral("request_secret: \"file\" names a folder that does not exist");
        return at;
    }
    at.path = at.folder + QLatin1Char('/') + file.mid(slash + 1);
    at.rel = QDir(root).relativeFilePath(at.path);
    return at;
}

QString valueProblem(const QString &value) {
    const QString v = value.trimmed();
    if (v.isEmpty()) return QStringLiteral("The value is empty.");
    if (value.size() >= kMaxValueChars) return QStringLiteral("The value is too long, and may have been cut.");
    if (std::any_of(v.cbegin(), v.cend(), [](QChar c) {
            return c.category() == QChar::Other_Control || c == QChar::LineSeparator
                   || c == QChar::ParagraphSeparator;
        }))
        return QStringLiteral("The value has more than one line, or a character that cannot be saved.");
    if (v.contains(QLatin1String("\\\\")) || v.endsWith(QLatin1Char('\\')))
        return QStringLiteral("The value has two \\ together, or ends in one. "
                              "Programs disagree on how to read that, so it cannot be saved.");
    static const QRegularExpression clashes(QStringLiteral("[\"\\\\$`]"));
    if (v.contains(QLatin1Char('\'')) && v.contains(clashes))
        return QStringLiteral("The value has a ' together with one of \" \\ $ `. "
                              "Programs disagree on how to read that, so it cannot be saved.");
    return {};
}

Result check(const QString &root, const QString &file, const QString &name) {
    if (const Result bad = badRequest(file, name); !bad.code.isEmpty()) return bad;
    const Place at = locate(QFileInfo(root).canonicalFilePath(), file);
    if (!at.code.isEmpty()) return {at.code, at.error};
    return checkPlace(at, name);
}

Result store(const QString &root, const QString &file, const QString &name, const QString &value) {
    if (const Result bad = badRequest(file, name); !bad.code.isEmpty()) return bad;
    if (const QString why = valueProblem(value); !why.isEmpty()) return failure("bad_args", why);
    const QString top = QFileInfo(root).canonicalFilePath();
    const Place at = locate(top, file);
    if (!at.code.isEmpty()) return {at.code, at.error};
    if (const Result now = checkPlace(at, name); !now.code.isEmpty()) return now;
    Result ignore;
    if (inRepository(at.folder)) {
        ignore = ignoreFile(top, at);
        if (!ignore.code.isEmpty()) return ignore;
    }
    const FolderLock lock(at.folder);
    // Read again: git took its time, and the file may have changed since.
    QByteArray contents;
    Result done = readPlace(at, name, &contents);
    const Edited edited = withValue(contents, name, quoted(value.trimmed()));
    if (done.code.isEmpty()
        && (!lock.held() || !replaceFile(at.path, edited.bytes, QFileDevice::ReadOwner | QFileDevice::WriteOwner)))
        done = failure("write_failed", QStringLiteral("%1 could not be written").arg(at.rel));
    done.gitignoreAdded = ignore.gitignoreAdded;
    return done;
}

}  // namespace EnvSecret
