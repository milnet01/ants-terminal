// ANTS-7223 — stores one NAME=value in a project's .env file, once git ignores
// that file. Window-free. ants-mcpd uses only the rules on names and places;
// the value is handled by ants-secret-box alone.
// Contract: docs/specs/ANTS-7223-secret-box.md § 2.4.

#pragma once

#include <QString>

namespace EnvSecret {

// `code` is empty on success. `error` never holds the value.
struct Result {
    QString code;
    QString error;
    bool replaced = false;         // the name was there already
    bool gitignoreAdded = false;   // set on a failure too: the line stays
};

// The longest value taken: the window's field stops there, so one that long
// may have been cut.
constexpr int kMaxValueChars = 32767;

bool nameOk(const QString &name);
// `file`'s last part is .env or .env.<suffix>, and no example or template.
bool fileNameOk(const QString &file);
// Text from Claude or the disk as one plain line: each control, format or
// line-separator character becomes a space.
QString oneLine(const QString &text);

// Where `file` is. The folder must exist inside the project.
struct Place {
    QString code;     // bad_path, or empty
    QString error;
    QString folder;   // canonical
    QString path;
    QString rel;      // to the root
};
Place locate(const QString &root, const QString &file);

// Whether the file can take the value now. Writes nothing.
Result check(const QString &root, const QString &file, const QString &name);
Result store(const QString &root, const QString &file, const QString &name, const QString &value);
// Why `value` cannot be stored, for the window; empty when it can.
QString valueProblem(const QString &value);

}  // namespace EnvSecret
