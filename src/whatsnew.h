// ANTS-2171 — the What's New window: plain-language highlights of each release,
// opened once after an update and from Help → What's New.
//
// The text is assets/whats-new.md, built in. Contract:
// tests/features/whats_new/spec.md.
#pragma once

#include <QList>
#include <QString>

#include <functional>

class Config;
class QDialog;
class QWidget;

namespace WhatsNew {

struct Release {
    QString version;     // "0.7.118"
    QString highlights;  // its Markdown list
};

// The releases `text` describes, in its order. A heading that is no version
// (Unreleased), and a release with nothing under it, are left out.
QList<Release> parse(const QString &text);

// The built-in releases newer than `after` (empty: any) and no newer than
// `upTo`, newest first.
QList<Release> releases(const QString &after, const QString &upTo);

// Decides at start-up whether `running` is an update the user has not been
// told about, records it, and calls `show` with what is new. A first start
// shows nothing: the welcome window is for that. Call it before
// welcome::maybeAutoShow, which marks a first start as past.
void maybeAutoShow(Config &config, const QString &running,
                   const std::function<void(const QList<Release> &)> &show);

// The window, not yet shown, deleted when closed.
QDialog *createDialog(QWidget *parent, const QList<Release> &releases);

}  // namespace WhatsNew
