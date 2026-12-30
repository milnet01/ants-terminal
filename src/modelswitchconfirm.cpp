// See modelswitchconfirm.h.
#include "modelswitchconfirm.h"

namespace ModelSwitchConfirm {

bool switchConfirmVisible(const QString &recentOutput) {
    // Title + at least one option line. The title alone is specific, but
    // pairing it with an option keeps a stray mention of the phrase in
    // scrollback prose (or this very source quoted in a transcript) from
    // tripping a false confirm. Strings verified against live CC 2026-06-01.
    const bool title  = recentOutput.contains(
        QStringLiteral("Switch model?"), Qt::CaseInsensitive);
    const bool option = recentOutput.contains(
            QStringLiteral("Yes, switch to"), Qt::CaseInsensitive)
        || recentOutput.contains(
            QStringLiteral("No, go back"), Qt::CaseInsensitive);
    return title && option;
}

bool shouldAutoConfirmUnarmedSwitch(bool dialogVisible,
                                    bool handshakeInFlight,
                                    bool alreadyConfirmed,
                                    bool claudeRunning,
                                    bool permissionPending,
                                    bool userTypedModel) {
    // A chip click's handshake already polls and confirms its own dialog —
    // never double-press over it.
    // ANTS-6433 — the dialog's words alone prove nothing; ENTER goes to Claude
    // Code only, and never onto a pending permission prompt.
    // ANTS-6437 — and only just after the user asked for the switch.
    return dialogVisible && !handshakeInFlight && !alreadyConfirmed
        && claudeRunning && !permissionPending && userTypedModel;
}

bool shouldArmUnarmedPoll(bool dialogVisible,
                          bool alreadyConfirmed,
                          bool handshakeInFlight,
                          bool userTypedModel) {
    return !dialogVisible && !alreadyConfirmed && !handshakeInFlight
        && userTypedModel;
}

bool modelCommandRecent(qint64 stampMs, qint64 nowMs) {
    return stampMs >= 0 && nowMs >= stampMs
        && nowMs - stampMs <= kUserModelCommandWindowMs;
}

}  // namespace ModelSwitchConfirm
