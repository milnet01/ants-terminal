// Workspace verb write safety and argument bounds — see spec.md. ANTS-5096.
// Source-scrape of src/remotecontrol_workspace.cpp.

#include "remotecontrol.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QString>
#include <QTemporaryDir>

#include <gtest/gtest.h>

namespace {

QString source() {
    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/remotecontrol_workspace.cpp"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

// From `from` to the end of the function whose signature is `signature`.
QString span(const QString &from, const QString &signature) {
    const QString src = source();
    const int start = src.indexOf(from);
    const int sig = start < 0 ? -1 : src.indexOf(signature, start);
    if (sig < 0) return QString();
    const int end = src.indexOf(QStringLiteral("\n}\n"), sig);
    return end < 0 ? QString() : src.mid(start, end - start);
}

QString body(const QString &signature) {
    return span(signature, signature);
}

}  // namespace

// INV-1
TEST(WorkspaceVerbGuards, MutationProbeWritesAtomically) {
    // ANTS-7432 — the writes live in the MutationBatch phases above the verb.
    const QString b = span(QStringLiteral("struct MutationBatch {"),
                           QStringLiteral("QJsonDocument RemoteControl::cmdMutationProbe("));
    ASSERT_FALSE(b.isEmpty());
    // QFile truncates on WriteOnly alone, in any spelling, so the only object
    // opened for writing here may be the QSaveFile `w`.
    static const QRegularExpression writeOpen(QStringLiteral(
        "(\\w+)(?:\\.|->)open\\([^)]*(?:WriteOnly|ReadWrite|Truncate|Append|NewOnly)"));
    for (auto it = writeOpen.globalMatch(b); it.hasNext();) {
        EXPECT_EQ(it.next().captured(1).toStdString(), "w")
            << "a truncating write can leave the source file cut short";
    }
    EXPECT_FALSE(b.contains(QStringLiteral("ofstream")) || b.contains(QStringLiteral("fopen(")))
        << "a truncating write can leave the source file cut short";
    // The mutant write and the restore (ANTS-4975: per file, so not named
    // after `check.resolved` any more).
    EXPECT_GE(b.count(QStringLiteral("QSaveFile w(")), 2);
}

// INV-2
TEST(WorkspaceVerbGuards, BuildTargetForValidatesCmakePath) {
    const QString b = body(QStringLiteral("QJsonDocument RemoteControl::cmdBuildTargetFor("));
    ASSERT_FALSE(b.isEmpty());
    EXPECT_TRUE(b.contains(QStringLiteral("QStringLiteral(\"cmake_path\"));")))
        << "cmake_path is opened without path validation";
}

// INV-3
TEST(WorkspaceVerbGuards, FileOutlineCapsPaths) {
    const QString b = body(QStringLiteral("QJsonDocument RemoteControl::cmdFileOutline("));
    ASSERT_FALSE(b.isEmpty());
    EXPECT_TRUE(b.contains(QStringLiteral("paths.size() > kMaxOutlinePaths")))
        << "file_outline's paths array has no count cap";

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QJsonArray paths;
    for (int i = 0; i < 101; ++i) paths.append(QStringLiteral("f%1.cpp").arg(i));
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdFileOutline(
        {{QStringLiteral("caller_cwd"), QFileInfo(tmp.path()).canonicalFilePath()},
         {QStringLiteral("paths"), paths}}).object();
    EXPECT_EQ(out.value(QStringLiteral("code")).toString().toStdString(), "bad_args");
}

// INV-4 (ANTS-7468) — apply_edits' spelling lists, the rg output-cap choice,
// the rg argv head, the search-root resolution and the ANTS-5110 guard each
// have one home, and every former copy calls it.
TEST(WorkspaceVerbGuards, Ants7468FoldedCopiesHaveOneHome) {
    const QString src = source();
    ASSERT_FALSE(src.isEmpty());
    const auto count = [&src](const char *s) { return src.count(QString::fromUtf8(s)); };

    // F316 — each spelling of `old` and `new` is written once, in its list.
    for (const char *key : {"\"old_string\"", "\"old_text\"", "\"new_string\"", "\"new_text\""})
        EXPECT_EQ(count(key), 1) << key << " is spelled out more than once";

    // F327 — one cap choice, passed by all three rcRunRg callers.
    EXPECT_EQ(count(": kRgStdoutCapBytes"), 1) << "the rg output cap is chosen in more than one place";
    EXPECT_EQ(count("rcRgStdoutCap(m_rgStdoutCapOverride)"), 3);
    EXPECT_EQ(count("m_rgStdoutCapOverride"), 3) << "a caller reads the override without rcRgStdoutCap";
    // F327 — one rg argv head, used by all three.
    EXPECT_EQ(count("QStringLiteral(\"--json\")"), 1) << "the rg argv head is built in more than one place";
    EXPECT_EQ(count("QStringLiteral(\"--threads\")"), 1);
    EXPECT_EQ(count("rcRgJsonArgv(RgNoHeading::"), 3);

    // F318 — workspace_search and cited_by share one root resolution.
    EXPECT_EQ(count("expandGlobalConfigSentinel("), 1) << "the sentinel root is resolved in more than one place";
    for (const char *sig : {"QJsonDocument RemoteControl::cmdWorkspaceSearch(",
                            "QJsonDocument RemoteControl::cmdCitedBy("})
        EXPECT_TRUE(body(QString::fromUtf8(sig)).contains(QStringLiteral("rcSearchRoot(m_roots, req,")))
            << sig << " does not resolve its root through rcSearchRoot";

    // F328 — one not-a-regular-file test and one message; every site calls them.
    EXPECT_EQ(src.count(QRegularExpression(QStringLiteral(R"(!QFileInfo\([^)]*\)\.isFile\(\))"))), 1)
        << "the ANTS-5110 guard is written out in more than one place";
    EXPECT_EQ(count("is not a regular file\")"), 1) << "the ANTS-5110 message is written in more than one place";
    for (const char *sig : {"QJsonObject outlineOneFile(",
                            "std::optional<QJsonDocument> MutationBatch::recoverAndReadBaselines(",
                            "QJsonDocument RemoteControl::cmdReadLog(",
                            "QJsonDocument RemoteControl::cmdReadRegion(",
                            "QJsonDocument RemoteControl::cmdApplyEdits(",
                            "QJsonDocument RemoteControl::cmdBuildTargetFor("})
        EXPECT_TRUE(body(QString::fromUtf8(sig)).contains(QStringLiteral("rcNotRegularFile(")))
            << sig << " does not guard through rcNotRegularFile";
}
