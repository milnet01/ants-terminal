// ANTS-1877 — roadmap_log op:append stable-prefix project hint.
// Source-grep style against cmdRoadmapLogAppend + the new helper.

#include "../../_support/expect.h"
#include "remotecontrol.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <string>

#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

}  // namespace

// INV-1 — file-missing vs unreadable distinguished by code.
TEST(roadmap_log_stable_prefix_hint, Inv1FileMissingVsUnreadable) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "counter_missing"),
           "INV-1: counter_missing code present");
    expect(contains(cpp, "stable_prefix_unsupported"),
           "INV-1: stable_prefix_unsupported code present");
    // Existing counter_read_failed retained for the "unreadable /
    // not-a-number" cases.
    expect(contains(cpp, "counter_read_failed"),
           "INV-1: counter_read_failed retained");
    EXPECT_EQ(0, expect_failures());

    // And each file state gets its own code. No counter file is written
    // until the last call.
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const auto put = [&tmp](const char *name, const QByteArray &body) {
        QFile f(tmp.filePath(QString::fromLatin1(name)));
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
               f.write(body) == body.size();
    };
    RemoteControl rc(nullptr);
    const auto appendCode = [&] {
        QJsonObject r;
        r["caller_cwd"] = tmp.path();
        r["section"]    = QStringLiteral("to-do");
        r["status"]     = QStringLiteral("planned");
        r["headline"]   = QStringLiteral("A new item.");
        r["kind"]       = QStringLiteral("fix");
        r["source"]     = QStringLiteral("test");
        return rc.cmdRoadmapLogAppendForTest(r)
            .object().value(QStringLiteral("code")).toString();
    };
    ASSERT_TRUE(put("ROADMAP.md", "# R\n\n## To Do\n\n- [ ] **Photo mode** x.\n"));
    EXPECT_EQ(appendCode(), QStringLiteral("counter_missing"));
    ASSERT_TRUE(put("ROADMAP.md", "# R\n\n## To Do\n\n- [ ] **Ts20-SP1** x.\n"));
    EXPECT_EQ(appendCode(), QStringLiteral("stable_prefix_unsupported"));
    ASSERT_TRUE(put(".roadmap-counter", "abc\n"));
    EXPECT_EQ(appendCode(), QStringLiteral("counter_read_failed"));
}

// INV-2 — sniffer helper present.
TEST(roadmap_log_stable_prefix_hint, Inv2SnifferContract) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "QString rlDetectStablePrefixId(const QString &markdown,"),
           "INV-2: rlDetectStablePrefixId helper present");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — envelope shape.
TEST(roadmap_log_stable_prefix_hint, Inv3StablePrefixEnvelope) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "detected_prefix_example"),
           "INV-3: detected_prefix_example field present");
    expect(contains(cpp, "env[\"follow_up\"] = QStringLiteral(\"ANTS-1905\")"),
           "INV-3: follow_up field with ANTS-1905 value present");
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — counter_missing hint includes the echo recipe.
TEST(roadmap_log_stable_prefix_hint, Inv4CounterMissingHint) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "echo 0 >"),
           "INV-4: counter_missing hint cites the echo recipe");
    EXPECT_EQ(0, expect_failures());
}
