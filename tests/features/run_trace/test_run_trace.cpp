// Feature-conformance test for ANTS-5299 — the run_trace verb.
// Contract: tests/features/run_trace/spec.md.
//
// Every case drives the RunTraceVerb seam against a QTemporaryDir, with the
// clock, the random source and the state directory passed in. INV-14 alone is
// a source scrape, because the provider registry is private.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include "doclint.h"
#include "fileturn.h"
#include "runtraceverb.h"
#include "remotecontrol.h"
#include "sessioncostverb.h"
#include "../../_support/xdg_guard.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTimeZone>

#include <fstream>
#include <sstream>

#include <sys/file.h>
#include <unistd.h>

namespace {

QString header() { return QStringLiteral("| Run | Date | Subject | Lanes | Outcome |"); }

struct Fixture {
    QTemporaryDir dir;
    RunTraceVerb::Paths paths;

    bool init() {
        if (!dir.isValid())
            return false;
        const QString root = dir.filePath(QStringLiteral("proj"));
        const QString state = dir.filePath(QStringLiteral("state"));
        if (!QDir().mkpath(root) || !QDir().mkpath(state))
            return false;
        paths.root = QDir(root).canonicalPath();
        paths.indexRel = QStringLiteral("docs/reviews/gate-log.md");
        paths.stateDir = state;
        return true;
    }
    QString index() const { return paths.root + QLatin1Char('/') + paths.indexRel; }
    QString at(const QString &rel) const { return paths.root + QLatin1Char('/') + rel; }
};

// Noon local time, so the local date is 2026-09-24 in every timezone.
QDateTime kNow() {
    return QDateTime(QDate(2026, 9, 24), QTime(12, 0, 0));
}

std::function<quint32()> seq(QList<quint32> values) {
    auto state = std::make_shared<QList<quint32>>(std::move(values));
    return [state]() -> quint32 {
        if (state->isEmpty())
            return 0xbeefu;
        return state->takeFirst();
    };
}

QString readAll(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.readAll());
}

bool writeAll(const QString &path, const QString &text) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    f.write(text.toUtf8());
    return true;
}

// Every file under `dir`, path → content. Two snapshots comparing equal is
// "nothing was written".
QMap<QString, QString> snapshot(const QString &dir) {
    QMap<QString, QString> out;
    QDirIterator it(dir, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString p = it.next();
        out.insert(p, readAll(p));
    }
    return out;
}

QString startId(Fixture &fx, const QString &kind = QStringLiteral("G"),
                const QString &subject = QStringLiteral("docs/specs/x.md")) {
    const QJsonObject r = RunTraceVerb::start(fx.paths, kind, subject, kNow(),
                                              false, seq({0xa3f1u}));
    return r.value(QStringLiteral("ok")).toBool()
               ? r.value(QStringLiteral("id")).toString() : QString();
}

QJsonObject finishWith(Fixture &fx, const QString &id, QJsonObject args,
                       bool dryRun = false, const QString &transcript = {}) {
    RunTraceVerb::FinishRequest req;
    req.id = id;
    req.args = std::move(args);
    req.transcriptPath = transcript;
    req.dryRun = dryRun;
    return RunTraceVerb::finish(fx.paths, req);
}

QJsonObject basicArgs(int lanes = 3) {
    QJsonObject a;
    a[QStringLiteral("lanes")] = lanes;
    a[QStringLiteral("outcome")] = QStringLiteral("complete, 2 findings fixed");
    a[QStringLiteral("detail")] = QStringLiteral("# Run\n\nLanes read it.\n");
    return a;
}

QString code(const QJsonObject &r) { return r.value(QStringLiteral("code")).toString(); }

// UTC ISO stamp in the harness's shape.
QString utcStamp(const QDateTime &t) {
    return t.toUTC().toString(Qt::ISODateWithMs);
}

}  // namespace

// INV-1
TEST(RunTrace, StartMintsIdAndWritesNoTrackedFile) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const auto before = snapshot(fx.paths.root);
    const QJsonObject r = RunTraceVerb::start(fx.paths, QStringLiteral("C"),
                                              QStringLiteral("src/"), kNow(),
                                              false, seq({0x00a3u}));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << code(r).toStdString();
    const QString id = r.value(QStringLiteral("id")).toString();
    EXPECT_TRUE(QRegularExpression(QStringLiteral("^[GCVEFRAL]-\\d{8}-[0-9a-f]{4}$"))
                    .match(id).hasMatch()) << id.toStdString();
    EXPECT_EQ(id, QStringLiteral("C-20260924-00a3"));
    EXPECT_EQ(snapshot(fx.paths.root), before);
    EXPECT_TRUE(QFile::exists(fx.paths.stateDir + QLatin1Char('/') + id
                              + QStringLiteral(".json")));

    for (const QString &k : {QStringLiteral("X"), QStringLiteral(""),
                             QStringLiteral("GC")}) {
        EXPECT_EQ(code(RunTraceVerb::start(fx.paths, k, QStringLiteral("s"), kNow(),
                                           false, seq({1u}))),
                  QStringLiteral("bad_args")) << k.toStdString();
    }
    EXPECT_EQ(code(RunTraceVerb::start(fx.paths, QStringLiteral("G"), QString(),
                                       kNow(), false, seq({1u}))),
              QStringLiteral("bad_args"));
    EXPECT_EQ(code(RunTraceVerb::start(fx.paths, QStringLiteral("G"),
                                       QStringLiteral("a\nb"), kNow(), false,
                                       seq({1u}))),
              QStringLiteral("bad_args"));
    // ANTS-6637 — a tab would add a column to the run-costs.tsv row.
    EXPECT_EQ(code(RunTraceVerb::start(fx.paths, QStringLiteral("G"),
                                       QStringLiteral("a\tb"), kNow(), false,
                                       seq({1u}))),
              QStringLiteral("bad_args"));
}

// INV-2
TEST(RunTrace, StartRedrawsOnCollision) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    ASSERT_TRUE(writeAll(fx.index(),
        QStringLiteral("Genre: record\n\n") + header()
        + QStringLiteral("\n|---|---|---|---|---|\n"
                         "| G-20260924-a3f1 | 2026-09-24 | x | 1 | done |\n")));
    const QJsonObject r = RunTraceVerb::start(fx.paths, QStringLiteral("G"),
                                              QStringLiteral("x"), kNow(), false,
                                              seq({0xa3f1u, 0x0042u}));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(r.value(QStringLiteral("id")).toString(),
              QStringLiteral("G-20260924-0042"));
}

// INV-3
TEST(RunTrace, FinishRequiresLanes) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const QString id = startId(fx);
    ASSERT_FALSE(id.isEmpty());

    QJsonObject a = basicArgs();
    a.remove(QStringLiteral("lanes"));
    EXPECT_EQ(code(finishWith(fx, id, a)), QStringLiteral("missing_field"));
    a[QStringLiteral("lanes")] = -1;
    EXPECT_EQ(code(finishWith(fx, id, a)), QStringLiteral("bad_args"));
    a[QStringLiteral("lanes")] = 1.5;
    EXPECT_EQ(code(finishWith(fx, id, a)), QStringLiteral("bad_args"));
    a[QStringLiteral("lanes")] = QStringLiteral("3");
    EXPECT_EQ(code(finishWith(fx, id, a)), QStringLiteral("bad_args"));
    EXPECT_FALSE(QFile::exists(fx.index()));

    const QJsonObject ok = finishWith(fx, id, basicArgs(0));
    ASSERT_TRUE(ok.value(QStringLiteral("ok")).toBool()) << code(ok).toStdString();
    EXPECT_TRUE(readAll(fx.index()).contains(
        QStringLiteral("| %1 | 2026-09-24 | docs/specs/x.md | 0 | ").arg(id)));
}

// INV-4
TEST(RunTrace, FinishCreatesIndexWithHeader) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const QString id = startId(fx);
    const QJsonObject r = finishWith(fx, id, basicArgs(3));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << code(r).toStdString();
    const QString text = readAll(fx.index());
    EXPECT_TRUE(text.startsWith(QStringLiteral("Genre: record\n")));
    EXPECT_TRUE(text.contains(header() + QLatin1Char('\n')));
    const QString row = QStringLiteral(
        "| %1 | 2026-09-24 | docs/specs/x.md | 3 | complete, 2 findings fixed |").arg(id);
    EXPECT_TRUE(text.contains(row + QLatin1Char('\n'))) << text.toStdString();
    EXPECT_EQ(r.value(QStringLiteral("row")).toString(), row);

    // A second run appends below the first, inside the table.
    const QJsonObject r2 = RunTraceVerb::start(fx.paths, QStringLiteral("V"),
                                               QStringLiteral("feature"), kNow(),
                                               false, seq({0x0001u}));
    finishWith(fx, r2.value(QStringLiteral("id")).toString(), basicArgs(1));
    const QStringList lines = readAll(fx.index()).split(QLatin1Char('\n'));
    const int a = lines.indexOf(row);
    ASSERT_GE(a, 0);
    EXPECT_TRUE(lines.value(a + 1).startsWith(QStringLiteral("| V-20260924-0001 |")));
}

// INV-5
TEST(RunTrace, ForeignIndexIsRefused) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    ASSERT_TRUE(writeAll(fx.index(), QStringLiteral(
        "# Log\n\n| id | when |\n|---|---|\n| G-1 | today |\n")));
    const QString id = startId(fx);
    const auto before = snapshot(fx.paths.root);
    const QJsonObject r = finishWith(fx, id, basicArgs());
    EXPECT_EQ(code(r), QStringLiteral("format_mismatch"));
    EXPECT_EQ(snapshot(fx.paths.root), before);
}

// INV-6
TEST(RunTrace, CellsCannotBreakTheRow) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const QString id = startId(fx, QStringLiteral("G"), QStringLiteral("a|b.md"));
    QJsonObject a = basicArgs();
    a[QStringLiteral("outcome")] = QStringLiteral("one\ntwo");
    EXPECT_EQ(code(finishWith(fx, id, a)), QStringLiteral("bad_args"));
    a[QStringLiteral("outcome")] = QStringLiteral("x | y");
    ASSERT_TRUE(finishWith(fx, id, a).value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(readAll(fx.index()).contains(
        QStringLiteral("| %1 | 2026-09-24 | a\\|b.md | 3 | x \\| y |").arg(id)));
}

// INV-7
TEST(RunTrace, DetailFileBesideTheRow) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const QString id = startId(fx);
    ASSERT_TRUE(finishWith(fx, id, basicArgs()).value(QStringLiteral("ok")).toBool());
    const QString detail = readAll(fx.at(QStringLiteral("docs/reviews/%1.md").arg(id)));
    EXPECT_TRUE(detail.startsWith(QStringLiteral("Genre: record\n")));
    EXPECT_TRUE(detail.contains(QStringLiteral("Lanes read it.")));

    // No `detail`, file already there → accepted untouched.
    const QJsonObject s2 = RunTraceVerb::start(fx.paths, QStringLiteral("E"),
                                               QStringLiteral("y"), kNow(), false,
                                               seq({0x0002u}));
    const QString id2 = s2.value(QStringLiteral("id")).toString();
    const QString own = QStringLiteral("Genre: record\n\nmine\n");
    ASSERT_TRUE(writeAll(fx.at(QStringLiteral("docs/reviews/%1.md").arg(id2)), own));
    QJsonObject a = basicArgs(0);
    a.remove(QStringLiteral("detail"));
    ASSERT_TRUE(finishWith(fx, id2, a).value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(readAll(fx.at(QStringLiteral("docs/reviews/%1.md").arg(id2))), own);

    // No `detail` and no file → missing_field.
    const QJsonObject s3 = RunTraceVerb::start(fx.paths, QStringLiteral("E"),
                                               QStringLiteral("z"), kNow(), false,
                                               seq({0x0003u}));
    EXPECT_EQ(code(finishWith(fx, s3.value(QStringLiteral("id")).toString(), a)),
              QStringLiteral("missing_field"));
}

// INV-8
TEST(RunTrace, CostNeedsCoverageAndCountsEachMessageOnce) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const QJsonObject s = RunTraceVerb::start(fx.paths, QStringLiteral("G"),
                                              QStringLiteral("docs/specs/x.md"),
                                              kNow(), false, seq({0x0010u}));
    const QString id = s.value(QStringLiteral("id")).toString();
    const QString started = s.value(QStringLiteral("started_at")).toString();
    ASSERT_FALSE(started.isEmpty());

    // One turn before the start, one message split over two lines after it
    // (identical usage, as the harness writes them), and one more message.
    const auto line = [](const QString &ts, const QString &mid, int in, int cc,
                         int out, int cr) {
        QJsonObject u{{QStringLiteral("input_tokens"), in},
                      {QStringLiteral("cache_creation_input_tokens"), cc},
                      {QStringLiteral("output_tokens"), out},
                      {QStringLiteral("cache_read_input_tokens"), cr}};
        QJsonObject m{{QStringLiteral("id"), mid}, {QStringLiteral("usage"), u}};
        QJsonObject e{{QStringLiteral("type"), QStringLiteral("assistant")},
                      {QStringLiteral("timestamp"), ts},
                      {QStringLiteral("message"), m}};
        return QString::fromUtf8(QJsonDocument(e).toJson(QJsonDocument::Compact));
    };
    const QString before = utcStamp(kNow().addSecs(-60));
    const QString after = utcStamp(kNow().addSecs(60));
    const QString transcript = fx.dir.filePath(QStringLiteral("t.jsonl"));
    ASSERT_TRUE(writeAll(transcript,
        line(before, QStringLiteral("m0"), 1000, 1000, 1000, 1000) + '\n'
        + line(after, QStringLiteral("m1"), 10, 20, 30, 400) + '\n'
        + line(after, QStringLiteral("m1"), 10, 20, 30, 400) + '\n'
        + QStringLiteral("{\"type\":\"user\"}\n")
        + line(after, QStringLiteral("m2"), 1, 2, 3, 40) + '\n'));

    QJsonObject cost{{QStringLiteral("kind"), QStringLiteral("spec")},
                     {QStringLiteral("loop"), 1},
                     {QStringLiteral("dismissed"), 0},
                     {QStringLiteral("executed"), QStringLiteral("yes")},
                     {QStringLiteral("outcome"), QStringLiteral("complete")},
                     {QStringLiteral("arm"), QStringLiteral("draft")}};
    QJsonObject a = basicArgs(3);
    a[QStringLiteral("cost")] = cost;
    EXPECT_EQ(code(finishWith(fx, id, a, false, transcript)),
              QStringLiteral("coverage_required"));

    cost[QStringLiteral("verified")] = 2;
    a[QStringLiteral("cost")] = cost;
    a[QStringLiteral("lanes")] = 0;
    EXPECT_EQ(code(finishWith(fx, id, a, false, transcript)), QStringLiteral("bad_args"));
    a[QStringLiteral("lanes")] = 3;

    const QString tsv = fx.at(QStringLiteral("docs/reviews/run-costs.tsv"));
    ASSERT_TRUE(writeAll(tsv, QStringLiteral("date\tsubject\n")));
    const auto snap = snapshot(fx.paths.root);
    EXPECT_EQ(code(finishWith(fx, id, a, false, transcript)),
              QStringLiteral("format_mismatch"));
    EXPECT_EQ(snapshot(fx.paths.root), snap);
    QFile::remove(tsv);

    const QJsonObject r = finishWith(fx, id, a, false, transcript);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << code(r).toStdString()
        << r.value(QStringLiteral("error")).toString().toStdString();
    const QJsonObject c = r.value(QStringLiteral("cost_row")).toObject();
    EXPECT_EQ(c.value(QStringLiteral("new_tokens")).toInt(), 10 + 20 + 30 + 1 + 2 + 3);
    EXPECT_EQ(c.value(QStringLiteral("cache_reads")).toInt(), 400 + 40);
    EXPECT_EQ(c.value(QStringLiteral("messages_counted")).toInt(), 2);
    EXPECT_EQ(c.value(QStringLiteral("duplicate_lines_skipped")).toInt(), 1);
    const QStringList rows = readAll(tsv).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    ASSERT_EQ(rows.size(), 2);
    EXPECT_EQ(rows[0], QStringLiteral("date\tarm\tsubject\tkind\tloop\tagents\t"
                                      "new_tokens\tcache_reads\tverified\t"
                                      "dismissed\texecuted\toutcome"));
    EXPECT_EQ(rows[1], QStringLiteral("2026-09-24\tdraft\tdocs/specs/x.md\tspec\t1\t3\t"
                                      "66\t440\t2\t0\tyes\tcomplete"));
}

// INV-9
TEST(RunTrace, OneRowPerId) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const QString id = startId(fx);
    ASSERT_TRUE(finishWith(fx, id, basicArgs()).value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(code(finishWith(fx, id, basicArgs())), QStringLiteral("already_recorded"));
    EXPECT_EQ(code(finishWith(fx, QStringLiteral("G-20260924-ffff"), basicArgs())),
              QStringLiteral("not_found"));
}

// INV-10
TEST(RunTrace, DryRunWritesNothing) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const auto rootBefore = snapshot(fx.paths.root);
    const auto stateBefore = snapshot(fx.paths.stateDir);
    const QJsonObject s = RunTraceVerb::start(fx.paths, QStringLiteral("G"),
                                              QStringLiteral("x"), kNow(), true,
                                              seq({0x0005u}));
    EXPECT_TRUE(s.value(QStringLiteral("ok")).toBool());
    EXPECT_TRUE(s.value(QStringLiteral("dry_run")).toBool());
    EXPECT_EQ(snapshot(fx.paths.root), rootBefore);
    EXPECT_EQ(snapshot(fx.paths.stateDir), stateBefore);

    const QString id = startId(fx);
    const auto root2 = snapshot(fx.paths.root);
    const auto state2 = snapshot(fx.paths.stateDir);
    const QJsonObject f = finishWith(fx, id, basicArgs(), true);
    EXPECT_TRUE(f.value(QStringLiteral("ok")).toBool()) << code(f).toStdString();
    EXPECT_TRUE(f.value(QStringLiteral("dry_run")).toBool());
    EXPECT_FALSE(f.value(QStringLiteral("row")).toString().isEmpty());
    EXPECT_EQ(snapshot(fx.paths.root), root2);
    EXPECT_EQ(snapshot(fx.paths.stateDir), state2);
}

// INV-11
TEST(RunTrace, GetReportsThreeStates) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const QString id = startId(fx);
    QJsonObject g = RunTraceVerb::get(fx.paths, id);
    EXPECT_TRUE(g.value(QStringLiteral("found")).toBool());
    EXPECT_EQ(g.value(QStringLiteral("state")).toString(), QStringLiteral("pending"));
    EXPECT_EQ(g.value(QStringLiteral("subject")).toString(), QStringLiteral("docs/specs/x.md"));

    ASSERT_TRUE(finishWith(fx, id, basicArgs(2)).value(QStringLiteral("ok")).toBool());
    g = RunTraceVerb::get(fx.paths, id);
    EXPECT_EQ(g.value(QStringLiteral("state")).toString(), QStringLiteral("recorded"));
    const QJsonObject row = g.value(QStringLiteral("row")).toObject();
    EXPECT_EQ(row.value(QStringLiteral("run")).toString(), id);
    EXPECT_EQ(row.value(QStringLiteral("date")).toString(), QStringLiteral("2026-09-24"));
    EXPECT_EQ(row.value(QStringLiteral("lanes")).toString(), QStringLiteral("2"));
    EXPECT_EQ(row.value(QStringLiteral("outcome")).toString(),
              QStringLiteral("complete, 2 findings fixed"));

    g = RunTraceVerb::get(fx.paths, QStringLiteral("G-20260924-ffff"));
    EXPECT_TRUE(g.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(g.value(QStringLiteral("found")).toBool());
}

// INV-12
TEST(RunTrace, GateLogKeyIsHonoured) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    QString warn, err;
    EXPECT_EQ(RunTraceVerb::resolveIndex(fx.paths.root, &warn, &err),
              QStringLiteral("docs/reviews/gate-log.md"));
    EXPECT_TRUE(warn.isEmpty());

    ASSERT_TRUE(writeAll(fx.at(QStringLiteral(".claude/workflow.json")),
                         QStringLiteral("{\"gate_log\": \"records/trace.md\"}")));
    EXPECT_EQ(RunTraceVerb::resolveIndex(fx.paths.root, &warn, &err),
              QStringLiteral("records/trace.md"));

    ASSERT_TRUE(writeAll(fx.at(QStringLiteral(".claude/workflow.json")),
                         QStringLiteral("{not json")));
    warn.clear();
    EXPECT_EQ(RunTraceVerb::resolveIndex(fx.paths.root, &warn, &err),
              QStringLiteral("docs/reviews/gate-log.md"));
    EXPECT_FALSE(warn.isEmpty());

    ASSERT_TRUE(writeAll(fx.at(QStringLiteral(".claude/workflow.json")),
                         QStringLiteral("{\"gate_log\": \"../outside.md\"}")));
    err.clear();
    EXPECT_TRUE(RunTraceVerb::resolveIndex(fx.paths.root, &warn, &err).isEmpty());
    EXPECT_FALSE(err.isEmpty());

    // The root is the git top level, as gate-record finds it.
    ASSERT_TRUE(QDir().mkpath(fx.at(QStringLiteral(".git"))));
    ASSERT_TRUE(QDir().mkpath(fx.at(QStringLiteral("a/b"))));
    EXPECT_EQ(RunTraceVerb::projectRootFor(fx.at(QStringLiteral("a/b"))), fx.paths.root);
}

// INV-13
TEST(RunTrace, TranscriptIsNamedNeverGuessed) {
    EXPECT_EQ(RunTraceVerb::transcriptForSession(
                  {QStringLiteral("/h/.claude/projects")},
                  QStringLiteral("/mnt/Games/Ants_Terminal"),
                  QStringLiteral("d6db5ea4-7c86-43a5-b5c9-77937072a3e9")),
              QStringLiteral("/h/.claude/projects/-mnt-Games-Ants-Terminal/"
                             "d6db5ea4-7c86-43a5-b5c9-77937072a3e9.jsonl"));
    // ANTS-5952 — a non-ASCII letter folds to '-', as session_cost folds it.
    EXPECT_EQ(RunTraceVerb::transcriptForSession(
                  {QStringLiteral("/h/.claude/projects")},
                  QStringLiteral("/mnt/Café"), QStringLiteral("abcdef12")),
              QStringLiteral("/h/.claude/projects/-mnt-Caf-/abcdef12.jsonl"));
    EXPECT_TRUE(RunTraceVerb::transcriptForSession(
                    {QStringLiteral("/h/.claude/projects")}, QStringLiteral("/x"),
                    QStringLiteral("../../etc/passwd")).isEmpty());

    QTemporaryDir d;
    ASSERT_TRUE(d.isValid());
    const QString projects = d.filePath(QStringLiteral("projects"));
    const QString inside = projects + QStringLiteral("/p/s.jsonl");
    ASSERT_TRUE(writeAll(inside, QStringLiteral("{}\n")));
    const QString outside = d.filePath(QStringLiteral("s.jsonl"));
    ASSERT_TRUE(writeAll(outside, QStringLiteral("{}\n")));
    EXPECT_TRUE(RunTraceVerb::transcriptAllowed(inside, {projects}));
    EXPECT_FALSE(RunTraceVerb::transcriptAllowed(outside, {projects}));
    EXPECT_FALSE(RunTraceVerb::transcriptAllowed(projects + QStringLiteral("/p/../../s.jsonl"),
                                                 {projects}));

    // No code path guesses: the seam has no "newest transcript" helper at all.
    std::ifstream f(ANTS_SRC_DIR "/runtraceverb.cpp");
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string src = ss.str();
    ASSERT_FALSE(src.empty());
    EXPECT_EQ(src.find("st_mtime"), std::string::npos);
    EXPECT_EQ(src.find("QDir::Time"), std::string::npos);
    EXPECT_EQ(src.find("lastModified"), std::string::npos);
    EXPECT_EQ(src.find("fileTime"), std::string::npos);
    // session_cost's run() is where a newest transcript gets picked.
    EXPECT_EQ(src.find("SessionCost::run("), std::string::npos);
}

// INV-14
TEST(RunTrace, RegisteredRequiredWithStrictSchema) {
    const auto slurp = [](const char *rel) {
        std::ifstream f(std::string(ANTS_SRC_DIR) + rel);
        std::stringstream ss;
        ss << f.rdbuf();
        return ss.str();
    };
    // ANTS-4932 § 2.3 — project-scoped verbs are registered in the shared list.
    const std::string mw = slurp("/mcptoolregistry.cpp");
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(mw.empty());
    ASSERT_FALSE(ci.empty());
    // The registration statement, up to its terminating `;`.
    const std::string reg =
        ants_test::regionBetween(mw, "registerToolProvider(\"run_trace\"", ";");
    ASSERT_FALSE(reg.empty());
    EXPECT_NE(reg.find("CallerCwdContract::Required"), std::string::npos);
    EXPECT_NE(ci.find("toolName == QStringLiteral(\"run_trace\"))"), std::string::npos);
    const auto schema = ci.find("t[\"name\"] = \"run_trace\";");
    ASSERT_NE(schema, std::string::npos);
    const auto end = ci.find("tools.append(t);", schema);
    ASSERT_NE(end, std::string::npos);
    // Strictness is set once for every descriptor (ANTS-6934).
    EXPECT_NE(ants_test::slurpFunctionBody(ci, "QSet<QString> ClaudeIntegration::decorateToolDescriptors(")
                  .find("schema[QStringLiteral(\"additionalProperties\")] = false;"),
              std::string::npos);
}

// ANTS-6271 — a session_id resolves as session_cost resolves it: every
// transcript folder, CLAUDE_CONFIG_DIR's first, and the nearest ancestor of
// caller_cwd that has one. Here the transcript sits under CLAUDE_CONFIG_DIR,
// in the project's folder, and the caller is in a subfolder.
TEST(RunTrace, Ants6271SessionIdResolvesLikeSessionCost) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard env;
    env.setEnv("CLAUDE_CONFIG_DIR", tmp.filePath(QStringLiteral("cfg")).toUtf8());
    env.setEnv("XDG_CACHE_HOME", tmp.filePath(QStringLiteral("cache")).toUtf8());
    const QString proj = QDir(tmp.filePath(QStringLiteral("proj"))).absolutePath();
    ASSERT_TRUE(QDir().mkpath(proj + QStringLiteral("/.git")));
    ASSERT_TRUE(QDir().mkpath(proj + QStringLiteral("/sub")));
    const QString root = QDir(proj).canonicalPath();
    const QString sub = root + QStringLiteral("/sub");

    RemoteControl rc(nullptr);
    const auto call = [&](QJsonObject req) {
        req[QStringLiteral("caller_cwd")] = sub;
        return rc.cmdRunTrace(req).object();
    };
    const QJsonObject s = call({{QStringLiteral("op"), QStringLiteral("start")},
                                {QStringLiteral("kind"), QStringLiteral("G")},
                                {QStringLiteral("subject"), QStringLiteral("docs/specs/x.md")}});
    ASSERT_TRUE(s.value(QStringLiteral("ok")).toBool()) << QJsonDocument(s).toJson().toStdString();

    const QString after = utcStamp(QDateTime::currentDateTime().addSecs(60));
    QJsonObject u{{QStringLiteral("input_tokens"), 5},
                  {QStringLiteral("cache_creation_input_tokens"), 0},
                  {QStringLiteral("output_tokens"), 7},
                  {QStringLiteral("cache_read_input_tokens"), 0}};
    QJsonObject line{{QStringLiteral("type"), QStringLiteral("assistant")},
                     {QStringLiteral("timestamp"), after},
                     {QStringLiteral("message"), QJsonObject{{QStringLiteral("id"), QStringLiteral("m1")},
                                                             {QStringLiteral("usage"), u}}}};
    ASSERT_TRUE(writeAll(tmp.filePath(QStringLiteral("cfg/projects/")) +
                             SessionCost::folderNameFor(root) + QStringLiteral("/abcdef12.jsonl"),
                         QString::fromUtf8(QJsonDocument(line).toJson(QJsonDocument::Compact)) + '\n'));

    QJsonObject req = basicArgs(3);
    req[QStringLiteral("op")]         = QStringLiteral("finish");
    req[QStringLiteral("id")]         = s.value(QStringLiteral("id")).toString();
    req[QStringLiteral("session_id")] = QStringLiteral("abcdef12");
    req[QStringLiteral("cost")] = QJsonObject{{QStringLiteral("kind"), QStringLiteral("spec")},
                                              {QStringLiteral("loop"), 1},
                                              {QStringLiteral("verified"), 0},
                                              {QStringLiteral("dismissed"), 0},
                                              {QStringLiteral("executed"), QStringLiteral("yes")},
                                              {QStringLiteral("outcome"), QStringLiteral("complete")},
                                              {QStringLiteral("arm"), QStringLiteral("draft")}};
    const QJsonObject r = call(req);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().toStdString();
    EXPECT_EQ(r.value(QStringLiteral("cost_row")).toObject()
                  .value(QStringLiteral("new_tokens")).toInt(), 12);
}

// ANTS-6272 — run_trace counts a message's tokens by session_cost's rule: a
// helper agent's line copied in (isSidechain) and a line with no message id
// carry none.
TEST(RunTrace, Ants6272UsageCountsAsSessionCostCounts) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const QJsonObject s = RunTraceVerb::start(fx.paths, QStringLiteral("G"),
                                              QStringLiteral("docs/specs/x.md"),
                                              kNow(), false, seq({0x0020u}));
    const QString id = s.value(QStringLiteral("id")).toString();
    const QString after = utcStamp(kNow().addSecs(60));
    const auto line = [&](const QString &mid, int out, bool sidechain) {
        QJsonObject u{{QStringLiteral("input_tokens"), 0},
                      {QStringLiteral("cache_creation_input_tokens"), 0},
                      {QStringLiteral("output_tokens"), out},
                      {QStringLiteral("cache_read_input_tokens"), 0}};
        QJsonObject m{{QStringLiteral("usage"), u}};
        if (!mid.isEmpty()) m[QStringLiteral("id")] = mid;
        QJsonObject e{{QStringLiteral("type"), QStringLiteral("assistant")},
                      {QStringLiteral("timestamp"), after},
                      {QStringLiteral("message"), m}};
        if (sidechain) e[QStringLiteral("isSidechain")] = true;
        return QString::fromUtf8(QJsonDocument(e).toJson(QJsonDocument::Compact)) + '\n';
    };
    const QString transcript = fx.dir.filePath(QStringLiteral("t.jsonl"));
    ASSERT_TRUE(writeAll(transcript, line(QStringLiteral("m1"), 7, false)
                                         + line(QStringLiteral("agent-m"), 100, true)
                                         + line(QString(), 1000, false)));
    QJsonObject a = basicArgs(3);
    a[QStringLiteral("cost")] = QJsonObject{{QStringLiteral("kind"), QStringLiteral("spec")},
                                            {QStringLiteral("loop"), 1},
                                            {QStringLiteral("verified"), 0},
                                            {QStringLiteral("dismissed"), 0},
                                            {QStringLiteral("executed"), QStringLiteral("yes")},
                                            {QStringLiteral("outcome"), QStringLiteral("complete")},
                                            {QStringLiteral("arm"), QStringLiteral("draft")}};
    const QJsonObject r = finishWith(fx, id, a, false, transcript);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().toStdString();
    const QJsonObject c = r.value(QStringLiteral("cost_row")).toObject();
    EXPECT_EQ(c.value(QStringLiteral("new_tokens")).toInt(), 7);
    EXPECT_EQ(c.value(QStringLiteral("messages_counted")).toInt(), 1);
}

// ANTS-6469 — finish takes a turn on its project before reading the index,
// so two sessions finishing at once cannot drop each other's row. While
// another holder has the turn, finish refuses file_busy and writes nothing;
// once it is released, finish writes.
TEST(RunTrace, Ants6469FinishTakesTurns) {
    ants_test::XdgGuard guard;   // the lock folder lives under XDG_DATA_HOME
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const QString id = startId(fx);
    ASSERT_FALSE(id.isEmpty());

    const int fd = FileTurn::openLock(QStringLiteral("file-turns"),
                                      QStringLiteral("run_trace:") + fx.paths.root);
    ASSERT_GE(fd, 0);
    ASSERT_EQ(::flock(fd, LOCK_EX | LOCK_NB), 0);
    FileTurn::setWaitMsForTest(50);

    const QMap<QString, QString> before = snapshot(fx.paths.root);
    const QJsonObject busy = finishWith(fx, id, basicArgs(2));
    EXPECT_FALSE(busy.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(code(busy).toStdString(), "file_busy");
    EXPECT_EQ(snapshot(fx.paths.root), before) << "finish wrote while another held the turn";

    ::close(fd);   // releases the turn
    FileTurn::setWaitMsForTest(0);
    const QJsonObject r = finishWith(fx, id, basicArgs(2));
    EXPECT_TRUE(r.value(QStringLiteral("ok")).toBool()) << code(r).toStdString();
}

// ANTS-5956 — a detail file that declares its genre within DocLint's head
// (line 23 here) is written as given, not given a second Genre header.
TEST(RunTrace, Ants5956GenreSearchMatchesDocLintHead) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const QString id = startId(fx);
    QJsonObject a = basicArgs();
    const QString detail = QStringLiteral("# Run\n") + QString(QStringLiteral("\n")).repeated(21)
                         + QStringLiteral("Genre: prose\n\nbody\n");
    ASSERT_FALSE(DocLint::declaredGenre(detail).isEmpty());
    a[QStringLiteral("detail")] = detail;
    ASSERT_TRUE(finishWith(fx, id, a).value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(readAll(fx.at(QStringLiteral("docs/reviews/%1.md").arg(id))), detail);
}

// ANTS-6637 — an index whose header has no separator row gets one, so the
// new row is found again: a second finish refuses already_recorded.
TEST(RunTrace, Ants6637HeaderWithoutSeparatorGetsOne) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    ASSERT_TRUE(writeAll(fx.index(), QStringLiteral("Genre: record\n\n") + header()
                                         + QStringLiteral("\n")));
    const QString id = startId(fx);
    ASSERT_FALSE(id.isEmpty());
    const QJsonObject r = finishWith(fx, id, basicArgs(3));
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << code(r).toStdString();
    const QString text = readAll(fx.index());
    EXPECT_TRUE(text.contains(header() + QStringLiteral("\n|---|---|---|---|---|\n| ") + id))
        << text.toStdString();
    EXPECT_EQ(code(finishWith(fx, id, basicArgs(3))), QStringLiteral("already_recorded"));
}

// ANTS-6637 — an `agent-…` session_id names the helper agent's transcript in
// its session's subagents folder, where session_cost finds it.
TEST(RunTrace, Ants6637AgentSessionIdFindsTheSubagentsFolder) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString projects = QDir(tmp.filePath(QStringLiteral("projects"))).absolutePath();
    const QString cwd = QDir(tmp.filePath(QStringLiteral("proj"))).absolutePath();
    ASSERT_TRUE(QDir().mkpath(cwd));
    const QString agent = projects + QLatin1Char('/') + SessionCost::folderNameFor(cwd)
                        + QStringLiteral("/abcdef12/subagents/agent-a1b2c3d4.jsonl");
    ASSERT_TRUE(writeAll(agent, QStringLiteral("{}\n")));
    EXPECT_EQ(RunTraceVerb::transcriptForSession({projects}, cwd, QStringLiteral("agent-a1b2c3d4")),
              agent);
    EXPECT_TRUE(RunTraceVerb::transcriptAllowed(agent, {projects}));
}

// ANTS-6973 — rows are split by MarkdownScan::tableCells, so a hand-edited row
// with no closing pipe keeps its last cell.
TEST(RunTrace, Ants6973RowWithoutClosingPipeKeepsItsLastCell) {
    Fixture fx;
    ASSERT_TRUE(fx.init());
    const QString id = QStringLiteral("G-20260924-a3f1");
    ASSERT_TRUE(writeAll(fx.index(), QStringLiteral("Genre: record\n\n") + header()
                                         + QStringLiteral("\n|---|---|---|---|---|\n| ") + id
                                         + QStringLiteral(" | 2026-09-24 | s | 3 | done\n")));
    const QJsonObject g = RunTraceVerb::get(fx.paths, id);
    ASSERT_EQ(g.value(QStringLiteral("state")).toString(), QStringLiteral("recorded"));
    const QJsonObject row = g.value(QStringLiteral("row")).toObject();
    EXPECT_EQ(row.value(QStringLiteral("lanes")).toString(), QStringLiteral("3"));
    EXPECT_EQ(row.value(QStringLiteral("outcome")).toString(), QStringLiteral("done"));
}

// ANTS-7279 — a session_id with no transcript refuses not_found, naming the
// session, rather than reading as a transcript outside the harness folders.
TEST(RunTrace, Ants7279UnknownSessionIsNotFound) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ants_test::XdgGuard env;
    env.setEnv("CLAUDE_CONFIG_DIR", tmp.filePath(QStringLiteral("cfg")).toUtf8());
    env.setEnv("XDG_CACHE_HOME", tmp.filePath(QStringLiteral("cache")).toUtf8());
    const QString proj = QDir(tmp.filePath(QStringLiteral("proj"))).absolutePath();
    ASSERT_TRUE(QDir().mkpath(proj + QStringLiteral("/.git")));
    ASSERT_TRUE(QDir().mkpath(tmp.filePath(QStringLiteral("cfg/projects"))));
    const QString root = QDir(proj).canonicalPath();

    RemoteControl rc(nullptr);
    const auto call = [&](QJsonObject req) {
        req[QStringLiteral("caller_cwd")] = root;
        return rc.cmdRunTrace(req).object();
    };
    const QJsonObject s = call({{QStringLiteral("op"), QStringLiteral("start")},
                                {QStringLiteral("kind"), QStringLiteral("G")},
                                {QStringLiteral("subject"), QStringLiteral("docs/specs/x.md")}});
    ASSERT_TRUE(s.value(QStringLiteral("ok")).toBool()) << QJsonDocument(s).toJson().toStdString();
    for (const char *sid : {"agent-deadbeef", "abcdef99"}) {
        QJsonObject req = basicArgs(3);
        req[QStringLiteral("op")]         = QStringLiteral("finish");
        req[QStringLiteral("id")]         = s.value(QStringLiteral("id")).toString();
        req[QStringLiteral("session_id")] = QString::fromLatin1(sid);
        const QJsonObject r = call(req);
        EXPECT_EQ(code(r), QStringLiteral("not_found")) << QJsonDocument(r).toJson().toStdString();
        EXPECT_TRUE(r.value(QStringLiteral("error")).toString().contains(QLatin1String(sid))) << sid;
    }
}
