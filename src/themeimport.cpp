#include "themeimport.h"

#include "themes.h"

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

}  // namespace

Plan plan(const QString &file) {
    Plan out;
    const ThemeFile read = Themes::readFile(file);
    if (!read.theme) {
        out.refusal = read.refusal;
        return out;
    }
    const QString name = read.theme->name;
    if (name.isEmpty()) {
        out.refusal = Themes::tr("It has no name.");
        return out;
    }
    constexpr int kMaxName = 50;
    if (name.size() > kMaxName || name != name.simplified()) {
        out.refusal = Themes::tr("Its name does not fit a menu: it is longer than %1 characters, or has "
                                 "line breaks or extra spaces.").arg(kMaxName);
        return out;
    }
    out.name = name;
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
    QSaveFile out(plan.target);
    if (QDir().mkpath(Themes::userDir()) && out.open(QIODevice::WriteOnly)
        && out.write(plan.json) == plan.json.size() && out.commit())
        return {};
    return Themes::tr("The theme could not be saved in %1: %2").arg(Themes::userDir(), out.errorString());
}

}  // namespace ThemeImport
