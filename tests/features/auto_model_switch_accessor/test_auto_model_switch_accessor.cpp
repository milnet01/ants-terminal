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
