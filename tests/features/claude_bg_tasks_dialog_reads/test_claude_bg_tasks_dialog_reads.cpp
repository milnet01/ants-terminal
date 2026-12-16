// Background tasks dialog reads what it checked — see spec.md. ANTS-5092.
// Source-scrape of src/claudebgtasksdialog.cpp.

#include <QFile>
#include <QFileInfo>
#include <QString>

#include <gtest/gtest.h>

namespace {

QString dialogSource() {
    QFile f(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/claudebgtasksdialog.cpp"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

QString functionBody(const QString &src, const QString &signature) {
    const int start = src.indexOf(signature);
    if (start < 0) return QString();
    const int end = src.indexOf(QStringLiteral("\n}\n"), start);
    if (end < 0) return QString();
    return src.mid(start, end - start);
}

}  // namespace

// INV-1
TEST(ClaudeBgTasksDialogReads, TailOpensTheValidatedPath) {
    const QString body = functionBody(dialogSource(), QStringLiteral("QString tailFile("));
    ASSERT_FALSE(body.isEmpty()) << "tailFile not found";
    EXPECT_FALSE(body.contains(QStringLiteral("QFile f(path)")))
        << "tailFile opens the unvalidated path";
    EXPECT_TRUE(body.contains(QStringLiteral("QFile f(safe)")));
}

// INV-2
TEST(ClaudeBgTasksDialogReads, FinishedOutputReadOnce) {
    const QString src = dialogSource();
    const QString rebuild = functionBody(src, QStringLiteral("void ClaudeBgTasksDialog::rebuild()"));
    ASSERT_FALSE(rebuild.isEmpty());
    EXPECT_TRUE(rebuild.contains(QStringLiteral("m_outputTails")))
        << "every rebuild re-reads finished tasks' output";
    const QString rewatch = functionBody(src, QStringLiteral("void ClaudeBgTasksDialog::rewatch()"));
    ASSERT_FALSE(rewatch.isEmpty());
    EXPECT_TRUE(rewatch.contains(QStringLiteral("!t.finished")))
        << "finished tasks' output files are still watched";
}

// INV-3
TEST(ClaudeBgTasksDialogReads, KeepsOneCopyOfOutput) {
    const QString rebuild = functionBody(dialogSource(),
                                         QStringLiteral("void ClaudeBgTasksDialog::rebuild()"));
    ASSERT_FALSE(rebuild.isEmpty());
    EXPECT_TRUE(rebuild.contains(QStringLiteral("m_outputTails.removeIf(")))
        << "output of tasks the tracker no longer lists is never dropped";
    QFile h(QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
            + QStringLiteral("/../../../src/claudebgtasksdialog.h"));
    ASSERT_TRUE(h.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString header = QString::fromUtf8(h.readAll());
    EXPECT_FALSE(header.contains(QStringLiteral("QString m_lastHtml")))
        << "the change check keeps a whole copy of the page HTML";
    EXPECT_TRUE(header.contains(QStringLiteral("m_lastHtmlHash")));
}

// INV-4
TEST(ClaudeBgTasksDialogReads, RereadsOnlyChangedOutput) {
    const QString rebuild = functionBody(dialogSource(),
                                         QStringLiteral("void ClaudeBgTasksDialog::rebuild()"));
    ASSERT_FALSE(rebuild.isEmpty());
    const int read = rebuild.indexOf(QStringLiteral("tailFile("));
    ASSERT_GE(read, 0) << "rebuild no longer reads output through tailFile";
    const QString beforeRead = rebuild.left(read);
    EXPECT_TRUE(beforeRead.contains(QStringLiteral("size != tail.size")))
        << "a running task's output is read without checking its size changed";
    EXPECT_TRUE(beforeRead.contains(QStringLiteral("mtimeMs != tail.mtimeMs")))
        << "a running task's output is read without checking its time changed";
    EXPECT_TRUE(rebuild.contains(QStringLiteral("!t.finished || !tail.settled")))
        << "a task resumed after it finished keeps showing its old output";
}
