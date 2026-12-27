// ANTS-6295 — open pull requests and issues on the status bar. See spec.md.

#include "../../_support/xdg_guard.h"

#include "mainwindow.h"
#include "repobadge.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QRegularExpression>
#include <QTabWidget>
#include <QTemporaryDir>

#include <functional>

namespace {

const QString kSlug = QStringLiteral("some-one/thing.x");

bool waitUntil(const std::function<bool()> &done) {
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > 10000) return false;
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    return true;
}

bool writeFile(const QString &path, const QByteArray &text, bool executable = false) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(text) != text.size()) return false;
    f.close();
    return !executable || f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
}

QString html(int prs, int issues) {
    return RepoBadge::openWorkHtml({QStringLiteral("PUBLIC"), prs, issues}, kSlug,
                                   QStringLiteral("#123456"));
}
QString shown(const QString &html) {
    QString text = html;
    return text.remove(QRegularExpression(QStringLiteral("<[^>]*>")));
}

}  // namespace

// INV-1
TEST(RepoOpenWork, OneQueryNamesTheRepositoryInVariablesOnly) {
    const QStringList args = RepoBadge::queryArgs(QStringLiteral("-x/--y"), QStringLiteral("--z"));
    EXPECT_TRUE(args.contains(QStringLiteral("o=-x")));
    EXPECT_TRUE(args.contains(QStringLiteral("n=--y")));
    EXPECT_TRUE(args.contains(QStringLiteral("b=refs/heads/--z")));
    EXPECT_FALSE(args.contains(QStringLiteral("-x")));
    EXPECT_EQ(args.filter(QStringLiteral("--y")).size(), 1);
    const QStringList query = args.filter(QStringLiteral("query="));
    ASSERT_EQ(query.size(), 1);
    for (const char *field : {"visibility", "pullRequests(states:OPEN)", "issues(states:OPEN)",
                              "statusCheckRollup{state", "... on CheckRun{name conclusion detailsUrl}",
                              "... on StatusContext{context state targetUrl}"})
        EXPECT_TRUE(query.first().contains(QLatin1String(field))) << field;

    const RepoBadge::Stats got = RepoBadge::parse(
        R"({"data":{"repository":{"visibility":"PRIVATE","pullRequests":{"totalCount":2},)"
        R"("issues":{"totalCount":5}}}})");
    EXPECT_EQ(got.visibility, QStringLiteral("PRIVATE"));
    EXPECT_EQ(got.openPrs, 2);
    EXPECT_EQ(got.openIssues, 5);
    for (const char *bad : {"", "not json", R"({"data":{"repository":null}})"})
        EXPECT_TRUE(RepoBadge::parse(bad).visibility.isEmpty()) << bad;
}

// INV-2, INV-3
TEST(RepoOpenWork, EachCountAboveZeroLinksToItsList) {
    EXPECT_EQ(shown(html(2, 5)), QStringLiteral("2 PRs · 5 issues"));
    EXPECT_EQ(shown(html(1, 1)), QStringLiteral("1 PR · 1 issue"));
    EXPECT_EQ(shown(html(0, 3)), QStringLiteral("3 issues"));
    EXPECT_EQ(shown(html(4, 0)), QStringLiteral("4 PRs"));
    EXPECT_TRUE(html(0, 0).isEmpty());

    const QStringList parts = html(2, 5).split(QStringLiteral(" · "));
    ASSERT_EQ(parts.size(), 2);
    EXPECT_TRUE(parts[0].contains(QStringLiteral("\"https://github.com/some-one/thing.x/pulls\"")));
    EXPECT_TRUE(parts[1].contains(QStringLiteral("\"https://github.com/some-one/thing.x/issues\"")));
}

// INV-5, INV-6
TEST(RepoOpenWork, TheChecksAreTheNewestCommitsThatHasAny) {
    const auto checks = [](const QByteArray &commits) {
        return RepoBadge::parse(R"({"data":{"repository":{"visibility":"PUBLIC","ref":{"target":{"history":{"nodes":[)"
                                + commits + "]}}}}}}").checks;
    };
    const auto commit = [](const char *id, const char *state, const char *contexts = "") {
        return QByteArray(R"({"oid":")") + id + R"(","statusCheckRollup":{"state":")" + state
               + R"(","contexts":{"nodes":[)" + contexts + "]}}}";
    };
    using State = RepoBadge::Checks::State;
    const QByteArray none = R"({"oid":"a","statusCheckRollup":null})";
    EXPECT_EQ(checks(none).state, State::None);
    EXPECT_EQ(checks("").state, State::None);
    EXPECT_EQ(checks(none + ',' + commit("b", "SUCCESS") + ',' + commit("c", "FAILURE")).state, State::Passed);
    EXPECT_EQ(checks(none + ',' + commit("b", "SUCCESS")).commit, QStringLiteral("b"));
    EXPECT_EQ(checks(commit("b", "PENDING")).state, State::Running);
    EXPECT_EQ(checks(commit("b", "ERROR")).state, State::Failed);

    const RepoBadge::Checks run = checks(commit("b", "FAILURE",
        R"({"name":"lint","conclusion":"SKIPPED","detailsUrl":"u1"},{"name":"slow","conclusion":null,"detailsUrl":"u2"},)"
        R"({"name":"stopped","conclusion":"CANCELLED","detailsUrl":"u5"},)"
        R"({"name":"test","conclusion":"TIMED_OUT","detailsUrl":"u3"},{"name":"more","conclusion":"FAILURE","detailsUrl":"u4"})"));
    EXPECT_EQ(run.failed, QStringLiteral("test"));
    EXPECT_EQ(run.url, QStringLiteral("u3"));
    const RepoBadge::Checks deploy = checks(commit("b", "FAILURE",
        R"({"context":"docs","state":"SUCCESS","targetUrl":"u1"},{"context":"deploy","state":"ERROR","targetUrl":"u2"})"));
    EXPECT_EQ(deploy.failed, QStringLiteral("deploy"));
    EXPECT_EQ(deploy.url, QStringLiteral("u2"));
}

// INV-6
TEST(RepoOpenWork, TheChecksChipLinksIntoTheRepositoryOnly) {
    using State = RepoBadge::Checks::State;
    const auto chip = [](State state, const char *url) {
        return RepoBadge::checksHtml({state, "abc", "", QLatin1String(url)}, kSlug, "#123456");
    };
    EXPECT_TRUE(chip(State::None, "").isEmpty());
    EXPECT_EQ(shown(chip(State::Passed, "")), QStringLiteral("Checks passed"));
    EXPECT_EQ(shown(chip(State::Running, "")), QStringLiteral("Checks running"));
    EXPECT_EQ(shown(chip(State::Failed, "")), QStringLiteral("✗ Checks failed"));
    const QString commit = QStringLiteral("href=\"https://github.com/some-one/thing.x/commit/abc\"");
    EXPECT_TRUE(chip(State::Passed, "").contains(commit));
    EXPECT_TRUE(chip(State::Failed, "https://github.com/Some-One/thing.x/actions/runs/1")
                    .contains(QStringLiteral("href=\"https://github.com/Some-One/thing.x/actions/runs/1\"")));
    for (const char *elsewhere : {"https://example.com/x", "file:///etc/passwd",
                                  "https://github.com/some-one/thing.xy/actions",
                                  "https://github.com/some-one/thing.x/../../other/thing",
                                  "https://github.com/some-one/thing.x/%2e%2e/%2e%2e/other/thing"})
        EXPECT_TRUE(chip(State::Failed, elsewhere).contains(commit)) << elsewhere;
}

// INV-2, INV-4, INV-7 — a real window, with a stand-in gh that answers for one
// repository and fails for the other.
TEST(RepoOpenWork, TheChipFollowsTheFocusedTab) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard guard;
    for (const auto &[name, folder] : {std::pair{"HOME", "home"}, {"XDG_CONFIG_HOME", "config"},
                                       {"XDG_DATA_HOME", "data"}, {"XDG_STATE_HOME", "state"},
                                       {"XDG_CACHE_HOME", "cache"}, {"XDG_RUNTIME_DIR", "run"}}) {
        const QString path = tmp.filePath(QLatin1String(folder));
        ASSERT_TRUE(QDir().mkpath(path) && QFile::setPermissions(
            path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        guard.setEnv(name, path.toUtf8());
    }
    for (const char *name : {"ANTS_MCP_SOCKET", "ANTS_CLAUDE_HOOK_SOCKET", "CLAUDE_CONFIG_DIR"})
        guard.unsetEnv(name);
    guard.setEnv("DBUS_SESSION_BUS_ADDRESS",
                 "unix:path=" + tmp.filePath(QStringLiteral("no-bus")).toUtf8());
    ASSERT_TRUE(writeFile(tmp.filePath(QStringLiteral("bin/gh")),
        R"sh(#!/bin/sh
case "$*" in
*n=busy*b=refs/heads/main*) echo '{"data":{"repository":{"visibility":"PUBLIC",
    "pullRequests":{"totalCount":1},"issues":{"totalCount":7},
    "ref":{"target":{"history":{"nodes":[{"oid":"0123456789","statusCheckRollup":{"state":"FAILURE",
        "contexts":{"nodes":[{"name":"a <b> c","conclusion":"FAILURE"}]}}}]}}}}}}'; exit 1 ;;
*n=busy*) echo '{"data":{"repository":{"visibility":"PUBLIC"}}}' ;;
*) exit 1 ;;
esac
)sh", true));
    guard.setEnv("PATH", tmp.filePath(QStringLiteral("bin")).toUtf8() + ':' + qgetenv("PATH"));
    ASSERT_TRUE(writeFile(tmp.filePath(QStringLiteral("config/ants-terminal/config.json")),
        R"({"shell_command": "/bin/sh", "session_persistence": false, "ui.welcome_shown": true,
            "claude.auto_model_nudge_shown": true, "update.check_on_startup": false})"));
    ASSERT_TRUE(writeFile(tmp.filePath(QStringLiteral("busy/.git/HEAD")), "ref: refs/heads/main\n"));
    for (const char *repo : {"busy", "private"})
        ASSERT_TRUE(writeFile(tmp.filePath(QLatin1String(repo) + QStringLiteral("/.git/config")),
            QByteArray("[remote \"origin\"]\n\turl = https://github.com/some-one/") + repo + ".git\n"));

    MainWindow w;
    w.show();
    auto *open = w.findChild<QLabel *>(QStringLiteral("repoOpenWorkLabel"));
    auto *badge = w.findChild<QLabel *>(QStringLiteral("repoVisibilityLabel"));
    auto *checks = w.findChild<QLabel *>(QStringLiteral("repoChecksLabel"));
    auto *tabs = w.findChild<QTabWidget *>();
    ASSERT_TRUE(open && badge && checks && tabs);
    EXPECT_TRUE(checks->isHidden());
    EXPECT_TRUE(open->isHidden());

    w.newTabForRemote(tmp.filePath(QStringLiteral("busy")), QString());
    const int busy = tabs->currentIndex();
    ASSERT_TRUE(waitUntil([&] { return !open->isHidden(); }));
    EXPECT_EQ(shown(open->text()), QStringLiteral("1 PR · 7 issues"));
    EXPECT_FALSE(badge->isHidden());
    EXPECT_TRUE(open->openExternalLinks());
    EXPECT_FALSE(checks->isHidden());
    EXPECT_EQ(shown(checks->text()), QStringLiteral("✗ Checks failed"));
    EXPECT_TRUE(checks->openExternalLinks());
    const QRegularExpression colour(QStringLiteral("color:(#[0-9a-f]{6})"));
    EXPECT_NE(colour.match(checks->text()).captured(1), colour.match(open->text()).captured(1));
    EXPECT_TRUE(checks->toolTip().contains(QStringLiteral("commit 0123456."))) << qPrintable(checks->toolTip());
    EXPECT_TRUE(checks->toolTip().contains(QStringLiteral("Failed: a &lt;b&gt; c.")));

    w.newTabForRemote(tmp.filePath(QStringLiteral("private")), QString());
    ASSERT_NE(tabs->currentIndex(), busy);
    EXPECT_TRUE(waitUntil([&] { return open->isHidden() && badge->isHidden() && checks->isHidden(); }));
    tabs->setCurrentIndex(busy);
    EXPECT_TRUE(waitUntil([&] { return !open->isHidden() && !checks->isHidden(); }));

    // Another branch has checks of its own; the rest is the repository's.
    ASSERT_TRUE(writeFile(tmp.filePath(QStringLiteral("busy/.git/HEAD")), "ref: refs/heads/other\n"));
    EXPECT_TRUE(waitUntil([&] { return !badge->isHidden() && checks->isHidden(); }));
}
