// Workspace verb write safety and argument bounds — see spec.md. ANTS-5096.
// Source-scrape of src/remotecontrol_workspace.cpp.

#include <QFile>
#include <QFileInfo>
#include <QString>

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
    EXPECT_FALSE(b.contains(QStringLiteral("QIODevice::WriteOnly | QIODevice::Truncate")))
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
}
