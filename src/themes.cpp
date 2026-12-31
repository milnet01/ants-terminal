#include "themes.h"

#include "inlineimagedecode.h"  // the standard ANSI colours

#include <algorithm>
#include <QDateTime>
#include <QDebug>
#include <QStringList>
#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonParseError>

#include <cmath>

namespace {
// ANTS-1767 — WCAG 2.1 relative-luminance + contrast-ratio (§ 1.4.3).
// sRGB channel → linear, weighted luminance, then the standard
// (L_lighter + 0.05) / (L_darker + 0.05) ratio. Used to warn theme
// authors about unreadable (e.g. text==bg) colour pairs.
double srgbLin(double c) {
    c /= 255.0;
    return (c <= 0.03928) ? (c / 12.92)
                          : std::pow((c + 0.055) / 1.055, 2.4);
}
double relLuminance(const QColor &c) {
    return 0.2126 * srgbLin(c.red())
         + 0.7152 * srgbLin(c.green())
         + 0.0722 * srgbLin(c.blue());
}
double wcagContrast(const QColor &a, const QColor &b) {
    const double la = relLuminance(a), lb = relLuminance(b);
    const double hi = std::max(la, lb), lo = std::min(la, lb);
    return (hi + 0.05) / (lo + 0.05);
}
}  // namespace

double Themes::contrastRatio(const QColor &a, const QColor &b) {
    return wcagContrast(a, b);
}

double Themes::luminance(const QColor &c) {
    return relLuminance(c);
}

QColor Themes::readable(const QColor &base, const QColor &background, double floor) {
    if (!base.isValid() || !background.isValid()) return base;
    if (wcagContrast(base, background) >= floor) return base;

    const int h = qMax(0, base.hslHue());  // -1 (achromatic grey) -> 0
    const int s = base.hslSaturation();
    const int a = base.alpha();
    auto passes = [&](int l) {
        return wcagContrast(QColor::fromHsl(h, s, l, a), background) >= floor;
    };

    // Lightness only raises luminance, so contrast moves one way on each side
    // of the background and a binary search finds the smallest change.
    // Where black passes, darken: the highest lightness that still passes.
    if (passes(0)) {
        int lo = 0, hi = base.lightness(), best = 0;
        while (lo <= hi) {
            const int mid = (lo + hi) / 2;
            if (passes(mid)) {
                best = mid;
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
        return QColor::fromHsl(h, s, best, a);
    }

    // On a darker background, lighten: the lowest lightness that is lighter
    // than the background and passes.
    const double bgLum = relLuminance(background);
    int lo = base.lightness(), hi = 255, best = 255;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (relLuminance(QColor::fromHsl(h, s, mid, a)) > bgLum && passes(mid)) {
            best = mid;
            hi = mid - 1;
        } else {
            lo = mid + 1;
        }
    }
    return QColor::fromHsl(h, s, best, a);
}

QColor Themes::inkOn(const QColor &fill) {
    const QColor black(Qt::black), white(Qt::white);
    return wcagContrast(black, fill) >= wcagContrast(white, fill) ? black : white;
}

// The order is load-bearing: the first entry (Dark) is the application's
// default theme (Themes::defaultTheme) and the fallback for an unknown name or
// a user theme missing keys. Keep Dark first.
static std::vector<Theme> buildThemes() {
    std::vector<Theme> t;

    // --- Dark (Catppuccin Mocha) ---
    {
        Theme th;
        th.name = "Dark";
        th.bgPrimary   = QColor(0x1E, 0x1E, 0x2E);
        th.bgSecondary = QColor(0x18, 0x18, 0x25);
        th.textPrimary = QColor(0xCD, 0xD6, 0xF4);
        th.textSecondary = QColor(0xA6, 0xAD, 0xC8);
        th.accent      = QColor(0x89, 0xB4, 0xFA);
        th.border      = QColor(0x45, 0x47, 0x5A);
        th.cursor      = QColor(0x89, 0xB4, 0xFA);
        th.ansi[0]  = QColor(0x45, 0x47, 0x5A); th.ansi[8]  = QColor(0x58, 0x5B, 0x70);
        th.ansi[1]  = QColor(0xF3, 0x8B, 0xA8); th.ansi[9]  = QColor(0xF3, 0x8B, 0xA8);
        th.ansi[2]  = QColor(0xA6, 0xE3, 0xA1); th.ansi[10] = QColor(0xA6, 0xE3, 0xA1);
        th.ansi[3]  = QColor(0xF9, 0xE2, 0xAF); th.ansi[11] = QColor(0xF9, 0xE2, 0xAF);
        th.ansi[4]  = QColor(0x89, 0xB4, 0xFA); th.ansi[12] = QColor(0x89, 0xB4, 0xFA);
        th.ansi[5]  = QColor(0xF5, 0xC2, 0xE7); th.ansi[13] = QColor(0xF5, 0xC2, 0xE7);
        th.ansi[6]  = QColor(0x94, 0xE2, 0xD5); th.ansi[14] = QColor(0x94, 0xE2, 0xD5);
        th.ansi[7]  = QColor(0xBA, 0xC2, 0xDE); th.ansi[15] = QColor(0xA6, 0xAD, 0xC8);
        t.push_back(th);
    }

    // --- Light ---
    {
        Theme th;
        th.name = "Light";
        th.bgPrimary   = QColor(0xFF, 0xFF, 0xFF);
        th.bgSecondary = QColor(0xF5, 0xF5, 0xF5);
        th.textPrimary = QColor(0x1E, 0x1E, 0x2E);
        th.textSecondary = QColor(0x4A, 0x4A, 0x5A);
        th.accent      = QColor(0x1A, 0x73, 0xE8);
        th.border      = QColor(0xD0, 0xD0, 0xD0);
        th.cursor      = QColor(0x1A, 0x73, 0xE8);
        th.ansi[0]  = QColor(0x00, 0x00, 0x00); th.ansi[8]  = QColor(0x55, 0x55, 0x55);
        th.ansi[1]  = QColor(0xC4, 0x1A, 0x16); th.ansi[9]  = QColor(0xDE, 0x38, 0x2B);
        th.ansi[2]  = QColor(0x2E, 0x7D, 0x32); th.ansi[10] = QColor(0x4E, 0x9A, 0x06);
        th.ansi[3]  = QColor(0xE6, 0x5E, 0x00); th.ansi[11] = QColor(0xFC, 0xE9, 0x4F);
        th.ansi[4]  = QColor(0x1A, 0x73, 0xE8); th.ansi[12] = QColor(0x36, 0x89, 0xE6);
        th.ansi[5]  = QColor(0x79, 0x5D, 0xAB); th.ansi[13] = QColor(0xAD, 0x7F, 0xA8);
        th.ansi[6]  = QColor(0x06, 0x98, 0x9A); th.ansi[14] = QColor(0x34, 0xE2, 0xE2);
        th.ansi[7]  = QColor(0xD3, 0xD7, 0xCF); th.ansi[15] = QColor(0xEE, 0xEE, 0xEC);
        t.push_back(th);
    }

    // --- Nord ---
    {
        Theme th;
        th.name = "Nord";
        th.bgPrimary   = QColor(0x2E, 0x34, 0x40);
        th.bgSecondary = QColor(0x27, 0x2C, 0x36);
        th.textPrimary = QColor(0xEC, 0xEF, 0xF4);
        th.textSecondary = QColor(0xD8, 0xDE, 0xE9);
        th.accent      = QColor(0x88, 0xC0, 0xD0);
        th.border      = QColor(0x43, 0x4C, 0x5E);
        th.cursor      = QColor(0x88, 0xC0, 0xD0);
        th.ansi[0]  = QColor(0x3B, 0x42, 0x52); th.ansi[8]  = QColor(0x4C, 0x56, 0x6A);
        th.ansi[1]  = QColor(0xBF, 0x61, 0x6A); th.ansi[9]  = QColor(0xBF, 0x61, 0x6A);
        th.ansi[2]  = QColor(0xA3, 0xBE, 0x8C); th.ansi[10] = QColor(0xA3, 0xBE, 0x8C);
        th.ansi[3]  = QColor(0xEB, 0xCB, 0x8B); th.ansi[11] = QColor(0xEB, 0xCB, 0x8B);
        th.ansi[4]  = QColor(0x81, 0xA1, 0xC1); th.ansi[12] = QColor(0x81, 0xA1, 0xC1);
        th.ansi[5]  = QColor(0xB4, 0x8E, 0xAD); th.ansi[13] = QColor(0xB4, 0x8E, 0xAD);
        th.ansi[6]  = QColor(0x88, 0xC0, 0xD0); th.ansi[14] = QColor(0x8F, 0xBC, 0xBB);
        th.ansi[7]  = QColor(0xE5, 0xE9, 0xF0); th.ansi[15] = QColor(0xEC, 0xEF, 0xF4);
        t.push_back(th);
    }

    // --- Dracula ---
    {
        Theme th;
        th.name = "Dracula";
        th.bgPrimary   = QColor(0x28, 0x2A, 0x36);
        th.bgSecondary = QColor(0x21, 0x22, 0x2C);
        th.textPrimary = QColor(0xF8, 0xF8, 0xF2);
        th.textSecondary = QColor(0xBF, 0xBF, 0xBF);
        th.accent      = QColor(0xBD, 0x93, 0xF9);
        th.border      = QColor(0x44, 0x47, 0x5A);
        th.cursor      = QColor(0xBD, 0x93, 0xF9);
        th.ansi[0]  = QColor(0x21, 0x22, 0x2C); th.ansi[8]  = QColor(0x62, 0x72, 0xA4);
        th.ansi[1]  = QColor(0xFF, 0x55, 0x55); th.ansi[9]  = QColor(0xFF, 0x6E, 0x6E);
        th.ansi[2]  = QColor(0x50, 0xFA, 0x7B); th.ansi[10] = QColor(0x69, 0xFF, 0x94);
        th.ansi[3]  = QColor(0xF1, 0xFA, 0x8C); th.ansi[11] = QColor(0xFF, 0xFF, 0xA5);
        th.ansi[4]  = QColor(0xBD, 0x93, 0xF9); th.ansi[12] = QColor(0xD6, 0xAC, 0xFF);
        th.ansi[5]  = QColor(0xFF, 0x79, 0xC6); th.ansi[13] = QColor(0xFF, 0x92, 0xDF);
        th.ansi[6]  = QColor(0x8B, 0xE9, 0xFD); th.ansi[14] = QColor(0xA4, 0xFF, 0xFF);
        th.ansi[7]  = QColor(0xF8, 0xF8, 0xF2); th.ansi[15] = QColor(0xFF, 0xFF, 0xFF);
        t.push_back(th);
    }

    // --- Monokai ---
    {
        Theme th;
        th.name = "Monokai";
        th.bgPrimary   = QColor(0x27, 0x28, 0x22);
        th.bgSecondary = QColor(0x1E, 0x1F, 0x1C);
        th.textPrimary = QColor(0xF8, 0xF8, 0xF2);
        th.textSecondary = QColor(0xC0, 0xC0, 0xB0);
        th.accent      = QColor(0x66, 0xD9, 0xEF);
        th.border      = QColor(0x3E, 0x3D, 0x32);
        th.cursor      = QColor(0xF8, 0xF8, 0xF0);
        th.ansi[0]  = QColor(0x27, 0x28, 0x22); th.ansi[8]  = QColor(0x75, 0x71, 0x5E);
        th.ansi[1]  = QColor(0xF9, 0x26, 0x72); th.ansi[9]  = QColor(0xF9, 0x26, 0x72);
        th.ansi[2]  = QColor(0xA6, 0xE2, 0x2E); th.ansi[10] = QColor(0xA6, 0xE2, 0x2E);
        th.ansi[3]  = QColor(0xF4, 0xBF, 0x75); th.ansi[11] = QColor(0xF4, 0xBF, 0x75);
        th.ansi[4]  = QColor(0x66, 0xD9, 0xEF); th.ansi[12] = QColor(0x66, 0xD9, 0xEF);
        th.ansi[5]  = QColor(0xAE, 0x81, 0xFF); th.ansi[13] = QColor(0xAE, 0x81, 0xFF);
        th.ansi[6]  = QColor(0xA1, 0xEF, 0xE4); th.ansi[14] = QColor(0xA1, 0xEF, 0xE4);
        th.ansi[7]  = QColor(0xF8, 0xF8, 0xF2); th.ansi[15] = QColor(0xF9, 0xF8, 0xF5);
        t.push_back(th);
    }

    // --- Solarized Dark ---
    {
        Theme th;
        th.name = "Solarized Dark";
        th.bgPrimary   = QColor(0x00, 0x2B, 0x36);
        th.bgSecondary = QColor(0x00, 0x1E, 0x27);
        th.textPrimary = QColor(0x83, 0x94, 0x96);
        th.textSecondary = QColor(0x93, 0xA1, 0xA1);
        th.accent      = QColor(0x26, 0x8B, 0xD2);
        th.border      = QColor(0x07, 0x36, 0x42);
        th.cursor      = QColor(0x26, 0x8B, 0xD2);
        th.ansi[0]  = QColor(0x07, 0x36, 0x42); th.ansi[8]  = QColor(0x00, 0x2B, 0x36);
        th.ansi[1]  = QColor(0xDC, 0x32, 0x2F); th.ansi[9]  = QColor(0xCB, 0x4B, 0x16);
        th.ansi[2]  = QColor(0x85, 0x99, 0x00); th.ansi[10] = QColor(0x58, 0x6E, 0x75);
        th.ansi[3]  = QColor(0xB5, 0x89, 0x00); th.ansi[11] = QColor(0x65, 0x7B, 0x83);
        th.ansi[4]  = QColor(0x26, 0x8B, 0xD2); th.ansi[12] = QColor(0x83, 0x94, 0x96);
        th.ansi[5]  = QColor(0xD3, 0x36, 0x82); th.ansi[13] = QColor(0x6C, 0x71, 0xC4);
        th.ansi[6]  = QColor(0x2A, 0xA1, 0x98); th.ansi[14] = QColor(0x93, 0xA1, 0xA1);
        th.ansi[7]  = QColor(0xEE, 0xE8, 0xD5); th.ansi[15] = QColor(0xFD, 0xF6, 0xE3);
        t.push_back(th);
    }

    // --- Gruvbox ---
    {
        Theme th;
        th.name = "Gruvbox";
        th.bgPrimary   = QColor(0x28, 0x28, 0x28);
        th.bgSecondary = QColor(0x1D, 0x20, 0x21);
        th.textPrimary = QColor(0xEB, 0xDB, 0xB2);
        th.textSecondary = QColor(0xD5, 0xC4, 0xA1);
        th.accent      = QColor(0xFA, 0xBD, 0x2F);
        th.border      = QColor(0x50, 0x49, 0x45);
        th.cursor      = QColor(0xFA, 0xBD, 0x2F);
        th.ansi[0]  = QColor(0x28, 0x28, 0x28); th.ansi[8]  = QColor(0x92, 0x83, 0x74);
        th.ansi[1]  = QColor(0xCC, 0x24, 0x1D); th.ansi[9]  = QColor(0xFB, 0x49, 0x34);
        th.ansi[2]  = QColor(0x98, 0x97, 0x1A); th.ansi[10] = QColor(0xB8, 0xBB, 0x26);
        th.ansi[3]  = QColor(0xD7, 0x99, 0x21); th.ansi[11] = QColor(0xFA, 0xBD, 0x2F);
        th.ansi[4]  = QColor(0x45, 0x85, 0x88); th.ansi[12] = QColor(0x83, 0xA5, 0x98);
        th.ansi[5]  = QColor(0xB1, 0x62, 0x86); th.ansi[13] = QColor(0xD3, 0x86, 0x9B);
        th.ansi[6]  = QColor(0x68, 0x9D, 0x6A); th.ansi[14] = QColor(0x8E, 0xC0, 0x7C);
        th.ansi[7]  = QColor(0xA8, 0x99, 0x84); th.ansi[15] = QColor(0xEB, 0xDB, 0xB2);
        t.push_back(th);
    }

    // --- Tokyo Night ---
    {
        Theme th;
        th.name = "Tokyo Night";
        th.bgPrimary   = QColor(0x1A, 0x1B, 0x26);
        th.bgSecondary = QColor(0x16, 0x16, 0x1E);
        th.textPrimary = QColor(0xA9, 0xB1, 0xD6);
        th.textSecondary = QColor(0x56, 0x5F, 0x89);
        th.accent      = QColor(0x7A, 0xA2, 0xF7);
        th.border      = QColor(0x29, 0x2E, 0x42);
        th.cursor      = QColor(0xC0, 0xCA, 0xF5);
        th.ansi[0]  = QColor(0x15, 0x16, 0x1E); th.ansi[8]  = QColor(0x41, 0x4D, 0x68);
        th.ansi[1]  = QColor(0xF7, 0x76, 0x8E); th.ansi[9]  = QColor(0xF7, 0x76, 0x8E);
        th.ansi[2]  = QColor(0x9E, 0xCE, 0x6A); th.ansi[10] = QColor(0x9E, 0xCE, 0x6A);
        th.ansi[3]  = QColor(0xE0, 0xAF, 0x68); th.ansi[11] = QColor(0xE0, 0xAF, 0x68);
        th.ansi[4]  = QColor(0x7A, 0xA2, 0xF7); th.ansi[12] = QColor(0x7A, 0xA2, 0xF7);
        th.ansi[5]  = QColor(0xBB, 0x9A, 0xF7); th.ansi[13] = QColor(0xBB, 0x9A, 0xF7);
        th.ansi[6]  = QColor(0x7D, 0xCF, 0xFF); th.ansi[14] = QColor(0x7D, 0xCF, 0xFF);
        th.ansi[7]  = QColor(0xA9, 0xB1, 0xD6); th.ansi[15] = QColor(0xC0, 0xCA, 0xF5);
        t.push_back(th);
    }

    // --- Catppuccin Latte (light) ---
    {
        Theme th;
        th.name = "Catppuccin Latte";
        th.bgPrimary   = QColor(0xEF, 0xF1, 0xF5);
        th.bgSecondary = QColor(0xE6, 0xE9, 0xEF);
        th.textPrimary = QColor(0x4C, 0x4F, 0x69);
        th.textSecondary = QColor(0x6C, 0x6F, 0x85);
        th.accent      = QColor(0x1E, 0x66, 0xF5);
        th.border      = QColor(0xCC, 0xD0, 0xDA);
        th.cursor      = QColor(0xDC, 0x86, 0x84);
        th.ansi[0]  = QColor(0x5C, 0x5F, 0x77); th.ansi[8]  = QColor(0x6C, 0x6F, 0x85);
        th.ansi[1]  = QColor(0xD2, 0x0F, 0x39); th.ansi[9]  = QColor(0xD2, 0x0F, 0x39);
        th.ansi[2]  = QColor(0x40, 0xA0, 0x2B); th.ansi[10] = QColor(0x40, 0xA0, 0x2B);
        th.ansi[3]  = QColor(0xDF, 0x8E, 0x1D); th.ansi[11] = QColor(0xDF, 0x8E, 0x1D);
        th.ansi[4]  = QColor(0x1E, 0x66, 0xF5); th.ansi[12] = QColor(0x1E, 0x66, 0xF5);
        th.ansi[5]  = QColor(0x88, 0x39, 0xEF); th.ansi[13] = QColor(0x88, 0x39, 0xEF);
        th.ansi[6]  = QColor(0x17, 0x9E, 0x99); th.ansi[14] = QColor(0x17, 0x9E, 0x99);
        th.ansi[7]  = QColor(0xAC, 0xB0, 0xBE); th.ansi[15] = QColor(0xBC, 0xC0, 0xCC);
        t.push_back(th);
    }

    // --- One Dark ---
    {
        Theme th;
        th.name = "One Dark";
        th.bgPrimary   = QColor(0x28, 0x2C, 0x34);
        th.bgSecondary = QColor(0x21, 0x25, 0x2B);
        th.textPrimary = QColor(0xAB, 0xB2, 0xBF);
        th.textSecondary = QColor(0x5C, 0x63, 0x70);
        th.accent      = QColor(0x61, 0xAF, 0xEF);
        th.border      = QColor(0x3E, 0x44, 0x52);
        th.cursor      = QColor(0x52, 0x8B, 0xFF);
        th.ansi[0]  = QColor(0x3F, 0x44, 0x51); th.ansi[8]  = QColor(0x4B, 0x52, 0x63);
        th.ansi[1]  = QColor(0xE0, 0x6C, 0x75); th.ansi[9]  = QColor(0xE0, 0x6C, 0x75);
        th.ansi[2]  = QColor(0x98, 0xC3, 0x79); th.ansi[10] = QColor(0x98, 0xC3, 0x79);
        th.ansi[3]  = QColor(0xE5, 0xC0, 0x7B); th.ansi[11] = QColor(0xE5, 0xC0, 0x7B);
        th.ansi[4]  = QColor(0x61, 0xAF, 0xEF); th.ansi[12] = QColor(0x61, 0xAF, 0xEF);
        th.ansi[5]  = QColor(0xC6, 0x78, 0xDD); th.ansi[13] = QColor(0xC6, 0x78, 0xDD);
        th.ansi[6]  = QColor(0x56, 0xB6, 0xC2); th.ansi[14] = QColor(0x56, 0xB6, 0xC2);
        th.ansi[7]  = QColor(0xAB, 0xB2, 0xBF); th.ansi[15] = QColor(0xBE, 0xC5, 0xD4);
        t.push_back(th);
    }

    // --- Kanagawa ---
    {
        Theme th;
        th.name = "Kanagawa";
        th.bgPrimary   = QColor(0x1F, 0x1F, 0x28);
        th.bgSecondary = QColor(0x16, 0x16, 0x1D);
        th.textPrimary = QColor(0xDC, 0xD7, 0xBA);
        th.textSecondary = QColor(0x72, 0x73, 0x69);
        th.accent      = QColor(0x7E, 0x9C, 0xD8);
        th.border      = QColor(0x2A, 0x2A, 0x37);
        th.cursor      = QColor(0xC8, 0xC0, 0x93);
        th.ansi[0]  = QColor(0x09, 0x09, 0x0F); th.ansi[8]  = QColor(0x72, 0x73, 0x69);
        th.ansi[1]  = QColor(0xC3, 0x40, 0x43); th.ansi[9]  = QColor(0xE8, 0x2C, 0x2C);
        th.ansi[2]  = QColor(0x76, 0x94, 0x6A); th.ansi[10] = QColor(0x98, 0xBB, 0x6C);
        th.ansi[3]  = QColor(0xC0, 0xA3, 0x6E); th.ansi[11] = QColor(0xE6, 0xC3, 0x84);
        th.ansi[4]  = QColor(0x7E, 0x9C, 0xD8); th.ansi[12] = QColor(0x7F, 0xB4, 0xCA);
        th.ansi[5]  = QColor(0x95, 0x7F, 0xB8); th.ansi[13] = QColor(0x93, 0x8A, 0xA9);
        th.ansi[6]  = QColor(0x6A, 0x95, 0x89); th.ansi[14] = QColor(0x7A, 0xA8, 0x9F);
        th.ansi[7]  = QColor(0xC8, 0xC0, 0x93); th.ansi[15] = QColor(0xDC, 0xD7, 0xBA);
        t.push_back(th);
    }

    // ANTS-8013 — bright black is the grey most programs print quiet text in.
    // These palettes' own value is close to their background (Solarized Dark's
    // is the background), so it is lifted until it reads.
    for (Theme &th : t) th.ansi[8] = QColor(Themes::readable(th.ansi[8], th.bgPrimary, 4.0).rgb());

    return t;
}

// RC-36 (audit 2026-09-26) — a user theme whose name matches one already in
// the list REPLACES it in place. Appended, it was listed twice and byName()
// always returned the first, so the user's copy could never be selected.
static void mergeUserThemes(std::vector<Theme> &themes) {
    for (auto &u : Themes::loadUserThemes()) {
        auto it = std::find_if(themes.begin(), themes.end(),
                               [&](const Theme &t) { return t.name == u.name; });
        if (it != themes.end())
            *it = std::move(u);
        else
            themes.push_back(std::move(u));
    }
}

static std::vector<Theme> &allThemes() {
    static std::vector<Theme> themes;
    if (themes.empty()) {
        themes = buildThemes();
        mergeUserThemes(themes);
    }
    return themes;
}

const std::vector<Theme> &Themes::all() {
    return allThemes();
}

const Theme &Themes::byName(const QString &name) {
    for (const auto &t : all()) {
        if (t.name == name) return t;
    }
    return defaultTheme();
}

const Theme &Themes::defaultTheme() {
    return all().front();
}

QStringList Themes::names() {
    QStringList result;
    for (const auto &t : all()) {
        result.append(t.name);
    }
    return result;
}

bool Themes::isBuiltIn(const QString &name) {
    const std::vector<Theme> themes = buildThemes();
    return std::any_of(themes.begin(), themes.end(), [&name](const Theme &t) { return t.name == name; });
}

QString Themes::userDir() {
    return QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) + "/ants-terminal/themes";
}

QStringList Themes::userFiles() {
    const QDir dir(userDir());
    QStringList files = dir.entryList({"*.json"}, QDir::Files);
    for (QString &file : files) file = dir.filePath(file);
    return files;
}

// A value from a theme file, short enough to show.
static QString shown(const QJsonValue &value) {
    const QString text = value.isString() ? value.toString()
        : QString::fromUtf8(QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact)).chopped(1).mid(1);
    const QString line = text.simplified();
    return line.size() > 40 ? line.left(40) + u'…' : line;
}

ThemeFile Themes::readFile(const QString &path) {
    ThemeFile out;
    // ANTS-5082 — a theme is a few KB of JSON; an oversized file is not read
    // whole on the GUI thread. A FIFO would block it.
    constexpr qint64 kMaxBytes = 1024 * 1024;
    QFile f(path);
    if (!QFileInfo(path).isFile() || !f.open(QIODevice::ReadOnly)) {
        out.refusal = tr("The file cannot be read.");
        return out;
    }
    out.json = f.read(kMaxBytes + 1);
    if (out.json.size() > kMaxBytes) {
        out.json.clear();
        out.refusal = tr("The file is larger than 1 MB; a theme is a few kilobytes.");
        return out;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(out.json, &err);
    if (!doc.isObject()) {
        out.badJson = true;
        out.refusal = err.error == QJsonParseError::NoError
            ? tr("The file is not a theme: it is not a JSON object.")
            : tr("The file is not valid JSON: %1, at byte %2.").arg(err.errorString()).arg(err.offset);
        return out;
    }
    const QJsonObject obj = doc.object();
    const Theme dark = buildThemes().front();

    Theme th;
    th.isUserTheme = true;
    th.userFile = path;
    th.name = obj.value("name").toString();
    out.named = !th.name.trimmed().isEmpty();
    if (!out.named) {
        th.name = QFileInfo(path).completeBaseName();
        out.notes << tr("It has no name, so its file name is used.");
    }

    // A mistyped colour is an invalid QColor, which paints as black, so it
    // takes the fallback instead (ANTS-5082). A theme needs the colours the
    // Dark theme stands in for; the others are made from its own.
    const auto colour = [&](const char *key, const QColor &fallback, bool needed) {
        const QJsonValue v = obj.value(QLatin1String(key));
        const QColor c(v.toString());
        if (v.isString() && c.isValid()) {
            // See-through text would pass the contrast check and not be seen.
            if (c.alpha() < 255) out.notes << tr("“%1” is see-through (%2), so Ants makes it solid.").arg(QLatin1String(key), shown(v));
            return QColor(c.rgb());
        }
        const QString instead = needed ? tr("the Dark theme's is used")
                                       : tr("one made from the theme's other colours is used");
        if (!v.isUndefined())
            out.notes << tr("“%1” is not a colour (%2), so %3.").arg(QLatin1String(key), shown(v), instead);
        else if (needed)
            out.notes << tr("It has no “%1”, so %2.").arg(QLatin1String(key), instead);
        return QColor(fallback.rgb());
    };
    th.bgPrimary = colour("bg_primary", dark.bgPrimary, true);
    th.bgSecondary = colour("bg_secondary", th.bgPrimary.darker(120), false);
    th.textPrimary = colour("text_primary", dark.textPrimary, true);
    th.textSecondary = colour("text_secondary", th.textPrimary.darker(130), false);
    th.accent = colour("accent", dark.accent, true);
    th.border = colour("border", th.bgPrimary.lighter(150), false);
    th.cursor = colour("cursor", th.accent, false);

    // The terminal's colours are optional. A missing one takes the standard
    // colour: Dark's would be too pale on a light background.
    const QJsonValue ansi = obj.value("ansi");
    const QJsonArray palette = ansi.toArray();
    int good = 0;
    for (int i = 0; i < 16; ++i) {
        const QColor c(palette.at(i).toString());
        good += c.isValid();
        th.ansi[i] = c.isValid() ? QColor(c.rgb()) : QColor(inlineimage::kAnsi16[i]);
    }
    if (ansi.isUndefined())
        out.notes << tr("It sets no terminal colours, so the standard ones are used.");
    else if (good < 16)
        out.notes << tr("It sets %1 of the 16 terminal colours; the standard ones are used for the rest.").arg(good);
    if (palette.size() > 16)
        out.notes << tr("It lists %1 terminal colours; only the first 16 are used.").arg(palette.size());

    QStringList unknown = obj.keys();
    for (const char *key : {"name", "bg_primary", "bg_secondary", "text_primary", "text_secondary", "accent",
                            "border", "cursor", "ansi"})
        unknown.removeAll(QLatin1String(key));
    if (!unknown.isEmpty()) {
        constexpr int kNamed = 8;
        QStringList named;
        for (const QString &key : unknown.first(std::min<qsizetype>(kNamed, unknown.size()))) named << shown(key);
        out.notes << (unknown.size() > kNamed
            ? tr("Ants does not use these parts of it: %1 and %2 more.").arg(named.join(", "), QString::number(unknown.size() - kNamed))
            : tr("Ants does not use these parts of it: %1.").arg(named.join(", ")));
    }

    // ANTS-1767 — a pair that is hard to read is reported, not refused. 3:1 is
    // the WCAG AA floor for large text, 4.5:1 for normal text.
    const double contrast = wcagContrast(th.textPrimary, th.bgPrimary);
    if (contrast < 3.0)
        out.notes << tr("Its text is hard to read on its background: the contrast is %1 to 1, and 4.5 or more reads well.")
                         .arg(contrast, 0, 'f', 1);
    out.theme = th;
    return out;
}

std::vector<Theme> Themes::loadUserThemes() {
    std::vector<Theme> result;
    for (const QString &path : userFiles()) {
        ThemeFile read = readFile(path);
        const QStringList said = read.theme ? read.notes : QStringList{read.refusal};
        for (const QString &line : said)
            qWarning("Ants: user theme %s: %s", qUtf8Printable(path), qUtf8Printable(line));
        if (read.theme) result.push_back(std::move(*read.theme));
        // The bad file is set aside, so it stops failing at every launch, its
        // text survives, and a good one can take its name. Renamed, not copied:
        // configbackup.h's rotateCorruptFileAside copies, which would leave the
        // bad file to fail and be copied again.
        if (read.badJson)
            QFile::rename(path, path + QStringLiteral(".corrupt.%1").arg(QDateTime::currentSecsSinceEpoch()));
    }
    return result;
}

void Themes::reload() {
    auto &themes = allThemes();
    themes = buildThemes();
    mergeUserThemes(themes);
}
