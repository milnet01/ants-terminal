// ANTS-4471 — a feedback_query miss must offer candidates, or say why it
// cannot. See tests/features/feedback_query_shared_root/spec.md.
//
// The reported repro: `feedback_query {caller_cwd:"/home/ants/.claude"}` derives
// /home/ants/.claude_Ants_MCP_Feedback.md, so the ONLY directory searched was
// /home/ants — which holds no feedback file — while the real file is
// claude_config_Ants_MCP_Feedback.md under a scripts tree. Two mismatches at
// once: the corpus is not the caller's parent, and the leaf ".claude" is not
// the file's "claude_config". Nothing in the path connects them.
//
// The verb was never missing the candidate feature (ANTS-3366 shipped it); the
// feature had nothing to find. So the fix is WHERE it looks, plus an actionable
// answer when it still finds nothing. The session that hit this fell back to a
// shell `ls`.
//
// The topology here is deliberately the reported one: the corpus is NOT under
// the caller's parent, so a test that put them together would pass against the
// old code and prove nothing.

#include "../../_support/xdg_guard.h"

#include "config.h"
#include "feedbackfile.h"    // ANTS-4513 INV-12 — the pre-store count
#include "remotecontrol.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringLiteral>
#include <QTemporaryDir>

namespace {

bool writeFile(const QString &path, const QByteArray &body) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const bool ok = (f.write(body) == body.size());
    f.close();
    return ok;
}

QByteArray corpusFile() {
    return "<!-- ants-mcp-feedback: 2 -->\n"
           "# Ants MCP Feedback — Other\n\n"
           "## 2026-08-24 — s\n\n"
           "### Finding A\n\n- **What:** a.\n- **Proposed ID:**\n";
}

// The reported shape, built in two UNRELATED branches of one temp tree:
//   <tmp>/caller/proj      — the project asking (its parent holds no feedback)
//   <tmp>/corpus           — where the *_Ants_MCP_Feedback.md files actually live
struct Layout {
    QString callerProj;
    QString corpusDir;
    QString corpusFilePath;
};

Layout makeLayout(const QTemporaryDir &tmp) {
    Layout l;
    l.callerProj = QDir(tmp.path()).filePath(QStringLiteral("caller/proj"));
    l.corpusDir  = QDir(tmp.path()).filePath(QStringLiteral("corpus"));
    l.corpusFilePath =
        QDir(l.corpusDir).filePath(QStringLiteral("other_Ants_MCP_Feedback.md"));
    QDir().mkpath(l.callerProj);
    return l;
}

QJsonObject queryFor(const QString &root) {
    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = root;
    return rc.cmdFeedbackQuery(req).object();
}

// Sandboxes XDG_CONFIG_HOME so Config reads and writes a throwaway
// config.json. Test mode is deliberately NOT enabled: QStandardPaths ignores
// XDG_CONFIG_HOME when it is, which would send Config at the real user file.
void sandboxConfig(ants_test::XdgGuard &g, const QTemporaryDir &tmp) {
    g.setEnv("XDG_CONFIG_HOME",
             QDir(tmp.path()).filePath(QStringLiteral("cfg")).toUtf8());
}

}  // namespace

// INV-1 — with no key set, a miss is ACTIONABLE rather than terminal: it names
// the directory it searched and the key that would widen the search.
TEST(feedback_query_shared_root, Inv1MissNamesWhatItSearchedAndHow) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const Layout l = makeLayout(tmp);
    ASSERT_TRUE(writeFile(l.corpusFilePath, corpusFile()));

    const QJsonObject env = queryFor(l.callerProj);
    // ANTS-4104 — a DERIVED-path miss is ok:true with found:false ("nobody has
    // filed anything here yet" is the state every project starts in), not a
    // refusal. The candidate fields ride that envelope unchanged.
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    ASSERT_FALSE(env.value(QStringLiteral("found")).toBool())
        << "no feedback file for this project — the verb must not claim one";

    // The reported dead end, closed. `found:false` with nothing else is equally
    // consistent with "no file yet", "wrong basename" and "wrong directory".
    const QJsonArray searched = env.value(QStringLiteral("searched")).toArray();
    ASSERT_EQ(searched.size(), 1)
        << "with no key set, exactly one directory is searched and the "
           "envelope must say which";
    EXPECT_EQ(searched.at(0).toString(),
              QFileInfo(l.callerProj).absoluteDir().absolutePath());

    const QString hint = env.value(QStringLiteral("hint")).toString();
    EXPECT_TRUE(hint.contains(QStringLiteral("claude.mcp_feedback_root")))
        << "the hint must name the key that fixes this: " << hint.toStdString();
}

// INV-2 — with the key set, the corpus IS found, though it lives in a branch
// no path rule could have reached from caller_cwd.
TEST(feedback_query_shared_root, Inv2ConfiguredRootIsSearched) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const Layout l = makeLayout(tmp);
    ASSERT_TRUE(writeFile(l.corpusFilePath, corpusFile()));

    {   // Point the key at the corpus, as a user would.
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(l.corpusDir);
        ASSERT_EQ(cfg.claudeMcpFeedbackRoot(), l.corpusDir)
            << "the key must round-trip through the sandboxed config file";
    }

    const QJsonObject env = queryFor(l.callerProj);
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool());
    ASSERT_FALSE(env.value(QStringLiteral("found")).toBool());

    const QJsonArray cands = env.value(QStringLiteral("candidates")).toArray();
    ASSERT_FALSE(cands.isEmpty())
        << "the corpus is one directory away and the key points at it — this "
           "is the shell `ls` the reporter had to run by hand";
    bool found = false;
    for (const auto &c : cands)
        if (c.toString() == l.corpusFilePath) found = true;
    EXPECT_TRUE(found) << "the configured root's file must be offered";
}

// INV-2b (ANTS-6629) — the key's setter refuses what the other path setters
// refuse: a value holding a NUL, or one over the length cap.
TEST(feedback_query_shared_root, Ants6629SetterRefusesNulAndOverlongPaths) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const QString good = QDir(tmp.path()).filePath(QStringLiteral("corpus"));
    Config cfg;
    cfg.setClaudeMcpFeedbackRoot(good);
    ASSERT_EQ(cfg.claudeMcpFeedbackRoot(), good);

    QString withNul = good;
    withNul.append(QChar(0)).append(QStringLiteral("/etc"));
    cfg.setClaudeMcpFeedbackRoot(withNul);
    EXPECT_EQ(cfg.claudeMcpFeedbackRoot(), good) << "a NUL-embedded path was stored";

    cfg.setClaudeMcpFeedbackRoot(QStringLiteral("/") + QString(5000, QChar('a')));
    EXPECT_EQ(cfg.claudeMcpFeedbackRoot(), good) << "an over-length path was stored";
}

// INV-3 — setting the key does not COST the default directory. Both are
// searched, so configuring it cannot break the common case (a project sitting
// beside its corpus), and a root that IS the parent yields one entry, not two.
TEST(feedback_query_shared_root, Inv3DefaultDirStillSearchedAndDeduped) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const Layout l = makeLayout(tmp);

    // A feedback file in the DEFAULT location (the caller's parent), and the
    // key pointed at that very same directory.
    const QString parent = QFileInfo(l.callerProj).absoluteDir().absolutePath();
    const QString sibling =
        QDir(parent).filePath(QStringLiteral("neighbour_Ants_MCP_Feedback.md"));
    ASSERT_TRUE(writeFile(sibling, corpusFile()));
    {
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(parent);
    }

    const QJsonObject env = queryFor(l.callerProj);
    const QJsonArray cands = env.value(QStringLiteral("candidates")).toArray();
    ASSERT_FALSE(cands.isEmpty())
        << "the default directory must still be searched when a key is set";
    int hits = 0;
    for (const auto &c : cands)
        if (c.toString() == sibling) ++hits;
    EXPECT_EQ(hits, 1)
        << "scanning one directory twice must not offer the same file twice";

    // A key pointing elsewhere adds to the default directory, never replaces it.
    ASSERT_TRUE(writeFile(l.corpusFilePath, corpusFile()));
    {
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(l.corpusDir);
    }
    EXPECT_TRUE(queryFor(l.callerProj).value(QStringLiteral("candidates")).toArray()
                    .contains(QJsonValue(sibling)))
        << "the default directory's file was lost to the configured root";
}

// ANTS-4647 — the WRITE side of the same key. ANTS-4647 refuses to derive for
// a nested project, because the derived file would land where no maintainer
// sweep globs it. But a user who set `claude.mcp_feedback_root` has already
// answered the question that refusal would ask, so the declared corpus
// REDIRECTS the derivation instead of triggering it. Refusing there would
// contradict INV-2 above, which requires the key to produce an answer.
TEST(feedback_query_shared_root, Ants4647ConfiguredRootRedirectsAWrite) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const Layout l = makeLayout(tmp);
    ASSERT_TRUE(writeFile(l.corpusFilePath, corpusFile()));
    {
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(l.corpusDir);
    }

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = l.callerProj;
    req[QStringLiteral("op")]         = QStringLiteral("append_finding");
    req[QStringLiteral("date")]       = QStringLiteral("2026-08-25");
    QJsonObject f;
    f[QStringLiteral("title")] = QStringLiteral("T");
    f[QStringLiteral("what")]  = QStringLiteral("w");
    QJsonArray fs; fs.append(f);
    req[QStringLiteral("findings")] = fs;

    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();

    const QString wrote = env.value(QStringLiteral("path")).toString();
    EXPECT_EQ(QFileInfo(wrote).absolutePath(), l.corpusDir)
        << "the declared corpus is the shared root — write there, not beside "
           "the project";
    EXPECT_TRUE(QFileInfo::exists(wrote));
    // And NOT the stranded default the derivation would otherwise have picked.
    EXPECT_FALSE(QFileInfo::exists(
        QDir(QFileInfo(l.callerProj).absolutePath())
            .filePath(QStringLiteral("proj_Ants_MCP_Feedback.md"))));
}

// ANTS-6259 — the redirect picks a name the way the parent-folder route does,
// so a leaf that only normalises to the file's stem (`Fin_Break` against
// `finbreak_…`) finds the real file instead of starting an empty one, and the
// reply says why it went to the configured root.
TEST(feedback_query_shared_root, Ants6259RedirectMatchesANormalisedStem) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const QString caller = QDir(tmp.path()).filePath(QStringLiteral("caller/Fin_Break"));
    const QString corpus = QDir(tmp.path()).filePath(QStringLiteral("corpus"));
    const QString real = QDir(corpus).filePath(QStringLiteral("finbreak_Ants_MCP_Feedback.md"));
    QDir().mkpath(caller);
    ASSERT_TRUE(writeFile(real, corpusFile()));
    {
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(corpus);
    }

    RemoteControl rc(nullptr);
    QJsonObject req;
    req[QStringLiteral("caller_cwd")] = caller;
    req[QStringLiteral("op")]         = QStringLiteral("append_finding");
    req[QStringLiteral("date")]       = QStringLiteral("2026-11-15");
    QJsonObject f;
    f[QStringLiteral("title")] = QStringLiteral("T");
    f[QStringLiteral("what")]  = QStringLiteral("w");
    QJsonArray fs; fs.append(f);
    req[QStringLiteral("findings")] = fs;

    const QJsonObject env = rc.cmdFeedbackLog(req).object();
    ASSERT_TRUE(env.value(QStringLiteral("ok")).toBool())
        << env.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_EQ(env.value(QStringLiteral("path")).toString(), real)
        << "the redirect started a new file beside the real one";
    EXPECT_FALSE(env.value(QStringLiteral("path_derived_reason")).toString().isEmpty())
        << "the reply does not say the path came from claude.mcp_feedback_root";
}

// ANTS-4896 — the READ side of the same key, one call earlier. `feedback_query`
// consults `claude.mcp_feedback_root`; `session_orient`'s `feedback_pending`
// block hardcoded the parent of the project root, so one build answered the
// same question two ways. Measured 2026-09-06: the corpus moved to its own
// folder and the session-start summary reported files_scanned:0 — which is
// byte-identical to "nothing is waiting", the one reading the block exists to
// prevent.
//
// The topology is INV-2's: a corpus no path rule reaches from caller_cwd. The
// maintainer gate is the format-standard doc, so the caller project ships one.
namespace {

// feedback_pending is gated to the project that owns the triage, detected by
// the standard it ships. Without this the block is absent by design.
bool makeMaintainerProject(const QString &root) {
    return writeFile(QDir(root).filePath(
                         QStringLiteral("docs/standards/mcp-feedback-files.md")),
                     "# format standard\n");
}

// The block's own builder, not the bundle: cmdSessionOrient refuses with
// no_window when there is no MainWindow, and a headless test has none. That
// refusal is why the block was extracted (ANTS-4896) rather than scraped.
QJsonObject feedbackPendingFor(const QString &root) {
    return RemoteControl::buildFeedbackPendingBlock(root);
}

}  // namespace

// INV-5 — with the key set, feedback_pending scans the configured corpus.
TEST(feedback_query_shared_root, Inv5PendingScansConfiguredRoot) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const Layout l = makeLayout(tmp);
    ASSERT_TRUE(makeMaintainerProject(l.callerProj));
    ASSERT_TRUE(writeFile(l.corpusFilePath, corpusFile()));
    {
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(l.corpusDir);
    }

    const QJsonObject fp = feedbackPendingFor(l.callerProj);
    ASSERT_FALSE(fp.isEmpty())
        << "the maintainer gate is satisfied — the block must be present";

    EXPECT_EQ(fp.value(QStringLiteral("files_scanned")).toInt(), 1)
        << "the configured corpus holds one feedback file and must be read";
    EXPECT_EQ(fp.value(QStringLiteral("files_with_pending")).toInt(), 1)
        << "that file carries an un-triaged finding";

    const QJsonArray files = fp.value(QStringLiteral("files")).toArray();
    ASSERT_EQ(files.size(), 1);
    EXPECT_EQ(files.at(0).toObject().value(QStringLiteral("file")).toString(),
              QFileInfo(l.corpusFilePath).fileName());

    // The corpus a reader should open is the declared one, not the parent that
    // holds nothing.
    EXPECT_EQ(fp.value(QStringLiteral("shared_root")).toString(), l.corpusDir);
}

// INV-6 — an empty scan says where it looked. files_scanned:0 with nothing
// else is equally consistent with "no contributor input" and "the corpus is
// not where I looked", and those two want opposite responses.
TEST(feedback_query_shared_root, Inv6PendingNamesWhatItSearched) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const Layout l = makeLayout(tmp);
    ASSERT_TRUE(makeMaintainerProject(l.callerProj));
    ASSERT_TRUE(writeFile(l.corpusFilePath, corpusFile()));
    // No key set: the corpus is unreachable, exactly as the reported repro.

    const QJsonObject fp = feedbackPendingFor(l.callerProj);
    ASSERT_FALSE(fp.isEmpty());
    ASSERT_EQ(fp.value(QStringLiteral("files_scanned")).toInt(), 0)
        << "with no key the corpus is out of reach — this is the state under "
           "test, not a failure";

    const QJsonArray searched = fp.value(QStringLiteral("searched")).toArray();
    ASSERT_EQ(searched.size(), 1)
        << "an empty scan must name the directory it read";
    EXPECT_EQ(searched.at(0).toString(),
              QFileInfo(l.callerProj).absoluteDir().absolutePath());
}

// INV-7 — the configured root ADDS, as it does on the query side (INV-3).
// A project sitting beside its corpus must not lose it by setting the key,
// and one directory scanned twice must not double-count a file.
TEST(feedback_query_shared_root, Inv7PendingKeepsDerivedRootAndDedupes) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const Layout l = makeLayout(tmp);
    ASSERT_TRUE(makeMaintainerProject(l.callerProj));

    // One file in the DERIVED directory, one in the configured corpus.
    const QString parent = QFileInfo(l.callerProj).absoluteDir().absolutePath();
    const QString sibling =
        QDir(parent).filePath(QStringLiteral("neighbour_Ants_MCP_Feedback.md"));
    ASSERT_TRUE(writeFile(sibling, corpusFile()));
    ASSERT_TRUE(writeFile(l.corpusFilePath, corpusFile()));
    {
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(l.corpusDir);
    }

    const QJsonObject fp = feedbackPendingFor(l.callerProj);
    ASSERT_FALSE(fp.isEmpty());
    EXPECT_EQ(fp.value(QStringLiteral("files_scanned")).toInt(), 2)
        << "both roots are scanned — configuring the key must not cost the "
           "directory that was scanned before it existed";
    EXPECT_EQ(fp.value(QStringLiteral("files_with_pending")).toInt(), 2);

    // The key naming the derived directory by another spelling (a symlink):
    // one directory, one count.
    const QString spelled = QDir(tmp.path()).filePath(QStringLiteral("caller-link"));
    ASSERT_TRUE(QFile::link(parent, spelled));
    {
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(spelled);
    }
    EXPECT_EQ(feedbackPendingFor(l.callerProj)
                  .value(QStringLiteral("files_scanned")).toInt(), 1)
        << "one directory reached twice was counted twice";
}

// ANTS-4941 — a finding with NO `**Proposed ID:**` line at all is a THIRD
// state, and feedback_pending could not see it.
//
// The v2 delta rule keys on an UNFILLED slot. A MISSING slot is what
// `suspectedUntagged` carries, and this block consulted only `deltaPresent`
// and `awaiting`, short-circuiting before it. Measured 2026-09-07 on
// claude_config: findings appended on 2026-08-28 and 2026-09-02 sat untriaged
// until a session read `suspected_untagged` by hand, while both the delta and
// this block said nothing was waiting.
//
// It matters more than the number of findings suggests: this block is the ONLY
// always-on surface for "which files have new contributor input", so a finding
// it cannot see is one nothing else will ever raise — the next sweep asks the
// same verb the same question.
namespace {

// A v2 file whose single finding carries NO id line. Slotless, so the delta
// rule cannot see it; finding-shaped, so `suspectedUntagged` can.
QByteArray slotlessCorpus() {
    return
        "# Ants MCP feedback — other\n"
        "\n"
        "<!-- ants-mcp-feedback: 2 -->\n"
        "\n"
        "## 2026-08-28 — a session\n"
        "\n"
        "### a finding nobody stamped a slot onto\n"
        "\n"
        "- **What:** it was appended by hand, so no blank Proposed ID line\n"
        "  was ever written under it.\n"
        "- **Impact:** invisible to the delta, and until ANTS-4941 invisible\n"
        "  to feedback_pending too.\n";
}

}  // namespace

TEST(feedback_query_shared_root, Ants4941SlotlessFindingIsPendingInput) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const Layout l = makeLayout(tmp);
    ASSERT_TRUE(makeMaintainerProject(l.callerProj));
    {
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(l.corpusDir);
    }
    ASSERT_TRUE(writeFile(l.corpusFilePath, slotlessCorpus()));

    // The premise: the delta genuinely cannot see it. If this ever fails the
    // parser changed and this test is asserting the wrong thing.
    RemoteControl rcq(nullptr);
    QJsonObject qreq;
    qreq[QStringLiteral("caller_cwd")] = l.callerProj;
    qreq[QStringLiteral("path")]       = l.corpusFilePath;
    const QJsonObject q = rcq.cmdFeedbackQuery(qreq).object();
    ASSERT_TRUE(q.value(QStringLiteral("ok")).toBool())
        << q.value(QStringLiteral("error")).toString().toStdString();
    EXPECT_FALSE(q.value(QStringLiteral("delta_present")).toBool())
        << "premise: a MISSING slot is not an unfilled one, so the v2 delta "
           "rule does not fire on it";
    EXPECT_EQ(q.value(QStringLiteral("suspected_untagged")).toArray().size(), 1)
        << "premise: but suspected_untagged does carry it";

    const QJsonObject fp = feedbackPendingFor(l.callerProj);
    ASSERT_FALSE(fp.isEmpty()) << "the maintainer gate should be open here";

    EXPECT_EQ(fp.value(QStringLiteral("total_suspected_untagged")).toInt(), 1)
        << "ANTS-4941: the slotless finding is counted";

    const QJsonArray files = fp.value(QStringLiteral("files")).toArray();
    ASSERT_EQ(files.size(), 1)
        << "ANTS-4941: the file must LIST — before this, a file whose only "
           "pending input was slotless was skipped entirely, and silence read "
           "as 'nothing is waiting'";
    const QJsonObject row = files.at(0).toObject();
    EXPECT_EQ(row.value(QStringLiteral("suspected_untagged_count")).toInt(), 1);
    EXPECT_FALSE(row.contains(QStringLiteral("delta_line_count")))
        << "ANTS-4941: reported under its OWN key — an unfilled slot wants an "
           "id, a missing one wants a slot inserted first, and folding them "
           "would make the remedy unguessable from the row";

    EXPECT_EQ(fp.value(QStringLiteral("files_with_pending")).toInt(), 1)
        << "ANTS-4941: the summary must agree with the row it is summarising";
}

// A fully triaged file stays silent, so the new counter cannot turn every
// session start into a false to-do.
TEST(feedback_query_shared_root, Ants4941TriagedFileStaysSilent) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const Layout l = makeLayout(tmp);
    ASSERT_TRUE(makeMaintainerProject(l.callerProj));
    {
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(l.corpusDir);
    }
    ASSERT_TRUE(writeFile(
        l.corpusFilePath,
        "# Ants MCP feedback — other\n"
        "\n"
        "<!-- ants-mcp-feedback: 2 -->\n"
        "\n"
        "## 2026-08-28 — a session\n"
        "\n"
        "### a finding that was triaged\n"
        "\n"
        "- **What:** it carries an assigned id.\n"
        "- **Proposed ID:** ANTS-1234\n"));

    const QJsonObject fp = feedbackPendingFor(l.callerProj);
    ASSERT_FALSE(fp.isEmpty());
    EXPECT_EQ(fp.value(QStringLiteral("total_suspected_untagged")).toInt(), 0);
    EXPECT_EQ(fp.value(QStringLiteral("files")).toArray().size(), 0)
        << "ANTS-4941: a triaged file is not pending input";
    EXPECT_EQ(fp.value(QStringLiteral("files_with_pending")).toInt(), 0);
}

// ANTS-4513 INV-12 — the block now counts from the store's finding rows. For
// a corpus whose files all import, its counts equal the ones parse() gives
// over the same files, which is how the block counted before the store.
namespace {

const char *kPendingCorpus[][2] = {
    {"Untriaged_Ants_MCP_Feedback.md",
     "<!-- ants-mcp-feedback: 2 -->\n# Ants MCP Feedback — U\n\n"
     "## 2026-10-01 — s\n\n### open one\n\n- **What:** a.\n"
     "- **Proposed ID:** _(maintainer to assign)_\n\n"
     "### asked one\n\n- **What:** b.\n"
     "- **Proposed ID:** _(awaiting reporter — which?)_\n\n"
     "### closed one\n\n- **What:** c.\n- **Proposed ID:** n/a — dup\n"},
    {"AwaitingOnly_Ants_MCP_Feedback.md",
     "<!-- ants-mcp-feedback: 2 -->\n# Ants MCP Feedback — A\n\n"
     "## 2026-10-02 — s\n\n### asked\n\n- **What:** q.\n"
     "- **Proposed ID:** _(awaiting reporter)_\n"},
    {"Slotless_Ants_MCP_Feedback.md",
     "<!-- ants-mcp-feedback: 2 -->\n# Ants MCP Feedback — S\n\n"
     "## 2026-10-03 — s\n\n### no slot\n\n- **What:** w.\n- **Repro:** r.\n"},
    {"Triaged_Ants_MCP_Feedback.md",
     "<!-- ants-mcp-feedback: 2 -->\n# Ants MCP Feedback — T\n\n"
     "## 2026-10-04 — s\n\n### done\n\n- **What:** d.\n"
     "- **Proposed ID:** ANTS-1234\n"},
};

}  // namespace

TEST(feedback_query_shared_root, Ants4513Inv12StoreCountsMatchParse) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const Layout l = makeLayout(tmp);
    ASSERT_TRUE(makeMaintainerProject(l.callerProj));
    {
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(l.corpusDir);
    }
    int withPending = 0, pendingLines = 0, awaiting = 0, suspected = 0;
    for (const auto &f : kPendingCorpus) {
        const QString text = QString::fromUtf8(f[1]);
        ASSERT_TRUE(writeFile(QDir(l.corpusDir).filePath(QString::fromUtf8(f[0])), text.toUtf8()));
        // The pre-store count, from parse() alone.
        const FeedbackFile::ParseResult pr = FeedbackFile::parse(text);
        const int deltaFindings = pr.deltaPresent
            ? int(pr.delta.count(QStringLiteral("\n### "))
                  + (pr.delta.startsWith(QStringLiteral("### ")) ? 1 : 0))
            : 0;
        const bool inbox = pr.deltaPresent && deltaFindings != int(pr.awaiting.size());
        awaiting  += int(pr.awaiting.size());
        suspected += int(pr.suspectedUntagged.size());
        if (inbox) pendingLines += pr.deltaLineCount;
        if (inbox || !pr.suspectedUntagged.isEmpty()) ++withPending;
    }
    ASSERT_GT(withPending, 0) << "premise: the corpus has pending input";

    const QJsonObject fp = feedbackPendingFor(l.callerProj);
    ASSERT_FALSE(fp.isEmpty());
    EXPECT_EQ(fp.value(QStringLiteral("files_scanned")).toInt(), 4);
    EXPECT_EQ(fp.value(QStringLiteral("files_with_pending")).toInt(), withPending);
    EXPECT_EQ(fp.value(QStringLiteral("total_pending_lines")).toInt(), pendingLines);
    EXPECT_EQ(fp.value(QStringLiteral("total_awaiting")).toInt(), awaiting);
    EXPECT_EQ(fp.value(QStringLiteral("total_suspected_untagged")).toInt(), suspected);
    EXPECT_TRUE(fp.value(QStringLiteral("import_refused")).toArray().isEmpty());
}

// ANTS-4513 § 4.6 — a file whose import refuses is listed under
// import_refused with its code, and counted nowhere.
TEST(feedback_query_shared_root, Ants4513RefusedImportIsListedNotCounted) {
    ants_test::XdgGuard g;
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    sandboxConfig(g, tmp);
    const Layout l = makeLayout(tmp);
    ASSERT_TRUE(makeMaintainerProject(l.callerProj));
    {
        Config cfg;
        cfg.setClaudeMcpFeedbackRoot(l.corpusDir);
    }
    ASSERT_TRUE(writeFile(QDir(l.corpusDir).filePath(QStringLiteral("Old_Ants_MCP_Feedback.md")),
                          "# Ants MCP Feedback — Old\n\n## 2026-01-01 — s\n\n"
                          "### v1 finding\n\n- **What:** x.\n"));
    const QJsonObject fp = feedbackPendingFor(l.callerProj);
    ASSERT_FALSE(fp.isEmpty());
    EXPECT_EQ(fp.value(QStringLiteral("files_scanned")).toInt(), 0);
    EXPECT_EQ(fp.value(QStringLiteral("files_with_pending")).toInt(), 0);
    const QJsonArray refused = fp.value(QStringLiteral("import_refused")).toArray();
    ASSERT_EQ(refused.size(), 1);
    EXPECT_EQ(refused.at(0).toObject().value(QStringLiteral("file")).toString(),
              QStringLiteral("Old_Ants_MCP_Feedback.md"));
    EXPECT_EQ(refused.at(0).toObject().value(QStringLiteral("code")).toString(),
              QStringLiteral("not_v2"));
}
