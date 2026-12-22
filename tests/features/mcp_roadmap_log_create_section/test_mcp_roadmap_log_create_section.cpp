// Feature-conformance test for ANTS-1878 — `roadmap_log op:create_section`.
// See tests/features/mcp_roadmap_log_create_section/spec.md and
// docs/specs/ANTS-1878-roadmap-log-op-create-section.md.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include "remotecontrol.h"
#include <QVector>

#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif

namespace {


// Minimal roadmap: one ## section + a placeholder bullet so the parser
// recognises ants-v1 format and lineEnd is well-defined.
QString minimalRoadmap() {
    return QStringLiteral(
        "# Test Roadmap\n"
        "\n"
        "## Performance\n"
        "\n"
        "- 📋 [ANTS-9001] **Existing bullet.**\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n"
        "## Trailing Section\n"
        "\n"
        "- 📋 [ANTS-9002] **Another bullet.**\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n");
}

void writeRoadmap(const QString &dir, const QString &content) {
    QFile f(dir + QStringLiteral("/ROADMAP.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(content.toUtf8());
    f.close();
}

QString readRoadmap(const QString &dir) {
    QFile f(dir + QStringLiteral("/ROADMAP.md"));
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.readAll());
}

QJsonObject baseReq(const QString &dir) {
    QJsonObject r;
    r["caller_cwd"]    = dir;
    r["op"]            = QStringLiteral("create_section");
    r["after_section"] = QStringLiteral("performance");
    r["level"]         = 2;
    r["title"]         = QStringLiteral("Phase 10.6: Multi-Threading & Concurrency");
    return r;
}

}  // namespace

// INV-1 — dispatch source-grep.
TEST(McpRoadmapLogCreateSection, Inv1DispatchWiredInCmdRoadmapLog) {
    const std::string src = ants_test::slurpRemoteControl();
    EXPECT_NE(src.find("\"create_section\""), std::string::npos)
        << "cmdRoadmapLog must dispatch op:create_section";
    EXPECT_NE(src.find("cmdRoadmapLogCreateSection("), std::string::npos)
        << "the handler must be called from the dispatch ladder";
}

// INV-2 — required fields.
TEST(McpRoadmapLogCreateSection, Inv2MissingFieldsRefuse) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    // Missing caller_cwd
    {
        auto req = baseReq(dir.path());
        req.remove("caller_cwd");
        const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
        EXPECT_FALSE(out["ok"].toBool());
        EXPECT_EQ(out["code"].toString(), QStringLiteral("missing_field"));
    }
    // Missing after_section
    {
        auto req = baseReq(dir.path());
        req.remove("after_section");
        const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
        EXPECT_EQ(out["code"].toString(), QStringLiteral("missing_field"));
    }
    // Missing level
    {
        auto req = baseReq(dir.path());
        req.remove("level");
        const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
        EXPECT_EQ(out["code"].toString(), QStringLiteral("missing_field"));
    }
    // Missing title
    {
        auto req = baseReq(dir.path());
        req.remove("title");
        const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
        EXPECT_EQ(out["code"].toString(), QStringLiteral("missing_field"));
    }
}

// INV-2 (ANTS-7858) — one refusal names every missing field.
TEST(McpRoadmapLogCreateSection, Ants7858EveryMissingFieldNamedAtOnce) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = dir.path();
    req["op"]         = QStringLiteral("create_section");
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
    EXPECT_EQ(out["code"].toString(), QStringLiteral("missing_field"));
    EXPECT_EQ(out["missing"].toArray(),
              (QJsonArray{QStringLiteral("level"), QStringLiteral("title"),
                          QStringLiteral("after_section or before_section")}))
        << QJsonDocument(out).toJson().toStdString();

    // A lone missing anchor still reaches the § 2.3a check, which names it.
    auto onlyAnchor = baseReq(dir.path());
    onlyAnchor.remove("after_section");
    const QJsonObject out2 =
        rc.cmdRoadmapLogCreateSectionForTest(onlyAnchor).object();
    EXPECT_EQ(out2["code"].toString(), QStringLiteral("missing_field"));
    EXPECT_FALSE(out2.contains("missing"));
}

// INV-2 (ANTS-7851) — `headline` stands in for `title`.
TEST(McpRoadmapLogCreateSection, Ants7851HeadlineIsTitle) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    auto req = baseReq(dir.path());
    req.remove("title");
    req["headline"] = QStringLiteral("Phase 10.6: Multi-Threading & Concurrency");
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
    ASSERT_TRUE(out["ok"].toBool()) << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out["slug"].toString(),
              QStringLiteral("phase-10-6-multi-threading-concurrency"));
}

// INV-3 — bad_level.
TEST(McpRoadmapLogCreateSection, Inv3BadLevel) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    for (int badLevel : {1, 4, 5, 0, -1}) {
        auto req = baseReq(dir.path());
        req["level"] = badLevel;
        const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
        EXPECT_FALSE(out["ok"].toBool()) << "level=" << badLevel;
        EXPECT_EQ(out["code"].toString(), QStringLiteral("bad_level"))
            << "level=" << badLevel;
    }
}

// INV-4 — bad_section + bad_case.
TEST(McpRoadmapLogCreateSection, Inv4BadSectionAndBadCase) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    // Totally unknown.
    {
        auto req = baseReq(dir.path());
        req["after_section"] = QStringLiteral("does-not-exist");
        const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
        EXPECT_EQ(out["code"].toString(), QStringLiteral("bad_section"));
    }
    // Case-only mismatch.
    {
        auto req = baseReq(dir.path());
        req["after_section"] = QStringLiteral("Performance");  // capital P
        const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
        EXPECT_EQ(out["code"].toString(), QStringLiteral("bad_case"));
        EXPECT_EQ(out["canonical_slug"].toString(),
                  QStringLiteral("performance"));
    }
}

// INV-5 — slug computed via slugifyHeading. Behavioural assertion.
TEST(McpRoadmapLogCreateSection, Inv5SlugComputation) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(baseReq(dir.path())).object();
    ASSERT_TRUE(out["ok"].toBool()) << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out["slug"].toString(),
              QStringLiteral("phase-10-6-multi-threading-concurrency"));
}

// INV-5 — the handler derives the slug through the shared slugifier.
TEST(McpRoadmapLogCreateSection, Inv5HandlerUsesSharedSlugifier) {
    const std::string body = ants_test::stripComments(ants_test::slurpFunctionBody(
        ants_test::slurpRemoteControl(),
        "QJsonDocument RemoteControl::cmdRoadmapLogCreateSection("));
    EXPECT_NE(body.find("RoadmapIndex::slugifyHeading(title)"), std::string::npos);
}

// INV-9 — a large file with no parseable bullets is refused.
TEST(McpRoadmapLogCreateSection, Inv9UnrecognisedFormat) {
    QTemporaryDir dir;
    QString garbage = QStringLiteral("# Roadmap\n\n## Performance\n\n");
    while (garbage.size() < 2000) garbage += QStringLiteral("filler line\n");
    writeRoadmap(dir.path(), garbage);
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(baseReq(dir.path())).object();
    EXPECT_EQ(out["code"].toString(), QStringLiteral("unrecognised_format"))
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(readRoadmap(dir.path()), garbage) << "a refused create wrote";
}

// INV-6 — slug_collision.
TEST(McpRoadmapLogCreateSection, Inv6SlugCollision) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    auto req = baseReq(dir.path());
    req["title"] = QStringLiteral("Performance");  // would compute "performance"
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
    EXPECT_FALSE(out["ok"].toBool());
    EXPECT_EQ(out["code"].toString(), QStringLiteral("slug_collision"));
    EXPECT_EQ(out["computed_slug"].toString(), QStringLiteral("performance"));
}

// INV-7 — line is 1-based heading line; heading appears verbatim at
// that line in the on-disk file.
TEST(McpRoadmapLogCreateSection, Inv7LineAndHeadingPosition) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(baseReq(dir.path())).object();
    ASSERT_TRUE(out["ok"].toBool());
    const int line = out["line"].toInt();
    ASSERT_GT(line, 0);

    const QString updated = readRoadmap(dir.path());
    const QStringList lines = updated.split('\n');
    ASSERT_GE(lines.size(), line);
    EXPECT_EQ(lines[line - 1],
              QStringLiteral("## Phase 10.6: Multi-Threading & Concurrency"));
}

// INV-7b — heading inserted at lineEnd boundary (immediately before
// the next ## heading).
TEST(McpRoadmapLogCreateSection, Inv7HeadingInsertedAtSectionEnd) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(baseReq(dir.path())).object();
    ASSERT_TRUE(out["ok"].toBool());

    const QString updated = readRoadmap(dir.path());
    // New heading appears BEFORE "## Trailing Section".
    const int newIdx   = updated.indexOf(QStringLiteral("## Phase 10.6"));
    const int trailIdx = updated.indexOf(QStringLiteral("## Trailing Section"));
    ASSERT_NE(newIdx, -1);
    ASSERT_NE(trailIdx, -1);
    EXPECT_LT(newIdx, trailIdx) << "new heading must come before next section";
}

// INV-8 — source-grep: handler uses QSaveFile::commit().
TEST(McpRoadmapLogCreateSection, Inv8AtomicWriteViaQSaveFile) {
    const std::string src = ants_test::slurpRemoteControl();
    // Find the handler block and confirm QSaveFile … commit() pair appears.
    const auto handlerPos = src.find("cmdRoadmapLogCreateSection(");
    ASSERT_NE(handlerPos, std::string::npos);
    // Slice from the definition to the next handler definition (or EOF).
    const auto defPos = src.find(
        "QJsonDocument RemoteControl::cmdRoadmapLogCreateSection(");
    ASSERT_NE(defPos, std::string::npos);
    const auto nextDef = src.find("QJsonDocument RemoteControl::", defPos + 20);
    const std::string body =
        src.substr(defPos, (nextDef == std::string::npos ? src.size() - defPos
                                                          : nextDef - defPos));
    // ANTS-6130 — the handler writes through rlAtomicWrite, which commits a
    // QSaveFile.
    const auto helperPos = src.find("QString rlAtomicWrite(");
    ASSERT_NE(helperPos, std::string::npos);
    const std::string helper =
        src.substr(helperPos, src.find("\n}\n", helperPos) - helperPos);
    EXPECT_NE(body.find("rlAtomicWrite("), std::string::npos)
        << "handler must write through rlAtomicWrite";
    EXPECT_NE(helper.find("QSaveFile"), std::string::npos)
        << "rlAtomicWrite must use QSaveFile for atomic write";
    EXPECT_NE(helper.find(".commit()"), std::string::npos)
        << "rlAtomicWrite must call QSaveFile::commit()";
}

// INV-10 — bad_intro positive case.
TEST(McpRoadmapLogCreateSection, Inv10BadIntroPositive) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    auto req = baseReq(dir.path());
    req["intro_body"] = QStringLiteral("## stray heading inside intro");
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
    EXPECT_FALSE(out["ok"].toBool());
    EXPECT_EQ(out["code"].toString(), QStringLiteral("bad_intro"));
}

// ANTS-7429 — the guard refuses what the next import reads as a section or
// title, the rule set_intro applies: a `####` line is intro text
// (ANTS-5373), and so is a bare '#', which opens no section.
TEST(McpRoadmapLogCreateSection, Ants7429IntroHeadingRuleIsTheImports) {
    for (const QString &intro : {QStringLiteral("#### Phase 1"), QStringLiteral("#")}) {
        QTemporaryDir dir;
        writeRoadmap(dir.path(), minimalRoadmap());
        RemoteControl rc(nullptr);
        auto req = baseReq(dir.path());
        req["intro_body"] = intro;
        const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
        EXPECT_TRUE(out["ok"].toBool())
            << intro.toStdString() << ": " << QJsonDocument(out).toJson().toStdString();
    }
}

// INV-10 — bad_intro negative case (#1234 is NOT a heading).
TEST(McpRoadmapLogCreateSection, Inv10BadIntroNegativeHashref) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    auto req = baseReq(dir.path());
    req["intro_body"] = QStringLiteral("#1234 ticket reference is allowed");
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
    EXPECT_TRUE(out["ok"].toBool())
        << "#1234 must NOT trigger bad_intro: "
        << QJsonDocument(out).toJson().toStdString();
}

// Success envelope shape.
TEST(McpRoadmapLogCreateSection, SuccessEnvelopeShape) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(baseReq(dir.path())).object();
    ASSERT_TRUE(out["ok"].toBool());
    // ANTS-6640 — the real write names its op, as the preview and store reply do.
    EXPECT_EQ(out["op"].toString(), QStringLiteral("create_section"));
    EXPECT_EQ(out["file"].toString(), QStringLiteral("ROADMAP.md"));
    EXPECT_TRUE(out.contains("slug"));
    EXPECT_TRUE(out.contains("line"));
    EXPECT_TRUE(out.contains("bytes_written"));
    EXPECT_GT(out["bytes_written"].toInt(), 0);
}

// ------------------------------------------------------------- ANTS-4848 --
//
// A level-2 section created after a level-3 anchor was spliced in FRONT of the
// anchor's trailing level-3 siblings, silently re-parenting them. Nothing was
// corrupted, but the success envelope was not evidence the section was usable:
// the follow-up append_batch then refused section_has_subsections, correctly,
// and that refusal's own remedies do not apply — a child slug is the wrong
// section, and creating again just makes a second empty one.
//
// The rule is keyed on the NEW section's level, not the anchor's. That is the
// whole fix: asking for a level-2 after a level-3 means a peer of the level-3's
// PARENT, which the anchor's own level cannot express.

TEST(McpRoadmapLogCreateSection, Ants4848SkipCountIsKeyedOnTheNewLevel) {
    // The reported shape: anchor is level 3, three level-3 siblings follow, and
    // the caller wants a level 2. All three must be stepped over.
    EXPECT_EQ(RemoteControl::createSectionSkipCount({3, 3, 3, 2}, 2), 3);

    // The same run, but the caller wants a level 3 — a peer of the siblings, so
    // it belongs immediately after the anchor and nothing is skipped. This is
    // the case that already worked, and it must keep working.
    EXPECT_EQ(RemoteControl::createSectionSkipCount({3, 3, 3, 2}, 3), 0);

    // Nothing deeper follows: a no-op, which is every ordinary call.
    EXPECT_EQ(RemoteControl::createSectionSkipCount({2, 3}, 2), 0);
    EXPECT_EQ(RemoteControl::createSectionSkipCount({}, 2), 0);

    // The run stops at the first same-or-shallower heading; a deeper one after
    // it belongs to that section, not to the anchor.
    EXPECT_EQ(RemoteControl::createSectionSkipCount({3, 2, 3}, 2), 1);
}

TEST(McpRoadmapLogCreateSection, Ants4848Level2AfterLevel3DoesNotAdoptSiblings) {
    // Anchor `sub-a` is level 3 with two level-3 siblings after it, all under
    // one level-2 parent. A new level-2 section must land AFTER the siblings.
    const QString md = QStringLiteral(
        "# Test Roadmap\n"
        "\n"
        "## Parent\n"
        "\n"
        "### Sub A\n"
        "\n"
        "- 📋 [ANTS-9001] **One.**\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n"
        "### Sub B\n"
        "\n"
        "- 📋 [ANTS-9002] **Two.**\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n"
        "### Sub C\n"
        "\n"
        "- 📋 [ANTS-9003] **Three.**\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n");

    QTemporaryDir dir;
    writeRoadmap(dir.path(), md);
    RemoteControl rc(nullptr);
    QJsonObject req = baseReq(dir.path());
    req["after_section"] = QStringLiteral("sub-a");
    req["level"]         = 2;
    req["title"]         = QStringLiteral("New Top Level");

    const QJsonObject out =
        rc.cmdRoadmapLogCreateSectionForTest(req).object();
    ASSERT_TRUE(out["ok"].toBool())
        << out["error"].toString().toStdString();

    const QString updated = readRoadmap(dir.path());
    const int newIdx = updated.indexOf(QStringLiteral("## New Top Level"));
    const int subB   = updated.indexOf(QStringLiteral("### Sub B"));
    const int subC   = updated.indexOf(QStringLiteral("### Sub C"));
    ASSERT_NE(newIdx, -1);
    ASSERT_NE(subB, -1);
    ASSERT_NE(subC, -1);

    EXPECT_GT(newIdx, subB)
        << "a level-2 heading spliced before Sub B adopts it — that is the "
           "silent re-parenting ANTS-4848 reports";
    EXPECT_GT(newIdx, subC)
        << "Sub C too: the whole trailing run belongs to Parent, not to the "
           "new section";
}

// ---------------------------------------------------------------------------
// INV-11 (ANTS-5315) — docs/specs/ANTS-1878-roadmap-log-op-create-section.md § 2.3a. With no after_section,
// a level-2 version title is placed after the greatest lower version.

namespace {

QString versionRoadmap(const QStringList &headings) {
    QString md = QStringLiteral("# Test Roadmap\n\n");
    int n = 9100;
    for (const QString &h : headings) {
        md += QStringLiteral("## ") + h + QStringLiteral("\n\n");
        md += QStringLiteral("- 📋 [ANTS-%1] **Item.**\n  Kind: implement.\n  Source: test.\n\n")
                  .arg(n++);
    }
    return md;
}

QJsonObject versionReq(const QString &dir, const QString &title) {
    QJsonObject r = baseReq(dir);
    r.remove(QStringLiteral("after_section"));
    r["title"] = title;
    return r;
}

// The order the ## headings appear in, as their titles.
QStringList h2Order(const QString &md) {
    QStringList out;
    for (const QString &line : md.split(QLatin1Char('\n')))
        if (line.startsWith(QStringLiteral("## ")))
            out << line.mid(3);
    return out;
}

}  // namespace

TEST(McpRoadmapLogCreateSection, Ants5315PlacedByVersion) {
    struct Case { QStringList before; QStringList after; const char *slug; };
    const Case cases[] = {
        {{"0.9.0 — A"}, {"0.9.0 — A", "0.10.0 — New"}, "0-9-0-a"},
        {{"0.9.0 — A", "0.11.0 — C"}, {"0.9.0 — A", "0.10.0 — New", "0.11.0 — C"}, "0-9-0-a"},
        {{"Unscheduled", "0.11.0 — C"}, {"Unscheduled", "0.10.0 — New", "0.11.0 — C"}, "unscheduled"},
    };
    for (const Case &c : cases) {
        QTemporaryDir dir;
        writeRoadmap(dir.path(), versionRoadmap(c.before));
        RemoteControl rc(nullptr);
        const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(
            versionReq(dir.path(), QStringLiteral("0.10.0 — New"))).object();
        ASSERT_TRUE(out["ok"].toBool()) << out["error"].toString().toStdString();
        EXPECT_EQ(h2Order(readRoadmap(dir.path())), c.after)
            << c.before.join(QStringLiteral(" | ")).toStdString();
        EXPECT_EQ(out["after_section"].toString(), QString::fromUtf8(c.slug));
        EXPECT_TRUE(out["placed_by_version"].toBool());
    }
}

TEST(McpRoadmapLogCreateSection, Ants5315UnplaceableStillNeedsAfterSection) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), versionRoadmap({QStringLiteral("0.9.0 — A")}));
    RemoteControl rc(nullptr);
    EXPECT_EQ(rc.cmdRoadmapLogCreateSectionForTest(
                  versionReq(dir.path(), QStringLiteral("Not a release")))
                  .object()["code"].toString(),
              QStringLiteral("missing_field"));
}

// ANTS-5563 — lower than every release, and the lowest is the first `##`:
// placed before it (this case refused missing_field until then).
TEST(McpRoadmapLogCreateSection, Ants5563LowestGoesBeforeTheFirstRelease) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), versionRoadmap({QStringLiteral("0.11.0 — C"),
                                             QStringLiteral("Unscheduled")}));
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(
        versionReq(dir.path(), QStringLiteral("0.10.0 — New"))).object();
    ASSERT_TRUE(out["ok"].toBool()) << out["error"].toString().toStdString();
    EXPECT_EQ(h2Order(readRoadmap(dir.path())),
              (QStringList{"0.10.0 — New", "0.11.0 — C", "Unscheduled"}));
    EXPECT_EQ(out["before_section"].toString(), QStringLiteral("0-11-0-c"));
    EXPECT_FALSE(out.contains(QStringLiteral("after_section")));
    EXPECT_TRUE(out["placed_by_version"].toBool());
}

TEST(McpRoadmapLogCreateSection, Ants5315VersionTitlesRefused) {
    for (const QString &title : {QStringLiteral("v0.10.0 — X"),
                                 QStringLiteral("0.10.0-rc1 — X"),
                                 QStringLiteral("0.9.0 — Again"),      // ## duplicate
                                 QStringLiteral("0.9.1 — Again")}) {   // ### duplicate
        for (bool supplied : {false, true}) {
            QTemporaryDir dir;
            writeRoadmap(dir.path(),
                         versionRoadmap({QStringLiteral("0.9.0 — A")}) +
                             QStringLiteral("### 0.9.1 — Hotfix\n\n"));
            RemoteControl rc(nullptr);
            QJsonObject req = versionReq(dir.path(), title);
            if (supplied) req["after_section"] = QStringLiteral("0-9-0-a");
            EXPECT_EQ(rc.cmdRoadmapLogCreateSectionForTest(req).object()["code"].toString(),
                      QStringLiteral("bad_title"))
                << title.toStdString() << (supplied ? " (supplied)" : " (derived)");
        }
    }
    // A repeated title is a version repeat first, so bad_title beats slug_collision.
    QTemporaryDir dir;
    writeRoadmap(dir.path(), versionRoadmap({QStringLiteral("0.9.0 — A")}));
    RemoteControl rc(nullptr);
    EXPECT_EQ(rc.cmdRoadmapLogCreateSectionForTest(versionReq(dir.path(), QStringLiteral("0.9.0 — A")))
                  .object()["code"].toString(),
              QStringLiteral("bad_title"));
}

TEST(McpRoadmapLogCreateSection, Ants5315SuppliedAfterSectionAddsNoPlacementKeys) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), versionRoadmap({QStringLiteral("0.9.0 — A"),
                                             QStringLiteral("0.11.0 — C")}));
    RemoteControl rc(nullptr);
    QJsonObject req = versionReq(dir.path(), QStringLiteral("0.10.0 — New"));
    req["after_section"] = QStringLiteral("0-9-0-a");
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
    ASSERT_TRUE(out["ok"].toBool()) << out["error"].toString().toStdString();
    EXPECT_FALSE(out.contains(QStringLiteral("placed_by_version")));
    EXPECT_FALSE(out.contains(QStringLiteral("after_section")));
}

// ANTS-6995 — before_section puts the new heading ahead of a section, so a
// section can go first in one call (LottoTracker, Hearth).
TEST(McpRoadmapLogCreateSection, Ants6995BeforeSectionPlacesAhead) {
    QTemporaryDir dir;
    writeRoadmap(dir.path(), minimalRoadmap());
    RemoteControl rc(nullptr);
    QJsonObject req = baseReq(dir.path());
    req.remove(QStringLiteral("after_section"));
    req["before_section"] = QStringLiteral("performance");
    req["title"] = QStringLiteral("Codebase review");
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
    ASSERT_TRUE(out["ok"].toBool()) << out["error"].toString().toStdString();
    EXPECT_EQ(h2Order(readRoadmap(dir.path())),
              (QStringList{"Codebase review", "Performance", "Trailing Section"}));
}

TEST(McpRoadmapLogCreateSection, Ants6995BeforeSectionRefusals) {
    const auto codeFor = [](const QJsonObject &extra, int level) {
        QTemporaryDir dir;
        writeRoadmap(dir.path(), minimalRoadmap() + QStringLiteral("### Sub Part\n\n"));
        RemoteControl rc(nullptr);
        QJsonObject req = baseReq(dir.path());
        req.remove(QStringLiteral("after_section"));
        req["level"] = level;
        req["title"] = QStringLiteral("New One");
        for (auto it = extra.begin(); it != extra.end(); ++it) req[it.key()] = it.value();
        const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
        return out["ok"].toBool() ? QStringLiteral("ok") : out["code"].toString();
    };
    EXPECT_EQ(codeFor({{"after_section", "performance"}, {"before_section", "performance"}}, 2),
              QStringLiteral("bad_args")) << "both anchors";
    EXPECT_EQ(codeFor({{"before_section", "no-such-section"}}, 2),
              QStringLiteral("bad_section"));
    EXPECT_EQ(codeFor({{"before_section", "sub-part"}}, 2), QStringLiteral("bad_args"))
        << "a ## before a ### would adopt it";
    EXPECT_EQ(codeFor({{"before_section", "sub-part"}}, 3), QStringLiteral("ok"));
}
