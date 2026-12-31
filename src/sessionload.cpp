// Inventory the instructions Claude reads before the first message.
#include "sessionload.h"

#include "configpaths.h"
#include "gitrepo.h"
#include "mcprefusal.h"
#include "pathvalidation.h"
#include "quotationcheckverb.h"
#include "secretredact.h"
#include "sessioncostverb.h"
#include "tokenusageengine.h"

#include <QDeadlineTimer>
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>
#include <unistd.h>

namespace SessionLoad {
namespace {
constexpr int kFileLimit = 4 * 1024 * 1024;
constexpr int kMemoryBytes = 25 * 1024;
constexpr int kMemoryLines = 200;
constexpr int kMaxDepth = 4;
constexpr int kMaxLine = 65536;
const QRegularExpression mark(R"(^\s*(?:[-*+]|\d+[.)]|#+)\s+)");

QString safe(QString text) {
    for (QChar &c : text)
        if (c.category() == QChar::Other_Control || c.category() == QChar::Other_Format) c = '?';
    return SecretRedact::scrub(text).text;
}

struct Counts {
    qint64 bytes = 0, lines = 0, tokens = 0;

    QJsonObject json() const {
        return {{"bytes", bytes}, {"lines", lines}, {"tokens", tokens}};
    }
};

struct Scan {
    QString startDir, home = ConfigPaths::claudeHome(), memoryDir, managedFile;
    QJsonArray files, findings;
    Counts total;
    bool truncated = false, memoryEnabled = true;
    QStringList excludes;
    QSet<QString> loaded;
    QHash<QString, QString> first;
    QDeadlineTimer deadline{5000};  // One shared five-second budget, including recursive imports.
    int remainingBytes = 16 * 1024 * 1024;
    int entries = 4096, references = 4096, lines = 100000;

    void add(const QString &path, int line, QString kind, QString message, QString severity = {}) {
        if (findings.size() >= 256) {
            truncated = true;
            return;
        }
        QJsonObject item{{"file", safe(path)}, {"kind", kind}, {"message", message}};
        if (line) item["line"] = line;
        if (!severity.isEmpty()) item["severity"] = severity;
        findings.append(item);
    }

    // The descriptor check also refuses pipes and symlinks swapped during the scan.
    QByteArray read(const QString &path, const QString &anchor, int limit = kFileLimit,
                    bool *partial = nullptr) {
        QFile file;
        if (deadline.hasExpired() || !PathValidation::openInsideProject(file, anchor, path)) {
            truncated = true;
            return {};
        }
        limit = std::min(limit, remainingBytes);
        if (file.size() > limit) {
            truncated = true;
            if (!partial || limit <= kMemoryBytes) return {};
            *partial = true;
            remainingBytes -= kMemoryBytes + 1;
            return file.read(kMemoryBytes + 1);
        }
        const auto data = file.read(limit + 1);
        remainingBytes -= int(data.size());
        if (file.error() != QFile::NoError || data.size() > limit || remainingBytes < 0) {
            truncated = true;
            return {};
        }
        return data.isEmpty() ? QByteArray("") : data;
    }

    void settings(const QString &base, const QString &name, const QString &anchor) {
        const QString path = base + '/' + name;
        if (!QFileInfo::exists(path)) return;
        const auto doc = QJsonDocument::fromJson(read(path, anchor, 256 * 1024));
        if (!doc.isObject()) truncated = true;
        const auto obj = doc.object();
        memoryEnabled = obj.value("autoMemoryEnabled").toBool(memoryEnabled);
        if (obj.contains("autoMemoryDirectory")) {
            QString dir = obj.value("autoMemoryDirectory").toString();
            if (dir.startsWith("~/")) dir.replace(0, 1, QDir::homePath());
            const QFileInfo info(QDir::cleanPath(dir));
            if (dir.size() <= 4096 && !dir.contains(QChar::Null) && info.isAbsolute()
                && info.isDir() && !info.isSymLink() && info.ownerId() == ::getuid()
                && info.canonicalFilePath() == info.absoluteFilePath())
                memoryDir = info.absoluteFilePath();
        }
        for (const auto value : obj.value("claudeMdExcludes").toArray()) {
            const QString glob = value.toString();
            if (glob.isEmpty() || glob.size() > 256 || excludes.size() >= 64) {
                truncated = true;
                break;
            }
            excludes << glob;
            // A recursive directory wildcard also matches zero directories.
            if (glob.contains("/**/")) excludes << QString(glob).replace("/**/", "/");
        }
    }

    bool excluded(const QString &path) {
        if (path == managedFile) return false;
        for (const auto &glob : excludes) {
            if (deadline.hasExpired()) { truncated = true; return true; }
            if (QuotationCheck::globMatch(glob, path)) return true;
        }
        return false;
    }

    void skippedLink(const QString &path) {
        truncated = true;
        add(path, 0, "skipped_link", "This link leads outside the project. Its size is missing from the total.");
    }

    QStringList markdown(const QString &dir, const QString &anchor) {
        QStringList todo{dir}, result;
        QSet<QString> visited;
        while (!todo.isEmpty()) {
            const QString next = todo.takeLast();
            const QString real = QFileInfo(next).canonicalFilePath();
            if (!real.isEmpty() && !PathValidation::isInsideProject(anchor, next)) {
                skippedLink(next);
                continue;
            }
            if (deadline.hasExpired() || real.isEmpty() || visited.contains(real)) {
                truncated = true;
                continue;
            }
            visited.insert(real);
            QDirIterator it(next, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
            while (it.hasNext()) {
                if (--entries < 0 || deadline.hasExpired()) {
                    truncated = true;
                    return result;
                }
                const QString path = it.next();
                const QFileInfo info = it.fileInfo();
                if (info.isSymLink() && !PathValidation::isInsideProject(anchor, path)) {
                    if (info.exists()) skippedLink(path);
                    else truncated = true;
                    continue;
                }
                if (info.isDir()) todo << path;
                else if (info.isFile() && path.endsWith(".md")) result << path;
            }
        }
        result.sort();
        return result;
    }

    void inspect(QString text, const QString &path, int line) {
        static const QRegularExpression status(
            R"(^(?:\*\*|\[)?(?:superseded|obsolete|retired|replaced)(?:\*\*|\])?(?:$|\s+by\b|\s*[:—-]))");
        static const QRegularExpression link(R"(^\[[^\]]+\]\([^)]+\)\s*(?:[:—-]\s*)?)");
        static const QRegularExpression boundary(R"((?<=[.!?])\s+)");
        static const QRegularExpression letter(R"(\p{L})");
        const bool list = mark.match(text).hasMatch() && !text.trimmed().startsWith('#');
        text = text.remove(mark).simplified().toCaseFolded();
        const auto afterLink = list ? link.match(text).capturedLength() : 0;
        if (status.match(text.mid(afterLink)).hasMatch())
            add(path, line, "replaced", "This entry says it is no longer current.");
        if (text.size() < 60) return;
        auto sentences = text.split(boundary, Qt::SkipEmptyParts);
        if (list && std::none_of(sentences.begin(), sentences.end(), [](const auto &s) { return s.size() >= 60; }))
            sentences = {text};
        bool reported = false;
        for (const auto &sentence : sentences) {
            if (sentence.size() < 60 || !letter.match(sentence).hasMatch()) continue;
            const auto earlier = first.constFind(sentence);
            if (earlier == first.cend())
                first.insert(sentence, safe(QFileInfo(path).fileName()).left(160) + " line " + QString::number(line));
            else if (!reported) {
                add(path, line, "doubled", "This repeats " + *earlier + ".");
                reported = true;
            }
        }
    }

    QString withoutCode(const QString &text);
    void analyze(const QString &path, const QString &text, int depth, const QString &anchor);
    void load(const QString &path, const QString &anchor, int depth = 0, bool rule = false);
    void memory(const QString &path);
    void count(const QString &path, const QByteArray &data, bool instruction = true) {
        const Counts size{data.size(), data.count('\n') + (!data.isEmpty() && !data.endsWith('\n')),
                          data.size() / TokenUsageEngine::kCharsPerToken};
        auto item = size.json();
        item["file"] = safe(path);
        files.append(item);
        total.bytes += size.bytes;
        total.lines += size.lines;
        total.tokens += size.tokens;
        if (!instruction) return;
        if (QString::fromUtf8(data).toUcs4().size() > 40000)
            add(path, 0, "too_long", "Claude warns about files over 40,000 characters.", "warning");
        else if (size.lines > 200)
            add(path, 0, "too_long", "Consider keeping this file under 200 lines.", "hint");
    }
};

// Preserve offsets so comment removal and findings still refer to the original file.
QString Scan::withoutCode(const QString &text) {
    static const QRegularExpression fence(R"(^\s*(`{3,}|~{3,})(.*)$)");
    static const QRegularExpression ticks(R"(`+)");
    QString block, span;
    bool blank = true, list = false, indented = false;
    QString result;
    result.reserve(text.size());
    for (const auto part : QStringView(text).tokenize(u'\n')) {
        if (--lines < 0 || deadline.hasExpired()) { truncated = true; break; }
        if (part.data() != text.constData()) result += '\n';
        QString line = part.toString();
        if (line.size() > kMaxLine) { truncated = true; result += QString(line.size(), ' '); continue; }
        if (line.trimmed().isEmpty()) {
            blank = true;
            span.clear();
            result += line;
            continue;
        }
        const bool deep = line.startsWith("    ");
        indented = deep && !list && (blank || indented);
        if (!deep) list = mark.match(line).hasMatch() && !line.trimmed().startsWith('#');
        blank = false;
        const auto match = fence.match(line);
        const QString marker = match.captured(1);
        if (!block.isEmpty()) {
            if (marker.startsWith(block) && match.captured(2).trimmed().isEmpty()) block.clear();
            result += QString(line.size(), ' ');
            continue;
        }
        if (indented || (span.isEmpty() && !marker.isEmpty()
                         && !(marker.startsWith('`') && match.captured(2).contains('`')))) {
            if (!indented) block = marker;
            result += QString(line.size(), ' ');
            continue;
        }
        auto marks = ticks.globalMatch(line);
        qsizetype begin = 0;
        while (marks.hasNext()) {
            const auto m = marks.next();
            if (span.isEmpty()) {
                span = m.captured();
                begin = m.capturedStart();
            } else if (span == m.captured()) {
                span.clear();
                std::fill(line.begin() + begin, line.begin() + m.capturedEnd(), ' ');
            }
        }
        if (!span.isEmpty()) std::fill(line.begin() + begin, line.end(), ' ');
        result += line;
    }
    return result;
}

void Scan::load(const QString &path, const QString &anchor, int depth, bool rule) {
    const QFileInfo info(path);
    if (!info.exists()) {
        if (info.isSymLink()) truncated = true;
        return;
    }
    if (files.size() >= 512 || deadline.hasExpired() || !info.isFile()) {
        truncated = true;
        return;
    }
    const QString real = info.canonicalFilePath();
    if (loaded.contains(real) || excluded(path)) return;
    if (!PathValidation::isInsideProject(anchor, path)) {
        skippedLink(path);
        return;
    }
    const auto bytes = read(path, anchor);
    if (bytes.isNull()) return;
    const QString original = QString::fromUtf8(bytes);
    if (rule) {
        static const QRegularExpression front(R"(\A---\r?\n([\s\S]*?)^---\s*$)", QRegularExpression::MultilineOption);
        static const QRegularExpression paths(R"(^[ \t]*paths\s*:)", QRegularExpression::MultilineOption);
        if (paths.match(front.match(original).captured(1)).hasMatch()) return;
    }
    loaded.insert(real);
    QString text = withoutCode(original);
    const bool strip = info.fileName() == "CLAUDE.md" || info.fileName() == "CLAUDE.local.md";
    if (strip && text.contains("<!--")) {
        QString visible;
        qsizetype start = 0;
        for (;;) {
            const auto begin = text.indexOf("<!--", start);
            if (begin < 0) break;
            const auto close = text.indexOf("-->", begin + 4);
            if (close < 0) break;
            visible += original.mid(start, begin - start);
            start = close + 3;
            // Preserve the source line numbers in the copy used for findings.
            for (auto i = begin; i < start; ++i)
                if (text.at(i) != '\n') text[i] = ' ';
        }
        visible += original.mid(start);
        count(path, visible.toUtf8());
    } else count(path, bytes);

    analyze(path, text, depth, anchor);
}

void Scan::analyze(const QString &path, const QString &text, int depth, const QString &anchor) {
    const QFileInfo info(path);
    static const QRegularExpression pathLike(R"(^(?:\.{1,2}|~)?/|\.[a-zA-Z0-9]+$)");
    static const QRegularExpression importPath(R"re((?:^|\s)@((?:\\ |[^\s"'`])+))re");
    QString item;
    bool list = false;
    int number = 0, start = 0;
    const auto flush = [&] {
        if (!item.isEmpty()) inspect(item, path, start);
        item.clear();
    };
    for (auto line : QStringView(text).tokenize(u'\n')) {
        if (deadline.hasExpired()) { truncated = true; return; }
        ++number;
        const QString prose = line.toString();
        const QString trimmed = prose.trimmed();
        const bool heading = trimmed.startsWith('#');
        const bool table = trimmed.contains('|');
        const bool marked = mark.match(prose).hasMatch();
        if (trimmed.isEmpty() || marked || table || (list && !prose.front().isSpace())) flush();
        if (trimmed.isEmpty() || table) continue;
        if (item.size() + prose.size() > kMaxLine) { truncated = true; flush(); }
        if (item.isEmpty()) {
            start = number;
            list = marked && !heading;
        } else item += ' ';
        item += prose;
        if (heading) flush();
        if (depth == kMaxDepth) continue;
        auto imports = importPath.globalMatch(prose);
        while (imports.hasNext()) {
            if (--references < 0 || deadline.hasExpired()) { truncated = true; return; }
            QString name = imports.next().captured(1).replace("\\ ", " ");
            const bool fromHome = name.startsWith("~/");
            if (fromHome) name.replace(0, 1, QDir::homePath());
            const QString target = QDir::cleanPath(info.dir().absoluteFilePath(name));
            if (target.contains(QChar::Null) || target.size() > 4096) { truncated = true; continue; }
            if (!QFileInfo(target).isFile()) {
                if (pathLike.match(name).hasMatch())
                    add(path, number, "missing_target", "The imported file does not exist.");
            } else if (QFileInfo(target).isSymLink() && !PathValidation::isInsideProject(anchor, target)) {
                skippedLink(target);
            } else if (PathValidation::isInsideProject(startDir, target))
                load(target, startDir, depth + 1);
            else if (PathValidation::isInsideProject(home, target))
                load(target, home, depth + 1);
            else {
                // Outside the checkout and Claude config, only an explicitly named
                // guide under its importing ancestor or ~/ may be read.
                const QString base = fromHome ? QDir::homePath() : anchor;
                if ((fromHome || anchor != startDir) && target.endsWith(".md")
                    && target.startsWith(base + '/') && QFileInfo(target).canonicalFilePath() == target)
                    load(target, base, depth + 1);
                else truncated = true;
            }
        }
    }
    flush();
}

void Scan::memory(const QString &path) {
    const QString dir = QFileInfo(path).absolutePath();
    if (!QFileInfo(dir).isDir() || excluded(path)) return;
    if (dir != memoryDir && !PathValidation::isInsideProject(home, dir)) { skippedLink(dir); return; }
    const auto topics = markdown(dir, dir);
    QSet<QString> listed{path};
    QSet<QString> queued{path};
    QStringList indexes;
    if (QFileInfo::exists(path)) indexes << path;
    static const QRegularExpression link(R"(\[([^\[\]\n]*)\]\(([^()\n]+)\))");
    static const QRegularExpression title(R"(\s+(?:"[^"]*"|'[^']*')\s*$)");
    static const QRegularExpression mention(R"((?<![\w./-])([\w./-]+\.md)\b)");
    while (!indexes.isEmpty()) {
        const QString index = indexes.takeLast();
        bool partial = false;
        const QByteArray all = read(index, dir, kFileLimit, index == path ? &partial : nullptr);
        if (all.isNull()) return;
        if (index == path) {
            QByteArray prefix = all.left(kMemoryBytes);
            qsizetype end = -1;
            for (int i = 0; i < kMemoryLines; ++i) {
                end = prefix.indexOf('\n', end + 1);
                if (end < 0) break;
            }
            if (end >= 0) prefix.truncate(end + 1);
            if (prefix.size() < all.size()) {
                const int lost = int(prefix.count('\n')) + 1;
                add(path, lost, "cut_off", QString("Claude drops the rest of memory from line %1.").arg(lost));
            }
            count(path, prefix, false);
            analyze(path, withoutCode(QString::fromUtf8(prefix)), kMaxDepth, dir);
            if (partial) return;  // The unread lines could name any of the topics.
        }
        int number = 0;
        const QDir base = QFileInfo(index).dir();
        const QString text = withoutCode(QString::fromUtf8(all));
        if (lines < 0 || deadline.hasExpired()) { truncated = true; return; }
        for (auto line : QStringView(text).tokenize(u'\n')) {
            ++number;
            const QString prose = line.toString();
            auto mentions = mention.globalMatch(prose);
            while (mentions.hasNext()) {
                if (--references < 0 || deadline.hasExpired()) { truncated = true; return; }
                listed.insert(QDir::cleanPath(base.absoluteFilePath(mentions.next().captured(1))));
            }
            auto links = link.globalMatch(prose);
            while (links.hasNext()) {
                if (--references < 0 || deadline.hasExpired()) { truncated = true; return; }
                const auto match = links.next();
                const QUrl url(match.captured(2).trimmed().remove(title));
                if (!url.isRelative() || url.path().isEmpty() || !url.host().isEmpty()) continue;
                const QString target = QDir::cleanPath(base.absoluteFilePath(url.path()));
                if (target.contains(QChar::Null) || target.size() > 4096) { truncated = true; continue; }
                listed.insert(target);
                const QFileInfo info(target);
                if (!info.exists()) {
                    if (index == path)
                        add(path, number, "missing_target", "The linked memory file does not exist.");
                } else if (info.isFile() && target.startsWith(dir + '/') && target.endsWith(".md")
                           && !queued.contains(target) && PathValidation::isInsideProject(dir, target)) {
                    queued.insert(target);
                    indexes << target;
                }
            }
        }
    }
    for (const auto &topic : topics)
        if (!listed.contains(topic)) add(topic, 0, "not_listed", "No memory index names this file.");
}
}  // namespace

QJsonObject run(const QString &cwd, const QString &managedDir) {
    Scan scan;
    if (cwd.isEmpty() || PathValidation::canonicalCallerDir(cwd, &scan.startDir) != PathValidation::CallerDir::Ok)
        return mcp::refusal("no_project", "Choose an existing project folder.");
    const QString startDir = scan.startDir;
    const QString git = GitRepo::rootOf(startDir);
    const QString top = git.isEmpty() ? startDir : git;
    scan.managedFile = managedDir + "/CLAUDE.md";
    scan.settings(scan.home, "settings.json", scan.home);
    const auto projectSettings = [&](const QString &folder) {
        scan.settings(folder + "/.claude", "settings.json", folder);
        scan.settings(folder + "/.claude", "settings.local.json", folder);
    };
    projectSettings(top);
    if (startDir != top) projectSettings(startDir);
    scan.settings(managedDir, "managed-settings.json", managedDir);
    scan.load(scan.managedFile, managedDir);
    const QString userFile = scan.home + "/CLAUDE.md";
    scan.load(userFile, scan.home);
    QStringList folders;
    for (QDir dir(startDir); !dir.isRoot(); ) {
        if (folders.size() >= 128) { scan.truncated = true; break; }
        folders.prepend(dir.absolutePath());
        if (!dir.cdUp()) break;
    }
    const auto rules = [&](const QString &base, const QString &anchor) {
        const QString dir = base + "/rules";
        if (QFileInfo(dir).isSymLink() && !QFileInfo(dir).exists()) scan.truncated = true;
        if (QFileInfo(dir).isDir())
            for (const auto &path : scan.markdown(dir, anchor))
                scan.load(path, anchor, 0, true);
    };
    // Decide the fallback before interleaving each folder's rules with its instructions.
    QHash<QString, QStringList> instructions;
    QString fallback;
    for (const auto &folder : folders) {
        for (const auto name : {"/CLAUDE.md", "/.claude/CLAUDE.md", "/CLAUDE.local.md"}) {
            const QString path = folder + name;
            if (path != userFile && QFileInfo(path).isFile()) instructions[folder] << path;
        }
        if ((folder == top || folder.startsWith(top + '/')) && QFileInfo(folder + "/AGENTS.md").isFile())
            fallback = folder;
    }
    if (instructions.isEmpty() && !fallback.isEmpty()) instructions[fallback] << fallback + "/AGENTS.md";
    bool inRepo = false;
    for (const auto &folder : folders) {
        for (const auto &path : instructions.value(folder)) {
            if (folder != startDir && QFileInfo(path).canonicalFilePath() != path)
                scan.skippedLink(path);
            else
                scan.load(path, folder);
        }
        if (folder == top) {
            inRepo = true;
            rules(scan.home, scan.home);
        }
        if (inRepo && folder + "/.claude" != scan.home) rules(folder + "/.claude", folder);
    }
    if (scan.memoryEnabled) {
        const QString main = GitRepo::linkedMainCheckout(top);
        scan.memory(scan.memoryDir.isEmpty()
            ? ConfigPaths::claudeProjectMemory(SessionCost::folderNameFor(main.isEmpty() ? top : main))
            : scan.memoryDir + "/MEMORY.md");
    }
    return {{"ok", true}, {"files", scan.files}, {"total", scan.total.json()}, {"findings", scan.findings},
            {"truncated", scan.truncated},
            {"note", "Tool schemas and the skill list are not files. Open the Context window for Claude Code’s own figures."}};
}

QString summary(const QJsonObject &report) {
    if (!report.value("ok").toBool()) return "<br>Could not read the project folder.";
    const auto link = [](const QJsonObject &row) {
        const QString file = row.value("file").toString();
        return QString("<a href=\"%1\">%2</a>").arg(
            QUrl::fromLocalFile(file).toString(QUrl::FullyEncoded).toHtmlEscaped(),
            QFileInfo(file).fileName().toHtmlEscaped());
    };
    const auto tokens = [](const QJsonObject &row) { return row.value("tokens").toInt(); };
    QList<QJsonObject> files;
    for (const auto row : report.value("files").toArray()) files << row.toObject();
    std::stable_sort(files.begin(), files.end(), [&](const auto &a, const auto &b) {
        return tokens(a) > tokens(b);
    });
    QString html = QString("<br><br><b>Loaded at the start of every chat</b><br>About %1 tokens in %2 files.")
                       .arg(tokens(report.value("total").toObject())).arg(files.size());
    for (const auto &row : files.mid(0, 5))
        html += QString("<br>%1 · %2 tokens").arg(link(row), QString::number(tokens(row)));
    const auto findings = report.value("findings").toArray();
    for (const auto value : findings) {
        const auto row = value.toObject();
        html += "<br>" + link(row);
        if (row.contains("line")) html += QString(" line %1").arg(row.value("line").toInt());
        html += " — " + row.value("message").toString().toHtmlEscaped();
    }
    if (report.value("truncated").toBool()) html += "<br>Some files or checks were skipped.";
    else if (findings.isEmpty()) html += "<br>No issues found.";
    return html;
}
}  // namespace SessionLoad
