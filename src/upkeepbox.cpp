// ANTS-1108 — see upkeepbox.h.

#include "upkeepbox.h"

#include "mcpdrunner.h"

#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>

namespace {

constexpr int kPageSize = 200;

// "workflow_window" → "WorkflowWindow", "ANTS-1108-x" → "ANTS1108X".
QString asName(const QString &words) {
    static const QRegularExpression gap(QStringLiteral("[^A-Za-z0-9]+"));
    QString name;
    for (const QString &word : words.split(gap, Qt::SkipEmptyParts)) name += word.at(0).toUpper() + word.mid(1);
    return name.isEmpty() || name.at(0).isDigit() ? QStringLiteral("Spec") + name : name;
}

}  // namespace

QString UpkeepBox::testStarter(const QString &specPath, const QJsonArray &invariants, Language language) {
    const bool cpp = language == Language::Cpp;
    const QString mark = cpp ? QStringLiteral("//") : QStringLiteral("#");
    const QFileInfo spec(specPath);
    // A feature test's contract is <feature>/spec.md.
    const QString suite = asName(spec.completeBaseName() == QLatin1String("spec") ? spec.dir().dirName()
                                                                                 : spec.completeBaseName());
    QStringList out{QStringLiteral("%1 Contract: %2").arg(mark, specPath),
                    cpp ? QStringLiteral("#include <gtest/gtest.h>") : QStringLiteral("import pytest")};
    QSet<QString> names;
    for (const QJsonValue v : invariants) {
        const QString id = v[QStringLiteral("id")].toString();
        out << QString() << QStringLiteral("%1 %2").arg(mark, id);
        for (const QString &line : v[QStringLiteral("body")].toString().split(QLatin1Char('\n'))) {
            // A backslash at the end would carry a C++ comment into the code.
            const QString text = line.trimmed();
            out << QStringLiteral("%1 %2%3").arg(mark, text, text.endsWith(QLatin1Char('\\')) ? QStringLiteral(".") : QString());
        }
        QString name = cpp ? asName(id.toLower()) : QString(id).toLower().replace(QRegularExpression(QStringLiteral("[^a-z0-9]+")), QStringLiteral("_"));
        while (names.contains(name)) name += QStringLiteral("_again");   // two cases of one name do not build
        names.insert(name);
        out << (cpp ? QStringLiteral("TEST(%1, %2) {\n    GTEST_SKIP() << \"not written yet\";\n}").arg(suite, name)
                    : QStringLiteral("def test_%1():\n    pytest.skip(\"not written yet\")").arg(name));
    }
    return out.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

UpkeepBox::UpkeepBox(const QString &mcpd, const QString &root, QWidget *parent)
    : QGroupBox(tr("Leftovers and tests"), parent), m_root(root), m_runner(new McpdRunner(mcpd, root, this)) {
    auto *form = new QFormLayout(this);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_look = new QPushButton(tr("Look &for Leftovers"), this);
    m_look->setObjectName(QStringLiteral("workflowLook"));
    m_look->setToolTip(tr("Finds open roadmap items that a commit names, and comments that name something that is gone."));
    form->addRow(QString(), m_look);

    m_spec = new QLineEdit(this);
    m_spec->setObjectName(QStringLiteral("workflowSpec"));
    m_spec->setPlaceholderText(QStringLiteral("docs/specs/..."));
    auto *browseButton = new QPushButton(tr("Browse..."), this);
    auto *specRow = new QHBoxLayout;
    specRow->addWidget(m_spec, 1);
    specRow->addWidget(browseButton);
    form->addRow(tr("Spec"), specRow);
    m_language = new QComboBox(this);
    m_language->setObjectName(QStringLiteral("workflowTestLanguage"));
    m_language->addItem(tr("C++ (GoogleTest)"), int(Language::Cpp));
    m_language->addItem(tr("Python (pytest)"), int(Language::Python));
    form->addRow(tr("&Test language"), m_language);
    m_start = new QPushButton(tr("Cop&y a Test Starter"), this);
    m_start->setObjectName(QStringLiteral("workflowTestStart"));
    m_start->setToolTip(tr("Makes one empty test for each rule in the spec, and puts them on the clipboard."));
    form->addRow(QString(), m_start);

    m_said = new QLabel(this);
    m_said->setObjectName(QStringLiteral("workflowUpkeepSaid"));
    m_said->setWordWrap(true);
    m_said->setTextFormat(Qt::PlainText);
    form->addRow(QString(), m_said);
    m_output = new QPlainTextEdit(this);
    m_output->setObjectName(QStringLiteral("workflowUpkeepOutput"));
    m_output->setReadOnly(true);
    m_output->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_output->setMinimumHeight(180);
    m_output->hide();
    form->addRow(m_output);

    connect(m_look, &QPushButton::clicked, this, &UpkeepBox::look);
    connect(browseButton, &QPushButton::clicked, this, &UpkeepBox::browse);
    connect(m_spec, &QLineEdit::textChanged, this, [this] { setBusy(m_busy, m_said->text()); });
    connect(m_start, &QPushButton::clicked, this, &UpkeepBox::startTest);
    setBusy(false, QString());
}

UpkeepBox::~UpkeepBox() { m_runner->stop(); }

void UpkeepBox::setBusy(bool busy, const QString &said) {
    m_busy = busy;
    m_look->setEnabled(!busy);
    m_start->setEnabled(!busy && !m_spec->text().trimmed().isEmpty());
    m_said->setText(said);
}

void UpkeepBox::show(const QString &text, const QString &said) {
    m_output->setPlainText(text);
    m_output->setVisible(!text.isEmpty());
    setBusy(false, said);
}

void UpkeepBox::look() {
    m_open.clear();
    m_found.clear();
    m_failed.clear();
    setBusy(true, tr("Looking..."));
    m_runner->call(QStringLiteral("roadmap_query"), {{QStringLiteral("mode"), QStringLiteral("ledger")}},
                   [this](const QJsonObject &reply) {
        if (const QString why = McpdRunner::problem(reply); !why.isEmpty()) {
            m_failed << tr("The commits were not compared with the roadmap: %1").arg(why);
            return findDeadComments();
        }
        // ok:true, though git was not read, or not to the end.
        if (const QString why = reply.value(QStringLiteral("commits_skipped")).toString(); !why.isEmpty())
            m_failed << tr("The commits were not compared with the roadmap: %1").arg(why);
        else if (reply.value(QStringLiteral("commits_truncated")).toBool())
            m_failed << tr("Only the newest %1 commits were compared with the roadmap.")
                            .arg(reply.value(QStringLiteral("commits_checked")).toInt());
        QSet<QString> named;
        for (const QJsonValue v : reply.value(QStringLiteral("cited_ids")).toArray())
            named.insert(v[QStringLiteral("id")].toString());
        findOpenItems(named, reply.value(QStringLiteral("range")).toString(), 0);
    });
}

void UpkeepBox::findOpenItems(const QSet<QString> &named, const QString &range, int offset) {
    if (named.isEmpty()) return findDeadComments();
    m_runner->call(QStringLiteral("roadmap_query"),
                   {{QStringLiteral("status"), QStringLiteral("active")},
                    {QStringLiteral("limit"), kPageSize}, {QStringLiteral("offset"), offset}},
                   [this, named, range](const QJsonObject &reply) {
        if (const QString why = McpdRunner::problem(reply); !why.isEmpty())
            m_failed << tr("The list of open items is not whole: %1").arg(why);
        for (const QJsonValue v : reply.value(QStringLiteral("bullets")).toArray())
            if (const QString id = v[QStringLiteral("id")].toString(); named.contains(id))
                m_open << id + QStringLiteral("  ") + v[QStringLiteral("headline_oneline")].toString();
        if (reply.contains(QStringLiteral("next_offset")))
            return findOpenItems(named, range, reply.value(QStringLiteral("next_offset")).toInt());
        if (!m_open.isEmpty())
            m_found << tr("Still open, though a commit names them (%1). Is any of them done?").arg(range)
                           + QLatin1Char('\n') + m_open.join(QLatin1Char('\n'));
        findDeadComments();
    });
}

void UpkeepBox::findDeadComments() {
    m_runner->call(QStringLiteral("comment_claims"), {{QStringLiteral("limit"), kPageSize}},
                   [this](const QJsonObject &reply) {
        if (const QString why = McpdRunner::problem(reply); !why.isEmpty())
            m_failed << tr("The comments were not read: %1").arg(why);
        const QJsonValue scanned = reply.value(QStringLiteral("scanned"));
        if (scanned[QStringLiteral("truncated")].toBool() || scanned[QStringLiteral("symbols_unchecked")].toInt() > 0
            || scanned[QStringLiteral("paths_unchecked")].toInt() > 0)
            m_failed << tr("The project is too big for every comment to be checked.");
        QStringList lines;
        for (const QJsonValue v : reply.value(QStringLiteral("findings")).toArray())
            lines << QStringLiteral("%1:%2  %3 (%4)").arg(v[QStringLiteral("file")].toString())
                         .arg(v[QStringLiteral("line")].toInt())
                         .arg(v[QStringLiteral("quote")].toString(), v[QStringLiteral("why")].toString());
        const int more = scanned[QStringLiteral("findings_total")].toInt() - int(lines.size());
        if (more > 0) lines << tr("and %n more", nullptr, more);
        if (!lines.isEmpty())
            m_found << tr("Comments that name something that is not there:") + QLatin1Char('\n') + lines.join(QLatin1Char('\n'));
        QString said = m_found.isEmpty() ? (m_failed.isEmpty() ? tr("Nothing is left over.") : QString())
                                         : tr("Something is left over.");
        if (!m_failed.isEmpty()) said = (QStringList{said} + m_failed).join(QLatin1Char('\n')).trimmed();
        show(m_found.join(QStringLiteral("\n\n")), said);
    });
}

void UpkeepBox::browse() {
    auto *pick = new QFileDialog(this, tr("Choose a spec"), m_root, tr("Specs (*.md)"));
    pick->setAttribute(Qt::WA_DeleteOnClose);
    pick->setFileMode(QFileDialog::ExistingFile);
    connect(pick, &QFileDialog::fileSelected, this, [this](const QString &file) {
        const QString inside = QDir(m_root).relativeFilePath(file);
        m_spec->setText(inside.startsWith(QLatin1String("../")) ? file : inside);
    });
    pick->open();
}

void UpkeepBox::startTest() {
    const QString path = m_spec->text().trimmed();
    const auto language = Language(m_language->currentData().toInt());
    setBusy(true, tr("Reading the spec..."));
    m_runner->call(QStringLiteral("spec_query"), {{QStringLiteral("path"), path}},
                   [this, path, language](const QJsonObject &reply) {
        if (const QString why = McpdRunner::problem(reply); !why.isEmpty())
            return show(QString(), tr("No tests were started: %1").arg(why));
        QJsonArray invariants;
        for (const QJsonValue v : reply.value(QStringLiteral("invariants")).toArray()) {
            // How a spec marks a rule that no longer holds here.
            const QString body = v[QStringLiteral("body")].toString();
            if (!body.startsWith(QLatin1String("*withdrawn")) && !body.startsWith(QLatin1String("*moved to")))
                invariants.append(v);
        }
        if (invariants.isEmpty())
            return show(QString(), tr("No tests were started: the spec lists no rules numbered INV-1, INV-2 and so on."));
        const QString text = testStarter(path, invariants, language);
        QGuiApplication::clipboard()->setText(text);
        QString said = tr("%n empty test(s) are on the clipboard. Paste them into a new file; each is skipped until it is "
                          "written.", nullptr, int(invariants.size()));
        if (const int more = reply.value(QStringLiteral("possible_untabled_invariants")).toInt(); more > 0)
            said += QLatin1Char('\n') + tr("The spec also mentions %n rule number(s) outside its list; those got no test.",
                                           nullptr, more);
        show(text, said);
    });
}
