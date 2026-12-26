// Whole-file reads, writes and substring checks the feature tests share.
// slurpFile itself lives in srcgrep.h; these adapt it to Qt's types.

#pragma once

#include "srcgrep.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <string>

namespace ants_test {

inline std::string slurpFile(const QString &path) {
    return slurpFile(path.toStdString());
}

// The file's bytes, or an empty array when it cannot be opened.
inline QByteArray slurpBytes(const QString &path) {
    return QByteArray::fromStdString(slurpFile(path));
}

// The file read as UTF-8, or an empty string when it cannot be opened.
inline QString slurpQString(const QString &path) {
    return QString::fromStdString(slurpFile(path));
}

inline bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

// Replaces the file with `body`, creating its folder. False when any part fails.
inline bool writeFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return f.write(body) == body.size() && f.flush();
}

inline bool writeFile(const QString &path, const QString &body) {
    return writeFile(path, body.toUtf8());
}

inline bool writeFile(const QString &path, const char *body) {
    return writeFile(path, QByteArray(body));
}

}  // namespace ants_test
