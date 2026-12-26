// ANTS-5347 — github_file. Contract: spec.md beside this file.

#include <gtest/gtest.h>

#include "githubfile.h"
#include "mcpprojection.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>

#include "../../_support/srcgrep.h"

#ifndef ANTS_SOURCE_DIR
#error "ANTS_SOURCE_DIR compile definition required"
#endif

namespace {

std::string dump(const QJsonObject &o) { return QJsonDocument(o).toJson().toStdString(); }

// A fake `gh` first on PATH. It logs its arguments and answers `api <endpoint>`
// from the file named by the endpoint with / ? = % turned to _; with none it
// answers as GitHub does for a 404. A ".fail" beside it makes the call fail.
class FakeGh {
public:
    explicit FakeGh(bool present = true) : m_path(qgetenv("PATH")) {
        if (present) {
            QFile gh(m_dir.filePath(QStringLiteral("gh")));
            EXPECT_TRUE(gh.open(QIODevice::WriteOnly));
            gh.write("#!/bin/bash\n"
                     "echo \"$*\" >> \"$FAKE_DIR/calls.log\"\n"
                     "f=\"$FAKE_DIR/${2//[\\/?=%]/_}\"\n"
                     "[[ -f $f.fail ]] && { echo 'HTTP 401: Bad credentials' >&2; exit 1; }\n"
                     "[[ -f $f ]] && { printf '%s' \"$(<\"$f\")\"; exit 0; }\n"
                     "printf '{\"message\":\"Not Found\",\"status\":\"404\"}'\n"
                     "echo 'gh: Not Found (HTTP 404)' >&2; exit 1\n");
            gh.close();
            gh.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            qputenv("PATH", m_dir.path().toUtf8() + ':' + m_path);
        } else {
            qputenv("PATH", m_dir.path().toUtf8());
        }
        qputenv("FAKE_DIR", m_dir.path().toUtf8());
    }
    ~FakeGh() {
        qputenv("PATH", m_path);
        qunsetenv("FAKE_DIR");
    }
    void put(const char *name, const QByteArray &body) const {
        QFile f(m_dir.filePath(QString::fromLatin1(name)));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(body);
    }
    // A contents reply for a file, its bytes wrapped as GitHub wraps them.
    void putFile(const char *name, const QByteArray &bytes, bool withContent = true) const {
        QByteArray b64 = bytes.toBase64();
        for (qsizetype i = 60; i < b64.size(); i += 61) b64.insert(i, '\n');
        put(name, QJsonDocument(QJsonObject{{"type", "file"}, {"sha", "abc123"}, {"size", double(bytes.size())},
                                            {"encoding", withContent ? "base64" : "none"},
                                            {"content", withContent ? QString::fromLatin1(b64) : QString()}})
                      .toJson(QJsonDocument::Compact));
    }
    QStringList calls() const {
        QFile f(m_dir.filePath(QStringLiteral("calls.log")));
        if (!f.open(QIODevice::ReadOnly)) return {};
        return QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    }

private:
    QTemporaryDir m_dir;
    QByteArray m_path;
};

QJsonObject ask(QJsonObject args, bool redact = false) {
    if (!args.contains("repo")) args["repo"] = "o/r";
    if (!args.contains("ref")) args["ref"] = "v1";
    if (!args.contains("path")) args["path"] = "src/a.cpp";
    return GithubFile::run(QDir::tempPath(), args, redact);
}

QString code(const QJsonObject &r) { return r.value("code").toString(); }

const char *const kA = "repos_o_r_contents_src_a.cpp_ref_v1";
const QByteArray kSource = "int one;\nint two() {\n    return 2;\n}\nint three;\n";

} // namespace

TEST(GithubFile, Inv1AsksForTheFileAtTheRef) {
    const FakeGh gh;
    ask({{"path", "a b/c#.txt"}, {"ref", "v1.0+x"}});
    const QJsonObject r = GithubFile::run(QDir::tempPath(), {{"repo", "o/r.js"}, {"path", "x"}}, false);
    EXPECT_EQ(gh.calls(), (QStringList{QStringLiteral("api repos/o/r/contents/a%20b/c%23.txt?ref=v1.0%2Bx"),
                                       QStringLiteral("api repos/o/r.js/contents/x")}));
    EXPECT_EQ(code(r), QStringLiteral("not_found"));

    gh.putFile("repos_o_r_contents_x", "hi\n");
    const QJsonObject noRef = GithubFile::run(QDir::tempPath(), {{"repo", "o/r"}, {"path", "x"}}, false);
    EXPECT_TRUE(noRef.value("ok").toBool()) << dump(noRef);
    EXPECT_TRUE(noRef.value("ref").isNull());
}

TEST(GithubFile, Inv2SlicesAsReadRegionDoes) {
    const FakeGh gh;
    gh.putFile(kA, kSource);
    const QJsonObject whole = ask({});
    EXPECT_EQ(whole.value("kind").toString(), QStringLiteral("file")) << dump(whole);
    EXPECT_EQ(whole.value("repo").toString(), QStringLiteral("o/r"));
    EXPECT_EQ(whole.value("ref").toString(), QStringLiteral("v1"));
    EXPECT_EQ(whole.value("path").toString(), QStringLiteral("src/a.cpp"));
    EXPECT_EQ(whole.value("sha").toString(), QStringLiteral("abc123"));
    EXPECT_EQ(whole.value("size").toInt(), int(kSource.size()));
    EXPECT_EQ(whole.value("lines").toArray().size(), 5);
    EXPECT_EQ(ask({{"start_line", 3}}).value("lines").toArray(), (QJsonArray{"    return 2;"}));
    EXPECT_EQ(ask({{"start_line", 4}, {"end_line", 5}}).value("lines").toArray(), (QJsonArray{"}", "int three;"}));
    const QJsonObject body = ask({{"symbol", "two"}});
    EXPECT_EQ(body.value("start_line").toInt(), 2) << dump(body);
    EXPECT_EQ(body.value("end_line").toInt(), 4);
    const QJsonObject miss = ask({{"symbol", "absent"}});
    EXPECT_EQ(code(miss), QStringLiteral("symbol_not_found"));
    EXPECT_TRUE(miss.value("error").toString().startsWith(QStringLiteral("github_file: "))) << dump(miss);
    EXPECT_FALSE(QString::fromStdString(dump(miss)).contains(QDir::tempPath())) << dump(miss);

    gh.putFile("repos_o_r_contents_R.md_ref_v1", "# Top\n\n## Use\n\nrun it\n");
    EXPECT_EQ(ask({{"path", "R.md"}, {"section", "Use"}}).value("start_line").toInt(), 3);
}

TEST(GithubFile, Inv3PatternKeepsMatchingLines) {
    const FakeGh gh;
    gh.putFile(kA, kSource);
    const QJsonObject r = ask({{"pattern", "^int "}});
    EXPECT_EQ(r.value("matches").toArray(), (QJsonArray{QJsonObject{{"line", 1}, {"text", "int one;"}},
                                                        QJsonObject{{"line", 2}, {"text", "int two() {"}},
                                                        QJsonObject{{"line", 5}, {"text", "int three;"}}}))
        << dump(r);
    EXPECT_EQ(r.value("matches_total").toInt(), 3);
    EXPECT_EQ(r.value("lines_searched").toInt(), 5);
    EXPECT_FALSE(r.contains("lines"));
    // Lines 3 and 4 are context of both 2 and 5, and come once.
    QStringList got;
    for (const QJsonValue v : ask({{"pattern", "^int t"}, {"context", 2}}).value("matches").toArray()) {
        const QJsonObject o = v.toObject();
        got << QString::number(o.value("line").toInt()) + (o.value("context").toBool() ? "c" : "");
    }
    EXPECT_EQ(got, (QStringList{"1c", "2", "3c", "4c", "5"}));
    const QJsonObject capped = ask({{"pattern", "int"}, {"max_results", 1}});
    EXPECT_EQ(capped.value("matches").toArray().size(), 1);
    EXPECT_EQ(capped.value("matches_total").toInt(), 3);
    EXPECT_TRUE(capped.value("matches_truncated").toBool());
    const QJsonObject none = ask({{"pattern", "INT"}});
    EXPECT_TRUE(none.value("ok").toBool());
    EXPECT_EQ(none.value("matches_total").toInt(-1), 0);

    // A count that would be wrong is refused: a cut file, or a pattern the
    // match engine gives up on.
    gh.putFile("repos_o_r_contents_long_ref_v1", QByteArray("a\n").repeated(1024 * 1024 + 8));
    EXPECT_EQ(code(ask({{"path", "long"}, {"pattern", "a"}})), QStringLiteral("too_large"));
    gh.putFile("repos_o_r_contents_slow_ref_v1", QByteArray(60, 'a') + "!\n");
    EXPECT_EQ(code(ask({{"path", "slow"}, {"pattern", "^(a+)+$"}})), QStringLiteral("bad_args"));
}

TEST(GithubFile, Inv4FolderListsItsEntries) {
    const FakeGh gh;
    gh.put("repos_o_r_contents__ref_v1",
           R"([{"name":"src","type":"dir","size":0,"url":"u"},{"name":"a.c","type":"file","size":7,"url":"u"}])");
    const QJsonObject r = ask({{"path", "."}});
    EXPECT_EQ(r.value("kind").toString(), QStringLiteral("dir")) << dump(r);
    EXPECT_EQ(r.value("count").toInt(), 2);
    EXPECT_FALSE(r.value("truncated").toBool(true));
    EXPECT_EQ(r.value("entries").toArray(), (QJsonArray{QJsonObject{{"name", "src"}, {"type", "dir"}},
                                                        QJsonObject{{"name", "a.c"}, {"type", "file"}, {"size", 7}}}));
    EXPECT_EQ(code(ask({{"path", "."}, {"pattern", "x"}})), QStringLiteral("bad_args")) << "a listing answers no search";
}

TEST(GithubFile, Inv5LargeFileIsReadByItsBlob) {
    const FakeGh gh;
    gh.putFile(kA, kSource, /*withContent=*/false);
    EXPECT_EQ(code(ask({})), QStringLiteral("not_found"));   // no blob to answer with yet
    gh.put("repos_o_r_git_blobs_abc123",
           QJsonDocument(QJsonObject{{"content", QString::fromLatin1(kSource.toBase64())}}).toJson());
    EXPECT_EQ(ask({}).value("lines").toArray().size(), 5);
    EXPECT_EQ(gh.calls().last(), QStringLiteral("api repos/o/r/git/blobs/abc123"));
    gh.put("repos_o_r_git_blobs_abc123", R"({"content":"aW50"})");
    EXPECT_EQ(code(ask({})), QStringLiteral("github_unavailable"));

    const qsizetype before = gh.calls().size();
    gh.put(kA, R"({"type":"file","sha":"abc123","size":4194305,"encoding":"none","content":""})");
    EXPECT_EQ(code(ask({})), QStringLiteral("too_large"));
    EXPECT_EQ(gh.calls().size(), before + 1);
}

TEST(GithubFile, Inv6BadArgumentsStartNoProcess) {
    const FakeGh gh;
    for (const char *repo : {"", "o", "o/r\n", "o/r/x", "-o/r", "o/..", "o/r?x", "o r/x"})
        EXPECT_EQ(code(ask({{"repo", repo}})), QStringLiteral("bad_args")) << repo;
    for (const char *ref : {"", "-x", "a..b", "a b"})
        EXPECT_EQ(code(ask({{"ref", ref}})), QStringLiteral("bad_args")) << ref;
    for (const char *path : {"/etc/passwd", "../x", "a/../b", "a//b", "a/./b", "a\\b", "a/"})
        EXPECT_EQ(code(ask({{"path", path}})), QStringLiteral("bad_path")) << path;
    EXPECT_EQ(code(ask({{"path", ""}})), QStringLiteral("bad_args"));
    EXPECT_EQ(code(ask({{"pattern", "x"}, {"symbol", "y"}})), QStringLiteral("bad_args"));
    EXPECT_EQ(code(ask({{"section", "x"}, {"end_line", 2}})), QStringLiteral("bad_args"));
    EXPECT_EQ(code(ask({{"pattern", "("}})), QStringLiteral("bad_args"));
    EXPECT_EQ(code(ask({{"context", 21}})), QStringLiteral("bad_args"));
    EXPECT_EQ(code(ask({{"start_line", 0}})), QStringLiteral("bad_args"));
    EXPECT_EQ(code(ask({{"start_line", 5}, {"end_line", 4}})), QStringLiteral("bad_args"));
    EXPECT_TRUE(gh.calls().isEmpty()) << gh.calls().join('|').toStdString();
}

TEST(GithubFile, Inv7FailuresAreNamed) {
    {
        const FakeGh gh;
        const QJsonObject missing = ask({});
        EXPECT_EQ(code(missing), QStringLiteral("not_found")) << dump(missing);
        gh.put("repos_o_r_contents_src_a.cpp_ref_v1.fail", "");
        const QJsonObject denied = ask({});
        EXPECT_EQ(code(denied), QStringLiteral("github_unavailable"));
        EXPECT_TRUE(denied.value("stderr_tail").toString().contains(QStringLiteral("Bad credentials")));
        gh.put("repos_o_r_contents_sub_ref_v1", R"({"type":"submodule","sha":"1","size":0})");
        EXPECT_EQ(code(ask({{"path", "sub"}})), QStringLiteral("bad_path"));
    }
    const FakeGh absent(false);
    EXPECT_EQ(code(ask({})), QStringLiteral("runner_missing"));
}

TEST(GithubFile, Inv8SecretsAreRedacted) {
    const FakeGh gh;
    const QByteArray token = QByteArray("ghp_") + QByteArray(36, 'a');
    gh.putFile(kA, "key = " + token + "\n");
    const QString secret = QString::fromLatin1(token);
    EXPECT_TRUE(QString::fromStdString(dump(ask({}))).contains(secret));
    EXPECT_FALSE(QString::fromStdString(dump(ask({}, true))).contains(secret));
    const QJsonObject r = ask({{"pattern", "key"}}, true);
    EXPECT_EQ(r.value("matches_total").toInt(), 1) << dump(r);
    EXPECT_FALSE(QString::fromStdString(dump(r)).contains(secret));
}

TEST(GithubFile, Inv9Wiring) {
    const std::string reg = ants_test::slurpFile(ANTS_MCP_REGISTRY_SOURCE);
    EXPECT_NE(ants_test::slurpFunctionBody(
                  reg, "void registerRcForwards(ToolSink &sink, const RemoteControlGetter &rc) {")
                  .find("registerToolProvider(\"github_file\""),
              std::string::npos);
    const std::string ci = ants_test::slurpClaudeIntegration();
    EXPECT_NE(ci.find("t[\"name\"] = \"github_file\""), std::string::npos);
    EXPECT_NE(ci.find("toolName == QStringLiteral(\"github_file\")) return C::Required"), std::string::npos);
    EXPECT_TRUE(mcp::isOffloadEligible(QStringLiteral("github_file")));
}
