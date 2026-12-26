// The colour themes: the built-in ones and those loaded from the user's files.

#pragma once

#include <QColor>
#include <QString>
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
};

class Themes {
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

    // Load user themes from ~/.config/ants-terminal/themes/*.json
    static std::vector<Theme> loadUserThemes();
    // Reload all themes (built-in + user)
    static void reload();
};
