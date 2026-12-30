#pragma once

// Adds a theme file someone shared to the user's own (ANTS-7878). Contract:
// tests/features/theme_import/spec.md.

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace ThemeImport {

enum class Replaces { Nothing, BuiltIn, UserTheme };

// What adding one file would do. Nothing is written yet.
struct Plan {
    QString refusal;    // why the file cannot be added; the rest is empty then
    QString name;
    QStringList notes;  // what the checks found, for the user
    Replaces replaces = Replaces::Nothing;
    QString target;     // the file in Themes::userDir() it would become
    QByteArray json;    // what that file would hold
};

Plan plan(const QString &file);

// Writes the plan's file. Returns why it could not, or an empty string.
QString add(const Plan &plan);

}  // namespace ThemeImport
