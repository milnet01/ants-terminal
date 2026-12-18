// ANTS-7404 — one list of plugin permissions. Contract: spec.md beside this file.

#include "pluginpermissions.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

// INV-1
TEST(PluginPermissionList, EveryPermissionIsKnownAndDescribed) {
    for (const PluginPermission::Entry &e : PluginPermission::kAll) {
        const QString name = QString::fromLatin1(e.name);
        EXPECT_TRUE(PluginPermission::isKnown(name)) << e.name;
        EXPECT_FALSE(PluginPermission::describe(name).isEmpty()) << e.name;
    }
    EXPECT_FALSE(PluginPermission::isKnown(QStringLiteral("net")));
    EXPECT_FALSE(PluginPermission::isKnown(QString()));
}

// INV-2
TEST(PluginPermissionList, NoSourceSpellsAPermissionName) {
    for (const char *path : {SRC_LUAENGINE_CPP_PATH, SRC_PLUGINMANAGER_CPP_PATH,
                             SRC_SETTINGSDIALOG_CPP_PATH, SRC_MAINWINDOW_CPP_PATH}) {
        const std::string src = ants_test::stripComments(ants_test::slurpFile(path));
        ASSERT_FALSE(src.empty()) << path;
        for (const PluginPermission::Entry &e : PluginPermission::kAll) {
            if (std::string(e.name) == PluginPermission::kSettings) continue;
            const std::string literal = '"' + std::string(e.name) + '"';
            EXPECT_EQ(src.find(literal), std::string::npos) << path << " spells " << literal;
        }
    }
}
