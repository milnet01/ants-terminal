// ANTS-1108 — see workflowdialog.h.

#include "workflowdialog.h"

#include "dialogchrome.h"
#include "mcpdrunner.h"
#include "projectsettings.h"
#include "releasebox.h"
#include "upkeepbox.h"

#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QDate>
#include <QDir>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

#include <iterator>

namespace {

struct Check {
    const char *key;     // verify_changes' gate name, or "versions"
    const char *label;
};
constexpr Check kChecks[] = {{"build", QT_TRANSLATE_NOOP("WorkflowDialog", "Build")},
                             {"tests", QT_TRANSLATE_NOOP("WorkflowDialog", "Tests")},
                             {"lint", QT_TRANSLATE_NOOP("WorkflowDialog", "Code style")},
                             {"versions", QT_TRANSLATE_NOOP("WorkflowDialog", "Version numbers")}};

// A little under ants-mcpd's own 15 minute limit on one call, so a slow check
// ends with its output and not with silence.
constexpr int kCheckTimeoutSec = 840;
constexpr int kOutputLines = 400;
constexpr int kPageSize = 200;

QLabel *saying(QWidget *parent, const QString &objectName) {
    auto *label = new QLabel(parent);
    label->setObjectName(objectName);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

// A list too long to scroll: typing narrows it, and only a whole row counts.
QComboBox *searchList(QWidget *parent, const char *objectName, const QString &hint) {
    auto *list = new QComboBox(parent);
    list->setObjectName(QLatin1String(objectName));
    list->setEditable(true);
    list->setInsertPolicy(QComboBox::NoInsert);
    list->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    list->completer()->setCompletionMode(QCompleter::PopupCompletion);
    list->completer()->setFilterMode(Qt::MatchContains);
    list->lineEdit()->setPlaceholderText(hint);
    return list;
}

// The row chosen in a searchList, or -1. Two rows may read alike, so the one
// clicked comes before the first that matches.
int chosenRow(const QComboBox *list) {
    const int at = list->currentIndex();
    return at >= 0 && list->itemText(at) == list->currentText() ? at : list->findText(list->currentText());
}

void clearChoice(QComboBox *list) {
    list->setCurrentIndex(-1);   // a list takes its first row by itself
    list->clearEditText();
}

}  // namespace

WorkflowDialog::WorkflowDialog(const QString &root, const QString &mcpd, QWidget *parent)
    : QDialog(parent), m_root(root), m_checks(new McpdRunner(mcpd, root, this)),
      m_records(new McpdRunner(mcpd, root, this)) {
    setObjectName(QStringLiteral("WorkflowDialog"));
    setWindowTitle(tr("Workflow: %1").arg(QDir(root).dirName()));
    auto chrome = DialogChrome::install(this, QString(), /*resizable=*/true, QStringLiteral("WorkflowDialog"));
    auto *outer = new QVBoxLayout(chrome.contentArea);

    auto *intro = new QLabel(mcpd.isEmpty()
        ? tr("The Ants MCP tools were not found, so only a release can run here. Installing Ants again puts them back.")
        : tr("The everyday steps of this project. Claude is not used, so they cost no tokens."), this);
    intro->setWordWrap(true);
    outer->addWidget(intro);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *page = new QWidget(scroll);
    auto *column = new QVBoxLayout(page);
    for (QGroupBox *step : {checksBox(), roadmapBox(), changelogBox(), versionBox(),
                            static_cast<QGroupBox *>(new UpkeepBox(mcpd, root, this))}) {
        step->setEnabled(!mcpd.isEmpty());
        column->addWidget(step);
    }
    if (const auto release = ProjectSettings::load(root).release) {
        auto *box = new ReleaseBox(root, *release, this);
        connect(box, &ReleaseBox::releaseRequested, this, &WorkflowDialog::releaseRequested);
        column->addWidget(box);
    }
    column->addStretch();
    scroll->setWidget(page);
    outer->addWidget(scroll, 1);

    auto *buttons = new QHBoxLayout;
    auto *audit = new QPushButton(tr("Project &Audit..."), this);
    auto *review = new QPushButton(tr("Code &Review..."), this);
    auto *close = new QPushButton(tr("Close"), this);
    connect(audit, &QPushButton::clicked, this, &WorkflowDialog::auditRequested);
    connect(review, &QPushButton::clicked, this, &WorkflowDialog::reviewRequested);
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    buttons->addWidget(audit);
    buttons->addWidget(review);
    buttons->addStretch();
    buttons->addWidget(close);
    outer->addLayout(buttons);
    for (QPushButton *b : findChildren<QPushButton *>()) b->setAutoDefault(false);

    setMinimumSize(560, 420);
    resize(720, 760);
    if (mcpd.isEmpty()) return;
    loadSections();
    loadOpenItems();
}

WorkflowDialog::~WorkflowDialog() { m_checks->stop(); }

// ---- Checks ---------------------------------------------------------------

QGroupBox *WorkflowDialog::checksBox() {
    auto *box = new QGroupBox(tr("Check the project"), this);
    auto *column = new QVBoxLayout(box);
    auto *grid = new QGridLayout;
    grid->setColumnStretch(1, 1);
    for (int i = 0; i < int(std::size(kChecks)); ++i) {
        const QString key = QLatin1String(kChecks[i].key);
        auto *state = saying(box, QStringLiteral("workflowCheck_") + key);
        state->setText(tr("Not run yet"));
        m_states.insert(key, state);
        grid->addWidget(new QLabel(tr(kChecks[i].label), box), i, 0, Qt::AlignTop);
        grid->addWidget(state, i, 1);
    }
    column->addLayout(grid);

    m_output = new QPlainTextEdit(box);
    m_output->setObjectName(QStringLiteral("workflowOutput"));
    m_output->setReadOnly(true);
    m_output->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_output->setMinimumHeight(180);
    m_output->hide();
    column->addWidget(m_output);

    auto *row = new QHBoxLayout;
    m_run = new QPushButton(tr("Run the &Checks"), box);
    m_run->setObjectName(QStringLiteral("workflowRun"));
    m_stop = new QPushButton(tr("&Stop"), box);
    m_stop->setObjectName(QStringLiteral("workflowStop"));
    m_stop->setEnabled(false);
    m_note = new QLabel(tr("Closing this window stops the checks."), box);
    m_note->hide();
    row->addWidget(m_run);
    row->addWidget(m_stop);
    row->addWidget(m_note, 1);
    row->addStretch();
    column->addLayout(row);

    connect(m_run, &QPushButton::clicked, this, [this] {
        m_run->setEnabled(false);
        m_stop->setEnabled(true);
        m_note->show();
        m_output->clear();
        m_output->hide();
        for (QLabel *state : std::as_const(m_states)) state->setText(tr("Waiting"));
        runCheck(0);
    });
    connect(m_stop, &QPushButton::clicked, m_checks, &McpdRunner::stop);
    return box;
}

void WorkflowDialog::runCheck(int at) {
    if (at == int(std::size(kChecks))) {
        checksEnded();
        return;
    }
    const QString key = QLatin1String(kChecks[at].key);
    m_states[key]->setText(tr("Running..."));
    const bool versions = key == QLatin1String("versions");
    const QJsonObject args = versions ? QJsonObject{} : QJsonObject{
        {QStringLiteral("gates"), QJsonArray{key}},
        {QStringLiteral("force_refresh"), true},
        {QStringLiteral("timeout_sec"), kCheckTimeoutSec},
        {QStringLiteral("max_log_lines"), kOutputLines}};
    m_checks->call(versions ? QStringLiteral("version_check") : QStringLiteral("verify_changes"), args,
                   [this, key, at](const QJsonObject &reply) {
        if (reply.value(QStringLiteral("stopped")).toBool()) {
            m_states[key]->setText(tr("Stopped"));
            checksEnded();
            return;
        }
        checked(key, reply);
        const QJsonObject gate = reply.value(QStringLiteral("gates")).toObject().value(key).toObject();
        // Tests of a program that did not build would test the last one that did.
        const bool buildFailed = key == QLatin1String("build")
            && (!McpdRunner::problem(reply).isEmpty()
                || (gate.value(QStringLiteral("ran")).toBool() && !gate.value(QStringLiteral("passed")).toBool()));
        // Each check would ask again whether this project may run its commands.
        if (buildFailed || reply.value(QStringLiteral("verify_untrusted")).toBool()) checksEnded();
        else runCheck(at + 1);
    });
}

void WorkflowDialog::checked(const QString &key, const QJsonObject &reply) {
    QLabel *state = m_states[key];
    if (const QString why = McpdRunner::problem(reply); !why.isEmpty()) {
        state->setText(tr("Could not run: %1").arg(why));
        return;
    }
    if (key == QLatin1String("versions")) {
        if (!reply.value(QStringLiteral("recipe_present")).toBool()) {
            state->setText(tr("Nothing to compare: the project has no .claude/bump.json"));
            return;
        }
        // An entry the check cannot read a version from is "not_checked".
        int agree = 0, apart = 0;
        for (const QJsonValue f : reply.value(QStringLiteral("files")).toArray()) {
            const QString status = f[QStringLiteral("status")].toString();
            if (status == QLatin1String("ok")) ++agree;
            else if (status != QLatin1String("not_checked")) ++apart;
        }
        QStringList wrong;
        for (const QJsonValue v : reply.value(QStringLiteral("findings")).toArray()) {
            // A file the list does not name is only a hint; it may be history.
            if (v[QStringLiteral("kind")].toString() == QLatin1String("unlisted_version_file")) continue;
            wrong << QStringLiteral("%1: %2").arg(v[QStringLiteral("file")].toString(),
                                                  v[QStringLiteral("message")].toString());
        }
        const QString version = reply.value(QStringLiteral("version")).toString();
        if (apart > 0) state->setText(tr("✗ %n file(s) out of step with %1", nullptr, apart).arg(version));
        else if (agree > 0) state->setText(tr("✓ %n file(s) say %1", nullptr, agree).arg(version));
        else state->setText(tr("Nothing to compare: the version is %1, and no other file is listed").arg(version));
        if (!wrong.isEmpty()) showOutput(tr("Version numbers"), wrong.join(QLatin1Char('\n')));
        return;
    }
    const QJsonObject gate = reply.value(QStringLiteral("gates")).toObject().value(key).toObject();
    // Ants may have run a guess in their place, which says nothing of them.
    if (reply.value(QStringLiteral("verify_untrusted")).toBool()) {
        state->setText(tr("Not checked: you have not allowed the commands in this project's .ants/verify.json"));
        return;
    }
    if (!gate.value(QStringLiteral("ran")).toBool()) {
        const QString why = gate.value(QStringLiteral("skipped_reason")).toString();
        state->setText(why.isEmpty() || why == QLatin1String("no command configured")
            ? tr("Nothing to run: Ants knows no command for this here") : tr("Not run: %1").arg(why));
        return;
    }
    const QString took = tr("%1 s").arg(gate.value(QStringLiteral("duration_sec")).toDouble(), 0, 'f', 1);
    const int total = gate.value(QStringLiteral("total_count")).toInt(-1);
    if (gate.value(QStringLiteral("passed")).toBool()) {
        state->setText(total < 0 ? tr("✓ Passed in %1").arg(took)
                                 : tr("✓ %1 of %2 passed in %3")
                                       .arg(gate.value(QStringLiteral("passed_count")).toInt()).arg(total).arg(took));
        return;
    }
    QStringList names;
    for (const QJsonValue v : gate.value(QStringLiteral("failing_tests")).toArray()) names << v.toString();
    if (reply.value(QStringLiteral("tool_timed_out")).toBool())
        state->setText(tr("✗ Not finished: stopped after %1").arg(took));
    else
        state->setText(names.isEmpty() ? tr("✗ Failed after %1").arg(took)
                                       : tr("✗ %n test(s) failed: %1", nullptr, int(names.size()))
                                             .arg(names.join(QStringLiteral(", "))));
    showOutput(state->text(), gate.value(QStringLiteral("log_tail")).toString());
}

void WorkflowDialog::showOutput(const QString &title, const QString &text) {
    m_output->appendPlainText(QStringLiteral("── %1\n%2\n").arg(title, text));
    m_output->show();
}

void WorkflowDialog::checksEnded() {
    for (QLabel *state : std::as_const(m_states))
        if (state->text() == tr("Waiting")) state->setText(tr("Not run"));
    m_run->setEnabled(true);
    m_stop->setEnabled(false);
    m_note->hide();
}

void WorkflowDialog::refreshButtons() {
    const auto filled = [](const QLineEdit *field) { return field->isEnabled() && !field->text().trimmed().isEmpty(); };
    m_itemAdd->setEnabled(filled(m_itemTitle) && filled(m_itemPlain) && chosenRow(m_itemSection) >= 0);
    m_itemDone->setEnabled(m_openItems->isEnabled() && chosenRow(m_openItems) >= 0);
    // The groups after the roadmap's may not be made yet.
    if (m_lineAdd) m_lineAdd->setEnabled(filled(m_lineText));
    if (m_versionSet) m_versionSet->setEnabled(filled(m_version));
}

void WorkflowDialog::lock(const QList<QWidget *> &fields, bool locked) {
    for (QWidget *field : fields) field->setEnabled(!locked);
    refreshButtons();
}

// ---- Roadmap --------------------------------------------------------------

QGroupBox *WorkflowDialog::roadmapBox() {
    m_roadmap = new QGroupBox(tr("Roadmap"), this);
    auto *form = new QFormLayout(m_roadmap);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    m_itemTitle = new QLineEdit(m_roadmap);
    m_itemTitle->setObjectName(QStringLiteral("workflowItemTitle"));
    form->addRow(tr("&New item"), m_itemTitle);
    m_itemPlain = new QLineEdit(m_roadmap);
    m_itemPlain->setObjectName(QStringLiteral("workflowItemPlain"));
    m_itemPlain->setToolTip(tr("One sentence anyone can follow. The roadmap shows it under the item."));
    form->addRow(tr("In &plain words"), m_itemPlain);
    m_itemKind = new QComboBox(m_roadmap);
    m_itemKind->setObjectName(QStringLiteral("workflowItemKind"));
    // roadmap_log's kinds a person would pick; the rest come from tools.
    m_itemKind->addItem(tr("New feature"), QStringLiteral("feature"));
    m_itemKind->addItem(tr("Improvement"), QStringLiteral("enhancement"));
    m_itemKind->addItem(tr("Fix"), QStringLiteral("fix"));
    m_itemKind->addItem(tr("Security"), QStringLiteral("security"));
    m_itemKind->addItem(tr("Documentation"), QStringLiteral("doc"));
    m_itemKind->addItem(tr("Tidying up"), QStringLiteral("chore"));
    form->addRow(tr("&Kind"), m_itemKind);
    m_itemSection = searchList(m_roadmap, "workflowItemSection", tr("Type part of its name"));
    form->addRow(tr("S&ection"), m_itemSection);
    m_itemAdd = new QPushButton(tr("Add &Item"), m_roadmap);
    m_itemAdd->setObjectName(QStringLiteral("workflowItemAdd"));
    m_itemAdd->setEnabled(false);
    form->addRow(QString(), m_itemAdd);
    m_itemSaid = saying(m_roadmap, QStringLiteral("workflowItemSaid"));
    form->addRow(QString(), m_itemSaid);

    m_openItems = searchList(m_roadmap, "workflowOpenItems", tr("Type part of its number or title"));
    form->addRow(tr("&Open item"), m_openItems);
    m_itemDone = new QPushButton(tr("Mark &Done"), m_roadmap);
    m_itemDone->setObjectName(QStringLiteral("workflowItemDone"));
    m_itemDone->setEnabled(false);
    form->addRow(QString(), m_itemDone);
    m_doneSaid = saying(m_roadmap, QStringLiteral("workflowDoneSaid"));
    form->addRow(QString(), m_doneSaid);

    connect(m_itemTitle, &QLineEdit::textChanged, this, &WorkflowDialog::refreshButtons);
    connect(m_itemPlain, &QLineEdit::textChanged, this, &WorkflowDialog::refreshButtons);
    connect(m_itemSection, &QComboBox::editTextChanged, this, &WorkflowDialog::refreshButtons);
    connect(m_itemAdd, &QPushButton::clicked, this, &WorkflowDialog::addItem);
    connect(m_openItems, &QComboBox::editTextChanged, this, &WorkflowDialog::refreshButtons);
    connect(m_itemDone, &QPushButton::clicked, this, &WorkflowDialog::markDone);
    return m_roadmap;
}

void WorkflowDialog::loadSections(int offset) {
    m_records->call(QStringLiteral("roadmap_query"),
                    {{QStringLiteral("mode"), QStringLiteral("section_index")},
                     {QStringLiteral("limit"), kPageSize}, {QStringLiteral("offset"), offset}},
                    [this, offset](const QJsonObject &reply) {
        if (const QString why = McpdRunner::problem(reply); !why.isEmpty()) {
            m_roadmap->setEnabled(false);
            m_itemSaid->setText(tr("The roadmap could not be read: %1").arg(why));
            return;
        }
        for (const QJsonValue v : reply.value(QStringLiteral("sections")).toArray())
            m_itemSection->addItem(v[QStringLiteral("headline")].toString(), v[QStringLiteral("slug")].toString());
        if (offset == 0) clearChoice(m_itemSection);
        if (reply.contains(QStringLiteral("next_offset")))
            loadSections(reply.value(QStringLiteral("next_offset")).toInt());
    });
}

void WorkflowDialog::loadOpenItems(int offset) {
    if (offset == 0) {
        m_openItems->clear();
        ++m_openItemsLoad;
    }
    m_records->call(QStringLiteral("roadmap_query"),
                    {{QStringLiteral("status"), QStringLiteral("active")},
                     {QStringLiteral("limit"), kPageSize}, {QStringLiteral("offset"), offset}},
                    [this, offset, load = m_openItemsLoad](const QJsonObject &reply) {
        if (load != m_openItemsLoad) return;   // the list was started afresh since
        if (const QString why = McpdRunner::problem(reply); !why.isEmpty()) {
            m_doneSaid->setText(tr("The list of open items is not whole: %1").arg(why));
            return;
        }
        for (const QJsonValue v : reply.value(QStringLiteral("bullets")).toArray()) {
            const QString id = v[QStringLiteral("id")].toString();
            m_openItems->addItem(id + QStringLiteral("  ") + v[QStringLiteral("headline_oneline")].toString(), id);
        }
        if (offset == 0) clearChoice(m_openItems);
        if (reply.contains(QStringLiteral("next_offset")))
            loadOpenItems(reply.value(QStringLiteral("next_offset")).toInt());
    });
}

void WorkflowDialog::addItem() {
    const QList<QWidget *> fields{m_itemTitle, m_itemPlain, m_itemKind, m_itemSection};
    lock(fields, true);
    m_itemSaid->setText(tr("Adding..."));
    m_records->call(QStringLiteral("roadmap_log"),
                    {{QStringLiteral("op"), QStringLiteral("append")},
                     {QStringLiteral("headline"), m_itemTitle->text().trimmed()},
                     {QStringLiteral("layman"), m_itemPlain->text().trimmed()},
                     {QStringLiteral("kind"), m_itemKind->currentData().toString()},
                     {QStringLiteral("section"), m_itemSection->itemData(chosenRow(m_itemSection)).toString()},
                     {QStringLiteral("status"), QStringLiteral("planned")},
                     {QStringLiteral("source"),
                      QStringLiteral("user-request-") + QDate::currentDate().toString(Qt::ISODate)}},
                    [this, fields](const QJsonObject &reply) {
        lock(fields, false);
        if (const QString why = McpdRunner::problem(reply); !why.isEmpty()) {
            m_itemSaid->setText(tr("Not added: %1").arg(why));
            return;
        }
        const QString id = reply.value(QStringLiteral("id")).toString();
        QGuiApplication::clipboard()->setText(id);
        m_itemSaid->setText(tr("Added as %1. The number is on the clipboard.").arg(id));
        m_itemTitle->clear();
        m_itemPlain->clear();
        m_itemTitle->setFocus();
        loadOpenItems();
    });
}

void WorkflowDialog::markDone() {
    const QString id = m_openItems->itemData(chosenRow(m_openItems)).toString();
    lock({m_openItems}, true);
    m_doneSaid->setText(tr("Saving..."));
    m_records->call(QStringLiteral("roadmap_log"),
                    {{QStringLiteral("op"), QStringLiteral("flip")}, {QStringLiteral("id"), id},
                     {QStringLiteral("to_status"), QStringLiteral("shipped")}},
                    [this, id](const QJsonObject &reply) {
        lock({m_openItems}, false);
        if (const QString why = McpdRunner::problem(reply); !why.isEmpty()) {
            m_doneSaid->setText(tr("Not changed: %1").arg(why));
            return;
        }
        m_doneSaid->setText(tr("%1 is marked done.").arg(id));
        loadOpenItems();
    });
}

// ---- Changelog ------------------------------------------------------------

QGroupBox *WorkflowDialog::changelogBox() {
    auto *box = new QGroupBox(tr("Changelog"), this);
    auto *form = new QFormLayout(box);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_lineKind = new QComboBox(box);
    m_lineKind->setObjectName(QStringLiteral("workflowLineKind"));
    // The data is the heading in the file, which is English in every language.
    m_lineKind->addItem(tr("Added"), QStringLiteral("Added"));
    m_lineKind->addItem(tr("Changed"), QStringLiteral("Changed"));
    m_lineKind->addItem(tr("Fixed"), QStringLiteral("Fixed"));
    m_lineKind->addItem(tr("Removed"), QStringLiteral("Removed"));
    m_lineKind->addItem(tr("Security"), QStringLiteral("Security"));
    form->addRow(tr("&Under"), m_lineKind);
    m_lineText = new QLineEdit(box);
    m_lineText->setObjectName(QStringLiteral("workflowLineText"));
    m_lineText->setPlaceholderText(tr("What someone can now do, or what now works"));
    form->addRow(tr("&What changed"), m_lineText);
    m_lineAdd = new QPushButton(tr("Add &Line"), box);
    m_lineAdd->setObjectName(QStringLiteral("workflowLineAdd"));
    m_lineAdd->setEnabled(false);
    form->addRow(QString(), m_lineAdd);
    m_lineSaid = saying(box, QStringLiteral("workflowLineSaid"));
    form->addRow(QString(), m_lineSaid);
    connect(m_lineText, &QLineEdit::textChanged, this, &WorkflowDialog::refreshButtons);
    connect(m_lineAdd, &QPushButton::clicked, this, &WorkflowDialog::addLine);
    return box;
}

void WorkflowDialog::addLine() {
    const QList<QWidget *> fields{m_lineKind, m_lineText};
    lock(fields, true);
    m_lineSaid->setText(tr("Adding..."));
    m_records->call(QStringLiteral("changelog_log"),
                    {{QStringLiteral("op"), QStringLiteral("add")},
                     {QStringLiteral("category"), m_lineKind->currentData().toString()},
                     {QStringLiteral("summary"), m_lineText->text().trimmed()}},
                    [this, fields](const QJsonObject &reply) {
        lock(fields, false);
        if (const QString why = McpdRunner::problem(reply); !why.isEmpty()) {
            m_lineSaid->setText(tr("Not added: %1").arg(why));
            return;
        }
        m_lineSaid->setText(tr("Added to %1.").arg(reply.value(QStringLiteral("file")).toString()));
        m_lineText->clear();
        m_lineText->setFocus();
    });
}

// ---- Version --------------------------------------------------------------

QGroupBox *WorkflowDialog::versionBox() {
    auto *box = new QGroupBox(tr("Version number"), this);
    auto *form = new QFormLayout(box);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_version = new QLineEdit(box);
    m_version->setObjectName(QStringLiteral("workflowVersion"));
    m_version->setPlaceholderText(QStringLiteral("1.2.3"));
    form->addRow(tr("New &version"), m_version);
    m_versionSet = new QPushButton(tr("Change It Everywhere"), box);
    m_versionSet->setObjectName(QStringLiteral("workflowVersionSet"));
    m_versionSet->setToolTip(tr("Changes every file the project's .claude/bump.json lists, or none. Commits nothing."));
    m_versionSet->setEnabled(false);
    form->addRow(QString(), m_versionSet);
    m_versionSaid = saying(box, QStringLiteral("workflowVersionSaid"));
    form->addRow(QString(), m_versionSaid);
    connect(m_version, &QLineEdit::textChanged, this, &WorkflowDialog::refreshButtons);
    connect(m_versionSet, &QPushButton::clicked, this, &WorkflowDialog::changeVersion);
    return box;
}

void WorkflowDialog::changeVersion() {
    lock({m_version}, true);
    m_versionSaid->setText(tr("Changing..."));
    m_records->call(QStringLiteral("version_bump"), {{QStringLiteral("version"), m_version->text().trimmed()}},
                    [this](const QJsonObject &reply) {
        lock({m_version}, false);
        if (const QString why = McpdRunner::problem(reply); !why.isEmpty()) {
            // Files that could not be put back do hold the new number.
            QStringList lines{(reply.contains(QStringLiteral("left_changed")) ? tr("Only partly changed: %1")
                                                                              : tr("Not changed: %1")).arg(why)};
            for (const QJsonValue v : reply.value(QStringLiteral("findings")).toArray())
                lines << QStringLiteral("%1: %2").arg(v[QStringLiteral("file")].toString(),
                                                      v[QStringLiteral("message")].toString());
            m_versionSaid->setText(lines.join(QLatin1Char('\n')));
            return;
        }
        const QJsonArray files = reply.value(QStringLiteral("files")).toArray();
        QStringList lines{tr("Changed from %1 to %2 in %n file(s). Nothing is committed yet.", nullptr, int(files.size()))
                              .arg(reply.value(QStringLiteral("from")).toString(),
                                   reply.value(QStringLiteral("to")).toString())};
        const QJsonArray todos = reply.value(QStringLiteral("todos")).toArray();
        if (!todos.isEmpty()) lines << tr("The project's own list of what is left to do:");
        for (const QJsonValue v : todos) lines << QStringLiteral("• ") + v.toString();
        m_versionSaid->setText(lines.join(QLatin1Char('\n')));
        m_version->clear();
    });
}
