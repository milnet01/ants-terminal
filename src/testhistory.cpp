#include "testhistory.h"

#include "gitwrap.h"
#include "privatejsoncache.h"
#include "secretredact.h"
#include "testrunners.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDir>
#include <QJsonArray>
#include <QLockFile>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace TestHistory {
namespace {
using TestResCache::ParsedTests;
constexpr int kMaxRuns = 200;
constexpr int kMaxBytes = 4 * 1024 * 1024;
constexpr int kMaxUntracked = 2000;
constexpr int kInputBytes = 64 * 1024 * 1024;
constexpr int kListLimit = 50;
constexpr int kMaxChanges = 40;
constexpr int kMaxBreaks = 50;
constexpr int kMaxFiles = 500;
constexpr int kTestsPerFile = 20;
constexpr qint64 kLifetimeMs = 180LL * 24 * 60 * 60 * 1000;

QString path(const QString &root) {
    return PrivateJsonCache::dir(root) + "/test-history.json";
}

struct Run {
    qint64 when;
    QString runner, code;
    QStringList passed, failed;
};

QList<Run> load(const QString &root, QJsonObject *links = nullptr) {
    if (root.isEmpty() || !QFileInfo(path(root)).isFile()) return {};
    const auto doc = PrivateJsonCache::read(path(root), kMaxBytes);
    if (!doc || doc->value("version").toInt() != 1 || !doc->value("names").isArray())
        return {};
    const auto rows = doc->value("runs").toArray();
    if (rows.size() > kMaxRuns) return {};
    QStringList names;
    QSet<QString> unique;
    for (const auto &value : doc->value("names").toArray()) {
        const auto name = value.toString();
        if (name.isEmpty() || unique.contains(name)) return {};
        unique.insert(name);
        names.append(name);
    }
    static const QRegularExpression digest(QStringLiteral(R"(\A[0-9a-f]{64}\z)"));
    QList<Run> runs;
    for (const auto &row : rows) {
        const auto obj = row.toObject();
        Run run{obj.value("when").toInteger(), obj.value("runner").toString(),
                obj.value("code").toString(), {}, {}};
        if (run.when <= 0 || !TestRunners::fromName(run.runner) || !obj.value("code").isString()
            || (!run.code.isEmpty() && !digest.match(run.code).hasMatch())) return {};
        QSet<int> seen;
        auto decode = [&](QJsonValue ids, QStringList &out, int limit) {
            if (!ids.isArray() || ids.toArray().size() > limit) return false;
            for (const auto &v : ids.toArray()) {
                const int id = v.toInt(-1);
                if (id < 0 || id >= names.size() || seen.contains(id)) return false;
                seen.insert(id);
                out.append(names.at(id));
            }
            return true;
        };
        if (!decode(obj.value("passed"), run.passed, ParsedTests::kMaxPassedNames)
            || !decode(obj.value("failed"), run.failed, TestResCache::kMaxFailures)) return {};
        if (obj.contains("extra_failures")
            && !decode(obj.value("extra_failures"), run.failed, ParsedTests::kMaxPassedNames)) return {};
        runs.append(run);
    }
    if (links) *links = doc->value("links").toObject();
    return runs;
}

// Rebuild the table for the retained suffix so expired names cost nothing.
QJsonObject encode(const QList<Run> &runs, int start) {
    QJsonArray names, rows;
    QHash<QString, int> ids;
    auto encodeNames = [&](const QStringList &list) {
        QJsonArray result;
        for (const auto &name : list) {
            if (!ids.contains(name)) {
                ids.insert(name, names.size());
                names.append(name);
            }
            result.append(ids.value(name));
        }
        return result;
    };
    for (int i = start; i < runs.size(); ++i) {
        const auto &r = runs.at(i);
        QJsonObject row{{"when", r.when}, {"runner", r.runner}, {"code", r.code},
                        {"passed", encodeNames(r.passed)},
                        {"failed", encodeNames(r.failed.mid(0, TestResCache::kMaxFailures))}};
        if (r.failed.size() > TestResCache::kMaxFailures)
            row["extra_failures"] = encodeNames(r.failed.mid(TestResCache::kMaxFailures));
        rows.append(row);
    }
    return {{"version", 1}, {"names", names}, {"runs", rows}};
}

struct Counts {
    int passed = 0;
    int failed = 0;
    int last = -1;
};

using Group = std::pair<QString, QString>;
using Results = QHash<Group, QHash<QString, Counts>>;

// Only failures need counters, even when each run names thousands of passes.
Results counts(const QList<Run> &runs) {
    Results results;
    for (const auto &r : runs) {
        if (r.code.isEmpty()) continue;
        auto &group = results[{r.runner, r.code}];
        for (const auto &name : r.failed) ++group[name].failed;
    }
    for (int i = 0; i < runs.size(); ++i) {
        const auto &r = runs.at(i);
        if (r.code.isEmpty()) continue;
        auto &group = results[{r.runner, r.code}];
        for (const auto &name : r.failed) group[name].last = i;
        for (const auto &name : r.passed) {
            auto it = group.find(name);
            if (it == group.end()) continue;
            ++it->passed;
            it->last = i;
        }
    }
    return results;
}

void prune(QJsonObject &links, qint64 now, const QSet<QString> &flaky = {},
           const QString &fullPrefix = {}, const QSet<QString> &seen = {}) {
    QMultiMap<qint64, QString> files;
    for (const auto &file : links.keys()) {
        auto tests = links.value(file).toObject();
        QMultiMap<qint64, QString> ages;
        for (const auto &key : tests.keys()) {
            const auto link = tests.value(key).toObject();
            const auto last = link.value("last_ms").toInteger();
            const auto sep = key.indexOf(':');
            if (flaky.contains(key)
                || (!fullPrefix.isEmpty() && key.startsWith(fullPrefix) && !seen.contains(key.mid(sep + 1)))
                || last < now - kLifetimeMs || last > now || link.value("times").toInt() <= 0
                || sep <= 0 || sep == key.size() - 1 || !TestRunners::fromName(key.left(sep)))
                tests.remove(key);
            else
                ages.insert(last, key);
        }
        if (ages.isEmpty()) {
            links.remove(file);
            continue;
        }
        files.insert(ages.lastKey(), file);
        while (ages.size() > kTestsPerFile) {
            tests.remove(ages.first());
            ages.erase(ages.begin());
        }
        links[file] = tests;
    }
    while (files.size() > kMaxFiles) {
        links.remove(files.first());
        files.erase(files.begin());
    }
}

void learn(QJsonObject &links, const QList<Run> &runs, const QStringList &changed,
           const QSet<QString> &flaky) {
    const auto &run = runs.last();
    if (run.code.isEmpty() || run.failed.isEmpty() || changed.isEmpty() || changed.size() > kMaxChanges)
        return;
    QSet<QString> pending(run.failed.begin(), run.failed.end()), broke;
    for (auto it = runs.crbegin() + 1; it != runs.crend() && !pending.isEmpty(); ++it) {
        if (it->runner != run.runner) continue;
        for (const auto &name : it->failed) pending.remove(name);
        for (const auto &name : it->passed)
            if (pending.remove(name) && !it->code.isEmpty()) broke.insert(name);
    }
    broke.removeIf([&](const QString &name) { return flaky.contains(run.runner + ':' + name); });
    if (broke.isEmpty() || broke.size() > kMaxBreaks) return;
    for (const auto &file : changed) {
        auto tests = links.value(file).toObject();
        for (const auto &name : std::as_const(broke)) {
            const auto key = run.runner + ':' + name;
            const auto previous = tests.value(key).toObject();
            const auto last = previous.value("last_ms").toInteger();
            const qint64 times = last >= run.when - kLifetimeMs && last <= run.when
                ? previous.value("times").toInt() : 0;
            tests[key] = QJsonObject{{"times", times + 1}, {"last_ms", run.when}};
        }
        links[file] = tests;
    }
}
}  // namespace

QString replyText(const QString &value) {
    QString text = SecretRedact::scrub(SecretRedact::stripUrlCredentials(value)).text;
    for (auto &ch : text)
        if (ch.category() == QChar::Other_Control) ch = '?';
    return text;
}

QString recordFingerprint(const QString &root, const ParsedTests &tests,
                          const QString &output, QStringList *changed) {
    if (tests.finishedAtMs <= 0) return {};
    // The other runners compile or load the code they test. Ctest runs existing binaries.
    if (tests.runner != u"ctest") return fingerprint(root, tests.finishedAtMs, {}, changed);
    static const QRegularExpression header(QStringLiteral(
        R"(\A(?:Test project |Internal ctest changing into directory: )([^\r\n]+))"));
    const QString buildDir = header.match(output).captured(1);
    if (!QDir::isAbsolutePath(buildDir) || buildDir.contains(QChar::Null)) return {};
    return fingerprint(root, tests.finishedAtMs, buildDir, changed);
}

QString fingerprint(const QString &root, qint64 finishedAtMs, const QString &buildDir,
                    QStringList *changed) {
    if (root.isEmpty() || finishedAtMs < 0 || finishedAtMs > QDateTime::currentMSecsSinceEpoch())
        return {};
    QDeadlineTimer deadline(GitWrap::kWallBudgetMs);
    auto git = [&](const QStringList &args, QByteArray &out) {
        if (deadline.hasExpired()) return false;
        const auto r = GitWrap::runWithin(root, args, kInputBytes, deadline.remainingTime(), true);
        out = r.stdoutBytes;
        return r.started && !r.timedOut && !r.crashed && !r.stdoutTruncated && r.exitCode == 0;
    };
    QByteArray head, diff, files;
    QStringList diffArgs{"diff", "--binary", "--patch"};
    if (changed) diffArgs << "--numstat" << "-z";
    diffArgs << "HEAD" << "--";
    if (!git({"rev-parse", "--show-prefix", "HEAD"}, head) || !head.startsWith('\n')
        || !git(diffArgs, diff)
        || !git({"ls-files", "-z", "--others", "--exclude-standard",
                 "--exclude=/.audit_cache/"}, files)
        || files.count('\0') > kMaxUntracked) return {};

    // Keep hashing the original patch. Git prefixes it with NUL-delimited
    // file statistics, including the destination path for a rename.
    if (changed) {
        changed->clear();
        const auto boundary = diff.indexOf(QByteArray("\0\0", 2));
        const auto start = boundary < 0 ? diff.lastIndexOf('\0') + 1 : boundary + 2;
        for (const auto &row : GitWrap::parseNumstatZ(diff.left(start)))
            changed->append(row.path);
        diff.remove(0, start);
    }
    const QDir dir(root);
    auto recent = [&](const QFileInfo &file) {
        return finishedAtMs && (file.lastModified().toMSecsSinceEpoch() > finishedAtMs
                                || file.metadataChangeTime().toMSecsSinceEpoch() > finishedAtMs);
    };
    if (finishedAtMs) {
        // A revert can leave a clean diff. Check even unchanged tracked files.
        QByteArray tracked, log;
        if (!git({"ls-files", "-z", "--cached"}, tracked)
            || !git({"rev-parse", "--git-path", "logs/HEAD"}, log)
            || recent(QFileInfo(dir, QFile::decodeName(log.trimmed())))
            || diff.contains("\ndeleted file mode ")) return {};
        for (qsizetype start = 0; start < tracked.size();) {
            const auto end = tracked.indexOf('\0', start);
            if (end < 0) return {};
            const auto raw = tracked.mid(start, end - start);
            const auto name = QFile::decodeName(raw);
            if (QFile::encodeName(name) != raw) return {};
            start = end + 1;
            const QFileInfo file(dir, name);
            if (deadline.hasExpired() || !file.isFile() || file.isSymLink() || recent(file)) return {};
        }
    }

    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(head);
    hash.addData(QCryptographicHash::hash(diff, QCryptographicHash::Sha256));
    auto hashFile = [&](const QFileInfo &info, const QByteArray &path, qint64 budget) {
        if (deadline.hasExpired() || !info.isFile() || info.isSymLink()
            || !info.canonicalFilePath().startsWith(root + '/')
            || info.size() > budget || recent(info)) return false;
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly)) return false;
        const auto data = file.read(info.size());
        if (file.error() != QFile::NoError || data.size() != info.size() || !file.atEnd()) return false;
        hash.addData(path);
        hash.addData(QByteArray(1, '\0'));
        hash.addData(QCryptographicHash::hash(data, QCryptographicHash::Sha256));
        return true;
    };
    if (!buildDir.isEmpty()) {
        const QString folder = QDir(buildDir).canonicalPath();
        if (folder.isEmpty() || (folder != root && !folder.startsWith(root + '/'))) return {};
        const QFileInfo log(folder + "/.ninja_log");
        if (log.size() <= 0 || !hashFile(log, folder.toUtf8(), kInputBytes)) return {};
    }
    qint64 remaining = kInputBytes;
    for (const auto &raw : files.split('\0')) {
        if (raw.isEmpty()) continue;
        const QString name = QFile::decodeName(raw);
        const QFileInfo info(dir, name);
        if (QFile::encodeName(name) != raw || !hashFile(info, raw, remaining)) return {};
        remaining -= info.size();
        if (changed) changed->append(name);
    }
    QByteArray after;
    if (!git({"rev-parse", "--show-prefix", "HEAD"}, after) || after != head
        || deadline.hasExpired()) return {};
    return QString::fromLatin1(hash.result().toHex());
}

QJsonObject links(const QString &root) {
    QJsonObject result;
    load(root, &result);
    prune(result, QDateTime::currentMSecsSinceEpoch());
    return result;
}

void record(const QString &root, const ParsedTests &tests, const QString &code,
            const QStringList &changed, bool fullSuite) {
    if (root.isEmpty() || !ensurePrivateDir(PrivateJsonCache::dir(root))) return;
    QLockFile lock(path(root) + ".lock");
    if (!lock.tryLock()) return;
    QJsonObject links;
    auto runs = load(root, &links);
    Run run{QDateTime::currentMSecsSinceEpoch(), tests.runner, code, {}, {}};
    // Retries in a single run cannot provide two independent observations.
    QSet<QString> seen;
    auto add = [&](QStringList &names, const QString &name) {
        if (name.isEmpty() || seen.contains(name)) return;
        seen.insert(name);
        names.append(name);
    };
    for (const auto &failure : tests.failingTests) add(run.failed, failure.name);
    for (const auto &name : tests.extraFailures) add(run.failed, name);
    for (const auto &name : tests.passedNames) add(run.passed, name);
    runs.append(run);
    QSet<QString> flaky;
    const auto groups = counts(runs);
    for (auto g = groups.begin(); g != groups.end(); ++g)
        for (auto test = g->begin(); test != g->end(); ++test)
            if (test->passed) flaky.insert(g.key().first + ':' + test.key());
    if (tests.failed <= tests.failingTests.size() + tests.extraFailures.size())
        learn(links, runs, changed, flaky);
    // A summary alone, skipped tests or truncated output cannot prove absence.
    const bool complete = fullSuite && tests.total > 0 && seen.size() == tests.total;
    prune(links, run.when, flaky, complete ? run.runner + ':' : QString(), seen);
    auto history = [&](int start) {
        auto doc = encode(runs, start);
        if (!links.isEmpty()) doc["links"] = links;
        return doc;
    };
    int start = qMax(0, int(runs.size()) - kMaxRuns);
    int end = runs.size();
    auto doc = history(start);
    if (QJsonDocument(doc).toJson().size() > kMaxBytes) {
        while (start + 1 < end) {
            const int mid = (start + end) / 2;
            if (QJsonDocument(history(mid)).toJson().size() > kMaxBytes) start = mid;
            else end = mid;
        }
        doc = history(end);
        if (end == runs.size() && !links.isEmpty()) {
            // Reserve space for the latest run, then keep the newest links that fit.
            QMultiMap<qint64, Group> byAge;
            for (auto f = links.constBegin(); f != links.constEnd(); ++f) {
                const auto linked = f.value().toObject();
                for (auto t = linked.begin(); t != linked.end(); ++t)
                    byAge.insert(t.value().toObject().value("last_ms").toInteger(), {f.key(), t.key()});
            }
            const auto oldest = byAge.values();
            const auto original = links;
            auto trim = [&](int count) {
                links = original;
                for (int i = 0; i < count; ++i) {
                    const auto &[file, key] = oldest.at(i);
                    auto entries = links.value(file).toObject();
                    entries.remove(key);
                    if (entries.isEmpty()) links.remove(file);
                    else links[file] = entries;
                }
            };
            int low = 0, high = oldest.size();
            while (low < high) {
                const int mid = (low + high) / 2;
                trim(mid);
                if (QJsonDocument(history(end - 1)).toJson().size() > kMaxBytes) low = mid + 1;
                else high = mid;
            }
            trim(low);
            doc = history(end - 1);
            if (QJsonDocument(doc).toJson().size() > kMaxBytes) doc = history(end);
        }
    }
    (void)PrivateJsonCache::write(path(root), doc, "test history");
}

void annotate(const QString &root, const ParsedTests &tests, const QString &code,
              QJsonObject &envelope) {
    if (code.isEmpty() || tests.failingTests.isEmpty()) return;
    const auto runs = load(root);
    const auto group = counts(runs).value({tests.runner, code});
    const int same = std::count_if(runs.begin(), runs.end(), [&](const auto &run) {
        return run.runner == tests.runner && run.code == code;
    });
    auto failures = envelope.value("failing_tests").toArray();
    int total = 0;
    for (int i = 0; i < failures.size(); ++i) {
        auto item = failures.at(i).toObject();
        const auto c = group.value(item.value("name").toString());
        if (!c.passed || !c.failed) continue;
        item["likely_flaky"] = true;
        item["flaky"] = QJsonObject{{"passed", c.passed}, {"failed", c.failed},
                                    {"runs_on_same_code", same}};
        failures[i] = item;
        ++total;
    }
    if (total) {
        envelope["flaky_count"] = total;
        envelope["failing_tests"] = failures;
    }
}

QJsonObject summary(const QString &root) {
    const auto runs = load(root);
    const auto groups = counts(runs);
    QMap<Group, Counts> totals;
    for (auto g = groups.begin(); g != groups.end(); ++g) {
        for (auto it = g->begin(); it != g->end(); ++it) {
            if (!it->passed) continue;
            auto &t = totals[{g.key().first, it.key()}];
            t.passed += it->passed;
            t.failed += it->failed;
            t.last = qMax(t.last, it->last);
        }
    }
    auto keys = totals.keys();
    std::stable_sort(keys.begin(), keys.end(), [&](const Group &a, const Group &b) {
        return totals.value(a).last > totals.value(b).last;
    });
    QJsonArray list;
    for (const auto &key : std::as_const(keys)) {
        if (list.size() == kListLimit) break;
        const auto c = totals.value(key);
        const auto name = replyText(key.second);
        list.append(QJsonObject{{"name", name}, {"runner", key.first}, {"passed", c.passed},
                                {"failed", c.failed}, {"last_seen", runs.at(c.last).when}});
    }
    QJsonObject result{{"ok", true}, {"flaky_tests", list}, {"runs_kept", int(runs.size())},
                       {"runs_checked", int(std::count_if(runs.begin(), runs.end(),
                            [](const Run &r) { return !r.code.isEmpty(); }))}};
    if (keys.size() > list.size()) result["omitted"] = int(keys.size() - list.size());
    if (list.isEmpty())
        result["hint"] = "Record runs with individual test names on unchanged code to see tests that both passed and failed.";
    return result;
}

}  // namespace TestHistory
