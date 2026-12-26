// Feature-conformance test for ANTS-1360 mcp_trace ring buffer.
// See tests/features/mcp_trace_ring_buffer/spec.md.

#include <gtest/gtest.h>

#include "claudeintegration.h"
#include "sessioncostverb.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

namespace {

QJsonObject simpleArgs() {
    QJsonObject o;
    o[QStringLiteral("caller_cwd")] = QStringLiteral("/proj/x");
    return o;
}

qint64 argBytesOf(const QJsonObject &args) {
    return QJsonDocument(args).toJson(QJsonDocument::Compact).size();
}

void recordOk(ClaudeIntegration &ci, const QString &tool,
              const QJsonObject &args, qint64 durationUs = 100,
              bool cacheHit = false) {
    ci.recordMcpTraceForTest(tool, args, argBytesOf(args), 64,
                             durationUs, cacheHit,
                             QStringLiteral("ok"));
}

}  // namespace

// INV-3 + INV-11 boundary — empty ring returns empty array with
// next_id == since and ring_size == 0.
TEST(McpTraceRingBuffer, EmptyRingReturnsEmpty) {
    ClaudeIntegration ci;
    const QJsonObject out = ci.queryMcpTraceForTest(/*since*/0,
                                                    /*limit*/50);
    EXPECT_TRUE(out.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(out.value(QStringLiteral("records")).toArray().size(), 0);
    EXPECT_EQ(out.value(QStringLiteral("next_id")).toInt(), 0);
    EXPECT_EQ(out.value(QStringLiteral("ring_size")).toInt(), 0);
    EXPECT_EQ(out.value(QStringLiteral("ring_capacity")).toInt(), 200);
}

// INV-2 + per-record shape — first record carries id=1 and the
// expected field set.
TEST(McpTraceRingBuffer, SingleRecordPreservesShape) {
    ClaudeIntegration ci;
    recordOk(ci, QStringLiteral("get_cwd"), simpleArgs());
    const QJsonObject out = ci.queryMcpTraceForTest(0, 50);
    const QJsonArray records = out.value(QStringLiteral("records"))
                                   .toArray();
    ASSERT_EQ(records.size(), 1);
    const QJsonObject r = records.at(0).toObject();
    EXPECT_EQ(r.value(QStringLiteral("id")).toInt(), 1);
    EXPECT_EQ(r.value(QStringLiteral("tool")).toString(),
              QStringLiteral("get_cwd"));
    EXPECT_EQ(r.value(QStringLiteral("result")).toString(),
              QStringLiteral("ok"));
    const QJsonObject argKeys = r.value(QStringLiteral("arg_keys"))
                                  .toObject();
    EXPECT_EQ(argKeys.value(QStringLiteral("caller_cwd")).toString(),
              QStringLiteral("string"));
}

// INV-2 — ids increment monotonically.
TEST(McpTraceRingBuffer, MonotonicIds) {
    ClaudeIntegration ci;
    for (int i = 0; i < 5; ++i) {
        recordOk(ci, QStringLiteral("get_cwd"), simpleArgs());
    }
    const QJsonObject out = ci.queryMcpTraceForTest(0, 50);
    const QJsonArray records = out.value(QStringLiteral("records"))
                                   .toArray();
    ASSERT_EQ(records.size(), 5);
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(records.at(i).toObject()
                  .value(QStringLiteral("id")).toInt(), i + 1);
    }
    EXPECT_EQ(out.value(QStringLiteral("next_id")).toInt(), 6);
}

// INV-1 — record past cap evicts the oldest; ids of the survivors
// are the most-recent 200 (51..250 after 250 inserts).
TEST(McpTraceRingBuffer, CapEvictsOldest) {
    ClaudeIntegration ci;
    for (int i = 0; i < 250; ++i) {
        recordOk(ci, QStringLiteral("get_cwd"), simpleArgs());
    }
    EXPECT_EQ(ci.mcpTraceSizeForTest(), 200);
    const QJsonObject out = ci.queryMcpTraceForTest(0, 200);
    const QJsonArray records = out.value(QStringLiteral("records"))
                                   .toArray();
    ASSERT_EQ(records.size(), 200);
    EXPECT_EQ(records.at(0).toObject()
              .value(QStringLiteral("id")).toInt(), 51);
    EXPECT_EQ(records.at(199).toObject()
              .value(QStringLiteral("id")).toInt(), 250);
}

// INV-3 — since filter is inclusive (id >= since).
TEST(McpTraceRingBuffer, SinceFilter) {
    ClaudeIntegration ci;
    for (int i = 0; i < 10; ++i) {
        recordOk(ci, QStringLiteral("get_cwd"), simpleArgs());
    }
    // since=5 returns ids 5..10 (six records).
    const QJsonObject out = ci.queryMcpTraceForTest(5, 50);
    const QJsonArray records = out.value(QStringLiteral("records"))
                                   .toArray();
    ASSERT_EQ(records.size(), 6);
    EXPECT_EQ(records.at(0).toObject()
              .value(QStringLiteral("id")).toInt(), 5);
    EXPECT_EQ(records.at(5).toObject()
              .value(QStringLiteral("id")).toInt(), 10);
    EXPECT_EQ(out.value(QStringLiteral("next_id")).toInt(), 11);
    // Empty result: next_id echoes since input.
    const QJsonObject empty = ci.queryMcpTraceForTest(11, 50);
    EXPECT_EQ(empty.value(QStringLiteral("records"))
                   .toArray().size(), 0);
    EXPECT_EQ(empty.value(QStringLiteral("next_id")).toInt(), 11);
}

// INV-4 — limit clamps the returned count (cap below available).
TEST(McpTraceRingBuffer, LimitClampsCount) {
    ClaudeIntegration ci;
    for (int i = 0; i < 20; ++i) {
        recordOk(ci, QStringLiteral("get_cwd"), simpleArgs());
    }
    const QJsonObject out = ci.queryMcpTraceForTest(0, 3);
    const QJsonArray records = out.value(QStringLiteral("records"))
                                   .toArray();
    ASSERT_EQ(records.size(), 3);
    EXPECT_EQ(records.at(0).toObject()
              .value(QStringLiteral("id")).toInt(), 1);
    EXPECT_EQ(records.at(2).toObject()
              .value(QStringLiteral("id")).toInt(), 3);
}

// INV-4 — limit < 1 clamps up to 1; limit > cap clamps down to cap.
TEST(McpTraceRingBuffer, LimitMinClamp) {
    ClaudeIntegration ci;
    for (int i = 0; i < 5; ++i) {
        recordOk(ci, QStringLiteral("get_cwd"), simpleArgs());
    }
    const QJsonObject zeroLim = ci.queryMcpTraceForTest(0, 0);
    EXPECT_EQ(zeroLim.value(QStringLiteral("records"))
                     .toArray().size(), 1);
    const QJsonObject hugeLim = ci.queryMcpTraceForTest(0, 999);
    EXPECT_EQ(hugeLim.value(QStringLiteral("records"))
                     .toArray().size(), 5);
}

// INV-5 — mcp_trace records itself NEVER.
TEST(McpTraceRingBuffer, NoSelfRecording) {
    ClaudeIntegration ci;
    ci.recordMcpTraceForTest(QStringLiteral("mcp_trace"), QJsonObject{},
                             0, 0, 0, false, QStringLiteral("ok"));
    EXPECT_EQ(ci.mcpTraceSizeForTest(), 0);
    // ...and other tools after still get id=1 (next id not bumped).
    recordOk(ci, QStringLiteral("get_cwd"), simpleArgs());
    const QJsonObject out = ci.queryMcpTraceForTest(0, 10);
    ASSERT_EQ(out.value(QStringLiteral("records")).toArray().size(), 1);
    EXPECT_EQ(out.value(QStringLiteral("records")).toArray()
              .at(0).toObject().value(QStringLiteral("id")).toInt(), 1);
}

// INV-7 — unknown-tool dispatch records too.
TEST(McpTraceRingBuffer, UnknownToolStillRecorded) {
    ClaudeIntegration ci;
    ci.recordMcpTraceForTest(QStringLiteral("nonexistent_tool"),
                             simpleArgs(), argBytesOf(simpleArgs()),
                             0, 25, false,
                             QStringLiteral("tool_not_found"));
    const QJsonObject out = ci.queryMcpTraceForTest(0, 10);
    const QJsonArray records = out.value(QStringLiteral("records"))
                                   .toArray();
    ASSERT_EQ(records.size(), 1);
    const QJsonObject r = records.at(0).toObject();
    EXPECT_EQ(r.value(QStringLiteral("result")).toString(),
              QStringLiteral("tool_not_found"));
    EXPECT_EQ(r.value(QStringLiteral("id")).toInt(), 1);
}

// INV-7 / INV-12 — the dispatcher itself records an unknown tool, with no
// reply bytes.
TEST(McpTraceRingBuffer, UnknownToolDispatchIsRecorded) {
    ClaudeIntegration ci;
    McpReplyChannel out([](const QByteArray &) {}, [] {}, [] { return true; });
    ci.handleMcpLine(
        QJsonDocument(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 1},
            {QStringLiteral("method"), QStringLiteral("tools/call")},
            {QStringLiteral("params"),
             QJsonObject{{QStringLiteral("name"), QStringLiteral("nonexistent_tool")},
                         {QStringLiteral("arguments"), simpleArgs()}}}})
            .toJson(QJsonDocument::Compact),
        &out);
    const QJsonArray records = ci.queryMcpTraceForTest(0, 10)
                                   .value(QStringLiteral("records")).toArray();
    ASSERT_EQ(records.size(), 1);
    const QJsonObject r = records.at(0).toObject();
    EXPECT_EQ(r.value(QStringLiteral("tool")).toString(),
              QStringLiteral("nonexistent_tool"));
    EXPECT_EQ(r.value(QStringLiteral("result")).toString(),
              QStringLiteral("tool_not_found"));
    EXPECT_EQ(r.value(QStringLiteral("resp_bytes")).toInt(-1), 0);
    EXPECT_GE(r.value(QStringLiteral("duration_us")).toInt(-1), 0);
}

// INV-6 — arg_keys carries shape only; no value text.
TEST(McpTraceRingBuffer, ArgRedactionShapeOnly) {
    ClaudeIntegration ci;
    QJsonObject args;
    args[QStringLiteral("tab_id")] = 3;
    args[QStringLiteral("text")] = QStringLiteral("super-secret-payload");
    recordOk(ci, QStringLiteral("send-text"), args);
    const QJsonObject out = ci.queryMcpTraceForTest(0, 10);
    const QJsonObject r = out.value(QStringLiteral("records"))
                              .toArray().at(0).toObject();
    const QString serialised = QString::fromUtf8(
        QJsonDocument(r).toJson(QJsonDocument::Compact));
    EXPECT_FALSE(serialised.contains(
        QStringLiteral("super-secret-payload")))
        << "raw value leaked: " << serialised.toStdString();
    const QJsonObject argKeys = r.value(QStringLiteral("arg_keys"))
                                   .toObject();
    EXPECT_EQ(argKeys.value(QStringLiteral("tab_id")).toString(),
              QStringLiteral("int"));
    EXPECT_EQ(argKeys.value(QStringLiteral("text")).toString(),
              QStringLiteral("string"));
}

// INV-6 — args_sha16 is deterministic for identical args.
TEST(McpTraceRingBuffer, ArgsSha16IsDeterministic) {
    ClaudeIntegration ci;
    QJsonObject args;
    args[QStringLiteral("caller_cwd")] = QStringLiteral("/proj/x");
    args[QStringLiteral("limit")] = 50;
    recordOk(ci, QStringLiteral("tab_list"), args);
    recordOk(ci, QStringLiteral("tab_list"), args);
    const QJsonObject out = ci.queryMcpTraceForTest(0, 10);
    const QJsonArray records = out.value(QStringLiteral("records"))
                                   .toArray();
    ASSERT_EQ(records.size(), 2);
    EXPECT_EQ(records.at(0).toObject()
              .value(QStringLiteral("args_sha16")).toString(),
              records.at(1).toObject()
              .value(QStringLiteral("args_sha16")).toString());
}

// INV-8 — cache_hit input flag propagates to the record verbatim.
TEST(McpTraceRingBuffer, CacheHitFlagPropagates) {
    ClaudeIntegration ci;
    recordOk(ci, QStringLiteral("tab_list"), simpleArgs(),
             /*durationUs*/2, /*cacheHit*/true);
    const QJsonObject out = ci.queryMcpTraceForTest(0, 10);
    const QJsonObject r = out.value(QStringLiteral("records"))
                              .toArray().at(0).toObject();
    EXPECT_TRUE(r.value(QStringLiteral("cache_hit")).toBool());

    // A record that hard-codes true would pass the check above alone.
    recordOk(ci, QStringLiteral("tab_list"), simpleArgs(),
             /*durationUs*/2, /*cacheHit*/false);
    const QJsonValue miss = ci.queryMcpTraceForTest(0, 10)
                                .value(QStringLiteral("records"))
                                .toArray().at(1).toObject()
                                .value(QStringLiteral("cache_hit"));
    EXPECT_TRUE(miss.isBool() && !miss.toBool());
}

// INV-11 — wrap detection fires after eviction; does NOT fire on
// an exactly-full but pristine ring (since=0 + records[0].id==1).
TEST(McpTraceRingBuffer, WrapDetectableViaRingSize) {
    ClaudeIntegration ci;
    // 250 inserts → ring wrapped (first 50 evicted).
    for (int i = 0; i < 250; ++i) {
        recordOk(ci, QStringLiteral("get_cwd"), simpleArgs());
    }
    const QJsonObject wrapped = ci.queryMcpTraceForTest(0, 200);
    const QJsonArray wrappedRecs = wrapped.value(QStringLiteral("records"))
                                          .toArray();
    const int capacity = wrapped.value(QStringLiteral("ring_capacity"))
                                .toInt();
    const int size = wrapped.value(QStringLiteral("ring_size")).toInt();
    EXPECT_EQ(size, capacity);
    // 250 inserts into a `capacity`-deep ring evict the oldest
    // (250 - capacity) records, so records[0].id is the first
    // survivor. Precise mirror of the pristine id==1 co-test below.
    EXPECT_EQ(wrappedRecs.at(0).toObject()
              .value(QStringLiteral("id")).toInt(),
              250 - capacity + 1);  // wrap detected: oldest evicted.

    // Boundary co-test: exactly 200 inserts → full but pristine.
    ClaudeIntegration ci2;
    for (int i = 0; i < 200; ++i) {
        recordOk(ci2, QStringLiteral("get_cwd"), simpleArgs());
    }
    const QJsonObject full = ci2.queryMcpTraceForTest(0, 200);
    const QJsonArray fullRecs = full.value(QStringLiteral("records"))
                                    .toArray();
    EXPECT_EQ(full.value(QStringLiteral("ring_size")).toInt(),
              full.value(QStringLiteral("ring_capacity")).toInt());
    // records[0].id == 1 == max(since=0, 1) → NO wrap.
    EXPECT_EQ(fullRecs.at(0).toObject()
              .value(QStringLiteral("id")).toInt(), 1);
}

// INV-3 — polling client tracks the cursor without gaps.
TEST(McpTraceRingBuffer, NextIdContinuityWithoutWrap) {
    ClaudeIntegration ci;
    for (int i = 0; i < 10; ++i) {
        recordOk(ci, QStringLiteral("get_cwd"), simpleArgs());
    }
    const QJsonObject first = ci.queryMcpTraceForTest(0, 100);
    const qint64 nextId = first.value(QStringLiteral("next_id")).toInt();
    EXPECT_EQ(nextId, 11);
    const QJsonObject second = ci.queryMcpTraceForTest(
        static_cast<quint64>(nextId), 100);
    EXPECT_EQ(second.value(QStringLiteral("records"))
                    .toArray().size(), 0);
    EXPECT_EQ(second.value(QStringLiteral("next_id")).toInt(),
              nextId);
    // Now record one more — next poll picks it up with id==nextId.
    recordOk(ci, QStringLiteral("get_cwd"), simpleArgs());
    const QJsonObject third = ci.queryMcpTraceForTest(
        static_cast<quint64>(nextId), 100);
    ASSERT_EQ(third.value(QStringLiteral("records"))
                   .toArray().size(), 1);
    EXPECT_EQ(third.value(QStringLiteral("records")).toArray()
              .at(0).toObject().value(QStringLiteral("id")).toInt(),
              nextId);
}

// INV-12 — failure records carry resp_bytes:0 + non-negative
// duration_us.
TEST(McpTraceRingBuffer, FailurePathRespBytesZero) {
    ClaudeIntegration ci;
    ci.recordMcpTraceForTest(QStringLiteral("nonexistent"),
                             simpleArgs(), argBytesOf(simpleArgs()),
                             /*respBytes*/0, /*durationUs*/15, false,
                             QStringLiteral("tool_not_found"));
    const QJsonObject out = ci.queryMcpTraceForTest(0, 10);
    const QJsonObject r = out.value(QStringLiteral("records"))
                              .toArray().at(0).toObject();
    EXPECT_EQ(r.value(QStringLiteral("resp_bytes")).toInt(), 0);
    EXPECT_GE(r.value(QStringLiteral("duration_us")).toInt(), 0);
    EXPECT_EQ(r.value(QStringLiteral("result")).toString(),
              QStringLiteral("tool_not_found"));
}

// ANTS-2135 — raw_bytes (the inbound JSON-RPC frame size) is emitted and
// round-trips. It is DISTINCT from arg_bytes (the post-parse `arguments`
// object): wiring it into the ring is what makes a large-body drop diagnosable
// from mcp_trace alone.
TEST(McpTraceRingBuffer, RawBytesFieldRoundTrips) {
    ClaudeIntegration ci;
    // A healthy call: a ~4 KB inbound frame carrying a ~3.9 KB arguments body.
    ci.recordMcpTraceForTest(QStringLiteral("roadmap_log"), simpleArgs(),
                             /*argBytes*/3900, /*respBytes*/64,
                             /*durationUs*/100, /*cacheHit*/false,
                             QStringLiteral("ok"), /*rawBytes*/4096);
    const QJsonObject out = ci.queryMcpTraceForTest(0, 10);
    const QJsonObject r = out.value(QStringLiteral("records"))
                              .toArray().at(0).toObject();
    ASSERT_TRUE(r.contains(QStringLiteral("raw_bytes")));
    EXPECT_EQ(r.value(QStringLiteral("raw_bytes")).toInt(), 4096);
    EXPECT_EQ(r.value(QStringLiteral("arg_bytes")).toInt(), 3900);
}

// ANTS-2135 — the upstream-drop signature is observable: a refused call whose
// arguments arrived as `{}` records arg_bytes==2 with a SMALL raw_bytes (the
// whole body never reached Ants ⇒ upstream serialisation, not an Ants-side
// loss, which would instead show a LARGE raw_bytes alongside arg_bytes==2).
TEST(McpTraceRingBuffer, RawBytesExposesUpstreamDropSignature) {
    ClaudeIntegration ci;
    // The {}-arrived case: tiny frame, 2-byte args, caller_cwd_required.
    ci.recordMcpTraceForTest(QStringLiteral("roadmap_log"), QJsonObject{},
                             /*argBytes*/2, /*respBytes*/0,
                             /*durationUs*/30, /*cacheHit*/false,
                             QStringLiteral("caller_cwd_required"),
                             /*rawBytes*/180);
    const QJsonObject out = ci.queryMcpTraceForTest(0, 10);
    const QJsonObject r = out.value(QStringLiteral("records"))
                              .toArray().at(0).toObject();
    EXPECT_EQ(r.value(QStringLiteral("arg_bytes")).toInt(), 2);
    // raw_bytes is the small envelope only (no body) — the upstream-drop tell.
    EXPECT_EQ(r.value(QStringLiteral("raw_bytes")).toInt(), 180);
    EXPECT_LT(r.value(QStringLiteral("raw_bytes")).toInt(), 1024);
    EXPECT_EQ(r.value(QStringLiteral("result")).toString(),
              QStringLiteral("caller_cwd_required"));
}

// ANTS-2135 — non-socket callers (the test seam's default, and any future
// caller without a frame) record raw_bytes == -1 (the "not captured"
// sentinel), never a misleading 0 that would read as a zero-byte frame.
TEST(McpTraceRingBuffer, RawBytesDefaultsToNotCaptured) {
    ClaudeIntegration ci;
    recordOk(ci, QStringLiteral("get_cwd"), simpleArgs());  // no rawBytes arg
    const QJsonObject out = ci.queryMcpTraceForTest(0, 10);
    const QJsonObject r = out.value(QStringLiteral("records"))
                              .toArray().at(0).toObject();
    EXPECT_EQ(r.value(QStringLiteral("raw_bytes")).toInt(), -1);
}

// INV-6 — nested objects report `object<N>` without recursing into
// inner keys; no inner-value leak.
TEST(McpTraceRingBuffer, NestedArgsShapeOnly) {
    ClaudeIntegration ci;
    QJsonObject inner;
    inner[QStringLiteral("inner_key")] = QStringLiteral("secret-data");
    inner[QStringLiteral("count")] = 3;
    QJsonObject args;
    args[QStringLiteral("outer")] = inner;
    recordOk(ci, QStringLiteral("workspace_search"), args);
    const QJsonObject out = ci.queryMcpTraceForTest(0, 10);
    const QJsonObject r = out.value(QStringLiteral("records"))
                              .toArray().at(0).toObject();
    const QString serialised = QString::fromUtf8(
        QJsonDocument(r).toJson(QJsonDocument::Compact));
    EXPECT_FALSE(serialised.contains(
        QStringLiteral("secret-data")));
    EXPECT_FALSE(serialised.contains(
        QStringLiteral("inner_key")));
    const QJsonObject argKeys = r.value(QStringLiteral("arg_keys"))
                                   .toObject();
    EXPECT_EQ(argKeys.value(QStringLiteral("outer")).toString(),
              QStringLiteral("object<2>"));
}

// INV-13 — a call keeps the client's id for it, and a set of ids narrows the
// reply to those calls.
TEST(McpTraceRingBuffer, Ants4937CallsAreToldApartByToolUse) {
    ClaudeIntegration ci;
    McpReplyChannel out([](const QByteArray &) {}, [] {}, [] { return true; });
    const auto call = [&](const QJsonObject &meta) {
        QJsonObject params{{QStringLiteral("name"), QStringLiteral("nonexistent_tool")},
                           {QStringLiteral("arguments"), simpleArgs()}};
        if (!meta.isEmpty()) params[QStringLiteral("_meta")] = meta;
        ci.handleMcpLine(QJsonDocument(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                                   {QStringLiteral("id"), 1},
                                                   {QStringLiteral("method"), QStringLiteral("tools/call")},
                                                   {QStringLiteral("params"), params}})
                             .toJson(QJsonDocument::Compact),
                         &out);
    };
    const QString key = QStringLiteral("claudecode/toolUseId");
    call({{key, QStringLiteral("toolu_main")}});
    call({{key, QStringLiteral("toolu_helper")}});
    call({});
    call({{key, QString(5000, QLatin1Char('x'))}});

    const QJsonArray all = ci.queryMcpTraceForTest(0, 10).value(QStringLiteral("records")).toArray();
    ASSERT_EQ(all.size(), 4);
    EXPECT_EQ(all.at(0).toObject().value(QStringLiteral("tool_use_id")).toString(),
              QStringLiteral("toolu_main"));
    EXPECT_FALSE(all.at(2).toObject().contains(QStringLiteral("tool_use_id")));
    EXPECT_EQ(all.at(3).toObject().value(QStringLiteral("tool_use_id")).toString().size(), 128);

    // The limit counts the calls kept, not the ones passed over.
    const QSet<QString> helper{QStringLiteral("toolu_helper")};
    const QJsonObject kept = ci.queryMcpTraceForTest(0, 1, &helper);
    const QJsonArray rows = kept.value(QStringLiteral("records")).toArray();
    ASSERT_EQ(rows.size(), 1);
    EXPECT_EQ(rows.at(0).toObject().value(QStringLiteral("id")).toInt(), 2);
    const QSet<QString> none;
    EXPECT_TRUE(ci.queryMcpTraceForTest(0, 10, &none)
                    .value(QStringLiteral("records")).toArray().isEmpty());
}

// INV-13 — a helper agent's ids are read from its own transcript.
TEST(McpTraceRingBuffer, Ants4937HelperIdsComeFromItsTranscript) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString helpers = tmp.path()
        + QStringLiteral("/-proj-x/11111111-2222-3333-4444-555555555555/subagents");
    ASSERT_TRUE(QDir().mkpath(helpers));
    QFile f(helpers + QStringLiteral("/agent-abc123.jsonl"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(R"({"type":"user","message":{"role":"user","content":"a \"tool_use\" in prose"}})" "\n"
            R"({"type":"assistant","message":{"content":[{"type":"text","text":"x"},{"type":"tool_use","id":"toolu_1","name":"a"},{"type":"tool_use","id":"toolu_2","name":"b"}]}})" "\n"
            R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_other"}]}})" "\n");
    f.close();
    const auto ids = [&](const char *agent, QJsonObject *refusal) {
        return SessionCost::agentToolUses({tmp.path()}, QStringLiteral("/proj/x"),
                                          QString::fromLatin1(agent), refusal);
    };
    const QSet<QString> want{QStringLiteral("toolu_1"), QStringLiteral("toolu_2")};
    QJsonObject ok, missing, bad;
    EXPECT_EQ(ids("agent-abc123", &ok), want);
    EXPECT_EQ(ids("abc123", &ok), want);
    EXPECT_TRUE(ok.isEmpty());
    EXPECT_TRUE(ids("agent-zzz999", &missing).isEmpty());
    EXPECT_EQ(missing.value(QStringLiteral("code")).toString(), QStringLiteral("not_found"));
    QJsonObject nowhere;
    EXPECT_TRUE(SessionCost::agentToolUses({tmp.path()}, QString(), QStringLiteral("agent-abc123"),
                                           &nowhere).isEmpty());
    EXPECT_EQ(nowhere.value(QStringLiteral("code")).toString(), QStringLiteral("caller_cwd_required"));
    EXPECT_TRUE(ids("../../etc/passwd", &bad).isEmpty());
    EXPECT_EQ(bad.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
}
