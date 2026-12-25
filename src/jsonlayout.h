#pragma once

// ANTS-5561 — writes a changed JSON object over the text it was read from,
// keeping the layout. ~/.claude/settings.json is often kept in version
// control, and Qt's own writer sorts every key and re-indents the file.

#include <QByteArray>
#include <QJsonObject>

namespace JsonLayout {

// The bytes to write for `root`, where `original` is the file as read: a value
// that did not change keeps its bytes, and an object keeps its key order.
// Indented from scratch when `original` is no JSON object with members, or
// writes a key twice.
QByteArray write(const QByteArray &original, const QJsonObject &root);

}  // namespace JsonLayout
