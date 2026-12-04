// VerifyTrust::ModalClient implementation. See verifytrustmodal.h +
// docs/specs/ANTS-1337-first-run-trust-gate-ants.md § 4.3.

#include "verifytrustmodal.h"

#include "guithread.h"
#include "verifyengine.h"
#include "utf8cut.h"

#include <QCheckBox>
#include <QEvent>
#include <QMessageBox>
#include <QPushButton>
#include <QString>
#include <QStringList>

namespace VerifyTrust {

namespace {

// ANTS-5479 — a button's floor is its own size hint, so QMessageBox grows
// to fit the label instead of squeezing it.
void floorButton(QPushButton *b) {
    b->setMinimumWidth(b->sizeHint().width());
}

// Restores a button's floor after it changes parent. Qt 6.4 (CI's
// ubuntu-24.04) re-files "Show Details..." in showEvent, and the stylesheet's
// `QDialogButtonBox QPushButton { min-width }` resets its minimum on the way.
// The ParentChange arrives after that reset and before showEvent sizes the
// box.
class ButtonFloorFilter : public QObject {
public:
    using QObject::QObject;
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() == QEvent::ParentChange) {
            if (auto *b = qobject_cast<QPushButton *>(watched))
                floorButton(b);
        }
        return false;
    }
};

// First-gate command preview, capped at this many chars + ellipsis.
constexpr int kCommandPreviewChars = 200;

// Format a SHA-256 hex for human reading: first 12 hex chars +
// "…" + last 4. The full SHA is in the detailed text.
QString shortSha(const QString &fullHex) {
    if (fullHex.size() < 20) return fullHex;
    return fullHex.left(12) + QStringLiteral("…") + fullHex.right(4);
}

// The gates the engine would run, in its order. The prompt reads them
// through the engine's own parser, so the user is shown exactly the
// commands they are trusting.
QStringList gateNames(const QList<VerifyEngine::GateConfig> &gates) {
    QStringList names;
    for (const auto &g : gates) names << VerifyEngine::gateKey(g.name);
    return names;
}

// Writes each character that prints nothing — a control, a bidi override or
// other format character (CVE-2021-42574), a line separator — as <U+XXXX>,
// so the text the user trusts reads the same as the bytes that run.
// Newline and tab still lay the text out.
QString revealHidden(const QString &s) {
    QString out;
    out.reserve(s.size());
    for (qsizetype i = 0; i < s.size(); ++i) {
        char32_t cp = s.at(i).unicode();
        qsizetype len = 1;
        if (s.at(i).isHighSurrogate() && i + 1 < s.size() && s.at(i + 1).isLowSurrogate()) {
            cp = QChar::surrogateToUcs4(s.at(i), s.at(i + 1));
            len = 2;
        }
        const QChar::Category cat = QChar::category(cp);
        const bool hidden = (cat == QChar::Other_Control && cp != U'\n' && cp != U'\t')
                            || cat == QChar::Other_Format || cat == QChar::Other_Surrogate
                            || cat == QChar::Separator_Line
                            || cat == QChar::Separator_Paragraph;
        if (hidden) {
            out += QStringLiteral("<U+%1>").arg(
                QString::number(uint(cp), 16).toUpper().rightJustified(4, QLatin1Char('0')));
        } else {
            out += s.mid(i, len);
        }
        i += len - 1;
    }
    return out;
}

QString commandPreview(const QByteArray &configBytes) {
    // ANTS-1763 — this preview is the ONLY human-readable summary in the
    // trust prompt, so a misrepresentation is a trust-decision hazard.
    // Return the FIRST gate's command in the engine's gate order so the
    // "First command preview" matches what would actually run first.
    bool parseError = false;
    const auto gates = VerifyEngine::parseGateConfig(configBytes, &parseError);
    if (parseError) return QStringLiteral("(preview unavailable — malformed JSON)");
    if (gates.isEmpty()) return QStringLiteral("(no command field found)");
    QString preview = gates.first().command;
    if (preview.size() > kCommandPreviewChars) {
        // ANTS-6988 — never keep half of a surrogate pair at the cut.
        preview = Utf16Cut::prefix(preview, kCommandPreviewChars) + QStringLiteral("…");
    }
    return revealHidden(preview);
}

}  // namespace

ModalClient::ModalClient(QWidget *parent, const QString &trustFilePath)
    // An empty path means the default trust file.
    : FilePersistedTrustClient(trustFilePath),
      m_parent(parent) {}

Decision ModalClient::prompt(const QString &projectPath,
                             const QString &shaHex,
                             const QByteArray &configBytes) {
    // ANTS-5025 — verify_changes runs off the GUI thread (ANTS-2132), and a
    // widget may only be built and run there (ANTS-1337 INV-8). A refused
    // marshal means Ants is shutting down: nobody can answer, so Headless.
    const auto decision = ants::onGuiThread([&]() {
        return showPrompt(projectPath, shaHex, configBytes);
    });
    if (!decision) return {Outcome::Headless, shaHex};
    return *decision;
}

PromptControls buildPromptBox(QMessageBox &box,
                              const QString &projectPath,
                              const QString &shaHex,
                              const QByteArray &configBytes) {
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(QObject::tr("Trust .ants/verify.json?"));

    const QString shortHex = shortSha(shaHex);
    const QString preview  = commandPreview(configBytes);
    // ANTS-1337 § 4.3 — "Gates: N — name1, name2".
    bool parseError = false;
    const QStringList gates =
        gateNames(VerifyEngine::parseGateConfig(configBytes, &parseError));
    const QString gatesLine = gates.isEmpty()
        ? QStringLiteral("0")
        : QStringLiteral("%1 — %2").arg(gates.size())
              .arg(gates.join(QStringLiteral(", ")));

    box.setText(QObject::tr(
        "A Claude Code session in <code>%1</code> wants to run "
        "<b>verify_changes</b>, which executes commands defined in "
        "this repo's <code>.ants/verify.json</code>. The first time "
        "you trust a verify.json, Ants asks for confirmation."
    ).arg(projectPath.toHtmlEscaped()));

    box.setInformativeText(QObject::tr(
        "<b>Repo:</b> <code>%1</code><br>"
        "<b>SHA-256:</b> <code>%2</code><br>"
        "<b>Gates:</b> %3<br>"
        "<b>First command preview:</b><pre>%4</pre>"
    ).arg(projectPath.toHtmlEscaped(),
          shortHex,
          gatesLine,
          preview.toHtmlEscaped()));

    // ANTS-1808 — label this accurately: %2 is the entire .ants/verify.json
    // file (all gates), not just the first gate's command. The previous
    // "Full first-gate command" label was a trust-decision hazard — a user
    // reading it would not realise a multi-gate config's 2nd/3rd commands are
    // also shown (and will run). The informative text above shows the first
    // command preview; this detailed view shows the whole config.
    box.setDetailedText(QObject::tr(
        "Full SHA-256:\n%1\n\n"
        "Full config file (.ants/verify.json):\n%2"
    ).arg(shaHex, revealHidden(QString::fromUtf8(configBytes))));

    auto *bTrustSha  = box.addButton(QObject::tr("Trust this SHA"),
                                     QMessageBox::AcceptRole);
    auto *bTrustRepo = box.addButton(QObject::tr("Trust this repo"),
                                     QMessageBox::AcceptRole);
    auto *bDeny      = box.addButton(QObject::tr("Deny once"),
                                     QMessageBox::RejectRole);
    box.addButton(QObject::tr("Cancel"), QMessageBox::RejectRole);
    box.setDefaultButton(bDeny);
    // ANTS-1337 § 4.3 — the sub-option of "Trust this repo", default ON: a
    // changed verify.json asks again. The box owns the checkbox.
    auto *reprompt = new QCheckBox(QObject::tr(
        "Trust this repo: auto-re-prompt if the file changes"));
    reprompt->setChecked(true);
    box.setCheckBox(reprompt);
    // ANTS-5479 — QMessageBox caps its width and squeezed these buttons
    // below their labels. A floor per button makes the box grow instead.
    // Runs after setDetailedText, which adds the "Show Details..." button.
    auto *floors = new ButtonFloorFilter(&box);
    for (QPushButton *b : box.findChildren<QPushButton *>()) {
        floorButton(b);
        b->installEventFilter(floors);
    }
    return {bTrustSha, bTrustRepo, reprompt};
}

Decision ModalClient::showPrompt(const QString &projectPath,
                                 const QString &shaHex,
                                 const QByteArray &configBytes) {
    QMessageBox box(m_parent);
    const PromptControls c =
        buildPromptBox(box, projectPath, shaHex, configBytes);
    // exec(), unlike the non-modal dialogs aboutdialogs.cpp describes: the
    // verify_changes call waiting in prompt() needs the answer before it can
    // return, so the prompt must block. aboutdialogs.cpp warns that a modal
    // dialog's role buttons can lose clicks on KWin Wayland; whether this
    // one does is not yet confirmed on the real desktop (ANTS-6633).
    box.exec();
    auto *clicked = box.clickedButton();
    if (clicked == c.trustSha) {
        // Persist the SHA. addTrustedSha returns false on disk-write
        // failure — surface as Headless so the engine falls back to
        // auto-detect rather than running an untrusted config (the
        // user's intent was to trust, but persistence failed; safer
        // to defer than to honour without saving).
        if (!addTrustedSha(shaHex,
                QObject::tr("Trusted via modal on %1")
                    .arg(projectPath))) {
            return {Outcome::Headless, shaHex};
        }
        return {Outcome::Trusted, shaHex};
    }
    if (clicked == c.trustRepo) {
        if (!addTrustedRepo(projectPath, shaHex, c.reprompt->isChecked())) {
            return {Outcome::Headless, shaHex};
        }
        return {Outcome::Trusted, shaHex};
    }
    // Deny / Cancel / window-close — all fall back.
    return {Outcome::UntrustedFellBack, shaHex};
}

}  // namespace VerifyTrust
