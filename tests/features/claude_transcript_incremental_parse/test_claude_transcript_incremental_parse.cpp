// Feature-conformance test for ANTS-5050 — incremental Claude-transcript
// parse from a byte cursor. Links the real walker and both real trackers and
// drives them against transcripts written to a temp dir, so the resumable
// path under test is the one the trackers run.
//
// INV labels qualified ANTS-5050-INV-N. See spec.md.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"
#include "claudebgtasks.h"
#include "clauderequests.h"
#include "claudetasklist.h"
#include "claudetranscriptwalker.h"

#include <gtest/gtest.h>
#include <QByteArray>
#include <QFile>
#include <QIODevice>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>

ANTS_TEST_SCOPE();

namespace {

// --- fixture builders -------------------------------------------------

QByteArray todoWrite(const char *status, const char *subject) {
    return QByteArray(
               "{\"type\":\"assistant\",\"timestamp\":\"2026-09-12T10:00:00.000Z\","
               "\"message\":{\"content\":[{\"type\":\"tool_use\",\"id\":\"toolu_t\","
               "\"name\":\"TodoWrite\",\"input\":{\"todos\":[{\"content\":\"")
           + subject + "\",\"status\":\"" + status + "\",\"activeForm\":\"doing\"}]}}]}}\n";
}

QByteArray bgLaunch(const char *seq) {
    const QByteArray tu = QByteArray("toolu_") + seq;
    const QByteArray bg = QByteArray("bg") + seq;
    return QByteArray(
               "{\"type\":\"assistant\",\"timestamp\":\"2026-09-12T10:00:00.000Z\","
               "\"message\":{\"content\":[{\"type\":\"tool_use\",\"id\":\"")
           + tu
           + "\",\"name\":\"Bash\",\"input\":{\"command\":\"sleep 1\",\"description\":"
             "\"d\",\"run_in_background\":true}}]}}\n"
             "{\"type\":\"user\",\"timestamp\":\"2026-09-12T10:00:01.000Z\","
             "\"toolUseResult\":{\"backgroundTaskId\":\"" + bg
           + "\"},\"message\":{\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\""
           + tu + "\",\"content\":\"running in background with ID: " + bg
           + ". Output is being written to: /tmp/ants-5050-absent-" + bg + ".output\"}]}}\n";
}

// A line the walker must skip, so the cursor is exercised over non-events.
QByteArray blankAndJunk() {
    return QByteArray("\n[1,2,3]\n");
}

void writeAll(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    ASSERT_EQ(f.write(bytes), bytes.size());
}

void appendTo(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::Append));
    ASSERT_EQ(f.write(bytes), bytes.size());
}

// The same bytes with every character but the newlines blanked. The file keeps
// its size and its line breaks, so canResume still accepts a cursor into it,
// but a cold walk finds only blank lines where the events were. INV-9 uses it
// to tell a resumed tracker from one that walked again.
QByteArray blankedSameShape(QByteArray bytes) {
    for (char &c : bytes)
        if (c != '\n') c = ' ';
    return bytes;
}

// Count the events a walk yields, so INV-2 can be stated about visits rather
// than about a tracker's filtered output.
int visitCount(const QString &path, ClaudeTranscript::Cursor &cur) {
    int n = 0;
    ClaudeTranscript::walkFrom(path, cur,
        [&](const QJsonObject &, qint64) { ++n; });
    return n;
}

}  // namespace

// --- INV-1 — a partial trailing line is not consumed ------------------

TEST(TranscriptIncremental, PartialTrailingLineIsNotConsumed) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");

    // A complete event, then a line cut mid-write (no newline).
    QByteArray partial = todoWrite("pending", "one");
    partial += "{\"type\":\"assistant\",\"message\":{\"conte";
    writeAll(p, partial);

    ClaudeTranscript::Cursor cur;
    const int first = visitCount(p, cur);
    EXPECT_EQ(first, 1) << "only the complete line should be visited";
    // The cursor must sit at the first byte of the partial line, not at EOF.
    EXPECT_EQ(cur.offset, todoWrite("pending", "one").size())
        << "cursor consumed a line that had no newline";

    // Completing that line must make it visible exactly once.
    appendTo(p, "nt\":[]}}\n");
    const int second = visitCount(p, cur);
    EXPECT_EQ(second, 1) << "the completed line should be visited once";
}

// --- INV-2 — an incremental walk visits only the appended events ------

TEST(TranscriptIncremental, IncrementalVisitsOnlyAppendedEvents) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");

    writeAll(p, todoWrite("pending", "one") + blankAndJunk());

    ClaudeTranscript::Cursor cur;
    EXPECT_EQ(visitCount(p, cur), 1);

    appendTo(p, todoWrite("completed", "one"));
    EXPECT_EQ(visitCount(p, cur), 1)
        << "a resumed walk must not revisit events before the cursor";

    // Nothing appended — nothing visited.
    EXPECT_EQ(visitCount(p, cur), 0);

    // The sidechain and compact-summary skips apply to a resumed walk too.
    appendTo(p, "{\"type\":\"assistant\",\"isSidechain\":true}\n"
                "{\"type\":\"user\",\"isCompactSummary\":true}\n");
    EXPECT_EQ(visitCount(p, cur), 0);
}

// --- INV-3 — the cursor tracks consumed bytes, not a size sample ------

TEST(TranscriptIncremental, CursorTracksConsumedNotSampledSize) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");

    const QByteArray body = todoWrite("pending", "one");
    writeAll(p, body);

    ClaudeTranscript::Cursor cur;
    visitCount(p, cur);
    EXPECT_EQ(cur.offset, body.size())
        << "cursor must land on the consumed-line boundary";

    // A write landing after the walk must leave the cursor behind EOF, so the
    // next walk picks those bytes up. ANTS-1458 INV-4 depends on this.
    appendTo(p, todoWrite("completed", "one"));
    EXPECT_LT(cur.offset, QFile(p).size());

    // A write landing DURING the walk: whether this walk reads it or not, it
    // is visited exactly once over this walk and the next. A cursor taken from
    // a size sample before the read would visit it twice.
    writeAll(p, body);
    ClaudeTranscript::Cursor mid;
    int visits = 0;
    ClaudeTranscript::walkFrom(p, mid, [&](const QJsonObject &, qint64) {
        if (++visits == 1) appendTo(p, todoWrite("completed", "one"));
    });
    visits += visitCount(p, mid);
    EXPECT_EQ(visits, 2);
    EXPECT_EQ(mid.offset, QFile(p).size());
}

// --- INV-4 — staleness forces a full re-walk --------------------------

TEST(TranscriptIncremental, TruncationForcesFullRewalk) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");

    writeAll(p, todoWrite("pending", "one") + todoWrite("pending", "two"));
    ClaudeTranscript::Cursor cur;
    visitCount(p, cur);
    EXPECT_TRUE(ClaudeTranscript::canResume(p, cur));

    // Truncate to nothing: the offset is now past EOF.
    writeAll(p, QByteArray());
    EXPECT_FALSE(ClaudeTranscript::canResume(p, cur));
}

TEST(TranscriptIncremental, ShrinkForcesFullRewalk) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");

    writeAll(p, todoWrite("pending", "one") + todoWrite("pending", "two"));
    ClaudeTranscript::Cursor cur;
    visitCount(p, cur);

    writeAll(p, todoWrite("pending", "one"));
    EXPECT_FALSE(ClaudeTranscript::canResume(p, cur))
        << "a shorter file must not be resumed against the old offset";
}

TEST(TranscriptIncremental, RewriteInPlaceForcesFullRewalk) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");

    writeAll(p, todoWrite("pending", "one"));
    ClaudeTranscript::Cursor cur;
    visitCount(p, cur);
    const qint64 offset = cur.offset;

    // Same length or longer, but the byte before the offset is no longer a
    // newline — the file was rewritten rather than appended to.
    QByteArray rewritten(offset, 'x');
    rewritten += "\n";
    rewritten += todoWrite("pending", "two");
    writeAll(p, rewritten);
    EXPECT_FALSE(ClaudeTranscript::canResume(p, cur))
        << "an in-place rewrite must not be resumed";
}

TEST(TranscriptIncremental, UnprimedCursorNeverResumes) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");
    writeAll(p, todoWrite("pending", "one"));

    ClaudeTranscript::Cursor fresh;
    EXPECT_FALSE(ClaudeTranscript::canResume(p, fresh));
}

// --- INV-5 — the tail cap is a cold-walk rule only --------------------

TEST(TranscriptIncremental, ResumedWalkIgnoresTailCap) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");

    // Prime on a small file, then append more than the cap: a resumed walk
    // that applied the tail cap would skip the first of the appended events.
    writeAll(p, todoWrite("pending", "one"));
    ClaudeTranscript::Cursor cur;
    visitCount(p, cur);

    const QByteArray event =
        todoWrite("completed", QByteArray(64 * 1024, 's').constData());
    const int events = int(ClaudeTranscript::kMaxWalkBytes / event.size()) + 2;
    appendTo(p, event.repeated(events));
    EXPECT_EQ(visitCount(p, cur), events)
        << "a resumed walk must read to EOF regardless of the cap";
}

// --- INV-7 — a stepped parse equals a cold parse ----------------------

TEST(TranscriptIncremental, SteppedParseEqualsColdParseTaskList) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString stepped = dir.filePath("stepped.jsonl");
    const QString cold = dir.filePath("cold.jsonl");

    // Each chunk is one append, as Claude would write it.
    const QByteArray chunks[] = {
        todoWrite("pending", "one"),
        blankAndJunk(),
        todoWrite("in_progress", "one"),
        todoWrite("completed", "one"),
    };

    writeAll(stepped, QByteArray());
    ClaudeTranscript::Cursor cur;
    ClaudeTaskAccum acc;
    QList<ClaudeTask> steppedResult;
    QByteArray whole;
    for (const QByteArray &chunk : chunks) {
        appendTo(stepped, chunk);
        whole += chunk;
        if (!ClaudeTranscript::canResume(stepped, cur)) {
            cur = {};
            acc = {};
        }
        steppedResult =
            ClaudeTaskListTracker::parseIncremental(stepped, cur, acc);
    }

    writeAll(cold, whole);
    const QList<ClaudeTask> coldResult =
        ClaudeTaskListTracker::parseTranscript(cold);

    ASSERT_EQ(steppedResult.size(), coldResult.size())
        << "stepped and cold parses disagree on entry count";
    for (int i = 0; i < coldResult.size(); ++i) {
        EXPECT_EQ(steppedResult[i].subject, coldResult[i].subject);
        EXPECT_EQ(steppedResult[i].status, coldResult[i].status);
    }
}

TEST(TranscriptIncremental, SteppedParseEqualsColdParseBgTasks) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString stepped = dir.filePath("stepped.jsonl");
    const QString cold = dir.filePath("cold.jsonl");

    const QByteArray chunks[] = {
        bgLaunch("1"),
        blankAndJunk(),
        bgLaunch("2"),
    };

    writeAll(stepped, QByteArray());
    ClaudeTranscript::Cursor cur;
    ClaudeBgTaskAccum acc;
    QList<ClaudeBackgroundTask> steppedResult;
    QByteArray whole;
    for (const QByteArray &chunk : chunks) {
        appendTo(stepped, chunk);
        whole += chunk;
        if (!ClaudeTranscript::canResume(stepped, cur)) {
            cur = {};
            acc = {};
        }
        steppedResult = ClaudeBgTaskTracker::parseIncremental(stepped, cur, acc);
    }

    writeAll(cold, whole);
    const QList<ClaudeBackgroundTask> coldResult =
        ClaudeBgTaskTracker::parseTranscript(cold);

    ASSERT_EQ(steppedResult.size(), coldResult.size())
        << "stepped and cold parses disagree on entry count";
    for (int i = 0; i < coldResult.size(); ++i)
        EXPECT_EQ(steppedResult[i].id, coldResult[i].id);
}

// --- INV-8 — the full-parse contract is unchanged ---------------------

TEST(TranscriptIncremental, FullParseContractUnchanged) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");

    writeAll(p, todoWrite("pending", "one") + blankAndJunk()
                    + todoWrite("completed", "one"));

    // parseTranscript still takes a path and returns the tracker's list; the
    // last TodoWrite snapshot still wins.
    const QList<ClaudeTask> out = ClaudeTaskListTracker::parseTranscript(p);
    ASSERT_EQ(out.size(), 1);
    EXPECT_EQ(out[0].status, QStringLiteral("completed"));

    // And walk() still reports the latest-event clock.
    const qint64 latest = ClaudeTranscript::walk(
        p, [](const QJsonObject &, qint64) {});
    EXPECT_GT(latest, 0);
}

// --- INV-6 — a path change resets the cursor --------------------------
//
// setTranscriptPath is where the reset happens, through rebindWalkState; the
// tracker's cursor and accumulator are not public, so this checks the reset
// at its source (ANTS-6228 moved both into claudetranscripttracker.*).

namespace {
// The text from `sig` up to the first `close` after it; empty if either is missing.
std::string bodyFrom(const std::string &src, const char *sig, const char *close) {
    const std::size_t fn = src.find(sig);
    if (fn == std::string::npos) return {};
    const std::size_t end = src.find(close, fn);
    if (end == std::string::npos) return {};
    return src.substr(fn, end - fn);
}
}  // namespace

TEST(TranscriptIncremental, PathChangeResetsCursor) {
    const std::string cpp = ants_test::slurpFile(SRC_TRANSCRIPT_TRACKER_CPP_PATH);
    const std::string h   = ants_test::slurpFile(SRC_TRANSCRIPT_TRACKER_H_PATH);
    ASSERT_FALSE(cpp.empty()) << "could not read claudetranscripttracker.cpp";
    ASSERT_FALSE(h.empty()) << "could not read claudetranscripttracker.h";

    // setTranscriptPath must rebind the walk state beside the m_lastRescan*
    // resets, or a path change can resume against the old file.
    const std::string setPath = bodyFrom(
        cpp, "void ClaudeTranscriptTracker::setTranscriptPath", "\n}");
    ASSERT_FALSE(setPath.empty());
    EXPECT_NE(setPath.find("rebindWalkState()"), std::string::npos)
        << "setTranscriptPath does not rebind the walk state";

    const std::string rebind =
        bodyFrom(h, "void rebindWalkState() override", "\n    }");
    ASSERT_FALSE(rebind.empty());
    EXPECT_NE(rebind.find("m_walk = ClaudeTranscript::walkCache<Accum>().acquire(transcriptPath())"),
              std::string::npos)
        << "rebindWalkState does not replace the walk state with the new path's";
}

// --- INV-6 — kept state is never used for another path ----------------
//
// q holds p's bytes blanked, then one new launch. If p's kept cursor were used
// for q, canResume would accept it and the tracker would report p's tasks.

TEST(TranscriptIncremental, PathChangeNeverTakesAnotherPathsState) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("p.jsonl");
    const QString q = dir.filePath("q.jsonl");
    const QByteArray pBytes = bgLaunch("1") + bgLaunch("2");
    writeAll(p, pBytes);
    writeAll(q, blankedSameShape(pBytes) + bgLaunch("3"));

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(p);
    ASSERT_EQ(tracker.tasks().size(), 2);
    tracker.setTranscriptPath(q);
    EXPECT_EQ(tracker.tasks().size(), 1)
        << "binding q resumed from the state kept for p";
}

// --- INV-9 — a re-bound path resumes from its kept state --------------

TEST(TranscriptIncremental, RebindResumesTaskListFromKeptState) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("tasks.jsonl");
    const QByteArray first = todoWrite("pending", "one");
    writeAll(p, first);

    ClaudeTaskListTracker tracker;
    tracker.setTranscriptPath(p);
    ASSERT_EQ(tracker.tasks().size(), 1);
    tracker.setTranscriptPath(QString());  // the tab-switch clear (ANTS-1219-INV-4)
    ASSERT_TRUE(tracker.tasks().isEmpty());

    // The consumed snapshot is blanked and junk appended: only a tracker that
    // resumed still holds the task.
    writeAll(p, blankedSameShape(first) + blankAndJunk());
    tracker.setTranscriptPath(p);
    EXPECT_EQ(tracker.tasks().size(), 1)
        << "re-binding the path walked it again instead of resuming";
}

TEST(TranscriptIncremental, RebindResumesBgTasksFromKeptState) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("bg.jsonl");
    const QByteArray first = bgLaunch("1");
    writeAll(p, first);

    ClaudeBgTaskTracker tracker;
    tracker.setTranscriptPath(p);
    ASSERT_EQ(tracker.tasks().size(), 1);
    tracker.setTranscriptPath(QString());
    ASSERT_TRUE(tracker.tasks().isEmpty());

    writeAll(p, blankedSameShape(first) + bgLaunch("2"));
    tracker.setTranscriptPath(p);
    EXPECT_EQ(tracker.tasks().size(), 2)
        << "re-binding the path walked it again instead of resuming";
}

TEST(TranscriptIncremental, SiblingTrackerResumesFromKeptState) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("shared.jsonl");
    const QByteArray first = bgLaunch("1");
    writeAll(p, first);

    ClaudeBgTaskTracker a;
    a.setTranscriptPath(p);
    ASSERT_EQ(a.tasks().size(), 1);

    writeAll(p, blankedSameShape(first) + bgLaunch("2"));
    ClaudeBgTaskTracker b;
    b.setTranscriptPath(p);
    EXPECT_EQ(b.tasks().size(), 2)
        << "a second tracker on the same transcript walked it cold";
}

// --- INV-10 — the cache is bounded ------------------------------------

TEST(TranscriptIncremental, WalkCacheKeepsOnlyTheMostRecentPaths) {
    ClaudeTranscript::WalkCache<int> cache;
    const int max = ClaudeTranscript::WalkCache<int>::kMaxPaths;
    const auto path = [](int i) { return QStringLiteral("/p%1").arg(i); };
    for (int i = 0; i <= max; ++i) cache.acquire(path(i))->acc = i + 1;

    EXPECT_EQ(cache.acquire(path(max))->acc, max + 1) << "a recent path lost its state";
    EXPECT_EQ(cache.acquire(path(0))->acc, 0)
        << "the least recently acquired path was not evicted";
    EXPECT_EQ(cache.acquire(QString()), nullptr) << "an empty path got a state";
}

// ANTS-7317 — a state a tracker holds is the one every caller gets for its
// path, however many other paths were acquired since.
TEST(TranscriptIncremental, Ants7317HeldStateIsSharedPastEviction) {
    ClaudeTranscript::WalkCache<int> cache;
    const auto held = cache.acquire(QStringLiteral("/held"));
    held->acc = 7;
    for (int i = 0; i <= ClaudeTranscript::WalkCache<int>::kMaxPaths; ++i)
        cache.acquire(QStringLiteral("/p%1").arg(i));

    const auto again = cache.acquire(QStringLiteral("/held"));
    EXPECT_EQ(again.get(), held.get()) << "a held path got a second state";
    EXPECT_EQ(again->acc, 7);
}

// ANTS-7317 — the first tracker to bind a transcript walks it once for every
// kind; the others resume from that walk with the same result.
TEST(TranscriptIncremental, Ants7317OneColdWalkFeedsEveryKind) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("both.jsonl");
    writeAll(p, todoWrite("pending", "one") + bgLaunch("1")
        + "{\"type\":\"assistant\",\"timestamp\":\"2026-09-12T10:00:09.000Z\",\"message\":"
          "{\"id\":\"m\",\"usage\":{\"cache_read_input_tokens\":7}}}\n");

    const int before = ClaudeTranscript::coldWalks.load();
    ClaudeBgTaskTracker bg;
    bg.setTranscriptPath(p);
    ClaudeTaskListTracker tasks;
    tasks.setTranscriptPath(p);
    ClaudeRequestTracker requests;
    requests.setTranscriptPath(p);
    EXPECT_EQ(ClaudeTranscript::coldWalks.load() - before, 1)
        << "a later kind of tracker walked the transcript again";

    EXPECT_EQ(bg.tasks().size(), ClaudeBgTaskTracker::parseTranscript(p).size());
    EXPECT_EQ(tasks.tasks().size(), ClaudeTaskListTracker::parseTranscript(p).size());
    EXPECT_EQ(tasks.tasks().size(), 1);
    ASSERT_EQ(requests.requests().size(), 1);
    EXPECT_EQ(requests.requests().constFirst().cacheReadTokens, 7);
}

// --- ANTS-5416 — a line past the walk window is skipped whole ---------
//
// The cold walk reads only the last kMaxWalkBytes, so it can never parse a
// longer line. A resumed walk now skips such a line too, instead of reading
// it into memory whole, and an unterminated one still holds the cursor
// (INV-1).

namespace {
QByteArray hugeEvent() {
    QByteArray line(
        "{\"type\":\"assistant\",\"timestamp\":\"2026-09-12T10:00:02.000Z\","
        "\"pad\":\"");
    line += QByteArray(ClaudeTranscript::kMaxWalkBytes + 1024, 'x');
    line += "\"}";
    return line;
}
}  // namespace

TEST(TranscriptIncremental, Ants5416OverlongLineIsSkippedOnResume) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");
    writeAll(p, todoWrite("pending", "one"));
    ClaudeTranscript::Cursor cur;
    ASSERT_EQ(visitCount(p, cur), 1);

    appendTo(p, hugeEvent() + "\n");
    appendTo(p, todoWrite("completed", "one"));
    EXPECT_EQ(visitCount(p, cur), 1)
        << "the overlong line is skipped; the event after it is visited";
    EXPECT_EQ(cur.offset, QFile(p).size()) << "the walk consumed both lines";
}

TEST(TranscriptIncremental, Ants5416UnterminatedOverlongLineHoldsTheCursor) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");
    writeAll(p, todoWrite("pending", "one"));
    ClaudeTranscript::Cursor cur;
    ASSERT_EQ(visitCount(p, cur), 1);
    const qint64 lineStart = cur.offset;

    appendTo(p, hugeEvent());  // still being written
    EXPECT_EQ(visitCount(p, cur), 0);
    EXPECT_EQ(cur.offset, lineStart) << "INV-1: an unterminated line is not consumed";

    appendTo(p, "\n");
    appendTo(p, todoWrite("completed", "one"));
    EXPECT_EQ(visitCount(p, cur), 1);
    EXPECT_EQ(cur.offset, QFile(p).size());
}

// --- ANTS-7961 — a large cold walk runs off the GUI thread ------------
//
// INV-16. Binding a transcript whose cold walk is over kInlinePrimeBytes
// returns at once with an empty list; the walk runs on a worker and the list
// arrives when it lands. A small transcript still folds while binding (every
// test above binds one).
TEST(TranscriptIncremental, Ants7961LargeColdWalkRunsOffTheGuiThread) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString p = dir.filePath("t.jsonl");
    const QByteArray filler =
        "{\"type\":\"user\",\"timestamp\":\"2026-09-12T09:00:00.000Z\","
        "\"message\":{\"content\":\"" + QByteArray(1000, 'f') + "\"}}\n";
    QByteArray bytes;
    while (bytes.size() < 1024 * 1024) bytes += filler;
    bytes += todoWrite("pending", "late");
    writeAll(p, bytes);

    ClaudeTaskListTracker tracker;
    tracker.setTranscriptPath(p);
    EXPECT_TRUE(tracker.tasks().isEmpty())
        << "the cold walk of a 1 MiB transcript ran while binding, on this thread";

    QElapsedTimer waited;
    waited.start();
    while (tracker.tasks().isEmpty() && waited.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    EXPECT_EQ(tracker.tasks().size(), 1) << "the background walk never delivered its list";
}
