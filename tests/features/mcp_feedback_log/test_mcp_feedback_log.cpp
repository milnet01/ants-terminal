// Feature-conformance test for the feedback_log MCP tool (ANTS-1962).
// Drives FeedbackFile renderers directly + cmdFeedbackLog (absolute
// path, m_main-independent). See spec.md + docs/specs/ANTS-1962-feedback-log-mcp-tool-append.md.

#include "feedbackfile.h"
#include "remotecontrol.h"
#include "feedbackstore.h"   // ANTS-4513 INV-13
#include "roadmapstore.h"

#include <string>

#include <gtest/gtest.h>
#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QString>
#include <QTemporaryDir>
#include <QVector>

#include "../../_support/testfiles.h"

namespace {

const char *kClip = "\xF0\x9F\x93\x8B";  // 📋

// ANTS-4513 INV-13 — a refused path leaves no store row. The verbs' store is
// RoadmapStore::defaultPath(), under the bundle main's XDG_DATA_HOME sandbox.
bool storeHasRow(const QString &path) {
    RoadmapStore store(RoadmapStore::defaultPath());
    if (!store.open()) {
        ADD_FAILURE() << "the sandbox store did not open";
        return false;
    }
    return store.feedbackReporter(FeedbackStore::exportKey(path)).has_value();
}

// Keeps the ancestor corpus search inside the test's own temp root.
struct WalkCeiling {
    explicit WalkCeiling(const QString &dir) {
        RemoteControl::setFeedbackWalkCeilingForTest(dir);
    }
    ~WalkCeiling() { RemoteControl::setFeedbackWalkCeilingForTest(QString()); }
};

QJsonObject finding(const QString &title, const QString &what = {},
                    const QString &repro = {}) {
    QJsonObject o;
    o["title"] = title;
    if (!what.isEmpty())  o["what"]  = what;
    if (!repro.isEmpty()) o["repro"] = repro;
    return o;
}

}  // namespace

// T1 — render full template; omitting repro drops the Repro line;
// Proposed ID always present + blank.
TEST(McpFeedbackLog, RenderFindingTemplate) {
    QVector<FeedbackFile::Finding> fs;
    FeedbackFile::Finding f;
    f.title = "Title here"; f.what = "summary"; f.impact = "blocker";
    // repro intentionally omitted
    f.suggestedFix = "do x";
    fs.append(f);
    const QString out = FeedbackFile::renderFindingBlock(
        "2026-06-03", "session label", /*h1Heading=*/false, "intro note", fs);
    EXPECT_TRUE(out.startsWith("## 2026-06-03 — session label"));
    EXPECT_TRUE(out.contains("intro note"));
    EXPECT_TRUE(out.contains("### Title here"));
    EXPECT_TRUE(out.contains("- **What:** summary"));
    EXPECT_TRUE(out.contains("- **Impact:** blocker"));
    EXPECT_TRUE(out.contains("- **Suggested fix:** do x"));
    EXPECT_FALSE(out.contains("**Repro:**"));   // omitted
    EXPECT_TRUE(out.contains("- **Proposed ID:**"));  // always present
}

// h1 heading form.
TEST(McpFeedbackLog, RenderFindingH1) {
    QVector<FeedbackFile::Finding> fs;
    FeedbackFile::Finding f; f.title = "T"; fs.append(f);
    const QString out = FeedbackFile::renderFindingBlock(
        "2026-06-03", QString(), /*h1Heading=*/true, QString(), fs);
    EXPECT_TRUE(out.startsWith("# 2026-06-03\n"));  // date-only h1
}

// T6 — absent file + append_finding creates a skeleton; created:true.
TEST(McpFeedbackLog, CreatesSkeleton) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = dir.path() + "/Proj_Ants_MCP_Feedback.md";
    RemoteControl rc(nullptr);
    QJsonObject req;
    req["path"] = p; req["caller_cwd"] = dir.path();
    req["op"] = "append_finding"; req["date"] = "2026-06-03";
    req["session_label"] = "first";
    QJsonArray fs; fs.append(finding("Title", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    ASSERT_TRUE(env.value("ok").toBool()) << "create should succeed";
    EXPECT_TRUE(env.value("created").toBool());
    const QByteArray on = ants_test::slurpBytes(p);
    // ANTS-3476 — a brand-new file is born v2 (inline-ID), not v1.
    EXPECT_TRUE(on.contains("<!-- ants-mcp-feedback: 2 -->"));
    EXPECT_FALSE(on.contains("<!-- ants-mcp-feedback: 1 -->"));
    EXPECT_TRUE(on.contains("# Ants MCP Feedback — Proj"));  // derived H1
    EXPECT_TRUE(on.contains("Format: docs/standards/mcp-feedback-files.md"));
    // v2 banner: names op:append_finding + the blank Proposed-ID rule; the v1
    // append_tracking / maintainer-table language is gone.
    EXPECT_TRUE(on.contains("op:append_finding"));
    EXPECT_TRUE(on.contains("**Proposed ID:**"));
    EXPECT_FALSE(on.contains("op:append_tracking"));
    EXPECT_TRUE(on.contains("### Title"));
}

namespace {
// Write a feedback file with a chosen version marker + minimal body.
QString writeMarked(const QString &dir, const QString &basename, int ver) {
    QString p = dir + QLatin1Char('/') + basename;
    QFile f(p);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    f.write(QStringLiteral("<!-- ants-mcp-feedback: %1 -->\n"
                           "# Ants MCP Feedback — Proj\n\n"
                           "intro.\n").arg(ver).toUtf8());
    f.close();
    return p;
}
QJsonObject trackingRow() {
    QJsonObject r;
    r["item"]   = "an item";
    r["status"] = QString::fromUtf8("\xF0\x9F\x93\x8B");  // 📋
    QJsonArray ids; ids.append("ANTS-1962");
    r["ids"] = ids;
    return r;
}
}  // namespace

// ANTS-4513 § 4.6 / INV-10 — append_tracking (ANTS-3477's v1 write) is
// retired, on a v2 file and a v1 file alike, and writes nothing.
TEST(McpFeedbackLog, AppendTrackingIsRetired) {
    for (const int ver : {1, 2}) {
        QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
        const QString p = writeMarked(dir.path(), "Proj_Ants_MCP_Feedback.md", ver);
        ASSERT_FALSE(p.isEmpty());
        const QByteArray before = ants_test::slurpBytes(p);
        RemoteControl rc(nullptr);
        QJsonObject req;
        req["path"] = p; req["caller_cwd"] = dir.path();
        req["op"] = "append_tracking"; req["date"] = "2026-07-10";
        QJsonArray rows; rows.append(trackingRow());
        req["rows"] = rows;
        const QJsonObject env = rc.cmdFeedbackLog(req).object();
        EXPECT_FALSE(env.value("ok").toBool());
        EXPECT_EQ(env.value("code").toString().toStdString(), "retired");
        EXPECT_EQ(ants_test::slurpBytes(p), before) << "version " << ver;
    }
}

// ANTS-3426 — a fresh "_Ants"-suffixed project (fork checkout "DOOM_Ants")
// logging with `path` omitted must CREATE the de-doubled conventional file
// "DOOM_Ants_MCP_Feedback.md", NOT the doubled "DOOM_Ants_Ants_MCP_Feedback.md"
// — otherwise a naive append forks the feedback history into a wrong-named file.
TEST(McpFeedbackLog, CreatesDeDoubledNameForAntsLeaf) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    const WalkCeiling ceiling(root.path());
    ASSERT_TRUE(QDir(root.path()).mkdir("DOOM_Ants"));
    const QString caller = root.path() + "/DOOM_Ants";

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = caller;            // no "path" → derive at shared root
    req["op"] = "append_finding"; req["date"] = "2026-07-09";
    QJsonArray fs; fs.append(finding("Title", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    ASSERT_TRUE(env.value("ok").toBool()) << "create should succeed";
    EXPECT_TRUE(env.value("created").toBool());
    EXPECT_TRUE(env.value("path_derived").toBool());
    // The de-doubled convention is created; the doubled fork must not appear.
    EXPECT_TRUE(QFileInfo::exists(root.path() + "/DOOM_Ants_MCP_Feedback.md"));
    EXPECT_FALSE(QFileInfo::exists(
        root.path() + "/DOOM_Ants_Ants_MCP_Feedback.md"));
}

// T7 — append-at-end below a maintainer block (verified via parse).
TEST(McpFeedbackLog, AppendsBelowMaintainerBlock) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = dir.path() + "/P_Ants_MCP_Feedback.md";
    QString seed = QStringLiteral(
        "<!-- ants-mcp-feedback: 2 -->\n# Title\n\n"
        "## %1 Ants Terminal roadmap tracking update (2026-05-11, maintainer)\n\n"
        "| a | ANTS-1 | 📋 |\n").arg(QString::fromUtf8(kClip));
    { QFile f(p); ASSERT_TRUE(f.open(QIODevice::WriteOnly));
      f.write(seed.toUtf8()); f.close(); }

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["path"] = p; req["caller_cwd"] = dir.path();
    req["op"] = "append_finding"; req["date"] = "2026-06-03";
    QJsonArray fs; fs.append(finding("Brand new finding"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_FALSE(env.value("created").toBool());

    const FeedbackFile::ParseResult r =
        FeedbackFile::parse(QString::fromUtf8(ants_test::slurpBytes(p)));
    EXPECT_TRUE(r.deltaPresent);
    EXPECT_TRUE(r.delta.contains("Brand new finding"))
        << "new finding must land in the delta (below the watermark)";
}

// T5 — refusals.
TEST(McpFeedbackLog, Refusals) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = dir.path() + "/F_Ants_MCP_Feedback.md";
    { QFile f(p); ASSERT_TRUE(f.open(QIODevice::WriteOnly));
      f.write(QByteArray("# Title\n")); f.close(); }
    RemoteControl rc(nullptr);
    auto base = [&]() {
        QJsonObject r; r["path"] = p; r["caller_cwd"] = dir.path();
        return r;
    };

    // bad op → bad_mode
    { QJsonObject r = base(); r["op"] = "weird";
      EXPECT_EQ(rc.cmdFeedbackLog(r).object().value("code").toString(),
                "bad_mode"); }
    // no findings → bad_args
    { QJsonObject r = base(); r["op"] = "append_finding";
      r["findings"] = QJsonArray();
      EXPECT_EQ(rc.cmdFeedbackLog(r).object().value("code").toString(),
                "bad_args"); }
    // empty title → bad_args
    { QJsonObject r = base(); r["op"] = "append_finding";
      QJsonArray fs; fs.append(finding(""));  r["findings"] = fs;
      EXPECT_EQ(rc.cmdFeedbackLog(r).object().value("code").toString(),
                "bad_args"); }
    // ANTS-4513 — a retired op refuses before reading its arguments.
    { QJsonObject r = base(); r["op"] = "append_tracking";
      QJsonArray rows; QJsonObject row; row["item"] = "x";
      row["status"] = "Z"; rows.append(row); r["rows"] = rows;
      EXPECT_EQ(rc.cmdFeedbackLog(r).object().value("code").toString(),
                "retired"); }
    // bad date → bad_args
    { QJsonObject r = base(); r["op"] = "append_finding";
      r["date"] = "06-2026";
      QJsonArray fs; fs.append(finding("T")); r["findings"] = fs;
      EXPECT_EQ(rc.cmdFeedbackLog(r).object().value("code").toString(),
                "bad_args"); }
    // non-feedback basename → not_feedback_file
    { const QString np = dir.path() + "/notes.md";
      QJsonObject r; r["path"] = np; r["caller_cwd"] = dir.path();
      r["op"] = "append_finding";
      QJsonArray fs; fs.append(finding("T")); r["findings"] = fs;
      EXPECT_EQ(rc.cmdFeedbackLog(r).object().value("code").toString(),
                "not_feedback_file");
      EXPECT_FALSE(storeHasRow(np)); }
    // assign_id on absent file → not_found. ANTS-3366: the dir
    // holds a real sibling (F_Ants_MCP_Feedback.md, written above), so the
    // not_found envelope lists it under `candidates` + carries a `hint`.
    { const QString np = dir.path() + "/Gone_Ants_MCP_Feedback.md";
      QJsonObject r; r["path"] = np; r["caller_cwd"] = dir.path();
      r["op"] = "assign_id"; r["heading"] = "### x";
      QJsonArray ids; ids.append("ANTS-1"); r["ids"] = ids;
      const QJsonObject e = rc.cmdFeedbackLog(r).object();
      EXPECT_EQ(e.value("code").toString(), "not_found");
      EXPECT_FALSE(storeHasRow(np));
      ASSERT_TRUE(e.contains("candidates"));
      const QJsonArray cands = e.value("candidates").toArray();
      ASSERT_EQ(cands.size(), 1);
      EXPECT_EQ(cands.at(0).toString(), p);  // the F sibling
      EXPECT_TRUE(e.contains("hint")); }
}

// T8 — atomicity: forced write failure leaves the original untouched.
TEST(McpFeedbackLog, AtomicWriteFailure) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = dir.path() + "/A_Ants_MCP_Feedback.md";
    const QByteArray seed =
        "<!-- ants-mcp-feedback: 2 -->\n# Title\n\nexisting content.\n";
    { QFile f(p); ASSERT_TRUE(f.open(QIODevice::WriteOnly));
      f.write(seed); f.close(); }

    RemoteControl rc(nullptr);
    QJsonObject req; req["path"] = p; req["caller_cwd"] = dir.path();
    req["op"] = "append_finding"; req["date"] = "2026-06-03";
    QJsonArray fs; fs.append(finding("Won't land")); req["findings"] = fs;

    RemoteControl::setForceFeedbackWriteFailForTest(true);
    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    RemoteControl::setForceFeedbackWriteFailForTest(false);

    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(), "write_failed");
    EXPECT_EQ(ants_test::slurpBytes(p), seed) << "original must be byte-identical";
}

// ANTS-3376 — append_finding with `path` omitted creates the conventional
// <caller_cwd-leaf>_Ants_MCP_Feedback.md at the shared root (parent of
// caller_cwd) and echoes path_derived:true. No filesystem hunt for a
// first-time log.
TEST(McpFeedbackLog, DerivesDefaultPathOnCreate) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    const WalkCeiling ceiling(root.path());
    ASSERT_TRUE(QDir(root.path()).mkdir("DOOM"));
    const QString caller = root.path() + "/DOOM";
    const QString expect = root.path() + "/DOOM_Ants_MCP_Feedback.md";

    RemoteControl rc(nullptr);
    QJsonObject req; req["caller_cwd"] = caller;   // no "path"
    req["op"] = "append_finding"; req["date"] = "2026-06-30";
    QJsonArray fs; fs.append(finding("First report")); req["findings"] = fs;

    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_TRUE(env.value("created").toBool());
    EXPECT_TRUE(env.value("path_derived").toBool());
    EXPECT_EQ(env.value("path").toString(), expect);
    EXPECT_TRUE(QFile::exists(expect));
    EXPECT_TRUE(QString::fromUtf8(ants_test::slurpBytes(expect)).contains("First report"));

    // No resolvable caller_cwd + no path → still bad_args.
    QJsonObject bad; bad["op"] = "append_finding";
    QJsonArray fs2; fs2.append(finding("x")); bad["findings"] = fs2;
    EXPECT_EQ(rc.cmdFeedbackLog(bad).object().value("code").toString(),
              "bad_args");
}

// ANTS-4613 — a caller_cwd whose LEAF begins with a dot (`~/.claude`) derived
// `/home/ants/.claude_Ants_MCP_Feedback.md`: a name that looks like a hidden
// file, in the user's home directory, and NOT the file that project actually
// uses. The write returned ok:true / created:true / path_derived:true, so a
// session that omitted `path` silently started a SECOND feedback file nobody
// reads while the canonical one stayed untouched.
//
// ANTS-3714 already settled the spec half — a leaf starting with a dot cannot
// match the authoritative `*_Ants_MCP_Feedback.md` glob — and the verb kept
// deriving one anyway. Refuse and make the caller name the file: there is no
// correct name to guess here, and success plus creation reads as success.
TEST(McpFeedbackLog, RefusesToDeriveFromADotLeaf) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    ASSERT_TRUE(QDir(root.path()).mkdir(".claude"));
    const QString caller = root.path() + "/.claude";

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = caller;            // no "path" → would derive
    req["op"] = "append_finding"; req["date"] = "2026-08-21";
    QJsonArray fs; fs.append(finding("Title", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();

    EXPECT_FALSE(env.value("ok").toBool())
        << "ANTS-4613: a dot leaf has no derivable feedback name";
    EXPECT_EQ(env.value("code").toString().toStdString(), "bad_args");
    EXPECT_FALSE(QFileInfo::exists(root.path() + "/.claude_Ants_MCP_Feedback.md"))
        << "ANTS-4613: the stray dotfile-adjacent sibling must not be created";
}

// ANTS-4613 — the refusal has to be actionable. A caller told only "no" will
// guess a name; the sibling files in the shared root are the candidates, and
// op:append_tracking already refuses this way (not_found + candidates + hint).
TEST(McpFeedbackLog, DotLeafRefusalOffersTheSiblings) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    ASSERT_TRUE(QDir(root.path()).mkdir(".claude"));
    QFile sib(root.path() + "/claude_config_Ants_MCP_Feedback.md");
    ASSERT_TRUE(sib.open(QIODevice::WriteOnly));
    sib.write("<!-- ants-mcp-feedback: 2 -->\n# Ants MCP Feedback\n"); sib.close();

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root.path() + "/.claude";
    req["op"] = "append_finding"; req["date"] = "2026-08-21";
    QJsonArray fs; fs.append(finding("Title", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();

    ASSERT_FALSE(env.value("ok").toBool());
    const QJsonArray cands = env.value("candidates").toArray();
    ASSERT_EQ(cands.size(), 1) << "ANTS-4613: the shared root's sibling is the retry";
    EXPECT_TRUE(cands.at(0).toString().endsWith(
        "claude_config_Ants_MCP_Feedback.md"));
}

namespace {
// A dot-leaf project whose git remote names the repo, as ~/.claude's does.
void writeOriginRemote(const QString &repo, const QString &url) {
    QDir().mkpath(repo + "/.git");
    QFile cfg(repo + "/.git/config");
    ASSERT_TRUE(cfg.open(QIODevice::WriteOnly));
    cfg.write("[core]\n\tbare = false\n[remote \"origin\"]\n\turl = ");
    cfg.write(url.toUtf8());
    cfg.write("\n\tfetch = +refs/heads/*:refs/remotes/origin/*\n");
    cfg.close();
}
}  // namespace

// ANTS-5500 — the dot leaf still has no name of its own, but its origin
// remote does: `milnet01/claude-config` normalises to the same token as
// `claude_config_Ants_MCP_Feedback.md`. Exactly one candidate matching it is
// an answer, so the verb uses it and says why.
TEST(McpFeedbackLog, Ants5500DotLeafResolvesFromTheOriginRemote) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    ASSERT_TRUE(QDir(root.path()).mkdir(".claude"));
    writeOriginRemote(root.path() + "/.claude",
                      "https://github.com/milnet01/claude-config.git");
    const QString file = root.path() + "/claude_config_Ants_MCP_Feedback.md";
    QFile sib(file);
    ASSERT_TRUE(sib.open(QIODevice::WriteOnly));
    sib.write("<!-- ants-mcp-feedback: 2 -->\n# Ants MCP Feedback\n"); sib.close();
    QFile other(root.path() + "/other_Ants_MCP_Feedback.md");
    ASSERT_TRUE(other.open(QIODevice::WriteOnly));
    other.write("# Ants MCP Feedback\n"); other.close();

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root.path() + "/.claude";
    req["op"] = "append_finding"; req["date"] = "2026-09-28";
    QJsonArray fs; fs.append(finding("Remote-derived", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();

    ASSERT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().constData();
    EXPECT_TRUE(env.value("path_derived").toBool());
    EXPECT_TRUE(env.value("path_derived_reason").toString().contains("remote"))
        << QJsonDocument(env).toJson().constData();
    QFile in(file);
    ASSERT_TRUE(in.open(QIODevice::ReadOnly));
    EXPECT_TRUE(in.readAll().contains("Remote-derived"));
}

// ANTS-5500 guard — two candidates normalising to the remote's name is a
// guess, so the ANTS-4613 refusal stands.
TEST(McpFeedbackLog, Ants5500AmbiguousRemoteMatchStillRefuses) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    ASSERT_TRUE(QDir(root.path()).mkdir(".claude"));
    writeOriginRemote(root.path() + "/.claude",
                      "git@github.com:milnet01/claude-config.git");
    for (const char *n : {"/claude_config_Ants_MCP_Feedback.md",
                          "/Claude-Config_Ants_MCP_Feedback.md"}) {
        QFile f(root.path() + n);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("# Ants MCP Feedback\n"); f.close();
    }
    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root.path() + "/.claude";
    req["op"] = "append_finding"; req["date"] = "2026-09-28";
    QJsonArray fs; fs.append(finding("Title", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString().toStdString(), "bad_args");
}

// ANTS-4613 over-reach guard — only the LEAF matters. A perfectly ordinary
// project that merely SITS under a dotted parent still derives, because its own
// name is a fine feedback stem.
TEST(McpFeedbackLog, DottedParentDoesNotBlockDerivation) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    const WalkCeiling ceiling(root.path());
    ASSERT_TRUE(QDir(root.path()).mkpath(".hidden/Proj"));
    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root.path() + "/.hidden/Proj";
    req["op"] = "append_finding"; req["date"] = "2026-08-21";
    QJsonArray fs; fs.append(finding("Title", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();

    ASSERT_TRUE(env.value("ok").toBool()) << "only the leaf is undecidable";
    EXPECT_TRUE(QFileInfo::exists(
        root.path() + "/.hidden/Proj_Ants_MCP_Feedback.md"));
}

// ANTS-3376 / ANTS-2227 — the dry_run preview propagates path_derived from
// the derived (omitted-path) resolution and writes nothing to disk.
TEST(McpFeedbackLog, DryRunPreviewCarriesPathDerivedNoWrite) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    const WalkCeiling ceiling(root.path());
    ASSERT_TRUE(QDir(root.path()).mkdir("RetroDB"));
    const QString caller = root.path() + "/RetroDB";
    const QString expect = root.path() + "/RetroDB_Ants_MCP_Feedback.md";

    RemoteControl rc(nullptr);
    QJsonObject req; req["caller_cwd"] = caller;   // no "path"
    req["op"] = "append_finding"; req["date"] = "2026-06-30";
    req["dry_run"] = true;
    QJsonArray fs; fs.append(finding("Preview only")); req["findings"] = fs;

    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_TRUE(env.value("dry_run").toBool());
    EXPECT_TRUE(env.value("path_derived").toBool());   // flows into preview
    EXPECT_TRUE(env.value("created").toBool());         // would-create
    EXPECT_EQ(env.value("path").toString(), expect);
    EXPECT_GT(env.value("bytes_appended").toInt(), 0);
    EXPECT_FALSE(QFile::exists(expect));                // nothing written
}

// ANTS-3695 INV-1 — a Repro value is a shell transcript by nature, and a
// column-0 `#` in one used to render as an H1, ending the `###` finding
// block and orphaning the `- **Proposed ID:**` line the verb itself wrote.
// Continuation lines are now indented, so the block stays whole.
TEST(McpFeedbackLog, Ants3695ColumnZeroHashKeepsBlockIntact) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = dir.path() + "/P_Ants_MCP_Feedback.md";

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["path"] = p; req["caller_cwd"] = dir.path();
    req["op"] = "append_finding"; req["date"] = "2026-07-28";
    QJsonArray fs;
    fs.append(finding("Dot-leaf glob finding", "the glob misses dot-leaves",
                      "# list the feedback files\nls *_Feedback.md\n"
                      "# note the miss"));
    req["findings"] = fs;
    ASSERT_TRUE(rc.cmdFeedbackLog(req).object().value("ok").toBool());

    const QString body = QString::fromUtf8(ants_test::slurpBytes(p));
    const QStringList lines = body.split(QLatin1Char('\n'));
    // No pasted comment may sit at column 0 — that is what markdown reads
    // as a heading.
    for (const QString &l : lines)
        EXPECT_FALSE(l.startsWith(QStringLiteral("# list")) ||
                     l.startsWith(QStringLiteral("# note")))
            << "contributor text rendered flush-left: " << l.toStdString();

    const auto blocks = FeedbackFile::enumerateFindingBlocks(lines);
    ASSERT_EQ(blocks.size(), 1);
    EXPECT_NE(blocks.at(0).idLine0, -1)
        << "the Proposed ID line fell outside its own finding block";
}

// ANTS-3695 INV-2 — read-side hardening for files already corrupted before
// the write fix: a stray H1 inside a block is body text, while a real
// `# <date>` session heading still bounds it.
TEST(McpFeedbackLog, Ants3695StrayH1IsBodyRealSessionHeadingBounds) {
    const QStringList corrupt = QString(QStringLiteral(
        "# Ants MCP Feedback — P\n"
        "\n"
        "## 2026-07-28\n"
        "\n"
        "### A finding\n"
        "\n"
        "- **Repro:** run this:\n"
        "# rm -rf build\n"
        "- **Proposed ID:** _(maintainer to assign)_\n"
        "\n"
        "# 2026-07-29 — next session\n"
        "\n"
        "### Another finding\n"
        "\n"
        "- **Proposed ID:** ANTS-9999\n")).split(QLatin1Char('\n'));

    const auto blocks = FeedbackFile::enumerateFindingBlocks(corrupt);
    ASSERT_EQ(blocks.size(), 2);
    EXPECT_NE(blocks.at(0).idLine0, -1)
        << "a shell comment must not end the finding that contains it";
    EXPECT_EQ(blocks.at(0).idValue, QStringLiteral("_(maintainer to assign)_"));
    // The real session heading still bounds block 0 before block 1 starts.
    EXPECT_LT(blocks.at(0).extentEnd0, blocks.at(1).headingLine0 + 1);
    EXPECT_EQ(blocks.at(1).idValue, QStringLiteral("ANTS-9999"));
}

// ---- ANTS-4646(b) — op:"set_title" ---------------------------------------
//
// The FILENAME is derived from caller_cwd's leaf and is always right; the H1
// was writable by no op at all, so a project rename left the title
// contradicting the filename and the only route was a hand edit — against the
// file's own "don't hand-edit" instruction, at exactly the moment a session is
// most likely to get it wrong.

TEST(McpFeedbackLog, Ants4646SetTitleRewritesTheH1) {
    const QString before = QString::fromUtf8(
        "<!-- ants-mcp-feedback: 2 -->\n"
        "# Ants MCP feedback \xE2\x80\x94 Old Name\n"
        "\n"
        "> Format: docs/standards/mcp-feedback-files.md\n");

    const FeedbackFile::SetTitleResult r =
        FeedbackFile::setTitle(before, QStringLiteral("New Name"));
    EXPECT_TRUE(r.changed);
    EXPECT_EQ(r.oldTitle, QStringLiteral("Old Name"));
    // QStringLiteral does NOT decode \x-escaped UTF-8 — fromUtf8 does.
    EXPECT_TRUE(r.newContent.contains(QString::fromUtf8("\xE2\x80\x94 New Name")));
    // The file's own casing survives: this renames a project, it does not
    // normalise a corpus. "feedback" here, "Feedback" in the skeleton.
    EXPECT_TRUE(r.newContent.contains(QStringLiteral("# Ants MCP feedback")))
        << "the existing H1 prefix must be preserved verbatim";
    EXPECT_FALSE(r.newContent.contains(QStringLiteral("Old Name")));
    // Everything below the H1 is untouched.
    EXPECT_TRUE(r.newContent.contains(QStringLiteral("mcp-feedback-files.md")));
}

TEST(McpFeedbackLog, Ants4646SetTitleIsIdempotentAndReportsNoChange) {
    const QString before = QString::fromUtf8(
        "<!-- ants-mcp-feedback: 2 -->\n"
        "# Ants MCP Feedback \xE2\x80\x94 Same\n");
    const FeedbackFile::SetTitleResult r =
        FeedbackFile::setTitle(before, QStringLiteral("Same"));
    EXPECT_FALSE(r.changed) << "an unchanged title must not report a write";
    EXPECT_EQ(r.newContent, before);
}

TEST(McpFeedbackLog, Ants4646SetTitleRefusesAFileWithNoH1) {
    const QString before = QString::fromUtf8(
        "<!-- ants-mcp-feedback: 2 -->\n\n> just a banner\n");
    const FeedbackFile::SetTitleResult r =
        FeedbackFile::setTitle(before, QStringLiteral("Whatever"));
    EXPECT_FALSE(r.changed);
    EXPECT_EQ(r.code, QStringLiteral("no_h1"))
        << "inventing an H1 would guess at a position the format fixes";
    EXPECT_EQ(r.newContent, before);
}

// A `# ` inside a fenced block is body text, not the title — the same hazard
// ANTS-3695 fixed for session-heading bounds.
TEST(McpFeedbackLog, Ants4646SetTitleIgnoresAFencedHash) {
    const QString before = QString::fromUtf8(
        "<!-- ants-mcp-feedback: 2 -->\n"
        "```\n"
        "# not the title\n"
        "```\n"
        "# Ants MCP Feedback \xE2\x80\x94 Real\n");
    const FeedbackFile::SetTitleResult r =
        FeedbackFile::setTitle(before, QStringLiteral("Renamed"));
    EXPECT_TRUE(r.changed);
    EXPECT_EQ(r.oldTitle, QStringLiteral("Real"));
    EXPECT_TRUE(r.newContent.contains(QStringLiteral("# not the title")))
        << "a fenced heading must survive untouched";
}

// End to end: the op writes, is re-runnable, and refuses an empty title.
TEST(McpFeedbackLog, Ants4646SetTitleThroughTheVerb) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.path() + "/TEST_Ants_MCP_Feedback.md";
    {
        QFile f(p);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(QString::fromUtf8(
            "<!-- ants-mcp-feedback: 2 -->\n"
            "# Ants MCP feedback \xE2\x80\x94 Old Name\n"
            "\n> banner\n").toUtf8());
    }

    RemoteControl rc(nullptr, nullptr);
    QJsonObject req;
    req["caller_cwd"] = dir.path();
    req["path"]       = p;
    req["op"]         = "set_title";
    req["title"]      = "Renamed Project";

    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    ASSERT_TRUE(env.value("ok").toBool())
        << env.value("error").toString().toStdString();
    EXPECT_TRUE(env.value("changed").toBool());
    EXPECT_EQ(env.value("old_title").toString(), "Old Name");

    QFile rf(p);
    ASSERT_TRUE(rf.open(QIODevice::ReadOnly));
    const QString after = QString::fromUtf8(rf.readAll());
    EXPECT_TRUE(after.contains(QStringLiteral("Renamed Project")));
    EXPECT_FALSE(after.contains(QStringLiteral("Old Name")));

    // Re-runnable: a rename script must not fail on the second pass.
    const QJsonObject again = rc.cmdFeedbackLog(req).object();
    EXPECT_TRUE(again.value("ok").toBool());
    EXPECT_FALSE(again.value("changed").toBool());

    // An empty title is a caller error, not a silent no-op.
    req["title"] = "";
    const QJsonObject bad = rc.cmdFeedbackLog(req).object();
    EXPECT_FALSE(bad.value("ok").toBool());
    EXPECT_EQ(bad.value("code").toString(), "bad_args");
}

// ---- ANTS-4647 — a NESTED project's parent is not the shared root --------
//
// The derivation is "<leaf>_Ants_MCP_Feedback.md at the parent of caller_cwd",
// correct for a project sitting directly under the shared root — which is
// every project the convention was designed around. One level deeper it is
// wrong: Pressless is its own repo inside the Charls_Site workspace, so the
// parent is Charls_Site, and the derived file lands where no maintainer sweep
// globs it. Verified against 0.7.106: ok:true, created:true, path_derived:true.
//
// This is ANTS-4613's failure for a different reason — a derived name that can
// never be read — and it takes ANTS-4613's answer: refuse, with the ancestor's
// files as candidates. Guessing an ancestor would have to report which one it
// picked; a refusal naming candidates cannot pick the wrong file.
TEST(McpFeedbackLog, Ants4647RefusesToDeriveForANestedProject) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    // The real corpus lives at the top; the workspace between holds none.
    QFile sib(root.path() + "/Charls_Site_Ants_MCP_Feedback.md");
    ASSERT_TRUE(sib.open(QIODevice::WriteOnly));
    sib.write("<!-- ants-mcp-feedback: 2 -->\n# Ants MCP Feedback\n"); sib.close();
    ASSERT_TRUE(QDir(root.path()).mkpath("Charls_Site/Pressless"));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root.path() + "/Charls_Site/Pressless";
    req["op"] = "append_finding"; req["date"] = "2026-08-25";
    QJsonArray fs; fs.append(finding("Title", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();

    EXPECT_FALSE(env.value("ok").toBool())
        << "a file nobody can glob must not be reported as created";
    EXPECT_EQ(env.value("code").toString().toStdString(), "bad_args");
    EXPECT_FALSE(QFileInfo::exists(
        root.path() + "/Charls_Site/Pressless_Ants_MCP_Feedback.md"))
        << "the stranded file must not be created";
    const QJsonArray cands = env.value("candidates").toArray();
    ASSERT_EQ(cands.size(), 1) << "the ancestor's corpus is the actionable retry";
    EXPECT_TRUE(cands.at(0).toString().endsWith(
        "Charls_Site_Ants_MCP_Feedback.md"));
    EXPECT_FALSE(env.value("hint").toString().isEmpty());
}

// The refusal must fire ONLY where a real corpus was found above. A brand-new
// shared root holds no feedback file yet, and refusing there would make the
// FIRST file on any new machine impossible to create — turning a fix into a
// worse bug than the one it closes.
TEST(McpFeedbackLog, Ants4647FirstFileInAFreshCorpusStillDerives) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    const WalkCeiling ceiling(root.path());
    ASSERT_TRUE(QDir(root.path()).mkpath("workspace/Project"));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root.path() + "/workspace/Project";
    req["op"] = "append_finding"; req["date"] = "2026-08-25";
    QJsonArray fs; fs.append(finding("Title", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();

    EXPECT_TRUE(env.value("ok").toBool())
        << env.value("error").toString().toStdString();
    EXPECT_TRUE(QFileInfo::exists(
        root.path() + "/workspace/Project_Ants_MCP_Feedback.md"))
        << "no corpus anywhere above means this IS the first file";
}

// A project sitting directly under the corpus root is the designed case and
// must be untouched, even though its own file does not exist yet.
TEST(McpFeedbackLog, Ants4647DirectChildOfTheCorpusRootStillDerives) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    QFile sib(root.path() + "/Other_Ants_MCP_Feedback.md");
    ASSERT_TRUE(sib.open(QIODevice::WriteOnly));
    sib.write("<!-- ants-mcp-feedback: 2 -->\n# Ants MCP Feedback\n"); sib.close();
    ASSERT_TRUE(QDir(root.path()).mkdir("NewProject"));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root.path() + "/NewProject";
    req["op"] = "append_finding"; req["date"] = "2026-08-25";
    QJsonArray fs; fs.append(finding("Title", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();

    EXPECT_TRUE(env.value("ok").toBool())
        << env.value("error").toString().toStdString();
    EXPECT_TRUE(QFileInfo::exists(
        root.path() + "/NewProject_Ants_MCP_Feedback.md"));
    // Positive control for every EXPECT_FALSE(storeHasRow(...)) above.
    EXPECT_TRUE(storeHasRow(root.path() + "/NewProject_Ants_MCP_Feedback.md"));
}

// ANTS-4513 § 4.6 / INV-10 — set_format_version (ANTS-4707) is retired: the
// store keeps the text, so a marker no longer needs a verb of its own.
TEST(McpFeedbackLog, Ants4513SetFormatVersionIsRetired) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeMarked(dir.path(), "Proj_Ants_MCP_Feedback.md", 2);
    ASSERT_FALSE(p.isEmpty());
    const QByteArray before = ants_test::slurpBytes(p);
    RemoteControl rc(nullptr);
    QJsonObject req;
    req["path"] = p; req["caller_cwd"] = dir.path();
    req["op"] = "set_format_version"; req["version"] = 2;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString().toStdString(), "retired");
    EXPECT_EQ(ants_test::slurpBytes(p), before);
}

// ANTS-4900 — the corpus one level BELOW the derivation root.
//
// Reported by UT_Ants the day the corpus moved into
// Ants_MCP_Feedback_Files/. ANTS-4647's guard refuses when the parent holds no
// feedback file AND AN ANCESTOR DOES; here the files sit in a DESCENDANT, so
// nothing is above and derivation proceeds as if this were the corpus's first
// file. feedback_query answers ok:true / found:false, which reads as "nothing
// filed yet"; feedback_log CREATES an empty file and reports success, while
// the real one — with its triage history and its assigned ids — sits one
// directory down being read by nobody.
//
// Refuse rather than redirect, for ANTS-4647's own stated reason: a refusal
// naming candidates cannot pick the wrong file.
TEST(McpFeedbackLog, Ants4900RefusesWhenTheCorpusIsASubdirectory) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    // The corpus is a folder of its own under the shared root.
    ASSERT_TRUE(QDir(root.path()).mkpath("Ants_MCP_Feedback_Files"));
    QFile sib(root.path()
              + "/Ants_MCP_Feedback_Files/Neighbour_Ants_MCP_Feedback.md");
    ASSERT_TRUE(sib.open(QIODevice::WriteOnly));
    sib.write("<!-- ants-mcp-feedback: 2 -->\n# Ants MCP Feedback\n"); sib.close();
    ASSERT_TRUE(QDir(root.path()).mkpath("Project"));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root.path() + "/Project";
    req["op"] = "append_finding"; req["date"] = "2026-09-06";
    QJsonArray fs; fs.append(finding("Title", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();

    EXPECT_FALSE(env.value("ok").toBool())
        << "a second, empty file beside a corpus that already exists must not "
           "be reported as created";
    EXPECT_EQ(env.value("code").toString().toStdString(), "bad_args");
    EXPECT_FALSE(QFileInfo::exists(
        root.path() + "/Project_Ants_MCP_Feedback.md"))
        << "the stranded file must not be created";
    const QJsonArray cands = env.value("candidates").toArray();
    ASSERT_FALSE(cands.isEmpty())
        << "the corpus is one readdir away — naming it is the whole fix";
    EXPECT_TRUE(cands.at(0).toString().contains("Ants_MCP_Feedback_Files"));
    EXPECT_FALSE(env.value("hint").toString().isEmpty());
}

// ANTS-4900 — and the guard must stay as narrow as ANTS-4647 made it. A
// subdirectory that holds no feedback file is not a corpus, so the first file
// on a fresh machine is still creatable.
TEST(McpFeedbackLog, Ants4900FreshRootWithSubdirsStillDerives) {
    QTemporaryDir root; ASSERT_TRUE(root.isValid());
    const WalkCeiling ceiling(root.path());
    ASSERT_TRUE(QDir(root.path()).mkpath("Project"));
    ASSERT_TRUE(QDir(root.path()).mkpath("SomeOtherFolder/nested"));

    RemoteControl rc(nullptr);
    QJsonObject req;
    req["caller_cwd"] = root.path() + "/Project";
    req["op"] = "append_finding"; req["date"] = "2026-09-06";
    QJsonArray fs; fs.append(finding("Title", "what"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();

    EXPECT_TRUE(env.value("ok").toBool())
        << env.value("error").toString().toStdString();
    EXPECT_TRUE(QFileInfo::exists(root.path() + "/Project_Ants_MCP_Feedback.md"))
        << "no corpus anywhere — this IS the first file";
}

// ANTS-6624 — an unclosed fence in a field value, or in the note, hides no
// later finding: continuation lines are indented past a fence's three-space
// limit. A session label is folded to one line, as a title is.
TEST(McpFeedbackLog, Ants6624UnclosedFenceHidesNoLaterFinding) {
    QVector<FeedbackFile::Finding> fs;
    FeedbackFile::Finding a;
    a.title = "First"; a.what = "w";
    a.repro = "run this\n```\nan example never closed";
    FeedbackFile::Finding b;
    b.title = "Second"; b.what = "w";
    fs << a << b;
    const QString out = FeedbackFile::renderFindingBlock(
        "2026-11-01", "label\nsecond line", /*h1Heading=*/false,
        "a note\n```\nalso never closed", fs);
    EXPECT_TRUE(out.startsWith(QString::fromUtf8(
        "## 2026-11-01 \xE2\x80\x94 label second line\n")))
        << out.toStdString();

    const QStringList lines =
        (FeedbackFile::skeleton(QStringLiteral("P")) + QLatin1Char('\n') + out)
            .split(QLatin1Char('\n'));
    const auto blocks = FeedbackFile::enumerateFindingBlocks(lines);
    ASSERT_EQ(blocks.size(), 2) << out.toStdString();
    for (const auto &blk : blocks)
        EXPECT_NE(blk.idLine0, -1) << blk.heading.toStdString();
}

// ANTS-6985 — a note's first line is indented as its later lines are, so a
// note that opens with a fence or a heading breaks no finding.
TEST(McpFeedbackLog, Ants6985NoteFirstLineIsIndented) {
    QVector<FeedbackFile::Finding> fs;
    FeedbackFile::Finding f;
    f.title = "Only"; f.what = "w";
    fs << f;
    for (const QString &note : {QStringLiteral("```\nnever closed"),
                               QStringLiteral("### not a finding\nmore")}) {
        const QString out = FeedbackFile::renderFindingBlock(
            "2026-11-01", QString(), /*h1Heading=*/false, note, fs);
        const QStringList lines =
            (FeedbackFile::skeleton(QStringLiteral("P")) + QLatin1Char('\n') + out)
                .split(QLatin1Char('\n'));
        const auto blocks = FeedbackFile::enumerateFindingBlocks(lines);
        ASSERT_EQ(blocks.size(), 1) << out.toStdString();
        EXPECT_EQ(blocks.at(0).heading, QStringLiteral("### Only")) << out.toStdString();
        EXPECT_NE(blocks.at(0).idLine0, -1) << out.toStdString();
    }
}

// ANTS-6624 — a line indented two or more spaces is a field value's
// continuation, so `Proposed ID` text in it is not the finding's id line.
TEST(McpFeedbackLog, Ants6624ProposedIdInAContinuationIsNotTheIdLine) {
    QVector<FeedbackFile::Finding> fs;
    FeedbackFile::Finding f;
    f.title = "T";
    f.what  = "quoted from another file:\n- **Proposed ID:** ANTS-1234";
    fs << f;
    const QString out = FeedbackFile::renderFindingBlock(
        "2026-11-01", QString(), false, QString(), fs);
    auto blocks = FeedbackFile::enumerateFindingBlocks(out.split(QLatin1Char('\n')));
    ASSERT_EQ(blocks.size(), 1);
    EXPECT_EQ(blocks.at(0).idValue, QStringLiteral("_(maintainer to assign)_"));

    // A file written with the old two-space continuation.
    blocks = FeedbackFile::enumerateFindingBlocks(QStringList{
        "### T", "", "- **What:** quoted:", "  Proposed ID: ANTS-1234",
        "- **Proposed ID:** _(maintainer to assign)_"});
    ASSERT_EQ(blocks.size(), 1);
    EXPECT_EQ(blocks.at(0).idLine0, 4);
}

// ANTS-6624 — set_title splits at the FIRST dash, so a title that holds its
// own dash is replaced whole and reported whole.
TEST(McpFeedbackLog, Ants6624SetTitleKeepsADashInTheOldTitle) {
    const QString before = QString::fromUtf8(
        "<!-- ants-mcp-feedback: 2 -->\n"
        "# Ants MCP Feedback \xE2\x80\x94 A \xE2\x80\x94 B\n");
    const FeedbackFile::SetTitleResult r =
        FeedbackFile::setTitle(before, QStringLiteral("New"));
    EXPECT_TRUE(r.changed);
    EXPECT_EQ(r.oldTitle, QString::fromUtf8("A \xE2\x80\x94 B"));
    EXPECT_TRUE(r.newContent.contains(
        QString::fromUtf8("# Ants MCP Feedback \xE2\x80\x94 New\n")))
        << r.newContent.toStdString();
}

// ANTS-7403 — the header states the dash setTitle cuts at (the first, per
// ANTS-6624, above), and isBoundaryHeading holds no test that cannot fire.
TEST(McpFeedbackLog, Ants7403CommentsMatchTheCode) {
    const QString src = QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
                      + QStringLiteral("/../../../src/");
    const auto read = [&src](const char *name) {
        QFile f(src + QString::fromUtf8(name));
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    };
    const QString h = read("feedbackfile.h");
    const QString cpp = read("feedbackfile.cpp");
    ASSERT_FALSE(h.isEmpty());
    ASSERT_FALSE(cpp.isEmpty());
    EXPECT_TRUE(h.contains(QStringLiteral("first em dash")));
    EXPECT_FALSE(h.contains(QStringLiteral("last em dash")))
        << "the setTitle comment names the dash the code does not cut at";
    EXPECT_FALSE(cpp.contains(QStringLiteral("!line.startsWith(QStringLiteral(\"### \"))")))
        << "a \"## \" line cannot also start with \"### \"";
}

// T10 (ANTS-5412) — append_finding strips leaked tool-call markup from a
// finding's fields and names what it removed.
TEST(McpFeedbackLog, Ants5412AppendFindingScrubsLeakedToolMarkup) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = dir.path() + "/Proj_Ants_MCP_Feedback.md";
    RemoteControl rc(nullptr);
    QJsonObject req;
    req["path"] = p; req["caller_cwd"] = dir.path();
    req["op"] = "append_finding"; req["date"] = "2026-06-03";
    QJsonArray fs;
    fs.append(finding("Title</invoke>", "What happened.\n<parameter name=\"kind\">fix</parameter>"));
    req["findings"] = fs;
    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    ASSERT_TRUE(env.value("ok").toBool()) << "append should succeed";
    EXPECT_EQ(env.value("scrubbed_params").toArray(), QJsonArray{"kind"});
    const QByteArray on = ants_test::slurpBytes(p);
    EXPECT_TRUE(on.contains("What happened."));
    EXPECT_FALSE(on.contains("<parameter"));
    EXPECT_FALSE(on.contains("</invoke>"));
}
