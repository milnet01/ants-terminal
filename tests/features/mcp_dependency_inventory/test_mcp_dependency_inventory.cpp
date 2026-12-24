// ANTS-5515 — dependency_inventory. Contract: spec.md beside this file.

#include <gtest/gtest.h>

#include "ciworkflows.h"
#include "dependencyinventory.h"
#include "claudeintegration.h"
#include "remotecontrol.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>

#include "../../_support/srcgrep.h"

namespace {

class Project {
public:
    void add(const QString &rel, const QByteArray &bytes) {
        const QString path = tmp.filePath(rel);
        ASSERT_TRUE(QDir().mkpath(QFileInfo(path).path()));
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(bytes);
        tracked.append(rel);
    }
    QJsonObject run() const { return DependencyInventory::run(tmp.path(), tracked); }
    QTemporaryDir tmp;
    QStringList tracked;
};

QList<QJsonObject> ofKind(const QJsonObject &env, const char *kind) {
    QList<QJsonObject> out;
    for (const auto &v : env.value("rows").toArray())
        if (v.toObject().value("kind").toString() == QLatin1String(kind))
            out.append(v.toObject());
    return out;
}

std::string dump(const QJsonObject &o) {
    return QJsonDocument(o).toJson().toStdString();
}

std::string str(const QJsonObject &o, const char *key) {
    return o.value(QLatin1String(key)).toString().toStdString();
}

}  // namespace

TEST(McpDependencyInventory, Ants5515UsesFormsStayApart) {
    Project p;
    p.add(".github/workflows/ci.yml",
          "jobs:\n"
          "  a:\n"
          "    steps:\n"
          "      - uses: actions/checkout@abc123 # v4.2.0\n"
          "      - uses: ./.github/actions/local\n"
          "      - uses: docker://alpine:3.20\n"
          "      # - uses: old/gone@v1\n"
          "      - uses: 'o/r/.github/workflows/x.yml@v2'\n");
    const QJsonObject env = p.run();
    const auto actions = ofKind(env, "action");
    ASSERT_EQ(actions.size(), 2) << dump(env);
    EXPECT_EQ(str(actions[0], "repo"), "actions/checkout");
    EXPECT_EQ(str(actions[0], "ref"), "abc123");
    EXPECT_EQ(str(actions[0], "version_comment"), "v4.2.0");
    EXPECT_EQ(str(actions[0], "file"), ".github/workflows/ci.yml");
    EXPECT_EQ(actions[0].value("line").toInt(), 4);
    EXPECT_EQ(str(actions[1], "repo"), "o/r");
    EXPECT_EQ(str(actions[1], "subpath"), ".github/workflows/x.yml");
    const auto local = ofKind(env, "local_action");
    ASSERT_EQ(local.size(), 1) << dump(env);
    EXPECT_EQ(str(local[0], "path"), "./.github/actions/local");
    const auto docker = ofKind(env, "docker_action");
    ASSERT_EQ(docker.size(), 1) << dump(env);
    EXPECT_EQ(str(docker[0], "image"), "alpine:3.20");
}

TEST(McpDependencyInventory, Ants5515RunnerForms) {
    Project p;
    p.add(".github/workflows/a.yaml",
          "  x:\n    runs-on: ubuntu-24.04 # pinned\n"
          "  y:\n    runs-on: [self-hosted, 'linux']\n"
          "  z:\n    runs-on:\n      - macos-14\n      - arm64\n    steps: []\n"
          "  w:\n    runs-on: ${{ matrix.os }}\n");
    const QJsonObject env = p.run();
    const auto rows = ofKind(env, "runner");
    QStringList labels;
    for (const auto &r : rows) labels.append(r.value("label").toString());
    EXPECT_EQ(labels, (QStringList{"ubuntu-24.04", "self-hosted", "linux", "macos-14", "arm64",
                                   "${{ matrix.os }}"})) << dump(env);
    EXPECT_EQ(rows.at(3).value("line").toInt(), 7);
    EXPECT_TRUE(rows.last().value("unresolved").toBool());
}

TEST(McpDependencyInventory, Ants5515ContainerImages) {
    Project p;
    p.add(".github/workflows/a.yml",
          "    container: ubuntu:24.04\n"
          "    services:\n      db:\n        image: registry.local:5000/db\n"
          "    container:\n      image: ${{ matrix.img }}\n");
    p.add("Dockerfile",
          "FROM --platform=linux/amd64 golang:1.23@sha256:ab AS build\n"
          "FROM build\nFROM scratch\nfrom alpine\n");
    p.add("tools/ci.Containerfile", "FROM $BASE\n");
    const QJsonObject env = p.run();
    const auto rows = ofKind(env, "container");
    ASSERT_EQ(rows.size(), 6) << dump(env);
    EXPECT_EQ(str(rows[0], "tag"), "24.04");
    EXPECT_EQ(str(rows[1], "image"), "registry.local:5000/db");
    EXPECT_FALSE(rows[1].contains("tag")) << "a port is not a tag";
    EXPECT_TRUE(rows[2].value("unresolved").toBool());
    EXPECT_EQ(str(rows[3], "tag"), "1.23");
    EXPECT_EQ(str(rows[3], "digest"), "sha256:ab");
    EXPECT_EQ(str(rows[3], "file"), "Dockerfile");
    EXPECT_EQ(str(rows[4], "image"), "alpine");
    EXPECT_EQ(rows[4].value("line").toInt(), 4);
    EXPECT_TRUE(rows[5].value("unresolved").toBool());
}

TEST(McpDependencyInventory, Ants5515RuntimeVersionsNameTheirFile) {
    Project p;
    p.add(".nvmrc", "\n20.11.0\n");
    p.add(".tool-versions", "ruby 3.3.0 # note\n");
    p.add("rust-toolchain", "1.85\n");
    p.add("pyproject.toml", "[project]\nrequires-python = \">=3.11,<4\"\n");
    p.add("CMakeLists.txt", "cmake_minimum_required(VERSION 3.21)\nfind_package(Qt6 6.2 REQUIRED)\n");
    p.add(".github/workflows/a.yml", "        with:\n          java-version: '21'\n");
    const QJsonObject env = p.run();
    QMap<std::string, std::string> found;
    for (const auto &r : ofKind(env, "runtime"))
        found[str(r, "name")] = str(r, "version") + " " + str(r, "file") + ":" +
                                std::to_string(r.value("line").toInt());
    EXPECT_EQ(found["node"], "20.11.0 .nvmrc:2") << dump(env);
    EXPECT_EQ(found["ruby"], "3.3.0 .tool-versions:1");
    EXPECT_EQ(found["python"], ">=3.11,<4 pyproject.toml:2");
    EXPECT_EQ(found["rust"], "1.85 rust-toolchain:1");
    EXPECT_FALSE(found.contains("cmake")) << "a minimum is a floor row (ANTS-7807)";
    EXPECT_EQ(found["qt"], "6.2 CMakeLists.txt:2");
    EXPECT_EQ(found["java"], "21 .github/workflows/a.yml:2");

    Project pkg;
    pkg.add("package.json", "{\n  \"engines\": {\n    \"node\": \">=20\"\n  }\n}\n");
    const auto rows = ofKind(pkg.run(), "runtime");
    ASSERT_EQ(rows.size(), 1);
    EXPECT_EQ(str(rows[0], "version"), ">=20");
    EXPECT_EQ(rows[0].value("line").toInt(), 3);
}

TEST(McpDependencyInventory, Ants5515NoSourceIsSaid) {
    Project p;
    p.add("package.json", "{}\n");
    p.add("README.md", "Needs node 18 and go 1.20.\n");
    p.add("nested/go.mod", "go 1.20\n");
    const QJsonObject env = p.run();
    const auto rows = ofKind(env, "runtime");
    ASSERT_EQ(rows.size(), 1) << dump(env);
    EXPECT_EQ(str(rows[0], "name"), "node");
    EXPECT_TRUE(rows[0].value("version").isNull());
    EXPECT_TRUE(rows[0].value("no_authoritative_source").toBool());
    EXPECT_EQ(str(rows[0], "file"), "package.json");
}

TEST(McpDependencyInventory, Ants5515SilenceIsNamed) {
    QTemporaryDir tmp;
    const QJsonObject none = DependencyInventory::run(tmp.path(), {});
    EXPECT_TRUE(none.value("ok").toBool());
    EXPECT_EQ(none.value("skipped").toArray().at(0).toString(), QStringLiteral("tracked_files"));
    EXPECT_FALSE(none.value("not_covered").toArray().isEmpty());

    Project p;
    p.add("third_party/x/Dockerfile", "FROM a\n");
    p.add("third_party/x/CMakeLists.txt", "cmake_minimum_required(VERSION 2.8)\n");
    const QJsonObject env = p.run();
    EXPECT_TRUE(env.value("rows").toArray().isEmpty()) << dump(env);
    EXPECT_FALSE(env.value("not_covered").toArray().isEmpty());
}

TEST(McpDependencyInventory, Ants5515VerbIsWiredAndOffline) {
    const std::string reg = ants_test::slurpFile(ANTS_MCP_REGISTRY_SOURCE);
    EXPECT_NE(reg.find("registerToolProvider(\"dependency_inventory\""), std::string::npos);
    const std::string ci = ants_test::slurpClaudeIntegration();
    EXPECT_NE(ci.find("t[\"name\"] = \"dependency_inventory\""), std::string::npos);
    EXPECT_EQ(ClaudeIntegration::callerCwdContractFor(QStringLiteral("dependency_inventory")),
              ClaudeIntegration::CallerCwdContract::Required);

    // Nothing leaves the machine: lookups belong to the check-dependencies skill.
    const QString srcDir = QString::fromUtf8(ANTS_SOURCE_DIR) + QStringLiteral("/src");
    const std::string seam =
        ants_test::slurpFile((srcDir + QStringLiteral("/dependencyinventory.cpp")).toUtf8().constData());
    ASSERT_FALSE(seam.empty());
    for (const char *reach : {"QNetwork", "QProcess", "QTcpSocket", "QSslSocket", "curl"})
        EXPECT_EQ(seam.find(reach), std::string::npos) << reach;

    Project p;
    p.add("Dockerfile", "FROM a:1\n");
    RemoteControl rc(nullptr);
    const QJsonObject env =
        rc.cmdDependencyInventory(QJsonObject{{"caller_cwd", p.tmp.path()}}).object();
    EXPECT_TRUE(env.value("ok").toBool()) << dump(env);
    EXPECT_EQ(env.value("skipped").toArray().at(0).toString(), QStringLiteral("tracked_files"))
        << "the fixture is no git repository, and the reply must say what that cost";
}

// ANTS-6450 — a tracked file that is a symlink out of the root is not read.
TEST(McpDependencyInventory, Ants6450SymlinkOutOfRootIsNotRead) {
    QTemporaryDir outside;
    ASSERT_TRUE(outside.isValid());
    {
        QFile f(outside.filePath(".nvmrc"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("20.11.0\n");
    }
    Project p;
    ASSERT_TRUE(QFile::link(outside.filePath(".nvmrc"), p.tmp.filePath(".nvmrc")));
    p.tracked.append(".nvmrc");
    EXPECT_TRUE(ofKind(p.run(), "runtime").isEmpty()) << dump(p.run());
}

// ANTS-6637 — a CMakeLists.txt yields a runtime and a floor from one read, so
// files_read counts it once.
TEST(McpDependencyInventory, Ants6637CMakeListsIsReadOnce) {
    Project p;
    p.add("CMakeLists.txt", "cmake_minimum_required(VERSION 3.21)\nfind_package(Qt6 6.2 REQUIRED)\n");
    const QJsonObject env = p.run();
    EXPECT_EQ(env.value("files_read").toInt(), 1) << dump(env);
    EXPECT_EQ(ofKind(env, "runtime").size(), 1) << dump(env);
    EXPECT_EQ(ofKind(env, "floor").size(), 1) << dump(env);
}

// ANTS-7807 — cmake_minimum_required is the oldest CMake the build accepts, not
// a version anything runs on, so it is a floor row and draws no runtime row,
// sourced or not.
TEST(McpDependencyInventory, Ants7807CMakeMinimumIsAFloor) {
    Project p;
    p.add("CMakeLists.txt", "project(x)\ncmake_minimum_required(VERSION 3.21)\n");
    const QJsonObject env = p.run();
    const auto floors = ofKind(env, "floor");
    ASSERT_EQ(floors.size(), 1) << dump(env);
    EXPECT_EQ(str(floors[0], "name"), "cmake");
    EXPECT_EQ(str(floors[0], "version"), "3.21");
    EXPECT_EQ(str(floors[0], "file"), "CMakeLists.txt");
    EXPECT_EQ(floors[0].value("line").toInt(), 2);
    EXPECT_TRUE(ofKind(env, "runtime").isEmpty()) << dump(env);
}

// ANTS-7963 — so are go.mod's go line, rust-version and a requires-python that
// sets only a minimum.
TEST(McpDependencyInventory, Ants7963LanguageMinimumsAreFloors) {
    Project p;
    p.add("go.mod", "module x\n\ngo 1.23.1\n");
    p.add("pyproject.toml", "[project]\nrequires-python = \">=3.11\"\n");
    p.add("Cargo.toml", "[package]\nrust-version = \"1.80\"\n");
    const QJsonObject env = p.run();
    QMap<std::string, std::string> found;
    for (const auto &r : ofKind(env, "floor"))
        found[str(r, "name")] = str(r, "version") + " " + str(r, "file") + ":" +
                                std::to_string(r.value("line").toInt());
    EXPECT_EQ(found["go"], "1.23.1 go.mod:3") << dump(env);
    EXPECT_EQ(found["python"], ">=3.11 pyproject.toml:2");
    EXPECT_EQ(found["rust"], "1.80 Cargo.toml:2");
    EXPECT_TRUE(ofKind(env, "runtime").isEmpty()) << dump(env);

    // ANTS-8084 — an excluded version leaves it a minimum.
    for (const char *range : {">=3.8,!=3.9.0", ">=3.8, !=3.9.*, !=3.10.1", "!=3.9.0,>=3.8"}) {
        Project excluding;
        excluding.add("pyproject.toml",
                      QByteArray("[project]\nrequires-python = \"") + range + "\"\n");
        const auto floors = ofKind(excluding.run(), "floor");
        ASSERT_EQ(floors.size(), 1) << range;
        EXPECT_EQ(str(floors[0], "version"), range);
    }

    Project exact;
    exact.add("pyproject.toml", "[project]\nrequires-python = \"==3.11.*\"\n");
    EXPECT_EQ(ofKind(exact.run(), "runtime").size(), 1) << dump(exact.run());
}

// ANTS-7305 (MCP-16) — a vendored folder's MANIFEST.json says what each copy
// is pinned to; its sources still draw no row.
TEST(McpDependencyInventory, Ants7305VendoredManifestPins) {
    Project p;
    p.add("third_party/g/MANIFEST.json",
          "{\n"
          "  \"runtime\": {\n"
          "    \"name\": \"tree-sitter\",\n"
          "    \"repo\": \"https://github.com/tree-sitter/tree-sitter\",\n"
          "    \"tag\": \"v0.27.2\",\n"
          "    \"commit\": \"3fb7be49\"\n"
          "  },\n"
          "  \"grammars\": [\n"
          "    {\"lang\": \"c\", \"repo\": \"https://github.com/tree-sitter/tree-sitter-c\",\n"
          "     \"tag\": \"v0.24.2\", \"commit\": \"b780e47f\"},\n"
          "    {\"lang\": \"ruby\", \"repo\": \"https://github.com/tree-sitter/tree-sitter-ruby\",\n"
          "     \"commit\": \"ad907a69\", \"pin_reason\": \"past v0.23.1 for a fix\"}\n"
          "  ]\n"
          "}\n");
    p.add("third_party/g/c/src/parser.c", "int x;\n");
    const QJsonObject env = p.run();
    const auto rows = ofKind(env, "vendored");
    ASSERT_EQ(rows.size(), 3) << dump(env);
    EXPECT_EQ(str(rows[0], "name"), "tree-sitter");
    EXPECT_EQ(str(rows[0], "tag"), "v0.27.2");
    EXPECT_EQ(str(rows[0], "commit"), "3fb7be49");
    EXPECT_EQ(str(rows[0], "file"), "third_party/g/MANIFEST.json");
    EXPECT_EQ(rows[0].value("line").toInt(), 6);
    EXPECT_EQ(str(rows[1], "name"), "c");
    EXPECT_EQ(str(rows[1], "repo"), "https://github.com/tree-sitter/tree-sitter-c");
    EXPECT_EQ(rows[1].value("line").toInt(), 10);
    EXPECT_EQ(str(rows[2], "name"), "ruby");
    EXPECT_FALSE(rows[2].contains("tag")) << dump(rows[2]);
    EXPECT_EQ(str(rows[2], "pin_reason"), "past v0.23.1 for a fix");
    EXPECT_EQ(env.value("rows").toArray().size(), 3) << "the vendored source draws no row";
}

// ANTS-7305 (MCP-16) — a Flatpak manifest's runtime and each module source.
// A YAML file that is no Flatpak manifest draws nothing.
TEST(McpDependencyInventory, Ants7305FlatpakManifestSources) {
    Project p;
    p.add("packaging/flatpak/a.b.C.yml",
          "app-id: a.b.C\n"
          "runtime: org.kde.Platform\n"
          "runtime-version: '6.9'\n"
          "modules:\n"
          "  - name: lua\n"
          "    sources:\n"
          "      - type: archive\n"
          "        url: https://www.lua.org/ftp/lua-5.4.9.tar.gz\n"
          "        sha256: 2335b6c5\n"
          "  - name: lib\n"
          "    sources:\n"
          "      - type: git\n"
          "        url: https://example.org/lib.git\n"
          "        tag: v1.2\n"
          "        commit: abc123\n"
          "      - type: dir\n"
          "        path: ..\n");
    p.add("config.yaml", "url: https://example.org/x.tar.gz\nmodules:\n  - type: archive\n");
    const QJsonObject env = p.run();
    const auto rt = ofKind(env, "runtime");
    ASSERT_EQ(rt.size(), 1) << dump(env);
    EXPECT_EQ(str(rt[0], "name"), "org.kde.Platform");
    EXPECT_EQ(str(rt[0], "version"), "6.9");
    EXPECT_EQ(rt[0].value("line").toInt(), 3);
    const auto src = ofKind(env, "flatpak_source");
    ASSERT_EQ(src.size(), 2) << dump(env);
    EXPECT_EQ(str(src[0], "module"), "lua");
    EXPECT_EQ(str(src[0], "type"), "archive");
    EXPECT_EQ(str(src[0], "url"), "https://www.lua.org/ftp/lua-5.4.9.tar.gz");
    EXPECT_EQ(str(src[0], "sha256"), "2335b6c5");
    EXPECT_EQ(src[0].value("line").toInt(), 7);
    EXPECT_EQ(str(src[1], "module"), "lib");
    EXPECT_EQ(str(src[1], "tag"), "v1.2");
    EXPECT_EQ(str(src[1], "commit"), "abc123");
    EXPECT_EQ(str(src[1], "file"), "packaging/flatpak/a.b.C.yml");
}

// ANTS-7305 (MCP-16) — CMake's FetchContent_Declare names what it fetches.
TEST(McpDependencyInventory, Ants7305FetchContentPins) {
    Project p;
    p.add("CMakeLists.txt",
          "cmake_minimum_required(VERSION 3.21)\n"
          "FetchContent_Declare(googletest\n"
          "    GIT_REPOSITORY https://github.com/google/googletest.git\n"
          "    GIT_TAG        v1.18.0)\n"
          "FetchContent_Declare(zlib URL https://example.org/z.tar.gz URL_HASH SHA256=abc)\n");
    const QJsonObject env = p.run();
    const auto rows = ofKind(env, "fetchcontent");
    ASSERT_EQ(rows.size(), 2) << dump(env);
    EXPECT_EQ(str(rows[0], "name"), "googletest");
    EXPECT_EQ(str(rows[0], "repo"), "https://github.com/google/googletest.git");
    EXPECT_EQ(str(rows[0], "tag"), "v1.18.0");
    EXPECT_EQ(rows[0].value("line").toInt(), 2);
    EXPECT_EQ(str(rows[1], "name"), "zlib");
    EXPECT_EQ(str(rows[1], "url"), "https://example.org/z.tar.gz");
    EXPECT_EQ(str(rows[1], "hash"), "SHA256=abc");
    EXPECT_EQ(env.value("files_read").toInt(), 1) << dump(env);
}

// ANTS-7278 — a workflow file is one CiWorkflows::files() lists: directly in
// .github/workflows, so a file in a subfolder is not read here either.
TEST(McpDependencyInventory, Ants7278WorkflowFilesAreCiWorkflowsFiles) {
    Project p;
    const QByteArray steps = "jobs:\n  a:\n    steps:\n      - uses: actions/checkout@v4\n";
    p.add(".github/workflows/ci.yml", steps);
    p.add(".github/workflows/sub/x.yml", steps);
    QStringList read;
    for (const auto &row : ofKind(p.run(), "action"))
        read.append(row.value("file").toString());
    QStringList listed;
    for (const QString &name : CiWorkflows::files(p.tmp.path()))
        listed.append(CiWorkflows::kDirRel + QLatin1Char('/') + name);
    EXPECT_EQ(read, listed) << read.join(' ').toStdString();
    EXPECT_EQ(read, QStringList{QStringLiteral(".github/workflows/ci.yml")});
}

// ANTS-7832 — a Python project with no lock file read nothing that lists
// its library versions, and said nothing more. The reply names an
// installed-package audit then, and a run with no rows names audit_run.
TEST(McpDependencyInventory, Ants7832EmptyRunNamesTheNextStep) {
    Project py;
    py.add("pyproject.toml", "[project]\nname = \"x\"\n");
    py.add("analysis/core.py", "import numpy\n");
    const QString pyHint = py.run().value("hint").toString();
    EXPECT_TRUE(pyHint.contains(QStringLiteral("pip-audit"))) << pyHint.toStdString();

    // A tracked lock file is something audit_run's scanners can read.
    Project locked;
    locked.add("pyproject.toml", "[project]\nname = \"x\"\n");
    locked.add("uv.lock", "version = 1\n");
    EXPECT_FALSE(locked.run().value("hint").toString().contains(QStringLiteral("pip-audit")));

    // Not a Python project (a helper script does not make one), and nothing
    // found: the general half only.
    Project c;
    c.add("src/main.c", "int main(void) { return 0; }\n");
    c.add("tools/gen.py", "print(1)\n");
    const QJsonObject env = c.run();
    ASSERT_TRUE(env.value("rows").toArray().isEmpty()) << dump(env);
    const QString other = env.value("hint").toString();
    EXPECT_TRUE(other.contains(QStringLiteral("audit_run"))) << other.toStdString();
    EXPECT_FALSE(other.contains(QStringLiteral("pip-audit"))) << other.toStdString();
}
