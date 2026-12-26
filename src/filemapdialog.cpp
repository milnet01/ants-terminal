// ANTS-7900 — see filemapdialog.h.

#include "filemapdialog.h"

#include "dialogchrome.h"
#include "futurecallback.h"

#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QTreeView>
#include <QVBoxLayout>

#include <utility>

namespace {

QString sizeText(qint64 bytes) {
    return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
}

// "1 file", "2,345 lines".
QString counted(qint64 n, const QString &noun) {
    return QLocale().toString(n) + QLatin1Char(' ') + noun
         + (n == 1 ? QString() : QStringLiteral("s"));
}

FileMap::SortBy sortKey(int column) {
    switch (column) {
        case FileMapModel::Lines: return FileMap::SortBy::Lines;
        case FileMapModel::Size:  return FileMap::SortBy::Bytes;
        case FileMapModel::Files: return FileMap::SortBy::Files;
        case FileMapModel::Purpose: return FileMap::SortBy::Purpose;
        default:                  return FileMap::SortBy::Name;
    }
}

}  // namespace

FileMapModel::FileMapModel(QObject *parent)
    : QAbstractItemModel(parent), m_root(FileMap::tree({})) {}

void FileMapModel::setTree(std::unique_ptr<FileMap::Node> root) {
    beginResetModel();
    m_root = std::move(root);
    FileMap::sort(*m_root, sortKey(m_sortColumn), m_sortOrder == Qt::DescendingOrder);
    endResetModel();
}

FileMap::Node *FileMapModel::nodeAt(const QModelIndex &index) const {
    return index.isValid() ? static_cast<FileMap::Node *>(index.internalPointer()) : m_root.get();
}

QModelIndex FileMapModel::index(int row, int column, const QModelIndex &parent) const {
    if (!hasIndex(row, column, parent)) return {};
    return createIndex(row, column, nodeAt(parent)->children[static_cast<size_t>(row)].get());
}

QModelIndex FileMapModel::parent(const QModelIndex &child) const {
    if (!child.isValid()) return {};
    FileMap::Node *folder = nodeAt(child)->parent;
    if (!folder || folder == m_root.get()) return {};
    return createIndex(folder->row, 0, folder);
}

int FileMapModel::rowCount(const QModelIndex &parent) const {
    return parent.column() > 0 ? 0 : static_cast<int>(nodeAt(parent)->children.size());
}

int FileMapModel::columnCount(const QModelIndex &) const { return ColumnCount; }

QVariant FileMapModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid()) return {};
    const FileMap::Node &node = *nodeAt(index);
    // The line is often wider than its column.
    if (role == Qt::ToolTipRole && index.column() == Purpose && !node.purpose.isEmpty())
        return QStringLiteral("<qt>%1</qt>").arg(node.purpose.toHtmlEscaped());
    if (role == Qt::TextAlignmentRole && index.column() != Name && index.column() != Purpose)
        return int(Qt::AlignRight | Qt::AlignVCenter);
    if (role != Qt::DisplayRole) return {};
    switch (index.column()) {
        case Name:  return node.folder ? node.name + QLatin1Char('/') : node.name;
        case Lines: return node.lines < 0 ? QStringLiteral("—") : QLocale().toString(node.lines);
        case Size:  return node.bytes < 0 ? QStringLiteral("—") : sizeText(node.bytes);
        case Files: return node.folder ? QLocale().toString(node.files) : QString();
        case Purpose: return node.purpose;
        default:    return {};
    }
}

QVariant FileMapModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
    switch (section) {
        case Name:  return tr("Name");
        case Lines: return tr("Lines");
        case Size:  return tr("Size");
        case Files: return tr("Files");
        case Purpose: return tr("What it is for");
        default:    return {};
    }
}

void FileMapModel::sort(int column, Qt::SortOrder order) {
    if (column < 0 || column >= ColumnCount) return;
    m_sortColumn = column;
    m_sortOrder = order;
    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    FileMap::sort(*m_root, sortKey(column), order == Qt::DescendingOrder);
    // Open folders and the selection are kept: each index follows its node.
    const QModelIndexList from = persistentIndexList();
    QModelIndexList to;
    to.reserve(from.size());
    for (const QModelIndex &old : from)
        to << createIndex(nodeAt(old)->row, old.column(), old.internalPointer());
    changePersistentIndexList(from, to);
    emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
}

FileMapDialog::FileMapDialog(const QString &root, const QString &themeName, QWidget *parent)
    : QDialog(parent), m_root(root) {
    setObjectName(QStringLiteral("fileMapDialog"));
    setWindowTitle(tr("Project File Map — %1").arg(QFileInfo(root).fileName()));
    setMinimumSize(500, 350);
    resize(1100, 650);
    auto chrome = DialogChrome::install(this, themeName, /*resizable=*/true,
                                        QStringLiteral("FileMapDialog"));

    m_model = new FileMapModel(this);
    m_view = new QTreeView(this);
    m_view->setObjectName(QStringLiteral("fileMapTree"));
    m_view->setAccessibleName(tr("Project files"));
    m_view->setModel(m_model);
    m_view->setUniformRowHeights(true);   // a long list scrolls without measuring every row
    m_view->setAlternatingRowColors(false);
    m_view->setSortingEnabled(true);
    m_view->sortByColumn(FileMapModel::Lines, Qt::DescendingOrder);
    m_view->header()->resizeSection(FileMapModel::Name, 340);
    for (const int column : {FileMapModel::Lines, FileMapModel::Size, FileMapModel::Files})
        m_view->header()->setSectionResizeMode(column, QHeaderView::ResizeToContents);

    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("fileMapSummary"));
    m_summary->setWordWrap(true);
    m_refresh = new QPushButton(tr("Refresh"), this);
    auto *close = new QPushButton(tr("Close"), this);
    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_summary, 1);
    buttons->addWidget(m_refresh);
    buttons->addWidget(close);
    auto *layout = new QVBoxLayout(chrome.contentArea);
    layout->addWidget(m_view);
    layout->addLayout(buttons);
    connect(m_refresh, &QPushButton::clicked, this, &FileMapDialog::load);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    load();
}

FileMapDialog::~FileMapDialog() { *m_stop = true; }

void FileMapDialog::load() {
    m_refresh->setEnabled(false);
    m_summary->setText(tr("Reading the project's files…"));
    struct Read {
        FileMap::Listing listing;
        std::unique_ptr<FileMap::Node> tree;
    };
    const auto done = runOnGlobalPool([root = m_root, stop = m_stop]() {
        auto read = std::make_shared<Read>();
        read->listing = FileMap::read(root, *stop);
        read->tree = FileMap::tree(read->listing.files);
        return read;
    });
    onFutureFinished(done, this, [this](const QFuture<std::shared_ptr<Read>> &future) {
        const std::shared_ptr<Read> read = future.result();
        m_refresh->setEnabled(true);
        if (!read->listing.error.isEmpty()) {
            m_summary->setText(tr("Could not list the files: %1").arg(read->listing.error));
            return;
        }
        m_model->setTree(std::move(read->tree));
        const FileMap::Node &all = m_model->root();
        QString text = counted(all.files, QStringLiteral("file")) + QStringLiteral(", ")
                     + counted(all.lines, QStringLiteral("line")) + QStringLiteral(", ")
                     + sizeText(all.bytes);
        if (!read->listing.notice.isEmpty()) text += QStringLiteral(". ") + read->listing.notice;
        m_summary->setText(text);
    });
}
