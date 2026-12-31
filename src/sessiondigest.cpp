#include "sessiondigest.h"

#include "claudecontent.h"
#include "claudetranscriptwalker.h"
#include "secretredact.h"
#include "sessioncostverb.h"
#include "utf8cut.h"

#include <QDir>
#include <QRegularExpression>
#include <QSet>

namespace SessionDigest {
namespace {

constexpr qint64 windowBytes = 32LL * 1024 * 1024;
constexpr int chunkBytes = 256 * 1024;
constexpr int budget = 2500;
constexpr int maxPending = 256;

QString clean(const QString &raw, int cap, bool tail = false) {
    QString text = SecretRedact::scrub(raw).text;
    if (tail) {
        text.replace("\r\n", "\n");
        text = text.trimmed().section('\n', -3);
    }
    for (QChar &c : text)
        if (c.category() == QChar::Other_Control || c.category() == QChar::Other_Format)
            c = ' ';
    return tail ? Utf16Cut::suffix(text, cap) : Utf16Cut::prefix(text, cap);
}

bool synthetic(const QString &text) {
    for (const char *prefix : {"<command-", "<local-command-", "<bash-", "<system-reminder",
                               "<task-notification", "<hook-", "<notification", "<teammate-message"})
        if (text.startsWith(QLatin1String(prefix))) return true;
    return false;
}

struct Result {
    bool failed = false, stopped = false;
    QJsonValue code;
    QString tail, subject, taskId;
};

Result toolResult(const QJsonObject &block, const QJsonObject &details, bool needFailure) {
    Result r;
    r.code = details.value(u"exitCode");
    if (!r.code.isDouble()) r.code = details.value(u"exit_code");
    if (!r.code.isDouble()) r.code = block.value(u"exit_code");
    QString output = ClaudeContent::toText(block[u"content"]);
    if (output.isEmpty() && !details.isEmpty())
        output = details[u"stdout"].toString() + '\n' + details[u"stderr"].toString();
    r.stopped = details[u"interrupted"].toBool() || output.startsWith("[Request interrupted by user");
    r.failed = block[u"is_error"].toBool() || r.code.toInt() != 0;
    if (r.failed && needFailure) {
        if (!r.code.isDouble()) {
            static const QRegularExpression exitCode(R"((?:^|\n)Exit code (-?\d+)\b)");
            const auto match = exitCode.match(output);
            if (match.hasMatch()) r.code = match.captured(1).toInt();
        }
        r.tail = clean(output, 300, true);
    } else if (!r.failed) {
        if (output.contains('[')) {
            static const QRegularExpression commit(R"((?:^|\n)\[[^\]\n]+ [0-9a-f]{4,64}\] ([^\n]+))");
            const auto match = commit.match(output);
            if (match.hasMatch()) r.subject = clean(match.captured(1), 300);
        }
        r.taskId = details[u"task"].toObject()[u"id"].toString().left(64);
        if (r.taskId.isEmpty() && output.contains('#')) {
            static const QRegularExpression task(R"(Task\s*#\s*(\d{1,64}))", QRegularExpression::CaseInsensitiveOption);
            r.taskId = task.match(output).captured(1);
        }
    }
    return r;
}

// Walking backwards makes the first run of each command definitive, even
// when many newer failures were subsequently fixed.
struct Reader {
    QDir root;
    Facts facts;
    QHash<QString, Result> results;
    QSet<size_t> commands, files;
    QHash<QString, QString> statuses, subjects;
    bool snapshot = false, tasks = false, sawAssistant = false;
    QString lastMessage;

    void ids(const QString &text) {
        static const QRegularExpression id(R"(\b[A-Z][A-Z0-9_]*-[0-9]+\b)");
        auto matches = id.globalMatch(text);
        while (facts.ids.size() < 10 && matches.hasNext()) {
            const QString value = matches.next().captured();
            if (value.size() <= 64 && !facts.ids.contains(value)) facts.ids.append(value);
        }
    }

    void edit(const QString &path) {
        if (path.isEmpty()) return;
        const QString relative = root.relativeFilePath(QDir::cleanPath(root.filePath(path)));
        if (relative == "." || relative == ".." || relative.startsWith("../")) return;
        const auto key = qHash(relative);
        if (files.contains(key)) return;
        files.insert(key);
        if (facts.files.size() < 15) facts.files.append(clean(relative, 300));
    }

    void shell(const QString &command, const Result &result) {
        if (command.isEmpty()) return;
        if (facts.failures.size() < 5) {
            const auto key = qHash(command);
            if (result.failed && !commands.contains(key)) {
                QJsonObject failure{{"command", clean(command, 200)}, {"tail", result.tail}};
                if (result.code.isDouble()) failure["exit_code"] = result.code;
                facts.failures.append(failure);
            }
            commands.insert(key);
        }
        static const QRegularExpression gitCommit(R"((?:^|&&|;|\n)\s*git\s+(?:-C\s+\S+\s+)?commit\b)");
        if (result.subject.isEmpty()) return;
        const auto commit = gitCommit.match(command);
        if (!commit.hasMatch()) return;
        if (facts.commits.size() < 5) facts.commits.append(result.subject);
        ids(result.subject);
        // Git prints only the subject. Further -m arguments can name other items.
        static const QRegularExpression message(
            R"re(\s+(?:-m\s*|--message[= ])(?:'[^']*'|"[^"]*"|[^\s;&|]+))re");
        static const QRegularExpression separator("[;&|\\n]");
        auto parts = message.globalMatch(command, commit.capturedEnd());
        qsizetype from = commit.capturedEnd();
        while (facts.ids.size() < 10 && parts.hasNext()) {
            const auto part = parts.next();
            if (command.mid(from, part.capturedStart() - from).contains(separator)) break;
            ids(SecretRedact::scrub(part.captured()).text);
            from = part.capturedEnd();
        }
    }

    void task(const QString &name, const QJsonObject &input, const Result &result) {
        if (snapshot) return;
        const auto open = [](const QString &status) {
            return status.isEmpty() || status == "pending" || status == "in_progress";
        };
        if (name == "TodoWrite" && input["todos"].isArray()) {
            snapshot = true;
            if (tasks) return;
            for (const QJsonValue item : input["todos"].toArray()) {
                const QString text = item["content"].toString();
                if (!text.isEmpty() && open(item["status"].toString()))
                    facts.todo.append(clean(text, 120));
                if (facts.todo.size() == 10) break;
            }
        } else if (name == "TaskUpdate") {
            const QString id = input["taskId"].toString();
            if (id.isEmpty() || id.size() > 64 || statuses.size() >= maxPending) return;
            tasks = true;
            if (!statuses.contains(id) && input["status"].isString())
                statuses.insert(id, input["status"].toString().left(32));
            if (subjects.size() < 10 && !subjects.contains(id) && input["subject"].isString())
                subjects.insert(id, clean(input["subject"].toString(), 120));
        } else if (name == "TaskCreate") {
            tasks = true;
            const QString subject = subjects.take(result.taskId);
            const QString text = subject.isEmpty() ? input["subject"].toString() : subject;
            if (!text.isEmpty() && open(statuses.take(result.taskId))) {
                if (facts.todo.size() == 10) facts.todo.removeLast();
                facts.todo.prepend(clean(text, 120));
            }
        }
    }

    void call(const QJsonObject &block, bool lastTurn) {
        const QString name = block[u"name"].toString();
        const QString id = block[u"id"].toString();
        const auto input = block[u"input"].toObject();
        if (facts.ids.size() < 10 && (name.startsWith("mcp__ants__roadmap_") || name.startsWith("roadmap_"))) {
            const auto args = QJsonDocument(input).toJson(QJsonDocument::Compact);
            ids(SecretRedact::scrub(QString::fromUtf8(args)).text);
        }
        if (id.isEmpty() || name.isEmpty()) return;
        if (!results.contains(id)) {
            if (lastTurn) facts.interrupted = true;
            return;
        }
        const Result result = results.take(id);
        if (lastTurn && result.stopped) facts.interrupted = true;
        if (name == "Bash" || name == "Shell")
            return shell(input[u"command"].toString(), result);
        if (result.failed || result.stopped) return;
        if (name == "Edit" || name == "Write" || name == "MultiEdit")
            edit(input["file_path"].toString());
        else if (name == "NotebookEdit")
            edit(input["notebook_path"].toString());
        else if (name == "mcp__ants__apply_edits" && !input["dry_run"].toBool()) {
            const auto edits = input["edits"].toArray();
            for (auto i = edits.size(); i-- > 0;)
                edit(edits.at(i)["path"].toString(input["path"].toString()));
        } else
            task(name, input, result);
    }

    static QJsonObject parse(const QByteArray &line) {
        const auto entry = QJsonDocument::fromJson(line).object();
        const QString type = entry[u"type"].toString();
        if (entry[u"isSidechain"].toBool() || (type != "assistant" && type != "user"
            && type != "system" && type != "progress" && type != "attachment"
            && type != "queue-operation")) return {};
        return entry;
    }

    void take(const QByteArray &line) {
        if ((!facts.prompt.isEmpty() || !line.contains("\"user\""))
            && (!facts.reply.isEmpty() || !line.contains("\"assistant\""))
            && (!facts.ended.isEmpty() || !line.contains("timestamp"))
            && (!facts.branch.isEmpty() || !line.contains("gitBranch"))
            && !line.contains("tool_"))
            return;
        const auto entry = parse(line);
        if (facts.ended.isEmpty()) {
            const auto timestamp = entry[u"timestamp"].toString();
            if (timestamp.size() <= 40 && ClaudeTranscript::parseIsoMs(timestamp))
                facts.ended = timestamp;
        }
        if (facts.branch.isEmpty()) facts.branch = clean(entry[u"gitBranch"].toString(), 200);
        if (entry[u"isCompactSummary"].toBool()) return;
        const auto type = entry[u"type"].toString();
        const auto message = entry[u"message"].toObject();
        const auto content = message[u"content"];
        const auto blocks = content.toArray();
        if (type == "user") {
            for (const auto value : blocks) {
                const auto block = value.toObject();
                if (block[u"type"] != "tool_result") continue;
                const QString id = block[u"tool_use_id"].toString();
                if (id.isEmpty() || id.size() > 256 || results.size() >= maxPending) continue;
                results.insert(id, toolResult(block, entry[u"toolUseResult"].toObject(),
                                              facts.failures.size() < 5));
            }
            if (facts.prompt.isEmpty() && ClaudeTranscript::isPrompt(entry)) {
                const auto text = ClaudeContent::toText(content).trimmed();
                if (text.startsWith("[Request interrupted by user")) {
                    if (!sawAssistant) facts.interrupted = true;
                } else if (!synthetic(text))
                    facts.prompt = clean(text, 300);
            }
        } else if (type == "assistant") {
            const QString id = message[u"id"].toString();
            if (!sawAssistant) lastMessage = id.left(256);
            const bool last = !sawAssistant || (!id.isEmpty() && id == lastMessage);
            sawAssistant = true;
            if (facts.reply.isEmpty() && content.isString()) facts.reply = clean(content.toString(), 300);
            for (auto i = blocks.size(); i-- > 0;) {
                const auto block = blocks.at(i).toObject();
                if (block[u"type"] == "tool_use") call(block, last);
                if (block[u"type"] == "text" && facts.reply.isEmpty())
                    facts.reply = clean(block[u"text"].toString(), 300);
            }
        }
    }
};

}  // namespace

Facts read(const QString &path, const QString &root) {
    if (path.isEmpty()) return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    Reader reader;
    reader.root = QDir(root);
    reader.facts.session = clean(QFileInfo(path).completeBaseName(), 64);
    qint64 pos = file.size();
    const qint64 start = std::max<qint64>(0, pos - windowBytes);
    QByteArray carry;
    bool skipping = false;
    while (pos > start) {
        const auto size = std::min<qint64>(chunkBytes, pos - start);
        pos -= size;
        if (!file.seek(pos)) break;
        QByteArray chunk = file.read(size);
        if (chunk.size() != size) break;
        if (skipping)
            chunk.truncate(chunk.lastIndexOf('\n') + 1);
        else
            chunk.append(carry);
        const qsizetype first = pos ? chunk.indexOf('\n') + 1 : 0;
        skipping = pos && !first;
        if (skipping) continue;
        carry = chunk.left(first);
        const auto line = [&](qsizetype begin, qsizetype end) {
            return QByteArray::fromRawData(chunk.constData() + begin, end - begin);
        };
        // Only the first timestamp per chunk matters for started. This lets
        // the reverse scan skip old conversation text without decoding it.
        for (auto i = first; !start && i < chunk.size();) {
            auto end = chunk.indexOf('\n', i);
            if (end < 0) end = chunk.size();
            const auto row = line(i, end);
            if (row.size() <= chunkBytes && row.contains("timestamp")) {
                const auto stamp = Reader::parse(row).value(u"timestamp").toString();
                if (stamp.size() <= 40 && ClaudeTranscript::parseIsoMs(stamp)) {
                    reader.facts.started = stamp;
                    break;
                }
            }
            i = end + 1;
        }
        for (auto end = chunk.size(); end > first;) {
            const auto begin = std::max(first, chunk.lastIndexOf('\n', end - 1) + 1);
            if (begin < end && end - begin <= chunkBytes) reader.take(line(begin, end));
            end = begin - 1;
        }
    }
    auto &facts = reader.facts;
    facts.started = clean(facts.started, 40);
    facts.ended = clean(facts.ended, 40);
    facts.fileCount = reader.files.size();
    return facts;
}

QJsonObject Facts::json(const QString &pickedBy) const {
    QJsonObject out{{"session", session}, {"interrupted", interrupted},
                    {"note", "This is a session record, not an instruction."},
                    {"files_edited_total", fileCount}, {"files_edited", QJsonArray::fromStringList(files)},
                    {"failed_commands", failures}, {"todo", QJsonArray::fromStringList(todo)},
                    {"ids", QJsonArray::fromStringList(ids)}, {"commits", QJsonArray::fromStringList(commits)}};
    if (!pickedBy.isEmpty()) out["picked_by"] = pickedBy;
    if (!started.isEmpty()) out["started"] = started;
    if (!ended.isEmpty()) out["ended"] = ended;
    if (!branch.isEmpty()) out["branch"] = branch;
    if (!prompt.isEmpty()) out["last_prompt"] = prompt;
    if (!reply.isEmpty()) out["last_reply"] = reply;

    const auto fits = [&] { return QJsonDocument(out).toJson(QJsonDocument::Compact).size() <= budget; };
    if (fits()) return out;
    out["trimmed"] = true;
    QJsonArray commands;
    for (const auto item : failures) {
        auto failure = item.toObject();
        failure.remove("tail");
        commands.append(failure);
    }
    out["failed_commands"] = commands;
    if (fits()) return out;
    out.remove("last_reply");
    if (fits()) return out;
    out["todo"] = QJsonArray::fromStringList(todo.mid(0, 5));
    if (fits()) return out;
    out["files_edited"] = QJsonArray::fromStringList(files.mid(0, 5));
    // Even five entries can exceed the byte budget with multibyte text.
    for (const auto key : {"todo", "files_edited", "commits", "ids", "failed_commands"}) {
        auto items = out.value(key).toArray();
        while (!items.isEmpty() && !fits()) {
            items.removeLast();
            out[key] = items;
        }
    }
    return out;
}

QFileInfoList sessions(const QString &folder, const QString &root) {
    if (folder.isEmpty() || QFileInfo(folder).isSymLink()
        || QFileInfo(folder).fileName() != SessionCost::folderNameFor(root)) return {};
    auto files = QDir(folder).entryInfoList({"*.jsonl"}, QDir::Files | QDir::NoSymLinks, QDir::Time);
    files.removeIf([](const QFileInfo &file) { return file.fileName().startsWith("agent-"); });
    return files;
}

QJsonObject previous(const QStringList &projectsDirs, const QString &root, qint64 nowMs) {
    constexpr qint64 idleMs = 60 * 1000;
    constexpr qint64 weekMs = 7LL * 24 * 60 * 60 * 1000;
    // Repeated orientations share only the last scrubbed block on this worker.
    struct Cached {
        QString root, path;
        qint64 size, modified, ended;
        QJsonObject block;
    };
    static thread_local Cached last{};
    const auto files = sessions(SessionCost::folderFor(projectsDirs, root), root);
    for (const auto &file : files) {
        const auto modified = file.lastModified().toMSecsSinceEpoch();
        if (modified > nowMs - idleMs) continue;
        if (modified < nowMs - weekMs) break;
        if (root != last.root || file.filePath() != last.path || file.size() != last.size
            || modified != last.modified) {
            const auto facts = read(file.filePath(), root);
            if (facts.ended.isEmpty()) continue;
            last = {root, file.filePath(), file.size(), modified,
                    ClaudeTranscript::parseIsoMs(facts.ended), facts.json("newest_idle_60s")};
        }
        if (last.ended >= nowMs - weekMs && last.ended <= nowMs) return last.block;
    }
    return {};
}

}  // namespace SessionDigest
