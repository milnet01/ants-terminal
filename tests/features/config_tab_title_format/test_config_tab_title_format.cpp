// ANTS-1764 — tab_title_format is a fixed enum: validate getter + setter.
//
// INV-1 getter falls back to "title" for unknown stored strings.
// INV-2 setter rejects unknown values (prior valid value survives).
// INV-3 each of the four valid values round-trips.

#include "config.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QString>
#include <QTemporaryDir>
#include "../../_support/xdg_guard.h"

namespace {

QString configJsonPath() {
    return QStandardPaths::writableLocation(QStandardPaths::ConfigLocation)
           + "/ants-terminal/config.json";
}

}  // namespace

TEST(ConfigTabTitleFormat, INV3_DefaultAndRoundTrip) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());

    {
        Config cfg;
        EXPECT_EQ(cfg.tabTitleFormat(), QStringLiteral("title"));  // default
    }

    // "title" is the default, so it goes last: its read-back then differs
    // from the value stored before it.
    for (const QString &v : {QStringLiteral("cwd"), QStringLiteral("process"),
                             QStringLiteral("cwd-process"),
                             QStringLiteral("title")}) {
        { Config a; a.setTabTitleFormat(v); }
        { Config b; EXPECT_EQ(b.tabTitleFormat(), v); }
    }
}

TEST(ConfigTabTitleFormat, INV2_SetterRejectsUnknown) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());

    { Config a; a.setTabTitleFormat(QStringLiteral("cwd")); }
    { Config b; b.setTabTitleFormat(QStringLiteral("garbage-not-a-format")); }
    {
        Config c;
        // The garbage write must be a no-op; the prior valid value survives.
        EXPECT_EQ(c.tabTitleFormat(), QStringLiteral("cwd"));
    }
}

TEST(ConfigTabTitleFormat, INV1_GetterFallbackOnHandEdit) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_CONFIG_HOME", tmp.path().toUtf8());

    // Materialise config.json via a save, then hand-edit a garbage value
    // directly (bypassing the setter — mimics a forward-version write).
    { Config a; a.setTabTitleFormat(QStringLiteral("process")); }

    const QString path = configJsonPath();
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
    f.close();
    obj["tab_title_format"] = QStringLiteral("garbage-not-a-format");
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(QJsonDocument(obj).toJson());
    f.close();

    Config b;
    EXPECT_EQ(b.tabTitleFormat(), QStringLiteral("title"));  // fallback
}
