#include "diffcommentspanel.h"

#include <QAction>
#include <QContextMenuEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QTextBlock>
#include <QTextBrowser>

#include <utility>

namespace {

QString location(const diffcomments::Line &line) {
    return QStringLiteral("%1:%2").arg(line.path, QString::number(line.number));
}

}  // namespace

DiffCommentsPanel::DiffCommentsPanel(QTextBrowser *viewer, QWidget *parent,
                                     std::function<QString(const QList<diffcomments::Comment> &)> giveToClaude)
    : QWidget(parent), m_viewer(viewer), m_canComment(bool(giveToClaude)), m_editorRow(new QWidget(this)),
      m_location(new QLabel(m_editorRow)), m_editor(new QPlainTextEdit(m_editorRow)),
      m_list(new QListWidget(this)), m_refusal(new QLabel(this)), m_remove(new QPushButton(tr("Remove"), this)),
      m_give(new QPushButton(this)) {
    setObjectName(QStringLiteral("reviewCommentsPanel"));
    m_editorRow->setObjectName(QStringLiteral("reviewCommentEditorRow"));
    m_location->setObjectName(QStringLiteral("reviewCommentLocation"));
    m_location->setTextFormat(Qt::PlainText);
    m_location->setWordWrap(true);
    m_editor->setObjectName(QStringLiteral("reviewCommentEditor"));
    m_editor->setAccessibleName(tr("Review comment"));
    m_editor->setFixedHeight(m_editor->fontMetrics().lineSpacing() * 3
                             + 2 * m_editor->frameWidth()
                             + 2 * static_cast<int>(m_editor->document()->documentMargin()));
    auto *add = new QPushButton(tr("Add Comment"), m_editorRow);
    add->setObjectName(QStringLiteral("reviewAddCommentBtn"));
    auto *cancel = new QPushButton(tr("Cancel"), m_editorRow);
    cancel->setObjectName(QStringLiteral("reviewCancelCommentBtn"));
    auto *editorLayout = new QHBoxLayout(m_editorRow);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->addWidget(m_location);
    editorLayout->addWidget(m_editor, 1);
    editorLayout->addWidget(add);
    editorLayout->addWidget(cancel);

    m_list->setObjectName(QStringLiteral("reviewCommentsList"));
    m_list->setAccessibleName(tr("Review comments"));
    m_list->setMaximumHeight(m_list->fontMetrics().lineSpacing() * 5);
    m_refusal->setObjectName(QStringLiteral("reviewCommentsRefusal"));
    m_refusal->setTextFormat(Qt::PlainText);
    m_refusal->setWordWrap(true);
    m_remove->setObjectName(QStringLiteral("reviewRemoveCommentBtn"));
    m_give->setObjectName(QStringLiteral("reviewGiveCommentsBtn"));
    auto *buttons = new QHBoxLayout;
    buttons->addWidget(m_refusal, 1);
    buttons->addStretch();
    buttons->addWidget(m_remove);
    buttons->addWidget(m_give);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_editorRow);
    layout->addWidget(m_list);
    layout->addLayout(buttons);

    for (auto *button : {add, cancel, m_remove, m_give}) button->setAutoDefault(false);
    connect(add, &QPushButton::clicked, this, &DiffCommentsPanel::addComment);
    connect(cancel, &QPushButton::clicked, this, &DiffCommentsPanel::closeEditor);
    connect(m_remove, &QPushButton::clicked, this, &DiffCommentsPanel::removeSelected);
    connect(m_list, &QListWidget::itemDoubleClicked, this, &DiffCommentsPanel::editSelected);
    connect(m_list, &QListWidget::currentRowChanged, this, &DiffCommentsPanel::updateControls);
    connect(m_give, &QPushButton::clicked, this,
            [this, give = std::move(giveToClaude)] {
        const QString reason = give(m_comments);
        if (!reason.isEmpty()) {
            m_refusal->setText(reason);
            m_refusal->show();
            return;
        }
        m_comments.clear();
        m_list->clear();
        window()->close();
    });

    new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return), m_editorRow, this,
                  &DiffCommentsPanel::addComment, Qt::WidgetWithChildrenShortcut);
    new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Enter), m_editorRow, this,
                  &DiffCommentsPanel::addComment, Qt::WidgetWithChildrenShortcut);
    // Always taken here: Qt 6.2 hides a dialog on Escape without a close event,
    // which would skip the question in eventFilter.
    new QShortcut(QKeySequence(Qt::Key_Escape), window(), this, [this] {
        if (m_editorRow->isHidden()) window()->close();
        else closeEditor();
    }, Qt::WindowShortcut);
    new QShortcut(QKeySequence(Qt::Key_Delete), m_list, this,
                  &DiffCommentsPanel::removeSelected, Qt::WidgetShortcut);
    for (const auto key : {Qt::Key_Return, Qt::Key_Enter})
        new QShortcut(QKeySequence(key), m_list, this, &DiffCommentsPanel::editSelected, Qt::WidgetShortcut);

    m_viewer->setTextInteractionFlags(m_viewer->textInteractionFlags() | Qt::TextSelectableByKeyboard);
    m_viewer->installEventFilter(this);
    m_viewer->viewport()->installEventFilter(this);
    for (const auto &key : {QKeySequence(Qt::Key_Menu), QKeySequence(Qt::SHIFT | Qt::Key_F10)}) {
        new QShortcut(key, m_viewer, this, [this] {
            showMenu({}, m_viewer->viewport()->mapToGlobal(m_viewer->cursorRect().bottomLeft()), true);
        }, Qt::WidgetShortcut);
    }
    window()->installEventFilter(this);
    m_editorRow->hide();
    updateControls();
}

bool DiffCommentsPanel::eventFilter(QObject *watched, QEvent *event) {
    if (watched == window() && event->type() == QEvent::Close && hasUnsent()) {
        event->ignore();
        askToDiscard();
        return true;
    }
    if (event->type() != QEvent::ContextMenu || watched == window())
        return QWidget::eventFilter(watched, event);
    const auto *menu = static_cast<QContextMenuEvent *>(event);
    auto *viewport = m_viewer->viewport();
    const bool keyboard = menu->reason() == QContextMenuEvent::Keyboard;
    const QPoint at = viewport->mapFromGlobal(menu->globalPos());
    showMenu(at, keyboard ? viewport->mapToGlobal(m_viewer->cursorRect().bottomLeft())
                          : menu->globalPos(), keyboard);
    event->accept();
    return true;
}

void DiffCommentsPanel::showMenu(const QPoint &position, const QPoint &globalPosition, bool keyboard) {
    const QTextCursor cursor = keyboard ? m_viewer->textCursor() : m_viewer->cursorForPosition(position);
    const QPoint at = keyboard ? m_viewer->cursorRect(cursor).center() : position;
    const QPoint scroll(m_viewer->horizontalScrollBar()->value(), m_viewer->verticalScrollBar()->value());
    auto *menu = m_viewer->createStandardContextMenu(at + scroll);
    menu->setParent(m_viewer, Qt::Popup);
    menu->setObjectName(QStringLiteral("reviewDiffMenu"));
    connect(menu, &QMenu::aboutToHide, menu, &QObject::deleteLater);

    const QRect cursorRect = m_viewer->cursorRect(cursor);
    if (!keyboard && (position.y() < cursorRect.top() || position.y() > cursorRect.bottom())) {
        menu->popup(globalPosition);
        return;
    }
    QStringList lines;
    QTextBlock header;
    for (QTextBlock block = cursor.block(); block.isValid(); block = block.previous()) {
        const QString text = block.text();
        lines.prepend(text);
        if (!header.isValid() && text.startsWith("@@ ")) header = block;
        if (text.startsWith(QLatin1String("diff --git "))) break;
    }
    QAction *before = menu->actions().value(0);
    const auto line = diffcomments::lineAt(lines, lines.size() - 1);
    if (m_canComment && line) {
        auto *comment = new QAction(tr("Comment on This Line…"), menu);
        menu->insertAction(before, comment);
        connect(comment, &QAction::triggered, this, [this, line = *line] {
            // What is being written about another line stays with that line.
            if (m_editorRow->isHidden() || m_editor->toPlainText().trimmed().isEmpty()) openEditor(line);
            else m_editor->setFocus();
        });
    }
    if (header.isValid() && (line || header == cursor.block() || cursor.block().text().startsWith("\\ "))) {
        for (auto it = header.begin(); !it.atEnd(); ++it) {
            const QUrl link(it.fragment().charFormat().anchorHref());
            QString title;
            if (link.scheme() == "keep") title = tr("Keep This Block");
            else if (link.scheme() == "unkeep") title = tr("Do Not Keep This Block");
            else if (link.scheme() == "undo") title = tr("Undo This Block");
            else continue;
            auto *action = new QAction(title, menu);
            menu->insertAction(before, action);
            // A refresh can replace the block under an open menu.
            QPointer<QTextDocument> doc = m_viewer->document();
            connect(action, &QAction::triggered, this, [this, link, doc, revision = doc->revision()] {
                if (doc && doc == m_viewer->document() && revision == doc->revision())
                    m_viewer->anchorClicked(link);
            });
        }
    }
    if (menu->actions().value(0) != before) menu->insertSeparator(before);
    menu->popup(globalPosition);
}

void DiffCommentsPanel::openEditor(const diffcomments::Line &line, int row) {
    m_line = line;
    m_editingRow = row;
    m_location->setText(location(line));
    m_editor->setPlainText(row < 0 ? QString() : m_comments.at(row).text);
    m_editorRow->show();
    updateControls();
    m_editor->setFocus();
}

void DiffCommentsPanel::addComment() {
    const QString text = m_editor->toPlainText().trimmed();
    if (text.isEmpty()) return;
    const QString summary = QStringLiteral("%1 — %2")
        .arg(location(m_line), text.left(text.indexOf(QLatin1Char('\n'))));
    if (m_editingRow < 0) {
        m_comments.append({m_line, text});
        m_list->addItem(summary);
        m_list->setCurrentRow(m_list->count() - 1);
    } else {
        m_comments[m_editingRow].text = text;
        m_list->item(m_editingRow)->setText(summary);
    }
    closeEditor();
}

void DiffCommentsPanel::closeEditor() {
    m_editorRow->hide();
    m_editor->clear();
    updateControls();
    if (m_comments.isEmpty()) m_viewer->setFocus();
    else m_list->setFocus();
}

void DiffCommentsPanel::editSelected() {
    const int row = m_list->currentRow();
    if (row >= 0) openEditor(m_comments.at(row).line, row);
}

void DiffCommentsPanel::removeSelected() {
    const int row = m_list->currentRow();
    if (row < 0) return;
    m_comments.removeAt(row);
    delete m_list->takeItem(row);
    updateControls();
    if (m_comments.isEmpty()) m_viewer->setFocus();
}

bool DiffCommentsPanel::hasUnsent() const {
    return !m_comments.isEmpty() || !m_editor->toPlainText().trimmed().isEmpty();
}

void DiffCommentsPanel::askToDiscard() {
    auto *box = new QMessageBox(QMessageBox::Question, tr("Discard Comments?"),
                                tr("Your comments have not been given to Claude. Closing this window discards them."),
                                QMessageBox::Discard | QMessageBox::Cancel, window());
    box->setObjectName(QStringLiteral("reviewDiscardCommentsBox"));
    box->setDefaultButton(QMessageBox::Cancel);
    box->setAttribute(Qt::WA_DeleteOnClose);
    connect(box, &QDialog::finished, this, [this](int answer) {
        if (answer != QMessageBox::Discard) return;
        m_comments.clear();
        m_editor->clear();
        window()->close();
    });
    box->open();
}

void DiffCommentsPanel::updateControls() {
    m_refusal->hide();
    const bool editing = !m_editorRow->isHidden();
    const bool hasComments = !m_comments.isEmpty();
    setVisible(editing || hasComments);
    m_list->setVisible(hasComments);
    m_remove->setVisible(hasComments);
    m_give->setVisible(hasComments);
    m_list->setEnabled(!editing);
    m_remove->setEnabled(!editing && m_list->currentRow() >= 0);
    m_give->setEnabled(!editing);
    m_give->setText(m_comments.size() == 1 ? tr("Give 1 Comment to Claude")
                                          : tr("Give %1 Comments to Claude").arg(m_comments.size()));
}
