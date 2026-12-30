// The colour themes: the built-in ones and those loaded from the user's files.

#pragma once

#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

struct Theme {
    QString name;
    QColor bgPrimary;
    QColor bgSecondary;
    QColor textPrimary;
    QColor textSecondary;
    QColor accent;
    QColor border;
    QColor cursor;
    // ANSI color overrides (indices 0-15)
    QColor ansi[16];
    bool isUserTheme = false; // true if loaded from file
    QString userFile;         // that file; empty for a built-in theme
};

// One theme file, read and checked.
struct ThemeFile {
    std::optional<Theme> theme;  // unset when the file is refused
    QString refusal;             // why it was, in words for the user
    bool badJson = false;        // refused for what it says, not its size or access
    bool named = false;          // the file itself names the theme
    QStringList notes;           // what Ants replaced or ignored, or finds hard to read
    QByteArray json;             // what the file holds
};

class Themes {
    Q_DECLARE_TR_FUNCTIONS(Themes)
public:
    static const std::vector<Theme> &all();
    static const Theme &byName(const QString &name);
    static const Theme &defaultTheme();
    static QStringList names();
    // WCAG 2.1 contrast ratio between two colours, from 1 to 21.
    static double contrastRatio(const QColor &a, const QColor &b);
    // WCAG 2.1 relative luminance, 0 (black) to 1 (white).
    static double luminance(const QColor &c);
    // `base` made just light or dark enough to stand `floor`:1 out from
    // `background`, its hue and saturation kept. Unchanged where it already does.
    static QColor readable(const QColor &base, const QColor &background, double floor);
    // Black or white, whichever reads better on `fill`.
    static QColor inkOn(const QColor &fill);

    static bool isBuiltIn(const QString &name);
    // Where the user's themes live: ~/.config/ants-terminal/themes
    static QString userDir();
    // The theme files there, in the order they are loaded.
    static QStringList userFiles();
    static ThemeFile readFile(const QString &path);
    // Load user themes from userFiles(), setting aside a file that is no theme.
    static std::vector<Theme> loadUserThemes();
    // Reload all themes (built-in + user)
    static void reload();
};
