// The command text shown in the header that stays at the top while its output
// scrolls.

#pragma once

#include <QChar>
#include <QString>

#include <functional>

// ANTS-5027 — the command text the sticky header shows for an OSC 133
// prompt region spanning [startLine, endLine]: each line trimmed, joined
// by one space, trimmed, then cut to maxChars with an ellipsis. lineAt
// returns one global line's text. Empty result: draw no header.
//
// Program output places the region's end marker, so the span can reach
// the whole scrollback. Reading stops once the text is past what the
// header can show; every line adds at least its separator, so that also
// bounds how many lines are read.
inline QString stickyCommandText(int startLine, int endLine, int maxChars,
                                 const std::function<QString(int)> &lineAt) {
    // No room in the header (a pane narrower than its padding): nothing is
    // shown, so nothing is read. Unbounded here, the loop read the whole
    // region — up to the whole scrollback — on every paint.
    if (maxChars <= 0) return {};
    QString cmdText;
    for (int gl = startLine; gl <= endLine; ++gl) {
        cmdText += lineAt(gl).trimmed();
        if (gl < endLine) cmdText += QLatin1Char(' ');
        // + 1 for the trailing separator the trim below removes: stopping
        // at > maxChars could leave maxChars characters plus that space,
        // which trims to fit and loses the ellipsis for the lines unread.
        if (cmdText.length() > maxChars + 1) break;
    }
    cmdText = cmdText.trimmed();
    if (cmdText.length() > maxChars)
        cmdText = cmdText.left(maxChars - 1) + QChar(0x2026);  // ellipsis
    return cmdText;
}
