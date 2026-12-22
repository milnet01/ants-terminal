// ANTS-4667 — op:"amend_field": write one trailer COLUMN after creation.
// Contract: tests/features/roadmap_log_amend_field/spec.md
//
// Behavioural, through roadmap_log itself. Every case migrates a small
// markdown fixture into a store at RoadmapStore::defaultPath() (redirected
// into the case's sandbox) and re-opens the store to assert what landed.
//
// The fixture carries BOTH shapes deliberately, because the shadowing rule is
// the whole subtlety: DEMO-0007 ends on prose so its declarations stay in the
// stored body (shadowed), while DEMO-0003 ends on a TRAILING run of trailer
// lines, which ANTS-4506 strips out of the body — so its values live only in
// the columns, which is the state amend_field is for.

#include "../../_support/expect.h"
#include "../../_support/xdg_guard.h"

#include "remotecontrol.h"
#include "roadmapmigrate.h"
#include "roadmapmigrateload.h"
#include "roadmapstore.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

#include <memory>
#include <optional>
#include <string>

ANTS_TEST_SCOPE();

namespace {

bool writeFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const bool ok = (f.write(body) == body.size());
    f.close();
    return ok;
}

QByteArray readAll(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QByteArray();
    return f.readAll();
}

bool has(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}

// NEVER default-construct RoadmapStore: defaultPath() resolves the developer's
// REAL machine-global store under XDG_DATA_HOME.
std::unique_ptr<RoadmapStore> openStore(RoadmapStore::Access access) {
    auto store = std::make_unique<RoadmapStore>(
        RoadmapStore::defaultPath(), RoadmapStore::kDefaultHistoryCapBytes, access);
    QString err;
    if (!store->open(&err)) {
        ADD_FAILURE() << "store open: " << err.toStdString();
        return nullptr;
    }
    return store;
}

const char *kPad =
    "Intro paragraph that exists purely to pad this fixture past the 1 KiB\n"
    "minimum-parseable-size gate the roadmap_log write paths enforce before\n"
    "they will trust an ants-v1 walk. Lorem ipsum dolor sit amet, consectetur\n"
    "adipiscing elit, sed do eiusmod tempor incididunt ut labore et dolore\n"
    "magna aliqua. Ut enim ad minim veniam, quis nostrud exercitation ullamco\n"
    "laboris nisi ut aliquip ex ea commodo consequat. Duis aute irure dolor in\n"
    "reprehenderit in voluptate velit esse cillum dolore eu fugiat nulla\n"
    "pariatur. Excepteur sint occaecat cupidatat non proident, sunt in culpa\n"
    "qui officia deserunt mollit anim id est laborum. Sed ut perspiciatis unde\n"
    "omnis iste natus error sit voluptatem accusantium doloremque laudantium,\n"
    "totam rem aperiam, eaque ipsa quae ab illo inventore veritatis et quasi\n"
    "architecto beatae vitae dicta sunt explicabo. Nemo enim ipsam voluptatem\n"
    "quia voluptas sit aspernatur aut odit aut fugit, sed quia consequuntur\n"
    "magni dolores eos qui ratione voluptatem sequi nesciunt neque porro.\n"
    "Quisquam est, qui dolorem ipsum quia dolor sit amet, consectetur, adipisci\n"
    "velit, sed quia non numquam eius modi tempora incidunt ut labore.\n";

QByteArray fixture() {
    QByteArray b =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo \xE2\x80\x94 Roadmap\n"
        "\n";
    b += kPad;
    b += "\n"
        "## Work\n"
        "\n"
        // Ends on PROSE, so the declarations stay in the stored body.
        "- \xF0\x9F\x93\x8B [DEMO-0007] **An open item.**\n"
        "  Layman: A body-declared thing.\n"
        "  Kind: implement.\n"
        "  Source: seed.\n"
        "  Closing prose line.\n"
        "\n"
        // Ends on a TRAILING trailer run, which ANTS-4506 strips from the
        // body — so these values live only in the columns.
        "- \xE2\x9C\x85 [DEMO-0003] **A shipped item.**\n"
        "  Some prose about it.\n"
        "  Layman: A column-only thing.\n"
        "  Kind: fix.\n"
        "  Source: seed.\n"
        "  Lanes: vt, core.\n"
        "\n"
        // ANTS-4948 — a destination for the section-move cases.
        "## Later\n"
        "\n"
        "Nothing is filed here yet.\n"
        "\n";
    return b;
}

QString seedMigrated(ants_test::XdgGuard &guard, const QTemporaryDir &tmp,
                     qint64 *projectId, const QByteArray &body = fixture()) {
    guard.setEnv("XDG_DATA_HOME",
                 QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    if (!writeFile(rawRoot + QStringLiteral("/ROADMAP.md"), body))
        return QString();
    QString root = QFileInfo(rawRoot).canonicalFilePath();

    auto store = openStore(RoadmapStore::Access::Bulk);
    if (!store) return QString();
    QString err;
    const auto disc = RoadmapMigrate::findRoadmaps(root, &err);
    if (!disc) { ADD_FAILURE() << "findRoadmaps: " << err.toStdString(); return QString(); }
    const auto plan =
        RoadmapMigrate::planFrom(*disc, QStringLiteral("Demo"), QStringLiteral("demo"));
    RoadmapMigrateLoad::Options opts;
    opts.changedAt   = QStringLiteral("2026-08-05T10:00:00Z");
    opts.projectRoot = root;
    const auto out = RoadmapMigrateLoad::load(*store, plan, opts);
    if (!out.ok) { ADD_FAILURE() << "migration load: " << out.error.toStdString(); return QString(); }
    *projectId = out.projectId;
    return root;
}

QJsonObject fieldReq(const QString &root, const QString &id,
                     const QString &field, const QJsonValue &value) {
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("amend_field");
    req[QStringLiteral("id")]         = id;
    req[QStringLiteral("field")]      = field;
    req[QStringLiteral("value")]      = value;
    return req;
}

std::optional<RoadmapStore::ItemWrite> itemOf(const QString &id, qint64 projectId) {
    auto store = openStore(RoadmapStore::Access::Interactive);
    if (!store) return std::nullopt;
    QString err;
    const auto pk = store->findItem(projectId, id, &err);
    if (!pk) { ADD_FAILURE() << "findItem: " << err.toStdString(); return std::nullopt; }
    return store->readItem(*pk, &err);
}

QString roadmapPath(const QString &root) {
    return QDir(root).filePath(QStringLiteral("ROADMAP.md"));
}

struct Fx {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    qint64 projectId = 0;
    QString root;
    bool ok(const QByteArray &body = fixture()) {
        if (!tmp.isValid()) return false;
        root = seedMigrated(guard, tmp, &projectId, body);
        return !root.isEmpty();
    }
};

}  // namespace

// ---------------------------------------------------------------- INV-1 -----

TEST(RoadmapLogAmendField, Inv1SetsColumnAndRenders) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"), QStringLiteral("layman"),
                 QStringLiteral("A corrected sentence for the card face."))).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    // No trailing period: the trailer parser strips a value's final full stop,
    // so the COLUMN holds "A column-only thing" though the line said
    // "A column-only thing." Asserting the stored form keeps this test about
    // amend_field rather than about the parser.
    EXPECT_EQ(resp.value(QStringLiteral("previous")).toString(),
              QStringLiteral("A column-only thing"))
        << "the envelope echoes what it replaced";

    const auto item = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    // ANTS-4955 — the column holds the value without its closing stop.
    EXPECT_EQ(item->layman, QStringLiteral("A corrected sentence for the card face"));
    EXPECT_TRUE(has(readAll(roadmapPath(fx.root)).toStdString(),
                    "A corrected sentence for the card face."))
        << "and the render published it";
}

// ---------------------------------------------------------------- INV-2 -----

TEST(RoadmapLogAmendField, Inv2ShadowedByBodyRefuses) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    // DEMO-0007's body declares `Layman:` at a line start.
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0007"), QStringLiteral("layman"),
                 QStringLiteral("Would be invisible."))).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("field_shadowed_by_body"))
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(has(resp.value(QStringLiteral("error")).toString().toStdString(),
                    "amend_body"))
        << "the refusal names the route that works";

    const auto item = itemOf(QStringLiteral("DEMO-0007"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->layman, QStringLiteral("A body-declared thing"))
        << "nothing written under a shadowing declaration";
}

// ---------------------------------------------------------------- INV-3 -----

TEST(RoadmapLogAmendField, Inv3UnknownFieldRefused) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"), QStringLiteral("headline"),
                 QStringLiteral("nope"))).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    EXPECT_TRUE(has(resp.value(QStringLiteral("error")).toString().toStdString(),
                    "amend_headline"))
        << "headline has its own op and the refusal says so";
}

// ---------------------------------------------------------------- INV-4 -----

TEST(RoadmapLogAmendField, Inv4NotNullEmptyRefused) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject bad = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"), QStringLiteral("source"),
                 QString())).object();
    EXPECT_FALSE(bad.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(bad.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
        << QJsonDocument(bad).toJson().toStdString();

    // layman IS nullable, so the same shape is accepted there.
    const QJsonObject ok = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"), QStringLiteral("layman"),
                 QString())).object();
    ASSERT_TRUE(ok.value(QStringLiteral("ok")).toBool())
        << "layman is the one nullable trailer column\n"
        << QJsonDocument(ok).toJson().toStdString();
    const auto item = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_TRUE(item->layman.isEmpty()) << item->layman.toStdString();
}

// ---------------------------------------------------------------- INV-5 -----

TEST(RoadmapLogAmendField, Inv5DryRunWritesNothing) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    QJsonObject req = fieldReq(fx.root, QStringLiteral("DEMO-0003"),
                               QStringLiteral("layman"),
                               QStringLiteral("Previewed only."));
    req[QStringLiteral("dry_run")] = true;
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(req).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(resp.value(QStringLiteral("dry_run")).toBool());

    const auto item = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->layman, QStringLiteral("A column-only thing"))
        << "a preview must not write the column";
    EXPECT_FALSE(has(readAll(roadmapPath(fx.root)).toStdString(), "Previewed only."));
}

// ---------------------------------------------------------------- INV-6 -----

TEST(RoadmapLogAmendField, Inv6LanesAcceptsArray) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    QJsonArray lanes;
    lanes.append(QStringLiteral("mcp"));
    lanes.append(QStringLiteral("roadmap-store"));
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"),
                 QStringLiteral("lanes"), lanes)).object();

    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const auto item = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    ASSERT_EQ(item->lanes.size(), 2);
    EXPECT_EQ(item->lanes.at(0), QStringLiteral("mcp"));
    EXPECT_EQ(item->lanes.at(1), QStringLiteral("roadmap-store"));
}

// ---------------------------------------------------------------- INV-7 -----

// The trap's own redirect: the half that fires for a caller who has NOT read
// this contract, which is how the defect was met in the first place.
TEST(RoadmapLogAmendField, Inv7AmendBodyRedirectsToAmendField) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("op")]         = QStringLiteral("amend_body");
    req[QStringLiteral("id")]         = QStringLiteral("DEMO-0003");
    req[QStringLiteral("old_text")]   = QStringLiteral("Layman: A column-only thing.");
    req[QStringLiteral("new_text")]   = QStringLiteral("Layman: Something else.");
    const QJsonObject resp = rc.cmdRoadmapLogAmendBodyForTest(req).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("body_match_not_found"));
    EXPECT_TRUE(has(resp.value(QStringLiteral("hint")).toString().toStdString(),
                    "amend_field"))
        << "a composed trailer line is not in the body; the hint must say where "
           "it is: " << QJsonDocument(resp).toJson().toStdString();
}

// ANTS-4807 — a body_match_not_found shows the text it matched AGAINST, so a
// caller can see the difference instead of bisecting old_text to infer it.
// Pressless spent eleven probes on one miss and still reached a wrong
// diagnosis, which was unreachable by bisection: the stored body is not the
// body roadmap_query include_body:true returns.
//
// DEMO-0003 is exactly that gap. Its fixture ends on a trailing trailer run,
// which ANTS-4506 strips from the stored body into the columns — so the
// rendered body a caller reads carries Layman/Kind/Source/Lanes lines that the
// text this op searches has never held.
TEST(RoadmapLogAmendField, Ants4807NotFoundShowsWhatItMatchedAgainst) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("op")]         = QStringLiteral("amend_body");
    req[QStringLiteral("id")]         = QStringLiteral("DEMO-0003");
    // No trailer label: the trailer hint returns its own envelope early, and
    // this case is the general miss that hint cannot anticipate.
    req[QStringLiteral("old_text")]   = QStringLiteral("a phrase that is not there");
    req[QStringLiteral("new_text")]   = QStringLiteral("x");
    const QJsonObject resp = rc.cmdRoadmapLogAmendBodyForTest(req).object();

    ASSERT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    ASSERT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("body_match_not_found"));

    const QString tail = resp.value(QStringLiteral("body_tail")).toString();
    EXPECT_TRUE(has(tail.toStdString(), "Some prose about it."))
        << "body_tail must be the stored body: "
        << QJsonDocument(resp).toJson().toStdString();
    // The assertion that carries the point: what the caller READ is not what
    // was searched, and the echo is what makes that visible in one call.
    EXPECT_FALSE(has(tail.toStdString(), "Layman:"))
        << "body_tail must be the STORED body, not the rendered one";
    EXPECT_GT(resp.value(QStringLiteral("body_chars")).toInt(), 0);
}

// ANTS-4813 — roadmap_query names which of `body`'s trailer lines the RENDER
// composed, so a caller can tell what amend_body can reach. The fixture is
// built for exactly this contrast: DEMO-0003 ends on a trailing trailer run,
// which is stripped into the columns, and DEMO-0007 ends on prose, so its
// declarations stay in the stored body.
TEST(RoadmapLogAmendField, Ants4813ComposedTrailersAreNamed) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);

    auto bulletFor = [&](const QString &id) {
        QJsonObject req;
        req[QStringLiteral("caller_cwd")]   = fx.root;
        req[QStringLiteral("id")]           = id;
        req[QStringLiteral("include_body")] = true;
        const QJsonObject resp = rc.cmdRoadmapQuery(req).object();
        EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << QJsonDocument(resp).toJson().toStdString();
        const QJsonArray found = resp.value(QStringLiteral("bullets")).toArray();
        EXPECT_EQ(found.size(), 1) << id.toStdString();
        return found.at(0).toObject();
    };
    auto keys = [](const QJsonObject &o) {
        QStringList out;
        for (const QJsonValue &v :
                 o.value(QStringLiteral("composed_trailers")).toArray())
            out << v.toString();
        out.sort();
        return out;
    };

    // Column-only: the render wrote these lines, so amend_body cannot reach
    // them however plainly they appear in `body`.
    const QJsonObject columnOnly = bulletFor(QStringLiteral("DEMO-0003"));
    EXPECT_TRUE(columnOnly.value(QStringLiteral("body")).toString()
                    .contains(QStringLiteral("Layman:")))
        << "the premise: the composed line IS in the body a caller reads";
    EXPECT_TRUE(keys(columnOnly).contains(QStringLiteral("layman")));
    EXPECT_TRUE(keys(columnOnly).contains(QStringLiteral("kind")));

    // Body-declared: the author wrote these, so they are stored prose and
    // amend_body owns them. Naming them here would send a caller to the wrong
    // op just as surely as naming none does.
    const QJsonObject bodyDeclared = bulletFor(QStringLiteral("DEMO-0007"));
    ASSERT_TRUE(bodyDeclared.value(QStringLiteral("body")).toString()
                    .contains(QStringLiteral("Closing prose line.")));
    EXPECT_FALSE(keys(bodyDeclared).contains(QStringLiteral("layman")))
        << "a body-declared trailer is stored prose, not a composed line";
    EXPECT_FALSE(keys(bodyDeclared).contains(QStringLiteral("kind")));
}

// ANTS-4808 — op:"set_body" replaces a body outright, which is the route back
// for text amend_body cannot express as a match. Three sessions reported
// ending at "there is no route at all"; one left a kilobyte of garbled prose
// in a shipped roadmap item because of it.
TEST(RoadmapLogSetBody, Ants4808ReplacesTheWholeBody) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
    // The new body declares Layman: itself. DEMO-0007 is OPEN and its Layman
    // lives in its body, so a replacement that dropped the declaration would
    // clear the column and the render gate would refuse the write — correctly.
    // That interaction is asserted on its own below.
    req[QStringLiteral("new_text")] =
        QStringLiteral("Layman: A rewritten thing.\nRewritten from scratch.");
    const QJsonObject resp = rc.cmdRoadmapLogSetBodyForTest(req).object();

    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("op")).toString(),
              QStringLiteral("set_body"));
    // The reply says what it destroyed — the one op whose cost a caller
    // cannot read off its own arguments.
    EXPECT_GT(resp.value(QStringLiteral("replaced_body_chars")).toInt(), 0);

    QJsonObject q;
    q[QStringLiteral("caller_cwd")]   = fx.root;
    q[QStringLiteral("id")]           = QStringLiteral("DEMO-0007");
    q[QStringLiteral("include_body")] = true;
    const QJsonObject after = rc.cmdRoadmapQuery(q).object();
    const QString body = after.value(QStringLiteral("bullets")).toArray()
                             .at(0).toObject()
                             .value(QStringLiteral("body")).toString();
    EXPECT_TRUE(body.contains(QStringLiteral("Rewritten from scratch.")));
    EXPECT_FALSE(body.contains(QStringLiteral("Closing prose line.")))
        << "the previous prose must be gone, or this is an append";
}

// ANTS-4808 — old_text is REFUSED rather than ignored. A caller who sent one
// believes the write is bounded by it, so discarding it silently would
// destroy text they thought they had protected.
TEST(RoadmapLogSetBody, Ants4808OldTextIsRefusedNotIgnored) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
    req[QStringLiteral("old_text")]   = QStringLiteral("Closing prose line.");
    req[QStringLiteral("new_text")]   = QStringLiteral("x");
    const QJsonObject resp = rc.cmdRoadmapLogSetBodyForTest(req).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_op_combo"));
    EXPECT_TRUE(has(resp.value(QStringLiteral("error")).toString().toStdString(),
                    "amend_body"))
        << "the refusal must name the op that DOES take old_text";
}

// ANTS-4808 — replacing an OPEN item's body drops any Layman: it declared
// there, which clears the column, which the render gate then refuses. The gate
// is right and the op must not sidestep it: a rescue that silently strips a
// required field would trade one kind of damage for another. Asserted so the
// interaction is a documented cost of the op rather than a surprise.
TEST(RoadmapLogSetBody, Ants4808StrippingAnOpenItemsLaymanIsRefused) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
    req[QStringLiteral("new_text")]   = QStringLiteral("No Layman line here.");
    const QJsonObject resp = rc.cmdRoadmapLogSetBodyForTest(req).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool())
        << "an open item left with no Layman must not be written";
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("render_gate_unmet"));
    // The refusal names the remedy and says it can ride along in the same
    // call, which is what keeps the op usable in the case it exists for.
    EXPECT_TRUE(has(resp.value(QStringLiteral("error")).toString().toStdString(),
                    "Layman"));
}

// ANTS-4808 — a dry run previews and writes nothing, like every other op here.
TEST(RoadmapLogSetBody, Ants4808DryRunWritesNothing) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
    req[QStringLiteral("new_text")] =
        QStringLiteral("Layman: A previewed thing.\nPreview only.");
    req[QStringLiteral("dry_run")]    = true;
    const QJsonObject resp = rc.cmdRoadmapLogSetBodyForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(resp.value(QStringLiteral("dry_run")).toBool());

    QJsonObject q;
    q[QStringLiteral("caller_cwd")]   = fx.root;
    q[QStringLiteral("id")]           = QStringLiteral("DEMO-0007");
    q[QStringLiteral("include_body")] = true;
    const QString body = rc.cmdRoadmapQuery(q).object()
                             .value(QStringLiteral("bullets")).toArray()
                             .at(0).toObject()
                             .value(QStringLiteral("body")).toString();
    EXPECT_FALSE(body.contains(QStringLiteral("Preview only.")))
        << "a preview must not land";
    EXPECT_TRUE(body.contains(QStringLiteral("Closing prose line.")))
        << "and must not destroy what it previewed replacing";
}

// ANTS-4841 — set_body's new_text is a whole body, so it is not held to the
// fragment cap amend_body keeps. A body past 4096 characters is written; one
// past set_body's own cap still refuses; amend_body's cap is unchanged.
TEST(RoadmapLogSetBody, Ants4841WholeBodyCapIsNotTheFragmentCap) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);

    QString longBody = QStringLiteral("Layman: A long rewritten thing.\n");
    while (longBody.size() < 6000)
        longBody += QStringLiteral("A paragraph of rewritten prose that runs on.\n");
    longBody += QStringLiteral("Long body ends here.");

    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
    req[QStringLiteral("new_text")]   = longBody;
    const QJsonObject resp = rc.cmdRoadmapLogSetBodyForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << "a body past the fragment cap must be writable: "
        << resp.value(QStringLiteral("error")).toString().toStdString();

    QJsonObject q;
    q[QStringLiteral("caller_cwd")]     = fx.root;
    q[QStringLiteral("id")]             = QStringLiteral("DEMO-0007");
    q[QStringLiteral("include_body")]   = true;
    q[QStringLiteral("max_body_bytes")] = 20000;
    const QString body = rc.cmdRoadmapQuery(q).object()
                             .value(QStringLiteral("bullets")).toArray()
                             .at(0).toObject()
                             .value(QStringLiteral("body")).toString();
    EXPECT_TRUE(body.contains(QStringLiteral("Long body ends here.")))
        << "the whole body must land, not a truncated head";

    QJsonObject over = req;
    over[QStringLiteral("new_text")] = QString(65537, QChar('x'));
    const QJsonObject overResp = rc.cmdRoadmapLogSetBodyForTest(over).object();
    EXPECT_EQ(overResp.value(QStringLiteral("code")).toString(),
              QStringLiteral("too_large"));

    QJsonObject frag;
    frag[QStringLiteral("caller_cwd")] = fx.root;
    frag[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
    frag[QStringLiteral("old_text")]   = QStringLiteral("Long body ends here.");
    frag[QStringLiteral("new_text")]   = QString(4097, QChar('y'));
    const QJsonObject fragResp = rc.cmdRoadmapLogAmendBodyForTest(frag).object();
    EXPECT_EQ(fragResp.value(QStringLiteral("code")).toString(),
              QStringLiteral("too_large"))
        << "amend_body keeps the fragment cap";
}

// ---------------------------------------------------------------- INV-8 -----

TEST(RoadmapLogAmendField, Inv8UnknownIdRefused) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-9999"), QStringLiteral("layman"),
                 QStringLiteral("x"))).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bullet_not_found"))
        << QJsonDocument(resp).toJson().toStdString();
}

// ---------------------------------------------------------------------------
// ANTS-4750 — an unrecognised Kind refuses `bad_kind`, not `bad_args`.
//
// Found by a cold lane on mcp-error-codes.md, which opened both call sites and
// did not presume which was canonical. The taxonomy now says: a named code
// owns its enum where one exists (the `bad_args` row was corrected during the
// ANTS-4435 gate). roadmap_log's own `kind` argument already refuses
// `bad_kind`; this path refused `bad_args` for the same bad value.
//
// The harm is a caller branching on `code` to re-prompt for a valid Kind: it
// handles `bad_kind` and silently mis-handles this path — which is the split
// `bad_kind` was minted to end.
//
// The item said to check the sibling fields in the same handler first. There
// is no sibling split: `field` accepts layman|kind|source|lanes|evidence, and
// `status` is not among them — it is op:"flip"'s. `kind` is the only enum this
// op writes.
TEST(RoadmapLogAmendField, Ants4750UnrecognisedKindIsBadKind) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"), QStringLiteral("kind"),
                 QStringLiteral("weird"))).object();

    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_kind"))
        << "the same bad value through roadmap_log's own `kind` argument "
           "refuses bad_kind; one code per enum is the whole point";

    // And name the vocabulary, as every other enum refusal in this MCP does —
    // otherwise the caller that just learned the code still has to guess.
    const QJsonArray accepted =
        resp.value(QStringLiteral("accepted")).toArray();
    ASSERT_FALSE(accepted.isEmpty());
    bool sawFix = false;
    for (const auto &v : accepted)
        if (v.toString() == QStringLiteral("fix")) sawFix = true;
    EXPECT_TRUE(sawFix) << "the accepted list must be the real Kind set";
}

// ANTS-4750 — the neighbouring NOT NULL refusal is a different failure and
// keeps its own code. Guarding it here because the fix edits the branch
// directly above it.
TEST(RoadmapLogAmendField, Ants4750EmptyValueStillBadArgs) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"), QStringLiteral("kind"),
                 QString())).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"))
        << "an empty value is a NOT NULL violation, not an unknown enum value";
}

// ---------------------------------------------------------------- INV-9 -----

// ANTS-5094 — amend_field sanitises like append: a newline in layman does not
// publish an extra line, and a comma inside one evidence element does not split
// it into two.
TEST(RoadmapLogAmendField, Ants5094ValuesSanitisedLikeAppend) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"), QStringLiteral("layman"),
                 QStringLiteral("First half\nSecond half"))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    auto item = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_FALSE(item->layman.contains(QChar('\n')))
        << "a newline in layman reaches the column and the published file";
    EXPECT_FALSE(has(readAll(roadmapPath(fx.root)).toStdString(), "\nSecond half"))
        << "the render published the layman's second line on a line of its own";

    resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"), QStringLiteral("evidence"),
                 QJsonArray{QStringLiteral("logs/a,b.log")})).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    item = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    ASSERT_EQ(item->evidence.size(), 1)
        << "a comma inside one evidence element split it";

    // layman and source lose control characters and are capped.
    resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"), QStringLiteral("layman"),
                 QString(1500, QLatin1Char('l')))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"), QStringLiteral("source"),
                 QStringLiteral("a\001b\n") + QString(300, QLatin1Char('s')))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    item = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_LE(item->layman.size(), 1001);
    EXPECT_LE(item->source.size(), 201);
    EXPECT_FALSE(item->source.contains(QChar(1)));
    EXPECT_FALSE(item->source.contains(QChar('\n')));
}

// ANTS-5094 — report mode refuses a malformed window instead of changing it.
TEST(RoadmapLogAmendField, Ants5094ReportRefusesMalformedWindow) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("mode")]       = QStringLiteral("report");
    req[QStringLiteral("since")]      = QStringLiteral("2026-13-40");
    const QJsonObject resp = rc.cmdRoadmapQueryForTest(req).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool())
        << "a malformed since silently fell back to the default periods: "
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));

    req.remove(QStringLiteral("since"));
    req[QStringLiteral("until")] = QStringLiteral("not-a-date");
    const QJsonObject until = rc.cmdRoadmapQueryForTest(req).object();
    EXPECT_EQ(until.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
        << QJsonDocument(until).toJson().toStdString();
}

// ---------------------------------------------------------- ANTS-4948 -----

namespace {

qint64 sectionIdOf(const QString &slug, qint64 projectId) {
    auto store = openStore(RoadmapStore::Access::Interactive);
    if (!store) return -1;
    QString err;
    const auto id = store->findSection(projectId, slug, &err);
    return id ? *id : -1;
}

QJsonObject moveReq(const QString &root, const QStringList &ids, const QString &slug) {
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("amend_field");
    req[QStringLiteral("field")]      = QStringLiteral("section");
    req[QStringLiteral("value")]      = slug;
    QJsonArray locs;
    for (const QString &id : ids) {
        QJsonObject l;
        l[QStringLiteral("id")] = id;
        locs.append(l);
    }
    req[QStringLiteral("locators")] = locs;
    return req;
}

}  // namespace

TEST(RoadmapLogAmendField, Ants4948MovesOneItemAndRenders) {
    Fx fx; ASSERT_TRUE(fx.ok());
    const qint64 later = sectionIdOf(QStringLiteral("later"), fx.projectId);
    ASSERT_GT(later, 0) << "the fixture's second section was not migrated";
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0007"), QStringLiteral("section"),
                 QStringLiteral("later"))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("previous")).toString(), QStringLiteral("work"));

    const auto item = itemOf(QStringLiteral("DEMO-0007"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->sectionId, later);
    const std::string md = readAll(roadmapPath(fx.root)).toStdString();
    const auto heading = md.find("## Later");
    const auto bullet = md.find("[DEMO-0007]");
    ASSERT_NE(heading, std::string::npos);
    ASSERT_NE(bullet, std::string::npos);
    EXPECT_LT(heading, bullet) << "the render did not publish the move";
}

TEST(RoadmapLogAmendField, Ants4948MovesSeveralInOneCall) {
    Fx fx; ASSERT_TRUE(fx.ok());
    const qint64 later = sectionIdOf(QStringLiteral("later"), fx.projectId);
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        moveReq(fx.root, {QStringLiteral("DEMO-0007"), QStringLiteral("DEMO-0003")},
                QStringLiteral("later"))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("moved_count")).toInt(), 2);
    for (const char *id : {"DEMO-0007", "DEMO-0003"}) {
        const auto item = itemOf(QString::fromLatin1(id), fx.projectId);
        ASSERT_TRUE(item.has_value());
        EXPECT_EQ(item->sectionId, later) << id;
    }
    // Order within the destination follows the locators.
    const std::string md = readAll(roadmapPath(fx.root)).toStdString();
    EXPECT_LT(md.find("[DEMO-0007]"), md.find("[DEMO-0003]"));
}

TEST(RoadmapLogAmendField, Ants4948OneUnknownIdMovesNothing) {
    Fx fx; ASSERT_TRUE(fx.ok());
    const qint64 work = sectionIdOf(QStringLiteral("work"), fx.projectId);
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        moveReq(fx.root, {QStringLiteral("DEMO-0007"), QStringLiteral("DEMO-9999")},
                QStringLiteral("later"))).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bullet_not_found"));
    const auto item = itemOf(QStringLiteral("DEMO-0007"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->sectionId, work) << "a batch with a bad id moved part of itself";
}

TEST(RoadmapLogAmendField, Ants4948UnknownSectionOffersCandidates) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0007"), QStringLiteral("section"),
                 QStringLiteral("latr"))).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("section_not_found"));
    EXPECT_TRUE(resp.value(QStringLiteral("candidates")).toArray()
                    .contains(QJsonValue(QStringLiteral("later"))))
        << QJsonDocument(resp).toJson().toStdString();
}

TEST(RoadmapLogAmendField, Ants4948AlreadyThereWritesNothing) {
    Fx fx; ASSERT_TRUE(fx.ok());
    const QByteArray before = readAll(roadmapPath(fx.root));
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0003"), QStringLiteral("section"),
                 QStringLiteral("work"))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_FALSE(resp.value(QStringLiteral("amended")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("moved_count")).toInt(), 0);
    EXPECT_TRUE(resp.value(QStringLiteral("already_there")).toArray()
                    .contains(QStringLiteral("DEMO-0003")))
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(readAll(roadmapPath(fx.root)), before);
}

// ---------------------------------------------------------- ANTS-5380 -----
// INV-12 — `before_id` files the moved items directly before a named item.

namespace { QByteArray batchFixture(); }  // defined with the ANTS-5385 cases

TEST(RoadmapLogAmendField, Ants5380ReordersWithinItsOwnSection) {
    Fx fx; ASSERT_TRUE(fx.ok());
    const qint64 work = sectionIdOf(QStringLiteral("work"), fx.projectId);
    RemoteControl rc(nullptr);
    QJsonObject req = fieldReq(fx.root, QStringLiteral("DEMO-0003"),
                               QStringLiteral("section"), QStringLiteral("work"));
    req[QStringLiteral("before_id")] = QStringLiteral("DEMO-0007");
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("moved_count")).toInt(), 1);
    EXPECT_FALSE(resp.contains(QStringLiteral("already_there")));
    const auto item = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->sectionId, work);
    const std::string md = readAll(roadmapPath(fx.root)).toStdString();
    EXPECT_LT(md.find("[DEMO-0003]"), md.find("[DEMO-0007]"))
        << "the reorder was not published";
}

TEST(RoadmapLogAmendField, Ants5380FilesBeforeAnItemInAnotherSection) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    QJsonObject req = moveReq(fx.root,
        {QStringLiteral("DEMO-0007"), QStringLiteral("DEMO-0003")},
        QStringLiteral("backlog"));
    req[QStringLiteral("before_id")] = QStringLiteral("DEMO-0009");
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("moved_count")).toInt(), 2);
    const std::string md = readAll(roadmapPath(fx.root)).toStdString();
    const auto heading = md.find("## Backlog");
    const auto a = md.find("[DEMO-0007]");
    const auto b = md.find("[DEMO-0003]");
    const auto c = md.find("[DEMO-0009]");
    ASSERT_NE(heading, std::string::npos);
    EXPECT_LT(heading, a);
    EXPECT_LT(a, b) << "locator order was not kept";
    EXPECT_LT(b, c) << "the moved items were not filed before DEMO-0009";
}

TEST(RoadmapLogAmendField, Ants5380BeforeIdNotInDestinationMovesNothing) {
    Fx fx; ASSERT_TRUE(fx.ok());
    const QByteArray before = readAll(roadmapPath(fx.root));
    RemoteControl rc(nullptr);
    QJsonObject req = fieldReq(fx.root, QStringLiteral("DEMO-0007"),
                               QStringLiteral("section"), QStringLiteral("later"));
    req[QStringLiteral("before_id")] = QStringLiteral("DEMO-0003");  // in "work"
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(req).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(readAll(roadmapPath(fx.root)), before);
    const auto item = itemOf(QStringLiteral("DEMO-0007"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->sectionId, sectionIdOf(QStringLiteral("work"), fx.projectId));
}

TEST(RoadmapLogAmendField, Ants5380BeforeIdAmongMovedRefuses) {
    Fx fx; ASSERT_TRUE(fx.ok());
    const QByteArray before = readAll(roadmapPath(fx.root));
    RemoteControl rc(nullptr);
    QJsonObject req = fieldReq(fx.root, QStringLiteral("DEMO-0007"),
                               QStringLiteral("section"), QStringLiteral("work"));
    req[QStringLiteral("before_id")] = QStringLiteral("DEMO-0007");
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(req).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(readAll(roadmapPath(fx.root)), before);
}

// ANTS-7272 — a refused move echoes `before_id` with control characters
// replaced, as append's refusal does.
TEST(RoadmapLogAmendField, Ants7272BeforeIdEchoIsSanitised) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    QJsonObject req = fieldReq(fx.root, QStringLiteral("DEMO-0007"),
                               QStringLiteral("section"), QStringLiteral("later"));
    req[QStringLiteral("before_id")] = QStringLiteral("NOPE\nINJECTED");
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(req).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    const QString err = resp.value(QStringLiteral("error")).toString();
    ASSERT_TRUE(err.contains(QStringLiteral("NOPE"))) << err.toStdString();
    EXPECT_FALSE(err.contains(QChar('\n'))) << "the echo kept a raw newline";
}

TEST(RoadmapLogAmendField, Ants5380BeforeIdOnAnotherFieldRefuses) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    QJsonObject req = fieldReq(fx.root, QStringLiteral("DEMO-0003"),
                               QStringLiteral("layman"), QStringLiteral("Changed."));
    req[QStringLiteral("before_id")] = QStringLiteral("DEMO-0007");
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(req).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
        << QJsonDocument(resp).toJson().toStdString();
    const auto item = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->layman, QStringLiteral("A column-only thing"));
}

// ---------------------------------------------------------------------------
// ANTS-5385 — op:"amend_field_batch". Contract: spec.md § ANTS-5385.

namespace {

// fixture() plus an OPEN item that has no Layman: the item a post-migration
// backfill is for, and the one the render gate judges.
QByteArray batchFixture() {
    QByteArray b = fixture();
    b += "## Backlog\n"
         "\n"
         "- \xF0\x9F\x93\x8B [DEMO-0009] **Migrated with no Layman.**\n"
         "  Some prose about it.\n"
         "  Source: seed.\n"
         "\n";
    return b;
}

QJsonObject amendment(const QString &id, const QString &field,
                      const QJsonValue &value) {
    QJsonObject e;
    e[QStringLiteral("id")]    = id;
    e[QStringLiteral("field")] = field;
    e[QStringLiteral("value")] = value;
    return e;
}

QJsonObject batchReq(const QString &root, const QJsonArray &amendments) {
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("amend_field_batch");
    req[QStringLiteral("amendments")] = amendments;
    return req;
}

}  // namespace

// ANTS-5589 — the Layman gate judges only the items a move moves, so an
// uncured neighbour does not block it; a moved item with no Layman is refused
// with the route a move actually has. DEMO-0009 is open with no Layman.
TEST(RoadmapLogAmendField, Ants5589MoveIntoSectionWithUncuredItem) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0007"), QStringLiteral("section"),
                 QStringLiteral("backlog"))).object();
    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("moved_count")).toInt(), 1);
    const auto item = itemOf(QStringLiteral("DEMO-0007"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->sectionId,
              sectionIdOf(QStringLiteral("backlog"), fx.projectId));
}

TEST(RoadmapLogAmendField, Ants5589MoveRefusalNamesTheRouteAMoveHas) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    const QJsonObject move = fieldReq(fx.root, QStringLiteral("DEMO-0009"),
                                      QStringLiteral("section"), QStringLiteral("later"));
    const QJsonObject refused = rc.cmdRoadmapLogAmendFieldForTest(move).object();
    ASSERT_EQ(refused.value(QStringLiteral("code")).toString(),
              QStringLiteral("render_gate_unmet"))
        << QJsonDocument(refused).toJson().toStdString();
    const QString error = refused.value(QStringLiteral("error")).toString();
    EXPECT_TRUE(error.contains(QStringLiteral("amend_field_batch"))) << error.toStdString();
    EXPECT_TRUE(error.contains(QStringLiteral("DEMO-0009"))) << error.toStdString();
    EXPECT_FALSE(error.contains(QStringLiteral("same call")))
        << "a move takes no note, so it must not say one rides along\n"
        << error.toStdString();

    // Following the advice works.
    const QJsonObject set = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0009"), QStringLiteral("layman"),
                 QStringLiteral("A thing migrated without a summary."))).object();
    ASSERT_TRUE(set.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(set).toJson().toStdString();
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(move).object();
    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    const auto item = itemOf(QStringLiteral("DEMO-0009"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->sectionId, sectionIdOf(QStringLiteral("later"), fx.projectId));
}

// ANTS-5385a — several columns on several items, one call.
TEST(RoadmapLogAmendFieldBatch, SetsSeveralColumnsInOneCall) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(batchReq(fx.root, {
        amendment(QStringLiteral("DEMO-0003"), QStringLiteral("source"),
                  QStringLiteral("backfill")),
        amendment(QStringLiteral("DEMO-0003"), QStringLiteral("lanes"),
                  QJsonArray{QStringLiteral("render")}),
        amendment(QStringLiteral("DEMO-0009"), QStringLiteral("layman"),
                  QStringLiteral("A plain sentence for the card."))})).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("amended_count")).toInt(), 3);
    EXPECT_EQ(resp.value(QStringLiteral("skipped_count")).toInt(), 0);

    const auto a = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(a.has_value());
    EXPECT_EQ(a->source, QStringLiteral("backfill"));
    EXPECT_EQ(a->lanes, QStringList{QStringLiteral("render")});
    const auto b = itemOf(QStringLiteral("DEMO-0009"), fx.projectId);
    ASSERT_TRUE(b.has_value());
    EXPECT_EQ(b->layman, QStringLiteral("A plain sentence for the card"));
    EXPECT_TRUE(has(readAll(roadmapPath(fx.root)).toStdString(),
                    "A plain sentence for the card."))
        << "and the render published it";
}

// ANTS-5385b — the gate judges the FINAL state. A Kind alone on an open item
// with no Layman is refused; the same Kind with a Layman in one batch lands.
TEST(RoadmapLogAmendFieldBatch, GateJudgesTheFinalState) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    const QJsonObject alone = rc.cmdRoadmapLogAmendFieldForTest(
        fieldReq(fx.root, QStringLiteral("DEMO-0009"), QStringLiteral("kind"),
                 QStringLiteral("fix"))).object();
    EXPECT_FALSE(alone.value(QStringLiteral("ok")).toBool())
        << "the premise: one call per field meets the gate in the wrong order\n"
        << QJsonDocument(alone).toJson().toStdString();

    const QJsonObject both = rc.cmdRoadmapLogAmendFieldForTest(batchReq(fx.root, {
        amendment(QStringLiteral("DEMO-0009"), QStringLiteral("kind"),
                  QStringLiteral("fix")),
        amendment(QStringLiteral("DEMO-0009"), QStringLiteral("layman"),
                  QStringLiteral("Now it has a card sentence."))})).object();
    ASSERT_TRUE(both.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(both).toJson().toStdString();
    const auto item = itemOf(QStringLiteral("DEMO-0009"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->kind, QStringLiteral("fix"));
}

// ANTS-5385c — a refused entry is skipped with its index; the rest apply.
TEST(RoadmapLogAmendFieldBatch, RefusedEntriesAreSkippedOthersApply) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(batchReq(fx.root, {
        amendment(QStringLiteral("DEMO-0003"), QStringLiteral("kind"),
                  QStringLiteral("bogus")),                       // bad_kind
        amendment(QStringLiteral("DEMO-0007"), QStringLiteral("layman"),
                  QStringLiteral("x")),                           // shadowed
        amendment(QStringLiteral("DEMO-9999"), QStringLiteral("source"),
                  QStringLiteral("x")),                           // not found
        amendment(QStringLiteral("DEMO-0003"), QStringLiteral("source"),
                  QStringLiteral("kept")),
        amendment(QStringLiteral("DEMO-0003"), QStringLiteral("source"),
                  QStringLiteral("again"))})).object();          // duplicate
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("amended_count")).toInt(), 1);
    const QJsonArray skipped = resp.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 4) << QJsonDocument(resp).toJson().toStdString();
    const QStringList codes = {QStringLiteral("bad_kind"),
                               QStringLiteral("field_shadowed_by_body"),
                               QStringLiteral("bullet_not_found"),
                               QStringLiteral("bad_args")};
    const int indexes[] = {0, 1, 2, 4};
    for (int i = 0; i < 4; ++i) {
        const QJsonObject row = skipped.at(i).toObject();
        EXPECT_EQ(row.value(QStringLiteral("index")).toInt(-1), indexes[i]);
        EXPECT_EQ(row.value(QStringLiteral("code")).toString(), codes.at(i));
    }
    const auto item = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(item.has_value());
    EXPECT_EQ(item->source, QStringLiteral("kept"))
        << "the first value for a column wins; the second is refused";
}

// ANTS-5385d — every entry refused: the call refuses and writes nothing.
TEST(RoadmapLogAmendFieldBatch, AllRefusedWritesNothing) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    const QByteArray before = readAll(roadmapPath(fx.root));
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(batchReq(fx.root, {
        amendment(QStringLiteral("DEMO-9998"), QStringLiteral("source"),
                  QStringLiteral("x")),
        amendment(QStringLiteral("DEMO-9999"), QStringLiteral("source"),
                  QStringLiteral("y"))})).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("bullet_not_found"))
        << "one shared code when every entry failed the same way";
    EXPECT_EQ(resp.value(QStringLiteral("skipped_count")).toInt(), 2);
    EXPECT_EQ(resp.value(QStringLiteral("skipped")).toArray().size(), 2)
        << "ANTS-5566: errors that differ by id keep every row";
    EXPECT_FALSE(resp.contains(QStringLiteral("skipped_uniform")));
    EXPECT_EQ(readAll(roadmapPath(fx.root)), before);

    const QJsonObject empty = rc.cmdRoadmapLogAmendFieldForTest(
        batchReq(fx.root, QJsonArray{})).object();
    EXPECT_EQ(empty.value(QStringLiteral("code")).toString(),
              QStringLiteral("missing_field"));
}

// ANTS-5566 — every entry refused with one code and one error: one sample row
// and the true count, not N copies (164 copies measured 25 KB).
TEST(RoadmapLogAmendFieldBatch, UniformRefusalsCollapseToOneRow) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLogAmendFieldForTest(batchReq(fx.root, {
        amendment(QStringLiteral("DEMO-0003"), QStringLiteral("section"),
                  QStringLiteral("backlog")),
        amendment(QStringLiteral("DEMO-0007"), QStringLiteral("section"),
                  QStringLiteral("backlog")),
        amendment(QStringLiteral("DEMO-0009"), QStringLiteral("section"),
                  QStringLiteral("backlog"))})).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(resp.value(QStringLiteral("skipped_count")).toInt(), 3);
    EXPECT_TRUE(resp.value(QStringLiteral("skipped_uniform")).toBool());
    const QJsonArray skipped = resp.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1) << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(skipped.first().toObject().value(QStringLiteral("index")).toInt(-1), 0);
}

// ANTS-5563 — create_section's store path, here for this file's migrated-store
// fixture: a release lower than every other, whose lowest is the first `##`,
// is filed before it rather than refused.
TEST(RoadmapLogCreateSectionStore, Ants5563LowestGoesBeforeTheFirstRelease) {
    QByteArray body =
        "<!-- ants-roadmap-format: 1 -->\n\n# Demo \xE2\x80\x94 Roadmap\n\n";
    body += kPad;
    body += "\n## 0.8.0 \xE2\x80\x94 Later\n\n"
            "- \xF0\x9F\x93\x8B [DEMO-0001] **An item.**\n"
            "  Layman: A card sentence.\n  Kind: implement.\n  Source: seed.\n\n";
    Fx fx; ASSERT_TRUE(fx.ok(body));
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("op")]         = QStringLiteral("create_section");
    req[QStringLiteral("level")]      = 2;
    req[QStringLiteral("title")]      = QStringLiteral("0.1.0 — First");
    const QJsonObject out = rc.cmdRoadmapLogCreateSectionForTest(req).object();
    ASSERT_TRUE(out.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(out).toJson().toStdString();
    EXPECT_EQ(out.value(QStringLiteral("before_section")).toString(),
              QStringLiteral("0-8-0-later"));
    const QString md = QString::fromUtf8(readAll(roadmapPath(fx.root)));
    const qsizetype first = md.indexOf(QStringLiteral("## 0.1.0"));
    const qsizetype later = md.indexOf(QStringLiteral("## 0.8.0"));
    ASSERT_GE(first, 0) << md.toStdString();
    EXPECT_LT(first, later) << "the render must put 0.1.0 above 0.8.0";
}

// ---------------------------------------------------------------------------
// ANTS-4669 — op:"amend_batch": amend_body's edit on several items, one read,
// one commit, one render. A house-style correction across freshly-appended
// bullets cost one full write per bullet (Charls_Site feedback 2026-08-25).

namespace {

QJsonObject edit(const QString &id, const QString &oldText, const QString &newText) {
    QJsonObject e;
    e[QStringLiteral("id")]       = id;
    e[QStringLiteral("old_text")] = oldText;
    e[QStringLiteral("new_text")] = newText;
    return e;
}

QJsonObject amendBatchReq(const QString &root, const QJsonArray &locators) {
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("amend_batch");
    req[QStringLiteral("locators")]   = locators;
    return req;
}

}  // namespace

TEST(RoadmapLogAmendBatch, EditsSeveralBodiesInOneCall) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLog(amendBatchReq(fx.root, {
        edit(QStringLiteral("DEMO-0007"), QStringLiteral("Closing prose line."),
             QStringLiteral("Closing line, reworded.")),
        edit(QStringLiteral("DEMO-0003"), QStringLiteral("Some prose"),
             QStringLiteral("Other prose")),
        edit(QStringLiteral("DEMO-0003"), QStringLiteral("Other prose about"),
             QStringLiteral("Other prose, second pass, about")),   // sees the first
        edit(QStringLiteral("DEMO-0009"), QStringLiteral("not in the body"),
             QStringLiteral("x"))})).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("amended_count")).toInt(), 3);
    const QJsonArray skipped = resp.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1);
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("index")).toInt(), 3);
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("code")).toString(),
              QStringLiteral("body_match_not_found"));

    const auto a = itemOf(QStringLiteral("DEMO-0007"), fx.projectId);
    ASSERT_TRUE(a.has_value());
    EXPECT_TRUE(a->body.contains(QStringLiteral("Closing line, reworded.")));
    const auto b = itemOf(QStringLiteral("DEMO-0003"), fx.projectId);
    ASSERT_TRUE(b.has_value());
    EXPECT_TRUE(b->body.contains(QStringLiteral("Other prose, second pass, about it.")))
        << b->body.toStdString();
    EXPECT_TRUE(has(readAll(roadmapPath(fx.root)).toStdString(), "Closing line, reworded."))
        << "and the render published it";
}

TEST(RoadmapLogAmendBatch, AllRefusedWritesNothing) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    const QByteArray before = readAll(roadmapPath(fx.root));
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLog(amendBatchReq(fx.root, {
        edit(QStringLiteral("DEMO-0404"), QStringLiteral("a"), QStringLiteral("b")),
        edit(QStringLiteral("DEMO-0007"), QStringLiteral("absent text"), QStringLiteral("b"))}))
        .object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool(true));
    EXPECT_EQ(resp.value(QStringLiteral("skipped")).toArray().size(), 2);
    EXPECT_EQ(readAll(roadmapPath(fx.root)), before);
}

// ---------------------------------------------------------------------------
// ANTS-5760 — op:"replace_text": amend_batch's edit with the items found by
// search. "prose" sits in DEMO-0007 (planned, Work), DEMO-0003 (shipped, Work)
// and DEMO-0009 (planned, Backlog). DEMO-0009 starts with no Layman, which
// the render gate refuses on any write touching it, so the cases give it one.

namespace {

QJsonObject replaceReq(const QString &root, const QString &oldText,
                       const QString &newText) {
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    req[QStringLiteral("op")]         = QStringLiteral("replace_text");
    req[QStringLiteral("old_text")]   = oldText;
    req[QStringLiteral("new_text")]   = newText;
    return req;
}

bool giveLayman(RemoteControl &rc, const QString &root) {
    return rc.cmdRoadmapLog(fieldReq(root, QStringLiteral("DEMO-0009"),
                                     QStringLiteral("layman"),
                                     QStringLiteral("A backlog thing.")))
        .object().value(QStringLiteral("ok")).toBool();
}

QStringList amendedIds(const QJsonObject &resp) {
    QStringList ids;
    for (const QJsonValue &v : resp.value(QStringLiteral("amended")).toArray())
        ids << v.toObject().value(QStringLiteral("id")).toString();
    ids.sort();
    return ids;
}

}  // namespace

// ANTS-7939 — an item locator is refused, not ignored while every body changes.
TEST(RoadmapLogReplaceText, Ants7939ItemLocatorRefused) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    ASSERT_TRUE(giveLayman(rc, fx.root));
    const QString before = readAll(roadmapPath(fx.root));
    for (const char *key : {"id", "anchor", "headline", "locators"}) {
        QJsonObject req = replaceReq(fx.root, QStringLiteral("prose"),
                                     QStringLiteral("text"));
        req[QLatin1String(key)] = QStringLiteral("DEMO-0007");
        const QJsonObject resp = rc.cmdRoadmapLog(req).object();
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_op_combo")) << key;
    }
    EXPECT_EQ(readAll(roadmapPath(fx.root)), before);
}

TEST(RoadmapLogReplaceText, ReplacesInEveryMatchingBody) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    ASSERT_TRUE(giveLayman(rc, fx.root));
    const QJsonObject resp = rc.cmdRoadmapLog(
        replaceReq(fx.root, QStringLiteral("prose"), QStringLiteral("text"))).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(amendedIds(resp), (QStringList{QStringLiteral("DEMO-0003"),
                                             QStringLiteral("DEMO-0007"),
                                             QStringLiteral("DEMO-0009")}));
    EXPECT_EQ(resp.value(QStringLiteral("replacements")).toInt(), 3);
    const auto a = itemOf(QStringLiteral("DEMO-0007"), fx.projectId);
    ASSERT_TRUE(a.has_value());
    EXPECT_TRUE(a->body.contains(QStringLiteral("Closing text line.")))
        << a->body.toStdString();
    const std::string md = readAll(roadmapPath(fx.root)).toStdString();
    EXPECT_FALSE(has(md, "prose")) << "and the render published every edit";
}

TEST(RoadmapLogReplaceText, SectionAndStatusNarrowTheScope) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    ASSERT_TRUE(giveLayman(rc, fx.root));
    QJsonObject req = replaceReq(fx.root, QStringLiteral("prose"), QStringLiteral("text"));
    req[QStringLiteral("section")] = QStringLiteral("backlog");
    QJsonObject resp = rc.cmdRoadmapLog(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(amendedIds(resp), QStringList{QStringLiteral("DEMO-0009")});

    req.remove(QStringLiteral("section"));
    req[QStringLiteral("status")] = QStringLiteral("shipped");
    resp = rc.cmdRoadmapLog(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(amendedIds(resp), QStringList{QStringLiteral("DEMO-0003")});
    const auto open = itemOf(QStringLiteral("DEMO-0007"), fx.projectId);
    ASSERT_TRUE(open.has_value());
    EXPECT_TRUE(open->body.contains(QStringLiteral("Closing prose line.")))
        << "an item outside both scopes is untouched";
}

TEST(RoadmapLogReplaceText, DryRunListsMatchesAndWritesNothing) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    ASSERT_TRUE(giveLayman(rc, fx.root));
    const QByteArray before = readAll(roadmapPath(fx.root));
    QJsonObject req = replaceReq(fx.root, QStringLiteral("prose"), QStringLiteral("text"));
    req[QStringLiteral("dry_run")] = true;
    const QJsonObject resp = rc.cmdRoadmapLog(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("amended_count")).toInt(), 3);
    EXPECT_TRUE(resp.value(QStringLiteral("dry_run")).toBool());
    EXPECT_EQ(readAll(roadmapPath(fx.root)), before);
    const auto a = itemOf(QStringLiteral("DEMO-0007"), fx.projectId);
    ASSERT_TRUE(a.has_value());
    EXPECT_TRUE(a->body.contains(QStringLiteral("Closing prose line.")));
}

TEST(RoadmapLogReplaceText, RefusesNoMatchAndUnknownSection) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    const QByteArray before = readAll(roadmapPath(fx.root));
    RemoteControl rc(nullptr);
    QJsonObject resp = rc.cmdRoadmapLog(
        replaceReq(fx.root, QStringLiteral("absent text"), QStringLiteral("x"))).object();
    EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool(true));
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("body_match_not_found"));

    QJsonObject req = replaceReq(fx.root, QStringLiteral("prose"), QStringLiteral("x"));
    req[QStringLiteral("section")] = QStringLiteral("backlogg");
    resp = rc.cmdRoadmapLog(req).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
              QStringLiteral("section_not_found"));
    EXPECT_TRUE(resp.value(QStringLiteral("candidates")).toArray()
                    .contains(QStringLiteral("backlog")))
        << QJsonDocument(resp).toJson().toStdString();

    req.remove(QStringLiteral("section"));
    req[QStringLiteral("status")] = QStringLiteral("open");
    resp = rc.cmdRoadmapLog(req).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
    EXPECT_EQ(readAll(roadmapPath(fx.root)), before);
}

// ANTS-6734 (L09-03) — the reported hits match what replace() did: "xx" in
// "xxx" is replaced once, so it is one hit, not two overlapping ones.
TEST(RoadmapLogReplaceText, HitsCountNonOverlappingMatches) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    ASSERT_TRUE(giveLayman(rc, fx.root));
    QJsonObject req = replaceReq(fx.root, QStringLiteral("prose"), QStringLiteral("xxx"));
    req[QStringLiteral("section")] = QStringLiteral("backlog");
    ASSERT_TRUE(rc.cmdRoadmapLog(req).object().value(QStringLiteral("ok")).toBool());
    req = replaceReq(fx.root, QStringLiteral("xx"), QStringLiteral("y"));
    req[QStringLiteral("section")] = QStringLiteral("backlog");
    const QJsonObject resp = rc.cmdRoadmapLog(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(resp.value(QStringLiteral("replacements")).toInt(), 1);
    const auto a = itemOf(QStringLiteral("DEMO-0009"), fx.projectId);
    ASSERT_TRUE(a.has_value());
    EXPECT_TRUE(a->body.contains(QStringLiteral("Some yx about it.")))
        << a->body.toStdString();
}

// ANTS-6734 (L09-06) — report and bundles read no list filter, so one passed
// to them is refused rather than dropped. The one exception is bundles +
// status, which ANTS-1922 INV-7 ignores by design.
TEST(RoadmapQueryAggregateModes, ListFiltersAreRefusedNotIgnored) {
    Fx fx; ASSERT_TRUE(fx.ok(batchFixture()));
    RemoteControl rc(nullptr);
    const QList<QPair<QString, QString>> filters = {
        {QStringLiteral("query"), QStringLiteral("prose")},
        {QStringLiteral("kind"), QStringLiteral("fix")},
        {QStringLiteral("status"), QStringLiteral("shipped")},
        {QStringLiteral("source"), QStringLiteral("seed")}};
    for (const QString &mode : {QStringLiteral("report"), QStringLiteral("bundles")})
        for (const auto &f : filters) {
            if (mode == QLatin1String("bundles") && f.first == QLatin1String("status"))
                continue;
            QJsonObject req;
            req[QStringLiteral("caller_cwd")] = fx.root;
            req[QStringLiteral("mode")]       = mode;
            req[f.first]                      = f.second;
            const QJsonObject resp = rc.cmdRoadmapQueryForTest(req).object();
            EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                      QStringLiteral("bad_mode_combo"))
                << mode.toStdString() << " + " << f.first.toStdString() << ": "
                << QJsonDocument(resp).toJson().toStdString();
        }
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("mode")]       = QStringLiteral("bundles");
    req[QStringLiteral("status")]     = QStringLiteral("active");
    const QJsonObject resp = rc.cmdRoadmapQueryForTest(req).object();
    EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
}

// ANTS-6734 (L09-11) — an ids query from a subdirectory finds an id rotated
// into the PROJECT's docs/roadmap/, not one under the caller's own folder.
TEST(RoadmapQueryIds, ArchivedIdFoundFromASubdirectory) {
    Fx fx; ASSERT_TRUE(fx.ok());
    ASSERT_TRUE(QDir(fx.root).mkpath(QStringLiteral("docs/roadmap")));
    ASSERT_TRUE(QDir(fx.root).mkpath(QStringLiteral("src")));
    // A subdirectory caller walks up only inside a repo (ANTS-3350, ANTS-4447).
    ASSERT_TRUE(QDir(fx.root).mkpath(QStringLiteral(".git")));
    QFile f(fx.root + QStringLiteral("/docs/roadmap/0.5.md"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("- \xE2\x9C\x85 [DEMO-0101] **Rotated out in 0.5.**\n");
    f.close();
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root + QStringLiteral("/src");
    req[QStringLiteral("ids")]        = QJsonArray{QStringLiteral("DEMO-0101")};
    const QJsonObject resp = rc.cmdRoadmapQueryForTest(req).object();
    EXPECT_TRUE(resp.value(QStringLiteral("archived_ids")).toArray()
                    .contains(QStringLiteral("DEMO-0101")))
        << QJsonDocument(resp).toJson().toStdString();
}

// ANTS-6734 (L09-13) — a refusal echoes a bad value capped at 64 chars with
// its control bytes replaced, never the caller's raw input.
TEST(RoadmapLogRefusalEcho, BadValuesAreCappedAndCleaned) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QString huge = QString(5000, QLatin1Char('x')) + QChar(0x01);
    auto append = [&]() {
        QJsonObject r;
        r[QStringLiteral("caller_cwd")] = fx.root;
        r[QStringLiteral("op")]         = QStringLiteral("append");
        r[QStringLiteral("section")]    = QStringLiteral("work");
        r[QStringLiteral("status")]     = QStringLiteral("planned");
        r[QStringLiteral("headline")]   = QStringLiteral("A thing.");
        r[QStringLiteral("kind")]       = QStringLiteral("fix");
        r[QStringLiteral("source")]     = QStringLiteral("test");
        return r;
    };
    QJsonObject flip;
    flip[QStringLiteral("caller_cwd")] = fx.root;
    flip[QStringLiteral("op")]         = QStringLiteral("flip");
    flip[QStringLiteral("id")]         = QStringLiteral("DEMO-0007");
    flip[QStringLiteral("to_status")]  = huge;
    QList<QJsonObject> reqs;
    for (const char *k : {"status", "kind", "id_prefix"}) {
        QJsonObject r = append();
        r[QLatin1String(k)] = huge;
        reqs << r;
    }
    QJsonObject stable = append();
    stable[QStringLiteral("id_strategy")] = QStringLiteral("stable_prefix");
    stable[QStringLiteral("stable_id")]   = QStringLiteral("1") + huge.left(4000)
                                            + QChar(0x01);
    reqs << stable << flip;
    for (const QJsonObject &r : reqs) {
        const bool isAppend = r.value(QStringLiteral("op")) == QLatin1String("append");
        const QJsonObject resp = isAppend ? rc.cmdRoadmapLogAppendForTest(r).object()
                                          : rc.cmdRoadmapLog(r).object();
        const QString msg = resp.value(QStringLiteral("error")).toString();
        EXPECT_FALSE(resp.value(QStringLiteral("ok")).toBool(true));
        EXPECT_TRUE(msg.contains(QStringLiteral("xxxx")))
            << "the refusal under test echoes the value: " << msg.left(200).toStdString();
        EXPECT_FALSE(msg.contains(QString(65, QLatin1Char('x'))))
            << "uncapped echo: " << msg.left(200).toStdString();
        EXPECT_FALSE(msg.contains(QChar(0x01))) << msg.left(200).toStdString();
    }
}

// ANTS-6734 (L09-14) — offset 2.5 is refused, and offset 1e10 pages past the
// end; neither silently becomes offset 0.
TEST(RoadmapQueryPaging, FractionalOrHugeOffsetIsNotZero) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = fx.root;
    req[QStringLiteral("status")]     = QStringLiteral("all");
    req[QStringLiteral("offset")]     = 2.5;
    QJsonObject resp = rc.cmdRoadmapQueryForTest(req).object();
    EXPECT_EQ(resp.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
        << QJsonDocument(resp).toJson().toStdString();
    req[QStringLiteral("offset")] = 1e10;
    resp = rc.cmdRoadmapQueryForTest(req).object();
    ASSERT_TRUE(resp.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(resp).toJson().toStdString();
    EXPECT_TRUE(resp.value(QStringLiteral("bullets")).toArray().isEmpty())
        << QJsonDocument(resp).toJson().toStdString();
}

// ANTS-6734 (L09-24) — ids match case-insensitively, so two entries naming one
// item in different case set one column twice; the second is refused.
TEST(RoadmapLogAmendFieldBatch, DuplicateInDifferentCaseIsRefused) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    const QJsonObject resp = rc.cmdRoadmapLog(batchReq(fx.root, QJsonArray{
        amendment(QStringLiteral("DEMO-0003"), QStringLiteral("layman"),
                  QStringLiteral("First value.")),
        amendment(QStringLiteral("demo-0003"), QStringLiteral("layman"),
                  QStringLiteral("Second value."))})).object();
    const QJsonArray skipped = resp.value(QStringLiteral("skipped")).toArray();
    ASSERT_EQ(skipped.size(), 1) << QJsonDocument(resp).toJson().toStdString();
    EXPECT_EQ(skipped.at(0).toObject().value(QStringLiteral("code")).toString(),
              QStringLiteral("bad_args"))
        << QJsonDocument(resp).toJson().toStdString();
}

// ANTS-6734 (L09-25) — a body `Kind:` line that names the requested kind in
// another spelling (`Fix`, or the alias `bug`) does not shadow it: the column
// stores the canonical form, so the two agree.
TEST(RoadmapLogAppendStore, BodyKindInAnotherSpellingDoesNotShadow) {
    Fx fx; ASSERT_TRUE(fx.ok());
    RemoteControl rc(nullptr);
    int n = 0;
    for (const QString &spelling : {QStringLiteral("Fix"), QStringLiteral("bug")}) {
        QJsonObject r;
        r[QStringLiteral("caller_cwd")] = fx.root;
        r[QStringLiteral("op")]         = QStringLiteral("append");
        r[QStringLiteral("section")]    = QStringLiteral("work");
        r[QStringLiteral("status")]     = QStringLiteral("planned");
        r[QStringLiteral("headline")]   = QStringLiteral("Spelling %1.").arg(++n);
        r[QStringLiteral("kind")]       = QStringLiteral("fix");
        r[QStringLiteral("source")]     = QStringLiteral("test");
        r[QStringLiteral("layman")]     = QStringLiteral("A thing.");
        r[QStringLiteral("body")]       = QStringLiteral("Some text.\nKind: %1.").arg(spelling);
        const QJsonObject resp = rc.cmdRoadmapLogAppendForTest(r).object();
        EXPECT_TRUE(resp.value(QStringLiteral("ok")).toBool())
            << spelling.toStdString() << ": " << QJsonDocument(resp).toJson().toStdString();
        const auto item = itemOf(resp.value(QStringLiteral("id")).toString(),
                                 fx.projectId);
        ASSERT_TRUE(item.has_value()) << spelling.toStdString();
        EXPECT_EQ(item->kind, QStringLiteral("fix")) << spelling.toStdString();
    }
}

// ANTS-7167 — on a project the store does not serve, the five store-only edit
// ops refuse as every other store-only op does (docs/standards/
// mcp-error-codes.md, the op_unsupported row): no project row is
// project_not_registered, and the error still names the markdown route.
TEST(RoadmapLogAmendField, Ants7167MarkdownProjectRefusesNotRegistered) {
    ants_test::XdgGuard guard;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    guard.setEnv("XDG_DATA_HOME", QDir(tmp.path()).filePath(QStringLiteral("xdg")).toUtf8());
    const QString rawRoot = QDir(tmp.path()).filePath(QStringLiteral("proj"));
    ASSERT_TRUE(writeFile(rawRoot + QStringLiteral("/ROADMAP.md"), fixture()));
    const QString root = QFileInfo(rawRoot).canonicalFilePath();
    const QByteArray before = readAll(roadmapPath(root));

    const QJsonObject requests[] = {
        fieldReq(root, QStringLiteral("DEMO-0007"), QStringLiteral("layman"),
                 QStringLiteral("A thing.")),
        batchReq(root, QJsonArray{amendment(QStringLiteral("DEMO-0007"),
                                            QStringLiteral("kind"), QStringLiteral("fix"))}),
        amendBatchReq(root, QJsonArray{edit(QStringLiteral("DEMO-0007"),
                                            QStringLiteral("Closing prose line."),
                                            QStringLiteral("Other prose."))}),
        replaceReq(root, QStringLiteral("Closing prose line."), QStringLiteral("Other prose.")),
        moveReq(root, {QStringLiteral("DEMO-0007")}, QStringLiteral("later")),
    };
    RemoteControl rc(nullptr);
    for (const QJsonObject &req : requests) {
        const QJsonObject resp = rc.cmdRoadmapLog(req).object();
        const std::string dump = QJsonDocument(resp).toJson().toStdString();
        EXPECT_EQ(resp.value(QStringLiteral("code")).toString(),
                  QStringLiteral("project_not_registered")) << dump;
        const QString error = resp.value(QStringLiteral("error")).toString();
        EXPECT_TRUE(error.contains(QStringLiteral("roadmap_migrate"))) << dump;
        EXPECT_TRUE(error.contains(QStringLiteral("amend_body"))
                    || error.contains(QStringLiteral("ROADMAP.md itself"))) << dump;
    }
    EXPECT_EQ(readAll(roadmapPath(root)), before);
}
