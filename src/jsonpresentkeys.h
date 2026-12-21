// ANTS-7435 — one copy of "copy the named keys that are present".
//
// A key absent from `from` stays absent in `to`; a present JSON null is
// copied, so a caller can tell "not sent" from "sent as null".

#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <initializer_list>

namespace ants {

// Copies each of `keys` that `from` holds into `to`, replacing any value there.
inline void copyPresentKeys(const QJsonObject &from, QJsonObject &to, const QStringList &keys) {
    for (const QString &key : keys)
        if (from.contains(key)) to[key] = from.value(key);
}

// The same for a list of string literals.
inline void copyPresentKeys(const QJsonObject &from, QJsonObject &to,
                            std::initializer_list<const char *> keys) {
    for (const char *name : keys) {
        const QString key = QString::fromLatin1(name);
        if (from.contains(key)) to[key] = from.value(key);
    }
}

// A new object holding only the `keys` that `from` holds.
inline QJsonObject pickPresentKeys(const QJsonObject &from,
                                   std::initializer_list<const char *> keys) {
    QJsonObject picked;
    copyPresentKeys(from, picked, keys);
    return picked;
}

} // namespace ants
