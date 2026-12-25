#include "claudeprojects.h"
#include "claudeintegration.h"
#include "config.h"
#include "dialogchrome.h"
#include "workerthread.h"

#include <QVBoxLayout>
#include <QCollator>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QSplitter>
#include <QScrollBar>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFileDialog>
#include <QInputDialog>
#include <QFont>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QThread>

#include <algorithm>
#include <memory>
#include <numeric>

namespace {

// A project's name in the list: its folder's own name.
QString displayName(const ClaudeProject &project) {
    const QString name = project.path.section('/', -1);
    return name.isEmpty() ? project.path : name;
}

}  // namespace

ClaudeProjectsDialog::ClaudeProjectsDialog(ClaudeIntegration *integration,
                                             Config *config,
                                             QWidget *parent)
    : QDialog(parent), m_integration(integration), m_config(config) {
    setWindowTitle("Claude Code - Projects & Sessions");
    setMinimumSize(900, 600);
    resize(1050, 700);

    // ANTS-1242 — frameless + theme-aware TitleBar.
    auto chrome = DialogChrome::install(this, QString(), /*resizable=*/true,
                                        QStringLiteral("ClaudeProjectsDialog"));
    QWidget *content = chrome.contentArea;

    auto *mainLayout = new QVBoxLayout(content);

    // -- Top bar: Project directory management --
    auto *dirRow = new QHBoxLayout();
    dirRow->addWidget(new QLabel("Project directories:", this));

    m_projectDirCombo = new QComboBox(this);
    m_projectDirCombo->setMinimumWidth(300);
    m_projectDirCombo->setToolTip("Directories where you keep your projects");
    dirRow->addWidget(m_projectDirCombo, 1);

    auto *addDirBtn = new QPushButton("+", this);
    addDirBtn->setFixedWidth(30);
    addDirBtn->setToolTip("Add a project directory");
    connect(addDirBtn, &QPushButton::clicked, this, &ClaudeProjectsDialog::onAddProjectDir);
    dirRow->addWidget(addDirBtn);

    auto *removeDirBtn = new QPushButton("-", this);
    removeDirBtn->setFixedWidth(30);
    removeDirBtn->setToolTip("Remove selected project directory");
    connect(removeDirBtn, &QPushButton::clicked, this, &ClaudeProjectsDialog::onRemoveProjectDir);
    dirRow->addWidget(removeDirBtn);

    auto *newProjBtn = new QPushButton("New Project...", this);
    newProjBtn->setToolTip("Create a new project folder and start Claude Code in it");
    connect(newProjBtn, &QPushButton::clicked, this, &ClaudeProjectsDialog::onNewProjectInDir);
    dirRow->addWidget(newProjBtn);

    mainLayout->addLayout(dirRow);

    // Top: horizontal splitter with project list and session list
    auto *topSplitter = new QSplitter(Qt::Horizontal, this);

    // -- Left: Project tree --
    auto *leftWidget = new QWidget(this);
    auto *leftLayout = new QVBoxLayout(leftWidget);
    leftLayout->setContentsMargins(0, 0, 0, 0);

    auto *projLabel = new QLabel("<b>Projects</b> (from Claude Code history)", this);
    projLabel->setStyleSheet("color: #7F849C; font-size: 11px; padding: 2px 0;");
    auto *projHeader = new QHBoxLayout();
    projHeader->addWidget(projLabel, 1);
    // ANTS-7884 — the items' data is what config.json stores.
    m_projectSortCombo = new QComboBox(this);
    m_projectSortCombo->addItem("Sort: A to Z", QStringLiteral("name"));
    m_projectSortCombo->addItem("Sort: Most recently used", QStringLiteral("recent"));
    m_projectSortCombo->setAccessibleName("Sort projects");
    m_projectSortCombo->setToolTip("The order of the project list");
    m_projectSortCombo->setCurrentIndex(
        qMax(0, m_projectSortCombo->findData(m_config->claudeProjectSort())));
    connect(m_projectSortCombo, &QComboBox::activated, this, [this](int index) {
        m_config->setClaudeProjectSort(m_projectSortCombo->itemData(index).toString());
        if (!m_projects.isEmpty()) populateProjects();   // else still loading
    });
    projHeader->addWidget(m_projectSortCombo);
    leftLayout->addLayout(projHeader);

    m_projectTree = new QTreeWidget(this);
    m_projectTree->setHeaderLabels({"Project", "Sessions", "Last Active"});
    m_projectTree->setRootIsDecorated(false);
    m_projectTree->setAlternatingRowColors(true);
    m_projectTree->header()->setStretchLastSection(false);
    m_projectTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_projectTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_projectTree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_projectTree->setSelectionMode(QAbstractItemView::SingleSelection);
    connect(m_projectTree, &QTreeWidget::itemSelectionChanged,
            this, &ClaudeProjectsDialog::onProjectSelected);
    leftLayout->addWidget(m_projectTree);

    topSplitter->addWidget(leftWidget);

    // -- Right: Session tree --
    auto *rightWidget = new QWidget(this);
    auto *rightLayout = new QVBoxLayout(rightWidget);
    rightLayout->setContentsMargins(0, 0, 0, 0);

    auto *sessLabel = new QLabel("<b>Sessions</b>", this);
    sessLabel->setStyleSheet("color: #7F849C; font-size: 11px; padding: 2px 0;");
    rightLayout->addWidget(sessLabel);

    m_sessionTree = new QTreeWidget(this);
    m_sessionTree->setHeaderLabels({"Summary", "Name", "Date", "Size", "Status"});
    m_sessionTree->setRootIsDecorated(false);
    m_sessionTree->setAlternatingRowColors(true);
    m_sessionTree->header()->setStretchLastSection(false);
    m_sessionTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_sessionTree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    m_sessionTree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_sessionTree->header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    m_sessionTree->header()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    m_sessionTree->setSelectionMode(QAbstractItemView::SingleSelection);
    connect(m_sessionTree, &QTreeWidget::itemSelectionChanged,
            this, &ClaudeProjectsDialog::onSessionSelected);
    connect(m_sessionTree, &QTreeWidget::itemDoubleClicked,
            this, &ClaudeProjectsDialog::onSessionDoubleClicked);
    rightLayout->addWidget(m_sessionTree);

    topSplitter->addWidget(rightWidget);
    topSplitter->setSizes({350, 700});

    // Main vertical splitter: top (lists) + bottom (preview)
    auto *vertSplitter = new QSplitter(Qt::Vertical, this);
    vertSplitter->addWidget(topSplitter);

    // -- Bottom: Preview pane + memory --
    auto *bottomWidget = new QWidget(this);
    auto *bottomLayout = new QVBoxLayout(bottomWidget);
    bottomLayout->setContentsMargins(0, 0, 0, 0);

    m_previewPane = new QTextEdit(this);
    m_previewPane->setReadOnly(true);
    m_previewPane->setMaximumHeight(180);
    m_previewPane->setPlaceholderText("Select a session to preview...");
    bottomLayout->addWidget(m_previewPane);

    m_memoryLabel = new QLabel(this);
    m_memoryLabel->setWordWrap(true);
    m_memoryLabel->setStyleSheet("color: #7F849C; font-size: 11px; padding: 4px;");
    m_memoryLabel->hide();
    bottomLayout->addWidget(m_memoryLabel);

    vertSplitter->addWidget(bottomWidget);
    vertSplitter->setSizes({450, 200});

    mainLayout->addWidget(vertSplitter, 1);

    // -- Button row --
    auto *btnLayout = new QHBoxLayout();

    auto *refreshBtn = new QPushButton("Refresh", this);
    connect(refreshBtn, &QPushButton::clicked, this, &ClaudeProjectsDialog::refresh);
    btnLayout->addWidget(refreshBtn);

    btnLayout->addStretch();

    m_newBtn = new QPushButton("New Session", this);
    m_newBtn->setToolTip("Start a new Claude Code session in this project (cd <dir> && claude)");
    m_newBtn->setEnabled(false);
    connect(m_newBtn, &QPushButton::clicked, this, &ClaudeProjectsDialog::onNewSession);
    btnLayout->addWidget(m_newBtn);

    m_continueBtn = new QPushButton("Continue Latest", this);
    m_continueBtn->setToolTip("Continue the most recent session (claude --continue)");
    m_continueBtn->setEnabled(false);
    connect(m_continueBtn, &QPushButton::clicked, this, &ClaudeProjectsDialog::onContinue);
    btnLayout->addWidget(m_continueBtn);

    m_forkBtn = new QPushButton("Fork && Resume", this);
    m_forkBtn->setToolTip("Resume with a new session ID (claude --resume --fork-session)");
    m_forkBtn->setEnabled(false);
    connect(m_forkBtn, &QPushButton::clicked, this, &ClaudeProjectsDialog::onForkResume);
    btnLayout->addWidget(m_forkBtn);

    m_resumeBtn = new QPushButton("Resume Session", this);
    m_resumeBtn->setToolTip("Resume the selected session (claude --resume <id>)");
    m_resumeBtn->setEnabled(false);
    connect(m_resumeBtn, &QPushButton::clicked, this, &ClaudeProjectsDialog::onResume);
    btnLayout->addWidget(m_resumeBtn);

    mainLayout->addLayout(btnLayout);

    refreshProjectDirCombo();
    refresh();
}

void ClaudeProjectsDialog::refresh() {
    // ANTS-7343 — discoverProjects reads every project folder and up to five
    // transcripts in each, so it runs on a worker and the list fills when it
    // lands.
    const int generation = ++m_loadGeneration;
    m_summaryLoads.clear();
    m_projects.clear();
    m_projectTree->clear();
    auto *loading = new QTreeWidgetItem(m_projectTree, {QStringLiteral("Loading…")});
    loading->setFlags(Qt::NoItemFlags);
    auto projects = std::make_shared<QList<ClaudeProject>>();
    QThread *worker = QThread::create([projects]() {
        *projects = ClaudeIntegration::discoverProjects();
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    // `this` as the delivery context drops the result if the dialog closes.
    connect(worker, &QThread::finished, this, [this, projects, generation]() {
        if (generation != m_loadGeneration) return;
        m_projects = std::move(*projects);
        populateProjects();
    }, Qt::QueuedConnection);
    startWaitedForAtQuit(worker);

    m_sessionTree->clear();
    m_previewPane->clear();
    m_memoryLabel->hide();
    m_resumeBtn->setEnabled(false);
    m_continueBtn->setEnabled(false);
    m_forkBtn->setEnabled(false);
    m_newBtn->setEnabled(false);
}

void ClaudeProjectsDialog::refreshProjectDirCombo() {
    m_projectDirCombo->clear();
    QStringList dirs = m_config->claudeProjectDirs();
    for (const QString &dir : dirs)
        m_projectDirCombo->addItem(dir);
}

QList<int> ClaudeProjectsDialog::projectOrder() const {
    QList<int> order(m_projects.size());
    std::iota(order.begin(), order.end(), 0);
    const bool recent = m_projectSortCombo->currentData().toString() == QLatin1String("recent");
    QCollator byName;
    byName.setCaseSensitivity(Qt::CaseInsensitive);
    byName.setNumericMode(true);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const ClaudeProject &pa = m_projects.at(a), &pb = m_projects.at(b);
        if (recent && pa.lastActivity != pb.lastActivity) return pa.lastActivity > pb.lastActivity;
        const int c = byName.compare(displayName(pa), displayName(pb));
        return c != 0 ? c < 0 : pa.path < pb.path;
    });
    return order;
}

void ClaudeProjectsDialog::populateProjects() {
    const int selected = selectedProjectIndex();
    // The same project stays selected, so its sessions need no second load.
    const QSignalBlocker quiet(m_projectTree);
    m_projectTree->clear();
    for (int i : projectOrder()) {
        const auto &proj = m_projects[i];
        auto *item = new QTreeWidgetItem(m_projectTree);

        // The full path is the tooltip.
        item->setText(0, displayName(proj));
        item->setToolTip(0, proj.path);

        item->setText(1, QString::number(proj.sessions.size()));
        item->setText(2, formatTimeAgo(proj.lastActivity));
        item->setData(0, Qt::UserRole, i); // project index

        // Bold the project name if it has active sessions
        bool hasActive = false;
        for (const auto &s : proj.sessions) {
            if (s.isActive) { hasActive = true; break; }
        }
        if (hasActive) {
            QFont f = item->font(0);
            f.setBold(true);
            item->setFont(0, f);
            item->setForeground(0, QColor(0xA6, 0xE3, 0xA1)); // green
        }
        if (i == selected) m_projectTree->setCurrentItem(item);
    }
}

void ClaudeProjectsDialog::populateSessions(int projectIndex) {
    m_sessionTree->clear();
    if (projectIndex < 0 || projectIndex >= m_projects.size()) return;

    auto &proj = m_projects[projectIndex];
    for (int i = 0; i < proj.sessions.size(); ++i) {
        auto &session = proj.sessions[i];
        auto *item = new QTreeWidgetItem(m_sessionTree);

        showSummary(item, session);

        item->setText(1, session.name.isEmpty() ? "-" : session.name);
        item->setText(2, session.lastModified.toString("yyyy-MM-dd hh:mm"));
        item->setText(3, formatSize(session.sizeBytes));

        if (session.isActive) {
            item->setText(4, "ACTIVE");
            item->setForeground(4, QColor(0xA6, 0xE3, 0xA1));
            QFont f = item->font(4);
            f.setBold(true);
            item->setFont(4, f);
        }

        item->setData(0, Qt::UserRole, i);
    }
    loadSummaries(projectIndex);
}

void ClaudeProjectsDialog::showSummary(QTreeWidgetItem *item,
                                       const ClaudeSession &session) {
    QString summary = session.firstMessage;
    if (summary.isEmpty())
        summary = session.summaryLoaded ? QStringLiteral("(empty session)")
                                        : QStringLiteral("…");
    if (summary.length() > 80)
        summary = summary.left(80) + "...";
    item->setText(0, summary);
    item->setToolTip(0, session.firstMessage.isEmpty()
        ? session.sessionId : session.firstMessage);
}

// ANTS-5092 — a loaded summary is kept, so selecting the project again reads
// no transcript.
void ClaudeProjectsDialog::loadSummaries(int projectIndex) {
    QList<int> rows;
    QStringList paths;
    const QList<ClaudeSession> &sessions = m_projects[projectIndex].sessions;
    for (int i = 0; i < sessions.size(); ++i) {
        if (sessions[i].summaryLoaded) continue;
        rows.append(i);
        paths.append(sessions[i].transcriptPath);
    }
    if (rows.isEmpty() || m_summaryLoads.contains(projectIndex)) return;
    m_summaryLoads.insert(projectIndex);

    auto summaries = std::make_shared<QStringList>();
    QThread *worker = QThread::create([paths, summaries]() {
        for (const QString &path : paths)
            summaries->append(ClaudeIntegration::sessionSummary(path));
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &QThread::finished, this,
            [this, rows, summaries, projectIndex, generation = m_loadGeneration]() {
        if (generation != m_loadGeneration) return;
        m_summaryLoads.remove(projectIndex);
        QList<ClaudeSession> &loaded = m_projects[projectIndex].sessions;
        for (int k = 0; k < rows.size(); ++k) {
            loaded[rows[k]].firstMessage = summaries->at(k);
            loaded[rows[k]].summaryLoaded = true;
        }
        if (selectedProjectIndex() != projectIndex) return;
        for (const int row : rows)
            if (QTreeWidgetItem *item = m_sessionTree->topLevelItem(row))
                showSummary(item, loaded[row]);
        // The preview shows the first message, so redraw it only when the
        // selected session's has just landed.
        const auto selected = m_sessionTree->selectedItems();
        const int row = selected.isEmpty() ? -1 : selected.first()->data(0, Qt::UserRole).toInt();
        if (rows.contains(row)) showSessionPreview(loaded[row]);
    }, Qt::QueuedConnection);
    startWaitedForAtQuit(worker);
}

int ClaudeProjectsDialog::selectedProjectIndex() const {
    const auto items = m_projectTree->selectedItems();
    if (items.isEmpty()) return -1;
    const int i = items.first()->data(0, Qt::UserRole).toInt();
    return (i >= 0 && i < m_projects.size()) ? i : -1;
}

const ClaudeProject *ClaudeProjectsDialog::selectedProject() const {
    const int i = selectedProjectIndex();
    return i >= 0 ? &m_projects[i] : nullptr;
}

const ClaudeSession *ClaudeProjectsDialog::selectedSession() const {
    const ClaudeProject *proj = selectedProject();
    const auto items = m_sessionTree->selectedItems();
    if (!proj || items.isEmpty()) return nullptr;
    const int i = items.first()->data(0, Qt::UserRole).toInt();
    return (i >= 0 && i < proj->sessions.size()) ? &proj->sessions[i] : nullptr;
}

void ClaudeProjectsDialog::onProjectSelected() {
    const int projIdx = selectedProjectIndex();
    if (projIdx < 0) return;

    populateSessions(projIdx);

    const auto &proj = m_projects[projIdx];
    if (!proj.memorySnippet.isEmpty()) {
        m_memoryLabel->setText("Memory: " + proj.memorySnippet.left(300));
        m_memoryLabel->show();
    } else {
        m_memoryLabel->hide();
    }

    m_continueBtn->setEnabled(!proj.sessions.isEmpty());
    m_newBtn->setEnabled(true);
    m_previewPane->clear();
}

void ClaudeProjectsDialog::onSessionSelected() {
    const bool hasSel = !m_sessionTree->selectedItems().isEmpty();
    m_resumeBtn->setEnabled(hasSel);
    m_forkBtn->setEnabled(hasSel);

    if (const ClaudeSession *session = selectedSession())
        showSessionPreview(*session);
}

void ClaudeProjectsDialog::onSessionDoubleClicked(QTreeWidgetItem *, int) {
    onResume();
}

void ClaudeProjectsDialog::showSessionPreview(const ClaudeSession &session) {
    QString html;

    html += QString("<p><b style='color:#89B4FA;'>Session:</b> %1</p>")
            .arg(session.sessionId.toHtmlEscaped());

    if (!session.name.isEmpty())
        html += QString("<p><b style='color:#F9E2AF;'>Name:</b> %1</p>")
                .arg(session.name.toHtmlEscaped());

    html += QString("<p><b style='color:#CDD6F4;'>Project:</b> %1</p>")
            .arg(session.projectPath.toHtmlEscaped());

    html += QString("<p><b style='color:#CDD6F4;'>Last modified:</b> %1</p>")
            .arg(session.lastModified.toString("yyyy-MM-dd hh:mm:ss"));

    html += QString("<p><b style='color:#CDD6F4;'>Size:</b> %1</p>")
            .arg(formatSize(session.sizeBytes));

    if (session.isActive)
        html += "<p><b style='color:#A6E3A1;'>Status: ACTIVE (running)</b></p>";

    if (!session.firstMessage.isEmpty())
        html += QString("<p><b style='color:#CDD6F4;'>First message:</b><br>%1</p>")
                .arg(session.firstMessage.toHtmlEscaped().replace("\n", "<br>"));

    m_previewPane->setHtml(html);
}

void ClaudeProjectsDialog::onResume() {
    const ClaudeProject *proj = selectedProject();
    const ClaudeSession *session = selectedSession();
    if (!session) return;

    emit resumeSession(proj->path, session->sessionId, false);
    accept();
}

void ClaudeProjectsDialog::onForkResume() {
    const ClaudeProject *proj = selectedProject();
    const ClaudeSession *session = selectedSession();
    if (!session) return;

    emit resumeSession(proj->path, session->sessionId, true);
    accept();
}

void ClaudeProjectsDialog::onContinue() {
    const ClaudeProject *proj = selectedProject();
    if (!proj) return;

    emit continueProject(proj->path);
    accept();
}

void ClaudeProjectsDialog::onNewSession() {
    const ClaudeProject *proj = selectedProject();
    if (!proj) return;

    emit newSession(proj->path);
    accept();
}

void ClaudeProjectsDialog::onNewProjectInDir() {
    // Get the selected project directory (or pick one)
    QString baseDir;
    if (m_projectDirCombo->count() > 0) {
        baseDir = m_projectDirCombo->currentText();
    }

    if (baseDir.isEmpty()) {
        baseDir = QFileDialog::getExistingDirectory(this,
            "Select parent directory for the new project", QDir::homePath());
        if (baseDir.isEmpty()) return;
    }

    // Ask for new project name
    bool ok;
    QString projectName = QInputDialog::getText(this, "New Project",
        QString("Project name (will be created in %1):").arg(baseDir),
        QLineEdit::Normal, "", &ok);
    if (!ok || projectName.trimmed().isEmpty()) return;

    QString name = projectName.trimmed();
    if (name.contains('/') || name.contains("..")) {
        QMessageBox::warning(this, "Error", "Invalid project name (cannot contain '/' or '..')");
        return;
    }
    QString projectPath = baseDir + "/" + name;

    // Create the directory
    if (!QDir().mkpath(projectPath)) {
        QMessageBox::warning(this, "Error",
            "Failed to create directory: " + projectPath);
        return;
    }

    emit newSession(projectPath);
    accept();
}

void ClaudeProjectsDialog::onAddProjectDir() {
    QString dir = QFileDialog::getExistingDirectory(this,
        "Select a project directory", QDir::homePath());
    if (dir.isEmpty()) return;

    QStringList dirs = m_config->claudeProjectDirs();
    if (!dirs.contains(dir)) {
        dirs.append(dir);
        m_config->setClaudeProjectDirs(dirs);
    }
    refreshProjectDirCombo();
}

void ClaudeProjectsDialog::onRemoveProjectDir() {
    int idx = m_projectDirCombo->currentIndex();
    if (idx < 0) return;

    QStringList dirs = m_config->claudeProjectDirs();
    if (idx < dirs.size()) {
        dirs.removeAt(idx);
        m_config->setClaudeProjectDirs(dirs);
    }
    refreshProjectDirCombo();
}

QString ClaudeProjectsDialog::formatSize(qint64 bytes) const {
    if (bytes < 1024) return QString("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) return QString("%1 KB").arg(bytes / 1024);
    if (bytes < 1024 * 1024 * 1024)
        return QString("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
    return QString("%1 GB").arg(bytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QString ClaudeProjectsDialog::formatTimeAgo(const QDateTime &dt) const {
    if (!dt.isValid()) return "-";
    qint64 secs = dt.secsTo(QDateTime::currentDateTime());
    if (secs < 60) return "just now";
    if (secs < 3600) return QString("%1m ago").arg(secs / 60);
    if (secs < 86400) return QString("%1h ago").arg(secs / 3600);
    if (secs < 86400 * 30) return QString("%1d ago").arg(secs / 86400);
    return dt.toString("yyyy-MM-dd");
}
