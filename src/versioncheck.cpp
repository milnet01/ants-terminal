// version_check (ANTS-5510) and version_bump (ANTS-1108). See versioncheck.h.

#include "versioncheck.h"

#include "mcprefusal.h"
#include "pathvalidation.h"
#include "secureio.h"

#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <memory>
#include <vector>

namespace VersionCheck {
namespace {

constexpr int kMaxUnlistedFileBytes = 1024 * 1024;
constexpr int kMaxUnlistedFindings = 100;

const QString kRecipePath = QStringLiteral(".claude/bump.json");

QJsonObject refuse(const QString &verb, const QString &code, const QString &message) {
    return mcp::refusal(code, verb + QStringLiteral(": ") + message);
}

// The recipe and the tracked list come from the repository, so a path in
// either may climb out by `..` or a symlink. Nothing outside the root is read.
bool insideRoot(const QString &root, const QString &rel) {
    return PathValidation::isInsideProject(root, root + QLatin1Char('/') + rel);
}

bool readFile(const QString &root, const QString &rel, QByteArray *out) {
    if (!insideRoot(root, rel)) return false;
    QFile f(root + QLatin1Char('/') + rel);
    if (!f.open(QIODevice::ReadOnly)) return false;
    *out = f.readAll();
    return true;
}

int lineOf(const QString &text, qsizetype offset) {
    return static_cast<int>(text.left(offset).count(QLatin1Char('\n'))) + 1;
}

QJsonObject finding(const QString &kind, const QString &file, int line,
                    const QString &message) {
    return {{QStringLiteral("kind"), kind},
            {QStringLiteral("file"), file},
            {QStringLiteral("line"), line},
            {QStringLiteral("message"), message}};
}

// A `pattern` is a literal with {OLD} in it (bump-recipe.md), so everything else
// is escaped. The suffix group is what tells a stray `-rc.1` from a plain drift.
// Without its sign (`rc1`, `.dev0`, a fourth number) only the prerelease words
// count, since `1.2.3.tar.gz` holds 1.2.3.
QRegularExpression fileRegex(const QString &pattern) {
    const QStringList parts = pattern.split(QStringLiteral("{OLD}"));
    QStringList escaped;
    for (const QString &p : parts) escaped.append(QRegularExpression::escape(p));
    return QRegularExpression(escaped.join(QStringLiteral(
        R"(([0-9]+\.[0-9]+\.[0-9]+)([-+~][0-9A-Za-z.+~-]*|\.?(?:a|b|c|rc|alpha|beta|dev|post)[0-9]+|\.[0-9]+)?)")));
}

// bump-recipe.md § Validating a recipe's four tells, plus the fields both verbs
// need. An entry's `replace` is only version_bump's, so bump() asks for it.
QString recipeDefect(const QJsonObject &recipe) {
    if (recipe.value(QStringLiteral("version_source")).toString().isEmpty())
        return QStringLiteral("version_source is required");
    if (recipe.value(QStringLiteral("version_pattern")).toString().isEmpty())
        return QStringLiteral("version_pattern is required");
    if (recipe.contains(QStringLiteral("post_bump")))
        return QStringLiteral("post_bump is not part of the recipe format");
    if (recipe.contains(QStringLiteral("files")) && !recipe.value(QStringLiteral("files")).isArray())
        return QStringLiteral("files must be a list");
    for (const auto elems = recipe.value(QStringLiteral("files")).toArray();
         const QJsonValue &v : elems) {
        const QJsonObject o = v.toObject();
        const QString pattern = o.value(QStringLiteral("pattern")).toString();
        if (o.value(QStringLiteral("path")).toString().isEmpty() || pattern.isEmpty())
            return QStringLiteral("each files[] entry needs path and pattern");
        if (o.contains(QStringLiteral("format")) ||
            pattern.contains(QLatin1String("(?P<")) ||
            pattern.startsWith(QLatin1Char('^')) || pattern.endsWith(QLatin1Char('$')))
            return QStringLiteral("files[] entry for %1 is a regex dialect; "
                                  "pattern is a literal with {OLD}")
                .arg(o.value(QStringLiteral("path")).toString());
    }
    return {};
}

struct Recipe {
    QJsonObject json;
    QString source;                 // version_source
    QRegularExpression versionRe;   // version_pattern
    QString version;                // what the source holds now
};

// Reads `bytes` into `out`; the refusal where it is no usable recipe.
QJsonObject readRecipe(const QString &root, const QString &verb, const QByteArray &bytes, Recipe *out) {
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parseError);
    if (!doc.isObject())
        return refuse(verb, QStringLiteral("bad_recipe"),
                      QStringLiteral(".claude/bump.json is not a JSON object: %1")
                          .arg(parseError.errorString()));
    const QJsonObject recipe = doc.object();
    if (const QString defect = recipeDefect(recipe); !defect.isEmpty())
        return refuse(verb, QStringLiteral("bad_recipe"), defect);

    const QString source = recipe.value(QStringLiteral("version_source")).toString();
    const QRegularExpression versionRe =
        versionRegex(recipe.value(QStringLiteral("version_pattern")).toString());
    if (!versionRe.isValid() || versionRe.captureCount() < 1)
        return refuse(verb, QStringLiteral("bad_recipe"),
                      QStringLiteral("version_pattern must be a valid regex with a capture group"));
    if (QFileInfo::exists(root + QLatin1Char('/') + source) && !insideRoot(root, source))
        return refuse(verb, QStringLiteral("bad_recipe"),
                      QStringLiteral("version_source %1 is outside the project").arg(source));
    QByteArray sourceBytes;
    if (!readFile(root, source, &sourceBytes))
        return refuse(verb, QStringLiteral("version_unreadable"),
                      QStringLiteral("cannot read version_source %1").arg(source));
    out->version = versionRe.match(QString::fromUtf8(sourceBytes)).captured(1);
    if (out->version.isEmpty())
        return refuse(verb, QStringLiteral("version_unreadable"),
                      QStringLiteral("version_pattern matches nothing in %1").arg(source));
    out->json = recipe;
    out->source = source;
    out->versionRe = versionRe;
    return {};
}

void checkListedFile(const QString &root, const QJsonObject &entry,
                     const QString &version, QJsonArray *files, QJsonArray *findings) {
    const QString path = entry.value(QStringLiteral("path")).toString();
    const QString pattern = entry.value(QStringLiteral("pattern")).toString();
    QJsonObject row{{QStringLiteral("path"), path}};
    // ANTS-6637 — the row's status is its FIRST finding; findings[] holds every
    // one, so a later finding never hides an earlier one from the row.
    const auto report = [&](const QString &status, const QJsonObject &f) {
        const QString now = row.value(QStringLiteral("status")).toString();
        if (now.isEmpty() || now == QLatin1String("ok"))
            row[QStringLiteral("status")] = status;
        findings->append(f);
    };

    QByteArray bytes;
    if (!pattern.contains(QLatin1String("{OLD}"))) {
        // Nothing here says which version the line holds.
        row[QStringLiteral("status")] = QStringLiteral("not_checked");
    } else if (!readFile(root, path, &bytes)) {
        report(QStringLiteral("file_missing"),
               finding(QStringLiteral("file_missing"), path, 0,
                       QStringLiteral("the recipe lists this file and it cannot be read")));
    } else {
        const QString text = QString::fromUtf8(bytes);
        QList<QRegularExpressionMatch> hits;
        auto it = fileRegex(pattern).globalMatch(text);
        while (it.hasNext()) hits.append(it.next());
        row[QStringLiteral("status")] = QStringLiteral("ok");
        if (hits.isEmpty()) {
            report(QStringLiteral("pattern_not_found"),
                   finding(QStringLiteral("pattern_not_found"), path, 0,
                           QStringLiteral("no line matches the recipe's pattern: %1").arg(pattern)));
        } else if (hits.size() > 1 && !entry.value(QStringLiteral("replace_all")).toBool()) {
            report(QStringLiteral("pattern_ambiguous"),
                   finding(QStringLiteral("pattern_ambiguous"), path,
                           lineOf(text, hits.at(1).capturedStart()),
                           QStringLiteral("the pattern matches %1 places and replace_all is not set")
                               .arg(hits.size())));
        }
        for (const QRegularExpressionMatch &m : std::as_const(hits)) {
            const QString found = m.captured(1);
            const QString suffix = m.captured(2);
            if (found == version && suffix.isEmpty()) continue;
            const QString kind = found == version ? QStringLiteral("stray_suffix")
                                                  : QStringLiteral("version_drift");
            QJsonObject f = finding(kind, path, lineOf(text, m.capturedStart()),
                                    QStringLiteral("holds %1%2 where %3 is expected")
                                        .arg(found, suffix, version));
            f[QStringLiteral("found")] = found + suffix;
            f[QStringLiteral("expected")] = version;
            report(kind, f);
        }
    }
    files->append(row);
}

// History and contracts quote versions on purpose: bump-recipe.md's Notes say a
// grep for the version finds both kinds and cannot tell them apart. So the hits
// are candidates, and a file the recipe names anywhere has been considered.
bool skipForUnlisted(const QString &path, const QString &recipeText) {
    return path.startsWith(QLatin1String("tests/")) ||
           path.startsWith(QLatin1String("test/")) ||
           path.startsWith(QLatin1String("docs/")) ||
           path.endsWith(QLatin1String(".md")) ||
           recipeText.contains(path);
}

// The unlisted-file scan passes over C-style comment lines: a version quoted
// there is prose, not a place to bump. `#` lines (shell, CMake, Python) are
// still reported as candidates.
bool isCommentLine(const QString &line) {
    const QString t = line.trimmed();
    return t.startsWith(QLatin1String("//")) || t.startsWith(QLatin1Char('*')) ||
           t.startsWith(QLatin1String("/*"));
}

void scanUnlisted(const QString &root, const QStringList &tracked, const QString &version,
                  const QString &recipeText, QJsonArray *findings, QJsonObject *out) {
    const QRegularExpression re(QStringLiteral(R"((?<![0-9.])%1(?![0-9]|\.[0-9]))")
                                    .arg(QRegularExpression::escape(version)));
    const QByteArray versionUtf8 = version.toUtf8();
    int scanned = 0;
    int reported = 0;
    bool capped = false;
    for (const QString &path : tracked) {
        if (skipForUnlisted(path, recipeText) || !insideRoot(root, path)) continue;
        QFile f(root + QLatin1Char('/') + path);
        if (f.size() > kMaxUnlistedFileBytes || !f.open(QIODevice::ReadOnly)) continue;
        const QByteArray bytes = f.readAll();
        if (bytes.contains('\0')) continue;
        ++scanned;
        // ANTS-7358 — the pattern needs the version's own text, so a file
        // without it has no hit; most files are skipped before decoding.
        if (!bytes.contains(versionUtf8)) continue;
        const QStringList lines = QString::fromUtf8(bytes).split(QLatin1Char('\n'));
        for (int i = 0; i < lines.size(); ++i) {
            if (isCommentLine(lines[i]) || !re.match(lines[i]).hasMatch()) continue;
            if (reported++ >= kMaxUnlistedFindings) {
                capped = true;
                break;
            }
            QJsonObject hit = finding(
                QStringLiteral("unlisted_version_file"), path, i + 1,
                QStringLiteral("holds %1 and the recipe does not name this file; "
                               "list it, or add a $ note saying why not").arg(version));
            hit[QStringLiteral("candidate")] = true;
            findings->append(hit);
            break;   // one row per file: the file is the question
        }
        if (capped) break;
    }
    (*out)[QStringLiteral("unlisted_files_scanned")] = scanned;
    if (capped) (*out)[QStringLiteral("unlisted_truncated")] = true;
}

// One place an entry changes, as an offset into the file's own bytes.
struct Edit { qsizetype at, length; QByteArray text; };
struct Change {
    QByteArray before, after;
    QList<Edit> edits;
};
using Changes = QMap<QString, Change>;   // by project-relative canonical path

// The file `rel` names, by its canonical path in the project, so two spellings
// of one file (`./a`, a link) are one. Empty where nothing in the project is there.
QString canonicalRel(const QString &root, const QString &rel) {
    if (!insideRoot(root, rel)) return {};
    return QDir(root).relativeFilePath(QFileInfo(root + QLatin1Char('/') + rel).canonicalFilePath());
}

// `a` and `b` are three numbers each.
bool isNewer(const QString &a, const QString &b) {
    const QStringList left = a.split(QLatin1Char('.')), right = b.split(QLatin1Char('.'));
    for (int i = 0; i < 3; ++i)
        if (left[i].toULongLong() != right[i].toULongLong()) return left[i].toULongLong() > right[i].toULongLong();
    return false;
}

QJsonObject outOfStep(const QJsonArray &findings, const QString &version) {
    QJsonObject refusal = refuse(QStringLiteral("version_bump"), QStringLiteral("out_of_step"),
        QStringLiteral("the files do not fit the recipe at %1; nothing was changed. See findings").arg(version));
    refusal[QStringLiteral("findings")] = findings;
    return refusal;
}

// Writes every change or none; the refusal on failure.
QJsonObject writeAll(const QString &root, const Changes &changes, const QString &newVersion, const CommitFn &commit) {
    const auto pathOf = [&root](const QString &rel) { return root + QLatin1Char('/') + rel; };
    const auto failed = [&](const QString &rel) {
        return refuse(QStringLiteral("version_bump"), QStringLiteral("write_failed"),
                      QStringLiteral("%1 could not be written, so every file was left as it was").arg(rel));
    };
    // All written beside their targets first, so a full disk or a locked
    // file is met before the first one changes.
    std::vector<std::pair<QString, std::unique_ptr<QSaveFile>>> ready;
    for (auto it = changes.cbegin(); it != changes.cend(); ++it) {
        auto file = std::make_unique<QSaveFile>(pathOf(it.key()));
        QByteArray now;
        if (!readFile(root, it.key(), &now) || now != it->before || !file->open(QIODevice::WriteOnly)
            || file->write(it->after) != it->after.size() || !file->flush())
            return failed(it.key());
        ready.emplace_back(it.key(), std::move(file));
    }
    for (size_t i = 0; i < ready.size(); ++i) {
        if (commit ? commit(*ready[i].second) : ready[i].second->commit()) {
            fsyncParentDir(pathOf(ready[i].first));
            continue;
        }
        QStringList stuck;
        for (size_t done = 0; done < i; ++done) {
            QSaveFile back(pathOf(ready[done].first));
            const QByteArray before = changes.value(ready[done].first).before;
            if (!back.open(QIODevice::WriteOnly) || back.write(before) != before.size() || !back.commit())
                stuck << ready[done].first;
        }
        if (stuck.isEmpty()) return failed(ready[i].first);
        QJsonObject refusal = refuse(QStringLiteral("version_bump"), QStringLiteral("write_failed"),
            QStringLiteral("%1 could not be written, and these could not be put back and hold %2: %3")
                .arg(ready[i].first, newVersion, stuck.join(QStringLiteral(", "))));
        refusal[QStringLiteral("left_changed")] = QJsonArray::fromStringList(stuck);
        return refusal;
    }
    return {};
}

}  // namespace

QJsonObject run(const QString &root, const QStringList &trackedFiles) {
    QJsonObject out;
    QByteArray recipeBytes;
    if (!readFile(root, kRecipePath, &recipeBytes)) {
        out[QStringLiteral("ok")] = true;
        out[QStringLiteral("recipe_present")] = false;
        out[QStringLiteral("findings")] = QJsonArray();
        out[QStringLiteral("skipped")] =
            QJsonArray{QStringLiteral("lockstep"), QStringLiteral("unlisted")};
        out[QStringLiteral("hint")] = QStringLiteral(
            "no .claude/bump.json, so nothing was checked. This is not a clean result.");
        return out;
    }

    Recipe recipe;
    if (const QJsonObject refusal = readRecipe(root, QStringLiteral("version_check"), recipeBytes, &recipe);
        !refusal.isEmpty())
        return refusal;
    const QString version = recipe.version;

    QJsonArray files;
    QJsonArray findings;
    for (const auto elems = recipe.json.value(QStringLiteral("files")).toArray();
         const QJsonValue &v : elems)
        checkListedFile(root, v.toObject(), version, &files, &findings);

    QJsonArray skipped;
    if (trackedFiles.isEmpty())
        skipped.append(QStringLiteral("unlisted"));
    else
        scanUnlisted(root, trackedFiles, version, QString::fromUtf8(recipeBytes), &findings, &out);

    QJsonObject counts;
    for (const QJsonValue &v : std::as_const(findings)) {
        const QString kind = v.toObject().value(QStringLiteral("kind")).toString();
        counts[kind] = counts.value(kind).toInt() + 1;
    }
    out[QStringLiteral("ok")] = true;
    out[QStringLiteral("recipe_present")] = true;
    out[QStringLiteral("version")] = version;
    out[QStringLiteral("version_source")] = recipe.source;
    out[QStringLiteral("files")] = files;
    out[QStringLiteral("findings")] = findings;
    out[QStringLiteral("counts")] = counts;
    out[QStringLiteral("skipped")] = skipped;
    return out;
}

QJsonObject bump(const QString &root, const QString &newVersion, bool dryRun, const CommitFn &commit) {
    const QString verb = QStringLiteral("version_bump");
    // 18 digits: every part then fits isNewer's 64 bits.
    static const QRegularExpression triple(QStringLiteral(R"(\A[0-9]{1,18}\.[0-9]{1,18}\.[0-9]{1,18}\z)"));
    if (!triple.match(newVersion).hasMatch())
        return refuse(verb, QStringLiteral("bad_args"),
                      QStringLiteral("\"version\" must be three numbers, such as 1.2.3"));
    QByteArray recipeBytes;
    if (!readFile(root, kRecipePath, &recipeBytes)) {
        if (QFileInfo::exists(root + QLatin1Char('/') + kRecipePath))
            return refuse(verb, QStringLiteral("bad_recipe"), QStringLiteral(".claude/bump.json cannot be read"));
        return refuse(verb, QStringLiteral("no_recipe"),
                      QStringLiteral("there is no .claude/bump.json, so which files hold the version is not known"));
    }
    Recipe recipe;
    if (const QJsonObject refusal = readRecipe(root, verb, recipeBytes, &recipe); !refusal.isEmpty())
        return refusal;
    if (!triple.match(recipe.version).hasMatch())
        return refuse(verb, QStringLiteral("version_unreadable"),
                      QStringLiteral("%1 holds %2, which is not three numbers, so it cannot be bumped from")
                          .arg(recipe.source, recipe.version));
    if (!isNewer(newVersion, recipe.version))
        return refuse(verb, QStringLiteral("not_newer"),
                      QStringLiteral("%1 is not newer than %2, the version now").arg(newVersion, recipe.version));

    const QJsonArray entries = recipe.json.value(QStringLiteral("files")).toArray();
    for (const QJsonValue &e : entries) {
        const QString path = e[QStringLiteral("path")].toString();
        const auto bad = [&](const char *why) {
            return refuse(verb, QStringLiteral("bad_recipe"),
                          QStringLiteral("the files[] entry for %1 %2").arg(path, QLatin1String(why)));
        };
        if (!e[QStringLiteral("replace")].isString()) return bad("has no replace");
        if (e[QStringLiteral("pattern")].toString().contains(QLatin1String("{OLD}"))
            && !e[QStringLiteral("replace")].toString().contains(QLatin1String("{NEW}")))
            return bad("takes {OLD} out and puts no {NEW} in");
        // The recipe came with the project; git's own folder did not, and a
        // line written there can make git run a program.
        if (canonicalRel(root, path).split(QLatin1Char('/')).contains(QLatin1String(".git")))
            return bad("is in git's own folder");
    }

    // Every file must hold today's version first: a file already out of step
    // would otherwise be left behind, or be bumped to look right.
    QJsonArray rows, findings;
    for (const QJsonValue &e : entries) checkListedFile(root, e.toObject(), recipe.version, &rows, &findings);
    if (!findings.isEmpty()) return outOfStep(findings, recipe.version);

    // Worked out in memory for all files before any is written.
    const QString today = QDate::currentDate().toString(Qt::ISODate);
    const auto filled = [&](QString text) {
        return text.replace(QLatin1String("{NEW}"), newVersion).replace(QLatin1String("{TODAY}"), today);
    };
    Changes changes;
    for (const QJsonValue &e : entries) {
        const QString path = e[QStringLiteral("path")].toString();
        const QString rel = canonicalRel(root, path);
        if (!changes.contains(rel)) {
            QByteArray bytes;
            if (rel.isEmpty() || !readFile(root, rel, &bytes))
                return outOfStep({finding(QStringLiteral("file_missing"), path, 0,
                                          QStringLiteral("the recipe lists this file and it cannot be read"))},
                                 recipe.version);
            changes.insert(rel, {bytes, {}, {}});
        }
        Change &change = changes[rel];
        const QByteArray old = e[QStringLiteral("pattern")].toString()
                                   .replace(QLatin1String("{OLD}"), recipe.version).toUtf8();
        const QByteArray fresh = filled(e[QStringLiteral("replace")].toString()
                                            .replace(QLatin1String("{OLD}"), recipe.version)).toUtf8();
        // The check above passes over a pattern without {OLD}, so its places
        // are counted only here.
        const auto places = change.before.count(old);
        if (places == 0 || (places > 1 && !e[QStringLiteral("replace_all")].toBool()))
            return outOfStep({finding(places == 0 ? QStringLiteral("pattern_not_found") : QStringLiteral("pattern_ambiguous"),
                                      path, 0, QStringLiteral("the pattern matches %1 places: %2")
                                          .arg(places).arg(e[QStringLiteral("pattern")].toString()))},
                             recipe.version);
        for (qsizetype at = change.before.indexOf(old); at >= 0; at = change.before.indexOf(old, at + old.size()))
            change.edits.append({at, old.size(), fresh});
    }
    QJsonArray changed;
    for (auto it = changes.begin(); it != changes.end();) {
        std::sort(it->edits.begin(), it->edits.end(), [](const Edit &a, const Edit &b) { return a.at < b.at; });
        qsizetype from = 0;
        for (const Edit &edit : std::as_const(it->edits)) {
            if (edit.at < from)
                return refuse(verb, QStringLiteral("bad_recipe"),
                              QStringLiteral("two files[] entries change the same text in %1").arg(it.key()));
            it->after += it->before.mid(from, edit.at - from) + edit.text;
            from = edit.at + edit.length;
        }
        it->after += it->before.mid(from);
        if (it->after == it->before) {
            it = changes.erase(it);
            continue;
        }
        changed.append(it.key());
        ++it;
    }
    const QString sourceAfter = QString::fromUtf8(changes.value(canonicalRel(root, recipe.source)).after);
    if (recipe.versionRe.match(sourceAfter).captured(1) != newVersion)
        return refuse(verb, QStringLiteral("source_not_listed"),
                      QStringLiteral("the recipe's files do not bring %1 to %2; the project's own release command "
                                     "may be what changes it").arg(recipe.source, newVersion));

    if (!dryRun)
        if (const QJsonObject refusal = writeAll(root, changes, newVersion, commit); !refusal.isEmpty()) return refusal;

    QJsonArray todos;   // {OLD} is not filled in a todo (bump-recipe.md)
    for (const QJsonValue &t : recipe.json.value(QStringLiteral("todos")).toArray()) todos.append(filled(t.toString()));
    return {{QStringLiteral("ok"), true},
            {QStringLiteral("dry_run"), dryRun},
            {QStringLiteral("from"), recipe.version},
            {QStringLiteral("to"), newVersion},
            {QStringLiteral("files"), changed},
            {QStringLiteral("todos"), todos},
            {QStringLiteral("post_check"), recipe.json.value(QStringLiteral("post_check")).toString()}};
}

}  // namespace VersionCheck
