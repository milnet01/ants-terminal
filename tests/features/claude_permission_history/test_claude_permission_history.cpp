// Feature-conformance test for the permission history — see spec.md.

#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"
#include "claudepermissions.h"
#include "claudepermissionsdialog.h"

#include <gtest/gtest.h>

#include <QAbstractItemModel>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QTreeView>

namespace {

using Outcome = ClaudePermission::Outcome;

QByteArray line(const QJsonObject &o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
}

// A call `second` seconds past noon and its result a minute later. An empty
// decision leaves the record without one.
QByteArray check(int second, const QString &tool, const QJsonObject &input,
                 const QJsonObject &decision) {
    const QString id = QStringLiteral("toolu_%1").arg(second);
    QJsonObject result{
        {"type", "user"},
        {"timestamp", QStringLiteral("2026-12-27T12:01:%1.000Z").arg(second, 2, 10, QLatin1Char('0'))},
        {"message", QJsonObject{{"content", QJsonArray{QJsonObject{
                                     {"type", "tool_result"}, {"tool_use_id", id}}}}}}};
    if (!decision.isEmpty()) result["permissionDecision"] = decision;
    return line({{"type", "assistant"},
                 {"timestamp", QStringLiteral("2026-12-27T12:00:%1.000Z").arg(second, 2, 10, QLatin1Char('0'))},
                 {"message", QJsonObject{{"content", QJsonArray{QJsonObject{
                                              {"type", "tool_use"}, {"id", id},
                                              {"name", tool}, {"input", input}}}}}}})
         + line(result);
}

QJsonObject decided(const QString &decision, const QString &source, const QString &reason = {}) {
    QJsonObject o{{"decision", decision}, {"source", source}};
    if (!reason.isEmpty()) o["reasonType"] = reason;
    return o;
}

QList<ClaudePermission> read(const QString &path) {
    const std::atomic_bool stop{false};
    return claudepermissions::read(path, stop);
}

// A chat with one refusal, one question to the user and a helper agent.
struct Chat {
    QTemporaryDir dir;
    QString path = dir.filePath(QStringLiteral("s.jsonl"));

    Chat() {
        const QString agent = dir.filePath(QStringLiteral("s/subagents/agent-1"));
        QDir().mkpath(QFileInfo(agent).path());
        using ants_test::writeFile;
        EXPECT_TRUE(writeFile(path,
            check(1, "Bash", {{"command", "make\nall"}}, decided("accept", "config", "mode"))
            + check(3, "Edit", {{"file_path", "/p/a.cpp"}}, decided("reject", "hook", "hook"))
            + check(4, "WebFetch", {{"url", "https://example.org"}},
                    {{"decision", "accept"}, {"source", "user_temporary"}, {"grantScope", "once"}})));
        EXPECT_TRUE(writeFile(agent + QStringLiteral(".jsonl"),
            check(2, "Read", {{"file_path", "/p/b.cpp"}}, decided("accept", "config", "rule"))));
        EXPECT_TRUE(writeFile(agent + QStringLiteral(".meta.json"),
            line({{"agentType", "Explore"}, {"description", "Find the parser"}})));
    }
};

QString summaryOf(const ClaudePermissionsDialog &dlg) {
    const auto *label = dlg.findChild<QLabel *>(QStringLiteral("permissionsSummary"));
    QElapsedTimer t;
    t.start();
    while (label->text().endsWith(QStringLiteral("…")) && t.elapsed() < 30000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    return label->text();
}

}  // namespace

TEST(ClaudePermissionHistory, Inv1TellsWhoSettledIt) {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("s.jsonl"));
    const auto with = [](QJsonObject o, const QString &key, const QString &value) {
        o[key] = value;
        return o;
    };
    const struct { QJsonObject decision; Outcome outcome; bool asked; QString why; } cases[] = {
        {decided("accept", "config", "mode"), Outcome::Allowed, false, "The permission mode"},
        {decided("accept", "config"), Outcome::Allowed, false, "No permission needed"},
        {decided("accept", "config", "subcommandResults"), Outcome::Allowed, false,
         "Each part of the command was checked"},
        {decided("accept", "user_permanent", "rule"), Outcome::Allowed, false, "A rule in the settings"},
        {with(decided("accept", "config", "rule"), "ruleSource", "cliArg"), Outcome::Allowed, false,
         "A rule given when Claude Code was started"},
        {decided("accept", "user_temporary"), Outcome::YouAllowed, true, "You answered"},
        {with(decided("accept", "user_temporary"), "grantScope", "once"), Outcome::YouAllowed, true,
         "You answered, for this once"},
        {with(decided("accept", "user_permanent"), "grantScope", "session"), Outcome::YouAllowed, true,
         "You answered, for later calls too"},
        {decided("reject", "user_reject"), Outcome::YouRefused, true, "You answered"},
        {decided("reject", "hook", "hook"), Outcome::Refused, false, "A hook"},
        {decided("reject", "config", "classifier"), Outcome::Refused, false, "The automatic check"},
        {decided("reject", "config", "safetyCheck"), Outcome::Refused, false, "A safety check"},
        {decided("reject", "config", "other"), Outcome::Refused, false, "Claude Code itself"},
        {decided("reject", "config", "newWord"), Outcome::Refused, false, "newWord"},
    };
    for (const auto &c : cases) {
        ASSERT_TRUE(ants_test::writeFile(path, check(1, "Bash", {{"command", "ls"}}, c.decision)));
        const QList<ClaudePermission> got = read(path);
        const std::string label = QJsonDocument(c.decision).toJson().toStdString();
        ASSERT_EQ(got.size(), 1) << label;
        EXPECT_EQ(got.first().outcome, c.outcome) << label;
        EXPECT_EQ(got.first().asked(), c.asked) << label;
        EXPECT_EQ(got.first().why.toStdString(), c.why.toStdString()) << label;
    }
}

TEST(ClaudePermissionHistory, Inv2ListsHelperAgentsNewestFirst) {
    const Chat chat;
    QStringList got;
    for (const ClaudePermission &p : read(chat.path))
        got << QStringList{p.tool, p.target, p.agent}.join(QLatin1Char('|'));
    EXPECT_EQ(got, (QStringList{"WebFetch|https://example.org|", "Edit|/p/a.cpp|",
                                "Read|/p/b.cpp|Find the parser", "Bash|make all|"}))
        << got.join(QLatin1Char('\n')).toStdString();
    EXPECT_EQ(QDateTime::fromMSecsSinceEpoch(read(chat.path).first().atMs).toUTC().time(),
              QTime(12, 0, 4)) << "the time Claude asked, not the time the tool finished";
}

TEST(ClaudePermissionHistory, Inv3ShortTargetsAndOnlyChecks) {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("s.jsonl"));
    ASSERT_TRUE(ants_test::writeFile(path,
        check(1, "Bash", {{"command", QString(5000, QLatin1Char('x'))}}, decided("accept", "config", "mode"))
        + check(2, "Bash", {{"command", "ls"}}, {})
        + check(3, "AskUserQuestion", {{"questions", QJsonArray{}}}, decided("accept", "user_temporary"))
        + check(4, "mcp__browser__click", {{"ref", "e12"}, {"count", 2}}, decided("accept", "user_temporary"))));
    const QList<ClaudePermission> got = read(path);
    ASSERT_EQ(got.size(), 2);
    EXPECT_EQ(got.first().target, QStringLiteral(R"({"count":2,"ref":"e12"})"));
    EXPECT_EQ(got.last().target, QString(300, QLatin1Char('x')) + QStringLiteral("…"));
}

TEST(ClaudePermissionHistory, Inv4TheWindowFilters) {
    const Chat chat;
    ClaudePermissionsDialog dlg(chat.path, QStringLiteral("Dark"));
    const QString all = QStringLiteral("Checks: 4. Refused: 1. You were asked: 1.");
    EXPECT_EQ(summaryOf(dlg), all);
    const QAbstractItemModel &shown = *dlg.findChild<QTreeView *>(QStringLiteral("permissionsList"))->model();
    auto *which = dlg.findChild<QComboBox *>(QStringLiteral("permissionsWhich"));
    auto *search = dlg.findChild<QLineEdit *>(QStringLiteral("permissionsSearch"));
    const auto tools = [&shown] {
        QStringList out;
        for (int row = 0; row < shown.rowCount(); ++row) out << shown.index(row, 2).data().toString();
        return out.join(QLatin1Char(' ')).toStdString();
    };
    EXPECT_EQ(tools(), "WebFetch Edit Read Bash");
    which->setCurrentIndex(which->findText(QStringLiteral("Refused")));
    EXPECT_EQ(tools(), "Edit");
    which->setCurrentIndex(which->findText(QStringLiteral("You were asked")));
    EXPECT_EQ(tools(), "WebFetch");
    which->setCurrentIndex(0);
    const struct { QString text; std::string shown; } searches[] = {
        {"PARSER", "Read"}, {"make", "Bash"}, {"webfetch", "WebFetch"},
        {"a hook", "Edit"}, {"you allowed", "WebFetch"}, {"no such text", ""}};
    for (const auto &s : searches) {
        search->setText(s.text);
        EXPECT_EQ(tools(), s.shown) << s.text.toStdString();
    }
    EXPECT_EQ(summaryOf(dlg), all);

    ClaudePermissionsDialog none(chat.dir.filePath(QStringLiteral("none.jsonl")), QStringLiteral("Dark"));
    EXPECT_TRUE(summaryOf(none).startsWith(QStringLiteral("This chat records no permission checks")))
        << summaryOf(none).toStdString();
}

// menu.exec() blocks, so the wiring is read from the source.
TEST(ClaudePermissionHistory, Inv5TheTabMenuOpensItsOwnTab) {
    const std::string menu = ants_test::stripComments(ants_test::slurpFunctionBody(
        ants_test::slurpMainWindow(), "void MainWindow::showTabColorMenu("));
    for (const char *part : {"terminal = terminalAtTab(tabIndex)", "sessionPathOf(terminal).isEmpty()",
                             "if (terminal) showClaudePermissions(terminal)"})
        EXPECT_NE(menu.find(part), std::string::npos) << part;
}
