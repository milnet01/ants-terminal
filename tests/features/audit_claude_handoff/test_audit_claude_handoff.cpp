// ANTS-6855 to ANTS-6859 — the audit's Claude hand-off starts on real
// findings. Contract: spec.md beside this file.

#include "auditdialog.h"
#include "auditengine.h"
#include "config.h"

#include <gtest/gtest.h>
#include "../../_support/xdg_guard.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

namespace {

bool writeFile(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
}

const AuditCheck *findCheck(const QList<AuditCheck> &checks, const QString &id) {
    for (const AuditCheck &c : checks)
        if (c.id == id) return &c;
    return nullptr;
}

// No global or system git config: an excludes file or hooks path there would
// change what the fixtures track.
QProcessEnvironment gitEnv() {
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_CONFIG_GLOBAL"), QStringLiteral("/dev/null"));
    env.insert(QStringLiteral("GIT_CONFIG_SYSTEM"), QStringLiteral("/dev/null"));
    return env;
}

// A check's own command, run as AuditDialog::runNextCheck runs it, then its
// filter: the lines that become findings.
QStringList runCheck(const AuditCheck &c, const QString &project) {
    QProcess p;
    p.setWorkingDirectory(project);
    p.setProcessEnvironment(gitEnv());
    p.start(QStringLiteral("/bin/bash"), {QStringLiteral("-c"), c.command});
    p.waitForFinished(30000);
    const QString raw = QString::fromUtf8(p.readAllStandardOutput());
    const QString body = AuditEngine::applyFilter(raw, c.filter, project).body;
    return body.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

bool anyContains(const QStringList &lines, const QString &needle) {
    for (const QString &l : lines)
        if (l.contains(needle)) return true;
    return false;
}

void git(const QString &dir, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.setProcessEnvironment(gitEnv());
    p.start(QStringLiteral("git"), args);
    p.waitForFinished(10000);
}

constexpr char kPublicPem[] =
    "-----BEGIN PUBLIC KEY-----\nMCowBQYDK2VwAyEAplaceholderplaceholder=\n-----END PUBLIC KEY-----\n";
constexpr char kPrivatePem[] =
    "-----BEGIN PRIVATE KEY-----\nMC4CAQAwBQYDK2VwBCIEIplaceholder=\n-----END PRIVATE KEY-----\n";

// A scratch project: C++ sources, two key files and the project's own
// CLAUDE.md; track() adds a git index for the tests that need one.
// Its sample lines avoid the words the rules drop as
// noise ("test", "placeholder", "const char").
struct Project {
    QTemporaryDir dir;
    QString path() const { return dir.path(); }
    bool make() {
        if (!dir.isValid()) return false;
        bool ok = writeFile(dir.filePath("CMakeLists.txt"), "project(x)\n")
            && writeFile(dir.filePath("CLAUDE.md"), "# x\n\nSENTINEL-RULE-TEXT stays in the file.\n")
            && writeFile(dir.filePath("keys/update.pub.pem"), kPublicPem)
            && writeFile(dir.filePath("keys/server.pem"), kPrivatePem)
            && writeFile(dir.filePath("src/secretredact.h"), "#pragma once\n")
            && writeFile(dir.filePath("src/settings.cpp"),
                         "void f() {\n"
                         "    req.apiKey   = m_config->aiApiKey();\n"
                         "    api_key = \"AIzaSyD1x2y3z4w5v6u7t8s9q0\";\n"
                         "    auto n = QRandomGenerator::system()->generate();\n"
                         "    (void)!system(cmd);\n"
                         "}\n")
            && writeFile(dir.filePath("deploy.yaml"),
                         // Low entropy, so the push gate's gitleaks passes it.
                         "api_key: zzzzzzzzzzzzzzzzzzzz\n");
        return ok;
    }
    void track() const {
        git(path(), {"init", "-q"});
        git(path(), {"add", "-A"});
    }
};

class AuditClaudeHandoff : public ::testing::Test {
protected:
    void SetUp() override { ASSERT_TRUE(project.make()); }
    ants_test::XdgGuard env;
    Project project;
    Config cfg;
};

}  // namespace

TEST_F(AuditClaudeHandoff, BaselineIsCheapAndStandardsAreNamed) {
    AuditDialog dlg(project.path(), nullptr, &cfg);
    CheckResult r;
    r.checkId = QStringLiteral("x");
    r.checkName = QStringLiteral("X");
    Finding f;
    f.checkId = r.checkId;
    f.file = QStringLiteral("src/settings.cpp");
    f.line = 2;
    f.message = QStringLiteral("a finding");
    r.findings = {f};
    r.findingCount = 1;
    const QString text = dlg.claudeReviewHandoffForTest({r});
    ASSERT_FALSE(text.isEmpty());

    // INV-1
    EXPECT_FALSE(text.contains(QStringLiteral("Run the existing test suite")))
        << "INV-1: the baseline step runs the whole suite";
    EXPECT_TRUE(text.contains(QStringLiteral("Do not rebuild or")))
        << "INV-1: the baseline step does not say to skip the full run";
    // INV-2
    EXPECT_TRUE(text.contains(QStringLiteral("=== Project rules ===")));
    EXPECT_TRUE(text.contains(QStringLiteral("CLAUDE.md — Project conventions")))
        << "INV-2: an existing standards file is not named";
    EXPECT_FALSE(text.contains(QStringLiteral("SENTINEL-RULE-TEXT")))
        << "INV-2: a standards file was pasted in";
    EXPECT_FALSE(text.contains(QStringLiteral("docs/standards/coding.md")))
        << "INV-2: a missing standards file is named";
}

TEST_F(AuditClaudeHandoff, ClangTidyKeepsOnlyDiagnostics) {
    AuditDialog dlg(project.path(), nullptr, &cfg);
    const AuditCheck *c = findCheck(dlg.checksForTest(), QStringLiteral("clang_tidy"));
    ASSERT_NE(c, nullptr) << "clang_tidy lane missing for a C++ project";
    // Captured from clang-tidy 23 on this tree, 2026-11-21.
    const QString raw = QStringLiteral(
        "[1/1] Processing file /p/src/a.cpp.\n"
        "77 warnings generated.\n"
        "./src/mcptoolsink.h:43:12: warning: enum 'DispatchLane' uses a larger base type [performance-enum-size]\n"
        "   43 | enum class DispatchLane { Shared, Bulk };\n"
        "      |            ^\n"
        "/p/src/terminalgrid.h:875:55: note: make conversion explicit to silence this warning\n"
        "/p/src/b.cpp:7:3: error: unknown type name 'QElapsedTimer' [clang-diagnostic-error]\n"
        "Suppressed 77 warnings (75 in non-user code, 2 with check filters).\n"
        "Use -header-filter=.* to display errors from all non-system headers.\n"
        "clang-tidy: headers not resolved (regenerate compile_commands.json)\n");
    const QStringList kept = AuditEngine::applyFilter(raw, c->filter, project.path())
                                 .body.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    EXPECT_EQ(kept, (QStringList{
        QStringLiteral("./src/mcptoolsink.h:43:12: warning: enum 'DispatchLane' uses a larger base type [performance-enum-size]"),
        QStringLiteral("/p/src/b.cpp:7:3: error: unknown type name 'QElapsedTimer' [clang-diagnostic-error]"),
        QStringLiteral("clang-tidy: headers not resolved (regenerate compile_commands.json)")}))
        << "INV-3";
}

TEST_F(AuditClaudeHandoff, ClangTidyCapCountsWarningsNotRawLines) {
    // A compile database switches the lane's real command on; a stand-in
    // clang-tidy prints 50 warnings, each with its snippet and caret line.
    ASSERT_TRUE(writeFile(project.dir.filePath("build/compile_commands.json"), "[]\n"));
    ASSERT_TRUE(writeFile(project.dir.filePath("fakebin/clang-tidy"),
        "#!/bin/bash\n"
        "for i in $(seq 1 50); do\n"
        "  echo \"$PWD/src/settings.cpp:$i:1: warning: w$i [bugprone-x]\"\n"
        "  echo \"   $i | code\"\n"
        "  echo \"      | ^\"\n"
        "done\n"));
    ASSERT_TRUE(QFile::setPermissions(project.dir.filePath("fakebin/clang-tidy"),
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    AuditDialog dlg(project.path(), nullptr, &cfg);
    const AuditCheck *c = findCheck(dlg.checksForTest(), QStringLiteral("clang_tidy"));
    ASSERT_NE(c, nullptr);
    AuditCheck withFake = *c;
    withFake.command = QStringLiteral("PATH=\"%1:$PATH\"; ")
                           .arg(project.dir.filePath("fakebin")) + c->command;
    EXPECT_EQ(runCheck(withFake, project.path()).size(), 50)
        << "INV-8: padding lines used up the cap before the filter ran";
}

TEST_F(AuditClaudeHandoff, PublicKeysAreNotExposedKeyFiles) {
    project.track();
    AuditDialog dlg(project.path(), nullptr, &cfg);
    const QList<AuditCheck> checks = dlg.checksForTest();

    const AuditCheck *env = findCheck(checks, QStringLiteral("env_files"));
    ASSERT_NE(env, nullptr);
    const QStringList envHits = runCheck(*env, project.path());
    EXPECT_TRUE(anyContains(envHits, QStringLiteral("server.pem"))) << "INV-4: private key missed";
    EXPECT_FALSE(anyContains(envHits, QStringLiteral("update.pub.pem"))) << "INV-4: public key flagged";

    const AuditCheck *gitSens = findCheck(checks, QStringLiteral("git_sensitive"));
    ASSERT_NE(gitSens, nullptr) << "git_sensitive lane missing for a git project";
    const QStringList gitHits = runCheck(*gitSens, project.path());
    EXPECT_TRUE(anyContains(gitHits, QStringLiteral("server.pem"))) << "INV-5: private key missed";
    EXPECT_FALSE(anyContains(gitHits, QStringLiteral("update.pub.pem"))) << "INV-5: public key flagged";
    EXPECT_FALSE(anyContains(gitHits, QStringLiteral("secretredact.h"))) << "INV-5: source name flagged";
}

TEST_F(AuditClaudeHandoff, SecretAndCommandRulesSkipTheFalseAlarms) {
    AuditDialog dlg(project.path(), nullptr, &cfg);
    const QList<AuditCheck> checks = dlg.checksForTest();

    const AuditCheck *secrets = findCheck(checks, QStringLiteral("secrets_scan"));
    ASSERT_NE(secrets, nullptr);
    const QStringList secretHits = runCheck(*secrets, project.path());
    EXPECT_FALSE(anyContains(secretHits, QStringLiteral("aiApiKey()"))) << "INV-6: settings read flagged";
    EXPECT_TRUE(anyContains(secretHits, QStringLiteral("AIzaSyD1x2y3z4w5v6u7t8s9q0"))) << "INV-6: literal missed";
    EXPECT_TRUE(anyContains(secretHits, QStringLiteral("zzzzzzzzzzzzzzzzzzzz"))) << "INV-6: YAML value missed";

    const AuditCheck *cmd = findCheck(checks, QStringLiteral("cmd_injection"));
    ASSERT_NE(cmd, nullptr);
    const QStringList cmdHits = runCheck(*cmd, project.path());
    EXPECT_FALSE(anyContains(cmdHits, QStringLiteral("QRandomGenerator::system()"))) << "INV-7";
    EXPECT_TRUE(anyContains(cmdHits, QStringLiteral("system(cmd)"))) << "INV-7: real call missed";
}

TEST_F(AuditClaudeHandoff, NoisyRulesSkipHarmlessMatches) {
    // ANTS-6896 — a workflow named for secrets, `new` outside C/C++, and
    // calls a skip-marker grep once mistook for skipped tests. Written here,
    // not in Project::make, so the clang-tidy cap test's file count holds.
    const QTemporaryDir &d = project.dir;
    ASSERT_TRUE(writeFile(d.filePath(".github/workflows/secret-scan.yml"),
                          "name: secret scan\non: push\n"));
    ASSERT_TRUE(writeFile(d.filePath("src/alloc.cpp"),
                          "Widget *make() { return new Widget(); }\n"));
    ASSERT_TRUE(writeFile(d.filePath("scripts/build.sh"), "echo \"new Widget()\"\n"));
    ASSERT_TRUE(writeFile(d.filePath("scripts/gen.py"), "label = \"a new Widget()\"\n"));
    ASSERT_TRUE(writeFile(d.filePath("web/app.js"), "const w = new Widget();\n"));
    ASSERT_TRUE(writeFile(d.filePath("tests/curve.cpp"),
                          "TEST(Curve, Fits) {\n"
                          "    const double s = CurveFitter::fit(xs, ys);\n"
                          "    // see the GTEST_SKIP below\n"
                          "    GTEST_SKIP() << \"no data\";\n"
                          "}\n"
                          "TEST(Curve, DISABLED_Slow) {}\n"));
    project.track();   // git_sensitive lists tracked files
    AuditDialog dlg(project.path(), nullptr, &cfg);
    const QList<AuditCheck> checks = dlg.checksForTest();

    const AuditCheck *gitSens = findCheck(checks, QStringLiteral("git_sensitive"));
    EXPECT_NE(gitSens, nullptr) << "INV-9: git_sensitive lane missing";
    if (gitSens) {
        const QStringList gitHits = runCheck(*gitSens, project.path());
        EXPECT_FALSE(anyContains(gitHits, QStringLiteral("secret-scan.yml"))) << "INV-9: workflow flagged";
        EXPECT_TRUE(anyContains(gitHits, QStringLiteral("server.pem"))) << "INV-9: private key missed";
    }

    const AuditCheck *mem = findCheck(checks, QStringLiteral("memory_patterns"));
    EXPECT_NE(mem, nullptr) << "memory_patterns lane missing for a C++ project";
    if (mem) {
        const QStringList memHits = runCheck(*mem, project.path());
        EXPECT_TRUE(anyContains(memHits, QStringLiteral("src/alloc.cpp"))) << "INV-10: C++ allocation missed";
        for (const char *f : {"scripts/build.sh", "scripts/gen.py", "web/app.js"})
            EXPECT_FALSE(anyContains(memHits, QString::fromLatin1(f))) << "INV-10: " << f << " flagged";
    }

    const AuditCheck *health = findCheck(checks, QStringLiteral("test_health"));
    ASSERT_NE(health, nullptr) << "INV-11: test_health lane missing";
    const QStringList healthHits = runCheck(*health, project.path());
    EXPECT_TRUE(anyContains(healthHits, QStringLiteral("GTEST_SKIP() <<"))) << "INV-11: skip missed";
    EXPECT_TRUE(anyContains(healthHits, QStringLiteral("DISABLED_Slow"))) << "INV-11: disabled test missed";
    EXPECT_FALSE(anyContains(healthHits, QStringLiteral("CurveFitter::fit("))) << "INV-11: method call flagged";
    EXPECT_FALSE(anyContains(healthHits, QStringLiteral("see the GTEST_SKIP below")))
        << "INV-11: macro name without a call flagged";
    EXPECT_TRUE(health->codeLinesOnly) << "INV-11: a comment-only line is kept";
}

// INV-12 — ANTS-7978
TEST_F(AuditClaudeHandoff, UnfinishedChecksAreNamed) {
    AuditDialog dlg(project.path(), nullptr, &cfg);
    CheckResult timedOut;
    timedOut.checkId = QStringLiteral("cppcheck");
    timedOut.checkName = QStringLiteral("cppcheck Static Analysis");
    timedOut.warning = true;
    timedOut.output = QStringLiteral("Timed out (60s) — tool-health issue, not a finding");
    CheckResult partial;
    partial.checkId = QStringLiteral("clang_tidy");
    partial.checkName = QStringLiteral("clang-tidy");
    partial.incomplete = QStringLiteral("Timed out (90s). 20 of 50 files checked, 30 left");
    const QString text = dlg.claudeReviewHandoffForTest({timedOut, partial});
    const QString section = text.section(QStringLiteral("=== Checks that did not finish or did not run ==="), 1)
                                .section(QStringLiteral("=== Findings ==="), 0, 0);
    ASSERT_FALSE(section.isEmpty()) << text.toStdString();
    EXPECT_TRUE(section.contains(timedOut.checkName + QStringLiteral(" — ") + timedOut.output));
    EXPECT_TRUE(section.contains(partial.checkName + QStringLiteral(" — ") + partial.incomplete));
    // Every other check never ran here, installed or not.
    for (const AuditCheck &c : dlg.checksForTest()) {
        if (c.id == timedOut.checkId || c.id == partial.checkId) continue;
        EXPECT_TRUE(section.contains(c.name)) << c.name.toStdString();
    }
}

// INV-13 — ANTS-7978
TEST_F(AuditClaudeHandoff, CppcheckRunsInGroupsOfTwenty) {
    for (int i = 0; i < 25; ++i)
        ASSERT_TRUE(writeFile(project.dir.filePath(QStringLiteral("src/f%1.cpp").arg(i)), "int x;\n"));
    // Reports how many files each run was given.
    ASSERT_TRUE(writeFile(project.dir.filePath("fakebin/cppcheck"),
        "#!/bin/bash\n"
        "n=0; one=no\n"
        "for a in \"$@\"; do\n"
        "  case \"$a\" in *.cpp) n=$((n+1));; --max-configs=1) one=yes;; esac\n"
        "done\n"
        "echo \"src/f0.cpp:$n:1: warning: one config $one\"\n"));
    ASSERT_TRUE(QFile::setPermissions(project.dir.filePath("fakebin/cppcheck"),
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    AuditDialog dlg(project.path(), nullptr, &cfg);
    const AuditCheck *c = findCheck(dlg.checksForTest(), QStringLiteral("cppcheck"));
    ASSERT_NE(c, nullptr);
    AuditCheck withFake = *c;
    withFake.command = QStringLiteral("PATH=\"%1:$PATH\"; ")
                           .arg(project.dir.filePath("fakebin")) + c->command;
    EXPECT_EQ(runCheck(withFake, project.path()),
              (QStringList{QStringLiteral("src/f0.cpp:20:1: warning: one config yes"),
                           QStringLiteral("src/f0.cpp:6:1: warning: one config yes")}));
}

// INV-14 — ANTS-7975
TEST_F(AuditClaudeHandoff, ThirdPartyFilesGiveNoDuplicateOrAdvisory) {
    const QByteArray body = "int same() { return 1; }  // " + QByteArray(200, 'x') + "\n";
    for (const char *f : {"src/one.c", "third_party/one.c", "src/two.c"})
        ASSERT_TRUE(writeFile(project.dir.filePath(QString::fromLatin1(f)), body));
    const QByteArray lone = "int lone() { return 2; }  // " + QByteArray(200, 'y') + "\n";
    for (const char *f : {"src/lone.c", "vendor/lone.c"})
        ASSERT_TRUE(writeFile(project.dir.filePath(QString::fromLatin1(f)), lone));
    project.track();
    AuditDialog dlg(project.path(), nullptr, &cfg);
    const QList<AuditCheck> checks = dlg.checksForTest();

    const AuditCheck *dup = findCheck(checks, QStringLiteral("dup_files"));
    ASSERT_NE(dup, nullptr);
    const QStringList dupHits = runCheck(*dup, project.path());
    EXPECT_TRUE(anyContains(dupHits, QStringLiteral("src/two.c"))) << "our own copy missed";
    EXPECT_FALSE(anyContains(dupHits, QStringLiteral("third_party/")));
    EXPECT_FALSE(anyContains(dupHits, QStringLiteral("lone.c")))
        << "our file reported as a copy of a third-party one";

    if (QStandardPaths::findExecutable(QStringLiteral("jq")).isEmpty())
        GTEST_SKIP() << "jq not installed";
    ASSERT_TRUE(writeFile(project.dir.filePath("fakebin/osv-scanner"),
        "#!/bin/bash\n"
        "one() { echo \"{\\\"source\\\":{\\\"path\\\":\\\"$PWD/$1\\\"},\\\"packages\\\":[{\\\"package\\\":"
        "{\\\"name\\\":\\\"$2\\\",\\\"version\\\":\\\"1.0\\\"},\\\"vulnerabilities\\\":[{\\\"id\\\":\\\"CVE-1\\\"}]}]}\"; }\n"
        "echo \"{\\\"results\\\":[$(one package-lock.json ours),$(one vendor/x/go.mod theirs)]}\"\n"));
    ASSERT_TRUE(QFile::setPermissions(project.dir.filePath("fakebin/osv-scanner"),
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    const AuditCheck *osv = findCheck(checks, QStringLiteral("osv_scanner"));
    ASSERT_NE(osv, nullptr);
    AuditCheck withFake = *osv;
    withFake.command = QStringLiteral("PATH=\"%1:$PATH\"; ")
                           .arg(project.dir.filePath("fakebin")) + osv->command;
    EXPECT_EQ(runCheck(withFake, project.path()),
              QStringList{QStringLiteral("package-lock.json:1: ours 1.0: CVE-1")});
}
