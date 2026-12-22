// ANTS-7427 (F232) — whether the auto model switch is on is read through
// Config::claudeAutoModelSwitchEnabled(), never out of claudeAutoModel()'s
// JSON by its "switch_enabled" key. See spec.md.

#include "config.h"

#include <gtest/gtest.h>
#include "../../_support/xdg_guard.h"

#include <QDirIterator>
#include <QFile>
#include <QRegularExpression>
#include <QStringList>
#include <QTemporaryDir>

// INV-1 — no source file reads the key out of the JSON object.
TEST(AutoModelSwitchAccessor, Inv1NoRawKeyRead) {
    const QRegularExpression raw(
        QStringLiteral(R"(\.value\(\s*(QStringLiteral\(\s*)?"switch_enabled")"));
    QStringList hits;
    int scanned = 0;
    QDirIterator it(QStringLiteral(ANTS_SRC_DIR), {QStringLiteral("*.cpp")},
                    QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        QFile f(it.next());
        ASSERT_TRUE(f.open(QIODevice::ReadOnly)) << qPrintable(f.fileName());
        ++scanned;
        const QString text = QString::fromUtf8(f.readAll());
        if (raw.match(text).hasMatch()) hits << f.fileName();
    }
    EXPECT_GT(scanned, 0) << "no source files found under ANTS_SRC_DIR";
    EXPECT_TRUE(hits.isEmpty()) << "raw switch_enabled reads in:\n"
                                << qPrintable(hits.join(QLatin1Char('\n')));
}

// INV-2 — the accessor and the envelope agree, for both values, after a reload.
TEST(AutoModelSwitchAccessor, Inv2AccessorMatchesEnvelope) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());

    { Config a; EXPECT_FALSE(a.claudeAutoModelSwitchEnabled()); }   // default off
    for (const bool on : {true, false}) {
        { Config w; w.setClaudeAutoModelSwitch(on); }
        Config r;
        EXPECT_EQ(r.claudeAutoModelSwitchEnabled(), on);
        EXPECT_EQ(r.claudeAutoModel().value(QStringLiteral("switch_enabled")).toBool(), on);
    }
}

// ANTS-1976 — claudeAutoModel() surfaces "debug" defaulting FALSE on a fresh
// config; writing claude.auto_model_debug:true reads through. Locks the
// config-key name the auto-switcher debug trace gates on.
TEST(AutoModelSwitchAccessor, DebugSurfacesAndDefaultsFalse) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());
    {
        Config cfg;
        EXPECT_FALSE(cfg.claudeAutoModel().value("debug").toBool())
            << "debug must default false on a fresh config";
    }
    // Write config.json with the key set true under the isolated XDG dir.
    const QString cfgDir = tmp.path() + QStringLiteral("/ants-terminal");
    ASSERT_TRUE(QDir().mkpath(cfgDir));
    QFile f(cfgDir + QStringLiteral("/config.json"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("{\"claude.auto_model_debug\": true}\n");
    f.close();

    Config cfg2;
    EXPECT_TRUE(cfg2.claudeAutoModel().value("debug").toBool())
        << "claude.auto_model_debug:true must surface as debug:true";
}
