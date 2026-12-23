// Background tasks dialog reads what it checked — see spec.md. ANTS-5092.
// Source-scrape of src/claudebgtasksdialog.cpp, plus the dialog run offscreen.

#include "claudebgtasks.h"
#include "claudebgtasksdialog.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include <QTextEdit>

#include <unistd.h>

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
    // The one read sits inside the finished/cache check's own block.
    EXPECT_EQ(rebuild.count(QStringLiteral("tailFile(")), 1);
    const int gate = rebuild.indexOf(QStringLiteral("if (!t.finished || !tail.settled) {"));
    ASSERT_GE(gate, 0) << "the finished-task check is gone";
    int close = rebuild.indexOf(QLatin1Char('{'), gate) + 1;
    for (int depth = 1; depth > 0 && close < rebuild.size(); ++close) {
        if (rebuild.at(close) == QLatin1Char('{')) ++depth;
        else if (rebuild.at(close) == QLatin1Char('}')) --depth;
    }
    EXPECT_TRUE(rebuild.mid(gate, close - gate).contains(QStringLiteral("tailFile(")))
        << "a finished task's output is read on every rebuild";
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

namespace {

QJsonObject message(const char *type, const QJsonObject &block) {
    return QJsonObject{{"type", type}, {"timestamp", "2026-01-01T00:00:00.000Z"},
                       {"message", QJsonObject{{"content", QJsonArray{block}}}}};
}

QJsonObject said(const QString &text) {
    return message("assistant", QJsonObject{{"type", "text"}, {"text", text}});
}

void put(const QString &path, const QJsonObject &record) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Append));
    f.write(QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n');
}

// What the dialog shows for an agent of session "s" whose output file links to
// `records`, written as the transcript of an agent of session `owner`.
QString shownFor(const QString &owner, const QList<QJsonObject> &records) {
    QTemporaryDir project;
    const QString tmpRoot = QStringLiteral("/tmp/claude-%1").arg(uint(::getuid()));
    QDir().mkpath(tmpRoot);
    QTemporaryDir tasks(tmpRoot + QStringLiteral("/ants-test-XXXXXX"));
    const QString sub = project.filePath(owner + QStringLiteral("/subagents"));
    EXPECT_TRUE(tasks.isValid() && QDir().mkpath(sub)
                && QDir().mkpath(project.filePath(QStringLiteral("s/subagents"))));
    const QString helper = sub + QStringLiteral("/agent-a1.jsonl");
    for (const QJsonObject &r : records) put(helper, r);
    const QString link = tasks.filePath(QStringLiteral("a1.output"));
    EXPECT_TRUE(QFile::link(helper, link));

    const QString main = project.filePath(QStringLiteral("s.jsonl"));
    put(main, message("assistant", QJsonObject{
        {"type", "tool_use"}, {"name", "Agent"}, {"id", "toolu_1"},
        {"input", QJsonObject{{"description", "helper"}}}}));
    QJsonObject launched = message("user", QJsonObject{
        {"type", "tool_result"}, {"tool_use_id", "toolu_1"}, {"content", "launched"}});
    launched.insert("toolUseResult", QJsonObject{
        {"status", "async_launched"}, {"agentId", "a1"}, {"outputFile", link}});
    put(main, launched);

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(main);
    EXPECT_EQ(tracker.tasks().size(), 1);
    ClaudeBgTasksDialog dlg(&tracker, QStringLiteral("Dark"));
    const auto *viewer = dlg.findChild<QTextEdit *>();
    return viewer ? viewer->toPlainText() : QString();
}

QJsonObject toolReply(int size) {
    return message("user", QJsonObject{{"type", "tool_result"},
                                       {"content", QString(size, QLatin1Char('x'))}});
}

}  // namespace

// INV-5 — ANTS-5908
TEST(ClaudeBgTasksDialogReads, AgentOutputLinkShowsItsTranscript) {
    EXPECT_TRUE(shownFor(QStringLiteral("s"), {said(QStringLiteral("helper says hello"))})
                    .contains(QStringLiteral("helper says hello")))
        << "an agent's output link is not read";
}

// INV-6 — ANTS-5908
TEST(ClaudeBgTasksDialogReads, AnotherSessionsAgentIsNotShown) {
    EXPECT_FALSE(shownFor(QStringLiteral("other"), {said(QStringLiteral("helper says hello"))})
                     .contains(QStringLiteral("helper says hello")))
        << "a record showed another session's agent";
}

// INV-7 — ANTS-5908
TEST(ClaudeBgTasksDialogReads, LongNewestRecordStillShowsText) {
    const QString shown = shownFor(QStringLiteral("s"),
        {said(QStringLiteral("helper says hello")), toolReply(900 * 1024)});
    EXPECT_TRUE(shown.contains(QStringLiteral("helper says hello")))
        << "a record longer than the window hid the text before it";
    const QString beyond = shownFor(QStringLiteral("s"),
        {said(QStringLiteral("helper says hello")), toolReply(9 * 1024 * 1024)});
    EXPECT_TRUE(beyond.contains(QStringLiteral("older output truncated")))
        << "a cut with no text left no note";
}

// INV-8 — ANTS-6314
TEST(ClaudeBgTasksDialogReads, MonitorPromisesNoOutput) {
    QTemporaryDir project;
    const QString main = project.filePath(QStringLiteral("s.jsonl"));
    put(main, message("assistant", QJsonObject{
        {"type", "tool_use"}, {"name", "Monitor"}, {"id", "toolu_1"},
        {"input", QJsonObject{{"description", "watch the log"}}}}));
    QJsonObject started = message("user", QJsonObject{
        {"type", "tool_result"}, {"tool_use_id", "toolu_1"}, {"content", "started"}});
    started.insert("toolUseResult", QJsonObject{{"taskId", "m1"}});
    put(main, started);
    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(main);
    ASSERT_EQ(tracker.tasks().size(), 1);
    ClaudeBgTasksDialog dlg(&tracker, QStringLiteral("Dark"));
    const auto *viewer = dlg.findChild<QTextEdit *>();
    ASSERT_NE(viewer, nullptr);
    const QString shown = viewer->toPlainText();
    EXPECT_FALSE(shown.contains(QStringLiteral("no output yet"))) << shown.toStdString();
    EXPECT_TRUE(shown.contains(QStringLiteral("a monitor keeps no output here")))
        << shown.toStdString();

    // An agent that has written no text yet still can.
    EXPECT_TRUE(shownFor(QStringLiteral("s"), {toolReply(1)})
                    .contains(QStringLiteral("no output yet")));
}
