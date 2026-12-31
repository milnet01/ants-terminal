// ANTS-8020, ANTS-7974 — what the Project Audit window detects, and which
// checks it then offers. Contract: spec.md beside this file.

#include "auditdialog.h"
#include "auditengine.h"
#include "auditproject.h"
#include "config.h"

#include <gtest/gtest.h>
#include "../../_support/xdg_guard.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextDocumentFragment>

namespace {

// The "Detected:" line of the window opened on `path`.
QString detectedIn(const QString &path) {
    Config cfg;
    AuditDialog dlg(path, nullptr, &cfg);
    for (const QLabel *l : dlg.findChildren<QLabel *>())
        if (l->text().contains(QStringLiteral("Detected:")))
            return QTextDocumentFragment::fromHtml(l->text()).toPlainText();
    return QStringLiteral("no Detected line");
}

bool writeFile(const QTemporaryDir &project, const QString &rel, const QByteArray &body = {}) {
    const QString path = project.filePath(rel);
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(body) == body.size();
}

// The same, for a project holding `files`.
QString detected(const QStringList &files) {
    QTemporaryDir project;
    for (const QString &rel : files)
        if (!writeFile(project, rel)) return QStringLiteral("cannot write ") + rel;
    return detectedIn(project.path());
}

QStringList offeredIds(const AuditDialog &dlg) {
    QStringList ids;
    for (const AuditCheck &c : dlg.checksForTest()) ids << c.id;
    return ids;
}

void expectOffered(const QStringList &ids, const QStringList &wanted, const QStringList &unwanted) {
    for (const QString &id : wanted) EXPECT_TRUE(ids.contains(id)) << id.toStdString() << " missing";
    for (const QString &id : unwanted)
        EXPECT_FALSE(ids.contains(id)) << id.toStdString() << " offered";
}

}  // namespace

// INV-1
TEST(AuditProjectDetection, PythonFromAnyPythonFile) {
    ants_test::XdgGuard env;
    for (const QStringList &files : {QStringList{"setup.py"}, QStringList{"moon/__init__.py"},
                                     QStringList{"docs/deep/er/__init__.py"},
                                     QStringList{"stubs/moon.pyi"}})
        EXPECT_TRUE(detected(files).contains(QStringLiteral("Python")))
            << files.first().toStdString() << ": " << detected(files).toStdString();
    EXPECT_FALSE(detected({"pyproject.toml"}).contains(QStringLiteral("Python")));
}

// INV-2
TEST(AuditProjectDetection, ShellFromASuffixOrAShebang) {
    ants_test::XdgGuard env;
    EXPECT_TRUE(detected({"tools/build.sh"}).contains(QStringLiteral("Shell")));
    EXPECT_FALSE(detected({"LICENSE"}).contains(QStringLiteral("Shell")));
    QTemporaryDir project;
    ASSERT_TRUE(writeFile(project, "bin/run", "#!/usr/bin/env bash\necho hi\n"));
    EXPECT_TRUE(detectedIn(project.path()).contains(QStringLiteral("Shell")));
}

// INV-3
TEST(AuditProjectDetection, SkippedFoldersDoNotCount) {
    ants_test::XdgGuard env;
    const QString line = detected({"node_modules/gyp/__init__.py", ".venv/x/__init__.py",
                                   "build/x/__init__.py", "generated/a.py", "moc_a.cpp"});
    EXPECT_TRUE(line.contains(QStringLiteral("Unknown"))) << line.toStdString();

    QTemporaryDir elsewhere;
    ASSERT_TRUE(QFile(elsewhere.filePath("__init__.py")).open(QIODevice::WriteOnly));
    QTemporaryDir project;
    ASSERT_TRUE(QFile::link(elsewhere.path(), project.filePath("linked")));
    const QString linked = detectedIn(project.path());
    EXPECT_TRUE(linked.contains(QStringLiteral("Unknown"))) << linked.toStdString();
}

// INV-8 — ANTS-8041. Runs the check's own command over a stand-in ESLint.
TEST(AuditProjectDetection, EslintFindingsNameTheirFileAndLine) {
    if (QStandardPaths::findExecutable(QStringLiteral("npx")).isEmpty()
        || QStandardPaths::findExecutable(QStringLiteral("node")).isEmpty())
        GTEST_SKIP() << "Node is not installed";
    ants_test::XdgGuard env;
    QTemporaryDir project;
    const QString root = QFileInfo(project.path()).canonicalFilePath();
    ASSERT_TRUE(writeFile(project, "package.json", "{}"));
    ASSERT_TRUE(writeFile(project, "src/a.js", "var unused = 1;\n"));
    const QByteArray report = "[{\"filePath\":\"" + root.toUtf8() + R"(/src/a.js","messages":[)"
        R"({"ruleId":"no-unused-vars","severity":1,"message":"unused\nis never used.","line":4,"column":5},)"
        R"({"ruleId":null,"fatal":true,"severity":2,"message":"Parsing error"}]}])";
    ASSERT_TRUE(writeFile(project, "node_modules/.bin/eslint",
                          "#!/bin/sh\necho '[config] loading'\ncat <<'END'\n" + report + "\nEND\nexit 1\n"));
    ASSERT_TRUE(QFile::setPermissions(project.filePath("node_modules/.bin/eslint"),
                                      QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    AuditCheck eslint;
    for (const AuditCheck &c : dlg.checksForTest())
        if (c.id == QLatin1String("eslint")) eslint = c;
    ASSERT_FALSE(eslint.command.isEmpty());

    QProcess p;
    p.setWorkingDirectory(root);
    p.start(QStringLiteral("bash"), {QStringLiteral("-c"), eslint.command});
    ASSERT_TRUE(p.waitForFinished(60000));
    const QList<Finding> found = AuditEngine::parseFindings(
        QString::fromUtf8(p.readAllStandardOutput()), eslint);
    ASSERT_EQ(found.size(), 2) << p.readAllStandardError().constData();
    EXPECT_EQ(found.at(0).file, QStringLiteral("src/a.js"));
    EXPECT_EQ(found.at(0).line, 4);
    EXPECT_EQ(found.at(0).message, QStringLiteral("unused is never used. [no-unused-vars]"));
    EXPECT_EQ(found.at(1).file, QStringLiteral("src/a.js"));
    EXPECT_EQ(found.at(1).line, 1);
}

// INV-4 — ANTS-7974
TEST(AuditProjectDetection, ATypeScriptProjectIsOfferedNoCxxChecks) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(writeFile(project, "tsconfig.json", "{}"));
    ASSERT_TRUE(writeFile(project, "package.json", "{}"));
    ASSERT_TRUE(writeFile(project, "src/app.tsx", QByteArray(850, 'x')));
    ASSERT_TRUE(writeFile(project, "tools/build.mjs", QByteArray(150, 'x')));
    ASSERT_TRUE(writeFile(project, "node_modules/gyp/a.cc", QByteArray(9000, 'x')));
    const QString line = detectedIn(project.path());
    EXPECT_TRUE(line.contains(QStringLiteral("TypeScript 85%, JavaScript 15%"))) << line.toStdString();
    EXPECT_FALSE(line.contains(QStringLiteral("C++"))) << line.toStdString();

    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    expectOffered(offeredIds(dlg), {"eslint", "npm_audit", "outdated_deps", "secrets_scan", "semgrep"},
                  {"cppcheck", "cppcheck_unused", "clang_tidy", "compiler_warnings",
                   "unsafe_c_funcs", "clazy", "pylint", "cargo_clippy", "go_vet", "shellcheck",
                   "spec_code_drift", "contract_doc_drift_specs", "audit_fixture_coverage"});
    const QString why = dlg.notOfferedForTest().join(QLatin1Char('\n'));
    EXPECT_TRUE(why.contains(QStringLiteral("Not offered: no C/C++ in this project (cppcheck, ")))
        << why.toStdString();
    bool shown = false;
    for (const QLabel *l : dlg.findChildren<QLabel *>()) shown = shown || l->text() == why;
    EXPECT_TRUE(shown) << "the window does not say which checks it leaves out";
}

// INV-5 — ANTS-7974
TEST(AuditProjectDetection, ACxxProjectIsOfferedNoScriptLanguageChecks) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(writeFile(project, "CMakeLists.txt", "project(x)\n"));
    ASSERT_TRUE(writeFile(project, "lib/deep/er/a.cpp", "int a();\n"));
    ASSERT_TRUE(writeFile(project, "lib/a.h", "int a();\n"));
    const QString line = detectedIn(project.path());
    EXPECT_TRUE(line.contains(QStringLiteral("C++ 100%"))) << line.toStdString();

    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    expectOffered(offeredIds(dlg), {"cppcheck", "cppcheck_unused", "clang_tidy", "compiler_warnings",
                                    "unsafe_c_funcs", "missing_build_flags", "secrets_scan"},
                  {"eslint", "npm_audit", "outdated_deps", "pylint", "clazy", "cmd_injection_dyn"});
}

// INV-6 — ANTS-7974
TEST(AuditProjectDetection, PackageJsonAloneOffersNoEslint) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(writeFile(project, "package.json", "{}"));
    ASSERT_TRUE(writeFile(project, "main.py", "print(1)\n"));
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    expectOffered(offeredIds(dlg), {"npm_audit", "pylint"}, {"eslint"});
}

// INV-7 — ANTS-7974
TEST(AuditProjectDetection, TimeLimitsGrowWithTheFiles) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    for (int i = 0; i < 200; ++i)
        ASSERT_TRUE(writeFile(project, QStringLiteral("src/f%1.cpp").arg(i), "int x;\n"));
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    int cppcheck = 0, build = 0;
    for (const AuditCheck &c : dlg.checksForTest()) {
        if (c.id == QLatin1String("cppcheck")) cppcheck = c.timeoutMs;
        if (c.id == QLatin1String("compiler_warnings")) build = c.timeoutMs;
    }
    EXPECT_EQ(cppcheck, 200 * 500);
    EXPECT_EQ(build, 20 * 60 * 1000) << "a longer limit of a check's own was cut";
}

// INV-9 — ANTS-7977
TEST(AuditProjectDetection, TheProjectsOwnSettingsApply) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(writeFile(project, "main.py", "print(1)\n"));
    ASSERT_TRUE(writeFile(project, "web/a.js", "var a = 1;\n"));
    ASSERT_TRUE(writeFile(project, "copied (v1+2)/big.js", "var a = 1;\n"));
    ASSERT_TRUE(writeFile(project, "one.js", "var a = 1;\n"));
    ASSERT_TRUE(writeFile(project, ".ants/project.json",
        R"({"audit_skip":[{"path":"copied (v1+2)/","by":"owner","at":"2026-12-18"},)"
        R"({"path":"one.js","by":"claude","at":"2026-12-18"}],)"
        R"("languages":{"add":["c++"],"remove":["python"]}})"));
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    expectOffered(offeredIds(dlg), {"cppcheck", "eslint"}, {"pylint"});
    const QString line = detectedIn(project.path());
    EXPECT_TRUE(line.contains(QStringLiteral("added in project settings: C++"))) << line.toStdString();
    EXPECT_TRUE(line.contains(QStringLiteral("left out in project settings: Python")));
    EXPECT_TRUE(line.contains(QStringLiteral("project settings skip some paths")));

    const auto keeps = [&dlg](const char *path) {
        Finding f;
        f.file = QString::fromUtf8(path);
        return dlg.keepsFindingForTest(f);
    };
    EXPECT_FALSE(keeps("copied (v1+2)/big.js"));
    EXPECT_FALSE(keeps("one.js"));
    EXPECT_FALSE(keeps("node_modules/x.js")) << "the shared list still applies";
    EXPECT_TRUE(keeps("web/a.js"));
    EXPECT_TRUE(keeps("web/one.js")) << "a path is the project's, not any folder's";
    EXPECT_TRUE(keeps("oneXjs")) << "the dot matched any letter";

    // The checks that list files leave them out of the list itself.
    for (const AuditCheck &c : dlg.checksForTest()) {
        if (c.id != QLatin1String("dup_files")) continue;
        QProcess sh;
        sh.setWorkingDirectory(project.path());
        sh.start(QStringLiteral("grep"), {QStringLiteral("-vE"),
            c.command.section(QStringLiteral("grep -vE '"), 1).section(QLatin1Char('\''), 0, 0)});
        sh.write("./copied (v1+2)/big.js\nweb/a.js\none.js\n");
        sh.closeWriteChannel();
        ASSERT_TRUE(sh.waitForFinished(10000));
        EXPECT_EQ(sh.readAllStandardOutput().toStdString(), "web/a.js\n");
        return;
    }
    FAIL() << "dup_files is not offered";
}

// INV-10
TEST(AuditProjectDetection, ARuleKeptQuietIsNotShown) {
    const auto quiet = [](const char *checkId, const char *message, const char *checker,
                          const char *rule) {
        Finding f;
        f.checkId = QLatin1String(checkId);
        f.source = AuditEngine::sourceForCheck(f.checkId);
        f.message = QString::fromUtf8(message);
        return AuditProject::isQuiet(f, {{QLatin1String(checker), QLatin1String(rule)}});
    };
    EXPECT_TRUE(quiet("ruff", "UP031 Use format specifiers", "ruff", "UP031"));
    EXPECT_TRUE(quiet("shellcheck", "note: Double quote this. [SC2086]", "shellcheck", "SC2086"));
    EXPECT_TRUE(quiet("clang_tidy", "warning: x [bugprone-a,cert-b]", "clang-tidy", "cert-b"));
    EXPECT_TRUE(quiet("clazy", "warning: x [-Wclazy-old-style]", "clazy", "clazy-old-style"));
    EXPECT_TRUE(quiet("luacheck", "(W211) unused variable a", "luacheck", "W211"));
    EXPECT_TRUE(quiet("trivy", "HIGH: vuln/CVE-2024-1: bad", "trivy", "CVE-2024-1"));
    EXPECT_TRUE(quiet("cargo_clippy", "warning: x [needless_return]", "clippy", "needless_return"));
    EXPECT_TRUE(quiet("env_files", ".env", "env_files", "env_files"));
    EXPECT_FALSE(quiet("ruff", "UP031 Use format specifiers", "pylint", "UP031"));
    EXPECT_FALSE(quiet("ruff", "UP0311 Something else", "ruff", "UP031"));
    EXPECT_FALSE(quiet("eslint", "Use (semi) here [quotes]", "eslint", "semi"));

    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(writeFile(project, "a.sh", "#!/bin/sh\n"));
    ASSERT_TRUE(writeFile(project, ".ants/project.json",
        R"({"audit_quiet_rules":[{"checker":"ruff","rule":"UP031","by":"owner","at":"2026-12-25"},)"
        R"({"checker":"ruff","rule":"F401","by":"claude","at":"2026-12-25"}]})"));
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    EXPECT_TRUE(detectedIn(project.path()).contains(QStringLiteral("keep some rules quiet")));
    AuditCheck check;
    check.id = QStringLiteral("ruff");
    check.name = QStringLiteral("Ruff");
    check.command = QStringLiteral("printf '%s\\n' 'a.sh:1: UP031 quieted' 'a.sh:1: F401 still here'");
    dlg.runChecksForTest({check});
    QElapsedTimer t;
    t.start();
    while (!dlg.runFinishedForTest() && t.elapsed() < 30000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    const QString html = dlg.htmlForTest();
    EXPECT_FALSE(html.contains(QStringLiteral("quieted")));
    EXPECT_TRUE(html.contains(QStringLiteral("still here"))) << "Claude may not silence a rule";
    EXPECT_TRUE(dlg.sarifForTest().contains(QStringLiteral("kept quiet in the project's settings")));
}

// INV-11
TEST(AuditProjectDetection, WorkflowAndPythonCheckerDefaults) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(writeFile(project, ".github/workflows/a.yaml"));
    ASSERT_TRUE(writeFile(project, "a.py"));
    ASSERT_TRUE(writeFile(project, "requirements.txt"));
    const QStringList automatic{"zizmor", "actionlint", "vulture"};
    const QStringList optional{"typos", "deptry", "pip-audit"};
    QTemporaryDir bin;
    ASSERT_TRUE(bin.isValid());
    for (const QString &tool : automatic + optional) {
        ASSERT_TRUE(writeFile(bin, tool, "#!/bin/sh\nexit 0\n")) << tool.toStdString();
        ASSERT_TRUE(QFile::setPermissions(bin.filePath(tool), QFileDevice::ReadOwner
            | QFileDevice::WriteOwner | QFileDevice::ExeOwner)) << tool.toStdString();
    }
    env.setEnv("PATH", bin.path().toLocal8Bit() + ':' + qgetenv("PATH"));
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    expectOffered(offeredIds(dlg), automatic + optional, {});
    for (const auto &check : dlg.checksForTest()) {
        SCOPED_TRACE(check.id.toStdString());
        if (automatic.contains(check.id) || optional.contains(check.id)) {
            EXPECT_TRUE(check.available);
        }
        if (automatic.contains(check.id)) {
            EXPECT_TRUE(check.autoSelect);
        }
        if (optional.contains(check.id)) {
            EXPECT_FALSE(check.autoSelect);
        }
        if (check.id == "pip-audit") {
            EXPECT_TRUE(check.name.contains("online"));
        }
    }
}

// INV-12
TEST(AuditProjectDetection, BrokenReportsAndNewFindings) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(writeFile(project, "a.py", "pass\n"));
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    AuditCheck broken, typo, clean;
    broken.id = "actionlint";
    typo.id = "typos";
    broken.command = typo.command = "echo malformed";
    clean.id = "vulture";
    clean.command = "echo 'a.py:1: unused foo' && exit 3";
    dlg.runChecksForTest({broken, typo, clean});
    QElapsedTimer timer;
    timer.start();
    while (!dlg.runFinishedForTest() && timer.elapsed() < 30000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    ASSERT_TRUE(dlg.runFinishedForTest());
    ASSERT_EQ(dlg.resultsForTest().size(), 3);
    for (const auto &result : dlg.resultsForTest())
        EXPECT_EQ(result.warning, result.checkId != "vulture") << result.checkId.toStdString();
    dlg.saveBaselineForTest();
    const auto moved = AuditEngine::parseFindings("a.py:9: unused foo", clean).first();
    EXPECT_EQ(moved.line, 9);
    EXPECT_FALSE(dlg.findingIsNewForTest(moved));
    EXPECT_TRUE(dlg.findingIsNewForTest(AuditEngine::parseFindings("a.py:9: unused bar", clean).first()));
    const char *report = R"([{"kind":"syntax","message":"problem","filepath":"x.yml"}])";
    const auto workflow = AuditEngine::parseFindings(report, broken).first();
    EXPECT_TRUE(dlg.findingIsNewForTest(workflow)) << "its failed run must not hide later findings";
    AuditCheck other;
    other.id = "shellcheck";
    const auto absent = AuditEngine::parseFindings("a.sh:1: warning", other).first();
    EXPECT_FALSE(dlg.findingIsNewForTest(absent)) << "that check was not in the baseline's run";

    // A baseline saved before the list of checks existed.
    ASSERT_TRUE(writeFile(project, ".audit_cache/baseline.json",
                          R"({"version":2,"fingerprints":["0123456789abcdef"]})"));
    AuditDialog old(project.path(), nullptr, &cfg);
    EXPECT_TRUE(old.findingIsNewForTest(absent));
    EXPECT_FALSE(old.findingIsNewForTest(moved));
    EXPECT_FALSE(old.findingIsNewForTest(workflow));
}
