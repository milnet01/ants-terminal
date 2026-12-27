// Feature-conformance test for spec.md (ANTS-1446) —
// compile_commands.json include-path validation in audit_run.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "auditrunner.h"
#include "../../_support/xdg_guard.h"
#include "../../_support/testfiles.h"

namespace {


using ants_test::contains;

// ANTS-2063 — bool return: a void helper's ASSERT_TRUE only aborts the
// helper, leaving the TEST to run on a fixture that was never written.
bool writeFile(const QString &dir, const QString &rel,
               const QByteArray &body) {
    const QString abs = QDir(dir).filePath(rel);
    return ants_test::writeFile(abs, body);
}

// A one-entry DB whose compile line carries `args`, a JSON array tail.
bool writeDb(const QString &root, const QByteArray &args) {
    const QByteArray dir = root.toUtf8() + "/build";
    return writeFile(root, "build/compile_commands.json",
                     "[{\"directory\":\"" + dir + "\",\"file\":\"x.cpp\","
                     "\"arguments\":[\"c++\"," + args + "]}]");
}

}  // namespace

// ── INV-1 — extractIncludeArgs handles split + glued forms.

TEST(AuditRunCompileCommandsValidation, Inv1ExtractIncludeArgsSplitForm) {
    const QStringList args = {
        "-c", "src/foo.cpp",
        "-I", "/a/inc",
        "-isystem", "/b/inc",
        "-iquote", "/c/inc",
        "-include", "/d/file.h",
        "-O3"
    };
    const QStringList incl =
        AuditRunner::internal::extractIncludeArgs(args);
    ASSERT_EQ(incl.size(), 4);
    EXPECT_EQ(incl.at(0), QString("/a/inc"));
    EXPECT_EQ(incl.at(1), QString("/b/inc"));
    EXPECT_EQ(incl.at(2), QString("/c/inc"));
    EXPECT_EQ(incl.at(3), QString("/d/file.h"));
}

TEST(AuditRunCompileCommandsValidation, Inv1ExtractIncludeArgsGluedForm) {
    const QStringList args = {
        "-I/a/inc",
        "-isystem/b/inc",
        "-iquote/c/inc",
        "-include/d/file.h"
    };
    const QStringList incl =
        AuditRunner::internal::extractIncludeArgs(args);
    ASSERT_EQ(incl.size(), 4);
    EXPECT_EQ(incl.at(0), QString("/a/inc"));
    EXPECT_EQ(incl.at(1), QString("/b/inc"));
    EXPECT_EQ(incl.at(2), QString("/c/inc"));
    EXPECT_EQ(incl.at(3), QString("/d/file.h"));
}

// ── INV-1b (ANTS-6448) — every flag that names a file or directory the
// compiler reads, in its split, glued, `--` and `=` forms. A leading `=`
// (sysroot-relative in GCC) is stripped so the path is checked as read.
TEST(AuditRunCompileCommandsValidation, Inv1bEveryIncludeFlagForm) {
    struct Case { QStringList args; QString path; };
    const QList<Case> cases = {
        {{"-imacros", "/h/a"}, "/h/a"},
        {{"-imacros/h/a"}, "/h/a"},
        {{"-idirafter", "/h/a"}, "/h/a"},
        {{"-include-pch", "/h/a"}, "/h/a"},
        {{"-iwithprefix", "/h/a"}, "/h/a"},
        {{"-iwithprefixbefore", "/h/a"}, "/h/a"},
        {{"-iprefix", "/h/a"}, "/h/a"},
        {{"-isysroot", "/h/a"}, "/h/a"},
        {{"--sysroot", "/h/a"}, "/h/a"},
        {{"--sysroot=/h/a"}, "/h/a"},
        {{"--include", "/h/a"}, "/h/a"},
        {{"--include=/h/a"}, "/h/a"},
        {{"--include-directory=/h/a"}, "/h/a"},
        {{"--include-directory-after=/h/a"}, "/h/a"},
        {{"--imacros=/h/a"}, "/h/a"},
        {{"-I=/h/a"}, "/h/a"},
        {{"-I", "=/h/a"}, "/h/a"},
        {{"-isystem=/h/a"}, "/h/a"},
        {{"-iframework", "/h/a"}, "/h/a"},
        {{"-ivfsoverlay", "/h/a"}, "/h/a"},
    };
    for (const Case &c : cases) {
        const QStringList got = AuditRunner::internal::extractIncludeArgs(c.args);
        EXPECT_EQ(got, QStringList{c.path}) << c.args.join(' ').toStdString()
                                            << " -> " << got.join('|').toStdString();
    }
}

TEST(AuditRunCompileCommandsValidation, Inv11bHostileImacrosRefused) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QDir(tmp.path()).mkpath("build");
    const QByteArray json =
        "[{\"directory\":\"" + tmp.path().toUtf8() + "/build\","
        "\"file\":\"" + tmp.path().toUtf8() + "/src/x.cpp\","
        "\"arguments\":[\"/usr/bin/c++\",\"-imacros\",\"/home/user/.ssh/id_rsa\","
        "\"-c\",\"src/x.cpp\"]}]";
    ASSERT_TRUE(writeFile(tmp.path(), "build/compile_commands.json", json));
    QString reason;
    EXPECT_FALSE(AuditRunner::internal::validateCompileCommands(tmp.path(), &reason));
}

// ── INV-2 — non-include flags are ignored.

TEST(AuditRunCompileCommandsValidation, Inv2ExtractIgnoresUnrelatedFlags) {
    const QStringList args = {
        "/usr/bin/c++", "-O3", "-std=c++20",
        "-DFOO=bar", "-Wall", "-c", "src/main.cpp",
        "-o", "main.o"
    };
    const QStringList incl =
        AuditRunner::internal::extractIncludeArgs(args);
    EXPECT_TRUE(incl.isEmpty());
}

// ── INV-3 — splitCommandString honours quoting + escapes.

TEST(AuditRunCompileCommandsValidation, Inv3SplitCommandStringBasic) {
    const QStringList out = AuditRunner::internal::splitCommandString(
        "cc -c foo.cpp -o foo.o");
    ASSERT_EQ(out.size(), 5);
    EXPECT_EQ(out.at(0), QString("cc"));
    EXPECT_EQ(out.at(4), QString("foo.o"));
}

TEST(AuditRunCompileCommandsValidation, Inv3SplitCommandStringDoubleQuotes) {
    const QStringList out = AuditRunner::internal::splitCommandString(
        "cc \"-DSTR=hello world\" -c f.cpp");
    ASSERT_EQ(out.size(), 4);
    EXPECT_EQ(out.at(1), QString("-DSTR=hello world"));
}

TEST(AuditRunCompileCommandsValidation, Inv3SplitCommandStringSingleQuotes) {
    const QStringList out = AuditRunner::internal::splitCommandString(
        "cc '-Dpath=/a b/c' -c f.cpp");
    ASSERT_EQ(out.size(), 4);
    EXPECT_EQ(out.at(1), QString("-Dpath=/a b/c"));
}

TEST(AuditRunCompileCommandsValidation, Inv3SplitCommandStringEscapes) {
    const QStringList out = AuditRunner::internal::splitCommandString(
        "cc -DSTR=\\\"hi\\\" -c f.cpp");
    ASSERT_EQ(out.size(), 4);
    EXPECT_EQ(out.at(1), QString("-DSTR=\"hi\""));
}

// ── INV-4 — project-root paths accepted.

TEST(AuditRunCompileCommandsValidation, Inv4ProjectRootAccepted) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QDir(tmp.path()).mkpath("include");

    QString reason;
    EXPECT_TRUE(AuditRunner::internal::isIncludePathAllowed(
        tmp.path() + "/include", tmp.path(), tmp.path(), &reason))
        << "rejected reason: " << reason.toStdString();
    EXPECT_TRUE(reason.isEmpty());

    EXPECT_TRUE(AuditRunner::internal::isIncludePathAllowed(
        "include", tmp.path(), tmp.path(), &reason));
}

// ── INV-5 — system prefix paths accepted.

TEST(AuditRunCompileCommandsValidation, Inv5SystemPrefixAccepted) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    QString reason;
    EXPECT_TRUE(AuditRunner::internal::isIncludePathAllowed(
        "/usr/include/qt6", tmp.path(), tmp.path(), &reason));
    EXPECT_TRUE(AuditRunner::internal::isIncludePathAllowed(
        "/usr/lib64/qt6/mkspecs/linux-g++", tmp.path(), tmp.path(), &reason));
    EXPECT_TRUE(AuditRunner::internal::isIncludePathAllowed(
        "/opt/something", tmp.path(), tmp.path(), &reason));
    EXPECT_TRUE(AuditRunner::internal::isIncludePathAllowed(
        "/lib", tmp.path(), tmp.path(), &reason));
}

// ── INV-6 — out-of-tree non-system paths rejected.

TEST(AuditRunCompileCommandsValidation, Inv6OutOfTreePathRejected) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    QString reason;
    EXPECT_FALSE(AuditRunner::internal::isIncludePathAllowed(
        "/home/user/.ssh", tmp.path(), tmp.path(), &reason));
    EXPECT_FALSE(reason.isEmpty());
    EXPECT_TRUE(reason.contains("escapes project root"))
        << "reason was: " << reason.toStdString();

    EXPECT_FALSE(AuditRunner::internal::isIncludePathAllowed(
        "/tmp/secrets", tmp.path(), tmp.path(), &reason));
    EXPECT_FALSE(AuditRunner::internal::isIncludePathAllowed(
        "/var/lib/secret", tmp.path(), tmp.path(), &reason));
}

// ── INV-7 — control chars / backslashes refused.

TEST(AuditRunCompileCommandsValidation, Inv7ControlCharRejected) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    QString reason;
    QString bad = "/usr/include\x01/foo";  // SOH
    EXPECT_FALSE(AuditRunner::internal::isIncludePathAllowed(
        bad, tmp.path(), tmp.path(), &reason));
    EXPECT_TRUE(reason.contains("control char"));

    reason.clear();
    EXPECT_FALSE(AuditRunner::internal::isIncludePathAllowed(
        "\\foo", tmp.path(), tmp.path(), &reason));
    EXPECT_TRUE(reason.contains("backslash"));
}

// ── INV-8 — relative include resolves against entry dir.

TEST(AuditRunCompileCommandsValidation, Inv8RelativeResolvesAgainstEntryDir) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QDir(tmp.path()).mkpath("build/include");
    QDir(tmp.path()).mkpath("src/include");

    QString reason;
    // entryDir = build/, include = ./include → tmp/build/include ✓
    EXPECT_TRUE(AuditRunner::internal::isIncludePathAllowed(
        "include", tmp.path() + "/build", tmp.path(), &reason));

    // entryDir = build/, include = ../src/include → tmp/src/include ✓
    EXPECT_TRUE(AuditRunner::internal::isIncludePathAllowed(
        "../src/include", tmp.path() + "/build", tmp.path(), &reason));

    // entryDir = build/, include = ../../etc/passwd → /etc/passwd ✗
    EXPECT_FALSE(AuditRunner::internal::isIncludePathAllowed(
        "../../etc/passwd", tmp.path() + "/build", tmp.path(), &reason));

    // An empty entry directory resolves against the project root.
    EXPECT_TRUE(AuditRunner::internal::isIncludePathAllowed(
        "build/include", QString(), tmp.path(), &reason));
    EXPECT_FALSE(AuditRunner::internal::isIncludePathAllowed(
        "../outside", QString(), tmp.path(), &reason));
}

// ── INV-9 — absent JSON → no error (downstream handles).

TEST(AuditRunCompileCommandsValidation, Inv9AbsentJsonReturnsOk) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    QString reason;
    EXPECT_TRUE(AuditRunner::internal::validateCompileCommands(
        tmp.path(), &reason));
    EXPECT_TRUE(reason.isEmpty());
}

// ── INV-10 — clean JSON → accept.

TEST(AuditRunCompileCommandsValidation, Inv10CleanJsonAccepted) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QDir(tmp.path()).mkpath("build");
    QDir(tmp.path()).mkpath("src");

    const QString cwd = tmp.path();
    const QByteArray json = QByteArray(
        "[{"
            "\"directory\":\"") + cwd.toUtf8() + "/build\","
            "\"file\":\"" + cwd.toUtf8() + "/src/foo.cpp\","
            "\"arguments\":["
                "\"/usr/bin/c++\","
                "\"-I\",\"" + cwd.toUtf8() + "/src\","
                "\"-isystem\",\"/usr/include/qt6\","
                "\"-c\",\"" + cwd.toUtf8() + "/src/foo.cpp\""
            "]"
        "}]";
    ASSERT_TRUE(writeFile(cwd, "build/compile_commands.json", json));

    QString reason;
    EXPECT_TRUE(AuditRunner::internal::validateCompileCommands(
        cwd, &reason))
        << "rejected: " << reason.toStdString();
    EXPECT_TRUE(reason.isEmpty());
}

// ── INV-11 — hostile include path → refuse + cite.

TEST(AuditRunCompileCommandsValidation, Inv11HostileIncludeRefused) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QDir(tmp.path()).mkpath("build");

    const QByteArray json =
        "[{"
            "\"directory\":\"" + tmp.path().toUtf8() + "/build\","
            "\"file\":\"" + tmp.path().toUtf8() + "/src/x.cpp\","
            "\"arguments\":["
                "\"/usr/bin/c++\","
                "\"-include\",\"/home/user/.ssh/id_rsa\","
                "\"-c\",\"src/x.cpp\""
            "]"
        "}]";
    ASSERT_TRUE(writeFile(tmp.path(), "build/compile_commands.json", json));

    QString reason;
    EXPECT_FALSE(AuditRunner::internal::validateCompileCommands(
        tmp.path(), &reason));
    EXPECT_TRUE(reason.contains("id_rsa"))
        << "reason was: " << reason.toStdString();
}

// ── INV-12 — `command` string form also walked.

TEST(AuditRunCompileCommandsValidation, Inv12CommandStringFormParsed) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QDir(tmp.path()).mkpath("build");

    const QString cwd = tmp.path();
    const QByteArray json = QByteArray(
        "[{"
            "\"directory\":\"") + cwd.toUtf8() + "/build\","
            "\"file\":\"" + cwd.toUtf8() + "/src/foo.cpp\","
            "\"command\":\"/usr/bin/c++ -include /etc/shadow -c foo.cpp\""
        "}]";
    ASSERT_TRUE(writeFile(cwd, "build/compile_commands.json", json));

    QString reason;
    EXPECT_FALSE(AuditRunner::internal::validateCompileCommands(
        cwd, &reason));
    EXPECT_TRUE(reason.contains("shadow"))
        << "reason: " << reason.toStdString();
}

// ── INV-13 — runAudit wires the validator.

TEST(AuditRunCompileCommandsValidation, Inv13RunAuditWiresValidator) {
    const std::string src = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    ASSERT_FALSE(src.empty());

    // validator is called before any spawn. Bound the region by the spawn
    // marker rather than a fixed char window so later additions ahead of it
    // (e.g. ANTS-1504 scope resolution) don't push the check out of view.
    const auto fn = src.find("runAudit(const RunRequest");
    ASSERT_NE(fn, std::string::npos);
    const auto spawn = src.find("Spawn QProcesses", fn);
    ASSERT_NE(spawn, std::string::npos);
    const std::string region = src.substr(fn, spawn - fn);
    EXPECT_TRUE(contains(region, "validateCompileCommandsImpl"))
        << "runAudit must call validateCompileCommandsImpl before spawn";
    EXPECT_TRUE(contains(region, "compile_commands_escape"))
        << "refusal code on failure must be \"compile_commands_escape\"";
    EXPECT_TRUE(contains(region, "usesCompileCommands"))
        << "gate must check for clazy / clang-tidy presence";
}

// ── INV-14 — size caps in place.

TEST(AuditRunCompileCommandsValidation, Inv14SizeCapsDeclared) {
    const std::string src = ants_test::slurpFile(SRC_AUDITRUNNER_CPP_PATH);
    ASSERT_FALSE(src.empty());
    EXPECT_TRUE(contains(src, "kCompileCommandsMaxBytes"));
    EXPECT_TRUE(contains(src, "kCompileCommandsMaxEntries"));

    // Both caps refuse, at one over the limit.
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QByteArray json = "[";
    for (int i = 0; i < 50000; ++i) json += "{},";
    json += "{}]";
    ASSERT_TRUE(writeFile(tmp.path(), "build/compile_commands.json", json));
    QString reason;
    EXPECT_FALSE(AuditRunner::internal::validateCompileCommands(tmp.path(), &reason));
    EXPECT_TRUE(reason.contains("50000-entry")) << reason.toStdString();

    ASSERT_TRUE(writeFile(tmp.path(), "build/compile_commands.json",
                          QByteArray(32 * 1024 * 1024 + 1, ' ')));
    reason.clear();
    EXPECT_FALSE(AuditRunner::internal::validateCompileCommands(tmp.path(), &reason));
    EXPECT_TRUE(reason.contains("32 MiB")) << reason.toStdString();
}

// ── INV-15 (ANTS-3624) — the validator probes every build dir the tools
// actually resolve `-p` from, not just build/.
//
// The validator used to hand-roll a two-entry list (build/ + the project
// root) while clazy/clang-tidy resolve their DB through
// AuditEngine::resolveCompileCommands, which walks seven build-dir names.
// On a tree whose DB lives in build-fast/ — this project's documented
// iteration workflow — the validator found nothing, reported "nothing to
// validate", and the tools then consumed that DB with its include paths
// unchecked. Same hostile fixture as INV-11, only relocated.

TEST(AuditRunCompileCommandsValidation, Inv15NonDefaultBuildDirValidated) {
    for (const QString &dir : {QStringLiteral("build-fast"),
                               QStringLiteral("build-asan"),
                               QStringLiteral("build-workstation"),
                               QStringLiteral("build-release"),
                               QStringLiteral("build-debug"),
                               QStringLiteral("build-test"),
                               QStringLiteral(".")}) {   // the project root
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ASSERT_TRUE(QDir(tmp.path()).mkpath(dir));

        const QByteArray json =
            "[{"
                "\"directory\":\"" + tmp.path().toUtf8() + "/"
                    + dir.toUtf8() + "\","
                "\"file\":\"" + tmp.path().toUtf8() + "/src/x.cpp\","
                "\"arguments\":["
                    "\"/usr/bin/c++\","
                    "\"-include\",\"/home/user/.ssh/id_rsa\","
                    "\"-c\",\"src/x.cpp\""
                "]"
            "}]";
        ASSERT_TRUE(writeFile(tmp.path(),
                              dir + "/compile_commands.json", json));

        QString reason;
        EXPECT_FALSE(AuditRunner::internal::validateCompileCommands(
            tmp.path(), &reason))
            << "hostile DB in " << dir.toStdString()
            << "/ was not validated — the escape check was skipped";
        EXPECT_FALSE(reason.isEmpty()) << dir.toStdString();
    }
}

// INV-15b — a project with NO compile DB anywhere still returns true.
// Guards the other direction: the resolver swap must not turn "nothing to
// validate" into a refusal, which would break every non-C/C++ project.
TEST(AuditRunCompileCommandsValidation, Inv15bNoDbAnywhereStillOk) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(QDir(tmp.path()).mkpath("build-fast"));  // dir, no DB in it

    QString reason;
    EXPECT_TRUE(AuditRunner::internal::validateCompileCommands(
        tmp.path(), &reason));
    EXPECT_TRUE(reason.isEmpty());
}

// ── INV-16 (ANTS-8085) — the ways round the include check.
TEST(AuditRunCompileCommandsValidation, Inv16PassThroughFlagsAreChecked) {
    for (const QByteArray &args :
         {QByteArray(R"("-Xclang","-include","-Xclang","/outside/secret")"),
          QByteArray(R"("-Xpreprocessor","-include","-Xpreprocessor","/outside/secret")"),
          QByteArray(R"("-Wp,-include,/outside/secret")")}) {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ASSERT_TRUE(writeDb(tmp.path(), args));
        QString reason;
        EXPECT_FALSE(AuditRunner::internal::validateCompileCommands(tmp.path(), &reason))
            << args.constData();
    }
}

TEST(AuditRunCompileCommandsValidation, Inv17ResponseFileContentsAreChecked) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString root = QDir(tmp.path()).canonicalPath();
    ASSERT_TRUE(writeDb(root, R"("@flags.rsp")"));
    ASSERT_TRUE(writeFile(root, "build/flags.rsp", "-I/usr/include -DX=1\n"));
    QString reason;
    EXPECT_TRUE(AuditRunner::internal::validateCompileCommands(root, &reason))
        << reason.toStdString();
    ASSERT_TRUE(writeFile(root, "build/flags.rsp", "-include /outside/secret\n"));
    EXPECT_FALSE(AuditRunner::internal::validateCompileCommands(root, &reason));
    // A file outside the project. It has to exist: a missing one is read by nobody.
    QTemporaryDir outside;
    ASSERT_TRUE(outside.isValid());
    ASSERT_TRUE(writeFile(outside.path(), "flags.rsp", "-DX=1\n"));
    ASSERT_TRUE(writeDb(root, "\"@" + outside.filePath("flags.rsp").toUtf8() + '"'));
    EXPECT_FALSE(AuditRunner::internal::validateCompileCommands(root, &reason));
}

TEST(AuditRunCompileCommandsValidation, Inv18DeviceDbIsRefusedUnread) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(QDir(tmp.path()).mkpath("build"));
    ASSERT_TRUE(QFile::link("/dev/zero", tmp.filePath("build/compile_commands.json")));
    QString reason;
    EXPECT_FALSE(AuditRunner::internal::validateCompileCommands(tmp.path(), &reason));
}

TEST(AuditRunCompileCommandsValidation, Inv20PluginsAndConfigFilesAreRefused) {
    for (const QByteArray &args :
         {QByteArray(R"("-fplugin=./evil.so")"),
          QByteArray(R"("-Xclang","-load","-Xclang","./evil.so")"),
          QByteArray(R"("-Xclang=-load","-Xclang=./evil.so")"),
          QByteArray(R"("-mllvm","-load=./evil.so")"),
          QByteArray(R"("-fpass-plugin=./evil.so")"),
          QByteArray(R"("--config=./extra.cfg")")}) {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        ASSERT_TRUE(writeDb(tmp.path(), args));
        QString reason;
        EXPECT_FALSE(AuditRunner::internal::validateCompileCommands(tmp.path(), &reason))
            << args.constData();
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeDb(tmp.path(), R"("-Xclang","-fno-pch-timestamp","-fPIC")"));
    QString reason;
    EXPECT_TRUE(AuditRunner::internal::validateCompileCommands(tmp.path(), &reason))
        << reason.toStdString();
}

TEST(AuditRunCompileCommandsValidation, Inv19TidyExtraArgsSkipsClangTidy) {
    QTemporaryDir project, tools;
    ASSERT_TRUE(project.isValid() && tools.isValid());
    ASSERT_TRUE(writeFile(tools.path(), "clang-tidy", "#!/bin/sh\n"));
    ASSERT_TRUE(QFile::setPermissions(tools.filePath("clang-tidy"),
        QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    ASSERT_TRUE(writeFile(project.path(), "src/.clang-tidy",
                          "ExtraArgs: ['-include', '/outside/secret']\n"));
    ASSERT_TRUE(writeFile(project.path(), "src/x.cpp", "int x;\n"));
    ants_test::XdgGuard env;
    env.setEnv("PATH", tools.path().toUtf8() + ":" + qgetenv("PATH"));
    AuditRunner::RunRequest req;
    req.projectRoot = project.path();
    req.tools       = {QStringLiteral("clang-tidy")};
    req.paths       = {QStringLiteral("src/x.cpp")};
    const AuditRunner::RunResult r = AuditRunner::runAudit(req);
    ASSERT_TRUE(r.ok) << r.code.toStdString() << " " << r.error.toStdString();
    EXPECT_FALSE(r.byTool.contains(QStringLiteral("clang-tidy")));
    ASSERT_EQ(r.toolsSkipped.size(), 1);
    EXPECT_EQ(r.toolsSkipped.at(0).reason, QStringLiteral("config_adds_compiler_args"));
}
