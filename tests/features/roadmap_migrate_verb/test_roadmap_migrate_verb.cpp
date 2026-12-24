// Feature-conformance test for ANTS-3855 — the `roadmap_migrate` verb.
// Contract: tests/features/roadmap_migrate_verb/spec.md, which points at
// docs/specs/ANTS-3855-roadmap-migrate-verb.md.
//
// Every behavioural invariant drives RoadmapMigrateVerb::run(storePath, req)
// directly, with `storePath` inside a QTemporaryDir. The registered handler is
// not driven by any test — its whole remaining job is to resolve
// RoadmapStore::defaultPath(), which is the developer's REAL store, and INV-2's
// source-grep leg covers that one line instead.
//
// INV-1 and INV-2(b) are source greps and run in-process against ANTS_SRC_DIR:
// shelling out to `rg` would make them pass vacuously wherever it is absent,
// and it is not a declared build or test dependency.

#include <gtest/gtest.h>

#include "../../_support/srcgrep.h"
#include "roadmapmigrateverb.h"
#include "roadmaprender.h"
#include "roadmapparse.h"
#include "roadmapsource.h"
#include "roadmapstore.h"
#include "../../_support/roadmapstoreaccess.h"
#include "../../_support/scoped_umask.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSqlError>
#include <QSqlQuery>
#include <QString>
#include <QStringList>
#include "../../_support/xdg_guard.h"

#include <QTemporaryDir>

#include <sys/stat.h>

#include <memory>
#include <utility>

#ifndef ANTS_SRC_DIR
#  error "ANTS_SRC_DIR compile definition required"
#endif

namespace {

// ------------------------------------------------------------ source greps --

// Every .h/.cpp under the source tree.
QStringList sourceFiles() {
    QStringList out;
    QDirIterator it(QStringLiteral(ANTS_SRC_DIR),
                    {QStringLiteral("*.h"), QStringLiteral("*.cpp")},
                    QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext())
        out.append(it.next());
    out.sort();
    return out;
}

// Which files contain a CODE line matching `rx`.
//
// A line whose first NON-WHITESPACE characters are `//` is skipped. Not "the
// line begins with //": the two surviving mentions of these entry points are
// INDENTED member comments in src/roadmapstore.h and src/roadmapmigrate.h, so a
// column-0 rule would red against correct code. The spec's own `grep -v ': *//'`
// tolerates the indent for the same reason.
QStringList filesWithCodeMatch(const QRegularExpression &rx) {
    QStringList hits;
    const QStringList files = sourceFiles();
    for (const QString &path : files) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
        for (const QString &line : lines) {
            if (line.trimmed().startsWith(QStringLiteral("//")))
                continue;
            if (rx.match(line).hasMatch()) {
                hits.append(QFileInfo(path).fileName());
                break;
            }
        }
    }
    return hits;
}

QRegularExpression callShape(const QString &qualifiedName) {
    return QRegularExpression(QRegularExpression::escape(qualifiedName)
                              + QStringLiteral("\\s*\\("));
}

// ---------------------------------------------------------------- fixtures --

bool writeFile(const QString &path, const QByteArray &text) {
    QDir().mkpath(QFileInfo(path).path());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return f.write(text) == text.size();
}

QString readAll(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromUtf8(f.readAll());
}

// § 2.3's precondition: run() takes an ALREADY-canonical root, because that is
// the form registerProject() stores and readProjectByRoot() looks up by. A
// QTemporaryDir under a symlinked /tmp would otherwise make every re-run look
// like a new project and INV-7 would fail for a reason that is not the rule.
QString makeProjectRoot(const QTemporaryDir &dir, const QString &leaf,
                        const QByteArray &roadmap) {
    const QString root = dir.filePath(leaf);
    if (!writeFile(root + QStringLiteral("/ROADMAP.md"), roadmap))
        return QString();
    return QFileInfo(root).canonicalFilePath();
}

// A minimal well-formed ants-v1 roadmap. `headline` is a parameter so INV-5 can
// edit one field between two runs.
QByteArray demoRoadmap(const QString &headline = QStringLiteral("An open item.")) {
    QByteArray md =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo — Roadmap\n"
        "\n"
        "## Work\n"
        "\n"
        "- \xF0\x9F\x93\x8B [DEMO-0001] **";
    md += headline.toUtf8();
    md +=
        "**\n"
        "  Layman: A thing.\n"
        "  Kind: implement.\n"
        "  Source: test.\n";
    return md;
}

RoadmapMigrateVerb::Request request(const QString &root,
                                    const QString &slug = QStringLiteral("demo"),
                                    const QString &name = QStringLiteral("Demo")) {
    RoadmapMigrateVerb::Request r;
    r.projectRoot = root;
    r.projectName = name;
    r.exportSlug  = slug;
    r.changedAt   = QStringLiteral("2026-08-06T10:00:00Z");
    return r;
}

// ------------------------------------------------------------- inspection ---

// NEVER default-construct RoadmapStore: it resolves defaultPath() — the
// developer's REAL store under XDG_DATA_HOME — so every case here would read
// and write into it.
std::unique_ptr<RoadmapStore> openStore(const QString &path,
                                        RoadmapStore::Access access) {
    auto store = std::make_unique<RoadmapStore>(
        path, RoadmapStore::kDefaultHistoryCapBytes, access);
    QString err;
    if (!store->open(&err)) {
        ADD_FAILURE() << "store open: " << err.toStdString();
        return nullptr;
    }
    return store;
}

const QStringList &rowTables() {
    static const QStringList kTables = {
        QStringLiteral("project"), QStringLiteral("section"),
        QStringLiteral("item"), QStringLiteral("element"),
        QStringLiteral("history"),
    };
    return kTables;
}

// run() owns its connection for the duration of the call and hands back only a
// QJsonObject, so a clause that inspects rows opens its OWN Interactive store at
// the same path AFTER run() returns.
QList<int> rowCounts(const QString &storePath) {
    QList<int> counts;
    auto store = openStore(storePath, RoadmapStore::Access::Interactive);
    if (!store)
        return counts;
    for (const QString &table : rowTables()) {
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        if (!q.exec(QStringLiteral("SELECT COUNT(*) FROM %1").arg(table)) || !q.next()) {
            ADD_FAILURE() << "count " << table.toStdString() << ": "
                          << q.lastError().text().toStdString();
            return {};
        }
        counts.append(q.value(0).toInt());
    }
    return counts;
}

QString describeCounts(const QList<int> &counts) {
    QStringList parts;
    for (int i = 0; i < counts.size() && i < rowTables().size(); ++i)
        parts.append(QStringLiteral("%1=%2").arg(rowTables().at(i)).arg(counts.at(i)));
    return parts.join(QStringLiteral(" "));
}

// The count fields the envelope carries, in a stable order, for INV-3's dry-run
// vs. real-run comparison.
QStringList countFields() {
    return {
        QStringLiteral("items_inserted"),  QStringLiteral("items_updated"),
        // ANTS-4065 § 2.6's governed-column counter. Listed here so INV-3's
        // dry-run/real-run parity covers it: a counter that agreed only on the
        // real run would make the dry run's report a different report.
        QStringLiteral("items_updated_governed"),
        QStringLiteral("items_unchanged"), QStringLiteral("items_orphaned"),
        QStringLiteral("ids_allocated"),   QStringLiteral("sections_written"),
        // ANTS-4490 — sections_written's partner. `0 written` alone is
        // illegible: it is INV-7's proof of idempotence and reads as a counter
        // that never moved.
        QStringLiteral("sections_unchanged"),
        QStringLiteral("elements_written"), QStringLiteral("elements_unchanged"),
        QStringLiteral("history_rows"),
    };
}

// RAII, per the project's test-env convention. Without it INV-9 passes
// vacuously on any machine or CI runner already running `umask 077`: the file
// would be 0600 whether or not setOwnerOnlyPerms() ran, and the rule under test
// would not be the rule making the fixture pass.
using ants_test::ScopedUmask;

}  // namespace

// ---------------------------------------------------------------- INV-1 -----
//
// A non-test translation unit calls all three migration entry points, and only
// the verb's TU does. Until ANTS-3855 the whole migration engine was shipped and
// unreachable: every invoker lived under tests/features/.

TEST(RoadmapMigrateVerb, Inv1SingleProductionCallSite) {
    const QStringList entryPoints = {
        QStringLiteral("RoadmapMigrate::findRoadmaps"),
        QStringLiteral("RoadmapMigrate::planFrom"),
        QStringLiteral("RoadmapMigrateLoad::load"),
    };
    // The SEAM's TU, not the handler's. The two are separate objects on
    // purpose (see roadmapmigrateverb.h): a static archive is pulled in at
    // object granularity, so a seam sharing an object with
    // RemoteControl::cmdRoadmapMigrate could not be linked into test_core at
    // all — which is where every behavioural leg below runs.
    const QString verbTu = QStringLiteral("roadmapmigrateverb.cpp");

    for (const QString &entry : entryPoints) {
        const QStringList hits = filesWithCodeMatch(callShape(entry));
        EXPECT_EQ(hits, QStringList{verbTu})
            << entry.toStdString() << " must be called from " << verbTu.toStdString()
            << " and from nowhere else under src/; got ["
            << hits.join(QStringLiteral(", ")).toStdString() << "]";
    }

    // The unqualified spellings. Before a trailing comment only, and only the
    // defining TUs may hold them.
    const auto unqualified = [](const char *name) {
        return QRegularExpression(QStringLiteral("^(?:(?!//).)*(?<![\\w.>:])%1\\s*\\(")
                                      .arg(QLatin1String(name)));
    };
    for (const char *name : {"findRoadmaps", "planFrom"}) {
        EXPECT_EQ(filesWithCodeMatch(unqualified(name)),
                  (QStringList{QStringLiteral("roadmapmigrate.cpp"),
                               QStringLiteral("roadmapmigrate.h")}))
            << name << " is called unqualified outside its own TU";
    }
    // `load` is too common a word to match bare, so what would let it be
    // written bare is banned instead.
    const QRegularExpression opensLoad(QStringLiteral(
        "^(?:(?!//).)*\\b(?:using\\s+namespace\\s+RoadmapMigrateLoad\\b"
        "|using\\s+RoadmapMigrateLoad::load\\b"
        "|namespace\\s+RoadmapMigrateLoad\\s*\\{)"));
    EXPECT_EQ(filesWithCodeMatch(opensLoad),
              (QStringList{QStringLiteral("roadmapmigrateload.cpp"),
                           QStringLiteral("roadmapmigrateload.h")}))
        << "RoadmapMigrateLoad::load could be called unqualified";
}

// ------------------------------------------------------------- INV-2(b) -----
//
// run() migrates on a connection it opened itself and cannot reach the
// process-owned Access::Interactive one. The signature is what enforces that,
// so the grep asserts the signature — and that no code line in either file of
// the verb reaches for RemoteControl's shared store. § 2.2's prose says exactly
// that in words, which is the kind of rationale the TU would carry as a comment,
// so the comment-skipping rule above is load-bearing here too.

TEST(RoadmapMigrateVerb, Inv2bOwnBulkConnectionBySignature) {
    const QString dir = QStringLiteral(ANTS_SRC_DIR);
    const QString headerPath  = dir + QStringLiteral("/roadmapmigrateverb.h");
    const QString seamPath    = dir + QStringLiteral("/roadmapmigrateverb.cpp");
    const QString handlerPath = dir + QStringLiteral("/remotecontrol_roadmap_migrate.cpp");

    const auto codeLines = [](const QString &path) -> QStringList {
        QStringList out;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            ADD_FAILURE() << "cannot read " << path.toStdString();
            return out;
        }
        const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
        for (const QString &line : lines) {
            if (line.trimmed().startsWith(QStringLiteral("//")))
                continue;
            out.append(line);
        }
        return out;
    };

    const QStringList header  = codeLines(headerPath);
    const QStringList seam    = codeLines(seamPath);
    const QStringList handler = codeLines(handlerPath);
    ASSERT_FALSE(header.isEmpty());
    ASSERT_FALSE(seam.isEmpty());
    ASSERT_FALSE(handler.isEmpty());

    for (const QString &line : header + seam + handler) {
        EXPECT_FALSE(line.contains(QStringLiteral("roadmapStoreOrNull")))
            << "the verb must open its own Access::Bulk store, never the "
               "process-owned Interactive one: " << line.trimmed().toStdString();
    }

    // The declared signature takes a path, not an already-open store. A
    // `RoadmapStore &` parameter would let the process-owned connection in
    // through the front door and make the rule above unenforceable.
    const QString headerText = header.join(QLatin1Char('\n'));
    EXPECT_TRUE(headerText.contains(
        QRegularExpression(QStringLiteral(
            R"(QJsonObject\s+run\s*\(\s*const\s+QString\s*&\s*storePath\s*,)"))))
        << "run() must declare a `const QString &storePath` first parameter";
    // Scoped to run()'s OWN parameter list, not to the whole header.
    //
    // ANTS-4491 added `loadInOpenTransaction(RoadmapStore &, ...)` to this
    // header — deliberately, because a dialect convert must run its load inside
    // a transaction commitAndRender() already opened, and RoadmapStore::begin()
    // refuses to nest. A header-wide ban flagged that as a breach of a rule it
    // does not breach: run() still takes `const QString &storePath` and still
    // cannot be handed the process-owned connection, which is what INV-2(b)
    // says in its own failure message.
    //
    // The narrower guard is not weaker for the rule it states. The
    // process-owned connection is Interactive, and the borrowing entry point
    // refuses anything but Access::Bulk (ANTS-3765 INV-12) — so the front door
    // this rule guards stays shut by the same check, not by the type's absence.
    const QRegularExpression runDecl(
        QStringLiteral(R"(QJsonObject\s+run\s*\(([^)]*)\))"));
    const auto runMatch = runDecl.match(headerText);
    ASSERT_TRUE(runMatch.hasMatch()) << "run() must be declared in the header";
    EXPECT_FALSE(runMatch.captured(1).contains(QStringLiteral("RoadmapStore")))
        << "run() must not take an open store";
}

// ANTS-6649 row 1346 — the convert's seam names a discovery failure by the
// canonical code run() refuses with (§ 2.5's mapping), not findRoadmaps()' own.
TEST(RoadmapMigrateVerb, Ants6649InTransactionLoadMapsTheDiscoveryCode) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = dir.filePath(QStringLiteral("empty"));
    ASSERT_TRUE(QDir().mkpath(root));
    auto store = openStore(dir.filePath(QStringLiteral("store.sqlite")),
                           RoadmapStore::Access::Bulk);
    ASSERT_TRUE(store);

    const QJsonObject viaRun = RoadmapMigrateVerb::run(
        dir.filePath(QStringLiteral("store.sqlite")), request(root));
    ASSERT_EQ(viaRun.value(QStringLiteral("code")).toString(), QStringLiteral("no_roadmap"));

    const auto loaded = RoadmapMigrateVerb::loadInOpenTransaction(
        *store, root, QStringLiteral("Demo"), QStringLiteral("demo"),
        QStringLiteral("2026-08-06T10:00:00Z"), 10);
    EXPECT_FALSE(loaded.ok);
    EXPECT_TRUE(loaded.error.startsWith(QLatin1String("no_roadmap:")))
        << loaded.error.toStdString();
}

// ------------------------------------------------------------- INV-2(a) -----
//
// ok:true alone would also pass for a *Bulk* process-owned connection, which is
// why (b) exists — but it does separate the two live possibilities that matter
// here: RoadmapMigrateLoad::load() refuses an Interactive connection outright
// (ANTS-3765 INV-12), so a verb that reused the process-owned store could not
// return ok:true at all.

TEST(RoadmapMigrateVerb, Inv2aMigratesOnItsOwnBulkStore) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());

    const QJsonObject env =
        RoadmapMigrateVerb::run(dir.filePath(QStringLiteral("store.sqlite")),
                                request(root));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_GT(env.value(QStringLiteral("project_id")).toInt(), 0);
    EXPECT_EQ(env.value(QStringLiteral("items_inserted")).toInt(), 1);
}

// ---------------------------------------------------------------- INV-3 -----

TEST(RoadmapMigrateVerb, Inv3DryRunCommitsNothingAndPreviewsTruly) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    auto req = request(root);
    req.dryRun = true;
    const QJsonObject dry = RoadmapMigrateVerb::run(storePath, req);
    ASSERT_TRUE(dry.value(QStringLiteral("ok")).toBool())
        << dry.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_TRUE(dry.value(QStringLiteral("dry_run")).toBool());

    // § 2.3.1 — the dry run legitimately CREATES the store, because its counts
    // are a diff against what the store already holds and a throwaway store
    // would report every item as an insert on an already-migrated project. What
    // it may create is an empty SCHEMA, which is why this asserts rows.
    const QList<int> afterDry = rowCounts(storePath);
    ASSERT_EQ(afterDry.size(), rowTables().size());
    for (int i = 0; i < afterDry.size(); ++i) {
        EXPECT_EQ(afterDry.at(i), 0)
            << "dry_run committed " << rowTables().at(i).toStdString() << " rows";
    }

    // 0 means ONE thing: this root has no project row yet. That is the truthful
    // answer here, and a provisional rowid a later real run need not reuse is
    // worse than no id, because it looks durable.
    EXPECT_EQ(dry.value(QStringLiteral("project_id")).toInt(), 0);

    req.dryRun = false;
    const QJsonObject real = RoadmapMigrateVerb::run(storePath, req);
    ASSERT_TRUE(real.value(QStringLiteral("ok")).toBool())
        << real.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_FALSE(real.value(QStringLiteral("dry_run")).toBool());
    EXPECT_GT(real.value(QStringLiteral("project_id")).toInt(), 0);

    for (const QString &field : countFields()) {
        EXPECT_EQ(dry.value(field).toInt(), real.value(field).toInt())
            << "the preview and the real run disagree on " << field.toStdString();
    }

    // sources[].path is relative to the root the caller supplied, on both.
    for (const QJsonObject &env : {dry, real}) {
        const QJsonArray sources = env.value(QStringLiteral("sources")).toArray();
        EXPECT_EQ(sources.size(), 1);   // non-fatal: the third run still runs
        EXPECT_EQ(sources.at(0).toObject().value(QStringLiteral("path")).toString(),
                  QStringLiteral("ROADMAP.md"));
        EXPECT_EQ(sources.at(0).toObject().value(QStringLiteral("format")).toString(),
                  QStringLiteral("ants-v1"));
    }

    // ANTS-4478, the third run: a dry run over an ALREADY-MIGRATED root reports
    // the real id. Three projects reported `project_id: 0` here, beside counts
    // that could only have been diffed against that project's real rows — so
    // the envelope proved the lookup had succeeded while the id said it had
    // not. The pre-amendment code fails this leg and passes the other two.
    auto again = request(root);
    again.dryRun = true;
    const QJsonObject dryAgain = RoadmapMigrateVerb::run(storePath, again);
    ASSERT_TRUE(dryAgain.value(QStringLiteral("ok")).toBool())
        << dryAgain.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(dryAgain.value(QStringLiteral("project_id")).toInt(),
              real.value(QStringLiteral("project_id")).toInt())
        << "a preview of an already-migrated project must name its real id: a "
           "caller scripting \"migrate only if not already present\" reads "
           "project_id > 0 as \"already migrated\"";
}

// ANTS-4479 / ANTS-4490 — INV-3's fourth run. The three runs above are all over
// a store with no prior rows or an unchanged root, so `items_updated` is 0 and
// `updated_items` is [] on both sides of every comparison there — and two empty
// arrays agreeing is not evidence. This pair is the only one in which either
// value is non-empty, and an implementation collecting them on the committed
// path alone passes every other leg. INV-5's pattern, for INV-5's reason.

TEST(RoadmapMigrateVerb, Inv3DryRunPreviewsAnEditedReRunTruly) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"),
                          demoRoadmap(QStringLiteral("An edited item."))));

    auto req = request(root);
    req.changedAt = QStringLiteral("2026-08-06T11:00:00Z");
    req.dryRun    = true;
    const QJsonObject dry = RoadmapMigrateVerb::run(storePath, req);
    ASSERT_TRUE(dry.value(QStringLiteral("ok")).toBool())
        << dry.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_EQ(dry.value(QStringLiteral("items_updated")).toInt(), 1)
        << "the fixture edited nothing, so this case measures nothing";

    req.dryRun = false;
    const QJsonObject real = RoadmapMigrateVerb::run(storePath, req);
    ASSERT_TRUE(real.value(QStringLiteral("ok")).toBool())
        << real.value(QStringLiteral("error")).toString().toStdString();

    for (const QString &field : countFields()) {
        EXPECT_EQ(dry.value(field).toInt(), real.value(field).toInt())
            << "the preview and the real run disagree on " << field.toStdString();
    }
    EXPECT_EQ(dry.value(QStringLiteral("updated_items")).toArray(),
              real.value(QStringLiteral("updated_items")).toArray())
        << "the preview named different items from the run it previews";
    EXPECT_FALSE(dry.value(QStringLiteral("updated_items")).toArray().isEmpty())
        << "both are empty, so their equality is not evidence";
}

// ---------------------------------------------------------------- INV-4 -----
//
// Stated as "unchanged", not "zero", because two of § 2.5's refusals REQUIRE
// rows to already exist: a re-run that changes this root's slug or name, and a
// slug owned by a different root, all presuppose a `project` row. Against those,
// a zero-count assertion is false for a correct implementation.

TEST(RoadmapMigrateVerb, Inv4NoRefusalTouchesARow) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString other = makeProjectRoot(dir, QStringLiteral("other"), demoRoadmap());
    ASSERT_FALSE(other.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());
    const QList<int> before = rowCounts(storePath);
    ASSERT_EQ(before.size(), rowTables().size());

    // An empty directory: findRoadmaps() finds nothing under it.
    const QString bare = dir.filePath(QStringLiteral("bare"));
    ASSERT_TRUE(QDir().mkpath(bare));

    struct Case {
        const char *what;
        const char *code;
        RoadmapMigrateVerb::Request req;
    };

    auto named = [&](const QString &slug, const QString &name) {
        return request(root, slug, name);
    };

    QList<Case> cases;
    cases.append({"empty project_name", "bad_args", named(QStringLiteral("demo"),
                                                          QStringLiteral("   "))});
    cases.append({"invalid export_slug", "bad_args",
                  named(QStringLiteral("Ants_Terminal"), QStringLiteral("Demo"))});
    cases.append({"no roadmap under the root", "no_roadmap",
                  request(QFileInfo(bare).canonicalFilePath())});
    cases.append({"the slug belongs to a different root", "slug_collision",
                  request(other, QStringLiteral("demo"))});
    cases.append({"a re-run changing this root's slug", "slug_collision",
                  named(QStringLiteral("renamed"), QStringLiteral("Demo"))});
    cases.append({"a re-run changing this root's project_name", "bad_args",
                  named(QStringLiteral("demo"), QStringLiteral("Renamed"))});

    // Step 8: load() validates `changedAt` BEFORE opening its transaction —
    // history.changed_at CHECKs the exact ISO-Z shape — so a malformed stamp
    // refuses and writes nothing. This is the one refusal that reaches load().
    {
        auto malformed = request(root);
        malformed.changedAt = QStringLiteral("not-a-timestamp");
        cases.append({"a malformed changed_at", "migrate_failed", malformed});
    }

    for (const Case &c : cases) {
        const QJsonObject env = RoadmapMigrateVerb::run(storePath, c.req);
        EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool()) << c.what;
        EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
                  QString::fromLatin1(c.code)) << c.what;
        EXPECT_FALSE(env.value(QStringLiteral("error")).toString().isEmpty())
            << c.what << ": a refusal must carry its reason";

        const QList<int> after = rowCounts(storePath);
        EXPECT_EQ(after, before)
            << c.what << " changed the store: before [" << describeCounts(before).toStdString()
            << "] after [" << describeCounts(after).toStdString() << "]";
    }

    // ANTS-4893 — a re-run refusal must carry the registration as FIELDS.
    // This verb's description names the dry run as the read-only route to "is
    // this project already migrated?", and both re-run guards fire BEFORE the
    // preview is built: on any project whose stored slug was not derived from
    // its leaf directory, that question came back as a refusal with every
    // requested field in fields_unmatched. Passing the slug is no workaround —
    // a caller asking whether a project is migrated does not yet know it.
    //
    // The refusal STAYS. A dry run reaching a different verdict from the real
    // call is what a preview must never do; the fix is to make the refusal
    // answerable.
    {
        const QJsonObject env = RoadmapMigrateVerb::run(
            storePath, named(QStringLiteral("renamed"), QStringLiteral("Demo")));
        EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
                  QStringLiteral("slug_collision"));
        EXPECT_GT(env.value(QStringLiteral("project_id")).toInt(), 0)
            << "the refusal names the project in prose and nowhere a caller "
               "can branch on";
        EXPECT_TRUE(env.value(QStringLiteral("store_backed")).toBool());
        EXPECT_EQ(env.value(QStringLiteral("stored_export_slug")).toString(),
                  QStringLiteral("demo"))
            << "the stored slug is the one thing the caller needs and could "
               "only read out of the message";
        EXPECT_EQ(env.value(QStringLiteral("stored_project_name")).toString(),
                  QStringLiteral("Demo"));
    }

    // Step 5, against a path that is a DIRECTORY, so open() cannot succeed. It
    // is a different store by construction, so it cannot touch the one above —
    // the assertion here is the refusal code.
    {
        const QString asDir = dir.filePath(QStringLiteral("store-dir"));
        ASSERT_TRUE(QDir().mkpath(asDir));
        const QJsonObject env = RoadmapMigrateVerb::run(asDir, request(root));
        EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool());
        EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
                  QStringLiteral("store_failed"));
    }
}

// ---------------------------------------------------------------- INV-5 -----

TEST(RoadmapMigrateVerb, Inv5OneStampPerCall) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());

    // The fixture must be a re-run over an EDITED source, not a first load:
    // Loader::recordHistory() is reached only from the field-update path, so a
    // first-ever migration into an empty store inserts items and appends no
    // `history` row at all — against which a COUNT(DISTINCT changed_at) guard
    // would pass or red for a reason unrelated to the one-stamp rule.
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"),
                          demoRoadmap(QStringLiteral("An edited open item."))));

    auto second = request(root);
    second.changedAt = QStringLiteral("2026-08-06T11:22:33Z");
    const QJsonObject env = RoadmapMigrateVerb::run(storePath, second);
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();

    EXPECT_EQ(env.value(QStringLiteral("changed_at")).toString(), second.changedAt);
    EXPECT_TRUE(QRegularExpression(
                    QStringLiteral(R"(^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$)"))
                    .match(env.value(QStringLiteral("changed_at")).toString())
                    .hasMatch())
        << "changed_at must be the shape history.changed_at CHECKs";
    ASSERT_GT(env.value(QStringLiteral("history_rows")).toInt(), 0)
        << "the edited re-run wrote no history, so the guard below is vacuous";

    auto store = openStore(storePath, RoadmapStore::Access::Interactive);
    ASSERT_NE(store, nullptr);
    QSqlQuery q(RoadmapStoreTestAccess::db(*store));
    ASSERT_TRUE(q.exec(QStringLiteral(
        "SELECT COUNT(DISTINCT changed_at) FROM history WHERE changed_at = '%1'")
                           .arg(second.changedAt)));
    ASSERT_TRUE(q.next());
    EXPECT_EQ(q.value(0).toInt(), 1);

    QSqlQuery all(RoadmapStoreTestAccess::db(*store));
    ASSERT_TRUE(all.exec(QStringLiteral("SELECT COUNT(DISTINCT changed_at) FROM history")));
    ASSERT_TRUE(all.next());
    EXPECT_EQ(all.value(0).toInt(), 1)
        << "one call stamps once; a handler stamping per row would show more";
}

// ---------------------------------------------------------------- INV-6 -----
//
// File existence IS the right observable here, and only here: these two refuse
// at steps 1-2, before anything opens a store, so asserting no file appeared is
// what proves nothing was opened. Every other refusal follows store.open(),
// which legitimately creates the file (§ 2.3.1) — which is why INV-4 is stated
// at row level instead.

TEST(RoadmapMigrateVerb, Inv6ArgumentRefusalsOpenNoStore) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());

    struct Leg { const char *what; QString slug, name, storeLeaf; };
    const QList<Leg> legs = {
        {"a caller-supplied export_slug is validated verbatim, never slugified",
         QStringLiteral("Ants_Terminal"), QStringLiteral("Demo"),
         QStringLiteral("slug-store.sqlite")},
        {"an all-whitespace project_name identifies nothing",
         QStringLiteral("demo"), QStringLiteral("   "),
         QStringLiteral("name-store.sqlite")},
    };

    for (const Leg &leg : legs) {
        // A path the TEST controls, so the leg is satisfiable on a machine
        // whose real store already exists.
        const QString storePath = dir.filePath(leg.storeLeaf);
        ASSERT_FALSE(QFile::exists(storePath));

        const QJsonObject env =
            RoadmapMigrateVerb::run(storePath, request(root, leg.slug, leg.name));
        EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool()) << leg.what;
        EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
                  QStringLiteral("bad_args")) << leg.what;
        EXPECT_FALSE(QFile::exists(storePath))
            << leg.what << ": an argument refusal must not open a store";
    }
}

// ---------------------------------------------------------------- INV-7 -----

TEST(RoadmapMigrateVerb, Inv7ReRunIsIdempotent) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    const QJsonObject first = RoadmapMigrateVerb::run(storePath, request(root));
    ASSERT_TRUE(first.value(QStringLiteral("ok")).toBool())
        << first.value(QStringLiteral("error")).toString().toStdString();

    const QJsonObject second = RoadmapMigrateVerb::run(storePath, request(root));
    ASSERT_TRUE(second.value(QStringLiteral("ok")).toBool())
        << second.value(QStringLiteral("error")).toString().toStdString();

    for (const QString &field : {QStringLiteral("items_inserted"),
                                 QStringLiteral("items_updated"),
                                 QStringLiteral("items_orphaned"),
                                 QStringLiteral("ids_allocated"),
                                 QStringLiteral("sections_written"),
                                 QStringLiteral("elements_written"),   // ANTS-7315
                                 QStringLiteral("history_rows")}) {
        EXPECT_EQ(second.value(field).toInt(), 0)
            << "an unchanged re-run reported " << field.toStdString();
    }
    EXPECT_EQ(second.value(QStringLiteral("items_unchanged")).toInt(), 1);
    EXPECT_EQ(second.value(QStringLiteral("project_id")).toInt(),
              first.value(QStringLiteral("project_id")).toInt());

    // ANTS-4490 — what makes `sections_written: 0` readable as idempotence
    // rather than as a counter that never moved. Vestige reported the 0 as a
    // bug in its own right; it was not one, it was unreadable.
    // Against the FIRST run's sections_written rather than a literal: the plan
    // carries a synthetic section for the content above the first heading as
    // well as `## Work`, so a hard-coded 1 asserts the fixture's shape instead
    // of the invariant. What is being pinned is that the two counters partition
    // the plan's sections — all written on the first run, all unchanged on the
    // second.
    EXPECT_EQ(second.value(QStringLiteral("sections_unchanged")).toInt(),
              first.value(QStringLiteral("sections_written")).toInt())
        << "an unchanged re-run must match every section the first run wrote";
    EXPECT_GT(first.value(QStringLiteral("sections_written")).toInt(), 0)
        << "the fixture planned no sections, so this leg measures nothing";
    // ANTS-7315 — the same partition for element rows.
    EXPECT_EQ(second.value(QStringLiteral("elements_unchanged")).toInt(),
              first.value(QStringLiteral("elements_written")).toInt())
        << "an unchanged re-run must leave every element the first run wrote";

    const QList<int> counts = rowCounts(storePath);
    ASSERT_EQ(counts.size(), rowTables().size());
    EXPECT_EQ(counts.at(0), 1) << "a re-run must not add a second project row";
}

// ---------------------------------------------------------------- INV-8 -----
//
// Scoped to what this fixture can falsify. The stronger property — that a
// RUNNING session's consumers pick the migration up with no restart — lives in
// RemoteControl::roadmapStoreOrNull()'s "absence is NOT remembered" caching,
// which migratedProject() never touches and which this test would pass without.
// That property is ANTS-3793's and is already shipped.

TEST(RoadmapMigrateVerb, Inv8ResolvesThroughTheConsumerDispatch) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString markdown = readAll(root + QStringLiteral("/ROADMAP.md"));
    ASSERT_FALSE(markdown.isEmpty());

    {
        auto store = openStore(storePath, RoadmapStore::Access::Interactive);
        ASSERT_NE(store, nullptr);
        QString err;
        // ANTS-3863 — the seam takes a provider; fromMemory reads no disk, so
        // this case exercises exactly what it did before.
        auto text = RoadmapSource::RoadmapText::fromMemory(markdown);
        EXPECT_FALSE(RoadmapSource::migratedProject(*store, root, text, &err)
                         .has_value())
            << "no project row yet";
        EXPECT_TRUE(err.isEmpty()) << err.toStdString();
    }

    const QJsonObject env = RoadmapMigrateVerb::run(storePath, request(root));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();

    {
        auto store = openStore(storePath, RoadmapStore::Access::Interactive);
        ASSERT_NE(store, nullptr);
        QString err;
        auto text = RoadmapSource::RoadmapText::fromMemory(markdown);
        const auto resolved = RoadmapSource::migratedProject(*store, root, text, &err);
        ASSERT_TRUE(resolved.has_value()) << err.toStdString();
        EXPECT_EQ(*resolved, qint64(env.value(QStringLiteral("project_id")).toInt()));
    }
}

// ---------------------------------------------------------------- INV-9 -----

TEST(RoadmapMigrateVerb, Inv9CreatedStoreIsOwnerOnly) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    ASSERT_FALSE(QFile::exists(storePath));

    {
        // Under 022 the file would be 0644 by default, so 0600 can only come
        // from setOwnerOnlyPerms().
        ScopedUmask relaxed(022);
        const QJsonObject env = RoadmapMigrateVerb::run(storePath, request(root));
        ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
            << env.value(QStringLiteral("error")).toString().toStdString();
    }

    ASSERT_TRUE(QFile::exists(storePath));
    const QFile::Permissions perms = QFile::permissions(storePath);
    EXPECT_TRUE(perms.testFlag(QFile::ReadOwner));
    EXPECT_TRUE(perms.testFlag(QFile::WriteOwner));
    const QFile::Permissions forbidden =
        QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup |
        QFile::ReadOther | QFile::WriteOther | QFile::ExeOther;
    EXPECT_EQ(perms & forbidden, QFile::Permissions())
        << "the store carries visibility:internal items; it is 0600 or it leaks";

    // The store FILE only. SQLite removes -wal and -shm when the last
    // connection closes cleanly and run() closes its connection before it
    // returns, so a post-call check on them would stat files that no longer
    // exist. They ARE chmodded, by RoadmapStore::open(), and ANTS-3756 INV-17
    // is where that is asserted.
    EXPECT_FALSE(QFile::exists(storePath + QStringLiteral("-wal")))
        << "run() must release its connection before returning";
}

// --------------------------------------------------------------- INV-10 -----
//
// Three legs are needed because the bounds are independent: capping the entry
// count bounds no bytes, `Note::detail` being a QString with no length rule of
// its own, and neither of those exercises the row bound at all now that
// repetition collapses below it (ANTS-4559's leg (c)).

namespace {

// `kind_unmapped` is raised once per item whose `Kind:` value is outside the
// store's taxonomy, and its detail is the raw value — so one fixture family
// exercises both the entry cap (many items) and the byte cap (one long value).
QByteArray unmappedKindRoadmap(int items, const QString &kind) {
    QByteArray md =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo — Roadmap\n"
        "\n"
        "## Work\n"
        "\n";
    for (int i = 1; i <= items; ++i) {
        md += "- \xE2\x9C\x85 [DEMO-";
        md += QStringLiteral("%1").arg(i, 4, 10, QLatin1Char('0')).toUtf8();
        md += "] **Item ";
        md += QByteArray::number(i);
        md += ".**\n  Kind: ";
        md += kind.toUtf8();
        md += ".\n  Source: test.\n\n";
    }
    return md;
}

// ANTS-4559 — the fixture leg (c) needs, and it CANNOT be a repetitive one.
// `quarantined_id` carries the offending token as its `detail`, so no two rows
// ever collapse and the group population equals the bullet count — which is the
// only shape that still reaches the row bound after ANTS-4649. A leading-slot
// token is taken as written (`rxLeadToken` in roadmapparse.cpp) and classified
// downstream, so a dash-less token is quarantined rather than rejected at read.
QByteArray quarantinedIdRoadmap(int items) {
    QByteArray md =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo — Roadmap\n"
        "\n"
        "## Work\n"
        "\n";
    for (int i = 1; i <= items; ++i) {
        // No `-<digits>` suffix, so isGrammaticalId() is false and the universal
        // grammar is the only arm in play (a temp root declares no pattern).
        md += "- \xE2\x9C\x85 [Q";
        md += QStringLiteral("%1").arg(i, 4, 10, QLatin1Char('0')).toUtf8();
        md += "x] **Item ";
        md += QByteArray::number(i);
        md += ".**\n  Kind: fix.\n  Source: test.\n\n";
    }
    return md;
}

}  // namespace

TEST(RoadmapMigrateVerb, Inv10NotesAreBoundedOnBothAxes) {
    // The legs are independent, so a check inside one is non-fatal.
    // (a) The entry cap. One note per offending line, 250 of them.
    {
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        const QString root = makeProjectRoot(
            dir, QStringLiteral("many"),
            unmappedKindRoadmap(250, QStringLiteral("notakind")));
        ASSERT_FALSE(root.isEmpty());

        const QJsonObject env = RoadmapMigrateVerb::run(
            dir.filePath(QStringLiteral("store.sqlite")), request(root));
        EXPECT_TRUE(env.value(QStringLiteral("ok")).toBool())
            << env.value(QStringLiteral("error")).toString().toStdString();

        // ANTS-4649 — the entry cap still bounds the array, but repetition is
        // now collapsed BEFORE the cap, so 250 identical notes cost a handful
        // of rows instead of 200. A 357-item migration spent ~6 KB restating
        // one mechanical fact the envelope already carried twice, and paid it
        // again on the dry run a careful caller makes first.
        const QJsonArray notes = env.value(QStringLiteral("notes")).toArray();
        EXPECT_LT(notes.size(), 20)
            << "repeated (code, detail) pairs must collapse, not fill the cap";
        EXPECT_TRUE(env.value(QStringLiteral("notes_collapsed")).toBool());
        EXPECT_FALSE(env.value(QStringLiteral("notes_truncated")).toBool())
            << "nothing was dropped — the rows were merged, which is different";
        EXPECT_GT(env.value(QStringLiteral("notes_count")).toInt(), 200)
            << "notes_count must stay the TRUE total, not the collapsed one";

        // The collapse must be lossless in aggregate: every note is accounted
        // for by exactly one row's count. A summary that does not add up is a
        // worse answer than the repetition it replaced.
        int summed = 0;
        bool sawCollapsedRow = false;
        for (const QJsonValue &v : notes) {
            const QJsonObject o = v.toObject();
            EXPECT_TRUE(o.contains(QStringLiteral("count")));
            summed += o.value(QStringLiteral("count")).toInt();
            if (o.value(QStringLiteral("count")).toInt() <= 1) continue;
            sawCollapsedRow = true;
            EXPECT_FALSE(o.contains(QStringLiteral("line")))
                << "a merged row has no single line — it must not claim one";
            const QJsonArray samples =
                o.value(QStringLiteral("sample_lines")).toArray();
            EXPECT_GT(samples.size(), 0) << "a merged row must stay locatable";
            EXPECT_LE(samples.size(), 3);
        }
        EXPECT_TRUE(sawCollapsedRow);
        EXPECT_EQ(summed, env.value(QStringLiteral("notes_count")).toInt())
            << "the per-row counts must account for every note";
    }

    // (b) The byte cap. A capped array of uncapped strings bounds nothing.
    {
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        const QString longKind = QString(3000, QLatin1Char('z'));
        const QString root = makeProjectRoot(dir, QStringLiteral("long"),
                                             unmappedKindRoadmap(1, longKind));
        ASSERT_FALSE(root.isEmpty());

        const QJsonObject env = RoadmapMigrateVerb::run(
            dir.filePath(QStringLiteral("store.sqlite")), request(root));
        EXPECT_TRUE(env.value(QStringLiteral("ok")).toBool())
            << env.value(QStringLiteral("error")).toString().toStdString();

        const QJsonArray notes = env.value(QStringLiteral("notes")).toArray();
        EXPECT_FALSE(notes.isEmpty());
        bool sawClipped = false;
        for (const QJsonValue &v : notes) {
            const QString detail = v.toObject().value(QStringLiteral("detail")).toString();
            EXPECT_LE(detail.size(), 2048)
                << "note detail is unbounded: " << detail.size() << " characters";
            if (detail.size() == 2048) {
                sawClipped = true;
                EXPECT_TRUE(detail.endsWith(QStringLiteral("…")));
            }
        }
        EXPECT_TRUE(sawClipped)
            << "the fixture raised no over-long note, so the cap is untested";
    }

    // (c) ANTS-4559 — the row bound is a DEFAULT, `notes_summary` names what it
    // dropped, and `max_notes` reaches it. Measured on Vestige: 442 groups, of
    // which 438 were `quarantined_id` at count 1, so 242 ids were dropped and
    // named nowhere in the envelope.
    {
        constexpr int kItems = 250;
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        const QString root = makeProjectRoot(dir, QStringLiteral("quarantined"),
                                             quarantinedIdRoadmap(kItems));
        ASSERT_FALSE(root.isEmpty());

        // At the default the array is bounded and the population is not.
        const QJsonObject def = RoadmapMigrateVerb::run(
            dir.filePath(QStringLiteral("default.sqlite")), request(root));
        EXPECT_TRUE(def.value(QStringLiteral("ok")).toBool())
            << def.value(QStringLiteral("error")).toString().toStdString();

        EXPECT_EQ(def.value(QStringLiteral("max_notes")).toInt(), 200)
            << "the envelope must echo the effective bound";
        EXPECT_EQ(def.value(QStringLiteral("notes")).toArray().size(), 200)
            << "a non-collapsing population must fill the row bound exactly";
        EXPECT_TRUE(def.value(QStringLiteral("notes_truncated")).toBool())
            << "rows were dropped — the fixture does not exercise the bound "
               "unless they were";

        // The field the whole item is for: the TRUE population of a code whose
        // rows the caller did not receive. `notes_count` is one scalar over
        // every code and cannot answer this.
        const QJsonObject sum =
            def.value(QStringLiteral("notes_summary")).toObject();
        EXPECT_EQ(sum.value(QStringLiteral("quarantined_id")).toInt(), kItems)
            << "notes_summary must be tallied before the row cap";

        // Raising the bound reaches the whole population in one further call.
        RoadmapMigrateVerb::Request raised = request(root);
        raised.maxNotes = 400;
        const QJsonObject all = RoadmapMigrateVerb::run(
            dir.filePath(QStringLiteral("raised.sqlite")), raised);
        EXPECT_TRUE(all.value(QStringLiteral("ok")).toBool())
            << all.value(QStringLiteral("error")).toString().toStdString();
        EXPECT_EQ(all.value(QStringLiteral("max_notes")).toInt(), 400);
        EXPECT_FALSE(all.value(QStringLiteral("notes_truncated")).toBool())
            << "a bound above the group count drops nothing";
        EXPECT_GE(all.value(QStringLiteral("notes")).toArray().size(), kItems)
            << "every quarantined id must be reachable";
        EXPECT_EQ(all.value(QStringLiteral("notes_summary")).toObject()
                      .value(QStringLiteral("quarantined_id")).toInt(),
                  kItems)
            << "the summary is the same fact at either bound";

        // The clamp is run()'s, so a seam caller is bounded identically to a
        // live one — and the echo is how either learns its argument was reduced.
        RoadmapMigrateVerb::Request over = request(root);
        over.maxNotes = 5000;
        const QJsonObject hi = RoadmapMigrateVerb::run(
            dir.filePath(QStringLiteral("hi.sqlite")), over);
        EXPECT_EQ(hi.value(QStringLiteral("max_notes")).toInt(), 2000);

        RoadmapMigrateVerb::Request under = request(root);
        under.maxNotes = 0;
        const QJsonObject lo = RoadmapMigrateVerb::run(
            dir.filePath(QStringLiteral("lo.sqlite")), under);
        EXPECT_EQ(lo.value(QStringLiteral("max_notes")).toInt(), 1);
        EXPECT_EQ(lo.value(QStringLiteral("notes")).toArray().size(), 1);
    }
}

// --------------------------------------------------------------- INV-11 -----
//
// The verb writes no SOURCE file under req.projectRoot, and markdown_rewritten
// says so. Asserted as "no pre-existing file changed and the only new path is
// the store", never as "every hash unchanged": § 6's fixture puts the store
// under that same root and has the verb create it, so the flat form would red
// against a correct implementation. Excluding *.sqlite* from the hash set
// instead would hide a regression in the store's own location, which is what
// INV-6 and INV-9 rest on.

namespace {

// path -> sha256 of its contents, for every file under `dir`.
QHash<QString, QByteArray> hashTree(const QString &dir) {
    QHash<QString, QByteArray> out;
    QDirIterator it(dir, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            continue;
        QCryptographicHash h(QCryptographicHash::Sha256);
        h.addData(&f);
        out.insert(QDir(dir).relativeFilePath(path), h.result());
    }
    return out;
}

}  // namespace

TEST(RoadmapMigrateVerb, Inv11WritesNoSourceFileUnderTheProjectRoot) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = root + QStringLiteral("/store.sqlite");

    const QHash<QString, QByteArray> before = hashTree(root);
    ASSERT_FALSE(before.isEmpty()) << "the fixture wrote nothing to hash";

    auto req = request(root);
    // ANTS-5247 — the default snapshot goes beside the store, and this fixture
    // keeps its store under the root. The claim here is about SOURCE files, so
    // the snapshot is sent outside the root rather than counted.
    QTemporaryDir snaps;
    ASSERT_TRUE(snaps.isValid());
    req.backupTo = snaps.filePath(QStringLiteral("pre-migrate.sqlite"));
    req.dryRun = true;
    const QJsonObject dry = RoadmapMigrateVerb::run(storePath, req);
    ASSERT_TRUE(dry.value(QStringLiteral("ok")).toBool())
        << dry.value(QStringLiteral("error")).toString().toStdString();

    req.dryRun = false;
    const QJsonObject real = RoadmapMigrateVerb::run(storePath, req);
    ASSERT_TRUE(real.value(QStringLiteral("ok")).toBool())
        << real.value(QStringLiteral("error")).toString().toStdString();

    // PRESENCE first, then the value. A missing key reads as false through
    // toBool(), so asserting the value alone passes against an envelope that
    // never carried the field — the whole point of it being a field rather
    // than a sentence in the description.
    for (const auto &leg : {std::make_pair("dry", dry), std::make_pair("real", real)}) {
        EXPECT_TRUE(leg.second.contains(QStringLiteral("markdown_rewritten")))
            << leg.first << " envelope carries no markdown_rewritten";
        EXPECT_FALSE(leg.second.value(QStringLiteral("markdown_rewritten")).toBool());
    }

    const QHash<QString, QByteArray> after = hashTree(root);
    for (auto i = before.constBegin(); i != before.constEnd(); ++i) {
        ASSERT_TRUE(after.contains(i.key()))
            << "the verb deleted " << i.key().toStdString();
        EXPECT_EQ(after.value(i.key()), i.value())
            << "the verb rewrote " << i.key().toStdString();
    }

    // The store is the ONE new path. Its -wal/-shm sidecars are gone by now:
    // SQLite removes both when run() closes its connection (INV-9).
    QStringList appeared;
    for (auto i = after.constBegin(); i != after.constEnd(); ++i)
        if (!before.contains(i.key()))
            appeared.append(i.key());
    appeared.sort();
    EXPECT_EQ(appeared, QStringList{QStringLiteral("store.sqlite")})
        << "new paths under the project root: "
        << appeared.join(QStringLiteral(", ")).toStdString();
}

// --------------------------------------------------------------- INV-12 -----
//
// store_backed agrees with the consumer dispatch on a COMMITTED run, and stays
// the format answer on a dry one. Leg (b) is the one that matters: a successful
// migration whose project is not store-backed says so in the envelope, which is
// the state Vestige could only detect by noticing which fields a later
// roadmap_query response did not carry.

namespace {

// A github-task-list roadmap, the shape
// tests/features/roadmap_migrate_read/fixtures/archives/declaredformat/ carries.
// The schema CHECK accepts the dialect, so this migrates ok:true — and is then
// served from markdown, by design (roadmapsource.cpp, "legitimately
// markdown-served").
QByteArray gfmRoadmap() {
    return "# Roadmap\n"
           "\n"
           "## 0.7.0 — in flight\n"
           "\n"
           "- [x] A github-task-list live bullet.\n"
           "- [ ] Another live one.\n";
}

}  // namespace

TEST(RoadmapMigrateVerb, Inv12StoreBackedAgreesWithTheConsumerDispatch) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString antsRoot = makeProjectRoot(dir, QStringLiteral("ants"), demoRoadmap());
    const QString gfmRoot  = makeProjectRoot(dir, QStringLiteral("gfm"), gfmRoadmap());
    ASSERT_FALSE(antsRoot.isEmpty());
    ASSERT_FALSE(gfmRoot.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    // (a) ants-v1 — store_backed, and the dispatch resolves it afterwards.
    const QJsonObject a =
        RoadmapMigrateVerb::run(storePath, request(antsRoot, QStringLiteral("ants"),
                                                   QStringLiteral("Ants")));
    ASSERT_TRUE(a.value(QStringLiteral("ok")).toBool())
        << a.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_TRUE(a.contains(QStringLiteral("store_backed")))
        << "the envelope carries no store_backed, so every assertion on it "
           "below would pass by reading a missing key as false";
    EXPECT_TRUE(a.value(QStringLiteral("store_backed")).toBool());

    // (b) github-task-list — ok:true with real counts, and NOT store-backed.
    const QJsonObject b =
        RoadmapMigrateVerb::run(storePath, request(gfmRoot, QStringLiteral("gfm"),
                                                   QStringLiteral("Gfm")));
    ASSERT_TRUE(b.value(QStringLiteral("ok")).toBool())
        << b.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_GT(b.value(QStringLiteral("items_inserted")).toInt(), 0)
        << "the fixture produced no items, so this leg measures nothing";
    EXPECT_TRUE(b.contains(QStringLiteral("store_backed")));
    EXPECT_FALSE(b.value(QStringLiteral("store_backed")).toBool());

    {
        auto store = openStore(storePath, RoadmapStore::Access::Interactive);
        ASSERT_TRUE(store);
        auto antsText = RoadmapSource::RoadmapText::fromMemory(
            readAll(antsRoot + QStringLiteral("/ROADMAP.md")));
        auto gfmText = RoadmapSource::RoadmapText::fromMemory(
            readAll(gfmRoot + QStringLiteral("/ROADMAP.md")));
        EXPECT_TRUE(RoadmapSource::migratedProject(*store, antsRoot, antsText)
                        .has_value())
            << "an ants-v1 project did not resolve through the consumer dispatch";
        EXPECT_FALSE(RoadmapSource::migratedProject(*store, gfmRoot, gfmText)
                         .has_value())
            << "a github-task-list project resolved from the store";
    }

    // (c) Both roots again under dry_run, asserting store_backed ALONE.
    // migratedProject() is deliberately not asserted here: nothing commits, so
    // it is nullopt for both while store_backed stays true for the first — the
    // two disagree on purpose, and a leg written as "the same values as (a) and
    // (b)" would red against a correct implementation.
    for (const auto &leg : {std::make_pair(antsRoot, true), std::make_pair(gfmRoot, false)}) {
        auto req = request(leg.first, leg.first == antsRoot ? QStringLiteral("ants")
                                                            : QStringLiteral("gfm"),
                           leg.first == antsRoot ? QStringLiteral("Ants")
                                                 : QStringLiteral("Gfm"));
        req.dryRun = true;
        const QJsonObject env = RoadmapMigrateVerb::run(storePath, req);
        ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
            << env.value(QStringLiteral("error")).toString().toStdString();
        EXPECT_TRUE(env.contains(QStringLiteral("store_backed")));
        EXPECT_EQ(env.value(QStringLiteral("store_backed")).toBool(), leg.second)
            << "a dry run changed store_backed, which answers a question about "
               "the source DIALECT — a rollback cannot change that";
    }

    // (d) ANTS-6649 row 1344 — a re-run REFUSAL (a changed slug) reports the
    // same store_backed as the success path, not merely "registered".
    for (const auto &leg : {std::make_pair(antsRoot, true), std::make_pair(gfmRoot, false)}) {
        const QJsonObject env = RoadmapMigrateVerb::run(
            storePath, request(leg.first, QStringLiteral("renamed"), QStringLiteral("Renamed")));
        ASSERT_FALSE(env.value(QStringLiteral("ok")).toBool());
        ASSERT_GT(env.value(QStringLiteral("project_id")).toInt(), 0)
            << env.value(QStringLiteral("code")).toString().toStdString();
        EXPECT_TRUE(env.contains(QStringLiteral("store_backed")));
        EXPECT_EQ(env.value(QStringLiteral("store_backed")).toBool(), leg.second)
            << env.value(QStringLiteral("code")).toString().toStdString();
    }
}

// ANTS-4802 — store_backed:false carries its consequence, not just its value.
// RetroDB migrated a pass-headings roadmap twice on the strength of ok:true, a
// project_id and a faithful item count, and found out only from sqlite3 that
// nothing reads those rows. The flag was already in the envelope and was not
// enough: a bare boolean among a dozen fields does not tell a reader that
// re-running is futile, which is the mistake it has to prevent.
TEST(RoadmapMigrateVerb, Ants4802NotStoreBackedSaysWhatItCosts) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString antsRoot = makeProjectRoot(dir, QStringLiteral("ants"), demoRoadmap());
    const QString gfmRoot  = makeProjectRoot(dir, QStringLiteral("gfm"), gfmRoadmap());
    ASSERT_FALSE(antsRoot.isEmpty());
    ASSERT_FALSE(gfmRoot.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    const QJsonObject served =
        RoadmapMigrateVerb::run(storePath, request(antsRoot, QStringLiteral("ants"),
                                                   QStringLiteral("Ants")));
    ASSERT_TRUE(served.value(QStringLiteral("ok")).toBool())
        << served.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_TRUE(served.value(QStringLiteral("store_backed")).toBool())
        << "the ants-v1 leg must be store-backed or the absence below proves nothing";
    EXPECT_FALSE(served.contains(QStringLiteral("store_backed_hint")))
        << "a hint on the served path would read as a warning about nothing";

    const QJsonObject inert =
        RoadmapMigrateVerb::run(storePath, request(gfmRoot, QStringLiteral("gfm"),
                                                   QStringLiteral("Gfm")));
    ASSERT_TRUE(inert.value(QStringLiteral("ok")).toBool())
        << inert.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_FALSE(inert.value(QStringLiteral("store_backed")).toBool());
    ASSERT_TRUE(inert.contains(QStringLiteral("store_backed_hint")));

    const QString hint = inert.value(QStringLiteral("store_backed_hint")).toString();
    // The dialect, so the reader knows which answer they got.
    EXPECT_TRUE(hint.contains(QStringLiteral("github-task-list")))
        << hint.toStdString();
    // The two things that stop a second migration: nothing reads the rows, and
    // re-running writes them again. Either alone leaves the trap open.
    EXPECT_TRUE(hint.contains(QStringLiteral("NOTHING READS THEM")))
        << hint.toStdString();
    EXPECT_TRUE(hint.contains(QStringLiteral("Re-running"))) << hint.toStdString();
    // And the way out, since the rows are summed machine-wide until removed.
    EXPECT_TRUE(hint.contains(QStringLiteral("deregister"))) << hint.toStdString();
}

// ANTS-5335 — a pass-headings migration is store-backed, and says so. ANTS-4803
// taught migratedProject() to serve the dialect while this verb still tested
// for ants-v1 alone, so RetroDB was told "NOTHING READS THEM" about rows
// roadmap_query was already answering from. Both now ask one predicate.
TEST(RoadmapMigrateVerb, Ants5335PassHeadingsIsStoreBacked) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    // Two Pass headings and two Status lines: the detector's pass-headings bar.
    const QString root = makeProjectRoot(dir, QStringLiteral("pass"), QByteArray(
        "# Roadmap\n\n## Phase 1\n\n"
        "#### Pass 1.1 The first pass.\n- **Status**: done\n\n"
        "#### Pass 1.2 The second pass.\n- **Status**: todo\n"));
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    const QJsonObject env =
        RoadmapMigrateVerb::run(storePath, request(root, QStringLiteral("pass"),
                                                   QStringLiteral("Pass")));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("items_inserted")).toInt(), 2);
    EXPECT_TRUE(env.value(QStringLiteral("store_backed")).toBool())
        << "a pass-headings project the store serves reported store_backed:false";
    EXPECT_FALSE(env.contains(QStringLiteral("store_backed_hint")))
        << "the 'NOTHING READS THEM' hint on a served dialect";

    auto store = openStore(storePath, RoadmapStore::Access::Interactive);
    ASSERT_TRUE(store);
    auto text = RoadmapSource::RoadmapText::fromMemory(
        readAll(root + QStringLiteral("/ROADMAP.md")));
    EXPECT_TRUE(RoadmapSource::migratedProject(*store, root, text).has_value())
        << "the envelope and the consumer dispatch disagree";
}

// ANTS-5354 — a store-served migration names the call that publishes the
// file, because until the first render the file looks hand-editable. Not on a
// dry run (nothing was written) and not on a dialect the store does not serve
// (there is nothing to render).
TEST(RoadmapMigrateVerb, Ants5354ServedMigrationPointsAtRender) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString antsRoot = makeProjectRoot(dir, QStringLiteral("ants"), demoRoadmap());
    const QString gfmRoot  = makeProjectRoot(dir, QStringLiteral("gfm"), gfmRoadmap());
    ASSERT_FALSE(antsRoot.isEmpty());
    ASSERT_FALSE(gfmRoot.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    RoadmapMigrateVerb::Request preview =
        request(antsRoot, QStringLiteral("ants"), QStringLiteral("Ants"));
    preview.dryRun = true;
    const QJsonObject dry = RoadmapMigrateVerb::run(storePath, preview);
    ASSERT_TRUE(dry.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(dry.contains(QStringLiteral("next_call_hint")))
        << "a dry run wrote nothing, so there is nothing to publish";

    const QJsonObject served = RoadmapMigrateVerb::run(
        storePath, request(antsRoot, QStringLiteral("ants"), QStringLiteral("Ants")));
    ASSERT_TRUE(served.value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(served.value(QStringLiteral("store_backed")).toBool());
    EXPECT_TRUE(served.value(QStringLiteral("next_call_hint")).toString()
                    .contains(QStringLiteral("op:\"render\"")))
        << QJsonDocument(served).toJson().toStdString();

    const QJsonObject inert = RoadmapMigrateVerb::run(
        storePath, request(gfmRoot, QStringLiteral("gfm"), QStringLiteral("Gfm")));
    ASSERT_TRUE(inert.value(QStringLiteral("ok")).toBool());
    ASSERT_FALSE(inert.value(QStringLiteral("store_backed")).toBool());
    EXPECT_FALSE(inert.contains(QStringLiteral("next_call_hint")));
}

// ANTS-5584 — the hint says the file "carries no generated-file header". On a
// project whose file was already rendered from the store that is false, and a
// session following it runs a pointless render. A re-migration of a file that
// carries the notice gets no hint; one that lacks it still does.
TEST(RoadmapMigrateVerb, Ants5584NoRenderHintWhenFileAlreadyCarriesTheNotice) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("ants"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const auto migrate = [&]() {
        return RoadmapMigrateVerb::run(
            storePath, request(root, QStringLiteral("ants"), QStringLiteral("Ants")));
    };

    const QJsonObject first = migrate();
    ASSERT_TRUE(first.value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(first.value(QStringLiteral("store_backed")).toBool());
    ASSERT_TRUE(first.contains(QStringLiteral("next_call_hint")))
        << "control: a file with no notice is told to render";

    // Publish it the way a session would, then re-import the rendered file.
    const QString roadmapPath = QDir(root).filePath(QStringLiteral("ROADMAP.md"));
    QFile f(roadmapPath);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    QString text = QString::fromUtf8(f.readAll());
    f.close();
    const QString notice = RoadmapRender::generatedNotice();
    ASSERT_FALSE(notice.isEmpty());
    const int markerEnd = text.indexOf(QLatin1Char('\n'));
    ASSERT_GT(markerEnd, 0);
    ASSERT_TRUE(text.left(markerEnd).contains(QStringLiteral("ants-roadmap-format")))
        << "fixture: the format marker opens the file";
    text.insert(markerEnd + 1, notice + QLatin1Char('\n'));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(text.toUtf8());
    f.close();

    const QJsonObject again = migrate();
    ASSERT_TRUE(again.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(again).toJson().toStdString();
    ASSERT_TRUE(again.value(QStringLiteral("store_backed")).toBool());
    EXPECT_FALSE(again.contains(QStringLiteral("next_call_hint")))
        << "the file already carries the generated-file notice: "
        << again.value(QStringLiteral("next_call_hint")).toString().toStdString();
}

// ANTS-5355 — the title/preamble section is reported apart from the headed
// ones, so sections_written matches roadmap_query's section_index. Groundwork's
// shape: a title, a preamble paragraph, one `##` heading.
TEST(RoadmapMigrateVerb, Ants5355PreambleIsNotCountedAsASection) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("gw"), QByteArray(
        "# Groundwork \xE2\x80\x94 Roadmap\n\n"
        "A preamble paragraph about how this roadmap is kept.\n\n"
        "## 0.1.0 \xE2\x80\x94 (first release)\n\n"
        "- \xF0\x9F\x93\x8B [GRND-0001] **A first item.**\n"
        "  Layman: A thing.\n  Kind: implement.\n  Source: seed.\n"));
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    const QJsonObject first = RoadmapMigrateVerb::run(
        storePath, request(root, QStringLiteral("gw"), QStringLiteral("Groundwork")));
    ASSERT_TRUE(first.value(QStringLiteral("ok")).toBool())
        << first.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(first.value(QStringLiteral("sections_written")).toInt(), 1)
        << QJsonDocument(first).toJson().toStdString();
    EXPECT_TRUE(first.value(QStringLiteral("preamble_written")).toBool());

    const QJsonObject second = RoadmapMigrateVerb::run(
        storePath, request(root, QStringLiteral("gw"), QStringLiteral("Groundwork")));
    ASSERT_TRUE(second.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(second.value(QStringLiteral("sections_written")).toInt(), 0);
    EXPECT_EQ(second.value(QStringLiteral("sections_unchanged")).toInt(), 1);
    EXPECT_FALSE(second.value(QStringLiteral("preamble_written")).toBool())
        << "an unchanged re-run rewrote the preamble";
}

// --------------------------------------------------------------- INV-13 -----
//
// updated_items names exactly the items items_updated counted, with the fields
// that changed. Breaks when the array is filled from the plan rather than from
// the write path: every matched item would appear, and the array would say
// nothing the count does not.

namespace {

// N items, each headline suffixed so a second render can change all of them.
QByteArray manyItemRoadmap(int n, const QString &headlineSuffix) {
    QByteArray md =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo — Roadmap\n"
        "\n"
        "## Work\n"
        "\n";
    for (int i = 1; i <= n; ++i) {
        md += "- \xF0\x9F\x93\x8B [DEMO-";
        md += QStringLiteral("%1").arg(i, 4, 10, QLatin1Char('0')).toUtf8();
        md += "] **Item ";
        md += QByteArray::number(i);
        md += " ";
        md += headlineSuffix.toUtf8();
        md += "**\n"
              "  Layman: A thing.\n"
              "  Kind: implement.\n"
              "  Source: test.\n";
    }
    return md;
}

}  // namespace

TEST(RoadmapMigrateVerb, Inv13UpdatedItemsNamesWhatChanged) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"),
                                         manyItemRoadmap(3, QStringLiteral("first")));
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    const QJsonObject first = RoadmapMigrateVerb::run(storePath, request(root));
    ASSERT_TRUE(first.value(QStringLiteral("ok")).toBool())
        << first.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_TRUE(first.value(QStringLiteral("updated_items")).toArray().isEmpty())
        << "a first migration inserts; it updates nothing";

    // Change two of the three: one headline, one status.
    QByteArray edited = manyItemRoadmap(3, QStringLiteral("first"));
    edited.replace("**Item 2 first**", "**Item 2 second**");
    edited.replace("- \xF0\x9F\x93\x8B [DEMO-0003]", "- \xE2\x9C\x85 [DEMO-0003]");
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"), edited));

    auto req2 = request(root);
    req2.changedAt = QStringLiteral("2026-08-06T11:00:00Z");
    const QJsonObject second = RoadmapMigrateVerb::run(storePath, req2);
    ASSERT_TRUE(second.value(QStringLiteral("ok")).toBool())
        << second.value(QStringLiteral("error")).toString().toStdString();

    EXPECT_EQ(second.value(QStringLiteral("items_updated")).toInt(), 2);
    const QJsonArray updated = second.value(QStringLiteral("updated_items")).toArray();
    ASSERT_EQ(updated.size(), 2)
        << QString::fromUtf8(QJsonDocument(updated).toJson()).toStdString();

    QHash<QString, QStringList> byId;
    for (const QJsonValue &v : updated) {
        const QJsonObject o = v.toObject();
        QStringList fields;
        for (const QJsonValue &f : o.value(QStringLiteral("fields")).toArray())
            fields.append(f.toString());
        fields.sort();
        byId.insert(o.value(QStringLiteral("id")).toString(), fields);
    }
    ASSERT_TRUE(byId.contains(QStringLiteral("DEMO-0002"))) << "the edited headline is missing";
    ASSERT_TRUE(byId.contains(QStringLiteral("DEMO-0003"))) << "the edited status is missing";
    EXPECT_EQ(byId.value(QStringLiteral("DEMO-0002")),
              QStringList{QStringLiteral("headline")});
    EXPECT_EQ(byId.value(QStringLiteral("DEMO-0003")),
              QStringList{QStringLiteral("status")});
    EXPECT_TRUE(second.contains(QStringLiteral("updated_items_truncated")));
    EXPECT_FALSE(second.value(QStringLiteral("updated_items_truncated")).toBool());
}

TEST(RoadmapMigrateVerb, Inv13UpdatedItemsIsBoundedAt200) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const int kItems = 205;
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"),
                                         manyItemRoadmap(kItems, QStringLiteral("first")));
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"),
                          manyItemRoadmap(kItems, QStringLiteral("second"))));

    auto req2 = request(root);
    req2.changedAt = QStringLiteral("2026-08-06T11:00:00Z");
    const QJsonObject env = RoadmapMigrateVerb::run(storePath, req2);
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();

    // One bound, not notes[]'s two: an entry here is an id and a short column
    // list, so capping the entries bounds the bytes.
    EXPECT_EQ(env.value(QStringLiteral("updated_items")).toArray().size(), 200);
    EXPECT_TRUE(env.value(QStringLiteral("updated_items_truncated")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("items_updated")).toInt(), kItems)
        << "items_updated must stay the TRUE total, not the clipped one";
}

// ANTS-4992 — `only_ids` scopes the REPORT to named ids, so one item's answer
// is reachable past the 200 cap. The migration itself still runs whole.
TEST(RoadmapMigrateVerb, Ants4992OnlyIdsScopesUpdatedItems) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const int kItems = 205;
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"),
                                         manyItemRoadmap(kItems, QStringLiteral("first")));
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"),
                          manyItemRoadmap(kItems, QStringLiteral("second"))));

    auto req2 = request(root);
    req2.changedAt = QStringLiteral("2026-08-06T11:00:00Z");
    req2.dryRun    = true;
    // DEMO-0204 sits past the cap; DEMO-9999 does not exist.
    req2.onlyIds   = {QStringLiteral("DEMO-0204"), QStringLiteral("demo-9999")};
    const QJsonObject env = RoadmapMigrateVerb::run(storePath, req2);
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();

    const QJsonArray items = env.value(QStringLiteral("updated_items")).toArray();
    ASSERT_EQ(items.size(), 1) << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(items.at(0).toObject().value(QStringLiteral("id")).toString(),
              QStringLiteral("DEMO-0204"));
    EXPECT_FALSE(env.value(QStringLiteral("updated_items_truncated")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("items_updated")).toInt(), kItems)
        << "the count stays the whole run's";
    const QJsonArray notUpdated = env.value(QStringLiteral("only_ids_not_updated")).toArray();
    ASSERT_EQ(notUpdated.size(), 1) << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(notUpdated.at(0).toString(), QStringLiteral("demo-9999"));
}

// --------------------------------------------------------------- INV-14 -----
//
// ANTS-4600 — § 2.5 step 0b. The machine-global store acquired a project whose
// root was a session scratchpad under /tmp: 33 items, every id a byte-identical
// copy of LottoTracker's, and a directory that no longer exists. It inflated
// every machine-wide surface (`roadmap_query mode:"report" scope:"all"`, the
// ANTS-4585 survey) by one project's worth of a project that is not there.
//
// registerProject()'s INV-8 does not catch it: that refuses a root which does
// not CANONICALISE, and the scratchpad existed at migration time. Registration
// is what made it permanent, so the guard has to sit at registration.
//
// Two legs, because the predicate and its wiring fail independently — a correct
// predicate nobody calls refuses nothing. The behavioural half is a source
// scrape rather than a call, for INV-4's stated reason: the handler is
// RemoteControl's and test_core cannot link it (roadmapmigrateverb.h).

TEST(RoadmapMigrateVerb, Inv14TransientRootIsRefused) {
    // The temp root itself and anything beneath it.
    const QString tmp = QFileInfo(QDir::tempPath()).canonicalFilePath();
    ASSERT_FALSE(tmp.isEmpty()) << "no canonical temp dir; the guard is inert here";
    EXPECT_TRUE(RoadmapMigrateVerb::isTransientRoot(tmp));

    QTemporaryDir scratch;
    ASSERT_TRUE(scratch.isValid());
    const QString scratchRoot = QFileInfo(scratch.path()).canonicalFilePath();
    EXPECT_TRUE(RoadmapMigrateVerb::isTransientRoot(scratchRoot))
        << scratchRoot.toStdString() << " is under " << tmp.toStdString();

    // A real project root is not transient. ANTS_SRC_DIR is this checkout's
    // src/, which no CI runner puts under the temp dir.
    const QString srcDir = QFileInfo(QStringLiteral(ANTS_SRC_DIR)).canonicalFilePath();
    ASSERT_FALSE(srcDir.isEmpty());
    EXPECT_FALSE(RoadmapMigrateVerb::isTransientRoot(srcDir));

    // A SIBLING whose name merely starts with the temp dir's is not under it.
    // A bare startsWith() would match it and refuse a legitimate root.
    EXPECT_FALSE(RoadmapMigrateVerb::isTransientRoot(tmp + QStringLiteral("foo")));

    // An empty root disables the guard rather than matching everything: the
    // caller-cwd refusal above it already owns that case.
    EXPECT_FALSE(RoadmapMigrateVerb::isTransientRoot(QString()));
}

TEST(RoadmapMigrateVerb, Inv14HandlerWiresTheGuard) {
    const QString handlerPath =
        QStringLiteral(ANTS_SRC_DIR) + QStringLiteral("/remotecontrol_roadmap_migrate.cpp");
    QFile f(handlerPath);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly)) << handlerPath.toStdString();

    QStringList code;
    const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (line.trimmed().startsWith(QStringLiteral("//")))
            continue;
        code.append(line);
    }
    const QString text = code.join(QLatin1Char('\n'));

    EXPECT_TRUE(text.contains(QStringLiteral("isTransientRoot")))
        << "the handler must consult the guard; a predicate nobody calls "
           "registers the next scratchpad exactly as before";
    EXPECT_TRUE(text.contains(QStringLiteral("transient_root")))
        << "the refusal must carry the `transient_root` code "
           "(docs/standards/mcp-error-codes.md § 1)";
}

// ---------------------------------------------------------- ANTS-4617 -------
//
// op:"deregister" — the inverse the catalogue never had. Migrating a scratch
// copy to test something destructive in isolation is the careful instinct, and
// it left a permanent row that roadmap_query mode:"report" scope:"all" sums
// into machine-wide figures forever. The store is machine-global, so the
// incentive ran the wrong way.

// Rows go from every table but `project`, whose row ANTS-5366 § 2.2 keeps.
TEST(RoadmapMigrateVerb, Ants4617DeregisterRemovesEveryTablesRows) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());

    // The tables a migration leaves empty, so their counts would prove
    // nothing: one row each. The relationship reaches into another project.
    const QStringList extraTables = {
        QStringLiteral("relationship"), QStringLiteral("citation"),
        QStringLiteral("feedback_ref"), QStringLiteral("id_prefix")};
    const auto countOf = [&](const QString &table) {
        auto store = openStore(storePath, RoadmapStore::Access::Interactive);
        if (!store) return -1;
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        if (!q.exec(QStringLiteral("SELECT COUNT(*) FROM %1").arg(table)) || !q.next())
            return -1;
        return q.value(0).toInt();
    };
    {
        auto store = openStore(storePath, RoadmapStore::Access::Interactive);
        ASSERT_TRUE(store);
        QSqlQuery q(RoadmapStoreTestAccess::db(*store));
        for (const char *sql : {
                 "INSERT INTO relationship (type, src_pk, dst_project, dst_id_fold) "
                 "SELECT 'relates-to', item_pk, 'elsewhere', 'x-1' FROM item",
                 "INSERT INTO citation (project_id, item_pk, target_file) "
                 "SELECT project_id, item_pk, 'a.cpp' FROM item",
                 "INSERT INTO feedback_ref (item_pk, file) SELECT item_pk, 'f.md' FROM item",
                 "INSERT OR IGNORE INTO id_prefix (project_id, prefix, high_water) "
                 "SELECT project_id, 'DEMO', 1 FROM project"})
            ASSERT_TRUE(q.exec(QLatin1String(sql))) << q.lastError().text().toStdString();
    }
    for (const QString &table : extraTables)
        ASSERT_GT(countOf(table), 0) << "setup: " << table.toStdString();

    RoadmapMigrateVerb::DeregisterRequest d;
    d.projectRoot = root;
    d.confirm     = true;   // the root still exists; see the guard case below
    const QJsonObject env = RoadmapMigrateVerb::deregister(storePath, d);

    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_TRUE(env.value(QStringLiteral("deregistered")).toBool());
    EXPECT_GT(env.value(QStringLiteral("items")).toInt(), 0)
        << "ANTS-4617: the counts are the caller's only account of what went";

    const QList<int> after = rowCounts(storePath);
    ASSERT_EQ(after.size(), rowTables().size());
    for (int i = 0; i < after.size(); ++i) {
        const bool isProject = rowTables().at(i) == QLatin1String("project");
        EXPECT_EQ(after.at(i), isProject ? 1 : 0)
            << "ANTS-4617 / ANTS-5366: " << rowTables().at(i).toStdString()
            << " — " << describeCounts(after).toStdString();
    }
    for (const QString &table : extraTables)
        EXPECT_EQ(countOf(table), 0) << table.toStdString();
}

// THE ONE THAT MATTERS. The store is machine-global and held 17 projects when
// this was filed, so a delete that reached past its own project would be far
// worse than the clutter it was written to remove.
TEST(RoadmapMigrateVerb, Ants4617DeregisterLeavesSiblingProjectsIntact) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    const QString doomed = makeProjectRoot(dir, QStringLiteral("doomed"), demoRoadmap());
    const QString keeper = makeProjectRoot(dir, QStringLiteral("keeper"), demoRoadmap());
    ASSERT_FALSE(doomed.isEmpty());
    ASSERT_FALSE(keeper.isEmpty());
    ASSERT_TRUE(RoadmapMigrateVerb::run(
        storePath, request(doomed, QStringLiteral("doomed"), QStringLiteral("Doomed")))
                    .value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(RoadmapMigrateVerb::run(
        storePath, request(keeper, QStringLiteral("keeper"), QStringLiteral("Keeper")))
                    .value(QStringLiteral("ok")).toBool());
    const QList<int> both = rowCounts(storePath);

    RoadmapMigrateVerb::DeregisterRequest d;
    d.projectRoot = doomed;
    d.confirm     = true;
    ASSERT_TRUE(RoadmapMigrateVerb::deregister(storePath, d)
                    .value(QStringLiteral("ok")).toBool());

    // The keeper's project row survives, and so does everything hanging off it:
    // exactly half the rows should have gone, since the two fixtures are equal
    // — except `project`, where ANTS-5366 keeps the doomed row as well.
    auto store = openStore(storePath, RoadmapStore::Access::Interactive);
    ASSERT_NE(store, nullptr);
    QString err;
    const auto kept = store->readProjectBySlug(QStringLiteral("keeper"), &err);
    ASSERT_TRUE(kept.has_value()) << err.toStdString();
    const auto gone = store->readProjectBySlug(QStringLiteral("doomed"), &err);
    EXPECT_FALSE(gone.has_value()) << "ANTS-4617: the doomed row must be gone";

    const auto items = store->readItems(kept->projectId, &err);
    ASSERT_TRUE(items.has_value()) << err.toStdString();
    EXPECT_GT(items->size(), 0)
        << "ANTS-4617: the sibling's items were taken with the doomed project";

    const QList<int> left = rowCounts(storePath);
    ASSERT_EQ(left.size(), both.size());
    for (int i = 0; i < left.size(); ++i) {
        const bool isProject = rowTables().at(i) == QLatin1String("project");
        EXPECT_EQ(left.at(i), isProject ? both.at(i) : both.at(i) / 2)
            << "ANTS-4617: " << rowTables().at(i).toStdString()
            << " — the delete reached past its own project. before="
            << describeCounts(both).toStdString()
            << " after=" << describeCounts(left).toStdString();
    }
}

// The guard. Deregistering a LIVE project is data loss with no undo: the store
// is primary and ROADMAP.md is its render, so the rows are the only copy of the
// history, relationships and citations the file does not carry.
TEST(RoadmapMigrateVerb, Ants4617RefusesWhileTheRootStillExists) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());
    const QList<int> before = rowCounts(storePath);

    RoadmapMigrateVerb::DeregisterRequest d;
    d.projectRoot = root;          // confirm deliberately absent
    const QJsonObject env = RoadmapMigrateVerb::deregister(storePath, d);

    EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
              QStringLiteral("confirm_required"));
    EXPECT_EQ(rowCounts(storePath), before)
        << "ANTS-4617: a refused deregister must delete nothing";

    // Keyed by slug the project is just as live.
    RoadmapMigrateVerb::DeregisterRequest bySlug;
    bySlug.exportSlug = QStringLiteral("demo");
    const QJsonObject slugEnv = RoadmapMigrateVerb::deregister(storePath, bySlug);
    EXPECT_FALSE(slugEnv.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(slugEnv.value(QStringLiteral("code")).toString(),
              QStringLiteral("confirm_required"));
    EXPECT_EQ(rowCounts(storePath), before)
        << "a slug-keyed deregister deleted a live project";
}

// An ABSENT root is the case the item was filed for — a scratch project whose
// files are long gone — and it needs no ceremony. Keyed by slug, because that
// is all a caller pruning such a row still has.
TEST(RoadmapMigrateVerb, Ants4617AbsentRootNeedsNoConfirmAndSlugIsAKey) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("scratch"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    ASSERT_TRUE(RoadmapMigrateVerb::run(
        storePath, request(root, QStringLiteral("scratch"), QStringLiteral("Scratch")))
                    .value(QStringLiteral("ok")).toBool());

    ASSERT_TRUE(QDir(root).removeRecursively())
        << "the scratchpad this models is deleted minutes later";

    RoadmapMigrateVerb::DeregisterRequest d;
    d.exportSlug = QStringLiteral("scratch");   // no root, no confirm
    const QJsonObject env = RoadmapMigrateVerb::deregister(storePath, d);

    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_TRUE(env.contains(QStringLiteral("root_exists")));
    EXPECT_FALSE(env.value(QStringLiteral("root_exists")).toBool());
    EXPECT_TRUE(env.value(QStringLiteral("deregistered")).toBool());

    const QList<int> after = rowCounts(storePath);
    ASSERT_EQ(after.size(), rowTables().size());
    for (int i = 0; i < after.size(); ++i) {
        const bool isProject = rowTables().at(i) == QLatin1String("project");
        EXPECT_EQ(after.at(i), isProject ? 1 : 0)
            << rowTables().at(i).toStdString() << " — "
            << describeCounts(after).toStdString();
    }
}

// dry_run reports what would go and deletes nothing. This is the one verb whose
// preview a caller runs precisely because they are afraid of the real call, so
// a preview that performed the delete to measure it would be the opposite of
// reassuring — the count comes from a read, not from a rolled-back delete.
TEST(RoadmapMigrateVerb, Ants4617DryRunDeletesNothing) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());
    const QList<int> before = rowCounts(storePath);

    RoadmapMigrateVerb::DeregisterRequest d;
    d.projectRoot = root;
    d.confirm     = true;
    d.dryRun      = true;
    const QJsonObject env = RoadmapMigrateVerb::deregister(storePath, d);

    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_TRUE(env.value(QStringLiteral("dry_run")).toBool());
    EXPECT_GT(env.value(QStringLiteral("items")).toInt(), 0)
        << "ANTS-4617: a preview that reports nothing is not a preview";
    EXPECT_FALSE(env.contains(QStringLiteral("deregistered")))
        << "ANTS-4463: no past-tense field on a preview";
    EXPECT_EQ(rowCounts(storePath), before)
        << "ANTS-4617: a preview must delete nothing";
}

// An unknown key is `not_found`, not a silent success. A prune loop that read
// ok:true for a project it never removed would report a clean store it had not
// cleaned.
TEST(RoadmapMigrateVerb, Ants4617UnknownProjectIsNotFound) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());

    RoadmapMigrateVerb::DeregisterRequest d;
    d.exportSlug = QStringLiteral("never-registered");
    const QJsonObject env = RoadmapMigrateVerb::deregister(storePath, d);
    EXPECT_FALSE(env.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
              QStringLiteral("not_found"));
}

// ------------------------------------------------------ ANTS-3857 reroot --
//
// A project is keyed on its canonical root, so a moved tree presents as a new
// project and run() refuses slug_collision. op:"reroot" points the row at the
// new root and changes nothing else.

namespace {
// Migrates `old`, then renames the directory to `moved`. Returns the moved
// tree's canonical root, or empty on failure.
QString migrateThenMove(const QTemporaryDir &dir, const QString &storePath) {
    const QString oldRoot = makeProjectRoot(dir, QStringLiteral("old"), demoRoadmap());
    if (oldRoot.isEmpty()
        || !RoadmapMigrateVerb::run(storePath, request(oldRoot))
                .value(QStringLiteral("ok")).toBool())
        return QString();
    const QString moved = dir.filePath(QStringLiteral("moved"));
    if (!QDir().rename(oldRoot, moved))
        return QString();
    return QFileInfo(moved).canonicalFilePath();
}

RoadmapMigrateVerb::RerootRequest rerootReq(const QString &newRoot,
                                            const QString &slug = QStringLiteral("demo")) {
    RoadmapMigrateVerb::RerootRequest r;
    r.newRoot    = newRoot;
    r.exportSlug = slug;
    return r;
}
}  // namespace

TEST(RoadmapMigrateVerb, Ants3857RerootMovesTheRowAndKeepsEverythingElse) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString moved = migrateThenMove(dir, storePath);
    ASSERT_FALSE(moved.isEmpty());
    const QList<int> before = rowCounts(storePath);

    const QJsonObject env = RoadmapMigrateVerb::reroot(storePath, rerootReq(moved));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_TRUE(env.value(QStringLiteral("rerooted")).toBool());
    EXPECT_EQ(env.value(QStringLiteral("project_root")).toString(), moved);
    EXPECT_EQ(rowCounts(storePath), before) << "a reroot moves no row";

    // The moved tree is now the project's own: a re-run is a re-run, not a
    // collision.
    const QJsonObject rerun = RoadmapMigrateVerb::run(storePath, request(moved));
    EXPECT_TRUE(rerun.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(rerun).toJson().toStdString();
}

TEST(RoadmapMigrateVerb, Ants3857SlugCollisionNamesTheReroot) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString moved = migrateThenMove(dir, storePath);
    ASSERT_FALSE(moved.isEmpty());

    const QJsonObject env = RoadmapMigrateVerb::run(storePath, request(moved));
    ASSERT_EQ(env.value(QStringLiteral("code")).toString(), QStringLiteral("slug_collision"))
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_TRUE(env.value(QStringLiteral("error")).toString()
                    .contains(QLatin1String("op:\"reroot\"")))
        << "a moved project's refusal must name its remedy";
    EXPECT_FALSE(env.value(QStringLiteral("moved_from")).toString().isEmpty());
}

TEST(RoadmapMigrateVerb, Ants3857RefusesWhileTheOldRootStillExists) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString oldRoot = makeProjectRoot(dir, QStringLiteral("old"), demoRoadmap());
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(oldRoot))
                    .value(QStringLiteral("ok")).toBool());
    const QString copy = makeProjectRoot(dir, QStringLiteral("copy"), demoRoadmap());
    ASSERT_FALSE(copy.isEmpty());

    const QJsonObject env = RoadmapMigrateVerb::reroot(storePath, rerootReq(copy));
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(),
              QStringLiteral("confirm_required"))
        << "a copy is not a move: the row belongs to the tree still at the old root";

    RoadmapMigrateVerb::RerootRequest ok = rerootReq(copy);
    ok.confirm = true;
    EXPECT_TRUE(RoadmapMigrateVerb::reroot(storePath, ok).value(QStringLiteral("ok")).toBool());
}

TEST(RoadmapMigrateVerb, Ants3857RefusesARootAnotherProjectHolds) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString moved = migrateThenMove(dir, storePath);
    ASSERT_FALSE(moved.isEmpty());
    const QString other = makeProjectRoot(dir, QStringLiteral("other"), demoRoadmap());
    ASSERT_TRUE(RoadmapMigrateVerb::run(
        storePath, request(other, QStringLiteral("other"), QStringLiteral("Other")))
                    .value(QStringLiteral("ok")).toBool());

    const QJsonObject env = RoadmapMigrateVerb::reroot(storePath, rerootReq(other));
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"))
        << QJsonDocument(env).toJson().toStdString();
}

TEST(RoadmapMigrateVerb, Ants3857DryRunChangesNothing) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString moved = migrateThenMove(dir, storePath);
    ASSERT_FALSE(moved.isEmpty());

    RoadmapMigrateVerb::RerootRequest r = rerootReq(moved);
    r.dryRun = true;
    const QJsonObject env = RoadmapMigrateVerb::reroot(storePath, r);
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_TRUE(env.value(QStringLiteral("dry_run")).toBool());
    EXPECT_FALSE(env.contains(QStringLiteral("rerooted"))) << "no past tense on a preview";
    EXPECT_EQ(RoadmapMigrateVerb::run(storePath, request(moved))
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("slug_collision"))
        << "the preview re-rooted the row";
}

TEST(RoadmapMigrateVerb, Ants3857UnknownOrMissingSlugRefuses) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString moved = migrateThenMove(dir, storePath);
    ASSERT_FALSE(moved.isEmpty());

    EXPECT_EQ(RoadmapMigrateVerb::reroot(storePath, rerootReq(moved, QStringLiteral("nope")))
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("not_found"));
    EXPECT_EQ(RoadmapMigrateVerb::reroot(storePath, rerootReq(moved, QString()))
                  .value(QStringLiteral("code")).toString(),
              QStringLiteral("missing_field"));
}

// ------------------------------------------------------ ANTS-7886 rename --
//
// op:"rename" gives the project at a root a new export_slug and/or name. Mail
// and roadmap rows key on project_id, so they stay with it.

namespace {
RoadmapMigrateVerb::RenameRequest renameReq(const QString &root, const QString &slug,
                                            const QString &name = QString()) {
    RoadmapMigrateVerb::RenameRequest r;
    r.root        = root;
    r.exportSlug  = slug;
    r.projectName = name;
    return r;
}

int messageCount(const QString &storePath) {
    auto store = openStore(storePath, RoadmapStore::Access::Interactive);
    if (!store) return -1;
    QSqlQuery q(RoadmapStoreTestAccess::db(*store));
    if (!q.exec(QStringLiteral("SELECT COUNT(*) FROM message")) || !q.next()) return -1;
    return q.value(0).toInt();
}
}  // namespace

TEST(RoadmapMigrateVerb, Ants7886RenameChangesSlugAndNameAndKeepsRowsAndMail) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());
    {
        auto store = openStore(storePath, RoadmapStore::Access::Interactive);
        ASSERT_TRUE(store);
        const auto row = store->readProjectByRoot(root);
        ASSERT_TRUE(row);
        qint64 id = 0;
        QString code;
        ASSERT_TRUE(store->sendMessage(row->projectId, QStringLiteral("demo"),
                                       QStringLiteral("note to self"), QString(),
                                       QStringLiteral("2026-12-08T10:00:00Z"), &id, &code));
    }
    const QList<int> before = rowCounts(storePath);

    const QJsonObject env = RoadmapMigrateVerb::rename(
        storePath, renameReq(root, QStringLiteral("renamed"), QStringLiteral("Renamed")));
    ASSERT_TRUE(env.value(QStringLiteral("renamed")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("previous_export_slug")).toString(),
              QStringLiteral("demo"));
    EXPECT_EQ(rowCounts(storePath), before) << "a rename moves no row";
    EXPECT_EQ(messageCount(storePath), 1) << "a rename keeps the mailbox";

    auto store = openStore(storePath, RoadmapStore::Access::Interactive);
    ASSERT_TRUE(store);
    const auto row = store->readProjectByRoot(root);
    ASSERT_TRUE(row);
    EXPECT_EQ(row->exportSlug, QStringLiteral("renamed"));
    EXPECT_EQ(row->name, QStringLiteral("Renamed"));
    EXPECT_FALSE(store->readProjectBySlug(QStringLiteral("demo")))
        << "the old slug no longer names the project";
    store.reset();

    // A migrate under the new identity is a re-run, not a collision.
    EXPECT_TRUE(RoadmapMigrateVerb::run(
        storePath, request(root, QStringLiteral("renamed"), QStringLiteral("Renamed")))
                    .value(QStringLiteral("ok")).toBool());
}

TEST(RoadmapMigrateVerb, Ants7886OneFieldKeepsTheOther) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());

    const QJsonObject env = RoadmapMigrateVerb::rename(
        storePath, renameReq(root, QString(), QStringLiteral("  New Name  ")));
    ASSERT_TRUE(env.value(QStringLiteral("renamed")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("export_slug")).toString(), QStringLiteral("demo"));
    EXPECT_EQ(env.value(QStringLiteral("project_name")).toString(),
              QStringLiteral("New Name"));

    const QJsonObject same = RoadmapMigrateVerb::rename(
        storePath, renameReq(root, QStringLiteral("demo"), QStringLiteral("New Name")));
    EXPECT_TRUE(same.value(QStringLiteral("unchanged")).toBool());
    EXPECT_FALSE(same.contains(QStringLiteral("renamed")));
}

TEST(RoadmapMigrateVerb, Ants7886RefusesASlugAnotherProjectHolds) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    const QString other = makeProjectRoot(dir, QStringLiteral("other"), demoRoadmap());
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(RoadmapMigrateVerb::run(
        storePath, request(other, QStringLiteral("other"), QStringLiteral("Other")))
                    .value(QStringLiteral("ok")).toBool());

    const QJsonObject env =
        RoadmapMigrateVerb::rename(storePath, renameReq(root, QStringLiteral("other")));
    EXPECT_EQ(env.value(QStringLiteral("code")).toString(), QStringLiteral("slug_collision"))
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("holder_root")).toString(), other);
}

TEST(RoadmapMigrateVerb, Ants7886DryRunChangesNothing) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());

    RoadmapMigrateVerb::RenameRequest r = renameReq(root, QStringLiteral("renamed"));
    r.dryRun = true;
    const QJsonObject env = RoadmapMigrateVerb::rename(storePath, r);
    EXPECT_TRUE(env.value(QStringLiteral("would_rename")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_FALSE(env.contains(QStringLiteral("renamed"))) << "no past tense on a preview";
    auto store = openStore(storePath, RoadmapStore::Access::Interactive);
    ASSERT_TRUE(store);
    EXPECT_TRUE(store->readProjectBySlug(QStringLiteral("demo"))) << "the preview renamed it";
}

TEST(RoadmapMigrateVerb, Ants7886Refusals) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());
    const auto code = [&](const RoadmapMigrateVerb::RenameRequest &r) {
        return RoadmapMigrateVerb::rename(storePath, r).value(QStringLiteral("code")).toString();
    };
    EXPECT_EQ(code(renameReq(root, QString())), QStringLiteral("missing_field"));
    EXPECT_EQ(code(renameReq(root, QStringLiteral("Bad Slug"))), QStringLiteral("bad_args"));
    EXPECT_EQ(code(renameReq(root, QString(), QStringLiteral("   "))),
              QStringLiteral("bad_args"));
    EXPECT_EQ(code(renameReq(dir.filePath(QStringLiteral("nowhere")), QStringLiteral("x"))),
              QStringLiteral("not_found"));
}

static QString migrateToolBlock();  // defined with the ANTS-4621 cases below

TEST(RoadmapMigrateVerb, Ants7886SchemaOffersRename) {
    const QString block = migrateToolBlock();
    ASSERT_FALSE(block.isEmpty());
    EXPECT_TRUE(block.contains(QStringLiteral("e.append(QStringLiteral(\"rename\"))")))
        << "the handler accepts op:\"rename\", so the schema's enum must offer it";
}

// ---------------------------------------------------- ANTS-4621 schema decl --

// The `roadmap_migrate` entry of the tools/list array, from `t["name"] =
// "roadmap_migrate"` to its `tools.append(t)`. Scraped rather than built: the
// assembled array lives inside ClaudeIntegration, which drags MainWindow behind
// it, and this bundle links neither — the same reason INV-2(b) is a grep.
static QString migrateToolBlock() {
    const QString all = QString::fromStdString(ants_test::slurpClaudeIntegration());
    const int start = all.indexOf(QStringLiteral("t[\"name\"] = \"roadmap_migrate\";"));
    if (start < 0)
        return QString();
    const int end = all.indexOf(QStringLiteral("tools.append(t);"), start);
    if (end < 0)
        return QString();
    return all.mid(start, end - start);
}

// ANTS-4621 — every argument the HANDLER reads must be declared in the verb's
// schema. `op` and `confirm` were not: the schema sets
// additionalProperties:false, so a validating client rejects the call outright,
// and the permissive path is worse than the strict one — ANTS-2175's
// `ignored_args` advisory names `op` as ignored while that very argument is
// what selected the deregister branch. A caller reading the envelope is told
// its argument did nothing, by the call the argument just steered.
//
// Falsifiable against the pre-fix tree: both assertions fail there.
// ANTS-4694 — the item count is not a coverage figure, and on a prose-heavy
// roadmap it is small by construction. A reporter saw "3 items" against a
// 34-section milestone document, read it as three-of-N captured, and declined
// to adopt the store. Stopping was the right call on the information they had,
// which is what makes it a defect in the envelope rather than in the migration:
// the remainder is not unmodelled, it is carried as narration and table
// elements, and the line partition is total and tested as one.
TEST(RoadmapMigrateVerb, Ants4694ProseHeavyMigrationExplainsItsItemCount) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    // One real item, then prose and a table AFTER it — prose before a
    // section's first element is the section's intro, so content has to sit
    // past the bullet to become elements at all.
    QByteArray md =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo — Roadmap\n"
        "\n"
        "## Work\n"
        "\n"
        "- \xF0\x9F\x93\x8B [DEMO-0001] **An open item.**\n"
        "  Layman: A thing.\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n"
        "Exit criteria for this milestone are judged by hand.\n"
        "\n"
        "| Phase | Gate |\n"
        "| --- | --- |\n"
        "| One | manual |\n"
        "\n"
        "A research note nobody has turned into a bullet yet.\n";
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), md);
    ASSERT_FALSE(root.isEmpty());

    const QJsonObject env =
        RoadmapMigrateVerb::run(dir.filePath(QStringLiteral("store.sqlite")),
                                request(root));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();

    const int items    = env.value(QStringLiteral("items_inserted")).toInt();
    const int elements = env.value(QStringLiteral("elements_written")).toInt();
    ASSERT_EQ(items, 1);
    ASSERT_GT(elements, items)
        << "precondition: this fixture must actually be prose-heavy, or the "
           "hint's own trigger is untested";

    const QString hint = env.value(QStringLiteral("coverage_hint")).toString();
    ASSERT_FALSE(hint.isEmpty())
        << "the numbers that misled a reporter must carry their meaning";
    EXPECT_TRUE(hint.contains(QStringLiteral("not")))
        << "got: " << hint.toStdString();
    // ANTS-7915 — the hint's count is the non-item rows, not elements_written
    // (which also counts the item row).
    EXPECT_TRUE(hint.contains(QStringLiteral("%1 non-item").arg(elements - items)))
        << "the hint must name the non-item element count it is explaining: "
        << hint.toStdString();
}

// ANTS-4694 — and it stays quiet where the numbers cannot mislead. A hint on
// every migration is one nobody reads, which is the failure mode the item is
// about in the first place.
TEST(RoadmapMigrateVerb, Ants4694ItemHeavyMigrationIsQuiet) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());

    const QJsonObject env =
        RoadmapMigrateVerb::run(dir.filePath(QStringLiteral("store.sqlite")),
                                request(root));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    ASSERT_EQ(env.value(QStringLiteral("items_inserted")).toInt(), 1);
    EXPECT_LE(env.value(QStringLiteral("elements_written")).toInt(), 1);
    EXPECT_FALSE(env.contains(QStringLiteral("coverage_hint")));
}

// ANTS-7915 — the trigger compares NON-ITEM elements with items. Two items and
// two narration rows is one more row than items in elements_written, yet no
// reader is misled: no hint.
TEST(RoadmapMigrateVerb, Ants7915HintCountsOnlyNonItemElements) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QByteArray md =
        "<!-- ants-roadmap-format: 1 -->\n"
        "\n"
        "# Demo — Roadmap\n"
        "\n"
        "## Work\n"
        "\n"
        "- \xF0\x9F\x93\x8B [DEMO-0001] **First.**\n"
        "  Layman: A thing.\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n"
        "- \xF0\x9F\x93\x8B [DEMO-0002] **Second.**\n"
        "  Layman: Another thing.\n"
        "  Kind: implement.\n"
        "  Source: test.\n"
        "\n"
        "Exit criteria are judged by hand.\n"
        "\n"
        "| Phase | Gate |\n"
        "| --- | --- |\n"
        "| One | manual |\n";
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), md);
    ASSERT_FALSE(root.isEmpty());
    const QJsonObject env =
        RoadmapMigrateVerb::run(dir.filePath(QStringLiteral("store.sqlite")),
                                request(root));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_EQ(env.value(QStringLiteral("items_inserted")).toInt(), 2);
    ASSERT_EQ(env.value(QStringLiteral("elements_written")).toInt(), 4)
        << "precondition: 2 items + 2 non-item rows";
    EXPECT_FALSE(env.contains(QStringLiteral("coverage_hint")));
}

TEST(RoadmapMigrateVerb, Ants4621SchemaDeclaresDeregisterArgs) {
    const QString block = migrateToolBlock();
    ASSERT_FALSE(block.isEmpty())
        << "ANTS-4621: roadmap_migrate tool block not found in claudeintegration.cpp";

    EXPECT_TRUE(block.contains(QStringLiteral("props[\"op\"]")))
        << "ANTS-4621: cmdRoadmapMigrate reads req[\"op\"] to select deregister, "
           "so the schema must declare it";
    EXPECT_TRUE(block.contains(QStringLiteral("props[\"confirm\"]")))
        << "ANTS-4621: deregister's confirm_required refusal is only clearable "
           "by confirm:true, so the schema must declare it";

    // The declaration has to carry the value that reaches the branch, else a
    // client offering completions never surfaces it.
    // The enum entry itself: the tool's description names the op too.
    EXPECT_TRUE(block.contains(QStringLiteral("append(QStringLiteral(\"deregister\"))")))
        << "ANTS-4621: op's enum must contain \"deregister\"";
}

// The two names the schema declares are exactly the two the handler reads.
// Guards the reverse drift: a later op added to the handler and not to the
// schema lands back in `ignored_args` with no test to catch it.
TEST(RoadmapMigrateVerb, Ants4621HandlerReadsOnlyDeclaredArgs) {
    QFile f(QStringLiteral(ANTS_SRC_DIR)
            + QStringLiteral("/remotecontrol_roadmap_migrate.cpp"));
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QStringList lines =
        QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));

    static const QRegularExpression reValue(
        QStringLiteral("req\\.value\\(QStringLiteral\\(\"([a-z_]+)\"\\)\\)"));
    QStringList read;
    for (const QString &line : lines) {
        if (line.trimmed().startsWith(QStringLiteral("//")))
            continue;
        auto it = reValue.globalMatch(line);
        while (it.hasNext()) {
            const QString key = it.next().captured(1);
            if (!read.contains(key))
                read.append(key);
        }
    }
    read.sort();
    ASSERT_FALSE(read.isEmpty()) << "ANTS-4621: scrape found no req.value() calls";

    const QString block = migrateToolBlock();
    ASSERT_FALSE(block.isEmpty());
    for (const QString &key : read) {
        if (key == QStringLiteral("caller_cwd"))
            continue;   // universal dispatch-layer arg (ANTS-2175 INV-2)
        EXPECT_TRUE(block.contains(QStringLiteral("props[\"%1\"]").arg(key)))
            << "ANTS-4621: the handler reads \"" << key.toStdString()
            << "\" but the schema does not declare it — additionalProperties is "
               "false, and ignored_args will call it ignored";
    }
}


// ---------------------------------------------------------------------------
// ANTS-4740 — op:"init", the bootstrap.
//
// The store is the source of truth and the file is its render, yet every route
// INTO the store required a parseable file to already exist: roadmap_migrate
// refused no_roadmap and so did roadmap_log op:append. So a greenfield project
// had to hand-author a conforming ants-v1 file first — markdown became primary
// again, briefly, at exactly the moment adopt-project and start-project run.
//
// The hand-authored step was also the error-prone one: a mis-cased trailer
// label is silently invisible per roadmap-format.md, so a bootstrap file could
// migrate cleanly while dropping fields. That is the worst failure available at
// the start of a project's life, which is why the skeleton is asserted against
// the REAL parser rather than eyeballed.
TEST(RoadmapMigrateVerb, Ants4740InitSkeletonIsParseableAndEmpty) {
    const QString sk = RoadmapMigrateVerb::initSkeleton(QStringLiteral("Demo"));

    // The format declaration the reader keys on. Assembled, not written whole,
    // so a tool that neutralises comment markers cannot corrupt the assertion.
    EXPECT_TRUE(sk.startsWith(QStringLiteral("<!") +
                              QStringLiteral("-- ants-roadmap-format: 1 --") +
                              QStringLiteral(">")))
        << "without the v1 marker the file is not recognised as a roadmap";
    EXPECT_TRUE(sk.contains(QStringLiteral("# Demo — Roadmap")))
        << "the project name is substituted, not left as a placeholder";

    // Parsed by the same function every consumer reads bullets through. A
    // skeleton that only LOOKS right is the failure this test exists for.
    const QVector<RoadmapParse::BulletRecord> bullets =
        RoadmapParse::parseBullets(sk);
    EXPECT_TRUE(bullets.isEmpty())
        << "init creates an empty roadmap — a seeded bullet would be work "
           "nobody queued";

    // One section, because roadmap_log's `section` needs a slug to target and
    // op:"create_section" needs an `after_section`. A sectionless skeleton
    // would be unappendable by either route, which is the state this op exists
    // to escape — so the slug is asserted, not just the heading text.
    EXPECT_TRUE(sk.contains(QStringLiteral("\n## Backlog\n")));
    EXPECT_EQ(sk.count(QStringLiteral("\n## ")), 1) << "exactly one section";
    const QVector<RoadmapParse::BulletRecord> seeded = RoadmapParse::parseBullets(
        sk + QStringLiteral("\n- 📋 [DEMO-0001] **A first item.**\n"));
    ASSERT_EQ(seeded.size(), 1)
        << "a bullet appended under the skeleton's section must parse";
    EXPECT_EQ(seeded.first().sectionSlug.toStdString(), std::string("backlog"))
        << "the slug roadmap_log's `section` argument takes";
    EXPECT_EQ(seeded.first().id.toStdString(), std::string("DEMO-0001"));

    // ANTS-4962 — no RELATIVE link. A project reaching for op:"init" is by
    // definition one with no roadmap, and such a project generally has no
    // docs/standards/ either — so a link there is dead on arrival, in the file
    // the project is told is now its source of truth. check-doc-facts then
    // reports a defect the project did not introduce and cannot fix without
    // editing a generated file, which also teaches that the file is
    // hand-editable — the one thing the store model exists to stop.
    //
    // Asserted as the absence of markdown link SYNTAX rather than of one path,
    // so a later edit cannot reintroduce the class under a different target.
    // An absolute URL is not what this forbids and is not what was there.
    static const QRegularExpression rxRelLink(
        QStringLiteral("\\[[^\\]]*\\]\\((?!https?://)[^)]+\\)"));
    const auto rel = rxRelLink.match(sk);
    EXPECT_FALSE(rel.hasMatch())
        << "the skeleton ships a relative link that cannot resolve in a "
           "project with no docs/: " << rel.captured(0).toStdString();

    // The reference itself is not dropped, only the link — the format marker
    // on line 1 is what a parser reads, and a reader still gets the name.
    EXPECT_TRUE(sk.contains(QStringLiteral("roadmap-format.md")))
        << "the standard is still named, just not linked";
}

namespace {
QString srcText(const char *name) {
    QFile f(QStringLiteral(ANTS_SRC_DIR "/") + QLatin1String(name));
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}
}  // namespace

// op:"init" over an existing roadmap refuses before it writes. The handler is
// not driven by any test, so this is a source grep.
TEST(RoadmapMigrateVerb, Ants4740InitRefusesAnExistingRoadmap) {
    const QString text = srcText("remotecontrol_roadmap_migrate.cpp");
    const qsizetype at = text.indexOf(QStringLiteral("if (op == QLatin1String(\"init\"))"));
    const qsizetype write = text.indexOf(QStringLiteral("QSaveFile w(target);"), at);
    ASSERT_GE(at, 0) << "the init branch was not found";
    ASSERT_GT(write, at) << "the skeleton write was not found";
    const QString guard = text.mid(at, write - at);
    const qsizetype check = guard.indexOf(QStringLiteral("if (!existing.isEmpty())"));
    ASSERT_GE(check, 0);
    EXPECT_TRUE(guard.contains(QStringLiteral("findRoadmapUnder(root)")));
    const qsizetype code =
        guard.indexOf(QStringLiteral("QStringLiteral(\"roadmap_exists\")"), check);
    EXPECT_GT(code, check);
    EXPECT_GT(guard.indexOf(QStringLiteral("return QJsonDocument(e);"), code), code)
        << "the refusal does not return before the write";
}

// ANTS-5671 — the skeleton's one section is `## Backlog`, which roadmap-format.md
// § 3.5.4 never selects, so an item filed there as next_step told is never
// worked. § 3.1 says to add a release block first; next_step says the same.
TEST(RoadmapMigrateVerb, Ants5671InitNextStepNamesAReleaseBlock) {
    const QString next = RoadmapMigrateVerb::initNextStep();
    EXPECT_TRUE(next.contains(QStringLiteral("op:\"create_section\"")))
        << "next_step must tell the caller to add a release block first: "
        << next.toStdString();
    EXPECT_FALSE(next.contains(QStringLiteral("section:\"backlog\"")))
        << "next_step still points appends at the never-selected backlog: "
        << next.toStdString();
    EXPECT_TRUE(next.contains(QStringLiteral("id_prefix")))
        << "§ 3.1 also says to pass id_prefix on the first append";
}

// ANTS-5671 — with no render after init the file lacks the generated-file
// notice until the first roadmap_log write, so a clone committed in that state
// does not trigger § 3.5.1's store rebuild elsewhere. The handler is not driven
// by any test (spec.md § Routing), so its wiring is a source grep, as INV-14's.
TEST(RoadmapMigrateVerb, Ants5671InitHandlerRendersAndUsesTheSeam) {
    const QString handlerPath =
        QStringLiteral(ANTS_SRC_DIR) + QStringLiteral("/remotecontrol_roadmap_migrate.cpp");
    QFile f(handlerPath);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly)) << handlerPath.toStdString();

    QStringList code;
    const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        if (line.trimmed().startsWith(QStringLiteral("//")))
            continue;
        code.append(line);
    }
    const QString text = code.join(QLatin1Char('\n'));

    const qsizetype at = text.indexOf(QStringLiteral("if (initialised)"));
    ASSERT_GE(at, 0) << "the init reply block was not found";
    const QString tail = text.mid(at);
    EXPECT_TRUE(tail.contains(QStringLiteral("cmdRoadmapLogRender(")))
        << "op:\"init\" must publish the store to the file before it replies";
    EXPECT_TRUE(tail.contains(QStringLiteral("RoadmapMigrateVerb::initNextStep()")))
        << "next_step must come from the tested seam, not a second copy";
}

// ----------------------------------------------------------------- ANTS-4492 --
//
// Vestige's roadmap is genuinely two dialects in one file: a large historical
// body of GFM task-list bullets and a small run of ants-v1 emoji bullets that
// roadmap_log itself wrote. roadmap_migrate reported a single
// sources:[{format:"github-task-list"}] and said nothing about the second
// dialect anywhere in its notes.
//
// The majority call is defensible and is NOT what these rows change. The
// silence is the defect: the minority is the only part carrying real
// [PREFIX-NNNN] ids, and it is the part the store's own writer authored, so a
// file the writer is steadily converting is exactly the case worth naming.
//
// Naming follows roadmap_query's ANTS-4604 precedent deliberately.
// `non_gfm_bullets` is NOT claimed to be ants-v1: the per-bullet tag is
// emitted for github-task-list, so the remainder is "everything else" and
// calling it a dialect would be inventing one.

// One file, both dialects — the shape the report is about.
// No `ants-roadmap-format` marker, deliberately: detectRoadmapFormat returns
// ants-v1 on that line before it examines a single bullet, so a marked file can
// never reach the mixed case at all. Vestige's carries none.
static QByteArray mixedDialectRoadmap() {
    QByteArray md =
        "# Demo — Roadmap\n"
        "\n"
        "## Work\n"
        "\n"
        "- [x] A historical checklist item.\n"
        "- [ ] A second historical checklist item.\n"
        "- [ ] A third historical checklist item.\n"
        "\n"
        "- \xF0\x9F\x93\x8B [DEMO-0001] **The one item roadmap_log wrote.**\n"
        "  Layman: A thing.\n"
        "  Kind: implement.\n"
        "  Source: test.\n";
    return md;
}

TEST(RoadmapMigrateVerb, Ants4492MixedDialectIsNamedOnTheSource) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root =
        makeProjectRoot(dir, QStringLiteral("proj"), mixedDialectRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    auto req  = request(root);
    req.dryRun = true;
    const QJsonObject env = RoadmapMigrateVerb::run(storePath, req);
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();

    const QJsonArray sources = env.value(QStringLiteral("sources")).toArray();
    ASSERT_EQ(sources.size(), 1);
    const QJsonObject src = sources.at(0).toObject();

    // The majority call is unchanged and is not what this row is about.
    EXPECT_EQ(src.value(QStringLiteral("format")).toString(),
              QStringLiteral("github-task-list"));

    EXPECT_TRUE(src.value(QStringLiteral("mixed")).toBool())
        << "the file carries both dialects and the envelope must say so — a "
           "single `format` for a demonstrably mixed file is the silence "
           "ANTS-4492 reports";
    EXPECT_EQ(src.value(QStringLiteral("gfm_bullets")).toInt(), 3);
    EXPECT_EQ(src.value(QStringLiteral("non_gfm_bullets")).toInt(), 1)
        << "the ants-v1 bullet roadmap_log authored is the minority that "
           "carries the only real id, which is why it must be counted";
}

TEST(RoadmapMigrateVerb, Ants4492UniformSourceSaysNothing) {
    // The other half of the contract, and the reason it is a separate row: the
    // keys are emitted ONLY when the file actually carries both, so every
    // uniform roadmap's envelope is byte-identical to what it was. A check
    // that fires on every project is one nobody reads.
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root =
        makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    auto req  = request(root);
    req.dryRun = true;
    const QJsonObject env = RoadmapMigrateVerb::run(storePath, req);
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();

    const QJsonObject src =
        env.value(QStringLiteral("sources")).toArray().at(0).toObject();
    EXPECT_EQ(src.value(QStringLiteral("format")).toString(),
              QStringLiteral("ants-v1"));
    EXPECT_FALSE(src.contains(QStringLiteral("mixed")));
    EXPECT_FALSE(src.contains(QStringLiteral("gfm_bullets")));
    EXPECT_FALSE(src.contains(QStringLiteral("non_gfm_bullets")));
}

// ANTS-5394 — the migrate reply lifts each id-less pass block's heading to a
// top-level `unparsed_headings[]`, with the Status line under it, so an OPEN
// item the migration left as prose is visible without reading notes_summary.
TEST(roadmap_migrate_verb, Ants5394UnparsedHeadingsReachTheTopLevel) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("unparsed"),
        "# Fixture\n\n## Passes\n\n"
        "#### Pass 43.5 A real pass\n\n- **Status**: done\n\n"
        "#### Pass 43.6 A second real pass\n\n- **Status**: todo\n\n"
        "#### FU.6 A follow-up with no pass id\n\n"
        "- **Status**: planned (2026-09-01)\n");
    ASSERT_FALSE(root.isEmpty());
    const QJsonObject env = RoadmapMigrateVerb::run(
        dir.filePath(QStringLiteral("store.sqlite")), request(root));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("unparsed_headings_count")).toInt(), 1);
    const QJsonArray rows = env.value(QStringLiteral("unparsed_headings")).toArray();
    ASSERT_EQ(rows.size(), 1) << QJsonDocument(env).toJson().toStdString();
    const QJsonObject r = rows.at(0).toObject();
    EXPECT_TRUE(r.value(QStringLiteral("heading")).toString()
                    .contains(QStringLiteral("FU.6")));
    EXPECT_TRUE(r.value(QStringLiteral("status_line")).toString()
                    .contains(QStringLiteral("planned")))
        << "the Status line under the heading shows it is open";

    // The count is on every reply, 0 included: absence would read as "this
    // build does not check" (RetroDB, 2026-09-26).
    QTemporaryDir clean;
    ASSERT_TRUE(clean.isValid());
    const QString cleanRoot = makeProjectRoot(clean, QStringLiteral("clean"),
        "# Fixture\n\n## Passes\n\n"
        "#### Pass 43.5 A real pass\n\n- **Status**: done\n\n"
        "#### Pass 43.6 A second real pass\n\n- **Status**: todo\n");
    const QJsonObject none = RoadmapMigrateVerb::run(
        clean.filePath(QStringLiteral("store.sqlite")), request(cleanRoot));
    ASSERT_TRUE(none.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(none.contains(QStringLiteral("unparsed_headings_count")))
        << "a clean migrate must still say it checked";
    EXPECT_EQ(none.value(QStringLiteral("unparsed_headings_count")).toInt(-1), 0);
    EXPECT_FALSE(none.contains(QStringLiteral("unparsed_headings")));
}

// ANTS-5374 — a migration that allocates ids under a prefix it took from the
// folder name says so, with the same advice roadmap_log gives (ANTS-5353).
// Ids are permanent, and once the prefix is in the store later appends treat
// it as chosen, so this reply is the one chance to catch it.
TEST(RoadmapMigrateVerb, Ants5374FolderPrefixIsAnnounced) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

    const QString idless = makeProjectRoot(dir, QStringLiteral("proj"), gfmRoadmap());
    ASSERT_FALSE(idless.isEmpty());
    const QJsonObject env = RoadmapMigrateVerb::run(storePath, request(idless));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_GT(env.value(QStringLiteral("ids_allocated")).toInt(), 0);
    QJsonObject guessed;
    for (const auto &w : env.value(QStringLiteral("warnings")).toArray())
        if (w.toObject().value(QStringLiteral("code")).toString() ==
            QStringLiteral("id_prefix_guessed"))
            guessed = w.toObject();
    EXPECT_EQ(guessed.value(QStringLiteral("prefix")).toString(), QStringLiteral("PROJ"))
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_TRUE(guessed.value(QStringLiteral("message")).toString()
                    .contains(QStringLiteral("project_settings")));

    // A roadmap whose ids name the prefix chose it; nothing to say.
    const QString withIds = makeProjectRoot(dir, QStringLiteral("other"), demoRoadmap());
    const QJsonObject clean =
        RoadmapMigrateVerb::run(storePath, request(withIds, QStringLiteral("other"),
                                                   QStringLiteral("Other")));
    ASSERT_TRUE(clean.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(clean.contains(QStringLiteral("warnings")))
        << QJsonDocument(clean).toJson().toStdString();
}

// ANTS-6649 row 157 — the folder-name prefix obeys the id-prefix grammar. A
// space is dropped rather than kept (`PC Games` gave `PC G`), and a folder
// with no letter in its first characters falls back to ROOT.
TEST(RoadmapMigrateVerb, Ants6649FolderPrefixObeysGrammar) {
    const struct { const char *leaf; const char *prefix; } cases[] = {
        {"PC Games", "PCGA"},
        {"2026", "ROOT"},
        {"3D_Engine", "3D_E"},   // a prefix that was already valid is kept
    };
    for (const auto &c : cases) {
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        const QString root = makeProjectRoot(dir, QString::fromUtf8(c.leaf), gfmRoadmap());
        ASSERT_FALSE(root.isEmpty());
        const QJsonObject env = RoadmapMigrateVerb::run(
            dir.filePath(QStringLiteral("store.sqlite")), request(root));
        ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
            << env.value(QStringLiteral("error")).toString().toStdString();
        QString guessed;
        for (const auto &w : env.value(QStringLiteral("warnings")).toArray())
            if (w.toObject().value(QStringLiteral("code")).toString() ==
                QStringLiteral("id_prefix_guessed"))
                guessed = w.toObject().value(QStringLiteral("prefix")).toString();
        EXPECT_EQ(guessed, QString::fromUtf8(c.prefix)) << c.leaf;
        EXPECT_TRUE(RoadmapParse::isIdPrefix(guessed)) << c.leaf;
    }
}

// ANTS-3855 INV-16 (ANTS-5287) — the verb carries the load's deletions, its
// mass_deletion refusal and the accept_deletions flag through unchanged.
namespace {

QByteArray roadmapWith(const QStringList &ids) {
    QByteArray md =
        "<!-- ants-roadmap-format: 1 -->\n\n# Demo — Roadmap\n\n## Work\n\n";
    for (const QString &id : ids) {
        md += "- \xF0\x9F\x93\x8B [" + id.toUtf8() + "] **Item " + id.toUtf8() + ".**\n"
              "  Layman: A thing.\n  Kind: implement.\n  Source: test.\n";
    }
    return md;
}

QStringList idsOf(const QJsonValue &v) {
    QStringList out;
    for (const QJsonValue &e : v.toArray())
        out << e.toString();
    return out;
}

}  // namespace

TEST(RoadmapMigrateVerb, Inv16DeletionsReachTheEnvelope) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QStringList four{QStringLiteral("DEMO-0001"), QStringLiteral("DEMO-0002"),
                           QStringLiteral("DEMO-0003"), QStringLiteral("DEMO-0004")};
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), roadmapWith(four));
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store/store.sqlite"));
    ASSERT_TRUE(QDir().mkpath(QFileInfo(storePath).absolutePath()));
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());

    // ANTS-6732 — the store already serves this project, so an item missing
    // from the file is kept unless the caller accepts deletions.
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"), roadmapWith(four.mid(0, 1))));
    const QJsonObject kept = RoadmapMigrateVerb::run(storePath, request(root));
    ASSERT_TRUE(kept.value(QStringLiteral("ok")).toBool())
        << kept.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(kept.value(QStringLiteral("items_deleted")).toInt(), 0);
    EXPECT_EQ(kept.value(QStringLiteral("items_orphaned")).toInt(), 3);
    EXPECT_TRUE(kept.value(QStringLiteral("absent_kept")).toBool());

    // Accepted: all three go, past the quarter guard, and are named.
    auto accept = request(root);
    accept.acceptDeletions = true;
    const QJsonObject taken = RoadmapMigrateVerb::run(storePath, accept);
    ASSERT_TRUE(taken.value(QStringLiteral("ok")).toBool())
        << taken.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(taken.value(QStringLiteral("items_deleted")).toInt(), 3);
    EXPECT_EQ(idsOf(taken.value(QStringLiteral("deleted_ids"))).size(), 3);
    EXPECT_TRUE(taken.contains(QStringLiteral("deleted_ids_truncated")));
    EXPECT_FALSE(taken.value(QStringLiteral("absent_kept")).toBool());
}

// ANTS-7021 — a fresh migration names a table row holding `\\`; a re-run on a
// project the store already serves does not, since the render wrote that file.
TEST(RoadmapMigrateVerb, Ants7021DoubleBackslashNotedOnlyOnAFreshMigration) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QByteArray md = demoRoadmap() +
        "\n"
        "| Lane | Note |\n"
        "|---|---|\n"
        "| path | C:\\\\dir |\n";
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), md);
    ASSERT_FALSE(root.isEmpty());
    const QString storePath = dir.filePath(QStringLiteral("store/store.sqlite"));
    ASSERT_TRUE(QDir().mkpath(QFileInfo(storePath).absolutePath()));
    const auto count = [](const QJsonObject &env) {
        return env.value(QStringLiteral("notes_summary")).toObject()
            .value(QStringLiteral("double_backslash_cell")).toInt();
    };

    const QJsonObject fresh = RoadmapMigrateVerb::run(storePath, request(root));
    ASSERT_TRUE(fresh.value(QStringLiteral("ok")).toBool())
        << fresh.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(count(fresh), 1);

    const QJsonObject again = RoadmapMigrateVerb::run(storePath, request(root));
    ASSERT_TRUE(again.value(QStringLiteral("ok")).toBool())
        << again.value(QStringLiteral("error")).toString().toStdString();
    ASSERT_TRUE(again.value(QStringLiteral("store_backed")).toBool());
    EXPECT_EQ(count(again), 0);
}

// ANTS-4656 — INV-10's fourth leg. Two items lose their declared `Kind:` on a
// re-run, so the load raises one `field_conflict` per item on one column. With
// the id in Note::id rather than in `detail`, the two collapse into ONE row
// whose samples are the ids; the notes carry no line, so `sample_lines` is
// left out rather than emitted as zeros.
TEST(RoadmapMigrateVerb, Inv10FieldConflictsOnOneColumnCollapseWithSampleIds) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto roadmap = [](bool withKind) {
        QByteArray md =
            "<!-- ants-roadmap-format: 1 -->\n"
            "\n"
            "# Demo — Roadmap\n"
            "\n"
            "## Work\n"
            "\n";
        for (const char *id : {"DEMO-0001", "DEMO-0002"}) {
            md += "- \xF0\x9F\x93\x8B [";
            md += id;
            md += "] **Item ";
            md += id;
            md += ".**\n  Layman: A thing.\n";
            if (withKind) md += "  Kind: fix.\n";
            md += "  Source: test.\n";
        }
        return md;
    };
    const QString root = makeProjectRoot(dir, QStringLiteral("conf"), roadmap(true));
    ASSERT_FALSE(root.isEmpty());
    const QString store = dir.filePath(QStringLiteral("store.sqlite"));
    const QJsonObject first = RoadmapMigrateVerb::run(store, request(root));
    ASSERT_TRUE(first.value(QStringLiteral("ok")).toBool())
        << first.value(QStringLiteral("error")).toString().toStdString();

    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"), roadmap(false)));
    const QJsonObject env = RoadmapMigrateVerb::run(store, request(root));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();

    QJsonArray conflictRows;
    for (const QJsonValue &v : env.value(QStringLiteral("notes")).toArray())
        if (v.toObject().value(QStringLiteral("code")).toString()
            == QLatin1String("field_conflict"))
            conflictRows.append(v);
    ASSERT_EQ(conflictRows.size(), 1) << "one column's conflicts must collapse";
    const QJsonObject row = conflictRows.first().toObject();
    EXPECT_EQ(row.value(QStringLiteral("detail")).toString(), QStringLiteral("kind"));
    EXPECT_EQ(row.value(QStringLiteral("count")).toInt(), 2);
    EXPECT_EQ(row.value(QStringLiteral("sample_ids")).toArray(),
              (QJsonArray{QStringLiteral("DEMO-0001"), QStringLiteral("DEMO-0002")}));
    EXPECT_FALSE(row.contains(QStringLiteral("sample_lines")))
        << "load notes have no line, and [0, 0] names nothing";
    EXPECT_FALSE(row.contains(QStringLiteral("id")));
    EXPECT_FALSE(row.contains(QStringLiteral("line")));

    // A row of one keeps its note's id.
    QByteArray one = roadmap(true);
    one.replace("  Kind: fix.\n  Source: test.\n- ", "  Source: test.\n- ");
    ASSERT_NE(one, roadmap(true));
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"), one));
    const QJsonObject lone = RoadmapMigrateVerb::run(store, request(root));
    int seen = 0;
    for (const QJsonValue &v : lone.value(QStringLiteral("notes")).toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value(QStringLiteral("code")).toString() != QLatin1String("field_conflict"))
            continue;
        ++seen;
        EXPECT_EQ(o.value(QStringLiteral("count")).toInt(), 1);
        EXPECT_EQ(o.value(QStringLiteral("id")).toString(), QStringLiteral("DEMO-0001"));
    }
    EXPECT_EQ(seen, 1) << QJsonDocument(lone).toJson().toStdString();
}

// ANTS-7456 — the weak-key search that also records ambiguity says so in its
// name, and source-drift detection uses a neutral stop helper rather than the
// Layman one.
TEST(RoadmapMigrateVerb, Ants7456NamesSayWhatTheyDo) {
    const QString load = srcText("roadmapmigrateload.cpp");
    ASSERT_FALSE(load.isEmpty());
    EXPECT_FALSE(load.contains(QStringLiteral("weakKeyCandidates =")));
    EXPECT_FALSE(load.contains(QStringLiteral("laymanForStore")));
}

// ANTS-7415 — run() and loadInOpenTransaction() share one discover-and-plan
// step; the roadmap_busy refusal has one builder; walkSource's late append to
// an item body is one named step.
TEST(RoadmapMigrateVerb, Ants7415PipelineAndBusyRefusalHaveOneOwner) {
    const QString verb = srcText("roadmapmigrateverb.cpp");
    ASSERT_FALSE(verb.isEmpty());
    for (const char *step : {"RoadmapMigrate::findRoadmaps(", "ProjectSettings::idFormatFor(",
                             "RoadmapMigrate::validatePaths("})
        EXPECT_EQ(verb.count(QLatin1String(step)), 1) << step;

    const QString busy = verb + srcText("remotecontrol_roadmap_migrate.cpp")
                       + srcText("mcprefusal.h");
    EXPECT_EQ(busy.count(QStringLiteral("QStringLiteral(\"roadmap_busy\")")), 1);

    // walkSource() itself writes no item body; appendFenceToItem() does.
    const QString walk = srcText("roadmapmigrate.cpp");
    const qsizetype from = walk.indexOf(QStringLiteral("\nvoid walkSource("));
    ASSERT_GE(from, 0);
    const qsizetype to = walk.indexOf(QStringLiteral("\n}\n"), from);
    ASSERT_GT(to, from);
    EXPECT_FALSE(walk.mid(from, to - from).contains(QStringLiteral("body.append(")));
}

// ANTS-7429 (F296) — cmdRoadmapMigrate reads op, dry_run, project_name and
// export_slug from the request once each; every branch uses those values.
TEST(RoadmapMigrateVerb, Ants7429EachRequestFieldReadOnce) {
    const QString handler = srcText("remotecontrol_roadmap_migrate.cpp");
    ASSERT_FALSE(handler.isEmpty());
    for (const char *field : {"op", "dry_run", "project_name", "export_slug"}) {
        const QString read = QStringLiteral("req.value(QStringLiteral(\"%1\"))")
                                 .arg(QLatin1String(field));
        EXPECT_EQ(handler.count(read), 1) << field;
    }
}

// ANTS-8072 — a file in a dialect the store does not serve, migrated over a
// served project, deletes nothing the store holds.
TEST(RoadmapMigrateVerb, Ants8072UnservedFileOverAServedProjectKeepsItsItems) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());
    ASSERT_TRUE(writeFile(root + QStringLiteral("/ROADMAP.md"),
                          "# Demo\n\n## Work\n\n- [ ] Something else.\n- [x] Done.\n"));

    const QJsonObject env = RoadmapMigrateVerb::run(storePath, request(root));
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_TRUE(env.value(QStringLiteral("absent_kept")).toBool());
}

// ANTS-8072 — deregistering frees no root, so the refusal does not say so.
TEST(RoadmapMigrateVerb, Ants8072RerootNamesARemedyForADeregisteredHolder) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString moved = migrateThenMove(dir, storePath);
    ASSERT_FALSE(moved.isEmpty());
    const QString other = makeProjectRoot(dir, QStringLiteral("other"), demoRoadmap());
    ASSERT_TRUE(RoadmapMigrateVerb::run(
        storePath, request(other, QStringLiteral("other"), QStringLiteral("Other")))
                    .value(QStringLiteral("ok")).toBool());
    RoadmapMigrateVerb::DeregisterRequest d;
    d.projectRoot = other;
    d.confirm     = true;
    ASSERT_TRUE(RoadmapMigrateVerb::deregister(storePath, d)
                    .value(QStringLiteral("ok")).toBool());

    const QString error = RoadmapMigrateVerb::reroot(storePath, rerootReq(other))
                              .value(QStringLiteral("error")).toString();
    EXPECT_FALSE(error.contains(QStringLiteral("deregister that one first"))) << error.toStdString();
    EXPECT_TRUE(error.contains(QStringLiteral("another folder"))) << error.toStdString();
}

// ANTS-8072 — op:"init" writes nothing for a root the store already holds, nor
// through a symlink. Source grep, as the handler is not driven here.
TEST(RoadmapMigrateVerb, Ants8072InitRefusesAHeldRootAndASymlink) {
    const QString text = srcText("remotecontrol_roadmap_migrate.cpp");
    const qsizetype at = text.indexOf(QStringLiteral("if (op == QLatin1String(\"init\"))"));
    const qsizetype write = text.indexOf(QStringLiteral("QSaveFile w(target);"), at);
    ASSERT_GE(at, 0);
    ASSERT_GT(write, at);
    const QString guard = text.mid(at, write - at);
    EXPECT_TRUE(guard.contains(QStringLiteral("readProjectByRoot(root")));
    EXPECT_TRUE(guard.contains(QStringLiteral("QFileInfo(target).isSymLink()")));
}

// ANTS-8083 — /tmp stays a throwaway root when TMPDIR points elsewhere.
TEST(RoadmapMigrateVerb, Ants8083TmpIsTransientWhateverTmpdirSays) {
    QTemporaryDir scratch;
    ASSERT_TRUE(scratch.isValid());
    ants_test::XdgGuard env;
    env.setEnv("TMPDIR", scratch.path().toLocal8Bit());
    EXPECT_TRUE(RoadmapMigrateVerb::isTransientRoot(
        QFileInfo(QStringLiteral("/tmp")).canonicalFilePath() + QStringLiteral("/elsewhere")));
}

// ANTS-8083 — a name set between rename's first read and its hold is kept.
TEST(RoadmapMigrateVerb, Ants8083RenameKeepsANameSetWhileWaiting) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));
    const QString root = makeProjectRoot(dir, QStringLiteral("proj"), demoRoadmap());
    ASSERT_TRUE(RoadmapMigrateVerb::run(storePath, request(root))
                    .value(QStringLiteral("ok")).toBool());
    auto req = renameReq(root, QStringLiteral("renamed"));
    req.holdRoot = [&](const QString &) {
        auto store = openStore(storePath, RoadmapStore::Access::Interactive);
        const auto row = store->readProjectByRoot(root);
        return row && store->setProjectIdentity(row->projectId, row->exportSlug,
                                                QStringLiteral("Theirs"));
    };
    const QJsonObject env = RoadmapMigrateVerb::rename(storePath, req);
    ASSERT_TRUE(env.value(QStringLiteral("renamed")).toBool())
        << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("project_name")).toString(), QStringLiteral("Theirs"));
}
