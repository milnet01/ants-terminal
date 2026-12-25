#include "jsonlayout.h"

#include <QByteArrayList>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <utility>

namespace JsonLayout {
namespace {

// The helpers below read only text Qt has already parsed.
struct JsonItem {
    QByteArray lead;   // the space before it, after '{', '[' or ','
    QByteArray head;   // an object member's key, ':' and space; else empty
    QByteArray value;
    QByteArray trail;  // the space before the ',' that follows
    QString key;
    qsizetype keyLen = 0;
};

qsizetype jsonSpaceEnd(const QByteArray &t, qsizetype i) {
    while (i < t.size() && (t.at(i) == ' ' || t.at(i) == '\t'
                            || t.at(i) == '\r' || t.at(i) == '\n'))
        ++i;
    return i;
}

// One past the value starting at `i`.
qsizetype jsonValueEnd(const QByteArray &t, qsizetype i) {
    int depth = 0;
    bool inString = false;
    for (; i < t.size(); ++i) {
        const char c = t.at(i);
        if (inString) {
            if (c == '\\') { ++i; continue; }
            if (c != '"') continue;
            inString = false;
            if (depth == 0) return i + 1;
        } else if (c == '"') {
            inString = true;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            if (depth == 0) return i;
            if (--depth == 0) return i + 1;
        } else if (depth == 0 && (c == ',' || jsonSpaceEnd(t, i) != i)) {
            return i;
        }
    }
    return i;
}

QByteArray compactJson(const QJsonValue &v) {
    const QByteArray wrapped =
        QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact);
    return wrapped.mid(1, wrapped.size() - 2);
}

// The items of an object's or array's text; `closing` gets the space before
// its closing bracket.
QList<JsonItem> jsonItems(const QByteArray &t, QByteArray &closing) {
    QList<JsonItem> items;
    const bool object = t.startsWith('{');
    qsizetype i = 1;
    for (qsizetype at = jsonSpaceEnd(t, i); at < t.size() - 1; at = jsonSpaceEnd(t, i)) {
        JsonItem item;
        item.lead = t.mid(i, at - i);
        qsizetype from = at;
        if (object) {
            const qsizetype keyEnd = jsonValueEnd(t, at);
            from = jsonSpaceEnd(t, jsonSpaceEnd(t, keyEnd) + 1);
            item.head = t.mid(at, from - at);
            item.keyLen = keyEnd - at;
            item.key = QJsonDocument::fromJson('[' + t.mid(at, item.keyLen) + ']')
                           .array().at(0).toString();
        }
        const qsizetype end = jsonValueEnd(t, from);
        item.value = t.mid(from, end - from);
        const qsizetype next = jsonSpaceEnd(t, end);
        const bool last = t.at(next) != ',';
        (last ? closing : item.trail) = t.mid(end, next - end);
        items << item;
        if (last) break;
        i = next + 1;
    }
    return items;
}

// Does an object anywhere in `t` write a key twice? Qt keeps the last one, so
// the text and the parsed value would no longer match item for item.
bool repeatsKey(const QByteArray &t) {
    if (!t.startsWith('{') && !t.startsWith('[')) return false;
    QByteArray closing;
    QStringList seen;
    for (const JsonItem &item : jsonItems(t, closing)) {
        if (t.startsWith('{') && seen.contains(item.key)) return true;
        seen << item.key;
        if (repeatsKey(item.value)) return true;
    }
    return false;
}

// A new value: on one line when `lead` holds no line break, else indented from
// `lead`'s own depth in steps of `unit`.
QByteArray newJson(const QJsonValue &v, const QByteArray &lead, const QByteArray &unit) {
    const qsizetype nl = lead.lastIndexOf('\n');
    const bool empty = v.isObject() ? v.toObject().isEmpty() : v.toArray().isEmpty();
    if (nl < 0 || (!v.isObject() && !v.isArray()) || empty) return compactJson(v);
    const QByteArray eol = lead.contains('\r') ? "\r\n" : "\n";
    const QByteArray indent = lead.mid(nl + 1);
    const QByteArray inner = eol + indent + unit;
    QByteArrayList parts;
    if (v.isObject()) {
        const QJsonObject object = v.toObject();
        for (auto it = object.begin(); it != object.end(); ++it)
            parts << inner + compactJson(it.key()) + ": "
                         + newJson(it.value(), inner, unit);
    } else {
        for (const auto elems = v.toArray(); const auto &element : elems)
            parts << inner + newJson(element, inner, unit);
    }
    return (v.isObject() ? '{' : '[') + parts.join(',') + eol + indent
           + (v.isObject() ? '}' : ']');
}

// For each element of `now`, the element of `was` whose text it takes over, or
// -1: equal elements pair up, then the changed ones between them, in order.
QList<qsizetype> pairElements(const QJsonArray &was, const QJsonArray &now) {
    const qsizetype n = was.size(), m = now.size();
    QList<qsizetype> common((n + 1) * (m + 1), 0);   // longest common tail
    const auto at = [m](qsizetype i, qsizetype j) { return i * (m + 1) + j; };
    for (qsizetype i = n - 1; i >= 0; --i)
        for (qsizetype j = m - 1; j >= 0; --j)
            common[at(i, j)] = was.at(i) == now.at(j)
                ? common[at(i + 1, j + 1)] + 1
                : std::max(common[at(i + 1, j)], common[at(i, j + 1)]);
    QList<qsizetype> from(m, -1);
    qsizetype i = 0, j = 0, gapI = 0, gapJ = 0;
    const auto pairGap = [&] {
        while (gapI < i && gapJ < j) from[gapJ++] = gapI++;
    };
    while (i < n && j < m) {
        if (was.at(i) == now.at(j)) {
            pairGap();
            from[j] = i;
            gapI = ++i;
            gapJ = ++j;
        } else if (common[at(i + 1, j)] >= common[at(i, j + 1)]) {
            ++i;
        } else {
            ++j;
        }
    }
    i = n;
    j = m;
    pairGap();
    return from;
}

// `text`, the value `was`, edited to hold `now`.
QByteArray patchJson(const QByteArray &text, const QJsonValue &was, const QJsonValue &now,
                     const QByteArray &lead, const QByteArray &unit) {
    if (was == now) return text;
    QByteArray closing;
    const bool object = was.isObject() && now.isObject();
    QList<JsonItem> items;
    if (object || (was.isArray() && now.isArray())) items = jsonItems(text, closing);
    if (items.isEmpty()) return newJson(now, lead, unit);

    const QByteArray freshLead = items.constLast().lead;
    QByteArrayList parts;
    const auto keep = [&](const JsonItem &item, const QJsonValue &before,
                          const QJsonValue &after) {
        parts << item.lead + item.head
                     + patchJson(item.value, before, after, item.lead, unit) + item.trail;
    };
    if (object) {
        const QJsonObject before = was.toObject(), after = now.toObject();
        QStringList seen;
        for (const JsonItem &item : std::as_const(items)) {
            seen << item.key;
            if (after.contains(item.key))
                keep(item, before.value(item.key), after.value(item.key));
        }
        const QByteArray colon = items.constLast().head.mid(items.constLast().keyLen);
        for (auto it = after.begin(); it != after.end(); ++it)
            if (!seen.contains(it.key()))
                parts << freshLead + compactJson(it.key()) + colon
                             + newJson(it.value(), freshLead, unit);
    } else {
        const QJsonArray before = was.toArray(), after = now.toArray();
        const QList<qsizetype> from = pairElements(before, after);
        for (qsizetype j = 0; j < after.size(); ++j) {
            if (from.at(j) >= 0)
                keep(items.at(from.at(j)), before.at(from.at(j)), after.at(j));
            else
                parts << freshLead + newJson(after.at(j), freshLead, unit);
        }
    }
    if (parts.isEmpty()) return object ? "{}" : "[]";
    return text.left(1) + parts.join(',') + closing + text.right(1);
}

// `original` edited to hold `root`. Empty when it cannot be: not an object
// with members, or one that writes a key twice.
QByteArray edited(const QByteArray &original, const QJsonObject &root) {
    const QJsonDocument doc = QJsonDocument::fromJson(original);
    const qsizetype open = original.indexOf('{');
    const qsizetype close = original.lastIndexOf('}');
    if (!doc.isObject() || doc.object().isEmpty() || open < 0) return {};
    const QByteArray body = original.mid(open, close - open + 1);
    if (repeatsKey(body)) return {};
    QByteArray closing;
    const QByteArray lead = jsonItems(body, closing).constFirst().lead;
    const QByteArray unit = lead.mid(lead.lastIndexOf('\n') + 1);
    const QByteArray out = original.left(open)
        + patchJson(body, doc.object(), root, {}, unit)
        + original.mid(close + 1);
    // Read back: a slip above must never reach the file.
    const QJsonDocument check = QJsonDocument::fromJson(out);
    if (!check.isObject() || check.object() != root) return {};
    return out;
}

}  // namespace

QByteArray write(const QByteArray &original, const QJsonObject &root) {
    const QByteArray kept = edited(original, root);
    return kept.isEmpty() ? QJsonDocument(root).toJson(QJsonDocument::Indented) : kept;
}

}  // namespace JsonLayout
