#include "themeimport.h"

#include <QJsonArray>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

namespace ThemeImport {

namespace {

// A file of this folder that no theme uses yet, named after the theme.
QString freeFile(const QDir &dir, const QString &themeName) {
    static const QRegularExpression unsafe(QStringLiteral("[^\\p{L}\\p{N} _-]"));
    const QString base = QString(themeName).replace(unsafe, QStringLiteral("_"));
    QString file = dir.filePath(base + ".json");
    for (int n = 2; QFileInfo::exists(file); ++n) file = dir.filePath(QStringLiteral("%1-%2.json").arg(base).arg(n));
    return file;
}

QString writeTheme(const QString &file, const QByteArray &json) {
    QSaveFile out(file);
    if (out.open(QIODevice::WriteOnly) && out.write(json) == json.size() && out.commit())
        return {};
    return Themes::tr("The theme could not be saved in %1. %2").arg(file, out.errorString());
}

}  // namespace

QString nameRefusal(const QString &name) {
    if (name.isEmpty()) return Themes::tr("It has no name.");
    constexpr int kMaxName = 50;
    if (name.size() > kMaxName || name != name.simplified())
        return Themes::tr("Its name does not fit a menu: it is longer than %1 characters, or has "
                          "line breaks or extra spaces.").arg(kMaxName);
    return {};
}

Plan plan(const QString &file) {
    Plan out;
    const ThemeFile read = Themes::readFile(file);
    if (!read.theme) {
        out.refusal = read.refusal;
        return out;
    }
    const QString name = read.theme->name;
    out.refusal = nameRefusal(name);
    if (!out.refusal.isEmpty()) return out;
    out.name = name;
    out.candidate = *read.theme;
    out.notes = read.notes;
    out.json = read.json;
    if (!read.named) {  // the file's own name may change, so the theme's goes inside
        QJsonObject obj = QJsonDocument::fromJson(read.json).object();
        obj.insert("name", name);
        out.json = QJsonDocument(obj).toJson();
    }

    const QDir dir(Themes::userDir());
    const QString source = QFileInfo(file).canonicalFilePath();
    if (Themes::isBuiltIn(name)) out.replaces = Replaces::BuiltIn;
    // The folder now, not the themes in memory. Of two files with one name, the
    // later is the one in use.
    for (const QString &path : Themes::userFiles()) {
        const ThemeFile own = Themes::readFile(path);
        if (!own.theme || own.theme->name != name) continue;
        out.target = path;
        out.replaces = QFileInfo(path).canonicalFilePath() == source ? Replaces::Nothing : Replaces::UserTheme;
    }
    if (out.target.isEmpty()) out.target = freeFile(dir, name);
    return out;
}

QString add(const Plan &plan) {
    const QString dir = Themes::userDir();
    if (!QDir().mkpath(dir)) return Themes::tr("The themes folder %1 could not be created.").arg(dir);
    return writeTheme(plan.target, plan.json);
}

QString save(const Theme &theme, const QString &file) {
    const QString name = QFileInfo(file).completeBaseName();
    if (const QString refusal = nameRefusal(name); !refusal.isEmpty()) return refusal;

    QJsonArray ansi;
    for (const QColor &colour : theme.ansi) ansi.append(colour.name());
    const QJsonObject json{
        {"name", name},
        {"bg_primary", theme.bgPrimary.name()},
        {"bg_secondary", theme.bgSecondary.name()},
        {"text_primary", theme.textPrimary.name()},
        {"text_secondary", theme.textSecondary.name()},
        {"accent", theme.accent.name()},
        {"border", theme.border.name()},
        {"cursor", theme.cursor.name()},
        {"ansi", ansi},
    };
    return writeTheme(file, QJsonDocument(json).toJson());
}

}  // namespace ThemeImport
