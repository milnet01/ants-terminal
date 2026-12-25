// What the status bar shows about a GitHub repository: public or private, and
// how many pull requests and issues are open (ANTS-6295). Pure helpers;
// MainWindow::refreshRepoVisibility runs the query and paints the chips.
#pragma once

#include <QByteArray>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace RepoBadge {

struct Stats {
    QString visibility;   // "PUBLIC", "PRIVATE", or empty when the query failed
    int openPrs = 0;
    int openIssues = 0;
};

// The `gh` arguments that ask for all three at once, so the counts cost no
// request of their own. `slug` is "owner/repo" from the clone's own config:
// it travels as query variables, after "o=" and "n=", so gh can read no part
// of it as a flag or as query text.
inline QStringList queryArgs(const QString &slug) {
    return {QStringLiteral("api"), QStringLiteral("graphql"),
            QStringLiteral("-f"), QStringLiteral(
                "query=query($o:String!,$n:String!){repository(owner:$o,name:$n){visibility "
                "pullRequests(states:OPEN){totalCount} issues(states:OPEN){totalCount}}}"),
            QStringLiteral("-f"), QStringLiteral("o=") + slug.section(QLatin1Char('/'), 0, 0),
            QStringLiteral("-f"), QStringLiteral("n=") + slug.section(QLatin1Char('/'), 1)};
}

// `json` as that query prints it. Anything else gives an empty visibility.
inline Stats parse(const QByteArray &json) {
    const QJsonObject repo = QJsonDocument::fromJson(json).object()
        .value(QLatin1String("data")).toObject().value(QLatin1String("repository")).toObject();
    const auto count = [&repo](const char *key) {
        return repo.value(QLatin1String(key)).toObject().value(QLatin1String("totalCount")).toInt();
    };
    return {repo.value(QLatin1String("visibility")).toString(), count("pullRequests"),
            count("issues")};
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
