#include "diffrisks.h"

#include "fileoutline.h"
#include "gitwrap.h"
#include "symbolquery.h"

#include <QDir>

namespace diffrisks {
namespace {

bool declaresTest(const QString &line) {
    const auto code = line.mid(1).trimmed();
    return code.startsWith("TEST(") || code.startsWith("TEST_F(") || code.startsWith("TEST_P(")
        || code.startsWith("def test_") || code.startsWith("test(") || code.startsWith("it(")
        || code.startsWith("#[test]");
}

bool under(const QString &path, const QStringList &roots) {
    for (const auto &dir : roots) {
        const auto root = QDir::cleanPath(dir);
        if (root == "." || path.startsWith(root + '/')) return true;
    }
    return false;
}

enum class Kind { Other, Test, Source };

Kind kind(const QString &path, const QStringList &tests, const QStringList &sources) {
    const auto name = path.section('/', -1);
    if (!SymbolQuery::isWalkedFile(name) || FileOutline::isYamlExt(name.section('.', -1).toLower()))
        return Kind::Other;
    const auto stem = name.left(name.lastIndexOf('.'));
    if (under(path, tests) || name.startsWith("test_") || stem.endsWith("_test")
        || stem.endsWith(".test") || stem.endsWith(".spec")) return Kind::Test;
    return sources.isEmpty() || under(path, sources) ? Kind::Source : Kind::Other;
}

}  // namespace

QList<File> changedFiles(const QString &status, const QByteArray &patch) {
    QList<File> files;
    QHash<QString, qsizetype> byPath;
    for (const auto &line : status.split('\n')) {
        if (line.size() < 4 || line.at(2) != ' ' || line.startsWith("##")) continue;
        const auto code = line.left(2).trimmed();
        if (code.isEmpty()) continue;
        auto name = line.mid(3);
        File file;
        file.status = code == "MD" ? QChar('D') : code.front();
        if (code.contains('R')) {
            // An arrow inside a quoted name is part of the name.
            const auto arrow = name.indexOf(name.startsWith('"') ? "\" -> " : " -> ");
            if (arrow < 0) continue;
            const auto end = arrow + (name.startsWith('"') ? 1 : 0);
            file.oldPath = GitWrap::unquotePath(name.left(end));
            name = name.mid(end + 4);
        }
        file.path = GitWrap::unquotePath(name);
        if (file.path.isEmpty()) continue;
        byPath.insert(file.path, files.size());
        files.append(file);
    }
    // Only a following file header proves a patch complete when output was cut.
    const auto last = patch.lastIndexOf("\ndiff --") + 1;
    const auto header = patch.mid(last, patch.indexOf('\n', last) - last);
    const auto tail = GitWrap::diffGitHeaderPath(QString::fromUtf8(header));
    for (const auto &part : GitWrap::parseDiffHunks(patch, true)) {
        const auto it = byPath.constFind(part.path);
        if (it == byPath.cend()) continue;
        auto &file = files[*it];
        file.complete = !tail.isEmpty() && part.path != tail;
        for (const auto &hunk : part.hunks) {
            for (const auto &line : hunk.lines) {
                if (line.startsWith('-')) {
                    ++file.removed;
                    if (declaresTest(line)) ++file.testsLost;
                } else if (line.startsWith('+')) {
                    ++file.added;
                    if (declaresTest(line)) --file.testsLost;
                }
            }
        }
    }
    return files;
}

QList<Mark> marks(const QList<File> &files, const QStringList &testRoots,
                  const QStringList &sourceRoots, const QHash<QString, QStringList> &guards,
                  bool cut) {
    const QStringList tests = testRoots.isEmpty() ? QStringList{"tests", "test"} : testRoots;
    bool testChanged = false, sourceChanged = false;
    QList<Mark> deleted, removed, large, covered;
    for (const auto &file : files) {
        const auto &path = file.path;
        // Short status can hide new tests behind a single untracked folder.
        if (path.endsWith('/')) {
            testChanged |= under(path, tests);
            continue;
        }
        const auto now = kind(path, tests, sourceRoots);
        const auto old = file.oldPath.isEmpty() ? now : kind(file.oldPath, tests, sourceRoots);
        const bool isTest = now == Kind::Test || old == Kind::Test;
        testChanged |= isTest;
        sourceChanged |= now == Kind::Source || old == Kind::Source;
        QStringList reasons;
        auto *group = &covered;
        const bool counts = !cut || file.complete;
        const bool deletedTest = isTest && file.status == 'D';
        if (deletedTest) {
            group = &deleted;
            reasons << "test deleted";
        } else if (isTest && counts && file.testsLost > 0) {
            group = &removed;
            reasons << (file.testsLost == 1 ? QStringLiteral("1 test removed")
                : QStringLiteral("%1 tests removed").arg(file.testsLost));
        }
        constexpr int largeLoss = 100;
        const int loss = file.removed - file.added;
        if (counts && loss >= largeLoss && !deletedTest) {
            if (reasons.isEmpty()) group = &large;
            reasons << QStringLiteral("%1 lines removed").arg(loss);
        }
        auto names = guards.value(path);
        if (!file.oldPath.isEmpty()) names += guards.value(file.oldPath);
        names.removeDuplicates();
        // A file that many documents name, such as the build file, is governed by none.
        constexpr int maxGuards = 5;
        if (!names.isEmpty() && names.size() <= maxGuards) {
            QString text = "covered by " + names.mid(0, 2).join(", ");
            if (names.size() > 2) text += QStringLiteral(" and %1 more").arg(names.size() - 2);
            reasons << text;
        }
        if (!reasons.isEmpty()) group->append({path, reasons.join(", ")});
    }
    QList<Mark> rows = deleted + removed;
    if (sourceChanged && !testChanged) rows.append(Mark{{}, "code changed, no test changed"});
    return rows + large + covered;
}

}  // namespace diffrisks
