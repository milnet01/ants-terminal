// The gate rules for confirming Claude Code's "Switch model?" dialog. Pure, so
// each is table-testable without a live terminal. The controller that polls
// the terminal and presses ENTER is claudestatuswidgets_modelswitch.cpp.
#pragma once

#include <QString>
#include <QtGlobal>

namespace ModelSwitchConfirm {

// ANTS-1920 — true when `recentOutput` (a tail of the terminal grid, e.g.
// TerminalWidget::recentOutput) shows Claude Code's "Switch model?" confirmation
// dialog awaiting a keypress. The status bar polls this after sending
// `/model <tier>\r` and presses ENTER (confirming the pre-highlighted "Yes" row)
// ONLY once the dialog is actually visible; a blind timer could fire the
// confirm before the prompt rendered, stranding `/model` in the composer.
//
// Signature verified against a live CC session (2026-06-01): the dialog renders
// the title "Switch model?" plus numbered options "❯ 1. Yes, switch to <Model>"
// / "2. No, go back". Detection requires the title AND at least one option line
// so a bare mention of the phrase in scrollback prose cannot trip it. Match is
// case-insensitive; the strings are stable English (no documented localisation
// today — revisit if CC translates its TUI).
bool switchConfirmVisible(const QString &recentOutput);

// ANTS-1951 — gate for auto-confirming a "Switch model?" dialog that Ants did
// NOT initiate (the user typed /model directly). Returns true only when the
// dialog is visible, no Ants-initiated handshake is already polling for this
// dialog (handshakeInFlight — that path confirms it), and we have not already
// pressed ENTER for the current dialog instance (alreadyConfirmed latch,
// cleared by the caller when the dialog clears).
// ANTS-6433 — also only when Claude Code runs in the tab (claudeRunning) and no
// permission prompt is pending (permissionPending): any output can show the
// dialog's words, and ENTER on a permission prompt approves the command.
// ANTS-6437 — and only when the user submitted a `/model` line in that tab
// within kUserModelCommandWindowMs (userTypedModel), so output alone never
// gets ENTER pressed into the composer.
bool shouldAutoConfirmUnarmedSwitch(bool dialogVisible,
                                    bool handshakeInFlight,
                                    bool alreadyConfirmed,
                                    bool claudeRunning,
                                    bool permissionPending,
                                    bool userTypedModel);

// ANTS-4944 — whether the 2 s tick arms the short poll burst that watches for
// a dialog the user raised. Only when none is on screen or already confirmed,
// no Ants handshake owns it, and the user just typed `/model` (userTypedModel).
// A confirm needs that stamp anyway. Arming on every tick polled the focused
// terminal eight times a second, indefinitely.
bool shouldArmUnarmedPoll(bool dialogVisible,
                          bool alreadyConfirmed,
                          bool handshakeInFlight,
                          bool userTypedModel);

// ANTS-6437 — how long after the user submits `/model` a "Switch model?"
// dialog may be auto-confirmed. The dialog renders within about a second.
constexpr qint64 kUserModelCommandWindowMs = 10'000;   // 10 s

// ANTS-6437 — true when `stampMs` (a tab's last submitted `/model`, -1 for
// none) is no older than kUserModelCommandWindowMs at `nowMs`.
bool modelCommandRecent(qint64 stampMs, qint64 nowMs);

}  // namespace ModelSwitchConfirm
