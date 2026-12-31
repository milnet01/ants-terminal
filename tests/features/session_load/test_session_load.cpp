// Checks the startup inventory and the Context window's summary.
#include "sessionload.h"
#include "configpaths.h"
#include "sessioncostverb.h"
#include "../../_support/testfiles.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>

namespace {
struct Project {
    QTemporaryDir temp;
    QString root = temp.path() + "/repo";
    QString home = temp.path() + "/config";
    QByteArray previous = qgetenv("CLAUDE_CONFIG_DIR");
    QString memory;

    Project() {
        qputenv("CLAUDE_CONFIG_DIR", home.toUtf8());
        memory = ConfigPaths::claudeProjectMemory(SessionCost::folderNameFor(root));
        QDir().mkpath(root + "/.git");
    }
    ~Project() {
        if (previous.isNull()) qunsetenv("CLAUDE_CONFIG_DIR");
        else qputenv("CLAUDE_CONFIG_DIR", previous);
    }
    void put(const QString &path, const QByteArray &data = "Test") {
        ASSERT_TRUE(ants_test::writeFile(path, data)) << path.toStdString();
    }
};

QStringList column(const QJsonObject &report, QString array, QString field) {
    QStringList values;
    for (const auto row : report.value(array).toArray())
        values << row.toObject().value(field).toString();
    return values;
}

TEST(SessionLoad, Order) {
    Project p;
    p.put(p.home + "/CLAUDE.md");
    p.put(p.temp.path() + "/CLAUDE.md");
    p.put(p.root + "/CLAUDE.md", "<!-- @hidden -->Test\n@one\\ file.md\n`@code` \"@quoted\" @\"quoted\"\n~~~\n@skip\n~~~\n");
    p.put(p.root + "/one file.md", "@two");
    p.put(p.root + "/two", "@three");
    p.put(p.root + "/three", "@four");
    p.put(p.root + "/four", "@five");
    p.put(p.root + "/five");
    p.put(p.root + "/.claude/CLAUDE.md");
    p.put(p.root + "/CLAUDE.local.md");
    p.put(p.root + "/below/CLAUDE.md");
    p.put(p.root + "/AGENTS.md");
    p.put(p.home + "/rules/u.md");
    p.put(p.root + "/.claude/rules/sub/later.md", "---\npaths: [src/*]\n---\nLater");
    p.put(p.root + "/rule.md");
    ASSERT_TRUE(QFile::link(p.root + "/rule.md", p.root + "/.claude/rules/r.md"));
    const auto r = SessionLoad::run(p.root);
    EXPECT_EQ(column(r, "files", "file"), (QStringList{
        p.home + "/CLAUDE.md", p.temp.path() + "/CLAUDE.md", p.root + "/CLAUDE.md",
        p.root + "/one file.md", p.root + "/two", p.root + "/three", p.root + "/four",
        p.root + "/.claude/CLAUDE.md", p.root + "/CLAUDE.local.md", p.home + "/rules/u.md",
        p.root + "/.claude/rules/r.md"}));
    EXPECT_TRUE(r.value("findings").toArray().isEmpty()) << QJsonDocument(r).toJson().toStdString();
    EXPECT_EQ(r.value("files").toArray().at(2).toObject().value("lines").toInt(), 6);
}

TEST(SessionLoad, SettingsAndLimits) {
    Project p;
    p.put(p.root + "/AGENTS.md");
    p.put(p.memory);
    p.put(p.root + "/.claude/rules/skip.md");
    p.put(p.root + "/.claude/rules/group/skip.md");
    p.put(p.root + "/.claude/settings.local.json",
          R"({"autoMemoryEnabled":false,"claudeMdExcludes":["**/rules/**/*.md"]})");
    const auto r = SessionLoad::run(p.root);
    EXPECT_EQ(column(r, "files", "file"), QStringList{p.root + "/AGENTS.md"});
    EXPECT_EQ(r.value("total").toObject().value("tokens").toInt(), 1);
    p.put(p.root + "/CLAUDE.md", QByteArray(4194305, 'x'));
    const auto huge = SessionLoad::run(p.root);
    EXPECT_TRUE(huge.value("truncated").toBool());
    EXPECT_EQ(huge.value("files").toArray().size(), 0);
}

TEST(SessionLoad, Memory) {
    Project p;
    p.put(p.memory, "[index](index.md) [gone](gone.md)\n" + QByteArray("line\n").repeated(299));
    const QString dir = QFileInfo(p.memory).absolutePath();
    p.put(dir + "/index.md", "[topic](topic.md)");
    p.put(dir + "/topic.md");
    p.put(dir + "/forgot.md");
    QDir().mkpath(p.root + "/sub");
    auto r = SessionLoad::run(p.root + "/sub");
    EXPECT_EQ(r.value("total").toObject().value("lines").toInt(), 200);
    EXPECT_EQ(column(r, "findings", "kind"), (QStringList{"cut_off", "missing_target", "not_listed"}));
    EXPECT_EQ(r.value("findings").toArray().at(0).toObject().value("line").toInt(), 201);
    EXPECT_EQ(column(r, "findings", "file").value(2), dir + "/forgot.md");
    p.put(p.memory, QByteArray(26000, 'x'));
    r = SessionLoad::run(p.root);
    EXPECT_EQ(r.value("total").toObject().value("bytes").toInt(), 25 * 1024);
    EXPECT_EQ(r.value("findings").toArray().at(0).toObject().value("line").toInt(), 1);
}

TEST(SessionLoad, Findings) {
    Project p;
    const QByteArray sentence = "Keep the build artifacts outside the working tree when testing changes.";
    p.put(p.root + "/CLAUDE.md", "<!-- secret -->- " + sentence + "\n1.  " + sentence.toUpper()
          + "\nWe discuss obsolete flags.\n# Superseded by another guide\n## Obsolete: Setup\n@missing.md\n" + QByteArray(200, '\n'));
    auto r = SessionLoad::run(p.root);
    EXPECT_EQ(column(r, "findings", "kind"), (QStringList{"too_long", "doubled", "replaced", "replaced", "missing_target"}));
    EXPECT_EQ(r.value("findings").toArray().at(0).toObject().value("severity").toString(), "hint");
    EXPECT_FALSE(QJsonDocument(r).toJson().toLower().contains(sentence.toLower()));
    p.put(p.root + "/CLAUDE.md", QByteArray(40001, 'x'));
    r = SessionLoad::run(p.root);
    EXPECT_EQ(r.value("findings").toArray().at(0).toObject().value("severity").toString(), "warning");
}

TEST(SessionLoad, Summary) {
    Project p;
    for (int i = 1; i <= 6; ++i)
        p.put(p.root + "/.claude/rules/<" + QString::number(i) + ">.md", QByteArray(i * 4, 'x'));
    const QString html = SessionLoad::summary(SessionLoad::run(p.root));
    EXPECT_TRUE(html.contains("No issues found") && html.contains("21")) << html.toStdString();
    EXPECT_EQ(html.count("<a href="), 5);
    EXPECT_TRUE(html.contains("&lt;6&gt;") && !html.contains("&lt;1&gt;")) << html.toStdString();
}

TEST(SessionLoad, WrappedListAndCode) {
    Project p;
    p.put(p.root + "/CLAUDE.md",
          "- Keep release notes short.\n  Mention changed defaults. Include rollback steps.\n"
          "The example spans `two\n@ignored` lines.\n");
    p.put(p.root + "/.claude/rules/team.md",
          "* Keep release notes short. Mention changed defaults. Include rollback steps.\n");
    const auto r = SessionLoad::run(p.root);
    EXPECT_EQ(column(r, "findings", "kind"), QStringList{"doubled"});
    EXPECT_EQ(column(r, "findings", "file"), QStringList{p.root + "/.claude/rules/team.md"});
}

TEST(SessionLoad, SafePaths) {
    Project p;
    const QString rules = p.root + "/.claude/rules";
    const QByteArray token = QByteArray("ghp_") + QByteArray(36, 'a');
    p.put(rules + "/" + token + "\n.md", "@missing");
    p.put(p.temp.path() + "/outside.md");
    ASSERT_TRUE(QFile::link(p.temp.path() + "/outside.md", rules + "/escape.md"));
    ASSERT_TRUE(QFile::link(rules, rules + "/loop"));
    const auto r = SessionLoad::run(p.root);
    EXPECT_TRUE(r.value("truncated").toBool());
    EXPECT_EQ(r.value("files").toArray().size(), 1);
    EXPECT_FALSE(QJsonDocument(r).toJson().contains(token));
    const auto html = SessionLoad::summary(r);
    EXPECT_FALSE(html.contains(QString::fromLatin1(token)) || html.contains('\n')) << "Unsafe link text";
    EXPECT_EQ(column(r, "findings", "kind"), QStringList{"skipped_link"});
    EXPECT_EQ(column(r, "findings", "file"), QStringList{rules + "/escape.md"});
    EXPECT_EQ(html.count("<a href="), 2);
}

TEST(SessionLoad, ImportedGuideAndIndex) {
    Project p;
    p.put(p.temp.path() + "/CLAUDE.md", "@guide.md");
    p.put(p.temp.path() + "/guide.md", "Read");
    p.put(p.root + "/CLAUDE.md", "<!-- ignore -->Ready");
    p.put(p.memory, "[Topic index](topics.md)\n");
    const QString dir = QFileInfo(p.memory).absolutePath();
    p.put(dir + "/topics.md", "[Overview](overview.md)");
    p.put(dir + "/overview.md");
    const auto r = SessionLoad::run(p.root);
    EXPECT_EQ(column(r, "files", "file"), (QStringList{p.temp.path() + "/CLAUDE.md",
        p.temp.path() + "/guide.md", p.root + "/CLAUDE.md", p.memory}));
    EXPECT_EQ(r.value("total").toObject().value("bytes").toInt(), 43);
    EXPECT_TRUE(r.value("findings").toArray().isEmpty()) << QJsonDocument(r).toJson().toStdString();
}

TEST(SessionLoad, BothServers) {
    const auto registry = ants_test::slurpFile(ANTS_MCP_REGISTRY_SOURCE);
    const auto shared = ants_test::slurpFunctionBody(registry,
        "void registerRcForwards(ToolSink &sink, const RemoteControlGetter &rc) {");
    EXPECT_NE(shared.find("registerToolProvider(\"session_load\""), std::string::npos);
    const auto ci = ants_test::slurpClaudeIntegration();
    EXPECT_NE(ci.find("t[\"name\"] = \"session_load\""), std::string::npos);
    EXPECT_NE(ci.find("toolName == QStringLiteral(\"session_load\")) return C::Required"), std::string::npos);
}

TEST(SessionLoad, HugeMemoryStillHasAPrefix) {
    Project p;
    p.put(p.memory, QByteArray("keep\n").repeated(200) + QByteArray(4194305, 'x'));
    p.put(QFileInfo(p.memory).path() + "/topic.md");
    const auto r = SessionLoad::run(p.root);
    EXPECT_TRUE(r.value("truncated").toBool());
    EXPECT_EQ(r.value("total").toObject().value("lines").toInt(), 200);
    EXPECT_EQ(column(r, "findings", "kind"), QStringList{"cut_off"});
}

QStringList locations(const QJsonObject &report) {
    QStringList out;
    for (const auto value : report.value("findings").toArray()) {
        const auto row = value.toObject();
        out << row.value("kind").toString() + " " + QString::number(row.value("line").toInt());
    }
    return out;
}

TEST(SessionLoad, Paragraphs) {
    Project p;
    const QByteArray table = "|" + QByteArray(80, '-') + "|\n|" + QByteArray(80, 'a') + "|\n";
    const QByteArray prose = "Every change to the local cache must\nbe tested against a cold start before release.\n"
                             "Include the results in the review\nso maintainers can check the new configuration.\n";
    p.put(p.root + "/CLAUDE.md", table + prose);
    p.put(p.root + "/.claude/rules/test.md", table + QByteArray(prose).replace('\n', ' '));
    const auto r = SessionLoad::run(p.root);
    EXPECT_EQ(locations(r), QStringList{"doubled 3"});
    p.put(p.root + "/.claude/rules/test.md", prose);
    EXPECT_EQ(locations(SessionLoad::run(p.root)), QStringList{"doubled 1"});
}

TEST(SessionLoad, EntryStatus) {
    Project p;
    p.put(p.root + "/CLAUDE.md", "**Retired numbers** 1–5\n\nThe old gate was\nreplaced by the hook.\n"
          "- [Old build rule](old.md) — superseded by X\n- Obsolete: old process\n"
          "- [History](history.md) covers obsolete methods.\n\nRetired\n");
    EXPECT_EQ(locations(SessionLoad::run(p.root)), (QStringList{"replaced 5", "replaced 6", "replaced 9"}));
}

TEST(SessionLoad, ImportShapes) {
    Project p;
    p.put(p.root + "/CLAUDE.md", "Ask @alice before a release.\nInstall @types/node first.\n\n"
          "    @staticmethod\n    @example.md\n\n- Use these\n\n    @./missing\n@file.txt\n@guide\n");
    p.put(p.root + "/guide");
    const auto r = SessionLoad::run(p.root);
    EXPECT_EQ(locations(r), (QStringList{"missing_target 9", "missing_target 10"}));
    EXPECT_EQ(r.value("files").toArray().size(), 2);
}

TEST(SessionLoad, Worktree) {
    Project p;
    const QString work = p.temp.path() + "/linked";
    const QString admin = p.root + "/.git/worktrees/linked";
    p.put(work + "/.git", "gitdir: " + admin.toUtf8() + "\n");
    p.put(admin + "/gitdir", work.toUtf8() + "/.git\n");
    p.put(p.memory);
    EXPECT_EQ(column(SessionLoad::run(work), "files", "file"), QStringList{p.memory});
}

TEST(SessionLoad, CustomMemory) {
    Project p;
    const QString custom = p.temp.path() + "/notes";
    p.put(custom + "/MEMORY.md");
    p.put(p.memory);
    const auto scan = [&](const QString &path) {
        p.put(p.home + "/settings.json", QJsonDocument(QJsonObject{{"autoMemoryDirectory", path}}).toJson());
        return column(SessionLoad::run(p.root), "files", "file");
    };
    EXPECT_EQ(scan(custom), QStringList{custom + "/MEMORY.md"});
    ASSERT_TRUE(QFile::link(custom, custom + "-link"));
    EXPECT_EQ(scan(custom + "-link"), QStringList{p.memory});
    EXPECT_EQ(scan("notes"), QStringList{p.memory});
}

TEST(SessionLoad, AgentsBelowHome) {
    Project p;
    const QString config = p.temp.path() + "/.claude";
    qputenv("CLAUDE_CONFIG_DIR", config.toUtf8());
    p.put(config + "/CLAUDE.md");
    p.put(p.root + "/AGENTS.md");
    p.put(p.temp.path() + "/AGENTS.md");
    p.put(p.root + "/.claude/rules/style.md");
    QDir().mkpath(p.root + "/sub");
    const QStringList expected{config + "/CLAUDE.md", p.root + "/AGENTS.md", p.root + "/.claude/rules/style.md"};
    EXPECT_EQ(column(SessionLoad::run(p.root), "files", "file"), expected);
    EXPECT_EQ(column(SessionLoad::run(p.root + "/sub"), "files", "file"), expected);
}

TEST(SessionLoad, MarkdownBoundaries) {
    Project p;
    const QByteArray input = "Press the ` key.\n\n@a.md\n\n```make test``` runs the tests.\n@b.md\n"
                            "Write `<!--` to start.\n@c.md\nEnd with `-->`.\n```\n@ignored.md\n";
    p.put(p.root + "/CLAUDE.md", input);
    const auto r = SessionLoad::run(p.root);
    EXPECT_EQ(locations(r), (QStringList{"missing_target 3", "missing_target 6", "missing_target 8"}));
    EXPECT_EQ(r.value("total").toObject().value("bytes").toInt(), input.size());
    EXPECT_FALSE(r.value("truncated").toBool());
}

TEST(SessionLoad, AncestorRules) {
    Project p;
    p.put(p.temp.path() + "/.claude/rules/out.md");
    p.put(p.root + "/CLAUDE.md");
    p.put(p.root + "/.claude/rules/style.md");
    p.put(p.root + "/sub/CLAUDE.md");
    p.put(p.root + "/sub/.claude/rules/local.md");
    const auto r = SessionLoad::run(p.root + "/sub");
    EXPECT_EQ(column(r, "files", "file"), (QStringList{p.root + "/CLAUDE.md",
        p.root + "/.claude/rules/style.md", p.root + "/sub/CLAUDE.md", p.root + "/sub/.claude/rules/local.md"}));
}

TEST(SessionLoad, TopicLists) {
    Project p;
    p.put(p.memory, "[Notes](notes.md \"Build notes\")\n[Specs](specs/)\nFormat: `[Title](file.md)`\n"
          "~~~\n[Example](gone.md)\n~~~\n[More topics](topics.md)\n");
    const QString dir = QFileInfo(p.memory).path();
    p.put(dir + "/notes.md");
    p.put(dir + "/topics.md", "[Build](specs/build.md)");
    p.put(dir + "/specs/build.md", "[More](../topics.md) [Detail](detail.md)");
    p.put(dir + "/specs/detail.md");
    const auto r = SessionLoad::run(p.root);
    EXPECT_TRUE(locations(r).isEmpty()) << QJsonDocument(r).toJson().toStdString();
    EXPECT_FALSE(r.value("truncated").toBool());
    EXPECT_EQ(r.value("files").toArray().size(), 1);
}

TEST(SessionLoad, SkippedInstructions) {
    Project p;
    p.put(p.root + "/AGENTS.md");
    QDir().mkpath(p.home);
    ASSERT_TRUE(QFile::link(p.root + "/AGENTS.md", p.home + "/CLAUDE.md"));
    ASSERT_TRUE(QFile::link(p.root + "/AGENTS.md", p.root + "/CLAUDE.md"));
    QDir().mkpath(p.root + "/sub");
    const auto r = SessionLoad::run(p.root + "/sub");
    EXPECT_TRUE(r.value("truncated").toBool());
    EXPECT_EQ(column(r, "findings", "kind"), (QStringList{"skipped_link", "skipped_link"}));
    EXPECT_EQ(column(r, "findings", "file"), (QStringList{p.home + "/CLAUDE.md", p.root + "/CLAUDE.md"}));
}

TEST(SessionLoad, ManagedAndGlobs) {
    Project p;
    const QString system = p.temp.path() + "/policy";
    p.put(system + "/CLAUDE.md");
    p.put(p.root + "/CLAUDE.md");
    p.put(p.home + "/settings.json", "{\"claudeMdExcludes\":[\"**/CLAUDE.md\",\"" + QByteArray(257, 'a') + "\"]}");
    const auto r = SessionLoad::run(p.root, system);
    EXPECT_EQ(column(r, "files", "file"), QStringList{system + "/CLAUDE.md"});
    EXPECT_TRUE(r.value("truncated").toBool());
}

TEST(SessionLoad, LongInstructions) {
    Project p;
    const QByteArray large(50000, 'x');
    p.put(p.root + "/AGENTS.md", large);
    p.put(p.root + "/.claude/rules/long.md", QByteArray(50000, 'y'));
    const auto r = SessionLoad::run(p.root);
    EXPECT_EQ(column(r, "findings", "severity"), (QStringList{"warning", "warning"}));
    p.put(p.root + "/CLAUDE.local.md", QByteArray(201, '\n'));
    const auto local = SessionLoad::run(p.root);
    EXPECT_EQ(column(local, "findings", "severity"), (QStringList{"hint", "warning"}));
}
}  // namespace
