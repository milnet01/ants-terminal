// ANTS-7426 — the tools/list enums for a roadmap kind and a changelog
// category are built from the lists the writers validate against, so the
// two cannot drift apart. See spec.md.

#include "changeloglog.h"
#include "claudeintegration.h"
#include "roadmapparse.h"

#include <gtest/gtest.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStringList>

namespace {

// One property's enum in `tool`'s schema, as tools/list sends it.
QStringList enumOf(const QString &tool, const QString &prop) {
    ClaudeIntegration ci;
    QByteArray line;
    McpReplyChannel out([&line](const QByteArray &l) { line = l; }, [] {},
                        [] { return true; });
    ci.handleMcpLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})", &out);
    const QJsonArray tools = QJsonDocument::fromJson(line).object()
        .value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("tools")).toArray();
    QStringList words;
    for (const QJsonValue &v : tools) {
        const QJsonObject t = v.toObject();
        if (t.value(QStringLiteral("name")).toString() != tool) continue;
        for (const QJsonValue &e : t.value(QStringLiteral("inputSchema")).toObject()
                 .value(QStringLiteral("properties")).toObject()
                 .value(prop).toObject().value(QStringLiteral("enum")).toArray())
            words << e.toString();
    }
    return words;
}

}  // namespace

TEST(McpSchemaCanonicalEnums, Inv1RoadmapLogKind) {
    const QStringList kinds = enumOf(QStringLiteral("roadmap_log"), QStringLiteral("kind"));
    ASSERT_FALSE(kinds.isEmpty()) << "roadmap_log has no kind enum";
    EXPECT_TRUE(QSet<QString>(kinds.cbegin(), kinds.cend()) ==
                RoadmapParse::canonicalKinds())
        << "the kind enum and canonicalKinds() differ";
    QStringList sorted = kinds;
    sorted.sort();
    EXPECT_EQ(kinds.join(u',').toStdString(), sorted.join(u',').toStdString())
        << "the kind enum is not sorted";
}

TEST(McpSchemaCanonicalEnums, Inv2ChangelogCategory) {
    for (const char *tool : {"changelog_log", "changelog_query"}) {
        EXPECT_EQ(enumOf(QLatin1String(tool), QStringLiteral("category"))
                      .join(u',').toStdString(),
                  ChangelogLog::canonicalCategories().join(u',').toStdString())
            << tool;
    }
}
