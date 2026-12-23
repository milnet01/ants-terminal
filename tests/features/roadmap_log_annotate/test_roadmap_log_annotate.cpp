// ANTS-1717 / ANTS-1793 — feature-conformance test for roadmap_log
// note append (op:"annotate" + op:"flip" with `note`). Behavioural:
// drives cmdRoadmapLogFlipForTest against a seeded temp ROADMAP and
// asserts file content + envelope. Source-grep for the descriptor /
// schema / fenced-refusal surface.

#include "../../_support/expect.h"
#include "remotecontrol.h"
#include "roadmapparse.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <QByteArray>
#include <QFileInfo>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

#include <string>

ANTS_TEST_SCOPE();

namespace {

// ants-v1 seed, padded past kRoadmapMinParseableSize (1024 B) so the
// flip path's ants-v1 walker fallback engages. 📋 = U+1F4CB.
QByteArray seedV1() {
    QByteArray b =
        "# Test Roadmap\n\n"
        "Intro paragraph that exists purely to pad the file past the\n"
        "1 KiB minimum-parseable-size gate the flip path enforces\n"
        "before it will trust an ants-v1 walk. Lorem ipsum dolor sit\n"
        "amet, consectetur adipiscing elit, sed do eiusmod tempor\n"
        "incididunt ut labore et dolore magna aliqua. Ut enim ad minim\n"
        "veniam, quis nostrud exercitation ullamco laboris nisi ut\n"
        "aliquip ex ea commodo consequat. Duis aute irure dolor in\n"
        "reprehenderit in voluptate velit esse cillum dolore eu fugiat\n"
        "nulla pariatur. Excepteur sint occaecat cupidatat non\n"
        "proident, sunt in culpa qui officia deserunt mollit anim id\n"
        "est laborum. More padding to be safe and clear the gate with\n"
        "comfortable headroom for the parser and the size check above.\n"
        "Sed ut perspiciatis unde omnis iste natus error sit\n"
        "voluptatem accusantium doloremque laudantium, totam rem\n"
        "aperiam, eaque ipsa quae ab illo inventore veritatis et quasi\n"
        "architecto beatae vitae dicta sunt explicabo. Nemo enim ipsam\n"
        "voluptatem quia voluptas sit aspernatur aut odit aut fugit,\n"
        "sed quia consequuntur magni dolores eos qui ratione.\n"
        "\n"
        "## Work Items\n\n"
        "- \xF0\x9F\x93\x8B [ANTS-0042] **Seed bullet headline.**\n"
        "  First body line.\n"
        "  Source: seed.\n"
        "\n";
    return b;
}

// GFM seed — walker runs regardless of size. Plain (non-bold)
// headline so a headline locator matches verbatim.
QByteArray seedGfm() {
    return QByteArray(
        "# Test Roadmap\n\n"
        "## Work Items\n\n"
        "- [ ] Some GFM headline.\n"
        "  First body line.\n"
        "\n");
}

// ANTS-3696 fixture — seedV1()'s bullet has ONE unbroken run of indented
// body lines, which is why a walk that stopped at the first blank line
// looked correct for years. This adds a bullet whose body has paragraphs,
// which is what a well-documented roadmap item actually looks like.
QByteArray seedV1MultiPara() {
    QByteArray b = seedV1();
    b += "- \xF0\x9F\x93\x8B [ANTS-0043] **Multi-paragraph bullet.**\n"
         "  First paragraph of the body.\n"
         "\n"
         "  Second paragraph of the body.\n"
         "  Source: multi.\n"
         "\n";
    return b;
}

bool writeFile(const QString &path, const QByteArray &body) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const bool ok = (f.write(body) == body.size());
    f.close();
    return ok;
}

QByteArray readFile(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

QString roadmapPath(const QString &root) {
    return QDir(root).filePath(QStringLiteral("ROADMAP.md"));
}

QJsonObject req(const QString &root, const QString &op) {
    QJsonObject o;
    o[QStringLiteral("caller_cwd")] = root;
    o[QStringLiteral("op")]         = op;
    return o;
}


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}

int countOccurrences(const std::string &hay, const std::string &needle) {
    int n = 0;
    for (std::string::size_type p = hay.find(needle);
         p != std::string::npos;
         p = hay.find(needle, p + needle.size())) {
        ++n;
    }
    return n;
}

}  // namespace

// INV-2 + INV-7 — annotate appends a note, leaves status unchanged, and
// lands the note at the END of the body (after the Source: line).
TEST(roadmap_log_annotate, Inv2Inv7AnnotateAppendsAtBodyEnd) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
    r[QStringLiteral("note")] =
        QStringLiteral("Progress 2026-05-25: did the bounded slice.");
    const QJsonObject resp =
        rc.cmdRoadmapLogFlipForTest(r).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << "annotate should succeed";
    EXPECT_EQ(resp.value(QStringLiteral("op")).toString(),
              QStringLiteral("annotate"));
    EXPECT_EQ(resp.value(QStringLiteral("from_status")).toString(),
              resp.value(QStringLiteral("to_status")).toString())
        << "annotate must not change status";
    EXPECT_TRUE(resp.value(QStringLiteral("note_appended")).toBool());

    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    EXPECT_TRUE(contains(md,
        "Progress 2026-05-25: did the bounded slice."))
        << "note text must be written into the file";
    // Status emoji line unchanged (still planned).
    EXPECT_TRUE(contains(md,
        "- \xF0\x9F\x93\x8B [ANTS-0042] **Seed bullet headline.**"));
    // INV-7: note sits AFTER the Source: line (body end), not after
    // the headline.
    const auto srcPos  = md.find("Source: seed.");
    const auto notePos = md.find("Progress 2026-05-25:");
    ASSERT_NE(srcPos,  std::string::npos);
    ASSERT_NE(notePos, std::string::npos);
    EXPECT_LT(srcPos, notePos)
        << "note must land at the end of the body, after Source:";
    // Note carries the 2-space body indent.
    EXPECT_TRUE(contains(md,
        "  Progress 2026-05-25: did the bounded slice."));
}

// INV-3 — annotate without a note refuses missing_field.
TEST(roadmap_log_annotate, Inv3AnnotateRequiresNote) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")] = QStringLiteral("ANTS-0042");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("missing_field"));
}

// INV-3 — a note that scrubs to nothing refuses as a missing one does.
TEST(roadmap_log_annotate, Inv3NoteScrubbedToEmptyRefuses) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));
    const QByteArray before = readFile(roadmapPath(tmp.path()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
    r[QStringLiteral("note")] =
        QStringLiteral("<parameter name=\"lanes\">a,b</parameter>");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();

    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("missing_field"));
    EXPECT_EQ(readFile(roadmapPath(tmp.path())), before);
}

// INV-8 — a bullet inside a fenced code block refuses.
TEST(roadmap_log_annotate, Inv8FencedBulletRefused) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()),
        seedV1() + "```\n- \xF0\x9F\x93\x8B [ANTS-0050] **Fenced bullet.**\n```\n"));
    const QByteArray before = readFile(roadmapPath(tmp.path()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0050");
    r[QStringLiteral("note")] = QStringLiteral("A note.");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();

    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("anchor_unsafe_context"))
        << resp.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(readFile(roadmapPath(tmp.path())), before);
}

// INV-10 — flip_batch retried with the same note does not append it twice.
TEST(roadmap_log_annotate, Inv10FlipBatchRetryDedupesNote) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    const auto flip = [&] {
        QJsonObject r = req(tmp.path(), QStringLiteral("flip_batch"));
        r[QStringLiteral("to_status")] = QStringLiteral("shipped");
        r[QStringLiteral("locators")] = QJsonArray{QJsonObject{
            {QStringLiteral("id"), QStringLiteral("ANTS-0042")},
            {QStringLiteral("note"), QStringLiteral("Resolved by the batch.")}}};
        return rc.cmdRoadmapLogFlipBatchForTest(r).object();
    };
    ASSERT_TRUE(flip().value(QStringLiteral("ok")).toBool());
    const QJsonObject second = flip();
    ASSERT_TRUE(second.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(second.value(QStringLiteral("flipped")).toArray().at(0).toObject()
                    .value(QStringLiteral("note_already_present")).toBool());
    EXPECT_EQ(1, countOccurrences(readFile(roadmapPath(tmp.path())).toStdString(),
                                  "Resolved by the batch."));
}

// ANTS-7272 — a locator refusal names the op that was called: annotate with
// no locator, and annotate with only a line_range, both say op:"annotate".
TEST(roadmap_log_annotate, Ants7272MissingLocatorNamesAnnotate) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));
    RemoteControl rc(nullptr);

    QJsonObject bare = req(tmp.path(), QStringLiteral("annotate"));
    bare[QStringLiteral("note")] = QStringLiteral("A note.");
    QJsonObject ranged = bare;
    ranged[QStringLiteral("line_range")] = QJsonArray{1, 9999};
    for (const QJsonObject &r : {bare, ranged}) {
        const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("missing_field"));
        const std::string err = resp.value(QStringLiteral("error")).toString().toStdString();
        EXPECT_TRUE(contains(err, "op:\"annotate\"")) << err;
        EXPECT_FALSE(contains(err, "op:\"flip\"")) << err;
    }
}

// ANTS-2053 — a roadmap_query synthetic id (10 lowercase base36 chars,
// the content-hash emitted for an ID-less GFM bullet) is not a valid
// roadmap_log locator. flip/annotate must refuse with the targeted
// synthetic_id_not_locatable code naming the headline/anchor fallback,
// not a generic bullet_not_found.
TEST(roadmap_log_annotate, Ants2053SyntheticIdRefusedWithTargetedCode) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedGfm()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("flip"));
    r[QStringLiteral("id")]        = QStringLiteral("czf2ld2kjz");  // synthetic shape
    r[QStringLiteral("to_status")] = QStringLiteral("shipped");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("synthetic_id_not_locatable"));
    EXPECT_EQ(resp.value(QStringLiteral("locator")).toString(),
              QStringLiteral("czf2ld2kjz"));
    EXPECT_FALSE(resp.value(QStringLiteral("hint")).toString().isEmpty());
}

// A non-synthetic-shaped missing id still gets the generic
// bullet_not_found — the targeted refusal must not over-fire.
TEST(roadmap_log_annotate, Ants2053NonSyntheticMissStaysBulletNotFound) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedGfm()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("flip"));
    r[QStringLiteral("id")]        = QStringLiteral("ANTS-9999");  // real shape, absent
    r[QStringLiteral("to_status")] = QStringLiteral("shipped");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bullet_not_found"));
}

// INV-4 — annotate + to_status refuses bad_op_combo.
TEST(roadmap_log_annotate, Inv4AnnotateRejectsToStatus) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]        = QStringLiteral("ANTS-0042");
    r[QStringLiteral("note")]      = QStringLiteral("x.");
    r[QStringLiteral("to_status")] = QStringLiteral("shipped");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_op_combo"));
}

// INV-5 — flip + note flips the status AND appends the note.
TEST(roadmap_log_annotate, Inv5FlipWithNote) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("flip"));
    r[QStringLiteral("id")]        = QStringLiteral("ANTS-0042");
    r[QStringLiteral("to_status")] = QStringLiteral("shipped");
    r[QStringLiteral("note")]      =
        QStringLiteral("Resolved 2026-05-25: fixed the thing.");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("op")).toString(),
              QStringLiteral("flip"));
    EXPECT_EQ(resp.value(QStringLiteral("to_status")).toString(),
              QStringLiteral("✅"));
    EXPECT_TRUE(resp.value(QStringLiteral("note_appended")).toBool());

    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    EXPECT_TRUE(contains(md,
        "- \xE2\x9C\x85 [ANTS-0042] **Seed bullet headline.**"))
        << "status must flip to shipped (✅)";
    EXPECT_TRUE(contains(md, "Resolved 2026-05-25: fixed the thing."));
}

// INV-6 — flip without note is unchanged: status flips, no
// note_appended field (back-compat).
TEST(roadmap_log_annotate, Inv6FlipWithoutNoteBackCompat) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("flip"));
    r[QStringLiteral("id")]        = QStringLiteral("ANTS-0042");
    r[QStringLiteral("to_status")] = QStringLiteral("shipped");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(resp.contains(QStringLiteral("note_appended")))
        << "no note ⇒ no note_appended field (back-compat shape)";
    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    EXPECT_TRUE(contains(md,
        "- \xE2\x9C\x85 [ANTS-0042] **Seed bullet headline.**"));
}

// INV-10 (ANTS-3440) — a retried flip with an identical trailing note is
// idempotent: the note is NOT duplicated, and the retry reports
// note_already_present:true / note_appended:false. This is the
// retry-safety half of ANTS-3440 — a committed flip that surfaces to the
// caller as a transport timeout gets retried, and the retry must not
// double-append the resolution note.
TEST(roadmap_log_annotate, Inv10RetryDedupesIdenticalNote) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    auto flip = [&] {
        QJsonObject r = req(tmp.path(), QStringLiteral("flip"));
        r[QStringLiteral("id")]        = QStringLiteral("ANTS-0042");
        r[QStringLiteral("to_status")] = QStringLiteral("shipped");
        r[QStringLiteral("note")]      =
            QStringLiteral("Resolved 2026-07-09: fixed the flaky transport.");
        return rc.cmdRoadmapLogFlipForTest(r).object();
    };

    const QJsonObject first = flip();
    EXPECT_TRUE(first.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(first.value(QStringLiteral("note_appended")).toBool());
    EXPECT_FALSE(first.contains(QStringLiteral("note_already_present")))
        << "first flip genuinely appends — no already-present signal";

    // Retry (caller saw a false transport timeout on the first call).
    const QJsonObject second = flip();
    EXPECT_TRUE(second.value(QStringLiteral("ok")).toBool())
        << "retry must still succeed (idempotent)";
    EXPECT_TRUE(second.value(QStringLiteral("note_already_present")).toBool())
        << "retry must flag the note as already present";
    EXPECT_FALSE(second.value(QStringLiteral("note_appended")).toBool())
        << "retry must not claim a fresh append";

    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    EXPECT_EQ(1, countOccurrences(md,
        "Resolved 2026-07-09: fixed the flaky transport."))
        << "the resolution note must appear exactly once after a retry";
    // Status still shipped (the flip half is naturally idempotent).
    EXPECT_TRUE(contains(md,
        "- \xE2\x9C\x85 [ANTS-0042] **Seed bullet headline.**"));
}

// INV-8 — note is scrubbed of leaked tool-call XML.
TEST(roadmap_log_annotate, Inv8NoteScrubsLeakedXml) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
    r[QStringLiteral("note")] = QStringLiteral(
        "Clean prose."
        "<parameter name=\"lanes\">a,b</parameter>");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    EXPECT_TRUE(contains(md, "Clean prose."));
    EXPECT_FALSE(contains(md, "<parameter"))
        << "leaked <parameter> wrapper must be scrubbed from the note";
}

// Cross-format — annotate works on a GFM-task-list bullet too (the
// ANTS-1717 source was a GFM/narrator roadmap), located by headline,
// with no anchor injection.
TEST(roadmap_log_annotate, GfmAnnotateByHeadline) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedGfm()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("headline")] = QStringLiteral("Some GFM headline.");
    r[QStringLiteral("note")]     =
        QStringLiteral("Progress note on a GFM bullet.");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << "GFM annotate by headline should succeed";
    EXPECT_EQ(resp.value(QStringLiteral("op")).toString(),
              QStringLiteral("annotate"));
    EXPECT_FALSE(resp.value(QStringLiteral("anchor_injected")).toBool())
        << "annotate must not inject an anchor";
    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    EXPECT_TRUE(contains(md, "Progress note on a GFM bullet."));
    // Checkbox unchanged.
    EXPECT_TRUE(contains(md, "- [ ] Some GFM headline."));
}

// INV-1 — shared helper anchor + INV-8 fenced refusal + INV-9
// descriptor/schema surface (source-grep).
TEST(roadmap_log_annotate, Inv1Inv8Inv9SourceSurface) {
    expect_reset();
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string ci = ants_test::slurpClaudeIntegration();

    expect(contains(rc, "int appendBodyNote("),
           "INV-1: shared appendBodyNote helper present");
    expect(contains(rc, "rcScrubLeakedToolXml(note"),
           "INV-8: note routed through the shared leaked-XML scrub");
    expect(contains(rc, "cannot edit it safely"),
           "INV-8: fenced refusal message generalised for note edits");
    expect(contains(rc, "annotateMode"),
           "INV-2: flip handler parameterised for annotate mode");

    expect(contains(ci, "\"annotate\""),
           "INV-9: schema op enum advertises annotate");
    expect(contains(ci, "props[\"note\"]"),
           "INV-9: schema registers the note property");
    expect(contains(ci, "op:\\\"annotate\\\" (ANTS-1717)"),
           "INV-9: descriptor documents op:annotate");
    EXPECT_EQ(0, expect_failures());
}

// INV-7 over a MULTI-PARAGRAPH body (ANTS-3696). The contract already said
// "after the last body line"; the fixture that verified it had a body with no
// blank lines in it, so a walk that terminated at the first blank line
// satisfied the test and violated the invariant. On a real, well-documented
// bullet the note landed after paragraph ONE.
TEST(roadmap_log_annotate, Inv7NoteLandsAfterMultiParagraphBody) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1MultiPara()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0043");
    r[QStringLiteral("note")] =
        QStringLiteral("Resolved 2026-07-28: landed at the end.");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << "annotate on the multi-paragraph bullet should succeed";

    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    const auto note   = md.find("Resolved 2026-07-28: landed at the end.");
    const auto second = md.find("Second paragraph of the body.");
    const auto source = md.find("Source: multi.");
    ASSERT_NE(note, std::string::npos)   << "note missing from the file";
    ASSERT_NE(second, std::string::npos) << "body paragraph 2 was destroyed";
    ASSERT_NE(source, std::string::npos) << "Source: trailer was destroyed";
    EXPECT_GT(note, second)
        << "INV-7: the note must follow paragraph 2, not split the body";
    EXPECT_GT(note, source)
        << "INV-7: the note must follow the Source: trailer";
}

// INV-8 — a bare closing tag at the END of the note never reaches the file
// (ANTS-3703). The malformed call is the caller's fault; the artefact is a
// permanent line in an append-only file, so the scrub is what has to hold.
TEST(roadmap_log_annotate, Inv8EdgeTagStrippedFromNote) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
    r[QStringLiteral("note")] =
        QStringLiteral("Resolved 2026-07-28: shipped it.</note>");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());

    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    EXPECT_TRUE(contains(md, "Resolved 2026-07-28: shipped it."))
        << "the prose itself must survive the scrub";
    EXPECT_FALSE(contains(md, "</note>"))
        << "INV-8: a stray closing tag must not reach ROADMAP.md";
}

// INV-8 — markup in the MIDDLE of a note is prose and is left alone. The
// edge-only rule is what keeps the ANTS-3703 strip from eating real text.
TEST(roadmap_log_annotate, Inv8MidSentenceMarkupSurvives) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
    r[QStringLiteral("note")] =
        QStringLiteral("Progress: the <div> wrapper is the culprit here.");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());

    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    EXPECT_TRUE(contains(md, "the <div> wrapper is the culprit"))
        << "INV-8: mid-sentence markup must survive the edge strip";
}

// INV-8 — peeling a CLOSING tag off the edge can expose the OPENING half of
// the same leaked pair, sitting on its own line with its scalar value
// (ANTS-4609). ANTS-3703's loop stops there, because the trailing token is
// then `true` and not a tag, so `<compact>true` reached ROADMAP.md while the
// envelope still said ok:true. A half-scrub is worse than none: a caller who
// reads ok:true on a verb documented to scrub has no reason to re-read the
// file. The note path shares rcScrubLeakedToolXml with op:"append"'s body,
// which is where this was measured.
TEST(roadmap_log_annotate, Inv8OpeningTagWithScalarStripped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
    r[QStringLiteral("note")] = QStringLiteral(
        "Resolved 2026-08-21: shipped it.\n<compact>true\n</compact>\n</invoke>");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());

    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    EXPECT_TRUE(contains(md, "Resolved 2026-08-21: shipped it."))
        << "the prose itself must survive the scrub";
    EXPECT_FALSE(contains(md, "<compact>"))
        << "INV-8: the exposed OPENING tag must not reach ROADMAP.md";
    EXPECT_FALSE(contains(md, "compact>true"))
        << "INV-8: the leaked scalar must go with its tag, not be orphaned";
}

// INV-8 — the over-reach guard. A line that opens with a tag and continues in
// PROSE is prose: only a lone scalar after the tag marks a leaked parameter.
// Without this, widening the strip to whole lines would eat real text at the
// one place ANTS-3703 was careful not to.
TEST(roadmap_log_annotate, Inv8OpeningTagFollowedByProseSurvives) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
    r[QStringLiteral("note")] = QStringLiteral(
        "Progress 2026-08-21: still open.\n<div> wrapper is the culprit here");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());

    const std::string md = readFile(roadmapPath(tmp.path())).toStdString();
    EXPECT_TRUE(contains(md, "wrapper is the culprit here"))
        << "INV-8: a tag followed by prose is prose and must survive";
}

// INV-11 — `bytes_written` is the DELTA; `file_bytes` carries the whole file
// (ANTS-3702). Before this, a one-line note against a 452 KB ROADMAP.md
// reported ~459592 bytes written, which reads as a duplicated file.
TEST(roadmap_log_annotate, Inv11BytesWrittenIsDeltaNotFileSize) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QByteArray seed = seedV1();
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seed));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
    r[QStringLiteral("note")] = QStringLiteral("Progress: one short line.");
    const QJsonObject resp = rc.cmdRoadmapLogFlipForTest(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());

    const qint64 written = resp.value(QStringLiteral("bytes_written")).toInteger();
    const qint64 fileBytes = resp.value(QStringLiteral("file_bytes")).toInteger();
    const qint64 onDisk = readFile(roadmapPath(tmp.path())).size();

    EXPECT_GT(written, 0) << "a note append adds bytes";
    EXPECT_LT(written, 200)
        << "INV-11: one note line must not report the whole file as written";
    EXPECT_EQ(fileBytes, onDisk)
        << "INV-11: file_bytes must be the post-write file size";
    EXPECT_EQ(written, onDisk - seed.size())
        << "INV-11: bytes_written must equal the size delta";
}

// ANTS-5359 — a literal backslash-n in a scalar text field is stored as two
// characters, while the same spelling inside a JSON array reaches the verb as
// a line break. The write still succeeds; a warning now says so. Advisory
// only, since a regex quoted in a body legitimately carries one.
TEST(roadmap_log_annotate, Ants5359LiteralEscapeFieldsNamed) {
    using RoadmapParse::literalEscapeFields;
    const QString lit = QStringLiteral("line one\\nline two");
    QJsonObject r;
    r[QStringLiteral("note")]     = lit;
    r[QStringLiteral("body")]     = QStringLiteral("real\nbreak \\n too");
    r[QStringLiteral("new_text")] = lit;
    r[QStringLiteral("headline")] = lit;   // not a text-body field
    QJsonArray bullets;
    bullets.append(QJsonObject{{QStringLiteral("body"), QStringLiteral("clean")}});
    bullets.append(QJsonObject{{QStringLiteral("body"), lit}});
    r[QStringLiteral("bullets")] = bullets;
    QJsonArray locs;
    locs.append(QJsonObject{{QStringLiteral("note"), lit}});
    r[QStringLiteral("locators")] = locs;
    EXPECT_EQ(literalEscapeFields(r),
              (QStringList{QStringLiteral("note"), QStringLiteral("new_text"),
                           QStringLiteral("bullets[1].body"),
                           QStringLiteral("locators[0].note")}))
        << "a field that already holds a real newline was written on purpose";
    EXPECT_TRUE(literalEscapeFields(QJsonObject{
        {QStringLiteral("note"), QStringLiteral("regex \\d+ only")}}).isEmpty());
}

TEST(roadmap_log_annotate, Ants5359AnnotateWarnsOnLiteralEscape) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
    r[QStringLiteral("note")] = QStringLiteral("now\\nchecks");
    QJsonObject resp = rc.cmdRoadmapLog(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const QJsonArray warns = resp.value(QStringLiteral("warnings")).toArray();
    bool found = false;
    for (const auto &w : warns) {
        const QJsonObject o = w.toObject();
        if (o.value(QStringLiteral("code")).toString() ==
            QStringLiteral("literal_escape_sequences")) {
            found = true;
            EXPECT_EQ(o.value(QStringLiteral("fields")).toArray(),
                      QJsonArray{QStringLiteral("note")});
        }
    }
    EXPECT_TRUE(found) << QJsonDocument(resp).toJson().toStdString();

    r[QStringLiteral("note")] = QStringLiteral("now\nchecks");
    resp = rc.cmdRoadmapLog(r).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(resp.contains(QStringLiteral("warnings")))
        << "a real newline is what the caller meant";
}

// ANTS-5393 — a harness once folded the next argument into `layman`, and the
// item stored `...path.</layman> First-run ...` as one field. The scrub strips
// only parameter wrappers, so a closing tag named after a roadmap_log argument
// reached the store with no warning. It is a boundary leak, and the write is
// refused before anything changes.
TEST(roadmap_log_annotate, Ants5393AnnotateRefusesArgumentClosingTag) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(roadmapPath(tmp.path()), seedV1()));
    const QByteArray before = readFile(roadmapPath(tmp.path()));

    RemoteControl rc(nullptr);
    QJsonObject r = req(tmp.path(), QStringLiteral("annotate"));
    r[QStringLiteral("id")]   = QStringLiteral("ANTS-0042");
    r[QStringLiteral("note")] = QStringLiteral("checks the path.</layman> First-run");
    const QJsonObject resp = rc.cmdRoadmapLog(r).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    EXPECT_TRUE(resp.value(QStringLiteral("error")).toString().contains(
        QStringLiteral("</layman>")))
        << "the refusal names the tag it found";
    EXPECT_EQ(readFile(roadmapPath(tmp.path())), before)
        << "a refused write leaves the roadmap unchanged";

    // Quoted as code, the same tag is prose about the tag.
    r[QStringLiteral("note")] = QStringLiteral("quotes `</layman>` as code");
    EXPECT_TRUE(rc.cmdRoadmapLog(r).object().value(QStringLiteral("ok")).toBool());
}

TEST(roadmap_log_annotate, Ants5393ArgumentClosingTagFieldsNamed) {
    using RoadmapParse::argumentClosingTagFields;
    QJsonObject r;
    r[QStringLiteral("layman")]   = QStringLiteral("path.</layman> First-run");
    r[QStringLiteral("body")]     = QStringLiteral("ends with a leak</body>");
    r[QStringLiteral("note")]     = QStringLiteral("quotes `</note>` here");
    r[QStringLiteral("headline")] = QStringLiteral("a <div></div> stays");
    QJsonArray bullets;
    bullets.append(QJsonObject{{QStringLiteral("body"), QStringLiteral("clean")}});
    bullets.append(QJsonObject{{QStringLiteral("source"),
                                QStringLiteral("x</source>\n<parameter name=\"kind\">")}});
    r[QStringLiteral("bullets")] = bullets;
    QJsonArray locs;
    locs.append(QJsonObject{{QStringLiteral("new_text"), QStringLiteral("a</note> b")}});
    r[QStringLiteral("locators")] = locs;
    EXPECT_EQ(argumentClosingTagFields(r),
              (QStringList{QStringLiteral("layman (</layman>)"),
                           QStringLiteral("bullets[1].source (</source>)"),
                           QStringLiteral("locators[0].new_text (</note>)")}))
        << "a tag ending the field is the scrub's; a code span or a non-argument "
           "tag is prose";
}

// Declared here, not included: remotecontrol_internal.h stays inside the
// remotecontrol sources (RcTuSplit INV-5).
namespace rcdetail {
void rcScrubLeakedToolXml(QString &text, QStringList &scrubbedNames,
                          int *unnamedRemovals, QStringList *removedFragments);
}

// ANTS-6643 — a text full of unclosed `<parameter name=…>` openers scrubs in
// linear time. Each opener used to scan to the end of the text for a closer
// that was not there, twice, so the cost grew with the square of the size.
TEST(roadmap_log_annotate, Ants6643UnclosedOpenersScrubInLinearTime) {
    QString text;
    while (text.size() < 512 * 1024)
        text += QStringLiteral("<parameter name=\"a\">x ");
    QStringList names;
    QElapsedTimer clock;
    clock.start();
    rcdetail::rcScrubLeakedToolXml(text, names, nullptr, nullptr);
    EXPECT_LT(clock.elapsed(), 2000) << "the scrub took " << clock.elapsed() << " ms";
    EXPECT_TRUE(names.isEmpty()) << "no opener has a closer, so no pair was lost";
    EXPECT_FALSE(text.contains(QStringLiteral("<parameter")))
        << "the orphan openers must still be stripped";

    // A closed pair is still removed and named, with an unclosed opener after it.
    QString mixed = QStringLiteral("keep <parameter name=\"items\">[1]</parameter> "
                                   "and <parameter name=\"b\">tail");
    QStringList mixedNames;
    rcdetail::rcScrubLeakedToolXml(mixed, mixedNames, nullptr, nullptr);
    EXPECT_EQ(mixedNames, QStringList{QStringLiteral("items")});
    EXPECT_EQ(mixed, QStringLiteral("keep  and tail"));
}

// ANTS-7004 — the attribute runs in the scrub's opener patterns are capped.
// Unbounded, an opener with a long unquoted name backtracked through every
// split of it, so four 6000-character openers before a closer took about
// half a second.
TEST(roadmap_log_annotate, Ants7004AttributeRunsAreBounded) {
    QString text;
    for (int i = 0; i < 4; ++i)
        text += QStringLiteral("<parameter name=") + QString(6000, QLatin1Char('a'))
              + QLatin1Char(' ');
    text += QStringLiteral("</parameter>");
    QStringList names;
    rcdetail::rcScrubLeakedToolXml(text, names, nullptr, nullptr);
    EXPECT_TRUE(names.isEmpty()) << "no opener has a `>` within the cap";

    // A long name is capped too: past the name's cap plus the attributes', it
    // is not read as a tag.
    // Asserted on the result, not on a clock.
    QString longName = QStringLiteral("<parameter name=")
                     + QString(600, QLatin1Char('a'))
                     + QStringLiteral(">v</parameter>");
    QStringList longNames;
    rcdetail::rcScrubLeakedToolXml(longName, longNames, nullptr, nullptr);
    EXPECT_TRUE(longNames.isEmpty()) << longNames.join(QLatin1Char(',')).toStdString();

    // The cap is what decides: attributes past it are not a tag, so the pair
    // is not read as one and the opener stays.
    QString overCap = QStringLiteral("<parameter name=\"x\"") + QString(300, QLatin1Char(' '))
                    + QStringLiteral(">v</parameter>");
    QStringList overNames;
    rcdetail::rcScrubLeakedToolXml(overCap, overNames, nullptr, nullptr);
    EXPECT_TRUE(overNames.isEmpty());
    EXPECT_TRUE(overCap.startsWith(QStringLiteral("<parameter name=\"x\"")));

    // A short opener with a second attribute is still a pair, removed and named.
    QString inCap = QStringLiteral("keep <parameter name=\"items\" type=\"array\">[1]"
                                   "</parameter> and <parameter name=b>z</parameter>");
    QStringList inNames;
    rcdetail::rcScrubLeakedToolXml(inCap, inNames, nullptr, nullptr);
    EXPECT_EQ(inNames, (QStringList{QStringLiteral("items"), QStringLiteral("b")}));
    EXPECT_EQ(inCap, QStringLiteral("keep  and"));
}

// ANTS-7271 — an echoed fragment longer than the cap is cut on a character
// boundary, never between the two halves of an emoji.
TEST(roadmap_log_annotate, Ants7271FragmentCutKeepsWholeCharacters) {
    // "<parameter name=\"" is 17 units, so the emoji starts at unit 119.
    QString text = QStringLiteral("keep <parameter name=\"") + QString(102, QLatin1Char('a'))
        + QString::fromUtf8("\xF0\x9F\x98\x80") + QString(10, QLatin1Char('b'))
        + QStringLiteral("\"> end");
    QStringList names;
    QStringList fragments;
    int unnamed = 0;
    rcdetail::rcScrubLeakedToolXml(text, names, &unnamed, &fragments);
    ASSERT_EQ(fragments.size(), 1);
    const QString frag = fragments.first();
    ASSERT_TRUE(frag.endsWith(QStringLiteral("…"))) << "the fragment is cut";
    EXPECT_FALSE(frag.chopped(1).back().isHighSurrogate())
        << "the cut left half of an emoji";
}

namespace rcdetail {
QString findRoadmapUnder(const QString &canonicalRoot, QString *ownerDir);
}

// ANTS-7271 — the roadmap verbs find a roadmap in every folder project_layout
// probes, including docs/fork/, and still find a lowercase name under the
// hidden .github/ folder.
TEST(roadmap_log_annotate, Ants7271RoadmapVerbsProbeTheLayoutFolders) {
    for (const QString &rel : {QStringLiteral("docs/fork/ROADMAP.md"),
                               QStringLiteral(".github/roadmap.md")}) {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString root = QDir(tmp.path()).canonicalPath();
        ASSERT_TRUE(QDir(root).mkpath(QFileInfo(rel).path()));
        QFile f(root + QLatin1Char('/') + rel);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Roadmap\n");
        f.close();
        EXPECT_EQ(rcdetail::findRoadmapUnder(root, nullptr),
                  root + QLatin1Char('/') + rel);
    }
}
