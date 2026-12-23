// ANTS-2076 / ANTS-2077 — feature-conformance test for roadmap_log's
// counter-prefix fallback (project-dir / explicit id_prefix) and the
// dry_run preview on op:append + op:append_batch. Behavioural against the
// *ForTest entry points over a temp project, mirroring the
// roadmap_log_possible_duplicates harness. Spec:
// tests/features/roadmap_log_prefix_and_dry_run/spec.md.

#include <gtest/gtest.h>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include "remotecontrol.h"

namespace {

// A fresh roadmap: one id-LESS ants-v1 bullet so parseBullets returns a
// non-empty set (dodging the unrecognised_format gate) while leaving the
// counter-prefix sniffer with nothing to find → the leaf-dir fallback
// fires. fromUtf8 (not QStringLiteral) for the 📋 UTF-8 bytes.
QString freshRoadmap() {
    return QString::fromUtf8(
        "# Fresh Roadmap\n"
        "\n"
        "## Backlog\n"
        "\n"
        "- \xF0\x9F\x93\x8B An idea with no allocated id yet.\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n");
}

// A roadmap whose existing IDs would sniff to "ANTS" — used to prove
// id_prefix overrides the sniff.
QString antsRoadmap() {
    return QString::fromUtf8(
        "# Test Roadmap\n"
        "\n"
        "## Backlog\n"
        "\n"
        "- \xF0\x9F\x93\x8B [ANTS-9001] **An existing allocated bullet.**\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n");
}

bool writeRoadmap(const QString &dir, const QString &content) {
    QFile f(dir + QStringLiteral("/ROADMAP.md"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
    f.write(content.toUtf8());
    f.close();
    return true;
}
bool writeCounter(const QString &dir, qint64 value) {
    QFile f(dir + QStringLiteral("/.roadmap-counter"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
    f.write((QString::number(value) + QChar('\n')).toUtf8());
    f.close();
    return true;
}
qint64 readCounter(const QString &dir) {
    QFile f(dir + QStringLiteral("/.roadmap-counter"));
    if (!f.open(QIODevice::ReadOnly)) return -1;
    return QString::fromUtf8(f.readAll().trimmed()).toLongLong();
}
QString readRoadmap(const QString &dir) {
    QFile f(dir + QStringLiteral("/ROADMAP.md"));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll());
}

// Build a project dir with a deterministic leaf name so the leaf-derived
// prefix is stable ("DOOM_Fixture" → "DOOM"). Returns the leaf path, or
// empty on failure.
QString makeProject(QTemporaryDir &base, const QString &roadmap,
                    qint64 counter) {
    if (!base.isValid()) return {};
    QString leaf =
        base.path() + QStringLiteral("/DOOM_Fixture");
    if (!QDir().mkpath(leaf)) return {};
    if (!writeRoadmap(leaf, roadmap)) return {};
    if (!writeCounter(leaf, counter)) return {};
    return leaf;
}

QJsonObject appendReq(const QString &dir, const QString &headline) {
    QJsonObject r;
    r["caller_cwd"] = dir;
    r["op"]         = QStringLiteral("append");
    r["section"]    = QStringLiteral("backlog");
    r["status"]     = QStringLiteral("planned");
    r["headline"]   = headline;
    r["kind"]       = QStringLiteral("implement");
    r["source"]     = QStringLiteral("test");
    return r;
}

QJsonObject batchBullet(const QString &hl) {
    QJsonObject b;
    b["headline"] = hl;
    b["status"]   = QStringLiteral("planned");
    b["kind"]     = QStringLiteral("implement");
    b["source"]   = QStringLiteral("test");
    return b;
}

}  // namespace

// INV-1 — fresh/id-less roadmap derives the prefix from the leaf dir.
TEST(roadmap_log_prefix, Inv1LeafDirFallback) {
    QTemporaryDir base;
    const QString dir = makeProject(base, freshRoadmap(), 0);
    ASSERT_FALSE(dir.isEmpty());
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdRoadmapLogAppendForTest(
        appendReq(dir, QStringLiteral("First real item."))).object();
    ASSERT_TRUE(out["ok"].toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out["id"].toString(), QStringLiteral("DOOM-0001"))
        << "INV-1: a fresh roadmap must derive the prefix from the leaf "
           "directory, never the hardcoded ANTS";
    EXPECT_TRUE(readRoadmap(dir).contains(QStringLiteral("DOOM-0001")));
}

// INV-2 — explicit id_prefix overrides the sniffed prefix.
TEST(roadmap_log_prefix, Inv2ExplicitPrefixOverridesSniff) {
    QTemporaryDir base;
    const QString dir = makeProject(base, antsRoadmap(), 9100);
    ASSERT_FALSE(dir.isEmpty());
    RemoteControl rc(nullptr);
    QJsonObject req = appendReq(dir, QStringLiteral("Pinned-prefix item."));
    req["id_prefix"] = QStringLiteral("ZOOM");
    const QJsonObject out = rc.cmdRoadmapLogAppendForTest(req).object();
    ASSERT_TRUE(out["ok"].toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out["id"].toString(), QStringLiteral("ZOOM-9101"))
        << "INV-2: id_prefix must override the ANTS sniff";
}

// INV-3 — malformed id_prefix refuses with bad_args, writes nothing.
TEST(roadmap_log_prefix, Inv3BadPrefixRefuses) {
    QTemporaryDir base;
    const QString dir = makeProject(base, freshRoadmap(), 0);
    ASSERT_FALSE(dir.isEmpty());
    RemoteControl rc(nullptr);
    QJsonObject req = appendReq(dir, QStringLiteral("Should not land."));
    // ANTS-3492 — a digit-led prefix is fine IF it contains a letter
    // (3D_E); a LETTER-FREE prefix is the invalid case.
    req["id_prefix"] = QStringLiteral("1234");  // letter-free → invalid
    const QJsonObject out = rc.cmdRoadmapLogAppendForTest(req).object();
    EXPECT_FALSE(out["ok"].toBool());
    EXPECT_EQ(out["code"].toString(), QStringLiteral("bad_args"));
    EXPECT_EQ(readCounter(dir), 0)
        << "INV-3: a refused call must not bump the counter";
}

// INV-3 — the refusal echoes a malformed id_prefix sanitised (control
// characters replaced, length capped), on append and append_batch alike.
TEST(roadmap_log_prefix, Inv3RefusalEchoIsSanitisedOnBothOps) {
    QTemporaryDir base;
    const QString dir = makeProject(base, freshRoadmap(), 0);
    ASSERT_FALSE(dir.isEmpty());
    RemoteControl rc(nullptr);
    const QString hostile =
        QStringLiteral("AB\nINJECTED") + QString(100, QChar('x'));

    QJsonObject single = appendReq(dir, QStringLiteral("Should not land."));
    single["id_prefix"] = hostile;
    QJsonArray bs;
    bs.append(batchBullet(QStringLiteral("Should not land either.")));
    QJsonObject batch;
    batch["caller_cwd"] = dir;
    batch["op"]         = QStringLiteral("append_batch");
    batch["section"]    = QStringLiteral("backlog");
    batch["bullets"]    = bs;
    batch["id_prefix"]  = hostile;

    const QJsonObject outs[] = {
        rc.cmdRoadmapLogAppendForTest(single).object(),
        rc.cmdRoadmapLogAppendBatchForTest(batch).object()};
    for (const QJsonObject &out : outs) {
        EXPECT_EQ(out["code"].toString(), QStringLiteral("bad_args"))
            << QJsonDocument(out).toJson().toStdString();
        const QString err = out["error"].toString();
        EXPECT_FALSE(err.contains(QChar('\n')))
            << "INV-3: a control character in id_prefix must not reach "
               "the refusal text: " << err.toStdString();
        EXPECT_TRUE(err.contains(QStringLiteral("AB?INJECTED")))
            << "INV-3: the prefix is echoed with its control character as '?': "
            << err.toStdString();
        // 64 characters echoed: the 11 of "AB?INJECTED" and 53 of the x's.
        EXPECT_FALSE(err.contains(QString(54, QChar('x'))))
            << "INV-3: the echoed id_prefix must be length-capped";
    }
}

// INV-4 — dry_run on op:append previews without writing.
TEST(roadmap_log_prefix, Inv4AppendDryRunNoWrite) {
    QTemporaryDir base;
    const QString dir = makeProject(base, freshRoadmap(), 0);
    ASSERT_FALSE(dir.isEmpty());
    const QString before = readRoadmap(dir);
    RemoteControl rc(nullptr);
    QJsonObject req = appendReq(dir, QStringLiteral("Preview only."));
    req["dry_run"] = true;
    const QJsonObject out = rc.cmdRoadmapLogAppendForTest(req).object();
    ASSERT_TRUE(out["ok"].toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_TRUE(out["dry_run"].toBool());
    EXPECT_EQ(out["would_be_id"].toString(), QStringLiteral("DOOM-0001"))
        << "INV-4: preview reports the would-be id (ANTS-4508 renamed it)";
    EXPECT_TRUE(out.contains("bullet"));
    EXPECT_TRUE(out.contains("line")) << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(readRoadmap(dir), before)
        << "INV-4: ROADMAP.md must be untouched by a dry_run";
    EXPECT_EQ(readCounter(dir), 0)
        << "INV-4: .roadmap-counter must be untouched by a dry_run";
}

// INV-5 — dry_run on op:append_batch previews ids without writing.
TEST(roadmap_log_prefix, Inv5BatchDryRunNoWrite) {
    QTemporaryDir base;
    const QString dir = makeProject(base, freshRoadmap(), 0);
    ASSERT_FALSE(dir.isEmpty());
    const QString before = readRoadmap(dir);
    RemoteControl rc(nullptr);
    QJsonArray bs;
    bs.append(batchBullet(QStringLiteral("First batch item.")));
    bs.append(batchBullet(QStringLiteral("Second batch item.")));
    QJsonObject req;
    req["caller_cwd"] = dir;
    req["op"]         = QStringLiteral("append_batch");
    req["section"]    = QStringLiteral("backlog");
    req["bullets"]    = bs;
    req["dry_run"]    = true;
    const QJsonObject out =
        rc.cmdRoadmapLogAppendBatchForTest(req).object();
    ASSERT_TRUE(out["ok"].toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_TRUE(out["dry_run"].toBool());
    EXPECT_EQ(out["applied_count"].toInt(), 0);
    EXPECT_EQ(out["would_apply_count"].toInt(), 2);
    const QJsonArray ids = out["would_be_ids"].toArray();
    ASSERT_EQ(ids.size(), 2);
    EXPECT_EQ(ids[0].toString(), QStringLiteral("DOOM-0001"));
    EXPECT_EQ(ids[1].toString(), QStringLiteral("DOOM-0002"));
    EXPECT_EQ(readRoadmap(dir), before)
        << "INV-5: batch dry_run must not write ROADMAP.md";
    EXPECT_EQ(readCounter(dir), 0)
        << "INV-5: batch dry_run must not bump the counter";
}

// INV-6 — append_batch on a fresh roadmap derives the leaf prefix for
// every bullet and actually writes them.
TEST(roadmap_log_prefix, Inv6BatchLeafPrefix) {
    QTemporaryDir base;
    const QString dir = makeProject(base, freshRoadmap(), 0);
    ASSERT_FALSE(dir.isEmpty());
    RemoteControl rc(nullptr);
    QJsonArray bs;
    bs.append(batchBullet(QStringLiteral("First batch item.")));
    bs.append(batchBullet(QStringLiteral("Second batch item.")));
    QJsonObject req;
    req["caller_cwd"] = dir;
    req["op"]         = QStringLiteral("append_batch");
    req["section"]    = QStringLiteral("backlog");
    req["bullets"]    = bs;
    const QJsonObject out =
        rc.cmdRoadmapLogAppendBatchForTest(req).object();
    ASSERT_TRUE(out["ok"].toBool())
        << QJsonDocument(out).toJson().toStdString();
    const QJsonArray ids = out["ids"].toArray();
    ASSERT_EQ(ids.size(), 2);
    EXPECT_EQ(ids[0].toString(), QStringLiteral("DOOM-0001"));
    EXPECT_EQ(ids[1].toString(), QStringLiteral("DOOM-0002"));
    EXPECT_EQ(readCounter(dir), 2)
        << "INV-6: a real batch must bump the counter to the last id";
}

// ANTS-4508 — a preview's id must not be reported under the key a real write
// uses, because that reads as a RESERVATION.
//
// Measured: a dry_run probe reported it would allocate CFG-0145. It does not
// bump the counter, which is correct — but the id was carried into a commit
// message written before the real write, and two commits had to be amended.
//
// The defect is the key, not the behaviour. The envelope does carry
// dry_run:true, and a caller reading a single field does not see it. Anything
// written against a previewed id is wrong if any other write intervenes, and
// wrong in a way nothing detects: the id simply names a different item or
// none. `would_be_*` is the naming ANTS-4463 already established on this
// verb's preview envelope (`would_write`, `would_apply_count`).
TEST(roadmap_log_prefix, Ants4508PreviewIdIsNotReportedAsAnAllocation) {
    QTemporaryDir base;
    const QString dir = makeProject(base, freshRoadmap(), 0);
    ASSERT_FALSE(dir.isEmpty());
    RemoteControl rc(nullptr);

    QJsonObject req = appendReq(dir, QStringLiteral("Preview only."));
    req["dry_run"] = true;
    const QJsonObject dry = rc.cmdRoadmapLogAppendForTest(req).object();
    ASSERT_TRUE(dry["ok"].toBool());
    EXPECT_EQ(dry["would_be_id"].toString(), QStringLiteral("DOOM-0001"));
    EXPECT_FALSE(dry.contains("id"))
        << "the real write's key must not appear on a preview — a caller "
           "reading one field would see an allocation";

    QJsonArray bs;
    bs.append(batchBullet(QStringLiteral("First batch item.")));
    QJsonObject breq;
    breq["caller_cwd"] = dir;
    breq["op"]         = QStringLiteral("append_batch");
    breq["section"]    = QStringLiteral("backlog");
    breq["bullets"]    = bs;
    breq["dry_run"]    = true;
    const QJsonObject dryBatch =
        rc.cmdRoadmapLogAppendBatchForTest(breq).object();
    ASSERT_TRUE(dryBatch["ok"].toBool());
    EXPECT_EQ(dryBatch["would_be_ids"].toArray().size(), 1);
    EXPECT_FALSE(dryBatch.contains("ids"));

    // And the REAL write is unchanged — the rename is preview-only, so the
    // two envelopes stay distinguishable by the key that carries the id.
    const QJsonObject real = rc.cmdRoadmapLogAppendForTest(
        appendReq(dir, QStringLiteral("A real item."))).object();
    ASSERT_TRUE(real["ok"].toBool());
    EXPECT_EQ(real["id"].toString(), QStringLiteral("DOOM-0001"))
        << "a real append still allocates under `id`";
    EXPECT_FALSE(real.contains("would_be_id"));
}

// ANTS-4377 — `note` is op:"flip"/"annotate"'s parameter and op:"append"
// takes `body`. Both are top-level optional strings on one verb, differing
// only by which op consumes them, and the unused one was DISCARDED IN
// SILENCE: a caller who sent 2.3 KB of body prose as `note` got ok:true with
// a plausible bytes_written — the headline, Kind and Source lines are real
// bytes — and a bullet with no body at all. They caught it only because the
// count looked small against the prose they sent.
TEST(roadmap_log_prefix, Ants4377NoteOnAppendRefusesInsteadOfDropping) {
    QTemporaryDir base;
    const QString dir = makeProject(base, freshRoadmap(), 0);
    ASSERT_FALSE(dir.isEmpty());
    RemoteControl rc(nullptr);

    QJsonObject req = appendReq(dir,
        QStringLiteral("A bullet whose body was sent under the wrong key."));
    req["note"] = QStringLiteral("Prose the caller believed would land in the "
                                 "body: the measurement, the reasoning and "
                                 "the blockers.");
    const QJsonObject out = rc.cmdRoadmapLogAppendForTest(req).object();

    EXPECT_FALSE(out["ok"].toBool()) << "silently dropping it is the defect";
    EXPECT_EQ(out["code"].toString(), QStringLiteral("bad_op_combo"));
    EXPECT_TRUE(out["error"].toString().contains(QStringLiteral("body")))
        << "the refusal must name the parameter the op actually takes";

    // Control — the same call with `body` still works, so this narrows one
    // wrong key rather than breaking the op.
    QJsonObject good = appendReq(dir,
        QStringLiteral("A bullet whose body was sent under the right key."));
    good["body"] = QStringLiteral("Body prose.");
    EXPECT_TRUE(rc.cmdRoadmapLogAppendForTest(good).object()["ok"].toBool());
}

// INV-9 — a preview carries the advisories and post_bullets the write does.
TEST(roadmap_log_prefix, Ants5917DryRunCarriesAdvisories) {
    QTemporaryDir base;
    const QString dir = makeProject(base, freshRoadmap(), 0);
    ASSERT_FALSE(dir.isEmpty());
    RemoteControl rc(nullptr);
    QJsonObject req = appendReq(dir, QStringLiteral("A previewed item."));
    req["dry_run"] = true;
    req["return"]  = QStringLiteral("headline_only");
    const QJsonObject out = rc.cmdRoadmapLogAppendForTest(req).object();
    ASSERT_TRUE(out["ok"].toBool()) << QJsonDocument(out).toJson().toStdString();
    // No id_prefix and no ids in the file, so the prefix is the folder's guess.
    EXPECT_TRUE(out.contains(QStringLiteral("warnings")))
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out["post_bullets"].toArray().size(), 1);
}
