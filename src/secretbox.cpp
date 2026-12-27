// ANTS-7223 — see secretbox.h.

#include "secretbox.h"

#include "dialogchrome.h"
#include "envsecret.h"

#include <QCheckBox>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include <utility>

namespace {

QLabel *textLabel(const QString &text, const char *name, QWidget *parent) {
    auto *label = new QLabel(parent);
    label->setObjectName(QLatin1String(name));
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setText(text);
    return label;
}

QPushButton *plainButton(const QString &text, const char *name, QWidget *parent) {
    auto *button = new QPushButton(text, parent);
    button->setObjectName(QLatin1String(name));
    button->setAutoDefault(false);   // Enter typed for another window presses nothing
    return button;
}

}  // namespace

SecretBox::SecretBox(Request request, bool replaces, QWidget *parent)
    : QDialog(parent), m_request(std::move(request)) {
    setWindowTitle(tr("Claude asks for a value"));
    setWindowFlag(Qt::WindowStaysOnTopHint);
    setAttribute(Qt::WA_ShowWithoutActivating);
    const auto chrome = DialogChrome::install(this, QString(), /*resizable=*/true,
                                              QStringLiteral("SecretBox"));
    setMinimumWidth(480);

    auto *all = new QVBoxLayout(chrome.contentArea);
    all->setContentsMargins(20, 16, 20, 16);
    all->setSpacing(10);
    buildFacts(all, replaces);

    m_value = new QLineEdit(chrome.contentArea);
    m_value->setObjectName(QStringLiteral("secretValue"));
    m_value->setAccessibleName(tr("Value of %1").arg(m_request.name));
    m_value->setPlaceholderText(tr("Click here, then type or paste the value"));
    m_value->setMaxLength(EnvSecret::kMaxValueChars);
    m_value->setEchoMode(QLineEdit::Password);
    // ANTS-1178 — an input method must not remember it.
    constexpr Qt::InputMethodHints kNeverLearn =
        Qt::ImhSensitiveData | Qt::ImhNoAutoUppercase | Qt::ImhNoPredictiveText;
    m_value->setInputMethodHints(kNeverLearn | Qt::ImhHiddenText);
    all->addWidget(m_value);

    auto *show = new QCheckBox(tr("Show"), chrome.contentArea);
    show->setObjectName(QStringLiteral("secretShow"));
    connect(show, &QCheckBox::toggled, m_value, [this](bool on) {
        m_value->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password);
        // Qt drops the hints with the mask.
        m_value->setInputMethodHints(m_value->inputMethodHints() | kNeverLearn);
    });
    all->addWidget(show);

    m_problem = textLabel({}, "secretProblem", chrome.contentArea);
    m_problem->hide();
    all->addWidget(m_problem);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    auto *notNow = plainButton(tr("Not now"), "secretNotNow", chrome.contentArea);
    m_save = plainButton(tr("Save"), "secretSave", chrome.contentArea);
    buttons->addWidget(notNow);
    buttons->addWidget(m_save);
    all->addLayout(buttons);
    connect(notNow, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_save, &QPushButton::clicked, this, &SecretBox::save);
    connect(m_value, &QLineEdit::textChanged, this, &SecretBox::showProblem);
    connect(m_value, &QLineEdit::returnPressed, this, [this] { m_save->click(); });
    showProblem();

    // The user may be typing in another window when this one opens, and a
    // desktop may hand it the keyboard all the same. The dialog itself takes
    // the opening focus, so those keys go nowhere.
    setFocusPolicy(Qt::StrongFocus);
    setFocus(Qt::OtherFocusReason);
    setTabOrder(this, m_value);   // before the title bar's buttons
}

void SecretBox::buildFacts(QVBoxLayout *into, bool replaces) {
    QWidget *const area = into->parentWidget();
    auto *heading = textLabel(tr("Claude is asking for %1").arg(m_request.name), "secretHeading", area);
    QFont bold = heading->font();
    bold.setBold(true);
    heading->setFont(bold);
    into->addWidget(heading);
    into->addWidget(textLabel(tr("Claude says: %1").arg(EnvSecret::oneLine(m_request.reason)),
                              "secretReason", area));
    into->addWidget(textLabel(
        tr("Project: %1 (%2)").arg(EnvSecret::oneLine(QDir(m_request.root).dirName()),
                                   EnvSecret::oneLine(m_request.root)), "secretProject", area));
    const QString file = EnvSecret::oneLine(m_request.file);
    into->addWidget(textLabel(replaces ? tr("Saved in %1, in place of the value already there.").arg(file)
                                       : tr("Saved in %1.").arg(file), "secretFile", area));
    into->addWidget(textLabel(
        tr("Claude is told the name, not the value. Commands Claude runs can use the value."),
        "secretNote", area));
}

void SecretBox::showProblem() {
    const QString why = EnvSecret::valueProblem(m_value->text());
    m_save->setEnabled(why.isEmpty());
    m_problem->setText(why);
    m_problem->setVisible(!why.isEmpty() && !m_value->text().isEmpty());
}

void SecretBox::save() {
    const EnvSecret::Result r =
        EnvSecret::store(m_request.root, m_request.file, m_request.name, m_value->text());
    // A failed save can leave the line in .gitignore, and the next one finds it.
    m_gitignoreAdded = m_gitignoreAdded || r.gitignoreAdded;
    m_answer.insert(QStringLiteral("gitignore_added"), m_gitignoreAdded);
    if (!r.code.isEmpty()) {
        m_answer.insert(QStringLiteral("last_error"), r.code);
        m_problem->setText(tr("Not saved: %1.").arg(EnvSecret::oneLine(r.error)));
        m_problem->show();
        return;
    }
    m_answer = QJsonObject{{QStringLiteral("status"), QStringLiteral("saved")},
                           {QStringLiteral("replaced"), r.replaced},
                           {QStringLiteral("gitignore_added"), m_gitignoreAdded}};
    m_value->clear();
    accept();
}
