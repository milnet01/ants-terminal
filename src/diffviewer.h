// diffviewer — Review Changes dialog (ANTS-1145, 0.7.73).
//
// The dialog runs async git probes on a supplied working directory, renders
// coloured HTML, owns its own DirTreeWatcher (raw inotify, ANTS-3509, which
// debounces) for live updates across git operations, preserves scroll position
// across refreshes, and offers a Copy-Diff payload of the git output.
//
// The dialog is parented to `parent` with WA_DeleteOnClose, so it
// destroys itself on close. The caller wires its own destroyed()
// connection if it needs to react to close (e.g. to re-enable a
// "Review Changes" button or refresh that button's enabled state).

#pragma once

#include <QList>
#include <QString>

#include <functional>

class Config;
class QDialog;
class QWidget;
namespace diffcomments { struct Comment; }

namespace diffviewer {

// Build and show the Review Changes dialog for `cwd`. Returns the
// dialog so the caller can connect to its destroyed() signal for
// post-close work. The dialog handles its own lifetime via
// WA_DeleteOnClose. `roadmapPath` is the project's roadmap file, which
// names the "Work in progress" lines (ANTS-6806); empty shows none.
// `giveToClaude` enables comments and returns an empty string on delivery
// or the reason the comments were not given. Each round asks `currentTranscript`
// for the tab's chat path, empty when there is none. The window's `config`
// remembers the grouping when supplied. `goBack` opens Go Back to Before a
// Step (ANTS-5171); without it there is no button for that.
QDialog *show(QWidget *parent,
              const QString &cwd,
              const QString &themeName,
              const QString &roadmapPath = QString(),
              std::function<QString(const QList<diffcomments::Comment> &)> giveToClaude = {},
              std::function<QString()> currentTranscript = {},
              Config *config = nullptr,
              std::function<void()> goBack = {});

// ANTS-7882 — show one commit of the repository at `cwd`: its message, the
// files it changed and its diff. The caller has checked that `commit` exists.
QDialog *showCommit(QWidget *parent,
                    const QString &cwd,
                    const QString &commit,
                    const QString &themeName);

}  // namespace diffviewer
