// ANTS-1257 — AuditDialog v2 UI affordances feature test (GUI bundle).
//
// INV-11  visibleSinceBaseline predicate (changed-line ∧ not-in-baseline).
// INV-13  appendAllowlistEntry write + reload + match contract.
// INV-14  foldFindingsIntoRoadmap orchestration (counter bump + block).
// See tests/features/audit_dialog_v2/spec.md + docs/specs/ANTS-1111-fold-audit-triage-into-project.md §12.

#include "auditdialog.h"
#include "configbackup.h"
#include "auditengine.h"
#include "config.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QSignalSpy>
#include <QString>
#include <QTemporaryDir>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <vector>

namespace {

// Subclass exposing the protected v2 helpers the tests drive.
class Dlg : public AuditDialog {
public:
    using AuditDialog::AuditDialog;
    using AuditDialog::appendAllowlistEntry;
    using AuditDialog::allowlisted;
    using AuditDialog::loadAllowlist;
    using AuditDialog::actionableFindings;
    using AuditDialog::foldFindingsIntoRoadmap;
    using AuditDialog::startRoadmapFold;
    using AuditDialog::auditFoldBlock;
    using AuditDialog::m_foldBusy;
    using AuditDialog::visibleSinceBaseline;
    using AuditDialog::appendSnapshot;
    using AuditDialog::trendPath;
    using AuditDialog::checkFor;
    using TrendSnapshot = AuditDialog::TrendSnapshot;
};

bool writeFile(const QString &path, const QString &body) {
    QFileInfo fi(path);
    QDir().mkpath(fi.absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(body.toUtf8());
    return true;
}

QString readFile(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    return QString::fromUtf8(f.readAll());
}

Finding mkFinding(const QString &checkId, const QString &file, int line,
                  const QString &msg, const QString &dedupKey,
                  int confidence = -1) {
    Finding f;
    f.checkId = checkId;
    f.file = file;
    f.line = line;
    f.message = msg;
    f.dedupKey = dedupKey;
    f.confidence = confidence;
    return f;
}

}  // namespace

// INV-11 — visibleSinceBaseline keeps changed-line, not-in-baseline findings.
TEST(AuditDialogV2, INV11_VisibleSinceBaseline) {
    QHash<QString, QSet<int>> recentLines;
    recentLines["src/foo.cpp"] = QSet<int>{10, 11, 12};
    QSet<QString> baseline{QStringLiteral("oldkey")};

    // Changed line, fresh dedupKey → kept.
    EXPECT_TRUE(Dlg::visibleSinceBaseline(
        mkFinding("r", "src/foo.cpp", 11, "m", "newkey"),
        recentLines, baseline));

    // In baseline → dropped (even on a changed line).
    EXPECT_FALSE(Dlg::visibleSinceBaseline(
        mkFinding("r", "src/foo.cpp", 10, "m", "oldkey"),
        recentLines, baseline));

    // Filed finding on a non-changed line → dropped.
    EXPECT_FALSE(Dlg::visibleSinceBaseline(
        mkFinding("r", "src/foo.cpp", 99, "m", "k2"),
        recentLines, baseline));

    // File not in the changed set at all → dropped.
    EXPECT_FALSE(Dlg::visibleSinceBaseline(
        mkFinding("r", "src/other.cpp", 5, "m", "k3"),
        recentLines, baseline));

    // Unfiled finding (no file/line) → passes the recent test, kept.
    EXPECT_TRUE(Dlg::visibleSinceBaseline(
        mkFinding("r", "", -1, "m", "k4"),
        recentLines, baseline));

    // Suffix-path match (scanner reports a longer path than git diff).
    EXPECT_TRUE(Dlg::visibleSinceBaseline(
        mkFinding("r", "proj/src/foo.cpp", 12, "m", "k5"),
        recentLines, baseline));

    // ANTS-5084 — the suffix must start at a path separator: a changed
    // "oo.cpp" is not "src/foo.cpp".
    QHash<QString, QSet<int>> partial;
    partial["oo.cpp"] = QSet<int>{12};
    EXPECT_FALSE(Dlg::visibleSinceBaseline(
        mkFinding("r", "src/foo.cpp", 12, "m", "k6"),
        partial, baseline));
}

// INV-13 — appendAllowlistEntry writes a matching entry; reload makes
// allowlisted(f) true; an unrelated finding stays false.
TEST(AuditDialogV2, INV13_AppendAllowlistEntry) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    Config cfg;
    Dlg dlg(root, nullptr, &cfg);

    const Finding f =
        mkFinding("clazy-qstring-arg", "src/foo.cpp", 10,
                  "QString allocation in loop", "deadbeef01", 50);

    ASSERT_TRUE(dlg.appendAllowlistEntry(f, QStringLiteral("known FP")));

    // File written with exactly one matching entry.
    const QString json = readFile(root + "/.audit_allowlist.json");
    ASSERT_FALSE(json.isEmpty());
    const QJsonArray arr =
        QJsonDocument::fromJson(json.toUtf8()).object().value("allowlist").toArray();
    ASSERT_EQ(arr.size(), 1);
    const QJsonObject e = arr.at(0).toObject();
    EXPECT_EQ(e.value("rule").toString().toStdString(), "clazy-qstring-arg");
    EXPECT_EQ(e.value("path_glob").toString().toStdString(), "src/foo.cpp");
    EXPECT_EQ(e.value("reason").toString().toStdString(), "known FP");
    EXPECT_FALSE(e.value("line_regex").toString().isEmpty());

    // After reload the finding is allowlisted; an unrelated one isn't.
    dlg.loadAllowlist();
    EXPECT_TRUE(dlg.allowlisted(f));
    EXPECT_FALSE(dlg.allowlisted(
        mkFinding("clazy-qstring-arg", "src/bar.cpp", 1, "different", "k")));
}

// ANTS-6478 — an allowlist that does not parse is not rewritten: the new
// entry alone would replace every entry the file held.
TEST(AuditDialogV2, Ants6478UnparseableAllowlistIsNotRewritten) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    const QString path = root + "/.audit_allowlist.json";
    const QString broken = QStringLiteral("{\"allowlist\": [ {\"rule\": \"r\"},\n");
    ASSERT_TRUE(writeFile(path, broken));
    Config cfg;
    Dlg dlg(root, nullptr, &cfg);
    EXPECT_FALSE(dlg.appendAllowlistEntry(
        mkFinding("r2", "src/a.cpp", 1, "m", "k"), QStringLiteral("why")))
        << "an append onto an unparseable allowlist must be refused";
    EXPECT_EQ(readFile(path), broken) << "the unparseable allowlist was rewritten";
}

// ANTS-6478 — the append holds the allowlist's write lock across its read
// and write, so it refuses while another writer holds it.
TEST(AuditDialogV2, Ants6478AllowlistAppendTakesTheLock) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    const QString path = root + "/.audit_allowlist.json";
    Config cfg;
    Dlg dlg(root, nullptr, &cfg);
    ConfigWriteLock held(path);
    ASSERT_TRUE(held.acquired());
    EXPECT_FALSE(dlg.appendAllowlistEntry(
        mkFinding("r2", "src/a.cpp", 1, "m", "k"), QStringLiteral("why")))
        << "the append must wait for the write lock and refuse without it";
    EXPECT_FALSE(QFileInfo::exists(path));
}

// ANTS-6479 — a trend history that does not parse is kept aside before the
// next snapshot starts a new one.
TEST(AuditDialogV2, Ants6479CorruptTrendIsKeptAside) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    Config cfg;
    Dlg dlg(root, nullptr, &cfg);
    const QString broken = QStringLiteral("[{\"total\": 3}, {\"tot");
    ASSERT_TRUE(writeFile(dlg.trendPath(), broken));
    Dlg::TrendSnapshot s;
    s.timestamp = QStringLiteral("2026-11-15T00:00:00Z");
    s.total = 1;
    dlg.appendSnapshot(s);
    const QFileInfo fi(dlg.trendPath());
    const QStringList aside = fi.absoluteDir().entryList(
        {fi.fileName() + QStringLiteral(".corrupt-*")}, QDir::Files);
    ASSERT_EQ(aside.size(), 1) << "the corrupt history was not kept aside";
    EXPECT_EQ(readFile(fi.absolutePath() + "/" + aside.first()), broken);
    EXPECT_EQ(QJsonDocument::fromJson(readFile(dlg.trendPath()).toUtf8()).array().size(), 1)
        << "the new snapshot was not written";
}

// INV-14 — fold orchestration advances the counter by K and inserts the
// dated block after the named heading; a wrong heading is a no-op.
TEST(AuditDialogV2, INV14_FoldFindingsIntoRoadmap) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    const QString heading =
        QStringLiteral("## 0.7.92 — current (target: 2026-05)");
    ASSERT_TRUE(writeFile(root + "/ROADMAP.md",
        "# Roadmap\n\n" + heading + "\n\n### Existing\n- prior item\n"));
    ASSERT_TRUE(writeFile(root + "/.roadmap-counter", "2000\n"));

    Config cfg;
    Dlg dlg(root, nullptr, &cfg);

    const QList<Finding> findings{
        mkFinding("clazy-x", "src/foo.cpp", 10, "redundant arg in foo", "k1", 85),
        mkFinding("cppcheck-y", "src/bar.cpp", 20, "null deref in bar", "k2", 90),
    };

    ASSERT_TRUE(dlg.foldFindingsIntoRoadmap(findings, heading));

    // Counter advanced by exactly K (2000 -> 2002).
    EXPECT_EQ(readFile(root + "/.roadmap-counter").trimmed().toStdString(), "2002");

    // ROADMAP carries the dated block + both allocated ids after the heading.
    const QString rm = readFile(root + "/ROADMAP.md");
    EXPECT_TRUE(rm.contains(QStringLiteral("### 🔍 Audit fold-in (")))
        << rm.toStdString();
    EXPECT_TRUE(rm.contains(QStringLiteral("[ANTS-2001]"))) << rm.toStdString();
    EXPECT_TRUE(rm.contains(QStringLiteral("[ANTS-2002]"))) << rm.toStdString();
    const int hPos = rm.indexOf(heading);
    const int bPos = rm.indexOf(QStringLiteral("### 🔍 Audit fold-in"));
    EXPECT_GT(bPos, hPos) << "block not inserted after the heading";

    // A wrong heading is a no-op (no further counter advance, no second block).
    EXPECT_FALSE(dlg.foldFindingsIntoRoadmap(
        findings, QStringLiteral("## no-such-heading")));
    EXPECT_EQ(readFile(root + "/ROADMAP.md"), rm) << "ROADMAP.md was rewritten";
    EXPECT_EQ(readFile(root + "/.roadmap-counter").trimmed().toStdString(), "2002");
}

// ANTS-7340 — the dialog's fold runs on a worker. With the counter lock held
// elsewhere, startRoadmapFold returns at once and reports busy when the
// worker's ~1 s wait ends; a second fold asked for meanwhile is refused at
// once as busy. With the lock free, the fold writes.
TEST(AuditDialogV2, Ants7340FoldRunsOffTheGuiThread) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    const QString heading = QStringLiteral("## 0.7.92 — current (target: 2026-05)");
    ASSERT_TRUE(writeFile(root + "/ROADMAP.md",
        "# Roadmap\n\n" + heading + "\n\n### Existing\n- prior item\n"));
    const QString counter = root + "/.roadmap-counter";
    ASSERT_TRUE(writeFile(counter, "2000\n"));
    const int held = ::open(counter.toUtf8().constData(), O_RDWR);
    ASSERT_GE(held, 0);
    ASSERT_EQ(::flock(held, LOCK_EX | LOCK_NB), 0);

    Config cfg;
    Dlg dlg(root, nullptr, &cfg);
    const QList<Finding> findings{
        mkFinding("clazy-x", "src/foo.cpp", 10, "redundant arg in foo", "k1", 85),
        mkFinding("cppcheck-y", "src/bar.cpp", 20, "null deref in bar", "k2", 90),
    };
    QSignalSpy finished(&dlg, &AuditDialog::roadmapFoldFinished);
    std::vector<bool> results;
    const auto fold = [&] {
        dlg.startRoadmapFold(int(findings.size()), heading, Dlg::auditFoldBlock(findings),
                             [&results](bool ok) { results.push_back(ok); });
    };
    const auto waitFor = [&](qsizetype n) {
        QElapsedTimer t;
        t.start();
        while (finished.count() < n && t.elapsed() < 5000) finished.wait(100);
        return finished.count() >= n;
    };

    QElapsedTimer t;
    t.start();
    fold();
    const qint64 waited = t.elapsed();
    EXPECT_LT(waited, 300) << "the fold held the GUI thread for " << waited << " ms";
    fold();
    ASSERT_EQ(results.size(), 1u) << "a second fold must be refused at once";
    EXPECT_FALSE(results[0]);
    ASSERT_TRUE(waitFor(2)) << "the held fold never finished";
    ASSERT_EQ(results.size(), 2u);
    EXPECT_FALSE(results[1]);
    EXPECT_TRUE(dlg.m_foldBusy) << "a held lock must read as busy";
    ::flock(held, LOCK_UN);
    ::close(held);
    EXPECT_EQ(readFile(counter).trimmed().toStdString(), "2000");

    fold();
    ASSERT_TRUE(waitFor(3)) << "the fold never finished";
    ASSERT_EQ(results.size(), 3u);
    EXPECT_TRUE(results[2]);
    EXPECT_EQ(readFile(counter).trimmed().toStdString(), "2002");
    EXPECT_TRUE(readFile(root + "/ROADMAP.md").contains(QStringLiteral("[ANTS-2002]")));
}

// Smoke — a fresh dialog (no completed run) has no actionable findings.
TEST(AuditDialogV2, ActionableEmptyOnFreshDialog) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    Config cfg;
    Dlg dlg(QFileInfo(tmp.path()).canonicalFilePath(), nullptr, &cfg);
    EXPECT_TRUE(dlg.actionableFindings().isEmpty());
}

// ANTS-7260 — the check commands run as the dialog runs them: bash -c in
// the project root, here with a stand-in tool on PATH that says it ran.
namespace {
struct FakeTool {
    QTemporaryDir bin;
    QByteArray oldPath = qgetenv("PATH");
    FakeTool(const QString &name, const QString &script) {
        const QString p = bin.path() + "/" + name;
        writeFile(p, "#!/bin/sh\n" + script + "\n");
        QFile::setPermissions(p, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        qputenv("PATH", bin.path().toUtf8() + ":" + oldPath);
    }
    ~FakeTool() { qputenv("PATH", oldPath); }
};
QString runCheck(const QString &root, const QString &command) {
    QProcess p;
    p.setWorkingDirectory(root);
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start("/bin/bash", {"-c", command});
    if (!p.waitForFinished(10000)) return QStringLiteral("(timed out)");
    return QString::fromUtf8(p.readAll());
}
}  // namespace

TEST(AuditDialogV2, Ants7260SpotbugsWaitsForClassFiles) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(writeFile(root + "/pom.xml", "<project/>"));
    ASSERT_TRUE(writeFile(root + "/Foo.java", "class Foo {}"));
    FakeTool tool("spotbugs", "echo SPOTBUGS-RAN");
    Config cfg;
    Dlg dlg(root, nullptr, &cfg);
    const AuditCheck *c = dlg.checkFor("spotbugs");
    ASSERT_NE(c, nullptr) << "no spotbugs check for a Java project";
    const QString without = runCheck(root, c->command);
    EXPECT_FALSE(without.contains("SPOTBUGS-RAN"))
        << "spotbugs ran with no .class files: " << without.toStdString();
    EXPECT_TRUE(without.contains("No compiled .class files found")) << without.toStdString();
    ASSERT_TRUE(writeFile(root + "/Foo.class", "x"));
    EXPECT_TRUE(runCheck(root, c->command).contains("SPOTBUGS-RAN"))
        << "spotbugs did not run once a .class file exists";
}

TEST(AuditDialogV2, Ants7260ClazyFindsSourcesWithoutSrc) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(writeFile(root + "/CMakeLists.txt",
                          "find_package(Qt6 REQUIRED COMPONENTS Core)\n"));
    ASSERT_TRUE(writeFile(root + "/lib/a.cpp", "int a() { return 0; }\n"));
    ASSERT_TRUE(writeFile(root + "/build/compile_commands.json",
        "[{\"directory\": \"" + root + "/build\", \"command\": \"c++ -c " + root
        + "/lib/a.cpp\", \"file\": \"" + root + "/lib/a.cpp\"}]\n"));
    FakeTool tool("clazy-standalone", "echo \"[clazy-args] $*\"");
    Config cfg;
    Dlg dlg(root, nullptr, &cfg);
    const AuditCheck *c = dlg.checkFor("clazy");
    ASSERT_NE(c, nullptr) << "no clazy check for a Qt project";
    const QString out = runCheck(root, c->command);
    EXPECT_TRUE(out.contains(root + "/lib/a.cpp"))
        << "clazy was not given the project's sources: " << out.toStdString();

    // A project with src/ still gives clazy its src/ files.
    ASSERT_TRUE(writeFile(root + "/src/b.cpp", "int b() { return 0; }\n"));
    const QString withSrc = runCheck(root, c->command);
    EXPECT_TRUE(withSrc.contains("src/b.cpp")) << withSrc.toStdString();
}

TEST(AuditDialogV2, Ants7260OversizedAllowlistIsRefused) {
    QTemporaryDir tmp; ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    const QString path = root + "/.audit_allowlist.json";
    // Valid JSON, just over the 16 MiB every other audit state file is held to.
    const QString big = "{\"allowlist\": [], \"pad\": \""
        + QString(16 * 1024 * 1024 + 1, QLatin1Char('x')) + "\"}";
    ASSERT_TRUE(writeFile(path, big));
    const qint64 before = QFileInfo(path).size();
    Config cfg;
    Dlg dlg(root, nullptr, &cfg);
    EXPECT_FALSE(dlg.appendAllowlistEntry(
        mkFinding("r2", "src/a.cpp", 1, "m", "k"), QStringLiteral("why")))
        << "an allowlist over the size cap was read whole";
    EXPECT_EQ(QFileInfo(path).size(), before) << "the oversized allowlist was rewritten";
}
