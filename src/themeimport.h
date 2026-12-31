#pragma once

// Reads and writes theme files. Contract: tests/features/theme_import/spec.md.

#include "themes.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace ThemeImport {

enum class Replaces { Nothing, BuiltIn, UserTheme };

// What adding one file would do. Nothing is written yet.
struct Plan {
    QString refusal;    // why the file cannot be added; the rest is empty then
    QString name;
    Theme candidate;    // colours as Ants would show them
    QStringList notes;  // what the checks found, for the user
    Replaces replaces = Replaces::Nothing;
    QString target;     // the file in Themes::userDir() it would become
    QByteArray json;    // what that file would hold
};

Plan plan(const QString &file);

// Writes the plan's file. Returns why it could not, or an empty string.
QString add(const Plan &plan);

// The reason a theme name cannot appear in the menu, or an empty string.
QString nameRefusal(const QString &name);

// Writes all the colours to the chosen JSON file, named after its base name.
QString save(const Theme &theme, const QString &file);

}  // namespace ThemeImport
