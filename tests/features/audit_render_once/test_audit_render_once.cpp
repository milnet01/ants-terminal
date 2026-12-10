// ANTS-7312 — the audit results render does each piece of work once. See spec.md.

#include "auditdialog.h"
#include "config.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>

namespace {

bool git(const QString &cwd, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(cwd);
    p.start(QStringLiteral("git"),
            QStringList{QStringLiteral("-c"), QStringLiteral("user.name=t"),
                        QStringLiteral("-c"), QStringLiteral("user.email=t@example.invalid"),
                        QStringLiteral("-c"), QStringLiteral("commit.gpgsign=false")} + args);
    return p.waitForFinished(30000) && p.exitStatus() == QProcess::NormalExit
        && p.exitCode() == 0;
}

class Dlg : public AuditDialog {
public:
    using AuditDialog::indexByFileName;
    using AuditDialog::visibleSinceBaseline;
};

// Counts the dialog's direct children as they come and go: each blame job is
// a QProcess parented to the dialog and deleted when it finishes.
struct ChildCounter : QObject {
    int added = 0;
    int removed = 0;
    bool eventFilter(QObject *, QEvent *e) override {
        if (e->type() == QEvent::ChildAdded) ++added;
        if (e->type() == QEvent::ChildRemoved) ++removed;
        return false;
    }
};

}  // namespace

// INV-1
TEST(AuditRenderOnce, RenderWhileBlameRunsStartsNoSecondJob) {
    if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty())
        GTEST_SKIP() << "git not on PATH";
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QFileInfo(tmp.path()).canonicalFilePath();
    ASSERT_TRUE(git(root, {QStringLiteral("init"), QStringLiteral("-q")}));

    CheckResult r;
    r.checkId = QStringLiteral("c");
    r.checkName = QStringLiteral("C");
    constexpr int kFiles = 6;   // more than kMaxBlameJobs (4) run at once
    for (int i = 0; i < kFiles; ++i) {
        const QString name = QStringLiteral("f%1.txt").arg(i);
        QFile f(root + QLatin1Char('/') + name);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("a\nb\n");
        Finding fd;
        fd.checkId = r.checkId;
        fd.file = name;
        fd.line = 1;
        fd.message = QStringLiteral("m");
        fd.dedupKey = QStringLiteral("k%1").arg(i);
        r.findings << fd;
    }
    ASSERT_TRUE(git(root, {QStringLiteral("add"), QStringLiteral("-A")}));
    ASSERT_TRUE(git(root, {QStringLiteral("commit"), QStringLiteral("-q"),
                           QStringLiteral("-m"), QStringLiteral("init")}));

    Config cfg;
    AuditDialog dlg(root, nullptr, &cfg);
    ChildCounter children;
    dlg.installEventFilter(&children);
    dlg.requestAiTriageForTest({r}, QString());   // render: four jobs start
    dlg.requestAiTriageForTest({r}, QString());   // render again while they run
    QElapsedTimer t;
    t.start();
    while ((children.added == 0 || children.removed < children.added)
           && t.elapsed() < 30000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    dlg.removeEventFilter(&children);
    EXPECT_EQ(children.removed, children.added) << "blame jobs still running after 30 s";
    EXPECT_EQ(children.added, kFiles)
        << "a line whose blame job was running was queued for a second job";
}

// INV-2
TEST(AuditRenderOnce, FileNameIndexAgreesWithTheFullScan) {
    QHash<QString, QSet<int>> recent;
    recent.insert(QStringLiteral("src/a/foo.cpp"), {1, 2});
    recent.insert(QStringLiteral("lib/foo.cpp"), {3});
    recent.insert(QStringLiteral("src/barfoo.cpp"), {4});
    recent.insert(QStringLiteral("foo.cpp"), {5});
    recent.insert(QStringLiteral("a/x.cpp"), {1});   // two keys a bare
    recent.insert(QStringLiteral("b/x.cpp"), {2});   // "x.cpp" suffix-matches
    for (int i = 0; i < 200; ++i)
        recent.insert(QStringLiteral("gen/d%1/f%2.cpp").arg(i % 7).arg(i), {i});
    const QHash<QString, QStringList> index = Dlg::indexByFileName(recent);
    const QSet<QString> baseline{QStringLiteral("old")};
    const QStringList files{
        QStringLiteral("foo.cpp"), QStringLiteral("a/foo.cpp"),
        QStringLiteral("x/src/a/foo.cpp"), QStringLiteral("barfoo.cpp"),
        QStringLiteral("oo.cpp"), QStringLiteral("./lib/foo.cpp"),
        QStringLiteral("x.cpp"), QStringLiteral("f10.cpp"),
        QStringLiteral("gen/d3/f10.cpp"), QStringLiteral("missing.cpp"), QString()};
    for (const QString &file : files) {
        for (const QString &key : {QStringLiteral("k"), QStringLiteral("old")}) {
            for (int line : {0, 1, 2, 3, 4, 5, 10, 11}) {
                Finding f;
                f.file = file;
                f.line = line;
                f.dedupKey = key;
                EXPECT_EQ(Dlg::visibleSinceBaseline(f, recent, baseline, &index),
                          Dlg::visibleSinceBaseline(f, recent, baseline))
                    << file.toStdString() << ":" << line << " " << key.toStdString();
            }
        }
    }
}
