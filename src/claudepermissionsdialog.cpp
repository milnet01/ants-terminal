#include "claudepermissionsdialog.h"

#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QTreeView>
#include <QVBoxLayout>

#include <algorithm>

#include "claudecachereport.h"
#include "claudepermissions.h"
#include "dialogchrome.h"
#include "futurecallback.h"

namespace {

enum Column { When, Outcome, Tool, Target, Why, Who, ColumnCount };

// On each row's first cell, for the filter.
constexpr int kAskedRole = Qt::UserRole + 1;
constexpr int kRefusedRole = Qt::UserRole + 2;

QString outcomeText(ClaudePermission::Outcome outcome) {
    switch (outcome) {
        case ClaudePermission::Outcome::Allowed:    return QObject::tr("Allowed");
        case ClaudePermission::Outcome::YouAllowed: return QObject::tr("You allowed it");
        case ClaudePermission::Outcome::YouRefused: return QObject::tr("You refused it");
        case ClaudePermission::Outcome::Refused:    return QObject::tr("Refused");
    }
    return {};
}

// Rows of the chosen kind that hold the search text in any column.
class PermissionFilter : public QSortFilterProxyModel {
public:
    using QSortFilterProxyModel::QSortFilterProxyModel;

    void show(int role, const QString &text) {
        m_role = role;
        m_text = text;
        invalidate();
    }

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override {
        const QAbstractItemModel &all = *sourceModel();
        if (m_role != 0 && !all.index(row, 0, parent).data(m_role).toBool()) return false;
        if (m_text.isEmpty()) return true;
        for (int column = 0; column < ColumnCount; ++column)
            if (all.index(row, column, parent).data().toString().contains(m_text, Qt::CaseInsensitive))
                return true;
        return false;
    }

private:
    int m_role = 0;   // the role a row must have set, 0 for every row
    QString m_text;
};

}  // namespace

ClaudePermissionsDialog::ClaudePermissionsDialog(const QString &transcript, const QString &themeName,
                                                 QWidget *parent)
    : QDialog(parent), m_transcript(transcript) {
    setObjectName(QStringLiteral("claudePermissionsDialog"));
    setWindowTitle(tr("Claude Permission History"));
    setMinimumSize(600, 350);
    resize(1200, 650);
    auto chrome = DialogChrome::install(this, themeName, /*resizable=*/true,
                                        QStringLiteral("ClaudePermissionsDialog"));

    m_which = new QComboBox(this);
    m_which->setObjectName(QStringLiteral("permissionsWhich"));
    m_which->setAccessibleName(tr("Which checks to show"));
    m_which->addItem(tr("Every check"), 0);
    m_which->addItem(tr("Refused"), kRefusedRole);
    m_which->addItem(tr("You were asked"), kAskedRole);
    m_search = new QLineEdit(this);
    m_search->setObjectName(QStringLiteral("permissionsSearch"));
    m_search->setPlaceholderText(tr("Search"));
    m_search->setAccessibleName(tr("Search the checks"));
    m_search->setClearButtonEnabled(true);

    m_model = new QStandardItemModel(0, ColumnCount, this);
    m_model->setHorizontalHeaderLabels({tr("When"), tr("Outcome"), tr("Tool"), tr("What for"),
                                        tr("What decided"), tr("Who asked")});
    m_shown = new PermissionFilter(this);
    m_shown->setSourceModel(m_model);

    auto *view = new QTreeView(this);
    view->setObjectName(QStringLiteral("permissionsList"));
    view->setAccessibleName(tr("Permission checks, newest first"));
    view->setModel(m_shown);
    view->setRootIsDecorated(false);
    view->setUniformRowHeights(true);   // a long list scrolls without measuring every row
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setTextElideMode(Qt::ElideMiddle);   // a path's file name stays in view
    view->header()->setStretchLastSection(false);
    view->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    view->header()->setSectionResizeMode(Target, QHeaderView::Stretch);

    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("permissionsSummary"));
    m_summary->setWordWrap(true);
    m_refresh = new QPushButton(tr("Refresh"), this);
    auto *close = new QPushButton(tr("Close"), this);
    // Enter in the search box presses neither.
    m_refresh->setAutoDefault(false);
    close->setAutoDefault(false);

    auto *filters = new QHBoxLayout;
    filters->addWidget(m_which);
    filters->addWidget(m_search, 1);
    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_summary, 1);
    buttons->addWidget(m_refresh);
    buttons->addWidget(close);
    auto *layout = new QVBoxLayout(chrome.contentArea);
    layout->addLayout(filters);
    layout->addWidget(view);
    layout->addLayout(buttons);

    connect(m_which, &QComboBox::currentIndexChanged, this, &ClaudePermissionsDialog::applyFilter);
    connect(m_search, &QLineEdit::textChanged, this, &ClaudePermissionsDialog::applyFilter);
    connect(m_refresh, &QPushButton::clicked, this, &ClaudePermissionsDialog::load);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    load();
}

ClaudePermissionsDialog::~ClaudePermissionsDialog() { *m_stop = true; }

void ClaudePermissionsDialog::applyFilter() {
    static_cast<PermissionFilter *>(m_shown)->show(m_which->currentData().toInt(),
                                                   m_search->text().trimmed());
}

void ClaudePermissionsDialog::load() {
    m_refresh->setEnabled(false);
    m_summary->setText(tr("Reading the chat…"));
    const auto done = runOnGlobalPool([path = m_transcript, stop = m_stop] {
        return claudepermissions::read(path, *stop);
    });
    onFutureFinished(done, this, [this](const QFuture<QList<ClaudePermission>> &future) {
        const QList<ClaudePermission> checks = future.result();
        m_refresh->setEnabled(true);
        m_model->removeRows(0, m_model->rowCount());
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        for (const ClaudePermission &p : checks) {
            QStringList cells;
            cells.resize(ColumnCount);
            cells[When] = p.atMs > 0 ? claudecachereport::clockText(p.atMs, now) : QString();
            cells[Outcome] = outcomeText(p.outcome);
            cells[Tool] = p.tool;
            cells[Target] = p.target;
            cells[Why] = p.why;
            cells[Who] = p.agent.isEmpty() ? tr("Main chat") : p.agent;
            QList<QStandardItem *> row;
            for (const QString &cell : std::as_const(cells)) row << new QStandardItem(cell);
            // The text is often wider than its column.
            row[Target]->setToolTip(QStringLiteral("<qt>%1</qt>").arg(p.target.toHtmlEscaped()));
            row[When]->setData(p.asked(), kAskedRole);
            row[When]->setData(p.refused(), kRefusedRole);
            m_model->appendRow(row);
        }
        if (checks.isEmpty()) {
            m_summary->setText(tr("This chat records no permission checks. Claude Code writes one "
                                  "down when its tool finishes; older versions wrote none."));
            return;
        }
        const auto count = [&](auto matches) {
            return QLocale().toString(std::count_if(checks.begin(), checks.end(), matches));
        };
        m_summary->setText(tr("Checks: %1. Refused: %2. You were asked: %3.")
                               .arg(QLocale().toString(checks.size()),
                                    count([](const ClaudePermission &p) { return p.refused(); }),
                                    count([](const ClaudePermission &p) { return p.asked(); })));
    });
}
