// ANTS-2126 — feature-conformance test for roadmap_log's pass-headings
// (`#### Pass N.M`) WRITER. Behavioural via the *ForTest seams (mirrors
// mcp_roadmap_log_pass_format_mismatch), plus pure-helper unit cases.
// Pre-fix, every "expect ok" assertion here fails (the ANTS-2031 code
// returned format_mismatch for all five ops).

#include "remotecontrol.h"
#include "roadmapdialog.h"
#include "passheadingwrite.h"
#include "roadmapclock.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

#include "../../_support/testfiles.h"

namespace {

// A pass-headings roadmap (≥2 `#### Pass` + ≥2 `- **Status**:`), section
// slug "active".
const char *kPass =
    "# Project Passes\n"
    "\n"
    "## Active\n"
    "\n"
    "#### Pass 1.1 (CRITICAL, S) First pass\n"
    "- **Status**: in-progress\n"
    "- **Finding**: something.\n"
    "\n"
    "#### Pass 1.2 (LOW, S) Second pass\n"
    "- **Status**: todo\n";

// Emoji-form Status lines (INV-5).
const char *kPassEmoji =
    "# P\n"
    "\n"
    "## Active\n"
    "\n"
    "#### Pass 2.1 EmojiOnly\n"
    "- **Status**: \xF0\x9F\x93\x8B\n"          // 📋
    "\n"
    "#### Pass 2.2 EmojiKw\n"
    "- **Status**: \xE2\x9C\x85 Done\n";        // ✅ Done

// A pass with no Status line in the window (INV-6); two others carry one
// so the doc still sniffs as pass-headings.
const char *kPassNoStatus =
    "# P\n"
    "\n"
    "## Active\n"
    "\n"
    "#### Pass 3.1 HasStatus\n"
    "- **Status**: todo\n"
    "\n"
    "#### Pass 3.2 HasStatus2\n"
    "- **Status**: todo\n"
    "\n"
    "#### Pass 3.3 NoStatus\n"
    "- **Finding**: only a finding.\n";

// Two `- **Status**:` lines under one pass (INV-13).
const char *kPassTwoStatus =
    "# P\n"
    "\n"
    "## Active\n"
    "\n"
    "#### Pass 4.1 Two\n"
    "- **Status**: todo\n"
    "- **Status**: todo\n"
    "\n"
    "#### Pass 4.2 X\n"
    "- **Status**: todo\n";

// Empty section between two populated ones (INV-15).
const char *kPassEmptySection =
    "# P\n"
    "\n"
    "## Active\n"
    "\n"
    "#### Pass 5.1 A\n"
    "- **Status**: todo\n"
    "\n"
    "#### Pass 5.2 B\n"
    "- **Status**: todo\n"
    "\n"
    "## Empty\n"
    "\n"
    "## Other\n"
    "\n"
    "#### Pass 6.1 C\n"
    "- **Status**: todo\n";

// A normal ants-v1 roadmap (INV-16 control). 📋 is U+1F4CB.
const char *kV1 =
    "# Test Roadmap\n"
    "\n"
    "## Work Items\n"
    "\n"
    "- \xF0\x9F\x93\x8B [ANTS-0099] **Seed bullet.** Kind: chore.\n";

using ants_test::writeFile;

QString rmPath(const QString &root) {
    return QDir(root).filePath(QStringLiteral("ROADMAP.md"));
}
QString counterPath(const QString &root) {
    return QDir(root).filePath(QStringLiteral(".roadmap-counter"));
}

// Pass roadmaps have no .roadmap-counter by default (INV-10).
bool seed(const QString &root, const char *body) {
    return writeFile(rmPath(root), QByteArray(body));
}

QJsonObject baseReq(const QString &root) {
    QJsonObject o;
    o[QStringLiteral("caller_cwd")] = root;
    return o;
}
QString code(const QJsonObject &o) {
    return o.value(QStringLiteral("code")).toString();
}
bool okOf(const QJsonObject &o) {
    return o.value(QStringLiteral("ok")).toBool();
}

// Find the parsed record for `id` in the on-disk roadmap.
RoadmapDialog::BulletRecord recById(const QString &root, const QString &id) {
    const QString md = QString::fromUtf8(ants_test::slurpBytes(rmPath(root)));
    for (const auto &r : RoadmapDialog::parseBullets(md))
        if (r.id == id) return r;
    return {};
}

const QString kTodo       = QString::fromUtf8("\xF0\x9F\x93\x8B"); // 📋
const QString kInProgress = QString::fromUtf8("\xF0\x9F\x9A\xA7"); // 🚧
const QString kDone       = QString::fromUtf8("\xE2\x9C\x85");     // ✅
const QString kDeferred   = QString::fromUtf8("\xF0\x9F\x92\xAD"); // 💭

}  // namespace

// ---- INV-2 / INV-12 — append writes a pass block; reader round-trips.
TEST(McpRoadmapLogPassWriter, Inv2AppendWritesPassBlock) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPass));

    RemoteControl rc(nullptr);
    QJsonObject req = baseReq(tmp.path());
    req[QStringLiteral("section")]  = QStringLiteral("active");
    req[QStringLiteral("status")]   = QStringLiteral("shipped");
    req[QStringLiteral("headline")] = QStringLiteral("Third pass.");
    req[QStringLiteral("pass")]     = QStringLiteral("1.3");
    const QJsonObject out = rc.cmdRoadmapLogAppendForTest(req).object();

    ASSERT_TRUE(okOf(out)) << "code=" << code(out).toStdString();
    EXPECT_EQ(out.value(QStringLiteral("id")).toString(),
              QStringLiteral("PASS-1-3"));
    EXPECT_EQ(out.value(QStringLiteral("format")).toString(),
              QStringLiteral("pass-headings"));

    const QByteArray after = ants_test::slurpBytes(rmPath(tmp.path()));
    EXPECT_TRUE(after.contains("#### Pass 1.3 Third pass."));
    EXPECT_TRUE(after.contains("- **Status**: done"));

    // INV-12 round-trip through the real reader.
    const auto rec = recById(tmp.path(), QStringLiteral("PASS-1-3"));
    EXPECT_EQ(rec.status, kDone);
    EXPECT_EQ(rec.headline, QStringLiteral("Third pass."));
}

// ---- INV-3 — append refuses bad_args (pass absent / malformed / no status).
TEST(McpRoadmapLogPassWriter, Inv3AppendRefusals) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPass));
    const QByteArray before = ants_test::slurpBytes(rmPath(tmp.path()));
    RemoteControl rc(nullptr);

    auto base = [&]() {
        QJsonObject r = baseReq(tmp.path());
        r[QStringLiteral("section")]  = QStringLiteral("active");
        r[QStringLiteral("status")]   = QStringLiteral("planned");
        r[QStringLiteral("headline")] = QStringLiteral("X.");
        return r;
    };

    QJsonObject noPass = base();  // pass absent
    EXPECT_EQ(code(rc.cmdRoadmapLogAppendForTest(noPass).object()),
              QStringLiteral("bad_args"));

    QJsonObject badPass = base();
    badPass[QStringLiteral("pass")] = QStringLiteral("1");  // malformed
    EXPECT_EQ(code(rc.cmdRoadmapLogAppendForTest(badPass).object()),
              QStringLiteral("bad_args"));

    QJsonObject noStatus = base();
    noStatus.remove(QStringLiteral("status"));
    noStatus[QStringLiteral("pass")] = QStringLiteral("1.9");
    EXPECT_EQ(code(rc.cmdRoadmapLogAppendForTest(noStatus).object()),
              QStringLiteral("bad_args"));

    QJsonObject longHeadline = base();
    longHeadline[QStringLiteral("pass")]     = QStringLiteral("1.9");
    longHeadline[QStringLiteral("headline")] = QString(501, QLatin1Char('h'));
    EXPECT_EQ(code(rc.cmdRoadmapLogAppendForTest(longHeadline).object()),
              QStringLiteral("too_large"));

    EXPECT_EQ(ants_test::slurpBytes(rmPath(tmp.path())), before) << "file untouched";
}

// ---- ANTS-7428 — an unknown section is refused as every other roadmap_log
// route refuses it: ranked near misses on bad_section, the canonical slug on
// bad_case, and the pass-headings format on both.
TEST(McpRoadmapLogPassWriter, Ants7428SectionRefusalRanksCandidates) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPass));
    const QByteArray before = ants_test::slurpBytes(rmPath(tmp.path()));
    RemoteControl rc(nullptr);

    QJsonObject req = baseReq(tmp.path());
    req[QStringLiteral("status")]   = QStringLiteral("planned");
    req[QStringLiteral("headline")] = QStringLiteral("X.");
    req[QStringLiteral("pass")]     = QStringLiteral("1.9");

    req[QStringLiteral("section")] = QStringLiteral("actve");
    const QJsonObject miss = rc.cmdRoadmapLogAppendForTest(req).object();
    EXPECT_EQ(code(miss), QStringLiteral("bad_section"));
    EXPECT_EQ(miss.value(QStringLiteral("format")).toString(),
              QStringLiteral("pass-headings"));
    EXPECT_GT(miss.value(QStringLiteral("sections_total")).toInt(), 0);
    EXPECT_TRUE(miss.value(QStringLiteral("candidates")).toArray()
                    .contains(QStringLiteral("active")))
        << "the near miss must be offered";

    req[QStringLiteral("section")] = QStringLiteral("Active");
    const QJsonObject cased = rc.cmdRoadmapLogAppendForTest(req).object();
    EXPECT_EQ(code(cased), QStringLiteral("bad_case"));
    EXPECT_EQ(cased.value(QStringLiteral("canonical_slug")).toString(),
              QStringLiteral("active"));
    EXPECT_EQ(cased.value(QStringLiteral("format")).toString(),
              QStringLiteral("pass-headings"));

    EXPECT_EQ(ants_test::slurpBytes(rmPath(tmp.path())), before) << "file untouched";
}

// ---- INV-4 — flip by id rewrites only the Status line (byte-diff).
TEST(McpRoadmapLogPassWriter, Inv4FlipByIdSurgical) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPass));
    const QByteArray before = ants_test::slurpBytes(rmPath(tmp.path()));
    RemoteControl rc(nullptr);

    QJsonObject flip = baseReq(tmp.path());
    flip[QStringLiteral("op")]        = QStringLiteral("flip");
    flip[QStringLiteral("id")]        = QStringLiteral("PASS-1-2");
    flip[QStringLiteral("to_status")] = QStringLiteral("shipped");
    const QJsonObject out = rc.cmdRoadmapLogFlipForTest(flip).object();
    ASSERT_TRUE(okOf(out)) << "code=" << code(out).toStdString();

    const QByteArray after = ants_test::slurpBytes(rmPath(tmp.path()));
    EXPECT_EQ(QString::fromUtf8(after),
              QString::fromUtf8(before).replace(
                  QStringLiteral("- **Status**: todo"),
                  QStringLiteral("- **Status**: done")))
        << "only Pass 1.2's keyword-only Status line changes";
    EXPECT_EQ(recById(tmp.path(), QStringLiteral("PASS-1-2")).status, kDone);
}

// ---- INV-5 — flip preserves emoji-only / emoji+keyword style.
TEST(McpRoadmapLogPassWriter, Inv5FlipPreservesStyle) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPassEmoji));
    RemoteControl rc(nullptr);

    QJsonObject f1 = baseReq(tmp.path());
    f1[QStringLiteral("op")]        = QStringLiteral("flip");
    f1[QStringLiteral("id")]        = QStringLiteral("PASS-2-1");
    f1[QStringLiteral("to_status")] = QStringLiteral("in-progress");
    ASSERT_TRUE(okOf(rc.cmdRoadmapLogFlipForTest(f1).object()));

    QJsonObject f2 = baseReq(tmp.path());
    f2[QStringLiteral("op")]        = QStringLiteral("flip");
    f2[QStringLiteral("id")]        = QStringLiteral("PASS-2-2");
    f2[QStringLiteral("to_status")] = QStringLiteral("considered");
    ASSERT_TRUE(okOf(rc.cmdRoadmapLogFlipForTest(f2).object()));

    const QString after = QString::fromUtf8(ants_test::slurpBytes(rmPath(tmp.path())));
    // emoji-only stays emoji-only
    EXPECT_TRUE(after.contains(QStringLiteral("- **Status**: ") + kInProgress
                               + QStringLiteral("\n")));
    // emoji+keyword keeps both (canonical glyph + capitalised keyword)
    EXPECT_TRUE(after.contains(QStringLiteral("- **Status**: ") + kDeferred
                               + QStringLiteral(" Deferred")));
    EXPECT_EQ(recById(tmp.path(), QStringLiteral("PASS-2-1")).status, kInProgress);
    EXPECT_EQ(recById(tmp.path(), QStringLiteral("PASS-2-2")).status, kDeferred);
}

// ---- INV-6 — flip of a status-less pass inserts a Status line.
TEST(McpRoadmapLogPassWriter, Inv6FlipInsertsMissingStatus) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPassNoStatus));
    RemoteControl rc(nullptr);

    QJsonObject flip = baseReq(tmp.path());
    flip[QStringLiteral("op")]        = QStringLiteral("flip");
    flip[QStringLiteral("id")]        = QStringLiteral("PASS-3-3");
    flip[QStringLiteral("to_status")] = QStringLiteral("shipped");
    ASSERT_TRUE(okOf(rc.cmdRoadmapLogFlipForTest(flip).object()));

    const QString after = QString::fromUtf8(ants_test::slurpBytes(rmPath(tmp.path())));
    EXPECT_TRUE(after.contains(
        QStringLiteral("#### Pass 3.3 NoStatus\n- **Status**: done")));
    EXPECT_EQ(recById(tmp.path(), QStringLiteral("PASS-3-3")).status, kDone);
}

// ---- INV-7 — flip_batch flips N by id; unresolvable lands in skipped[].
TEST(McpRoadmapLogPassWriter, Inv7FlipBatchPartial) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPass));
    RemoteControl rc(nullptr);

    QJsonObject fb = baseReq(tmp.path());
    fb[QStringLiteral("to_status")] = QStringLiteral("shipped");
    QJsonArray locs;
    QJsonObject a; a[QStringLiteral("id")] = QStringLiteral("PASS-1-1"); locs.append(a);
    QJsonObject b; b[QStringLiteral("id")] = QStringLiteral("PASS-9-9"); locs.append(b);
    fb[QStringLiteral("locators")] = locs;

    // A dry run previews the same flips and writes nothing.
    const QByteArray before = ants_test::slurpBytes(rmPath(tmp.path()));
    QJsonObject preview = fb;
    preview[QStringLiteral("dry_run")] = true;
    const QJsonObject would = rc.cmdRoadmapLogFlipBatchForTest(preview).object();
    EXPECT_TRUE(would.value(QStringLiteral("dry_run")).toBool());
    EXPECT_EQ(would.value(QStringLiteral("would_flip_count")).toInt(), 1);
    EXPECT_FALSE(would.contains(QStringLiteral("flipped_count")));
    EXPECT_EQ(ants_test::slurpBytes(rmPath(tmp.path())), before);

    const QJsonObject out = rc.cmdRoadmapLogFlipBatchForTest(fb).object();

    ASSERT_TRUE(okOf(out)) << "code=" << code(out).toStdString();
    EXPECT_EQ(out.value(QStringLiteral("flipped_count")).toInt(), 1);
    EXPECT_EQ(out.value(QStringLiteral("skipped_count")).toInt(), 1);
    EXPECT_EQ(recById(tmp.path(), QStringLiteral("PASS-1-1")).status, kDone);
}

// ---- INV-8 — annotate appends a body note; empty note refuses bad_args.
TEST(McpRoadmapLogPassWriter, Inv8Annotate) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPass));
    RemoteControl rc(nullptr);

    QJsonObject ann = baseReq(tmp.path());
    ann[QStringLiteral("op")]   = QStringLiteral("annotate");
    ann[QStringLiteral("id")]   = QStringLiteral("PASS-1-1");
    ann[QStringLiteral("note")] = QStringLiteral("- **Decision**: keep it.");
    ASSERT_TRUE(okOf(rc.cmdRoadmapLogFlipForTest(ann).object()));

    const QString after = QString::fromUtf8(ants_test::slurpBytes(rmPath(tmp.path())));
    EXPECT_TRUE(after.contains(QStringLiteral("- **Decision**: keep it.")));
    // status unchanged
    EXPECT_EQ(recById(tmp.path(), QStringLiteral("PASS-1-1")).status, kInProgress);

    QJsonObject empty = baseReq(tmp.path());
    empty[QStringLiteral("op")]   = QStringLiteral("annotate");
    empty[QStringLiteral("id")]   = QStringLiteral("PASS-1-1");
    empty[QStringLiteral("note")] = QStringLiteral("");
    EXPECT_EQ(code(rc.cmdRoadmapLogFlipForTest(empty).object()),
              QStringLiteral("bad_args"));
}

// ---- Every date a pass writer stamps is RoadmapClock's day.
TEST(McpRoadmapLogPassWriter, Ants6928WriterDatesReadTheRoadmapClock) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(),
        "# P\n\n## Active\n\n"
        "#### Pass 1.1 First\n- **Status**: todo (2020-01-01). Lanes: a.\n\n"
        "#### Pass 1.2 Second\n- **Status**: todo\n"));
    RemoteControl rc(nullptr);
    struct ClockPin {
        ~ClockPin() { RoadmapClock::setTodayForTest(QDate()); }
    } pin;
    RoadmapClock::setTodayForTest(QDate(2031, 5, 6));

    QJsonObject flip = baseReq(tmp.path());
    flip[QStringLiteral("op")]     = QStringLiteral("flip");
    flip[QStringLiteral("id")]     = QStringLiteral("PASS-1-1");
    flip[QStringLiteral("to_status")] = QStringLiteral("shipped");
    ASSERT_TRUE(okOf(rc.cmdRoadmapLogFlipForTest(flip).object()));

    QJsonObject ann = baseReq(tmp.path());
    ann[QStringLiteral("op")]   = QStringLiteral("annotate");
    ann[QStringLiteral("id")]   = QStringLiteral("PASS-1-2");
    ann[QStringLiteral("note")] = QStringLiteral("plain words");
    ASSERT_TRUE(okOf(rc.cmdRoadmapLogFlipForTest(ann).object()));

    const QString after = QString::fromUtf8(ants_test::slurpBytes(rmPath(tmp.path())));
    EXPECT_TRUE(after.contains(
        QStringLiteral("- **Status**: done (2031-05-06). Lanes: a.")))
        << after.toStdString();
    EXPECT_TRUE(after.contains(
        QStringLiteral("- **Progress** (2031-05-06): plain words")))
        << after.toStdString();
}

// ---- INV-10 — no pass write path mutates .roadmap-counter.
TEST(McpRoadmapLogPassWriter, Inv10NoCounterMutation) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPass));
    ASSERT_TRUE(writeFile(counterPath(tmp.path()), QByteArray("100\n")));

    RemoteControl rc(nullptr);
    QJsonObject req = baseReq(tmp.path());
    req[QStringLiteral("section")]  = QStringLiteral("active");
    req[QStringLiteral("status")]   = QStringLiteral("planned");
    req[QStringLiteral("headline")] = QStringLiteral("Counter-safe.");
    req[QStringLiteral("pass")]     = QStringLiteral("1.7");
    ASSERT_TRUE(okOf(rc.cmdRoadmapLogAppendForTest(req).object()));

    EXPECT_EQ(ants_test::slurpBytes(counterPath(tmp.path())), QByteArray("100\n"))
        << "INV-10: .roadmap-counter byte-identical";
}

// ---- INV-13 — flip targets the FIRST of two Status lines.
TEST(McpRoadmapLogPassWriter, Inv13FirstStatusOnly) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPassTwoStatus));
    RemoteControl rc(nullptr);

    QJsonObject flip = baseReq(tmp.path());
    flip[QStringLiteral("op")]        = QStringLiteral("flip");
    flip[QStringLiteral("id")]        = QStringLiteral("PASS-4-1");
    flip[QStringLiteral("to_status")] = QStringLiteral("shipped");
    ASSERT_TRUE(okOf(rc.cmdRoadmapLogFlipForTest(flip).object()));

    const QString after = QString::fromUtf8(ants_test::slurpBytes(rmPath(tmp.path())));
    EXPECT_TRUE(after.contains(QStringLiteral(
        "#### Pass 4.1 Two\n- **Status**: done\n- **Status**: todo")))
        << "first Status rewritten, second left as-is";
}

// ---- INV-14 — append_batch skip-and-continue; all-invalid leaves file.
TEST(McpRoadmapLogPassWriter, Inv14AppendBatchPartial) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPass));
    RemoteControl rc(nullptr);

    auto mk = [](const QString &pass, const QString &headline) {
        QJsonObject b;
        if (!pass.isEmpty()) b[QStringLiteral("pass")] = pass;
        b[QStringLiteral("status")]   = QStringLiteral("planned");
        b[QStringLiteral("headline")] = headline;
        return b;
    };

    QJsonObject batch = baseReq(tmp.path());
    batch[QStringLiteral("section")] = QStringLiteral("active");
    QJsonArray bs;
    bs.append(mk(QStringLiteral("1.5"), QStringLiteral("Valid.")));
    bs.append(mk(QString(),             QStringLiteral("No pass.")));  // invalid
    batch[QStringLiteral("bullets")] = bs;
    const QJsonObject out = rc.cmdRoadmapLogAppendBatchForTest(batch).object();

    ASSERT_TRUE(okOf(out)) << "code=" << code(out).toStdString();
    EXPECT_EQ(out.value(QStringLiteral("applied_count")).toInt(), 1);
    EXPECT_EQ(out.value(QStringLiteral("skipped_count")).toInt(), 1);
    EXPECT_TRUE(ants_test::slurpBytes(rmPath(tmp.path())).contains("#### Pass 1.5 Valid."));

    // all-invalid batch → file untouched.
    const QByteArray before = ants_test::slurpBytes(rmPath(tmp.path()));
    QJsonObject allBad = baseReq(tmp.path());
    allBad[QStringLiteral("section")] = QStringLiteral("active");
    QJsonArray bad;
    bad.append(mk(QString(), QStringLiteral("Nope.")));
    allBad[QStringLiteral("bullets")] = bad;
    const QJsonObject out2 = rc.cmdRoadmapLogAppendBatchForTest(allBad).object();
    EXPECT_EQ(out2.value(QStringLiteral("applied_count")).toInt(), 0);
    EXPECT_EQ(ants_test::slurpBytes(rmPath(tmp.path())), before) << "all-invalid: untouched";

    // ANTS-7273 — an all-invalid dry run still says it was a dry run, as the
    // store path's reply does.
    allBad[QStringLiteral("dry_run")] = true;
    const QJsonObject out3 = rc.cmdRoadmapLogAppendBatchForTest(allBad).object();
    EXPECT_EQ(out3.value(QStringLiteral("applied_count")).toInt(), 0);
    ASSERT_TRUE(out3.value(QStringLiteral("dry_run")).isBool())
        << QJsonDocument(out3).toJson().toStdString();
    EXPECT_TRUE(out3.value(QStringLiteral("dry_run")).toBool());
}

// ---- INV-14 — two bullets cannot name one pass; a dry-run append echoes
// the block it would write.
TEST(McpRoadmapLogPassWriter, Inv14DuplicatePassInOneBatch) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPass));
    RemoteControl rc(nullptr);
    const auto mk = [](const QString &headline) {
        return QJsonObject{{QStringLiteral("pass"), QStringLiteral("1.5")},
                           {QStringLiteral("status"), QStringLiteral("planned")},
                           {QStringLiteral("headline"), headline}};
    };

    QJsonObject one = baseReq(tmp.path());
    one[QStringLiteral("section")]  = QStringLiteral("active");
    one[QStringLiteral("status")]   = QStringLiteral("planned");
    one[QStringLiteral("headline")] = QStringLiteral("Preview.");
    one[QStringLiteral("pass")]     = QStringLiteral("1.5");
    one[QStringLiteral("dry_run")]  = true;
    const QJsonObject preview = rc.cmdRoadmapLogAppendForTest(one).object();
    ASSERT_TRUE(okOf(preview)) << "code=" << code(preview).toStdString();
    EXPECT_TRUE(preview.value(QStringLiteral("bullet")).toString()
                    .contains(QStringLiteral("#### Pass 1.5 Preview.")));

    QJsonObject batch = baseReq(tmp.path());
    batch[QStringLiteral("section")] = QStringLiteral("active");
    batch[QStringLiteral("bullets")] =
        QJsonArray{mk(QStringLiteral("First.")), mk(QStringLiteral("Second."))};
    const QJsonObject out = rc.cmdRoadmapLogAppendBatchForTest(batch).object();
    ASSERT_TRUE(okOf(out)) << "code=" << code(out).toStdString();
    EXPECT_EQ(out.value(QStringLiteral("applied_count")).toInt(), 1);
    const QJsonArray skipped = out.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1);
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("code")).toString(),
              QStringLiteral("id_taken"));
    EXPECT_FALSE(ants_test::slurpBytes(rmPath(tmp.path())).contains("Second."));
}

// ---- INV-15 — append into an empty section lands under its heading.
TEST(McpRoadmapLogPassWriter, Inv15EmptySection) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPassEmptySection));
    RemoteControl rc(nullptr);

    QJsonObject req = baseReq(tmp.path());
    req[QStringLiteral("section")]  = QStringLiteral("empty");
    req[QStringLiteral("status")]   = QStringLiteral("planned");
    req[QStringLiteral("headline")] = QStringLiteral("Into empty.");
    req[QStringLiteral("pass")]     = QStringLiteral("7.1");
    ASSERT_TRUE(okOf(rc.cmdRoadmapLogAppendForTest(req).object()));

    const QString after = QString::fromUtf8(ants_test::slurpBytes(rmPath(tmp.path())));
    const int emptyPos = after.indexOf(QStringLiteral("## Empty"));
    const int passPos  = after.indexOf(QStringLiteral("#### Pass 7.1 Into empty."));
    const int otherPos = after.indexOf(QStringLiteral("## Other"));
    ASSERT_GE(emptyPos, 0);
    ASSERT_GE(passPos, 0);
    ASSERT_GE(otherPos, 0);
    EXPECT_LT(emptyPos, passPos) << "block under ## Empty";
    EXPECT_LT(passPos, otherPos) << "block before ## Other";
}

// ---- INV-16 — a stray `pass` on a GFM/ants-v1 roadmap is ignored.
TEST(McpRoadmapLogPassWriter, Inv16StrayPassOnV1Ignored) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kV1));
    ASSERT_TRUE(writeFile(counterPath(tmp.path()), QByteArray("100\n")));
    RemoteControl rc(nullptr);

    QJsonObject req = baseReq(tmp.path());
    req[QStringLiteral("section")]  = QStringLiteral("work-items");
    req[QStringLiteral("status")]   = QStringLiteral("planned");
    req[QStringLiteral("headline")] = QStringLiteral("Control item.");
    req[QStringLiteral("kind")]     = QStringLiteral("test");
    req[QStringLiteral("source")]   = QStringLiteral("ants-2126");
    req[QStringLiteral("pass")]     = QStringLiteral("9.9");  // stray
    const QJsonObject out = rc.cmdRoadmapLogAppendForTest(req).object();

    ASSERT_TRUE(okOf(out)) << "code=" << code(out).toStdString();
    EXPECT_NE(out.value(QStringLiteral("format")).toString(),
              QStringLiteral("pass-headings"));
    EXPECT_FALSE(out.value(QStringLiteral("id")).toString()
                     .startsWith(QStringLiteral("PASS-")))
        << "ants-v1 append allocates an ANTS-NNNN id, not a PASS id";
}

// ---- INV-11 — passStatusKeyword is the total 4→keyword map.
TEST(McpRoadmapLogPassWriter, Inv11StatusKeywordMap) {
    EXPECT_EQ(PassHeadingWrite::passStatusKeyword(QStringLiteral("planned")),
              QStringLiteral("todo"));
    EXPECT_EQ(PassHeadingWrite::passStatusKeyword(QStringLiteral("in-progress")),
              QStringLiteral("in-progress"));
    EXPECT_EQ(PassHeadingWrite::passStatusKeyword(QStringLiteral("shipped")),
              QStringLiteral("done"));
    EXPECT_EQ(PassHeadingWrite::passStatusKeyword(QStringLiteral("considered")),
              QStringLiteral("deferred"));
    EXPECT_TRUE(PassHeadingWrite::passStatusKeyword(QStringLiteral("frob")).isEmpty());
}

// ---- INV-17 (ANTS-4117) — a roadmap whose pass blocks are `---`-separated
// gets an appended block that closes the same way, and every append echoes
// the block it rendered so the caller can see the shape without re-reading.
TEST(McpRoadmapLogPassWriter, Inv17SeparatorConformsAndBulletEcho) {
    // Same shape as kPass, but every block ends in a `---` rule.
    const char *kPassSeparated =
        "# Project Passes\n"
        "\n"
        "## Active\n"
        "\n"
        "#### Pass 1.1 First pass\n"
        "- **Status**: planned\n"
        "\n"
        "---\n"
        "\n"
        "#### Pass 1.2 Second pass\n"
        "- **Status**: planned\n"
        "\n"
        "---\n";

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPassSeparated));

    RemoteControl rc(nullptr);
    QJsonObject req = baseReq(tmp.path());
    req[QStringLiteral("section")]  = QStringLiteral("active");
    req[QStringLiteral("status")]   = QStringLiteral("planned");
    req[QStringLiteral("headline")] = QStringLiteral("Third pass.");
    req[QStringLiteral("pass")]     = QStringLiteral("1.3");
    const QJsonObject out = rc.cmdRoadmapLogAppendForTest(req).object();

    ASSERT_TRUE(okOf(out)) << "code=" << code(out).toStdString();
    const QString bullet = out.value(QStringLiteral("bullet")).toString();
    EXPECT_TRUE(bullet.contains(QStringLiteral("#### Pass 1.3 Third pass.")))
        << "the write envelope echoes the rendered block, not only its size";
    EXPECT_TRUE(bullet.endsWith(QStringLiteral("\n\n---")))
        << "the appended block closes the way this file closes its others";

    const QByteArray after = ants_test::slurpBytes(rmPath(tmp.path()));
    EXPECT_EQ(static_cast<int>(after.count("---")), 3)
        << "one separator per block — the new one included";
    // The reader still synthesises the id, so the round-trip is unaffected.
    EXPECT_EQ(recById(tmp.path(), QStringLiteral("PASS-1-3")).status, kTodo);

    // Control: a file that does NOT use separators gets none. The shape
    // ANTS-2126 § 2.2 renders is unchanged for every roadmap but the ones
    // whose own blocks show the convention.
    QTemporaryDir plain;
    ASSERT_TRUE(plain.isValid());
    ASSERT_TRUE(seed(plain.path(), kPass));
    QJsonObject req2 = baseReq(plain.path());
    req2[QStringLiteral("section")]  = QStringLiteral("active");
    req2[QStringLiteral("status")]   = QStringLiteral("planned");
    req2[QStringLiteral("headline")] = QStringLiteral("Third pass.");
    req2[QStringLiteral("pass")]     = QStringLiteral("1.3");
    const QJsonObject out2 = rc.cmdRoadmapLogAppendForTest(req2).object();
    ASSERT_TRUE(okOf(out2));
    EXPECT_FALSE(out2.value(QStringLiteral("bullet")).toString()
                     .contains(QStringLiteral("---")));
    EXPECT_FALSE(ants_test::slurpBytes(rmPath(plain.path())).contains("---"));
}

// ---- Pure helper — id synthesis strips leading zeros, keeps sub-pass.
TEST(McpRoadmapLogPassWriter, IdFromDesignator) {
    EXPECT_EQ(PassHeadingWrite::passIdFromDesignator(QStringLiteral("43.05")),
              QStringLiteral("PASS-43-5"));
    EXPECT_EQ(PassHeadingWrite::passIdFromDesignator(QStringLiteral("7.1.B")),
              QStringLiteral("PASS-7-1-B"));
    EXPECT_TRUE(PassHeadingWrite::passIdFromDesignator(QStringLiteral("bad")).isEmpty());
}

// ANTS-4354 — a batch may name its pass ONCE at the call, or per bullet.
//
// The report's framing needs a correction worth recording: a per-bullet
// `pass` already worked (INV-14 above relies on it) — what was missing was
// that the item SCHEMA never advertised the field, so a caller reading the
// schema put `pass` at the top level, where append_batch never read it. Every
// bullet then refused bad_args "pass is required", byte-identically to
// passing nothing — the shape that reads as "I passed it wrong" and invites
// retries that cannot work. So the op could write NONE on this dialect, worse
// than the all-under-one-heading the schema suggested.
TEST(McpRoadmapLogPassWriter, Ants4354CallLevelPassIsTheBatchFallback) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPass));
    RemoteControl rc(nullptr);

    auto mk = [](const QString &pass, const QString &headline) {
        QJsonObject b;
        if (!pass.isEmpty()) b[QStringLiteral("pass")] = pass;
        b[QStringLiteral("status")]   = QStringLiteral("planned");
        b[QStringLiteral("headline")] = headline;
        return b;
    };

    // Top-level `pass` on a bullet naming none — the call the schema led
    // callers to make, and the one that used to write nothing at all.
    QJsonObject batch = baseReq(tmp.path());
    batch[QStringLiteral("section")] = QStringLiteral("active");
    batch[QStringLiteral("pass")]    = QStringLiteral("2.1");
    QJsonArray bs;
    bs.append(mk(QString(), QStringLiteral("Takes the call's pass.")));
    // …and a per-bullet pass still WINS over the call-level one, so a batch
    // of N passes can name N designators. That is the property the op exists
    // for. Two bullets cannot share one: a designator names one item.
    bs.append(mk(QStringLiteral("2.2"), QStringLiteral("Names its own.")));
    bs.append(mk(QStringLiteral("2.3"), QStringLiteral("So does this one.")));
    batch[QStringLiteral("bullets")] = bs;

    const QJsonObject out = rc.cmdRoadmapLogAppendBatchForTest(batch).object();
    ASSERT_TRUE(okOf(out)) << "code=" << code(out).toStdString();
    EXPECT_EQ(out.value(QStringLiteral("applied_count")).toInt(), 3);
    EXPECT_EQ(out.value(QStringLiteral("skipped_count")).toInt(), 0);

    const QByteArray md = ants_test::slurpBytes(rmPath(tmp.path()));
    EXPECT_TRUE(md.contains("#### Pass 2.1 Takes the call's pass."));
    EXPECT_TRUE(md.contains("#### Pass 2.2 Names its own."))
        << "a per-bullet pass must override the call-level fallback";
    EXPECT_TRUE(md.contains("#### Pass 2.3 So does this one."));

    // With neither, the refusal now says where the field can go — the old
    // message named a parameter the caller had no slot to satisfy.
    QJsonObject none = baseReq(tmp.path());
    none[QStringLiteral("section")] = QStringLiteral("active");
    QJsonArray one;
    one.append(mk(QString(), QStringLiteral("Nowhere to land.")));
    none[QStringLiteral("bullets")] = one;
    const QJsonObject out2 =
        rc.cmdRoadmapLogAppendBatchForTest(none).object();
    EXPECT_EQ(out2.value(QStringLiteral("applied_count")).toInt(), 0);
    const QJsonArray sk = out2.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(sk.size(), 1);
    EXPECT_TRUE(sk.at(0).toObject().value(QStringLiteral("error"))
                    .toString().contains(QStringLiteral("per bullet")))
        << "the refusal must name a slot the caller actually has";
}

// ANTS-6372 — the call-level status is the batch fallback too, as `pass` is;
// a bullet's own status still wins.
TEST(McpRoadmapLogPassWriter, Ants6372CallLevelStatusIsTheBatchFallback) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(seed(tmp.path(), kPass));
    RemoteControl rc(nullptr);

    QJsonObject batch = baseReq(tmp.path());
    batch[QStringLiteral("section")] = QStringLiteral("active");
    batch[QStringLiteral("pass")]    = QStringLiteral("2.1");
    batch[QStringLiteral("status")]  = QStringLiteral("planned");
    QJsonObject a, b;
    a[QStringLiteral("headline")] = QStringLiteral("Takes the call's status.");
    b[QStringLiteral("headline")] = QStringLiteral("Names its own.");
    b[QStringLiteral("pass")]     = QStringLiteral("2.2");
    b[QStringLiteral("status")]   = QStringLiteral("in-progress");
    batch[QStringLiteral("bullets")] = QJsonArray{a, b};

    const QJsonObject out = rc.cmdRoadmapLogAppendBatchForTest(batch).object();
    ASSERT_TRUE(okOf(out)) << "code=" << code(out).toStdString();
    EXPECT_EQ(out.value(QStringLiteral("applied_count")).toInt(), 2)
        << QJsonDocument(out).toJson().toStdString();
    const QByteArray md = ants_test::slurpBytes(rmPath(tmp.path()));
    EXPECT_TRUE(md.contains("#### Pass 2.1 Takes the call's status.\n- **Status**: todo"))
        << md.toStdString();
    EXPECT_TRUE(md.contains("#### Pass 2.2 Names its own.\n- **Status**: in-progress"))
        << md.toStdString();
}

// ANTS-7272 — every pass writer reads the Status line the reader reads: the
// first one that classifies. A content-free "- **Status**:" line above it is
// skipped by the redate, the resolution note and the house-word vote alike.
TEST(McpRoadmapLogPassWriter, Ants7272EmptyStatusLineIsSkippedByEveryWriter) {
    const QString body = QStringLiteral(
        "- **Status**:\n"
        "- **Status**: shipped (2026-01-01). Lanes: docs.\n"
        "- **Finding**: x");
    EXPECT_EQ(PassHeadingWrite::redatePassStatus(body, QStringLiteral("2026-12-09")),
              QStringLiteral("- **Status**:\n"
                             "- **Status**: shipped (2026-12-09). Lanes: docs.\n"
                             "- **Finding**: x"));
    EXPECT_EQ(PassHeadingWrite::insertPassNoteAboveStatus(body, QStringLiteral("- note")),
              QStringLiteral("- **Status**:\n"
                             "- note\n"
                             "- **Status**: shipped (2026-01-01). Lanes: docs.\n"
                             "- **Finding**: x"));
    EXPECT_EQ(PassHeadingWrite::passStatusWordFor(QStringLiteral("done"), {body}),
              QStringLiteral("shipped"));
}

// ANTS-7910 — the pass-headings writers (append, append_batch, flip) take the
// lifecycle emoji as an alias for its word, as the GFM paths do.
TEST(McpRoadmapLogPassWriter, StatusKeywordTakesTheEmoji) {
    EXPECT_EQ(PassHeadingWrite::passStatusKeyword(QString::fromUtf8("\xF0\x9F\x93\x8B")),  // 📋
              QStringLiteral("todo"));
    EXPECT_EQ(PassHeadingWrite::passStatusKeyword(QString::fromUtf8("\xE2\x9C\x85")),  // ✅
              QStringLiteral("done"));
}
