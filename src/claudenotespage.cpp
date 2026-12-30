#include "claudenotespage.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTextDocument>
#include <QVBoxLayout>

#include "claudeaddon.h"
#include "secureio.h"
#include "sidepanel.h"

namespace {
constexpr qsizetype kClaudeReads = 8000;   // characters; notes.js cuts there
}

QString ClaudeNotesPage::fileOf(const QString &project) {
    // Folders inside folders: one name for a whole path could be too long for a file.
    return QFileInfo(ClaudeAddon::requestsPath()).path() + QStringLiteral("/notes") + project
         + QStringLiteral("/notes.md");
}

ClaudeNotesPage::ClaudeNotesPage(std::function<QString()> project, QWidget *parent)
    : ClaudePanelPage(parent), m_projectNow(std::move(project)) {
    m_heading = newHeading();
    m_hint = new QLabel(this);
    m_hint->setWordWrap(true);
    m_hint->setContentsMargins(8, 0, 8, 6);
    m_text = new QPlainTextEdit(this);
    m_text->setAccessibleName(tr("Notes for Claude"));
    m_text->setPlaceholderText(tr("For example: always run the tests before you say that you are done."));
    m_text->setTabChangesFocus(true);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_heading);
    layout->addWidget(m_hint);
    layout->addWidget(m_text, 1);

    m_saveSoon.setSingleShot(true);
    m_saveSoon.setInterval(800);
    connect(&m_saveSoon, &QTimer::timeout, this, &ClaudeNotesPage::save);
    connect(m_text, &QPlainTextEdit::textChanged, this, [this] {
        if (m_text->document()->isModified()) m_saveSoon.start();
        showHint();
    });
}

ClaudeNotesPage::~ClaudeNotesPage() { save(); }

void ClaudeNotesPage::setThemeColors(const QColor &background, const QColor &text) {
    sidepanel::setColours(this, m_text, background, text);
}

void ClaudeNotesPage::refresh() {
    const QString project = m_projectNow();
    // Text that could not be saved stays in view, with the reason.
    if (project != m_project && !save()) return;
    if (project == m_project && m_text->document()->isModified()) return;

    QFile file(fileOf(project));
    const QByteArray onDisk = file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    if (project == m_project && onDisk == m_onDisk) return;   // keeps the cursor where it is
    m_project = project;
    m_onDisk = onDisk;
    m_heading->setText(tr("Notes for Claude: %1").arg(QDir(project).dirName()));
    m_text->setPlainText(QString::fromUtf8(onDisk));
    showHint();
}

bool ClaudeNotesPage::save() {
    m_saveSoon.stop();
    if (!m_text->document()->isModified()) return true;
    const QByteArray text = m_text->toPlainText().toUtf8();
    const QString path = fileOf(m_project);
    m_failed = !ensurePrivateDir(QFileInfo(path).path())
            || !writeFileAtomicOwnerOnly(path, path + QStringLiteral(".tmp"), text, "notes for Claude",
                                         TempPerms::Refuse);
    if (!m_failed) {
        m_onDisk = text;
        m_text->document()->setModified(false);
    }
    showHint();
    return !m_failed;
}

void ClaudeNotesPage::showHint() {
    QString hint = tr("Claude reads these with your next message in this project.");
    if (m_failed) hint = tr("These notes could not be saved. Copy them somewhere safe.");
    else if (m_text->toPlainText().size() > kClaudeReads)
        hint = tr("Claude reads only the first %L1 characters of these.").arg(kClaudeReads);
    m_hint->setText(hint);
}
