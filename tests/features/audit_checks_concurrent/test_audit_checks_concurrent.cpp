// ANTS-7313 — audit checks run side by side, and stopping one never waits.
// Contract: spec.md beside this file.

#include "auditdialog.h"
#include "config.h"

#include <gtest/gtest.h>
#include "../../_support/xdg_guard.h"

#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QElapsedTimer>
#include <QPointer>
#include <QProcess>
#include <QTemporaryDir>

#include <algorithm>
#include <functional>

namespace {

AuditCheck shellCheck(const QString &id, const QString &command, bool light,
                      int timeoutMs = 30000) {
    AuditCheck c;
    c.id = id;
    c.name = id;
    c.command = command;
    c.light = light;
    c.timeoutMs = timeoutMs;
    return c;
}

// Runs the event loop until the run ends, calling each() between batches of
// events. Returns the largest gap between two batches, in ms: how long one
// slot held the GUI thread.
qint64 runToEnd(AuditDialog &dlg, int limitMs, const std::function<void()> &each = {}) {
    QElapsedTimer t;
    t.start();
    qint64 last = 0, maxGap = 0;
    while (!dlg.runFinishedForTest() && t.elapsed() < limitMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        const qint64 now = t.elapsed();
        maxGap = std::max(maxGap, now - last);
        last = now;
        if (each) each();
    }
    return maxGap;
}

void spin(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
}

// A check process still running when the dialog closes frees itself once it
// ends (~AuditDialog). One still waiting when the test binary exits is a
// leak to LeakSanitizer, so the test waits for each. Declare this before the
// dialog: it then runs after the dialog closes.
class FreedAtEnd {
public:
    void add(const AuditDialog &dlg) {
        for (QProcess *p : dlg.findChildren<QProcess *>()) m_procs << p;
    }
    ~FreedAtEnd() {
        QElapsedTimer t;
        t.start();
        while (!allFreed() && t.elapsed() < 5000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        EXPECT_TRUE(allFreed()) << "a stopped check's process was never freed";
    }

private:
    bool allFreed() const {
        return std::all_of(m_procs.begin(), m_procs.end(),
                           [](const QPointer<QProcess> &p) { return p.isNull(); });
    }
    QList<QPointer<QProcess>> m_procs;
};

}  // namespace

// INV-1
TEST(AuditChecksConcurrent, CancelDoesNotWaitForAProcessIgnoringTerm) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    Config cfg;
    FreedAtEnd freed;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    const QString stubborn = QStringLiteral("trap '' TERM; sleep 30");
    dlg.runChecksForTest({shellCheck("a", stubborn, true), shellCheck("b", stubborn, true),
                          shellCheck("c", stubborn, true)});
    spin(300);   // let bash install its traps
    ASSERT_EQ(dlg.checksInFlightForTest(), (QStringList{"a", "b", "c"}));

    QElapsedTimer t;
    t.start();
    dlg.cancelForTest();
    EXPECT_LT(t.elapsed(), 400) << "Cancel waited for the stopped processes";
    freed.add(dlg);
    EXPECT_TRUE(dlg.runFinishedForTest());
    // Each check cut short gets its own warning row, in catalogue order.
    ASSERT_EQ(dlg.resultsForTest().size(), 3);
    for (int i = 0; i < 3; ++i) {
        EXPECT_TRUE(dlg.resultsForTest().at(i).warning);
        EXPECT_EQ(dlg.resultsForTest().at(i).checkId, QString(QChar('a' + i)));
    }
}

// INV-2
TEST(AuditChecksConcurrent, TimeoutDoesNotHoldTheEventLoop) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    Config cfg;
    FreedAtEnd freed;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    dlg.runChecksForTest({shellCheck("stubborn", "trap '' TERM; sleep 30", false, 300)});
    const qint64 maxGap = runToEnd(dlg, 10000);
    freed.add(dlg);
    ASSERT_TRUE(dlg.runFinishedForTest()) << "the timed-out check never ended";
    EXPECT_LT(maxGap, 400) << "stopping the timed-out check held the event loop";
    ASSERT_EQ(dlg.resultsForTest().size(), 1);
    EXPECT_TRUE(dlg.resultsForTest().first().output.contains(QStringLiteral("Timed out")));
}

// INV-3
TEST(AuditChecksConcurrent, LightChecksRunSideBySide) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    QList<AuditCheck> checks;
    for (int i = 0; i < 5; ++i)
        checks << shellCheck(QStringLiteral("light%1").arg(i), "sleep 0.6", true);
    QElapsedTimer t;
    t.start();
    dlg.runChecksForTest(checks);
    qsizetype most = 0;
    runToEnd(dlg, 20000, [&] { most = std::max(most, dlg.checksInFlightForTest().size()); });
    ASSERT_TRUE(dlg.runFinishedForTest());
    EXPECT_EQ(most, qsizetype(AuditDialog::kMaxLightChecks));
    EXPECT_LT(t.elapsed(), 2400) << "five 0.6 s checks took as long as running them in turn";
    EXPECT_EQ(dlg.resultsForTest().size(), 5);
}

// INV-4
TEST(AuditChecksConcurrent, AHeavyCheckRunsAlone) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    dlg.runChecksForTest({shellCheck("before", "sleep 0.3", true),
                          shellCheck("heavy", "sleep 0.3", false),
                          shellCheck("after", "sleep 0.3", true)});
    bool sawHeavy = false, heavyShared = false;
    runToEnd(dlg, 20000, [&] {
        const QStringList ids = dlg.checksInFlightForTest();
        if (!ids.contains(QStringLiteral("heavy"))) return;
        sawHeavy = true;
        if (ids.size() > 1) heavyShared = true;
    });
    ASSERT_TRUE(dlg.runFinishedForTest());
    EXPECT_TRUE(sawHeavy);
    EXPECT_FALSE(heavyShared) << "a check that is not light ran beside another";
}

// INV-5
TEST(AuditChecksConcurrent, ResultsKeepCatalogueOrder) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    dlg.runChecksForTest({shellCheck("slow", "sleep 0.5", true),
                          shellCheck("fast", "true", true)});
    runToEnd(dlg, 20000);
    ASSERT_TRUE(dlg.runFinishedForTest());
    ASSERT_EQ(dlg.resultsForTest().size(), 2);
    EXPECT_EQ(dlg.resultsForTest().at(0).checkId, QStringLiteral("slow"));
    EXPECT_EQ(dlg.resultsForTest().at(1).checkId, QStringLiteral("fast"));
}

// INV-6 — ANTS-7978
TEST(AuditChecksConcurrent, ATimeoutKeepsWhatWasFound) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid());
    Config cfg;
    FreedAtEnd freed;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    AuditCheck c = shellCheck("grouped",
                              "echo 'src/a.cpp:3: broken'; echo 'ants-audit: checked 20 of 50 files';"
                              " printf 'src/b.cpp:4: half a li'; sleep 30", false, 1500);
    c.filter.dropIfContains = {QStringLiteral("ants-audit: checked ")};
    dlg.runChecksForTest({c});
    runToEnd(dlg, 20000);
    freed.add(dlg);
    ASSERT_TRUE(dlg.runFinishedForTest());
    ASSERT_EQ(dlg.resultsForTest().size(), 1);
    const CheckResult r = dlg.resultsForTest().first();
    EXPECT_FALSE(r.warning);
    ASSERT_EQ(r.findings.size(), 1) << r.output.toStdString();
    EXPECT_EQ(r.findings.first().file, QStringLiteral("src/a.cpp"));
    EXPECT_TRUE(r.incomplete.contains(QStringLiteral("Timed out (1s)"))) << r.incomplete.toStdString();
    EXPECT_TRUE(r.incomplete.contains(QStringLiteral("20 of 50 files checked, 30 left")))
        << r.incomplete.toStdString();
    // Both saved reports say so too.
    const QJsonObject invocation = QJsonDocument::fromJson(dlg.sarifForTest().toUtf8())
        .object().value(QStringLiteral("runs")).toArray().first().toObject()
        .value(QStringLiteral("invocations")).toArray().first().toObject();
    EXPECT_FALSE(invocation.value(QStringLiteral("executionSuccessful")).toBool(true));
    EXPECT_EQ(invocation.value(QStringLiteral("toolExecutionNotifications")).toArray().size(), 1);
    EXPECT_TRUE(dlg.htmlForTest().contains(QStringLiteral("20 of 50 files checked")));
}

// INV-6 — ANTS-8025. Each tool that reads file by file gets its files in
// groups and says how far it got; every file is read once.
TEST(AuditChecksConcurrent, FileByFileToolsReportEachGroup) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    QTemporaryDir tools;
    ASSERT_TRUE(project.isValid() && tools.isValid());
    const QDir root(project.path());
    ASSERT_TRUE(root.mkpath(QStringLiteral("build")));
    const auto put = [](const QString &path, const QByteArray &text) {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(text);
    };
    for (int i = 0; i < 7; ++i)
        for (const char *ext : {"cpp", "py", "sh", "lua"})
            put(root.filePath(QStringLiteral("a file%1.%2").arg(i).arg(QLatin1String(ext))), "x\n");
    // clazy is offered only for a Qt project.
    put(root.filePath(QStringLiteral("CMakeLists.txt")), "find_package(Qt6 COMPONENTS Core)\n");
    QByteArray db = "[";
    for (int i = 0; i < 7; ++i)
        db += (i ? "," : "") + QByteArray("{\"file\": \"a file") + QByteArray::number(i) + ".cpp\"}\n";
    put(root.filePath(QStringLiteral("build/compile_commands.json")), db + "]");
    // The fake tool names each file it was given; its flags name none.
    const QStringList ids{QStringLiteral("cppcheck"), QStringLiteral("clang-tidy"),
                          QStringLiteral("clazy-standalone"), QStringLiteral("pylint"),
                          QStringLiteral("shellcheck"), QStringLiteral("luacheck")};
    for (const QString &tool : ids) {
        const QString path = tools.filePath(tool);
        put(path, "#!/bin/sh\nfor a; do case $a in *file*) echo \"$a:3:1: warning: found\";; esac; done\n");
        ASSERT_TRUE(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    }
    env.setEnv("PATH", tools.path().toLocal8Bit() + ':' + qgetenv("PATH"));

    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    int seen = 0;
    for (const AuditCheck &c : dlg.checksForTest()) {
        if (!QStringList{QStringLiteral("cppcheck"), QStringLiteral("clang_tidy"),
                         QStringLiteral("clazy"), QStringLiteral("pylint"),
                         QStringLiteral("shellcheck"), QStringLiteral("luacheck")}.contains(c.id))
            continue;
        ++seen;
        QProcess p;
        p.setWorkingDirectory(project.path());
        p.start(QStringLiteral("bash"), {QStringLiteral("-c"), c.command});
        ASSERT_TRUE(p.waitForFinished(20000)) << c.id.toStdString();
        const QString out = QString::fromUtf8(p.readAllStandardOutput());
        for (int i = 0; i < 7; ++i)
            EXPECT_EQ(out.count(QStringLiteral("a file%1.").arg(i)), 1)
                << c.id.toStdString() << ": " << out.toStdString();
        EXPECT_TRUE(out.trimmed().endsWith(QStringLiteral("ants-audit: checked 7 of 7 files")))
            << c.id.toStdString() << ": " << out.toStdString();
        const AuditEngine::FilterResult kept = AuditEngine::applyFilter(out, c.filter, project.path());
        EXPECT_FALSE(kept.body.contains(QStringLiteral("ants-audit: checked")))
            << c.id.toStdString() << " reports its progress lines as findings";
    }
    EXPECT_EQ(seen, 6) << "a check is missing: " << dlg.notOfferedForTest().join(u';').toStdString();
}
