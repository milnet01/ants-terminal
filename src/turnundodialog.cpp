#include "turnundodialog.h"

#include "changesteps.h"
#include "config.h"
#include "dialogchrome.h"
#include "futurecallback.h"
#include "sessioncostverb.h"

#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <sys/stat.h>

using turnsnapshot::Change;

struct TurnUndoDialog::Loaded {
    QList<Chat> chats;
    int chat = -1;  // the one whose steps these are
    QList<SessionDigest::Step> steps;
    QList<Entry> entries;
    QString undone;
    QStringList notes;
};

struct TurnUndoDialog::Shown {
    turnsnapshot::Plan plan;
    QSet<QString> ticked;
    QString others;  // what is said of a file that is not ticked
};

namespace {

constexpr int kMaxRows = 5000;
constexpr int kPathRole = Qt::UserRole;
constexpr int kRemovedRole = Qt::UserRole + 1;

QString reasonText(const QString &why) {
    if (why == QLatin1String("size")) return QObject::tr("too big to keep a copy");
    if (why == QLatin1String("unreadable")) return QObject::tr("it could not be read");
    if (why == QLatin1String("repository")) return QObject::tr("it belongs to another Git project");
    if (why == QLatin1String("filter")) return QObject::tr("a Git filter handles it");
    if (why == QLatin1String("ignored")) return QObject::tr("Git ignores it");
    return QObject::tr("Git cannot handle its name");
}

QString changeText(Change change) {
    switch (change) {
        case Change::ComesBack: return QObject::tr("comes back");
        case Change::ChangesBack: return QObject::tr("changes back");
        case Change::IsRemoved: return QObject::tr("is removed");
    }
    return {};
}

// A line break or a hidden character in a name would mislead.
QString shownText(QString text) {
    static const QRegularExpression controls(QStringLiteral(R"([\p{Cc}\p{Cf}\p{Zl}\p{Zp}])"));
    return text.replace(controls, QString(QChar(QChar::ReplacementCharacter)));
}

QString timeText(qint64 ms) {
    const QDateTime at = QDateTime::fromMSecsSinceEpoch(ms);
    const QLocale locale;
    return at.date() == QDate::currentDate() ? locale.toString(at.time(), QLocale::ShortFormat)
                                             : locale.toString(at, QLocale::ShortFormat);
}

bool isOfRestore(const turnsnapshot::Snapshot &copy) {
    return copy.session == turnsnapshot::kOfStep || copy.session == turnsnapshot::kOfRestore;
}

// Where Claude Code wrote a session down; empty when it no longer has it.
QString transcriptOf(const QString &session) {
    for (const QString &projects : SessionCost::projectsDirs())
        for (const QFileInfo &project : QDir(projects).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            const QString path = project.filePath() + QLatin1Char('/') + session + QStringLiteral(".jsonl");
            if (QFile::exists(path)) return path;
        }
    return {};
}

qint64 msOf(const struct timespec &t) { return 1000 * qint64(t.tv_sec) + t.tv_nsec / 1000000; }

QString files(qsizetype count) {
    return count == 1 ? QObject::tr("1 file") : QObject::tr("%1 files").arg(count);
}

QLabel *plainLabel(QWidget *parent, const char *name) {
    auto *label = new QLabel(parent);
    label->setObjectName(QLatin1String(name));
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    return label;
}

}  // namespace

TurnUndoDialog::TurnUndoDialog(const QString &folder, const QString &transcript, const QString &theme,
                               QWidget *parent)
    : QDialog(parent), m_folder(folder), m_transcript(transcript) {
    setObjectName(QStringLiteral("turnUndoDialog"));
    setWindowTitle(tr("Go Back to Before a Step"));
    setAttribute(Qt::WA_DeleteOnClose);
    setMinimumSize(600, 360);
    resize(960, 560);
    auto chrome = DialogChrome::install(this, theme, true, QStringLiteral("TurnUndoDialog"));
    QWidget *content = chrome.contentArea;
    auto *layout = new QVBoxLayout(content);

    m_about = plainLabel(content, "turnUndoAbout");
    m_about->setText(tr("Reading the kept copies…"));
    layout->addWidget(m_about);

    m_chatBox = new QComboBox(content);
    m_chatBox->setObjectName(QStringLiteral("turnUndoChat"));
    m_chatBox->setAccessibleName(tr("The Claude chat whose steps are listed"));
    m_chatBox->hide();
    layout->addWidget(m_chatBox);

    auto *split = new QSplitter(Qt::Horizontal, content);
    split->setChildrenCollapsible(false);
    m_stepList = new QListWidget(split);
    m_stepList->setObjectName(QStringLiteral("turnUndoSteps"));
    m_stepList->setAccessibleName(tr("Claude's steps, newest first"));
    m_stepList->setWordWrap(true);
    m_files = new QTreeWidget(split);
    m_files->setObjectName(QStringLiteral("turnUndoFiles"));
    m_files->setAccessibleName(tr("Files that differ from before the step"));
    m_files->setRootIsDecorated(false);
    m_files->setUniformRowHeights(true);
    m_files->setHeaderLabels({tr("File"), tr("What happens")});
    m_files->header()->setStretchLastSection(false);
    m_files->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    split->setStretchFactor(0, 2);
    split->setStretchFactor(1, 3);
    layout->addWidget(split, 1);

    m_filesNote = plainLabel(content, "turnUndoFilesNote");
    m_filesNote->hide();
    layout->addWidget(m_filesNote);
    auto *row = new QHBoxLayout;
    m_notice = plainLabel(content, "turnUndoNotice");
    row->addWidget(m_notice, 1);
    m_putBack = new QPushButton(tr("Put It Back"), content);
    m_putBack->setObjectName(QStringLiteral("turnUndoPutBack"));
    m_go = new QPushButton(tr("Go Back…"), content);
    m_go->setObjectName(QStringLiteral("turnUndoGo"));
    auto *close = new QPushButton(tr("Close"), content);
    for (QPushButton *b : {m_putBack, m_go, close}) {
        b->setAutoDefault(false);
        row->addWidget(b);
    }
    layout->addLayout(row);

    connect(close, &QPushButton::clicked, this, &QDialog::close);
    connect(m_go, &QPushButton::clicked, this, &TurnUndoDialog::ask);
    connect(m_putBack, &QPushButton::clicked, this, &TurnUndoDialog::putBack);
    connect(m_chatBox, &QComboBox::activated, this, &TurnUndoDialog::load);
    connect(m_stepList, &QListWidget::currentRowChanged, this, &TurnUndoDialog::showFiles);
    connect(m_files, &QTreeWidget::itemChanged, this, &TurnUndoDialog::updateButtons);
    load();
}

QSet<QString> TurnUndoDialog::ticked(const turnsnapshot::Plan &plan,
                                     const QList<SessionDigest::Step> &steps) {
    QSet<QString> out;
    QList<changesteps::File> there;
    for (const turnsnapshot::Row &row : plan.rows) {
        if (!row.why.isEmpty()) continue;
        const QString path = plan.root + QLatin1Char('/') + row.path;
        struct stat st;
        if (::lstat(QFile::encodeName(path).constData(), &st) != 0) {
            // Gone: bringing it back overwrites nothing.
            if (row.change == Change::ComesBack) out << row.path;
            continue;
        }
        // `mv` keeps the time a file was written, not the time its status changed.
        const qint64 changed = msOf(st.st_ctim);
        there.append({row.path, path, std::max(msOf(st.st_mtim), changed)});
        // A new path whose file is older than the copy came with a folder that was
        // moved: then only that folder's time tells when.
        if (row.change != Change::IsRemoved || changed >= plan.from.ms) continue;
        for (QString folder = QFileInfo(path).path(); folder != plan.root; folder = QFileInfo(folder).path())
            if (::lstat(QFile::encodeName(folder).constData(), &st) == 0)
                there.append({row.path, path, msOf(st.st_ctim)});
    }
    for (const changesteps::Group &group : changesteps::group(plan.root, steps, there))
        if (!group.prompt.isEmpty())
            for (const changesteps::Entry &file : group.files) out << file.path;
    return out;
}

TurnUndoDialog::Loaded TurnUndoDialog::read(const QString &folder, const QString &own, const QString &wanted) {
    Loaded l;
    const turnsnapshot::Kept kept = turnsnapshot::kept(folder, QDateTime::currentMSecsSinceEpoch());
    // The chat of a tab whose Claude has ended, or was cleared, is found by its copies.
    QStringList sessions;
    if (!own.isEmpty()) {
        l.chats.append({own, 0});
        sessions << QFileInfo(own).completeBaseName();
    }
    for (const turnsnapshot::Snapshot &s : kept.steps) {
        if (sessions.contains(s.session)) continue;
        sessions << s.session;
        if (const QString path = transcriptOf(s.session); !path.isEmpty()) l.chats.append({path, s.ms});
    }
    for (int i = 0; i < l.chats.size(); ++i)
        if (l.chat < 0 || l.chats.at(i).transcript == wanted) l.chat = i;

    bool anyCopy = false;
    if (l.chat >= 0) {
        const QString path = l.chats.at(l.chat).transcript;
        const SessionDigest::Chat chat = SessionDigest::readSteps(path, folder);
        l.steps = chat.steps;
        QList<turnsnapshot::StepTimes> times;
        for (const SessionDigest::Step &s : chat.steps) times.append({s.startedMs, s.firstCallMs, s.lastCallMs});
        const QString session = QFileInfo(path).completeBaseName();
        for (qsizetype i = 0; i < times.size(); ++i) {
            const turnsnapshot::Snapshot copy = turnsnapshot::before(kept.steps, session, times, i);
            anyCopy |= !copy.id.isEmpty();
            l.entries.append({times.at(i).startedMs, shownText(l.steps.at(i).prompt), copy, i});
        }
        if (chat.cut) l.notes << tr("This chat is long, so its oldest steps are not listed.");
    }
    for (const turnsnapshot::Snapshot &s : kept.restores)
        l.entries.append({s.ms, tr("Before files went back"), s, -1});
    std::stable_sort(l.entries.begin(), l.entries.end(),
                     [](const Entry &a, const Entry &b) { return a.ms > b.ms; });
    if (!kept.restores.isEmpty() && kept.restores.constFirst().session == turnsnapshot::kOfStep)
        l.undone = kept.restores.constFirst().id;

    if (!kept.error.isEmpty()) l.notes << kept.error;
    else if (!Config().claudeTurnSnapshots()) l.notes << tr("Keeping copies is turned off in Settings → General.");
    else if (l.steps.isEmpty()) l.notes << tr("This tab has no Claude chat with a step to go back to.");
    else if (kept.paused)
        l.notes << tr("Copying this project took too long, so Ants tries again only once an hour.");
    else if (!anyCopy)
        l.notes << tr("No copy was kept in this chat yet. Ants makes one each time you send Claude a message, "
                      "once its hook pack is installed (Settings → General).");
    return l;
}

void TurnUndoDialog::load() {
    setBusy(true);
    const int row = m_chatBox->currentIndex();
    const QString wanted = row < 0 ? QString() : m_chats.at(row).transcript;
    onFutureFinished(runOnGlobalPool([folder = m_folder, own = m_transcript, wanted] {
                         return read(folder, own, wanted);
                     }),
                     this, [this](const QFuture<Loaded> &future) { showSteps(future.result()); });
}

void TurnUndoDialog::showSteps(const Loaded &loaded) {
    // After a restore the same line stays chosen.
    const int row = m_stepList->currentRow();
    const qint64 chosenMs = row < 0 ? 0 : m_entries.at(row).ms;
    m_chats = loaded.chats;
    m_steps = loaded.steps;
    m_entries = loaded.entries;

    m_chatBox->clear();
    for (const Chat &chat : std::as_const(m_chats))
        m_chatBox->addItem(chat.lastMs == 0 ? tr("This tab's chat")
                                            : tr("The chat last used at %1").arg(timeText(chat.lastMs)));
    m_chatBox->setCurrentIndex(loaded.chat);
    m_chatBox->setVisible(m_chats.size() > 1);

    const QStringList about = QStringList{tr("Project: %1").arg(shownText(QDir::toNativeSeparators(m_folder)))}
                              + loaded.notes
                              + QStringList{tr("Choose a step to see what would change. These stay as they are: files "
                                               "Git ignores, empty folders, files outside this project, commits, "
                                               "branches and what you have staged.")};
    m_about->setText(about.join(QLatin1Char('\n')));

    {
        const QSignalBlocker blocker(m_stepList);
        m_stepList->clear();
        int select = -1;
        for (const Entry &entry : std::as_const(m_entries)) {
            const bool kept = !entry.copy.id.isEmpty();
            QString text = timeText(entry.ms) + QStringLiteral("  ") + entry.text;
            if (!kept) text += QLatin1Char('\n') + tr("No copy was kept before this step");
            auto *item = new QListWidgetItem(text, m_stepList);
            const bool first = select < 0 && entry.step >= 0;
            if (!kept) item->setFlags(Qt::NoItemFlags);
            else if (first || entry.ms == chosenMs) select = m_stepList->count() - 1;
        }
        m_stepList->setCurrentRow(select);
    }
    if (!m_loaded && !loaded.undone.isEmpty()) {
        m_undone = loaded.undone;
        for (const Entry &entry : std::as_const(m_entries))
            if (entry.copy.id == m_undone)
                m_notice->setText(tr("Files went back at %1. You can still undo that.").arg(timeText(entry.ms)));
    }
    m_loaded = true;
    setBusy(false);
    showFiles();
}

void TurnUndoDialog::showFiles() {
    m_plan = {};
    {
        const QSignalBlocker blocker(m_files);
        m_files->clear();
    }
    m_filesNote->hide();
    updateButtons();
    m_compareAgain = m_comparing;
    if (m_comparing) return;
    const int row = m_stepList->currentRow();
    if (row < 0) return;
    const Entry entry = m_entries.at(row);
    auto work = [folder = m_folder, copy = entry.copy, steps = m_steps.mid(std::max<qsizetype>(entry.step, 0))] {
        const turnsnapshot::Plan plan = turnsnapshot::plan(folder, copy);
        return isOfRestore(copy) ? Shown{plan, plan.restored, tr(" (changed since then)")}
                                 : Shown{plan, ticked(plan, steps), tr(" (not changed by this chat)")};
    };
    m_comparing = true;
    m_filesNote->setText(tr("Comparing the files…"));
    m_filesNote->show();
    onFutureFinished(runOnGlobalPool(std::move(work)), this, [this](const QFuture<Shown> &future) {
        m_comparing = false;
        if (m_compareAgain) showFiles();  // another line was chosen meanwhile
        else fillFiles(future.result());
    });
}

void TurnUndoDialog::fillFiles(const Shown &shown) {
    m_plan = shown.plan;
    QStringList notes;
    if (!m_plan.error.isEmpty()) notes << shownText(m_plan.error);
    else if (m_plan.rows.isEmpty()) notes << tr("Nothing has changed since then.");
    else if (m_plan.head != m_plan.from.head)
        notes << tr("Commits stay as they are now. The files that go back will show as changes.");
    if (m_plan.rows.size() > kMaxRows)
        notes << tr("%1 more are not shown and stay as they are.").arg(files(m_plan.rows.size() - kMaxRows));
    m_filesNote->setText(notes.join(QLatin1Char(' ')));
    m_filesNote->setVisible(!notes.isEmpty());

    {
        const QSignalBlocker blocker(m_files);
        QList<QTreeWidgetItem *> items;
        for (const turnsnapshot::Row &row : std::as_const(m_plan.rows)) {
            if (items.size() == kMaxRows) break;
            const bool can = row.why.isEmpty();
            const bool tick = shown.ticked.contains(row.path);
            QString what = can                                ? changeText(row.change)
                           : row.change == Change::ComesBack ? tr("cannot come back: %1").arg(reasonText(row.why))
                                                             : tr("stays: %1").arg(reasonText(row.why));
            if (can && !tick) what += shown.others;
            auto *item = new QTreeWidgetItem({shownText(row.path), what});
            item->setToolTip(0, shownText(row.path));
            item->setData(0, kPathRole, row.path);
            item->setData(0, kRemovedRole, row.change == Change::IsRemoved);
            if (can) item->setCheckState(0, tick ? Qt::Checked : Qt::Unchecked);
            else item->setFlags(Qt::ItemIsSelectable);  // greyed, and no box
            items << item;
        }
        m_files->addTopLevelItems(items);
        m_files->resizeColumnToContents(1);
    }
    updateButtons();
    if (std::exchange(m_askWhenShown, false) && m_go->isEnabled()) ask();
}

TurnUndoDialog::Chosen TurnUndoDialog::chosen() const {
    Chosen out;
    for (int i = 0; i < m_files->topLevelItemCount(); ++i) {
        const QTreeWidgetItem *item = m_files->topLevelItem(i);
        if (item->data(0, Qt::CheckStateRole).toInt() != Qt::Checked) continue;
        (item->data(0, kRemovedRole).toBool() ? out.removed : out.back)
            << item->data(0, kPathRole).toString();
    }
    return out;
}

void TurnUndoDialog::putBack() {
    for (qsizetype row = 0; row < m_entries.size(); ++row) {
        if (m_entries.at(row).copy.id != m_undone) continue;
        m_askWhenShown = true;
        const bool shown = m_stepList->currentRow() == row;
        m_stepList->setCurrentRow(static_cast<int>(row));
        if (shown) showFiles();
        return;
    }
}

void TurnUndoDialog::ask() {
    const Chosen paths = chosen();
    const QString back = files(paths.back.size()), removed = files(paths.removed.size());
    QString question = tr("Put back %1 and remove %2 made since?").arg(back, removed);
    QString done = tr("Put back %1 and removed %2.").arg(back, removed);
    if (paths.removed.isEmpty()) {
        question = tr("Put back %1?").arg(back);
        done = tr("Put back %1.").arg(back);
    } else if (paths.back.isEmpty()) {
        question = tr("Remove %1 made since?").arg(removed);
        done = tr("Removed %1.").arg(removed);
    }
    auto *box = new QMessageBox(QMessageBox::Question, windowTitle(),
                                question + QLatin1Char(' ')
                                    + tr("A copy of how they are now is kept for 7 days."),
                                QMessageBox::Cancel, this);
    auto *go = box->addButton(tr("Go Back"), QMessageBox::DestructiveRole);
    box->setDefaultButton(QMessageBox::Cancel);
    box->setAttribute(Qt::WA_DeleteOnClose);
    connect(box, &QMessageBox::buttonClicked, this, [this, go, paths, done](const QAbstractButton *button) {
        if (button == go) restore(paths, done);
    });
    box->open();
}

void TurnUndoDialog::restore(const Chosen &paths, const QString &done) {
    if (m_busy) return;
    m_writing = true;
    setBusy(true);
    m_notice->setText(tr("Working…"));
    const bool ofStep = !isOfRestore(m_plan.from);
    auto work = [folder = m_folder, plan = m_plan, all = paths.back + paths.removed] {
        return turnsnapshot::restore(folder, plan, all);
    };
    onFutureFinished(runOnGlobalPool(std::move(work)), this,
                     [this, done, ofStep](const QFuture<turnsnapshot::Outcome> &future) {
        const turnsnapshot::Outcome outcome = future.result();
        m_writing = false;
        m_notice->setText(outcome.error.isEmpty() ? done : shownText(outcome.error));
        // One restore stopped halfway is taken back as a whole one is. Having put
        // one back, the button would only undo that.
        if (!outcome.undone.isEmpty()) m_undone = ofStep || !outcome.error.isEmpty() ? outcome.undone : QString();
        load();
    });
}

void TurnUndoDialog::reject() {
    if (!m_writing) QDialog::reject();
}

void TurnUndoDialog::setBusy(bool busy) {
    m_busy = busy;
    m_chatBox->setEnabled(!busy);
    m_stepList->setEnabled(!busy);
    m_files->setEnabled(!busy);
    updateButtons();
}

void TurnUndoDialog::updateButtons() {
    m_go->setEnabled(!m_busy && !chosen().isEmpty());
    m_putBack->setVisible(!m_undone.isEmpty());
    m_putBack->setEnabled(!m_busy);
}
