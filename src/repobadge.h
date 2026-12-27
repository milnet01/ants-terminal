// What the status bar shows about a GitHub repository: public or private, how
// many pull requests and issues are open (ANTS-6295), and how the branch's
// latest checks went (ANTS-7221). Pure helpers;
// MainWindow::refreshRepoVisibility runs the query and paints the chips.
#pragma once

#include <QByteArray>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

namespace RepoBadge {

// The checks on the newest commit that has any: CI runs, deploys and whatever
// else reports to GitHub.
struct Checks {
    enum class State { None, Running, Passed, Failed };
    State state = State::None;
    QString commit = {};   // its whole id
    QString failed = {};   // the name of one that failed
    QString url = {};      // that one's page, as GitHub gave it
};

struct Stats {
    QString visibility;   // "PUBLIC", "PRIVATE", or empty when the query failed
    int openPrs = 0;
    int openIssues = 0;
    Checks checks = {};
};

// The `gh` arguments that ask for all of it at once, so nothing costs a
// request of its own. `slug` is "owner/repo" from the clone's own config: it
// and the branch travel as query variables, after "o=", "n=" and "b=", so gh
// can read no part of them as a flag or as query text. A commit whose push ran
// no checks is passed over, so a few are asked for.
inline QStringList queryArgs(const QString &slug, const QString &branch) {
    return {QStringLiteral("api"), QStringLiteral("graphql"),
            QStringLiteral("-f"), QStringLiteral(
                "query=query($o:String!,$n:String!,$b:String!){repository(owner:$o,name:$n){visibility "
                "pullRequests(states:OPEN){totalCount} issues(states:OPEN){totalCount} "
                "ref(qualifiedName:$b){target{... on Commit{history(first:5){nodes{oid "
                "statusCheckRollup{state contexts(first:100){nodes{"
                "... on CheckRun{name conclusion detailsUrl} "
                "... on StatusContext{context state targetUrl}}}}}}}}}}}"),
            QStringLiteral("-f"), QStringLiteral("o=") + slug.section(QLatin1Char('/'), 0, 0),
            QStringLiteral("-f"), QStringLiteral("n=") + slug.section(QLatin1Char('/'), 1),
            QStringLiteral("-f"), QStringLiteral("b=refs/heads/") + branch};
}

// `commits`: the query's `nodes`, newest first.
inline Checks parseChecks(const QJsonArray &commits) {
    for (const QJsonValue &commit : commits) {
        const QJsonValue rollup = commit[QLatin1String("statusCheckRollup")];
        const QString state = rollup[QLatin1String("state")].toString();
        if (state.isEmpty()) continue;
        Checks checks;
        checks.commit = commit[QLatin1String("oid")].toString();
        checks.state = state == QLatin1String("SUCCESS") ? Checks::State::Passed
                       : state == QLatin1String("FAILURE") || state == QLatin1String("ERROR")
                           ? Checks::State::Failed
                           : Checks::State::Running;
        if (checks.state != Checks::State::Failed) return checks;
        // One cancelled because another failed is not the one to name.
        static const QStringList kFailed{QStringLiteral("FAILURE"), QStringLiteral("ERROR"),
                                         QStringLiteral("TIMED_OUT"), QStringLiteral("STARTUP_FAILURE")};
        const QJsonArray all = rollup[QLatin1String("contexts")][QLatin1String("nodes")].toArray();
        for (const QJsonValue &one : all) {
            const bool run = one.toObject().contains(QLatin1String("name"));
            if (!kFailed.contains(one[run ? QLatin1String("conclusion") : QLatin1String("state")].toString()))
                continue;
            checks.failed = one[run ? QLatin1String("name") : QLatin1String("context")].toString();
            checks.url = one[run ? QLatin1String("detailsUrl") : QLatin1String("targetUrl")].toString();
            break;
        }
        return checks;
    }
    return {};
}

// `json` as that query prints it. Anything else gives an empty visibility.
inline Stats parse(const QByteArray &json) {
    const QJsonObject repo = QJsonDocument::fromJson(json).object()
        .value(QLatin1String("data")).toObject().value(QLatin1String("repository")).toObject();
    const auto count = [&repo](const char *key) {
        return repo.value(QLatin1String(key)).toObject().value(QLatin1String("totalCount")).toInt();
    };
    return {repo.value(QLatin1String("visibility")).toString(), count("pullRequests"),
            count("issues"),
            parseChecks(repo.value(QLatin1String("ref"))[QLatin1String("target")]
                            [QLatin1String("history")][QLatin1String("nodes")].toArray())};
}

// The checks chip's text, a link to the check that failed, else to the commit.
// Empty when no recent commit has checks. A check can name any web page as its
// own; one outside this repository on GitHub is not followed.
inline QString checksHtml(const Checks &checks, const QString &slug, const QString &colour) {
    QString text;
    switch (checks.state) {
        case Checks::State::None: return {};
        case Checks::State::Running:
            text = QCoreApplication::translate("RepoBadge", "Checks running"); break;
        case Checks::State::Passed:
            text = QCoreApplication::translate("RepoBadge", "Checks passed"); break;
        case Checks::State::Failed:
            text = QCoreApplication::translate("RepoBadge", "✗ Checks failed"); break;
    }
    const QString repo = QStringLiteral("https://github.com/%1/").arg(slug);
    // No dot or percent sign, so no "/../" leads out of the repository.
    const QRegularExpression inside(QStringLiteral("\\A%1[\\w/?=&#-]*\\z").arg(QRegularExpression::escape(repo)),
                                    QRegularExpression::CaseInsensitiveOption);
    const QString page = inside.match(checks.url).hasMatch()
        ? checks.url : repo + QStringLiteral("commit/") + checks.commit;
    return QStringLiteral("<a href=\"%1\" style=\"color:%2; text-decoration:none\">%3</a>")
        .arg(page.toHtmlEscaped(), colour, text);
}

// The open-work chip's text: "2 PRs · 5 issues", each part a link to its list
// on GitHub and a count of zero left out. Empty when nothing is open.
// `colour` is the links' colour, which a style sheet cannot set.
inline QString openWorkHtml(const Stats &stats, const QString &slug, const QString &colour) {
    const auto link = [&](const char *page, const QString &text) {
        return QStringLiteral("<a href=\"https://github.com/%1/%2\" "
                              "style=\"color:%3; text-decoration:none\">%4</a>")
            .arg(slug, QLatin1String(page), colour, text);
    };
    QStringList parts;
    if (stats.openPrs > 0)
        parts << link("pulls", stats.openPrs == 1
                          ? QCoreApplication::translate("RepoBadge", "1 PR")
                          : QCoreApplication::translate("RepoBadge", "%1 PRs").arg(stats.openPrs));
    if (stats.openIssues > 0)
        parts << link("issues", stats.openIssues == 1
                          ? QCoreApplication::translate("RepoBadge", "1 issue")
                          : QCoreApplication::translate("RepoBadge", "%1 issues").arg(stats.openIssues));
    return parts.join(QStringLiteral(" · "));
}

}  // namespace RepoBadge
