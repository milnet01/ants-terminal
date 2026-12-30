// ANTS-2171 — see whatsnew.h.

#include "whatsnew.h"

#include "config.h"
#include "dialogchrome.h"
#include "selfupdate.h"

#include <QDialog>
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QObject>
#include <QPushButton>
#include <QStringList>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <QVersionNumber>

#include <algorithm>

namespace WhatsNew {
namespace {

const QString kAllReleases = QStringLiteral("https://github.com/milnet01/ants-terminal/releases");

bool isNewer(const QString &a, const QString &b) { return SelfUpdate::compareSemver(a, b) > 0; }

}  // namespace

QList<Release> parse(const QString &text) {
    QList<Release> found;
    bool inRelease = false;
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        if (line.startsWith(QLatin1String("## "))) {
            const QString version = line.mid(3).trimmed();
            inRelease = !QVersionNumber::fromString(version).isNull();
            if (inRelease) found.append({version, {}});
        } else if (inRelease) {
            found.last().highlights += line + QLatin1Char('\n');
        }
    }
    for (Release &r : found) r.highlights = r.highlights.trimmed();
    found.erase(std::remove_if(found.begin(), found.end(),
                               [](const Release &r) { return r.highlights.isEmpty(); }),
                found.end());
    return found;
}

QList<Release> releases(const QString &after, const QString &upTo) {
    QFile f(QStringLiteral(":/whats-new.md"));
    if (!f.open(QIODevice::ReadOnly)) return {};
    QList<Release> wanted;
    for (const Release &r : parse(QString::fromUtf8(f.readAll())))
        if ((after.isEmpty() || isNewer(r.version, after)) && !isNewer(r.version, upTo)) wanted << r;
    std::stable_sort(wanted.begin(), wanted.end(),
                     [](const Release &a, const Release &b) { return isNewer(a.version, b.version); });
    return wanted;
}

void maybeAutoShow(Config &config, const QString &running,
                   const std::function<void(const QList<Release> &)> &show) {
    const QString seen = config.lastSeenVersion();
    // An older build started for a while does not make the newer one new again.
    if (!seen.isEmpty() && !isNewer(running, seen)) return;
    if (!config.welcomeShown()) {
        config.setLastSeenVersion(running);
        return;
    }
    QList<Release> fresh = releases(seen, running);
    // A build made between the version bump and the release has no notes yet;
    // left unrecorded, the release still shows them.
    if (fresh.isEmpty()) return;
    // An update from before versions were recorded: the last one only, since
    // which came before it is not known.
    if (seen.isEmpty()) fresh = fresh.first(1);
    config.setLastSeenVersion(running);
    show(fresh);
}

QDialog *createDialog(QWidget *parent, const QList<Release> &releases) {
    auto *dlg = new QDialog(parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setObjectName(QStringLiteral("whatsNewDialog"));
    dlg->setWindowTitle(QObject::tr("What's New"));
    auto chrome = DialogChrome::install(dlg, QString(), /*resizable=*/true, QStringLiteral("WhatsNewDialog"));
    auto *layout = new QVBoxLayout(chrome.contentArea);

    QStringList parts;
    for (const Release &r : releases)
        parts << QStringLiteral("## Ants Terminal %1\n\n%2").arg(r.version, r.highlights);
    if (parts.isEmpty()) parts << QObject::tr("There are no notes for this version.");
    auto *view = new QTextBrowser(dlg);
    view->setObjectName(QStringLiteral("whatsNewText"));
    view->setMarkdown(parts.join(QStringLiteral("\n\n")));
    layout->addWidget(view, 1);

    auto *buttons = new QHBoxLayout;
    auto *all = new QLabel(QStringLiteral("<a href=\"%1\">%2</a>")
                               .arg(kAllReleases, QObject::tr("Every change in every release")), dlg);
    all->setObjectName(QStringLiteral("whatsNewAll"));
    all->setOpenExternalLinks(true);
    buttons->addWidget(all);
    buttons->addStretch();
    auto *close = new QPushButton(QObject::tr("Close"), dlg);
    close->setDefault(true);
    QObject::connect(close, &QPushButton::clicked, dlg, &QDialog::close);
    buttons->addWidget(close);
    layout->addLayout(buttons);

    dlg->setMinimumSize(480, 360);
    dlg->resize(640, 560);
    return dlg;
}

}  // namespace WhatsNew
