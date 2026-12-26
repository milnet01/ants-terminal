// ANTS-7900 — the project file map window: a folder tree of a project's files
// with line counts, sizes, folder totals and a line on what each file is for.

#pragma once

#include "filemap.h"

#include <QAbstractItemModel>
#include <QDialog>

#include <atomic>
#include <memory>

class QLabel;
class QPushButton;
class QTreeView;

// FileMap's tree as a model.
class FileMapModel : public QAbstractItemModel {
    Q_OBJECT
public:
    enum Column { Name, Lines, Size, Files, Purpose, ColumnCount };

    explicit FileMapModel(QObject *parent = nullptr);

    void setTree(std::unique_ptr<FileMap::Node> root);
    const FileMap::Node &root() const { return *m_root; }

    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    void sort(int column, Qt::SortOrder order) override;

private:
    FileMap::Node *nodeAt(const QModelIndex &index) const;

    std::unique_ptr<FileMap::Node> m_root;
    int m_sortColumn = Lines;
    Qt::SortOrder m_sortOrder = Qt::DescendingOrder;
};

class FileMapDialog : public QDialog {
    Q_OBJECT
public:
    // `root` is the project's git working tree.
    FileMapDialog(const QString &root, const QString &themeName, QWidget *parent = nullptr);
    ~FileMapDialog() override;

private:
    void load();   // reads the files on a worker, then fills the tree

    QString m_root;
    FileMapModel *m_model = nullptr;
    QTreeView *m_view = nullptr;
    QLabel *m_summary = nullptr;
    QPushButton *m_refresh = nullptr;
    // Shared with the worker, which can outlive the window.
    std::shared_ptr<std::atomic_bool> m_stop = std::make_shared<std::atomic_bool>(false);
};
