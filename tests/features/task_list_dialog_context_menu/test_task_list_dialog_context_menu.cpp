// Feature-conformance test for ANTS-1638 + ANTS-1639 — right-click
// context menu on ClaudeTaskListDialog + raw tool-input markup
// flagging.

#include <gtest/gtest.h>

#include "claudetasklist.h"
#include "claudetasklistdialog.h"

#include <QAbstractItemDelegate>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QList>
#include <QMenu>
#include <QListWidget>
#include <QListWidgetItem>
#include <QSignalSpy>
#include <QString>
#include <QStyleOptionViewItem>
#include <QTemporaryDir>
#include <QTimer>

#include <fstream>
#include <string>

namespace {

constexpr int kRoleTaskId          = Qt::UserRole + 1;
constexpr int kRoleStatus          = Qt::UserRole + 2;
constexpr int kRoleSubject         = Qt::UserRole + 3;
constexpr int kRoleDescriptionFull = Qt::UserRole + 4;

// Write JSONL TodoWrite events that yield our desired task list when
// the production parser walks them. One TodoWrite snapshot replaces
// the whole list, so we emit a single event with N todos.
QString writeTranscript(const QString &dir,
                        const QList<ClaudeTask> &tasks) {
    QString path = dir + "/transcript.jsonl";
    std::ofstream f(path.toStdString());
    if (!f) return {};
    // Build the TodoWrite event JSON.
    f << R"({"type":"assistant","timestamp":"2026-05-19T12:00:00Z",)";
    f << R"("message":{"content":[{"type":"tool_use","name":"TodoWrite",)";
    f << R"("input":{"todos":[)";
    for (int i = 0; i < tasks.size(); ++i) {
        const auto &t = tasks.at(i);
        if (i) f << ",";
        f << "{";
        f << "\"id\":\"" << t.id.toStdString() << "\",";
        // JSON-escape simple double-quotes only — fixtures don't carry
        // backslashes or control chars.
        auto esc = [](const QString &s) {
            QString out = s;
            out.replace("\"", "\\\"");
            return out.toStdString();
        };
        f << "\"content\":\"" << esc(t.subject) << "\",";
        f << "\"activeForm\":\"" << esc(t.activeForm) << "\",";
        f << "\"status\":\"" << t.status.toStdString() << "\"";
        f << "}";
    }
    f << "]}}]}}\n";
    f.close();
    return path;
}

QList<ClaudeTask> defaultTasks() {
    QList<ClaudeTask> v;
    {
        ClaudeTask t;
        t.id = "alpha-1";
        t.subject = "Clean subject — no markup";
        t.activeForm = "Doing clean thing";
        t.status = "pending";
        v.append(t);
    }
    {
        ClaudeTask t;
        t.id = "beta-2";
        // The 2026-05-19 screenshot's leaked-markup shape:
        t.subject = "Roadmap feature</subject>"
                    "<parameter name=\"description\">User asked: ...";
        t.activeForm = "Roadmapping feature";
        t.status = "completed";
        v.append(t);
    }
    {
        ClaudeTask t;
        t.id = "gamma-3";
        // Angle-bracket prose that MUST NOT trip the detector.
        t.subject = "Refactor <repo>/<branch> handling";
        t.activeForm = "Refactoring";
        t.status = "in_progress";
        v.append(t);
    }
    return v;
}

}  // namespace

namespace {
class TaskListDialogContextMenuTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        if (!QCoreApplication::instance()) {
            static int argc = 1;
            static const char *argv[] = {"test"};
            // Lives for the whole process; never deleted on purpose.
            static auto *const app =
                new QApplication(argc, const_cast<char **>(argv));
            Q_UNUSED(app);
        }
    }
};
}  // namespace

// ANTS-1638 — every QListWidgetItem must carry id / status / subject /
// description in the UserRole+1..+4 slots after rebuild(). The round-
// trip assertion below checks the stash mechanism specifically, not
// the parser's id-population rules (TodoWrite events don't carry IDs;
// only the paired tool_result for TaskCreate does — see ANTS-1158
// spec § 3.1). The stash must reflect whatever the parser produced.
TEST_F(TaskListDialogContextMenuTest, Ants1638UserRolesStashed) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    ClaudeTaskListTracker tracker;
    const QString p = writeTranscript(tmp.path(), defaultTasks());
    ASSERT_FALSE(p.isEmpty());
    tracker.setTranscriptPath(p);
    tracker.rescan();
    ASSERT_EQ(tracker.tasks().size(), 3);

    ClaudeTaskListDialog dlg(&tracker, QStringLiteral("Default Dark"));
    auto *list = dlg.findChild<QListWidget *>(
        QStringLiteral("taskListItems"));
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->count(), 3);

    const auto &parsed = tracker.tasks();
    for (int i = 0; i < parsed.size(); ++i) {
        QListWidgetItem *row = list->item(i);
        ASSERT_NE(row, nullptr) << "row " << i << " missing";
        EXPECT_EQ(row->data(kRoleTaskId).toString(),  parsed[i].id)
            << "row " << i << " kRoleTaskId mismatch";
        EXPECT_EQ(row->data(kRoleStatus).toString(),  parsed[i].status)
            << "row " << i << " kRoleStatus mismatch";
        EXPECT_EQ(row->data(kRoleSubject).toString(), parsed[i].subject)
            << "row " << i << " kRoleSubject mismatch";
        // Description fallback: description, else activeForm. Matches
        // rebuild()'s fallback order.
        const QString expectedDesc = parsed[i].description.isEmpty()
            ? parsed[i].activeForm : parsed[i].description;
        EXPECT_EQ(row->data(kRoleDescriptionFull).toString(), expectedDesc)
            << "row " << i << " kRoleDescriptionFull mismatch";
    }

    // TodoWrite entries have no id or description. A TaskCreate and its
    // result give a row both.
    const QString longDesc(260, QLatin1Char('d'));
    const QString created = tmp.filePath(QStringLiteral("created.jsonl"));
    {
        std::ofstream f(created.toStdString());
        f << R"({"type":"assistant","timestamp":"2026-05-19T12:00:00Z",)"
          << R"("message":{"content":[{"type":"tool_use","name":"TaskCreate",)"
          << R"("id":"tu1","input":{"subject":"Made","description":")"
          << longDesc.toStdString() << R"(","activeForm":"Making"}}]}})" << "\n"
          << R"({"type":"user","timestamp":"2026-05-19T12:00:01Z",)"
          << R"("message":{"content":[{"type":"tool_result",)"
          << R"("tool_use_id":"tu1",)"
          << R"("content":"Task #7 created successfully: Made"}]}})" << "\n";
    }
    ClaudeTaskListTracker createdTracker;
    createdTracker.setTranscriptPath(created);
    createdTracker.rescan();
    ClaudeTaskListDialog createdDlg(&createdTracker,
                                    QStringLiteral("Default Dark"));
    auto *createdList = createdDlg.findChild<QListWidget *>(
        QStringLiteral("taskListItems"));
    ASSERT_NE(createdList, nullptr);
    ASSERT_EQ(createdList->count(), 1);
    EXPECT_EQ(createdList->item(0)->data(kRoleTaskId).toString(),
              QStringLiteral("7"));
    EXPECT_EQ(createdList->item(0)->data(kRoleDescriptionFull).toString(),
              longDesc)
        << "the stored description is not the untruncated one";
}

// ANTS-1638 — context menu policy + signal wired up.
TEST_F(TaskListDialogContextMenuTest, Ants1638ContextMenuPolicyWired) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    ClaudeTaskListTracker tracker;
    const QString p = writeTranscript(tmp.path(), defaultTasks());
    ASSERT_FALSE(p.isEmpty());
    tracker.setTranscriptPath(p);
    tracker.rescan();

    ClaudeTaskListDialog dlg(&tracker, QStringLiteral("Default Dark"));
    auto *list = dlg.findChild<QListWidget *>(
        QStringLiteral("taskListItems"));
    ASSERT_NE(list, nullptr);
    EXPECT_EQ(list->contextMenuPolicy(), Qt::CustomContextMenu);

    // A position outside any row returns early, with no menu.
    {
        QSignalSpy spy(list, &QWidget::customContextMenuRequested);
        emit list->customContextMenuRequested(QPoint(-1, -1));
        EXPECT_EQ(spy.count(), 1);
    }
    // disconnect() reports whether there was a connection to remove.
    EXPECT_TRUE(QObject::disconnect(list, &QWidget::customContextMenuRequested,
                                    &dlg, nullptr))
        << "the dialog does not connect the list's context-menu signal";
}

// ANTS-1638 — markup is shown as text, and "Copy as markdown" copies the whole
// description.
TEST_F(TaskListDialogContextMenuTest, Ants1638CopyAsMarkdownCopiesTheRow) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    QList<ClaudeTask> tasks;
    ClaudeTask t;
    t.id = "m-1";
    t.subject = "Markup task";
    t.activeForm = QStringLiteral("Keep <b>bold</b> as typed ")
                   + QString(220, QLatin1Char('x'));
    t.status = "pending";
    tasks.append(t);

    ClaudeTaskListTracker tracker;
    const QString p = writeTranscript(tmp.path(), tasks);
    ASSERT_FALSE(p.isEmpty());
    tracker.setTranscriptPath(p);
    tracker.rescan();

    ClaudeTaskListDialog dlg(&tracker, QStringLiteral("Default Dark"));
    auto *list = dlg.findChild<QListWidget *>(
        QStringLiteral("taskListItems"));
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->count(), 1);
    EXPECT_TRUE(list->item(0)->text().contains(QStringLiteral("<b>bold</b>")));
    dlg.show();
    QApplication::processEvents();

    QGuiApplication::clipboard()->clear();
    bool chosen = false;
    // The menu runs its own loop, so the choice is made from a timer in it.
    QTimer pick;
    QObject::connect(&pick, &QTimer::timeout, &dlg, [&chosen]() {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) return;
        for (QAction *a : menu->actions()) {
            if (a->text() != QStringLiteral("Copy as markdown")) continue;
            chosen = true;
            menu->setActiveAction(a);
            QKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(menu, &press);
            return;
        }
        menu->close();
    });
    pick.start(20);
    emit list->customContextMenuRequested(
        list->visualItemRect(list->item(0)).center());
    pick.stop();

    ASSERT_TRUE(chosen) << "no context menu with a Copy as markdown action";
    EXPECT_EQ(QGuiApplication::clipboard()->text(),
              QStringLiteral("- [ ] Markup task — ") + t.activeForm);
}

// ANTS-1639 — rendered row prefixed with "[malformed] " when subject
// carries raw tool-input XML-ish markup.
TEST_F(TaskListDialogContextMenuTest, Ants1639MalformedSubjectFlagged) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    ClaudeTaskListTracker tracker;
    const QString p = writeTranscript(tmp.path(), defaultTasks());
    ASSERT_FALSE(p.isEmpty());
    tracker.setTranscriptPath(p);
    tracker.rescan();

    ClaudeTaskListDialog dlg(&tracker, QStringLiteral("Default Dark"));
    auto *list = dlg.findChild<QListWidget *>(
        QStringLiteral("taskListItems"));
    ASSERT_NE(list, nullptr);

    // Row 1 carries the </subject><parameter name="..."> markup.
    QListWidgetItem *row1 = list->item(1);
    ASSERT_NE(row1, nullptr);
    EXPECT_TRUE(row1->text().contains(QStringLiteral("[malformed]")))
        << "expected [malformed] flag in: " << row1->text().toStdString();
    // The underlying UserRole data preserves the original subject
    // verbatim — flagging is only on the rendered display string.
    EXPECT_TRUE(row1->data(kRoleSubject).toString().contains(
        QStringLiteral("</subject>")));
}

// ANTS-1639 — legit angle-bracket prose like "<repo>/<branch>" does
// NOT trip the malformed detector.
TEST_F(TaskListDialogContextMenuTest, Ants1639CleanAngleBracketProseUnflagged) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    ClaudeTaskListTracker tracker;
    const QString p = writeTranscript(tmp.path(), defaultTasks());
    ASSERT_FALSE(p.isEmpty());
    tracker.setTranscriptPath(p);
    tracker.rescan();

    ClaudeTaskListDialog dlg(&tracker, QStringLiteral("Default Dark"));
    auto *list = dlg.findChild<QListWidget *>(
        QStringLiteral("taskListItems"));
    ASSERT_NE(list, nullptr);

    // Row 2 — "Refactor <repo>/<branch> handling". MUST NOT have
    // [malformed] flag.
    QListWidgetItem *row2 = list->item(2);
    ASSERT_NE(row2, nullptr);
    EXPECT_FALSE(row2->text().contains(QStringLiteral("[malformed]")))
        << "false-positive flag on clean prose: "
        << row2->text().toStdString();
    // Row 0 — clean subject without angle brackets at all.
    QListWidgetItem *row0 = list->item(0);
    ASSERT_NE(row0, nullptr);
    EXPECT_FALSE(row0->text().contains(QStringLiteral("[malformed]")));
}

// ANTS-1641 — uneven vertical gaps between rows. The roadmap's first
// theory was that the renderer treats a `[]` token as a markdown
// empty-link anchor and emits an extra block break; that's impossible
// here because a QListWidgetItem renders plain text (no markdown). The
// real cause was the built-in delegate over-reserving height for some
// word-wrapped rows. The custom WrapHeightDelegate sizes every row from
// its wrapped text at the real content width, so this test locks two
// guarantees:
//   (1) a `[]` token does NOT change a row's height (refutes the theory
//       and prevents a future "escape the brackets" mis-fix), and
//   (2) a long, wrapping row is taller than a short one, but only by
//       whole wrapped lines — never an unbounded over-reservation.
TEST_F(TaskListDialogContextMenuTest, Ants1641WrappedRowHeightsEven) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());

    QList<ClaudeTask> tasks;
    {
        ClaudeTask t;  // row 0 — short, single line.
        t.id = "a";
        t.subject = "Alpha task";
        t.status = "pending";
        tasks.append(t);
    }
    {
        ClaudeTask t;  // row 1 — same length but carries a `[]` token.
        t.id = "b";
        t.subject = "Alph[] task";
        t.status = "pending";
        tasks.append(t);
    }
    {
        ClaudeTask t;  // row 2 — long description, wraps to >1 line.
        t.id = "c";
        t.subject = "Gamma task";
        t.activeForm =
            "Probe the filesystem for every candidate transcript path, "
            "rank the survivors by modification time, then bind the "
            "freshest one to the focused tab and rescan immediately";
        t.status = "pending";
        tasks.append(t);
    }

    ClaudeTaskListTracker tracker;
    const QString p = writeTranscript(tmp.path(), tasks);
    ASSERT_FALSE(p.isEmpty());
    tracker.setTranscriptPath(p);
    tracker.rescan();
    ASSERT_EQ(tracker.tasks().size(), 3);

    ClaudeTaskListDialog dlg(&tracker, QStringLiteral("Default Dark"));
    auto *list = dlg.findChild<QListWidget *>(
        QStringLiteral("taskListItems"));
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->count(), 3);

    // Lay the dialog out at its real size so the list viewport has a
    // realistic width (the delegate wraps at the viewport width). The
    // offscreen QPA platform computes real geometry, so the item rects
    // below reflect what the user sees.
    dlg.resize(700, 480);
    dlg.show();
    QApplication::processEvents();

    // Actual rendered row heights (what produces the visible gaps).
    const int h0 = list->visualItemRect(list->item(0)).height();
    const int h1 = list->visualItemRect(list->item(1)).height();
    const int h2 = list->visualItemRect(list->item(2)).height();

    ASSERT_GT(h0, 0);
    // (1) `[]` is not special — same single-line height as the sibling.
    EXPECT_EQ(h0, h1)
        << "a `[]` token changed the row height (h0=" << h0
        << " h1=" << h1 << ") — markdown-anchor mis-fix?";
    // (2) the long row wraps taller, but bounded to a few whole lines
    // (no unbounded over-reservation that reads as a gap). At ~660 px
    // the long description is 2–3 lines.
    EXPECT_GT(h2, h0) << "long row did not wrap taller";
    EXPECT_LE(h2, h0 * 5)
        << "long row over-reserves height (h2=" << h2
        << " vs single-line h0=" << h0 << ")";
    // The extra height is whole wrapped lines, two or three of them.
    const int line = QFontMetrics(list->font()).lineSpacing();
    const int extraLines = qRound(double(h2 - h0) / line);
    EXPECT_NEAR(h2 - h0, extraLines * line, 3) << "not a whole number of lines";
    EXPECT_LE(extraLines, 3) << "h2=" << h2 << " h0=" << h0 << " line=" << line;

    dlg.hide();
}
