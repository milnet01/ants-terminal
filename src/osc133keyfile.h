// ANTS-6441 — where the OSC 133 HMAC key lives, and which source wins.
// Contract: docs/specs/ANTS-6441-osc133-key-file.md § 4.1, § 4.2.
//
// The shell hooks (packaging/shell-integration/ants-osc133.{bash,zsh}) apply
// the same rule; change the two together.

#pragma once

#include <QByteArray>
#include <QFile>
#include <QStandardPaths>
#include <QString>

// The longest key accepted, here and by ants-osc133-sign (ANTS-7257).
inline constexpr qsizetype kOsc133MaxKeyBytes = 4096;

// $XDG_CONFIG_HOME/ants-terminal/osc133.key (XDG_CONFIG_HOME defaults to
// ~/.config).
inline QString osc133KeyFilePath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
        + QStringLiteral("/ants-terminal/osc133.key");
}

// The key file's first line when non-empty, else a non-empty
// $ANTS_OSC133_KEY, else empty (verifier off). An unreadable file counts as
// absent. A key over kOsc133MaxKeyBytes is refused with a warning and the
// verifier is off: the hooks cannot sign with it, so checking would reject
// every marker.
inline QByteArray osc133KeyFromSetup() {
    const auto capped = [](const QByteArray &key, const char *source) {
        if (key.size() <= kOsc133MaxKeyBytes) return key;
        qWarning("OSC 133 key from %s is over %lld bytes; prompt-mark signing is off. "
                 "Make a new key with the shell-integration setup.",
                 source, static_cast<long long>(kOsc133MaxKeyBytes));
        return QByteArray();
    };
    QFile f(osc133KeyFilePath());
    if (f.open(QIODevice::ReadOnly)) {
        const QByteArray key = f.readLine(64 * 1024).trimmed();
        if (!key.isEmpty()) return capped(key, "the key file");
    }
    return capped(qgetenv("ANTS_OSC133_KEY").trimmed(), "ANTS_OSC133_KEY");
}
