// ANTS-1428 Tier 2 — write-side `op:"flip"` adapter for GFM-task-
// list roadmaps. Behavioural tests against
// `RemoteControl::cmdRoadmapLog` with a QTemporaryDir-built project
// root. RemoteControl is constructed with nullptr m_main; the flip
// path is m_main-independent.

#include "remotecontrol.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include <QTextStream>

namespace {

// Build a project root with the given ROADMAP.md content + optional
// counter value. Returns the canonical absolute path of the dir.
QString buildProject(QTemporaryDir &dir,
                     const QString &roadmapContent,
                     qint64 counter = 0) {
    const QString root = dir.path();
    {
        QFile f(root + QStringLiteral("/ROADMAP.md"));
        if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            return {};
        }
        f.write(roadmapContent.toUtf8());
    }
    if (counter > 0) {
        QFile cf(root + QStringLiteral("/.roadmap-counter"));
        if (!cf.open(QIODevice::WriteOnly | QIODevice::Text)) {
            return {};
        }
        cf.write((QString::number(counter) + QChar('\n')).toUtf8());
    }
    // canonicalFilePath wants an existing path; the dir exists.
    return QFileInfo(root).canonicalFilePath();
}

QString readFile(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
    return QString::fromUtf8(f.readAll());
}

qint64 readCounter(const QString &root) {
    const QString cp = root + QStringLiteral("/.roadmap-counter");
    if (!QFile::exists(cp)) return -1;
    const QString raw = readFile(cp).trimmed();
    bool ok = false;
    const qint64 v = raw.toLongLong(&ok);
    return ok ? v : -2;
}

QJsonObject flip(RemoteControl &rc, const QJsonObject &req) {
    QJsonObject full = req;
    full["op"] = QStringLiteral("flip");
    return rc.cmdRoadmapLog(full).object();
}

}  // namespace

// INV-14 (ANTS-5094) — with no counter file (a fresh clone), the injected
// anchor is floored past the anchors already in the file.
TEST(AdapterWriteFlip, Inv14AnchorFlooredToFile) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "# Vestige\n\n"
        "## Phase 11A\n"
        "- [x] Shipped earlier ^vest-0005\n"
        "- [ ] Needs an anchor\n");
    const QString root = buildProject(dir, md, 0);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"]  = root;
    req["headline"]    = QStringLiteral("Needs an anchor");
    req["to_status"]   = QStringLiteral("in-progress");
    req["prefix_hint"] = QStringLiteral("VEST");
    const QJsonObject env = flip(rc, req);
    ASSERT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().constData();
    EXPECT_EQ(env.value("anchor").toString(), QStringLiteral("vest-0006"))
        << "INV-14: the anchor re-used a number the file already holds";
}

// INV-15 (ANTS-5094) — the same floor on op:"flip_batch".
TEST(AdapterWriteFlip, Inv15BatchAnchorFlooredToFile) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "# Vestige\n\n"
        "## Phase 11A\n"
        "- [x] Shipped earlier ^vest-0005\n"
        "- [ ] Needs an anchor\n");
    const QString root = buildProject(dir, md, 0);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    QJsonObject loc;
    loc["headline"] = QStringLiteral("Needs an anchor");
    QJsonObject req;
    req["op"]          = QStringLiteral("flip_batch");
    req["caller_cwd"]  = root;
    req["to_status"]   = QStringLiteral("in-progress");
    req["prefix_hint"] = QStringLiteral("VEST");
    req["locators"]    = QJsonArray{loc};
    const QJsonObject env = rc.cmdRoadmapLog(req).object();
    ASSERT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().constData();
    const QString after = readFile(root + QStringLiteral("/ROADMAP.md"));
    EXPECT_TRUE(after.contains(QStringLiteral("Needs an anchor ^vest-0006")))
        << "INV-15: the batch anchor re-used a number the file holds\n"
        << after.toUtf8().constData();
}

// INV-16 (ANTS-5094) — a failed counter write refuses BEFORE ROADMAP.md is
// written, so a counter_write_failed never describes a flip that landed.
TEST(AdapterWriteFlip, Inv16CounterFailureLeavesRoadmapUntouched) {
    const QString md = QStringLiteral(
        "# Vestige\n\n"
        "## Phase 11A\n"
        "- [ ] Needs an anchor\n");
    for (const bool batch : {false, true}) {
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        const QString root = buildProject(dir, md, 5);
        ASSERT_FALSE(root.isEmpty());

        RemoteControl rc(nullptr);
        QJsonObject req;
        req["caller_cwd"]  = root;
        req["to_status"]   = QStringLiteral("in-progress");
        req["prefix_hint"] = QStringLiteral("VEST");
        if (batch) {
            QJsonObject loc;
            loc["headline"] = QStringLiteral("Needs an anchor");
            req["op"]       = QStringLiteral("flip_batch");
            req["locators"] = QJsonArray{loc};
        } else {
            req["op"]       = QStringLiteral("flip");
            req["headline"] = QStringLiteral("Needs an anchor");
        }
        RemoteControl::setForceCounterCommitFailForTest(true);
        const QJsonObject env = rc.cmdRoadmapLog(req).object();
        RemoteControl::setForceCounterCommitFailForTest(false);

        EXPECT_EQ(env.value("code").toString(),
                  QStringLiteral("counter_write_failed"))
            << (batch ? "flip_batch: " : "flip: ")
            << QJsonDocument(env).toJson().constData();
        EXPECT_EQ(readFile(root + QStringLiteral("/ROADMAP.md")).toStdString(), md.toStdString())
            << (batch ? "flip_batch" : "flip")
            << ": INV-16 ROADMAP.md changed although the call refused";
        EXPECT_EQ(readCounter(root), 5);
    }
}

// INV-6 — anchor injection on first flip + counter advance.
TEST(AdapterWriteFlip, Inv6AnchorInjectionOnFirstFlip) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "# Vestige\n\n"
        "## Phase 11A\n"
        "- [ ] First headline goes here\n"
        "- [ ] Second headline goes here\n");
    const QString root = buildProject(dir, md, 0);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    req["headline"]   = QStringLiteral("First headline goes here");
    req["to_status"]  = QStringLiteral("in-progress");
    req["prefix_hint"] = QStringLiteral("VEST");
    const QJsonObject env = flip(rc, req);
    EXPECT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().constData();
    EXPECT_TRUE(env.value("anchor_injected").toBool());
    EXPECT_EQ(env.value("anchor").toString(),
              QStringLiteral("vest-0001"));
    EXPECT_EQ(env.value("counter").toInt(), 1);

    // Inspect the file.
    const QString after = readFile(root + QStringLiteral("/ROADMAP.md"));
    EXPECT_TRUE(after.contains(
        QStringLiteral("- [ ] 🚧 First headline goes here ^vest-0001")))
        << after.toUtf8().constData();
    // Other bullet untouched.
    EXPECT_TRUE(after.contains(
        QStringLiteral("- [ ] Second headline goes here")));

    // Counter advanced to 1.
    EXPECT_EQ(readCounter(root), 1);
}

// INV-7 — subsequent flip located by anchor does NOT inject again.
TEST(AdapterWriteFlip, Inv7AnchorReuseDoesNotReinject) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "## Phase 11A\n"
        "- [ ] 🚧 First headline ^vest-0001\n"
        "- [ ] Second headline\n");
    const QString root = buildProject(dir, md, 1);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    req["anchor"]     = QStringLiteral("vest-0001");
    req["to_status"]  = QStringLiteral("shipped");
    const QJsonObject env = flip(rc, req);
    EXPECT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().constData();
    EXPECT_FALSE(env.value("anchor_injected").toBool());
    EXPECT_FALSE(env.contains("counter"));

    // Anchor still in place; status flipped to [x].
    const QString after = readFile(root + QStringLiteral("/ROADMAP.md"));
    EXPECT_TRUE(after.contains(
        QStringLiteral("- [x] First headline ^vest-0001")))
        << after.toUtf8().constData();

    // Counter unchanged.
    EXPECT_EQ(readCounter(root), 1);
}

// ANTS-5331 — a prefix holding `_` (3D_Engine → 3D_E) yields `^3d_e-NNNN`.
// The locator must find the anchor the flip itself wrote.
TEST(AdapterWriteFlip, Ants5331UnderscoreAnchorLocates) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "## Phase 11A\n"
        "- [ ] 🚧 First headline ^3d_e-0001\n"
        "- [ ] Second headline\n");
    const QString root = buildProject(dir, md, 1);
    ASSERT_FALSE(root.isEmpty());

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    req["anchor"]     = QStringLiteral("3d_e-0001");
    req["to_status"]  = QStringLiteral("shipped");
    const QJsonObject env = flip(rc, req);
    EXPECT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().constData();
    EXPECT_FALSE(env.value("anchor_injected").toBool());
    const QString after = readFile(root + QStringLiteral("/ROADMAP.md"));
    EXPECT_TRUE(after.contains(QStringLiteral("- [x] First headline ^3d_e-0001")))
        << after.toUtf8().constData();
}

// INV-8 — locator with zero matches refuses with bullet_not_found.
TEST(AdapterWriteFlip, Inv8BulletNotFound) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "## Phase 11A\n"
        "- [ ] First headline\n"
        "- [ ] Second headline\n");
    const QString root = buildProject(dir, md, 0);

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    req["id"]         = QStringLiteral("Nonexistent");
    req["to_status"]  = QStringLiteral("shipped");
    const QJsonObject env = flip(rc, req);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(),
              QStringLiteral("bullet_not_found"));
    EXPECT_EQ(env.value("matched").toInt(), 0);
    EXPECT_TRUE(env.contains("suggestions"));

    // ROADMAP unchanged + counter unchanged (no file at start).
    const QString after = readFile(root + QStringLiteral("/ROADMAP.md"));
    EXPECT_EQ(after, md);
    EXPECT_EQ(readCounter(root), -1);  // .roadmap-counter not created
}

// INV-8 — ambiguous headline match → bullet_ambiguous.
TEST(AdapterWriteFlip, Inv8BulletAmbiguous) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "## Phase 11A\n"
        "- [ ] Same headline\n"
        "- [ ] Same headline\n");
    const QString root = buildProject(dir, md, 0);

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    req["headline"]   = QStringLiteral("Same headline");
    req["to_status"]  = QStringLiteral("shipped");
    const QJsonObject env = flip(rc, req);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(),
              QStringLiteral("bullet_ambiguous"));
    EXPECT_EQ(env.value("matched").toInt(), 2);
    const QJsonArray suggestions =
        env.value("suggestions").toArray();
    EXPECT_GE(suggestions.size(), 1);

    // ROADMAP and counter unchanged, as for bullet_not_found.
    EXPECT_EQ(readFile(root + QStringLiteral("/ROADMAP.md")), md);
    EXPECT_EQ(readCounter(root), -1);
}

// INV-9 — flip by bold-ID does NOT consume the counter.
TEST(AdapterWriteFlip, Inv9BoldIdDoesNotConsumeCounter) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "## Phase 11A\n"
        "- [ ] **Sh4.** Shader work goes here\n");
    const QString root = buildProject(dir, md, 5);

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    req["id"]         = QStringLiteral("Sh4");
    req["to_status"]  = QStringLiteral("shipped");
    const QJsonObject env = flip(rc, req);
    EXPECT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().constData();
    EXPECT_FALSE(env.value("anchor_injected").toBool());

    // Counter unchanged.
    EXPECT_EQ(readCounter(root), 5);
    // Status flipped.
    const QString after = readFile(root + QStringLiteral("/ROADMAP.md"));
    EXPECT_TRUE(after.contains(
        QStringLiteral("- [x] **Sh4.** Shader work goes here")));
}

// INV-10 — prefix_hint default derivation from leaf-dir.
TEST(AdapterWriteFlip, Inv10PrefixHintDefaultLeafDir) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    // Force a known leaf-dir name by creating a sub-dir.
    const QString sub = dir.path() + QStringLiteral("/Vestige");
    ASSERT_TRUE(QDir().mkpath(sub));
    const QString md = QStringLiteral(
        "## Section\n"
        "- [ ] Headline without bold-id\n");
    QFile f(sub + QStringLiteral("/ROADMAP.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(md.toUtf8());
    f.close();
    const QString root = QFileInfo(sub).canonicalFilePath();

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    req["headline"]   = QStringLiteral("Headline without bold-id");
    req["to_status"]  = QStringLiteral("in-progress");
    const QJsonObject env = flip(rc, req);
    EXPECT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().constData();
    EXPECT_EQ(env.value("anchor").toString(),
              QStringLiteral("vest-0001"));
}

// INV-10 — a prefix_hint outside op:append's id_prefix shape refuses with
// bad_args (ANTS-6236): no letter, or too long.
TEST(AdapterWriteFlip, Inv10PrefixHintInvalid) {
    for (const QString &bad : {QStringLiteral("2026"),
                               QStringLiteral("ABCDEFGHIJKLMNOPQ")}) {
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        const QString md = QStringLiteral(
            "## Section\n"
            "- [ ] Headline\n");
        const QString root = buildProject(dir, md, 0);

        RemoteControl rc(nullptr);
        QJsonObject req;
        req["caller_cwd"]  = root;
        req["headline"]    = QStringLiteral("Headline");
        req["to_status"]   = QStringLiteral("shipped");
        req["prefix_hint"] = bad;
        const QJsonObject env = flip(rc, req);
        EXPECT_FALSE(env.value("ok").toBool()) << bad.toStdString();
        EXPECT_EQ(env.value("code").toString(), QStringLiteral("bad_args"))
            << bad.toStdString();
        EXPECT_EQ(readFile(root + QStringLiteral("/ROADMAP.md")), md);
    }
}

// INV-10 (ANTS-6236) — prefix_hint takes every prefix op:append's id_prefix
// takes: digit-led with a letter, and lower case.
TEST(AdapterWriteFlip, Inv10PrefixHintSharesAppendShape) {
    const QPair<QString, QString> cases[] = {
        {QStringLiteral("3D_E"), QStringLiteral("3d_e-0001")},
        {QStringLiteral("mame-curator"), QStringLiteral("mame-curator-0001")},
    };
    for (const auto &c : cases) {
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        const QString root = buildProject(
            dir, QStringLiteral("## Section\n- [ ] Headline\n"), 0);

        RemoteControl rc(nullptr);
        QJsonObject req;
        req["caller_cwd"]  = root;
        req["headline"]    = QStringLiteral("Headline");
        req["to_status"]   = QStringLiteral("in-progress");
        req["prefix_hint"] = c.first;
        const QJsonObject env = flip(rc, req);
        EXPECT_TRUE(env.value("ok").toBool())
            << QJsonDocument(env).toJson().constData();
        EXPECT_EQ(env.value("anchor").toString(), c.second);
    }
}

// INV-10 (ANTS-6236) — flip_batch applies the same shape and refusal code.
TEST(AdapterWriteFlip, Inv10PrefixHintBatchSharesAppendShape) {
    const auto run = [](const QString &hint) {
        QTemporaryDir dir;
        const QString root = buildProject(
            dir, QStringLiteral("## Section\n- [ ] Headline\n"), 0);
        RemoteControl rc(nullptr);
        QJsonObject loc;
        loc["headline"] = QStringLiteral("Headline");
        QJsonObject req;
        req["op"]          = QStringLiteral("flip_batch");
        req["caller_cwd"]  = root;
        req["to_status"]   = QStringLiteral("in-progress");
        req["locators"]    = QJsonArray{loc};
        req["prefix_hint"] = hint;
        return rc.cmdRoadmapLog(req).object();
    };
    const QJsonObject good = run(QStringLiteral("3D_E"));
    EXPECT_TRUE(good.value("ok").toBool())
        << QJsonDocument(good).toJson().constData();
    const QJsonObject bad = run(QStringLiteral("2026"));
    EXPECT_FALSE(bad.value("ok").toBool());
    EXPECT_EQ(bad.value("code").toString(), QStringLiteral("bad_args"));
}

// INV-11 — fenced-code refusal.
TEST(AdapterWriteFlip, Inv11FencedCodeRefusal) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "## Section\n\n"
        "```\n"
        "- [ ] **Fake.** This is inside a code fence\n"
        "```\n");
    const QString root = buildProject(dir, md, 0);

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    req["id"]         = QStringLiteral("Fake");
    req["to_status"]  = QStringLiteral("shipped");
    const QJsonObject env = flip(rc, req);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(),
              QStringLiteral("anchor_unsafe_context"));

    // File unchanged.
    const QString after = readFile(root + QStringLiteral("/ROADMAP.md"));
    EXPECT_EQ(after, md);
    EXPECT_EQ(readCounter(root), -1);
}

// INV-12 — id_hint under op:"flip" is bad_op_combo.
TEST(AdapterWriteFlip, Inv12IdHintRejected) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "## Section\n"
        "- [ ] Headline\n");
    const QString root = buildProject(dir, md, 0);

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    req["headline"]   = QStringLiteral("Headline");
    req["to_status"]  = QStringLiteral("shipped");
    req["id_hint"]    = 42;
    const QJsonObject env = flip(rc, req);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(),
              QStringLiteral("bad_op_combo"));
}

// INV-13 — headline + (id|anchor) is bad_op_combo.
TEST(AdapterWriteFlip, Inv13HeadlineWithIdRejected) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "## Section\n"
        "- [ ] **Sh4.** Some headline\n");
    const QString root = buildProject(dir, md, 0);

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    req["id"]         = QStringLiteral("Sh4");
    req["headline"]   = QStringLiteral("Some headline");
    req["to_status"]  = QStringLiteral("shipped");
    const QJsonObject env = flip(rc, req);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(),
              QStringLiteral("bad_op_combo"));
}

// Mode preservation — default op (no `op` field) goes to append
// path; refuses on missing fields rather than treating as flip.
TEST(AdapterWriteFlip, AppendPathStillRequiresAllAppendFields) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString md = QStringLiteral(
        "## Section\n"
        "- ✅ [ANTS-0001] **Existing native bullet**\n");
    const QString root = buildProject(dir, md, 1);

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root;
    // No op field — defaults to append. But all append-required
    // fields are missing, so we expect a missing_field refusal (the
    // m_main guard fires first since append needs MainWindow but rc
    // was constructed nullptr; either way it must not succeed).
    const QJsonObject env = rc.cmdRoadmapLog(req).object();
    EXPECT_FALSE(env.value("ok").toBool());
    // Only the append path answers this way for a request naming no bullet.
    EXPECT_EQ(env.value("code").toString(), QStringLiteral("no_main"));
}

// Declared here, not included: remotecontrol_internal.h stays inside the
// remotecontrol sources (RcTuSplit INV-5).
namespace rcdetail {
QString rcSanitizeBulletField(const QString &in, int maxLen);
}

// ANTS-6233 — a roadmap field keeps no control character: C0 and DEL went
// already, and C1 (U+0080-U+009F) goes too. Text beside them is kept.
TEST(AdapterWriteFlip, Ants6233BulletFieldDropsC1Controls) {
    const QString in = QStringLiteral("a") + QChar(0x0086) + QStringLiteral("b") +
                       QChar(0x009F) + QChar(0x0080) + QStringLiteral("c") +
                       QChar(0x00E9);
    EXPECT_EQ(rcdetail::rcSanitizeBulletField(in, 0),
              QStringLiteral("abc") + QChar(0x00E9));
}

// ANTS-6643 — the length cap counts UTF-16 units. A cut never leaves half of
// a surrogate pair, and the result with its `…` is at most `maxLen` long.
TEST(AdapterWriteFlip, Ants6643BulletFieldCapKeepsSurrogatePairsWhole) {
    const QString grin = QString(QChar(0xD83D)) + QChar(0xDE00);   // U+1F600
    const QString in = grin.repeated(10);                           // 20 units
    for (int maxLen : {4, 5, 6, 7}) {
        const QString out = rcdetail::rcSanitizeBulletField(in, maxLen);
        EXPECT_LE(out.size(), maxLen) << "maxLen " << maxLen;
        EXPECT_TRUE(out.endsWith(QChar(0x2026))) << "maxLen " << maxLen;
        const QString kept = out.chopped(1);
        EXPECT_EQ(kept.size() % 2, 0) << "maxLen " << maxLen << ": half a pair kept";
        EXPECT_TRUE(in.startsWith(kept)) << "maxLen " << maxLen;
    }
}
