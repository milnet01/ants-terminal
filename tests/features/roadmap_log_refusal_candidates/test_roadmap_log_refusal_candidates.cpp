// Feature-conformance test for ANTS-4556 + ANTS-4574 — roadmap_log refusals
// that name a route forward. Contract:
// tests/features/roadmap_log_refusal_candidates/spec.md
//
// Behavioural, against a real ROADMAP.md in a QTemporaryDir driven through the
// …ForTest seams. The subject is what the refusal ENVELOPE carries, so a grep
// over the message string would assert only that it looks like itself.

#include <gtest/gtest.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <utility>

#include "remotecontrol.h"
#include "../../_support/xdg_guard.h"

#include <QDir>

namespace {

// An ants-v1 roadmap whose sections include a NEAR MISS for "performance":
// the reported case is a caller who half-remembers the title and gets the
// trailing number wrong. `alpha-tooling` is the distractor that must not
// outrank it.
QString roadmapWithSections() {
    return QStringLiteral(
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Test Roadmap\n"
        "\n"
        "## Alpha Tooling\n"
        "\n"
        "- 📋 [ANTS-9001] **A bullet.**\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n"
        "## Performance 2\n"
        "\n"
        "- 📋 [ANTS-9002] **Another bullet.**\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n");
}

// A GFM task-list roadmap with TWO bullets leading on the same bold span, and
// no caret anchor on either — the shape ANTS-4574 measured. Both bullets carry
// the id `Photo mode`, so an id locator is the ambiguous one.
QString roadmapDuplicateBoldId() {
    return QStringLiteral(
        "# Test Roadmap\n"
        "\n"
        "## Work\n"
        "\n"
        "- [ ] **Photo mode** — free-camera capture.\n"
        "- [ ] **Photo mode** — the UI half.\n"
        "- [ ] **Audio pass** — unrelated, so the file is not all one id.\n");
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

QJsonObject appendReq(const QString &dir, const QString &section) {
    QJsonObject r;
    r["caller_cwd"] = dir;
    r["op"]         = QStringLiteral("append");
    r["section"]    = section;
    r["status"]     = QStringLiteral("planned");
    r["headline"]   = QStringLiteral("A newly filed bullet.");
    r["kind"]       = QStringLiteral("implement");
    r["source"]     = QStringLiteral("test");
    return r;
}

QStringList candidatesOf(const QJsonObject &env) {
    QStringList out;
    for (const auto v : env.value(QStringLiteral("candidates")).toArray())
        out << v.toString();
    return out;
}

}  // namespace

// ANTS-4556 — an unknown slug that is a NEAR MISS surfaces the real slug
// first. Word overlap is the primary key, so `performance` must rank
// `performance-2` above the unrelated section.
TEST(RoadmapLogRefusalCandidates, BadSectionCarriesRankedCandidates) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeRoadmap(dir.path(), roadmapWithSections());
    RemoteControl rc(nullptr);

    const auto env =
        rc.cmdRoadmapLogAppendForTest(appendReq(dir.path(), QStringLiteral("performance")))
            .object();
    ASSERT_EQ(env["code"].toString(), QStringLiteral("bad_section"));
    const QStringList cand = candidatesOf(env);
    ASSERT_FALSE(cand.isEmpty()) << "bad_section refused with no route forward";
    EXPECT_EQ(cand.first(), QStringLiteral("performance-2"))
        << "the near miss did not rank first: " << cand.join(QStringLiteral(", ")).toStdString();
}

// ANTS-4556 — the cap. A refusal body that dumps every slug costs more than
// the section_index call it is meant to save.
TEST(RoadmapLogRefusalCandidates, BadSectionCandidatesAreCapped) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QString md = QStringLiteral("<!-- ants-roadmap-format: 1 -->\n\n# Test Roadmap\n\n");
    for (int i = 0; i < 40; ++i) {
        md += QStringLiteral("## Section %1\n\n"
                             "- 📋 [ANTS-90%2] **A bullet.**\n"
                             "  Kind: implement.\n"
                             "  Source: test.\n\n")
                  .arg(i).arg(i, 2, 10, QLatin1Char('0'));
    }
    writeRoadmap(dir.path(), md);
    RemoteControl rc(nullptr);

    const auto env =
        rc.cmdRoadmapLogAppendForTest(appendReq(dir.path(), QStringLiteral("nowhere-at-all")))
            .object();
    ASSERT_EQ(env["code"].toString(), QStringLiteral("bad_section"));
    EXPECT_LE(candidatesOf(env).size(), 10)
        << "the candidate list is uncapped, so a typo pays a full slug dump";
}

// ANTS-4556 — candidates are a HINT, never a resolution. Guessing which
// section the caller meant is how a 2.4 KB body lands in the wrong place.
TEST(RoadmapLogRefusalCandidates, BadSectionStillRefuses) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeRoadmap(dir.path(), roadmapWithSections());
    const QString before = readRoadmap(dir.path());
    RemoteControl rc(nullptr);

    const auto env =
        rc.cmdRoadmapLogAppendForTest(appendReq(dir.path(), QStringLiteral("performance")))
            .object();
    EXPECT_FALSE(env["ok"].toBool());
    EXPECT_EQ(readRoadmap(dir.path()), before)
        << "a near miss was resolved and written instead of refused";
}

// ANTS-4556 — a pure case mismatch has an EXACT answer (ANTS-1524), so it must
// keep returning bad_case + canonical_slug rather than being downgraded to a
// ranked guess by the new path.
TEST(RoadmapLogRefusalCandidates, BadCaseStillWinsOverCandidates) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeRoadmap(dir.path(), roadmapWithSections());
    RemoteControl rc(nullptr);

    const auto env =
        rc.cmdRoadmapLogAppendForTest(appendReq(dir.path(), QStringLiteral("Performance-2")))
            .object();
    EXPECT_EQ(env["code"].toString(), QStringLiteral("bad_case"));
    EXPECT_EQ(env["canonical_slug"].toString(), QStringLiteral("performance-2"));
}

// ANTS-4574 — when the AMBIGUOUS locator was the id, the advice must not be
// "narrow with anchor or id": the id is what failed, and these bullets carry
// no anchor, so both routes it names are closed.
TEST(RoadmapLogRefusalCandidates, AmbiguousIdNamesTheHeadlineRoute) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeRoadmap(dir.path(), roadmapDuplicateBoldId());
    RemoteControl rc(nullptr);

    QJsonObject req;
    req["caller_cwd"] = dir.path();
    req["op"]         = QStringLiteral("flip");
    req["id"]         = QStringLiteral("Photo mode");
    req["to_status"]  = QStringLiteral("shipped");

    const auto env = rc.cmdRoadmapLogFlipForTest(req).object();
    ASSERT_EQ(env["code"].toString(), QStringLiteral("bullet_ambiguous"));
    const QString err = env["error"].toString();
    EXPECT_FALSE(err.contains(QStringLiteral("narrow with anchor or id")))
        << "the refusal still names the locator that failed: " << err.toStdString();
    EXPECT_FALSE(err.contains(QStringLiteral("anchor")))
        << "no matched bullet carries an anchor: " << err.toStdString();
    EXPECT_TRUE(err.contains(QStringLiteral("headline")))
        << "no open route named: " << err.toStdString();
    // The route it names has to be usable, so the headlines must be in hand.
    EXPECT_FALSE(env["suggestions"].toArray().isEmpty())
        << "headline route named with no headlines supplied";
}

// ANTS-6211 — the start of a slug ranks its section first. Every section here
// shares the leading number, so without the prefix rule document order puts
// the older release first and a reader takes the wrong slug.
TEST(RoadmapLogRefusalCandidates, SlugPrefixRanksFirstAndStillRefuses) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeRoadmap(dir.path(), QStringLiteral(
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Test Roadmap\n"
        "\n"
        "## 0.0.9 Polish\n"
        "\n"
        "- 📋 [ANTS-9001] **A bullet.**\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n"
        "## 0.1.0 Bake and render\n"
        "\n"
        "- 📋 [ANTS-9002] **Another bullet.**\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n"));
    const QString before = readRoadmap(dir.path());
    RemoteControl rc(nullptr);

    const auto env =
        rc.cmdRoadmapLogAppendForTest(appendReq(dir.path(), QStringLiteral("0-1-0")))
            .object();
    ASSERT_EQ(env["code"].toString(), QStringLiteral("bad_section"));
    const QStringList cand = candidatesOf(env);
    ASSERT_FALSE(cand.isEmpty());
    EXPECT_EQ(cand.first(), QStringLiteral("0-1-0-bake-and-render"))
        << cand.join(QStringLiteral(", ")).toStdString();
    EXPECT_EQ(readRoadmap(dir.path()), before)
        << "a prefix was resolved and written instead of refused";
}

// ANTS-6206 — `ids` on a single-item op names the batch op that takes several,
// whatever else the call lacks; a singular locator beside it still wins.
TEST(RoadmapLogRefusalCandidates, IdsOnSingleOpNamesTheBatchOp) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeRoadmap(dir.path(), roadmapWithSections());
    RemoteControl rc(nullptr);

    QJsonObject req;
    req["caller_cwd"] = dir.path();
    req["op"]         = QStringLiteral("flip");
    req["ids"]        = QJsonArray{QStringLiteral("ANTS-9001"), QStringLiteral("ANTS-9002")};

    auto env = rc.cmdRoadmapLogFlipForTest(req).object();
    EXPECT_EQ(env["code"].toString(), QStringLiteral("missing_field"));
    EXPECT_TRUE(env["error"].toString().contains(QStringLiteral("op:\"flip_batch\"")))
        << env["error"].toString().toStdString();
    EXPECT_TRUE(env["error"].toString().contains(QStringLiteral("locators")))
        << env["error"].toString().toStdString();

    req["op"] = QStringLiteral("annotate");
    env = rc.cmdRoadmapLogFlipForTest(req).object();
    EXPECT_TRUE(env["error"].toString().contains(QStringLiteral("op:\"annotate_batch\"")))
        << env["error"].toString().toStdString();

    req["op"]        = QStringLiteral("flip");
    req["id"]        = QStringLiteral("ANTS-9001");
    req["to_status"] = QStringLiteral("shipped");
    req["dry_run"]   = true;
    env = rc.cmdRoadmapLogFlipForTest(req).object();
    EXPECT_TRUE(env["ok"].toBool()) << env["error"].toString().toStdString();
}

// ANTS-6954 — the batch ops refuse an unknown slug as op:append does: the
// echo is cleaned of control characters and the near miss ranks first.
// The slug carries a control character and the word "performance".
TEST(RoadmapLogRefusalCandidates, BatchOpsRefuseUnknownSectionAsAppendDoes) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    writeRoadmap(dir.path(), roadmapWithSections());
    {
        QFile f(dir.path() + QStringLiteral("/.roadmap-counter"));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("9100\n");
    }
    const QString before = readRoadmap(dir.path());
    const QString slug = QStringLiteral("performance-") + QChar(0x01);
    RemoteControl rc(nullptr);

    QJsonObject b;
    b["headline"] = QStringLiteral("A newly filed bullet.");
    b["status"]   = QStringLiteral("planned");
    b["kind"]     = QStringLiteral("implement");
    b["source"]   = QStringLiteral("test");
    QJsonObject batch;
    batch["caller_cwd"] = dir.path();
    batch["op"]         = QStringLiteral("append_batch");
    batch["section"]    = slug;
    batch["bullets"]    = QJsonArray{b};

    QJsonObject row;
    row["caller_cwd"] = dir.path();
    row["op"]         = QStringLiteral("bundle_row");
    row["section"]    = slug;
    row["cells"]      = QJsonArray{QStringLiteral("1"), QStringLiteral("a")};

    QJsonObject create;
    create["caller_cwd"]    = dir.path();
    create["op"]            = QStringLiteral("create_section");
    create["after_section"] = slug;
    create["level"]         = 2;
    create["title"]         = QStringLiteral("A New Section");

    const std::pair<const char *, QJsonObject> cases[] = {
        {"append_batch",   rc.cmdRoadmapLogAppendBatchForTest(batch).object()},
        {"bundle_row",     rc.cmdRoadmapLogBundleRowForTest(row).object()},
        {"create_section", rc.cmdRoadmapLogCreateSectionForTest(create).object()},
    };
    for (const auto &[op, env] : cases) {
        SCOPED_TRACE(op);
        ASSERT_EQ(env["code"].toString(), QStringLiteral("bad_section"))
            << QJsonDocument(env).toJson().toStdString();
        const QString err = env["error"].toString();
        EXPECT_FALSE(err.contains(QChar(0x01)))
            << "the slug was echoed raw: " << err.toStdString();
        EXPECT_TRUE(err.contains(QStringLiteral("performance-?"))) << err.toStdString();
        const QStringList cand = candidatesOf(env);
        ASSERT_FALSE(cand.isEmpty()) << "bad_section refused with no route forward";
        EXPECT_EQ(cand.first(), QStringLiteral("performance-2"))
            << cand.join(QStringLiteral(", ")).toStdString();
        EXPECT_TRUE(env.contains(QStringLiteral("sections_total")));
    }
    EXPECT_EQ(readRoadmap(dir.path()), before)
        << "a near miss was resolved and written instead of refused";
}

// ANTS-7928 — a section given as its heading text resolves to that heading's
// slug, on the call and per bullet. An exact answer, unlike a near miss, which
// still refuses. Driven through cmdRoadmapLog, where the mapping lives.
TEST(RoadmapLogRefusalCandidates, HeadingTextNamesItsSection) {
    ants_test::XdgGuard guard;
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    guard.setEnv("XDG_DATA_HOME", QDir(dir.path()).filePath(QStringLiteral("xdg")).toUtf8());
    writeRoadmap(dir.path(), roadmapWithSections());
    RemoteControl rc(nullptr);

    auto bullet = [](const QString &headline) {
        QJsonObject b;
        b["status"]   = QStringLiteral("planned");
        b["headline"] = headline;
        b["kind"]     = QStringLiteral("implement");
        b["source"]   = QStringLiteral("test");
        return b;
    };
    QJsonObject req;
    req["caller_cwd"] = dir.path();
    req["op"]         = QStringLiteral("append_batch");
    req["section"]    = QStringLiteral("Performance 2");
    req["bullets"]    = QJsonArray{bullet(QStringLiteral("Filed by heading text."))};
    const auto env = rc.cmdRoadmapLog(req).object();
    ASSERT_TRUE(env["ok"].toBool()) << QJsonDocument(env).toJson().toStdString();
    const QString md = readRoadmap(dir.path());
    EXPECT_GT(md.indexOf(QStringLiteral("Filed by heading text.")),
              md.indexOf(QStringLiteral("## Performance 2")));

    // A per-bullet section is mapped too. This file project refuses per-bullet
    // sections (store only), and the refusal echoes the section it received.
    QJsonObject perBullet = bullet(QStringLiteral("Filed per bullet."));
    perBullet["section"] = QStringLiteral("Alpha Tooling");
    req["bullets"] = QJsonArray{perBullet};
    const auto pb = rc.cmdRoadmapLog(req).object();
    EXPECT_TRUE(pb["error"].toString().contains(QStringLiteral("\"alpha-tooling\"")))
        << QJsonDocument(pb).toJson().toStdString();

    // Heading text naming no section still refuses, with candidates.
    req["section"] = QStringLiteral("Nowhere At All");
    req["bullets"] = QJsonArray{bullet(QStringLiteral("Never filed."))};
    const auto miss = rc.cmdRoadmapLog(req).object();
    EXPECT_FALSE(miss["ok"].toBool());
    EXPECT_EQ(miss["code"].toString(), QStringLiteral("bad_section"));
    EXPECT_EQ(readRoadmap(dir.path()).indexOf(QStringLiteral("Never filed.")), -1);
}
