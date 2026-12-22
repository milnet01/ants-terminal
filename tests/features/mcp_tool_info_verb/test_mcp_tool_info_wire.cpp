// ANTS-5807, ANTS-6829 — tool_info answered by a real `ants-mcpd --call`.
// Contract: spec.md here.

#include <gtest/gtest.h>

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#if !defined(ANTS_SOURCE_DIR) || !defined(ANTS_MCPD_BIN)
#error "ANTS_SOURCE_DIR and ANTS_MCPD_BIN compile definitions required"
#endif

namespace {

// stdout of `ants-mcpd --call tool_info <json>`, with its own config and data
// directories. A run that does not exit fails the case.
QByteArray callToolInfo(const char *json) {
    QTemporaryDir cfg, data;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("XDG_CONFIG_HOME"), cfg.path());
    env.insert(QStringLiteral("XDG_DATA_HOME"), data.path());
    QProcess p;
    p.setProcessEnvironment(env);
    p.setWorkingDirectory(QStringLiteral(ANTS_SOURCE_DIR));
    p.start(QStringLiteral(ANTS_MCPD_BIN),
            {QStringLiteral("--call"), QStringLiteral("tool_info"), QString::fromUtf8(json)});
    p.closeWriteChannel();
    const bool finished = p.waitForFinished(20000);
    if (!finished) {
        p.kill();
        p.waitForFinished(2000);
    }
    EXPECT_TRUE(finished) << "stderr=" << p.readAllStandardError().toStdString();
    return p.readAllStandardOutput().trimmed();
}

}  // namespace

// ANTS-5807 — the catalog says whether two calls to one verb can overlap,
// since it is the call a caller makes before dispatching verbs in parallel.
TEST(mcp_tool_info_verb, Ants5807CatalogStatesConcurrency) {
    const QByteArray out = callToolInfo(R"({"catalog":true})");
    const QJsonObject body = QJsonDocument::fromJson(out).object();
    ASSERT_TRUE(body.value(QStringLiteral("ok")).toBool()) << out.toStdString();
    const QString c = body.value(QStringLiteral("concurrency")).toString();
    EXPECT_TRUE(c.contains(QStringLiteral("one at a time"))
                && c.contains(QStringLiteral("last writer")))
        << "catalog concurrency note: " << c.toStdString();
}

// ANTS-6829 — tool_info {name, op} returns one op's slice through a real
// server: the arguments that op uses, and not those only other ops use.
TEST(mcp_tool_info_verb, Ants6829ToolInfoServesOneOp) {
    const QByteArray whole = callToolInfo(R"({"name":"roadmap_log"})");
    const QByteArray slice = callToolInfo(R"({"name":"roadmap_log","op":"append"})");
    const QJsonObject body = QJsonDocument::fromJson(slice).object();
    ASSERT_TRUE(body.value(QStringLiteral("ok")).toBool()) << slice.toStdString();
    const QJsonObject props = body.value(QStringLiteral("inputSchema")).toObject()
                                  .value(QStringLiteral("properties")).toObject();
    EXPECT_TRUE(props.contains(QStringLiteral("before_id")));
    EXPECT_FALSE(props.contains(QStringLiteral("amendments")))
        << "an amend_field_batch-only argument was kept";
    EXPECT_FALSE(body.value(QStringLiteral("op_detail")).toString().isEmpty());
    EXPECT_LT(slice.size() * 2, whole.size())
        << "the slice is not much smaller than the whole descriptor";
}
