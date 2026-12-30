// ANTS-8039 — an item's priority, written, read, filtered and re-imported
// through the verbs. Contract: spec.md beside this file.
#include "remotecontrol.h"
#include "roadmapstore.h"

#include <gtest/gtest.h>
#include "../../_support/roadmap_migrated_store.h"
#include "../../_support/xdg_guard.h"
#include "../../_support/testfiles.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <optional>
#include <string>

namespace {

constexpr const char *kPlainItems =
    "- \xF0\x9F\x93\x8B [DEMO-0007] **An open item.**\n"
    "  Layman: A thing.\n  Kind: implement.\n  Source: fixture.\n";

std::string dump(const QJsonObject &o) { return QJsonDocument(o).toJson().toStdString(); }

qsizetype countOf(const QString &hay, const char *needle) {
    return hay.count(QString::fromUtf8(needle));
}

// A project served by a store in its own XDG folder, or edited as a file.
struct Project {
    QTemporaryDir xdg, dir;
    ants_test::XdgGuard env;

    explicit Project(bool migrated, const char *items = kPlainItems) {
        env.setEnv("XDG_DATA_HOME", xdg.path().toLocal8Bit());
        write(QStringLiteral("ROADMAP.md"),
              QByteArray("<!-- ants-roadmap-format: 1 -->\n\n# Demo\n\n")
                  + QByteArray("Preamble prose. ").repeated(80) + "\n\n## Work\n\n" + items);
        write(QStringLiteral(".roadmap-counter"), "20\n");
        if (migrated) {
            EXPECT_TRUE(ants_test::migrateDefaultStore(dir.path()));
        }
    }

    void write(const QString &name, const QByteArray &bytes) const {
        QFile f(dir.path() + QLatin1Char('/') + name);
        EXPECT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(bytes);
    }

    QString text() const {
        return ants_test::slurpQString(dir.path() + QStringLiteral("/ROADMAP.md"));
    }

    QJsonObject send(const char *op, QJsonObject req) const {
        req[QStringLiteral("caller_cwd")] = dir.path();
        req[QStringLiteral("op")]         = QLatin1String(op);
        RemoteControl rc(nullptr);
        const QLatin1String name(op);
        return (name == QLatin1String("append")       ? rc.cmdRoadmapLogAppendForTest(req)
              : name == QLatin1String("append_batch") ? rc.cmdRoadmapLogAppendBatchForTest(req)
              : name == QLatin1String("amend_body")   ? rc.cmdRoadmapLogAmendBodyForTest(req)
                                                      : rc.cmdRoadmapLogAmendFieldForTest(req))
            .object();
    }

    static QJsonObject bullet(const char *headline, QJsonObject extra = {}) {
        extra[QStringLiteral("status")]   = QStringLiteral("planned");
        extra[QStringLiteral("headline")] = QLatin1String(headline);
        extra[QStringLiteral("layman")]   = QStringLiteral("A plain sentence.");
        extra[QStringLiteral("kind")]     = QStringLiteral("fix");
        extra[QStringLiteral("source")]   = QStringLiteral("planned");
        return extra;
    }

    QJsonObject append(QJsonObject extra) const {
        extra = bullet("A finding.", extra);
        extra[QStringLiteral("section")] = QStringLiteral("work");
        return send("append", extra);
    }

    QJsonObject amend(const char *id, const QJsonValue &value, QJsonObject extra = {}) const {
        extra[QStringLiteral("id")]    = QLatin1String(id);
        extra[QStringLiteral("field")] = QStringLiteral("priority");
        extra[QStringLiteral("value")] = value;
        return send("amend_field", extra);
    }

    QJsonObject query(QJsonObject req) const {
        req[QStringLiteral("caller_cwd")] = dir.path();
        RemoteControl rc(nullptr);
        return rc.cmdRoadmapQuery(req).object();
    }

    // The full row of one item.
    QJsonObject row(const QString &id) const {
        return query({{QStringLiteral("id"), id}}).value(QStringLiteral("bullets"))
            .toArray().at(0).toObject();
    }

    std::optional<RoadmapStore::ItemWrite> stored(const char *id) const {
        RoadmapStore store(RoadmapStore::defaultPath(),
                           RoadmapStore::kDefaultHistoryCapBytes, RoadmapStore::Access::Bulk);
        EXPECT_TRUE(store.open());
        const auto project = store.readProjectByRoot(QFileInfo(dir.path()).canonicalFilePath());
        if (!project) return std::nullopt;
        const auto pk = store.findItem(project->projectId, QLatin1String(id));
        return pk ? store.readItem(*pk) : std::nullopt;
    }
};

const QString kPriority = QStringLiteral("priority");
const QString kReason   = QStringLiteral("priority_reason");

QString codeOf(const QJsonObject &reply) { return reply.value(QStringLiteral("code")).toString(); }
bool okOf(const QJsonObject &reply) { return reply.value(QStringLiteral("ok")).toBool(); }

}  // namespace

TEST(RoadmapPriority, Inv1AppendWritesOneLineAndReadsBack) {
    for (const bool migrated : {false, true}) {
        for (const char *body : {"", "Prose.\nPriority: 4 — an old reason."}) {
            const Project p(migrated);
            QJsonObject req{{kPriority, 2}, {kReason, QStringLiteral("many users meet it.")}};
            if (*body) req[QStringLiteral("body")] = QString::fromUtf8(body);
            const QJsonObject out = p.append(req);
            ASSERT_TRUE(okOf(out)) << dump(out);
            const QString text = p.text();
            EXPECT_EQ(countOf(text, "Priority:"), 1) << text.toStdString();
            EXPECT_TRUE(text.contains(QStringLiteral(
                "  Source: planned.\n  Priority: 2 — many users meet it.\n"))) << text.toStdString();
            const QJsonObject row = p.row(out.value(QStringLiteral("id")).toString());
            EXPECT_EQ(row.value(kPriority).toInt(), 2) << dump(row);
            EXPECT_EQ(row.value(kReason).toString(), QStringLiteral("many users meet it"));
        }
        const Project p(migrated);
        ASSERT_TRUE(okOf(p.append({{kPriority, 5}})));
        EXPECT_TRUE(p.text().contains(QStringLiteral("  Priority: 5.\n"))) << p.text().toStdString();
        EXPECT_FALSE(p.row(QStringLiteral("DEMO-0007")).contains(kPriority));
    }
}

TEST(RoadmapPriority, Inv2BadValuesRefuse) {
    for (const bool migrated : {false, true}) {
        const Project p(migrated);
        const QString before = p.text();
        const QJsonObject bad[] = {
            {{kPriority, 0}}, {{kPriority, 6}}, {{kPriority, 2.5}},
            {{kPriority, QStringLiteral("2")}}, {{kReason, QStringLiteral("why")}},
            {{kPriority, 2}, {kReason, QStringLiteral("Kind: fix")}}};
        for (const QJsonObject &args : bad) {
            const QJsonObject out = p.append(args);
            EXPECT_EQ(codeOf(out), QStringLiteral("bad_args")) << dump(args) << dump(out);
        }
        const QString tooLong(301, QLatin1Char('r'));
        EXPECT_EQ(codeOf(p.append({{kPriority, 2}, {kReason, tooLong}})), QStringLiteral("too_large"));
        EXPECT_EQ(p.text(), before);
        if (!migrated) continue;   // amend_field needs a store
        EXPECT_EQ(codeOf(p.amend("DEMO-0008", 2, {{kReason, tooLong}})), QStringLiteral("too_large"));
        EXPECT_EQ(p.text(), before);
    }
}

TEST(RoadmapPriority, Inv3BatchTakesItsOwnOrTheCallsPair) {
    for (const bool migrated : {false, true}) {
        const Project p(migrated);
        const QJsonObject out = p.send("append_batch", {
            {QStringLiteral("section"), QStringLiteral("work")},
            {kPriority, 4}, {kReason, QStringLiteral("shared")},
            {QStringLiteral("bullets"), QJsonArray{
                Project::bullet("First."), Project::bullet("Second.", {{kPriority, 1}}),
                Project::bullet("Third.", {{kPriority, 9}})}}});
        ASSERT_TRUE(okOf(out)) << dump(out);
        const QString text = p.text();
        EXPECT_EQ(countOf(text, "Priority: 4 — shared."), 1) << text.toStdString();
        EXPECT_EQ(countOf(text, "Priority: 1."), 1) << text.toStdString();
        const QJsonArray skipped = out.value(QStringLiteral("skipped")).toArray();
        ASSERT_EQ(skipped.size(), 1) << dump(out);
        EXPECT_EQ(codeOf(skipped.at(0).toObject()), QStringLiteral("bad_args"));
    }
}

constexpr const char *kLegacyItem =
    "- \xF0\x9F\x93\x8B [DEMO-0008] **Priority inside the prose.**\n"
    "  Layman: A thing.\n  Priority: 4 \xE2\x80\x94 rarely met.\n\n  Closing prose.\n"
    "  Kind: fix.\n  Source: fixture.\n";

TEST(RoadmapPriority, Inv4AmendSetsReplacesAndClears) {
    const Project p(true, kLegacyItem);
    EXPECT_EQ(p.row(QStringLiteral("DEMO-0008")).value(kPriority).toInt(), 4);

    QJsonObject out = p.amend("DEMO-0008", 1, {{kReason, QStringLiteral("data loss")}});
    ASSERT_TRUE(okOf(out)) << dump(out);
    EXPECT_EQ(out.value(QStringLiteral("previous")).toInt(), 4) << dump(out);
    EXPECT_EQ(out.value(QStringLiteral("value")).toInt(), 1);
    EXPECT_EQ(out.value(kReason).toString(), QStringLiteral("data loss"));
    EXPECT_EQ(countOf(p.text(), "Priority:"), 1) << p.text().toStdString();
    EXPECT_TRUE(p.text().contains(QStringLiteral("Priority: 1 — data loss.")));
    EXPECT_TRUE(p.text().contains(QStringLiteral("Closing prose.")));

    out = p.amend("DEMO-0008", 3);   // no reason: the old one goes
    ASSERT_TRUE(okOf(out)) << dump(out);
    EXPECT_TRUE(p.text().contains(QStringLiteral("  Priority: 3.\n"))) << p.text().toStdString();
    EXPECT_FALSE(p.row(QStringLiteral("DEMO-0008")).contains(kReason));

    out = p.amend("DEMO-0008", QJsonValue::Null);
    ASSERT_TRUE(okOf(out)) << dump(out);
    EXPECT_TRUE(out.value(QStringLiteral("value")).isNull());
    EXPECT_EQ(countOf(p.text(), "Priority:"), 0) << p.text().toStdString();
    EXPECT_FALSE(p.row(QStringLiteral("DEMO-0008")).contains(kPriority));

    EXPECT_EQ(codeOf(p.amend("DEMO-0008", 7)), QStringLiteral("bad_args"));
    EXPECT_EQ(codeOf(p.amend("DEMO-0008", QJsonValue::Null, {{kReason, QStringLiteral("x")}})),
              QStringLiteral("bad_args"));
    EXPECT_EQ(codeOf(p.send("amend_field", {{QStringLiteral("id"), QStringLiteral("DEMO-0008")},
                                            {QStringLiteral("field"), QStringLiteral("layman")},
                                            {QStringLiteral("value"), 3}})),
              QStringLiteral("bad_args"));
}

TEST(RoadmapPriority, Inv5AmendFieldBatch) {
    const Project p(true);
    const QJsonObject out = p.send("amend_field_batch", {{QStringLiteral("amendments"), QJsonArray{
        QJsonObject{{QStringLiteral("id"), QStringLiteral("DEMO-0007")},
                    {QStringLiteral("field"), kPriority}, {QStringLiteral("value"), 2},
                    {kReason, QStringLiteral("why")}},
        QJsonObject{{QStringLiteral("id"), QStringLiteral("DEMO-0007")},
                    {QStringLiteral("field"), QStringLiteral("kind")},
                    {QStringLiteral("value"), QStringLiteral("fix")}}}}});
    ASSERT_TRUE(okOf(out)) << dump(out);
    EXPECT_EQ(out.value(QStringLiteral("amended_count")).toInt(), 2) << dump(out);
    EXPECT_TRUE(p.text().contains(QStringLiteral("Priority: 2 — why."))) << p.text().toStdString();
    EXPECT_TRUE(p.text().contains(QStringLiteral("Kind: fix.")));
}

TEST(RoadmapPriority, Inv6QueryFilterCountsAnUnsetItemAsThree) {
    constexpr const char *kItems =
        "- \xF0\x9F\x93\x8B [DEMO-0001] **One.**\n  Layman: A.\n  Kind: fix.\n  Priority: 1.\n"
        "- \xF0\x9F\x93\x8B [DEMO-0002] **Two.**\n  Layman: A.\n  Kind: fix.\n  Priority: LOW.\n"
        "- \xF0\x9F\x93\x8B [DEMO-0003] **Three.**\n  Layman: A.\n  Kind: fix.\n  Priority: 3.\n"
        "- \xF0\x9F\x93\x8B [DEMO-0004] **Four.**\n  Layman: A.\n  Kind: doc.\n  Priority: 4.\n";
    for (const bool migrated : {false, true}) {
        const Project p(migrated, kItems);
        const auto ids = [&](const QJsonObject &req) {
            QStringList out;
            for (const auto &v : p.query(req).value(QStringLiteral("bullets")).toArray())
                out << v.toObject().value(QStringLiteral("id")).toString();
            out.sort();
            return out;
        };
        for (const char *mode : {"bullets", "headline_only"}) {
            const QString m = QLatin1String(mode);
            EXPECT_EQ(ids({{kPriority, 1}, {QStringLiteral("mode"), m}}), (QStringList{"DEMO-0001"}));
            EXPECT_EQ(ids({{kPriority, 3}, {QStringLiteral("mode"), m}}),
                      (QStringList{"DEMO-0002", "DEMO-0003"}));
            EXPECT_EQ(ids({{kPriority, QJsonArray{1, 4}}, {QStringLiteral("mode"), m}}),
                      (QStringList{"DEMO-0001", "DEMO-0004"}));
        }
        EXPECT_EQ(ids({{kPriority, QJsonArray{1, 4}}, {QStringLiteral("kind"), QStringLiteral("doc")}}),
                  (QStringList{"DEMO-0004"}));
        const QJsonObject r = p.query({{kPriority, 3}});
        EXPECT_EQ(r.value(kPriority).toArray(), (QJsonArray{3})) << dump(r);
        EXPECT_EQ(r.value(QStringLiteral("priority_filtered_out")).toInt(), 2);
        EXPECT_FALSE(p.row(QStringLiteral("DEMO-0002")).contains(kPriority));
        for (const QJsonValue &bad : {QJsonValue(0), QJsonValue(QStringLiteral("1")),
                                      QJsonValue(QJsonArray()), QJsonValue(QJsonArray{2, 6})})
            EXPECT_EQ(codeOf(p.query({{kPriority, bad}})), QStringLiteral("bad_args"));
    }
}

TEST(RoadmapPriority, Inv7ImportFillsTheColumnFromTheTrailerRun) {
    constexpr const char *kItem =
        "- \xF0\x9F\x93\x8B [DEMO-0001] **One.** Prose.\n  Layman: A.\n  Kind: fix.\n"
        "  Priority: 2 \xE2\x80\x94 often met.\n  Lanes: a.\n";
    const Project p(true, kItem);
    auto w = p.stored("DEMO-0001");
    ASSERT_TRUE(w);
    EXPECT_EQ(w->priority, std::optional<int>(2));
    EXPECT_EQ(w->extras.value(kReason).toString(), QStringLiteral("often met"));
    EXPECT_FALSE(w->body.contains(QStringLiteral("Priority:"))) << w->body.toStdString();

    // The render's own line reads back as the same value.
    ASSERT_TRUE(okOf(p.amend("DEMO-0001", 1, {{kReason, QStringLiteral("data loss")}})));
    ASSERT_TRUE(ants_test::migrateDefaultStore(p.dir.path()));
    w = p.stored("DEMO-0001");
    ASSERT_TRUE(w);
    EXPECT_EQ(w->priority, std::optional<int>(1));
    EXPECT_EQ(w->extras.value(kReason).toString(), QStringLiteral("data loss"));
    EXPECT_FALSE(w->body.contains(QStringLiteral("Priority:"))) << w->body.toStdString();
    ASSERT_TRUE(okOf(p.append({})));
    const QString rendered = p.text();
    EXPECT_EQ(countOf(rendered, "Priority: 1 — data loss."), 1) << rendered.toStdString();

    // A hand edit of the file reaches the column; a file without the line does
    // not clear it.
    p.write(QStringLiteral("ROADMAP.md"),
            QString(rendered).replace(QStringLiteral("Priority: 1 — data loss."),
                                      QStringLiteral("Priority: 5.")).toUtf8());
    ASSERT_TRUE(ants_test::migrateDefaultStore(p.dir.path()));
    w = p.stored("DEMO-0001");
    ASSERT_TRUE(w);
    EXPECT_EQ(w->priority, std::optional<int>(5));
    EXPECT_FALSE(w->extras.contains(kReason));
    p.write(QStringLiteral("ROADMAP.md"),
            QString(rendered).remove(QStringLiteral("  Priority: 1 — data loss.\n")).toUtf8());
    ASSERT_TRUE(ants_test::migrateDefaultStore(p.dir.path()));
    w = p.stored("DEMO-0001");
    ASSERT_TRUE(w);
    EXPECT_EQ(w->priority, std::optional<int>(5));
}

TEST(RoadmapPriority, Inv8AStoredBodyLineStaysWhereItIs) {
    const Project p(true, kLegacyItem);
    const auto before = p.stored("DEMO-0008");
    ASSERT_TRUE(before);
    EXPECT_FALSE(before->priority.has_value());
    ASSERT_TRUE(ants_test::migrateDefaultStore(p.dir.path()));
    ASSERT_TRUE(okOf(p.append({})));
    EXPECT_EQ(countOf(p.text(), "Priority: 4 — rarely met."), 1) << p.text().toStdString();
    ASSERT_TRUE(ants_test::migrateDefaultStore(p.dir.path()));
    const auto after = p.stored("DEMO-0008");
    ASSERT_TRUE(after);
    // The file shows the body's own Layman label bold (ANTS-4685), and the
    // import takes it as written; nothing else moved.
    EXPECT_EQ(QString(after->body).replace(QStringLiteral("**Layman:**"),
                                           QStringLiteral("Layman:")),
              before->body);
    EXPECT_FALSE(after->priority.has_value());
}

TEST(RoadmapPriority, Inv9ABodyEditMovesASetPriority) {
    const Project p(true, "- \xF0\x9F\x93\x8B [DEMO-0001] **One.** Some prose.\n"
                          "  Layman: A.\n  Kind: fix.\n  Priority: 2.\n");
    const auto edit = [&](const char *from, const char *to) {
        const QJsonObject out = p.send("amend_body", {
            {QStringLiteral("id"), QStringLiteral("DEMO-0001")},
            {QStringLiteral("old_text"), QString::fromUtf8(from)},
            {QStringLiteral("new_text"), QString::fromUtf8(to)}});
        EXPECT_TRUE(okOf(out)) << dump(out);
        return p.row(QStringLiteral("DEMO-0001")).value(kPriority).toInt();
    };
    EXPECT_EQ(edit("Some prose.", "Other prose."), 2);
    EXPECT_EQ(edit("Other prose.", "Other prose.\nPriority: 5.\nMore."), 5);
    EXPECT_EQ(countOf(p.text(), "Priority:"), 1) << p.text().toStdString();
}

TEST(RoadmapPriority, Inv10PassHeadings) {
    constexpr const char *kPasses =
        "# Demo\n\n## Work\n\n#### Pass 1.1 First\n- **Status**: todo\nProse.\n\n"
        "#### Pass 1.2 Second\n- **Status**: todo\nProse.\n";
    for (const bool migrated : {false, true}) {
        Project p(false);
        p.write(QStringLiteral("ROADMAP.md"),
                QByteArray(kPasses).replace("# Demo\n", "# Demo\n\n" + QByteArray("Preamble prose. ").repeated(80) + "\n"));
        if (migrated) {
            ASSERT_TRUE(ants_test::migrateDefaultStore(p.dir.path()));
        }
        QJsonObject out = p.append({{QStringLiteral("pass"), QStringLiteral("1.3")},
                                    {kPriority, 2}, {kReason, QStringLiteral("often met")}});
        ASSERT_TRUE(okOf(out)) << dump(out);
        EXPECT_EQ(countOf(p.text(), "Priority: 2 — often met."), 1) << p.text().toStdString();
        EXPECT_EQ(p.row(QStringLiteral("PASS-1-3")).value(kPriority).toInt(), 2);
        if (!migrated) continue;
        out = p.amend("PASS-1-3", 1);
        ASSERT_TRUE(okOf(out)) << dump(out);
        EXPECT_EQ(countOf(p.text(), "Priority: 1."), 1) << p.text().toStdString();
        EXPECT_EQ(countOf(p.text(), "Priority:"), 1) << p.text().toStdString();
        ASSERT_TRUE(okOf(p.amend("PASS-1-3", QJsonValue::Null)));
        EXPECT_EQ(countOf(p.text(), "Priority:"), 0) << p.text().toStdString();
    }
}

TEST(RoadmapPriority, Inv12ImportKeepsWhatItDidNotReadAsAPriority) {
    const char *const kItems[] = {
        // After the headline, so not a line of its own.
        "- \xF0\x9F\x93\x8B [DEMO-0001] **Fix it.** Priority: 2 \xE2\x80\x94 data loss.\n",
        "- \xF0\x9F\x93\x8B [DEMO-0001] **Fix it.** Priority: 2 \xE2\x80\x94 data loss.\n"
        "  Layman: A.\n  Kind: fix.\n",
        // Inside a code span opened on the line above.
        "- \xF0\x9F\x93\x8B [DEMO-0001] **Fix it.** See `the line\n"
        "  Priority: 2 \xE2\x80\x94 data loss`\n"};
    for (const char *item : kItems) {
        const Project p(true, item);
        const auto w = p.stored("DEMO-0001");
        ASSERT_TRUE(w);
        EXPECT_TRUE(w->body.contains(QStringLiteral("Priority: 2 — data loss"))) << item;
        EXPECT_FALSE(w->priority.has_value()) << item;
        p.append({});
        EXPECT_EQ(countOf(p.text(), "Priority: 2 — data loss"), 1) << p.text().toStdString();
    }
}

TEST(RoadmapPriority, Inv13ALineThatRunsOnRefusesTheWrite) {
    const QString code = QStringLiteral("priority_line_runs_on");
    const char *const kBodies[] = {
        "Layman: A plain sentence.\nProse.\nPriority: 4 \xE2\x80\x94 rarely met,\nbecause nobody asks.",   // a wrapped reason
        "Layman: A plain sentence.\nPriority: 4.\nClosing prose."};   // would join the Layman
    for (const char *body : kBodies) {
        const QString text = QString::fromUtf8(body);
        const QByteArray item = "- \xF0\x9F\x93\x8B [DEMO-0008] **An item.**\n  "
            + QByteArray(body).replace("\n", "\n  ") + "\n";
        const Project p(true, item.constData());
        const QString before = p.text();
        for (const QJsonValue &value : {QJsonValue(1), QJsonValue(QJsonValue::Null)}) {
            const QJsonObject out = p.amend("DEMO-0008", value);
            EXPECT_EQ(codeOf(out), code) << dump(out);
        }
        const QJsonObject batch = p.send("amend_field_batch", {{QStringLiteral("amendments"),
            QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("DEMO-0008")},
                                   {QStringLiteral("field"), kPriority},
                                   {QStringLiteral("value"), 1}}}}});
        EXPECT_EQ(codeOf(batch), code) << dump(batch);
        EXPECT_EQ(p.text(), before);
        const auto w = p.stored("DEMO-0008");
        ASSERT_TRUE(w);
        EXPECT_FALSE(w->priority.has_value());

        for (const bool migrated : {false, true}) {
            const Project q(migrated);
            const QString untouched = q.text();
            const QJsonObject one = q.append({{kPriority, 1}, {QStringLiteral("body"), text}});
            EXPECT_EQ(codeOf(one), code) << dump(one);
            const QJsonObject many = q.send("append_batch", {
                {QStringLiteral("section"), QStringLiteral("work")},
                {QStringLiteral("bullets"), QJsonArray{Project::bullet(
                    "First.", {{kPriority, 1}, {QStringLiteral("body"), text}})}}});
            EXPECT_EQ(countOf(QString::fromStdString(dump(many)), "priority_line_runs_on"), 1)
                << dump(many);
            EXPECT_EQ(q.text(), untouched);
        }
    }
}

TEST(RoadmapPriority, Inv14PassBodyKeepsItsShape) {
    for (const char *tail : {"Prose.\n\n---\n", "Prose.\n---\n", "Prose.\n"}) {
        Project p(false);
        p.write(QStringLiteral("ROADMAP.md"),
                "# Demo\n\n" + QByteArray("Preamble prose. ").repeated(80)
                    + "\n\n## Work\n\n#### Pass 1.1 First\n- **Status**: todo\n" + tail
                    + "\n#### Pass 1.2 Second\n- **Status**: todo\nProse.\n");
        ASSERT_TRUE(ants_test::migrateDefaultStore(p.dir.path()));
        const auto body = [&] {
            const auto w = p.stored("PASS-1-1");
            return w ? w->body : QString();
        };
        const QString original = body();
        ASSERT_TRUE(okOf(p.amend("PASS-1-1", 2)));
        const QString once = body();
        EXPECT_EQ(countOf(once, "Priority: 2."), 1) << once.toStdString();
        ASSERT_TRUE(okOf(p.amend("PASS-1-1", 2)));
        EXPECT_EQ(body(), once);
        ASSERT_TRUE(okOf(p.amend("PASS-1-1", 1)));
        EXPECT_EQ(body(), QString(once).replace(QStringLiteral("Priority: 2."),
                                                QStringLiteral("Priority: 1.")));
        ASSERT_TRUE(okOf(p.amend("PASS-1-1", QJsonValue::Null)));
        EXPECT_EQ(body().trimmed(), original.trimmed());
    }
}

// ANTS-8083 — a priority write to an item that is gone says why.
TEST(RoadmapPriority, Ants8083MissingItemSaysSo) {
    Project p(true);
    RoadmapStore store(RoadmapStore::defaultPath());
    ASSERT_TRUE(store.open());
    QString err;
    EXPECT_FALSE(store.setItemPriority(999999, {2, QString()}, QStringLiteral("asserted"), &err));
    EXPECT_FALSE(err.isEmpty());
}
