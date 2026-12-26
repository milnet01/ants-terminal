// ANTS-6654 — terminal widget fixes from the 2026-11-06 reviews.
// Contract: tests/features/terminal_widget_review_fixes/spec.md.

#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QBuffer>
#include <QByteArray>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QMetaObject>
#include <QMimeData>
#include <QMouseEvent>
#include <QPointF>
#include <QString>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QWheelEvent>

#include <csignal>
#include <sys/resource.h>

#include <memory>
#include <regex>
#include <string>
#include <vector>

#include "terminalgrid.h"
#include "terminalwidget.h"
#include "themes.h"
#include "vtparser.h"
#include "vtstream.h"
#include "../../_support/testfiles.h"

#ifndef SRC_TERMINALWIDGET_CPP_PATH
#define SRC_TERMINALWIDGET_CPP_PATH ""
#endif

namespace {

constexpr int kCap = 1000;   // the smallest scrollback cap the grid accepts
constexpr int kRows = 4;

// Output as the widget receives it: one parsed batch through onVtBatch.
void feedBatch(TerminalWidget &w, const std::string &s) {
    auto batch = std::make_shared<VtBatch>();
    VtParser parser([&batch](const VtAction &a) { batch->actions.push_back(a); });
    parser.feed(s.data(), static_cast<int>(s.size()));
    batch->rawBytes = QByteArray(s.data(), static_cast<qsizetype>(s.size()));
    VtBatchPtr shipped = batch;
    ASSERT_TRUE(QMetaObject::invokeMethod(&w, "onVtBatch", Qt::DirectConnection,
                                          Q_ARG(VtBatchPtr, shipped)));
}

bool lineStartsWith(const TerminalGrid *g, int line, const std::string &text) {
    const auto &cells = g->scrollbackLine(line);
    if (cells.size() < text.size()) return false;
    for (std::size_t k = 0; k < text.size(); ++k)
        if (cells[k].codepoint != static_cast<unsigned char>(text[k])) return false;
    return true;
}

std::string tw() { return ants_test::stripComments(ants_test::slurpFile(SRC_TERMINALWIDGET_CPP_PATH)); }

std::string body(const std::string &src, const std::string &anchor) {
    return ants_test::slurpFunctionBody(src, anchor);
}

void sendMouse(TerminalWidget &w, QEvent::Type type, QPoint at,
               Qt::KeyboardModifiers mods = Qt::NoModifier) {
    const bool move = type == QEvent::MouseMove;
    const bool up = type == QEvent::MouseButtonRelease;
    QMouseEvent ev(type, QPointF(at), w.mapToGlobal(QPointF(at)),
                   move ? Qt::NoButton : Qt::LeftButton,
                   up ? Qt::NoButton : Qt::LeftButton, mods);
    QCoreApplication::sendEvent(&w, &ev);
}

// The word at a screen cell, as a double-click selects it.
QString wordAt(TerminalWidget &w, int row, int col) {
    sendMouse(w, QEvent::MouseButtonDblClick, w.cellRectForTest(row, col).center());
    sendMouse(w, QEvent::MouseButtonRelease, w.cellRectForTest(row, col).center());
    return w.selectedText();
}

void sendKey(QObject *to, int key, Qt::KeyboardModifiers mods = Qt::NoModifier) {
    QKeyEvent ev(QEvent::KeyPress, key, mods);
    QCoreApplication::sendEvent(to, &ev);
}

void wheel(TerminalWidget &w, int angle) {
    const QPointF at(w.width() / 2.0, w.height() / 2.0);
    QWheelEvent ev(at, w.mapToGlobal(at), QPoint(), QPoint(0, angle), Qt::NoButton,
                   Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(&w, &ev);
}

template <typename Done> bool waitFor(Done &&done, int ms = 3000) {
    const QDeadlineTimer until(ms);
    while (!done()) {
        if (until.hasExpired()) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return true;
}

std::string lines(int count, const std::string &text) {
    std::string out;
    for (int i = 0; i < count; ++i) out += text + "\r\n";
    return out;
}

// Lowers one process limit for as long as it lives.
class LowerLimit {
public:
    LowerLimit(int what, rlim_t value) : m_what(what) {
        getrlimit(static_cast<__rlimit_resource_t>(m_what), &m_old);
        rlimit now = m_old;
        now.rlim_cur = value;
        setrlimit(static_cast<__rlimit_resource_t>(m_what), &now);
    }
    ~LowerLimit() { setrlimit(static_cast<__rlimit_resource_t>(m_what), &m_old); }
    LowerLimit(const LowerLimit &) = delete;
    LowerLimit &operator=(const LowerLimit &) = delete;

private:
    int m_what;
    rlimit m_old{};
};

}  // namespace

// INV-1
TEST(TerminalWidgetReviewFixes, EveryFailedCommandIsReported) {
    TerminalWidget w;
    w.grid()->resize(kRows, 40);
    int failed = 0;
    QObject::connect(&w, &TerminalWidget::commandFailed, &w,
                     [&failed](int code, const QString &) { if (code == 1) ++failed; });
    const std::string command =
        "\x1B]133;A\x07$ \x1B]133;B\x07" "false\r\n\x1B]133;C\x07\x1B]133;D;1\x07";
    feedBatch(w, command);
    feedBatch(w, command);
    EXPECT_EQ(failed, 2) << "a second failure with the same exit code was not reported";

    // ...and under commandFinished's budget, so a flood is capped.
    std::string flood;
    for (int i = 0; i < 400; ++i) flood += command;
    feedBatch(w, flood);
    EXPECT_LT(failed, 100) << "commandFailed is outside the commandFinished budget";
}

// INV-2
TEST(TerminalWidgetReviewFixes, BookmarkMovesWithItsLine) {
    TerminalWidget w;
    w.grid()->resize(kRows, 40);
    w.setMaxScrollback(kCap);
    std::string fill;
    for (int i = 0; i < kCap + kRows; ++i) fill += "fill\r\n";
    feedBatch(w, fill);
    feedBatch(w, "MARK");
    ASSERT_EQ(w.grid()->scrollbackSize(), kCap);
    w.toggleBookmark();
    ASSERT_EQ(w.bookmarks().size(), 1u);

    std::string more;
    for (int i = 0; i < 10; ++i) more += "\r\nnext";
    feedBatch(w, more);
    ASSERT_EQ(w.bookmarks().size(), 1u);
    const int bm = w.bookmarks().front();
    ASSERT_GE(bm, 0);
    ASSERT_LT(bm, w.grid()->scrollbackSize());
    EXPECT_TRUE(lineStartsWith(w.grid(), bm, "MARK"))
        << "the bookmark stayed on its old index, which now holds other text";
}

// INV-11
TEST(TerminalWidgetReviewFixes, ClearScrollbackClearsHistoryAndKeepsScreen) {
    TerminalWidget w;
    w.grid()->resize(kRows, 40);
    feedBatch(w, "GONE");
    w.toggleBookmark();  // on a line the fill below pushes into scrollback
    std::string fill;
    for (int i = 0; i < 20; ++i) fill += "\r\nold";
    feedBatch(w, fill + "\r\nKEEP");
    ASSERT_GT(w.grid()->scrollbackSize(), 0);
    const int row = w.grid()->cursorRow();
    w.toggleBookmark();  // on the KEEP line, which is on screen
    ASSERT_EQ(w.bookmarks().size(), 2u);

    w.clearScrollback();

    EXPECT_EQ(w.grid()->scrollbackSize(), 0) << "the scrollback was not cleared";
    EXPECT_EQ(w.grid()->cellAt(row, 0).codepoint, static_cast<uint32_t>('K'))
        << "the screen was cleared too";
    ASSERT_EQ(w.bookmarks().size(), 1u) << "the bookmark on a cleared line stayed";
    EXPECT_EQ(w.bookmarks().front(), row) << "the screen bookmark did not move with its line";
}

// INV-3
TEST(TerminalWidgetReviewFixes, RichCopyKeepsCombiningMarks) {
    TerminalWidget w;
    VtParser parser([&w](const VtAction &a) { w.grid()->processAction(a); });
    w.resize(640, 240);
    w.grid()->resize(kRows, 20);
    const std::string text = "he\xCC\x81llo";   // e + U+0301
    parser.feed(text.data(), static_cast<int>(text.size()));
    const QPointF at(2, 2);   // the first cell of the top row
    QMouseEvent ev(QEvent::MouseButtonDblClick, at, w.mapToGlobal(at),
                   Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&w, &ev);
    ASSERT_TRUE(w.selectedText().contains(QString::fromUtf8("e\xCC\x81")));

    // The clipboard is process-wide: cleared before, so nothing another test
    // left can be read, and after, so nothing is left for one.
    QApplication::clipboard()->clear();
    w.copySelectionRich();
    const QMimeData *mime = QApplication::clipboard()->mimeData();
    ASSERT_NE(mime, nullptr);
    const QString html = mime->html();
    QApplication::clipboard()->clear();
    EXPECT_TRUE(html.contains(QString::fromUtf8("e\xCC\x81")))
        << "the HTML half dropped the combining mark";
}

// INV-13
TEST(TerminalWidgetReviewFixes, PlainCopySkipsWideContinuation) {
    TerminalWidget w;
    VtParser parser([&w](const VtAction &a) { w.grid()->processAction(a); });
    w.resize(640, 240);
    w.grid()->resize(kRows, 20);
    const std::string text = "\xE4\xB8\xAD" "a";   // U+4E2D (two columns), then 'a'
    parser.feed(text.data(), static_cast<int>(text.size()));
    const QRect cell0 = w.accessibleRectForOffset(0);
    ASSERT_FALSE(cell0.isNull());
    const QPointF from = cell0.center();
    const QPointF to = from + QPointF(5 * cell0.width(), 0);
    QMouseEvent press(QEvent::MouseButtonPress, from, w.mapToGlobal(from),
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent move(QEvent::MouseMove, to, w.mapToGlobal(to),
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, to, w.mapToGlobal(to),
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&w, &press);
    QCoreApplication::sendEvent(&w, &move);
    QCoreApplication::sendEvent(&w, &release);
    EXPECT_EQ(w.selectedText(), QString::fromUtf8("\xE4\xB8\xAD" "a"))
        << "the wide character's second cell was copied as a space";
}

// INV-14
TEST(TerminalWidgetReviewFixes, DoubleClickSelectsWideWord) {
    // Column 0 (the first character) and column 1 (its second cell).
    for (int col : {0, 1}) {
        TerminalWidget w;
        VtParser parser([&w](const VtAction &a) { w.grid()->processAction(a); });
        w.resize(640, 240);
        w.grid()->resize(kRows, 20);
        // U+4E2D U+6587 (two columns each), a space, then 'x'
        const std::string text = "\xE4\xB8\xAD\xE6\x96\x87 x";
        parser.feed(text.data(), static_cast<int>(text.size()));
        const QRect cell0 = w.accessibleRectForOffset(0);
        const QRect cell1 = w.accessibleRectForOffset(1);
        ASSERT_FALSE(cell0.isNull());
        ASSERT_FALSE(cell1.isNull());
        const double colW = (cell1.x() - cell0.x()) / 2.0;   // offset 1 is column 2
        const QPointF at(cell0.x() + (col + 0.5) * colW, cell0.center().y());
        QMouseEvent dbl(QEvent::MouseButtonDblClick, at, w.mapToGlobal(at),
                        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&w, &dbl);
        EXPECT_EQ(w.selectedText(), QString::fromUtf8("\xE4\xB8\xAD\xE6\x96\x87"))
            << "double-click in column " << col;
    }
}

// INV-4
TEST(TerminalWidgetReviewFixes, SendPreviewWrapsLongLines) {
    const std::string b = body(tw(), "void TerminalWidget::showSendConfirmation(");
    ASSERT_FALSE(b.empty()) << "showSendConfirmation not found";
    EXPECT_FALSE(ants_test::contains(b, "ln.left(117)")) << "the preview still cuts long lines";
    EXPECT_TRUE(ants_test::contains(b, "new QPlainTextEdit("));
    EXPECT_TRUE(ants_test::contains(b, "setReadOnly(true)"));
    EXPECT_TRUE(ants_test::contains(b, "QPlainTextEdit::WidgetWidth"));
}

// INV-5
TEST(TerminalWidgetReviewFixes, EditorLaunchSuitsXdgOpenAndReportsFailure) {
    const std::string b = body(tw(), "void TerminalWidget::openFileAtPath(");
    ASSERT_FALSE(b.empty()) << "openFileAtPath not found";
    EXPECT_TRUE(ants_test::contains(b, "editorBase == \"xdg-open\""))
        << "xdg-open gets the `--` older xdg-utils reject";
    const std::size_t launch = b.find("if (!QProcess::startDetached(editor, args))");
    ASSERT_NE(launch, std::string::npos) << "a failed editor launch is silent";
    // Inside that if's own statement, not anywhere after it.
    EXPECT_TRUE(std::regex_search(b, std::regex(
        R"(if \(!QProcess::startDetached\(editor, args\)\)\s*\{?\s*emit captureFailed\()")));
}

// INV-6
TEST(TerminalWidgetReviewFixes, RecordingHeaderWriteIsChecked) {
    const std::string b = body(tw(), "void TerminalWidget::startRecording(");
    ASSERT_FALSE(b.empty()) << "startRecording not found";
    const std::size_t check = b.find("!= headerLine.size() || !m_recordFile->flush()");
    ASSERT_NE(check, std::string::npos) << "the header write is unchecked";
    const std::size_t report = b.find("emit captureFailed(", check);
    const std::size_t start = b.find("m_recording = true", check);
    ASSERT_NE(report, std::string::npos);
    ASSERT_NE(start, std::string::npos);
    EXPECT_LT(report, start);
    EXPECT_NE(b.substr(check, report - check).find("QFile::remove(path)"), std::string::npos)
        << "a recording with no header leaves its file behind";
}

// INV-12
TEST(TerminalWidgetReviewFixes, RecordingThatCannotOpenSaysSo) {
    TerminalWidget w;
    int failures = 0;
    QObject::connect(&w, &TerminalWidget::captureFailed, &w,
                     [&failures](const QString &) { ++failures; });
    w.startRecording(QStringLiteral("/nonexistent-ants-7040/rec.cast"));
    EXPECT_FALSE(w.isRecording());
    EXPECT_EQ(failures, 1) << "a recording that could not open its file was silent";
}

// INV-7
TEST(TerminalWidgetReviewFixes, ClickToMoveCountsCharacters) {
    const std::string b = body(tw(), "void TerminalWidget::clickToMoveCursor(");
    ASSERT_FALSE(b.empty()) << "clickToMoveCursor not found";
    EXPECT_TRUE(ants_test::contains(b, ".isWideCont")) << "wide-character halves are counted as characters";
    EXPECT_FALSE(ants_test::contains(b, "int delta = col - cursorCol;"));
    EXPECT_TRUE(ants_test::contains(b, "for (int i = 0; i < std::abs(delta); ++i)"))
        << "ANTS-7087: a click far along a wide pane stops short of the character";
}

// INV-8
TEST(TerminalWidgetReviewFixes, PlainTextFileUrlAsksFirst) {
    const std::string b = body(tw(), "void TerminalWidget::openHyperlink(");
    ASSERT_FALSE(b.empty()) << "openHyperlink not found";
    const std::size_t local = b.find("!span.isOsc8 && QUrl(span.url).isLocalFile()");
    const std::size_t open = b.find("QDesktopServices::openUrl(");
    ASSERT_NE(local, std::string::npos) << "a file:// link opens with no confirmation";
    ASSERT_NE(open, std::string::npos);
    EXPECT_LT(local, open);
}

// INV-9
TEST(TerminalWidgetReviewFixes, ReloadKeepsPerStyleFonts) {
    const std::string b = body(ants_test::stripComments(ants_test::slurpMainWindow()),
                               "void MainWindow::reapplyConfig(");
    ASSERT_FALSE(b.empty()) << "reapplyConfig not found";
    ASSERT_TRUE(ants_test::contains(b, "applyConfigToTerminal("));
    EXPECT_FALSE(ants_test::contains(b, "setFontFamily("))
        << "a setFontFamily after applyConfigToTerminal resets the bold and italic families";
}

// INV-10
TEST(TerminalWidgetReviewFixes, FoldOnlyWhereTheTriangleIsDrawn) {
    TerminalWidget w;
    w.grid()->resize(kRows, 40);
    feedBatch(w, "\x1B]133;A\x07$ \x1B]133;B\x07ls\r\n\x1B]133;C\x07out\r\n\x1B]133;D;0\x07");
    ASSERT_EQ(w.grid()->promptRegions().size(), 1u);
    ASSERT_TRUE(w.grid()->promptRegions()[0].hasOutput);
    ASSERT_GT(w.grid()->promptRegions()[0].commandEndMs, 0);

    w.toggleFoldAt(0);
    EXPECT_FALSE(w.grid()->promptRegions()[0].folded)
        << "the newest block folded, though paint draws no fold triangle for it";
    w.grid()->promptRegions()[0].folded = false;
    w.toggleFoldAtCursor();
    EXPECT_FALSE(w.grid()->promptRegions()[0].folded)
        << "the fold shortcut folded the newest block, which has no fold triangle";

    // Paint, click, menu and shortcut ask the one rule (definition + 6 sites).
    EXPECT_GE(ants_test::countOccurrences(tw(), "canFold("), 7u)
        << "a fold site no longer uses canFold";

    feedBatch(w, "\x1B]133;A\x07$ ");
    ASSERT_EQ(w.grid()->promptRegions().size(), 2u);
    w.toggleFoldAt(0);
    EXPECT_TRUE(w.grid()->promptRegions()[0].folded)
        << "a finished block with a later prompt no longer folds";
}

// INV-15
TEST(TerminalWidgetReviewFixes, FoldShortcutFoldsTheNearestBlock) {
    TerminalWidget w;
    w.grid()->resize(kRows, 40);
    const char *cmd = "\x1B]133;A\x07$ \x1B]133;B\x07ls\r\n\x1B]133;C\x07out\r\n\x1B]133;D;0\x07";
    feedBatch(w, cmd);
    feedBatch(w, cmd);
    feedBatch(w, "\x1B]133;A\x07$ ");
    auto &regions = w.grid()->promptRegions();
    ASSERT_EQ(regions.size(), 3u);
    w.toggleFoldAtCursor();
    EXPECT_TRUE(regions[1].folded) << "the block above the cursor did not fold";
    EXPECT_FALSE(regions[0].folded) << "the shortcut folded the oldest block";
}

// INV-16
TEST(TerminalWidgetReviewFixes, ThemeChangeKeepsSearchBarStyle) {
    TerminalWidget w;
    w.resize(640, 240);
    Theme theme;
    theme.textPrimary = QColor("#dddddd");
    theme.bgPrimary = QColor("#101010");
    theme.cursor = QColor("#ffffff");
    theme.accent = QColor("#3366cc");
    theme.border = QColor("#444444");
    w.applyThemeColors(theme);
    QKeyEvent ctrlShiftF(QEvent::KeyPress, Qt::Key_F,
                         Qt::ControlModifier | Qt::ShiftModifier);
    QCoreApplication::sendEvent(&w, &ctrlShiftF);
    auto *bar = w.findChild<QWidget *>(QStringLiteral("searchBar"));
    auto *input = w.findChild<QLineEdit *>();
    QPushButton *regex = nullptr;
    for (auto *b : w.findChildren<QPushButton *>())
        if (b->text() == QStringLiteral(".*")) regex = b;
    ASSERT_TRUE(bar && input && regex);
    ASSERT_TRUE(bar->styleSheet().contains(QStringLiteral("QPushButton:checked")));

    input->setText(QStringLiteral("("));
    regex->setChecked(true);   // searches now; "(" is an invalid pattern
    ASSERT_TRUE(input->styleSheet().contains(QStringLiteral("#f38ba8")));

    const QColor newBg("#202830");
    theme.textPrimary = QColor("#eeeeee");
    theme.bgPrimary = newBg;
    theme.accent = QColor("#cc6633");
    theme.border = QColor("#555555");
    w.applyThemeColors(theme);
    EXPECT_TRUE(bar->styleSheet().contains(QStringLiteral("QPushButton:checked")))
        << "a theme change dropped the toggle buttons' on style";
    EXPECT_TRUE(input->styleSheet().contains(newBg.name()))
        << "the search box kept the old theme's colours";
    EXPECT_TRUE(input->styleSheet().contains(QStringLiteral("#f38ba8")))
        << "a theme change cleared the invalid-pattern border";
    EXPECT_TRUE(input->property("baseStyle").toString().contains(newBg.name()))
        << "the stored base style is the old theme's";
}

// INV-17
TEST(TerminalWidgetReviewFixes, TripleClickSelectsTheLine) {
    TerminalWidget w;
    w.resize(640, 240);
    w.grid()->resize(kRows, 40);
    feedBatch(w, "hello world");
    const QPointF at(w.padding() + 2, w.padding() + 2);
    auto send = [&](QEvent::Type type) {
        QMouseEvent ev(type, at, w.mapToGlobal(at), Qt::LeftButton,
                       type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                       Qt::NoModifier);
        QCoreApplication::sendEvent(&w, &ev);
    };
    // Qt's order for three quick clicks: the second press arrives as a
    // double-click event, not a press.
    send(QEvent::MouseButtonPress);
    send(QEvent::MouseButtonRelease);
    send(QEvent::MouseButtonDblClick);
    send(QEvent::MouseButtonRelease);
    ASSERT_EQ(w.selectedText(), QStringLiteral("hello"));
    send(QEvent::MouseButtonPress);
    send(QEvent::MouseButtonRelease);
    EXPECT_TRUE(w.selectedText().startsWith(QStringLiteral("hello world")))
        << "the third click did not select the line: \"" << w.selectedText().toStdString() << "\"";
}

// INV-18
TEST(TerminalWidgetReviewFixes, FoldedOutputIsNotPainted) {
    TerminalWidget w;
    w.resize(640, 400);
    w.grid()->resize(8, 40);
    feedBatch(w, "\x1B]133;A\x07$ \x1B]133;B\x07ls\r\n\x1B]133;C\x07"
                 "out1\r\nWWWWWWWW\r\nWWWWWWWW\r\n\x1B]133;D;0\x07\x1B]133;A\x07$ "
                 "\x1B[?25l");   // no cursor: its outline reaches the row above
    ASSERT_EQ(w.grid()->promptRegions().size(), 2u);
    const int ch = w.cellHeightForTest();
    ASSERT_GT(ch, 0);
    // Pixels on view row vr that differ from the empty last row.
    auto inked = [&](const QImage &img, int vr) {
        const int blankY = w.padding() + 7 * ch + ch / 2;
        const QRgb blank = img.pixel(w.padding() + 1, blankY);
        int n = 0;
        for (int y = w.padding() + vr * ch; y < w.padding() + (vr + 1) * ch; ++y)
            for (int x = w.padding() + 12; x < img.width() - w.padding(); ++x)
                if (img.pixel(x, y) != blank) ++n;
        return n;
    };
    const QImage before = w.grab().toImage();
    ASSERT_GT(inked(before, 2), 0) << "the probe sees no text on an output row";
    w.toggleFoldAt(0);
    ASSERT_TRUE(w.grid()->promptRegions()[0].folded);
    const QImage after = w.grab().toImage();
    EXPECT_EQ(inked(after, 2), 0) << "a folded output line is still drawn";
    EXPECT_EQ(inked(after, 3), 0) << "a folded output line is still drawn";
}

// ANTS-7381 — nine Kitty images shown through placeholders are each scaled
// once: a second paint of the same screen scales none of them again.
TEST(TerminalWidgetReviewFixes, Ants7381NineKittyImagesScaleOnce) {
    TerminalWidget w;
    w.resize(480, 400);
    std::string out;
    for (int id = 1; id <= 9; ++id) {
        // A 2x2 RGB image with a virtual placement two cells wide.
        out += "\x1b_Ga=T,f=24,s=2,v=2,U=1,q=2,c=2,r=1,i=" + std::to_string(id)
             + ";AAAAAAAAAAAAAAAA\x1b\\";
        // Two placeholder cells in the image's colour; the first carries
        // row 0 and column 0, the second inherits column 1.
        out += "\x1b[38;2;0;0;" + std::to_string(id) + "m"
             + "\xf4\x8e\xbb\xae\xcc\x85\xcc\x85\xf4\x8e\xbb\xae\x1b[0m\r\n";
    }
    feedBatch(w, out);
    QImage canvas(w.size(), QImage::Format_ARGB32_Premultiplied);
    w.render(&canvas);
    const int first = w.kittyScaleCountForTest();
    ASSERT_EQ(first, 9) << "each of the nine images should be scaled for the first paint";
    w.render(&canvas);
    EXPECT_EQ(w.kittyScaleCountForTest(), first)
        << "a repaint of the same nine images scaled them again";
}

// INV-20
TEST(TerminalWidgetReviewFixes, ScaledKittyImagesStayUnderTheirLimit) {
    TerminalWidget w;
    w.resize(640, 400);
    // A square box, so the image fills its first cell, with a scaled copy of
    // about 28 MiB whatever the font's size.
    const QSize cell = w.cellRectForTest(0, 0).size();
    const int side = 2700;
    const int rows = side / cell.height();
    const int cols = side / cell.width();
    std::string out;
    for (int id = 1; id <= 9; ++id)
        out += "\x1b_Ga=T,f=24,s=2,v=2,U=1,q=2,c=" + std::to_string(cols)
             + ",r=" + std::to_string(rows) + ",i=" + std::to_string(id)
             + ";AAAAAAAAAAAAAAAA\x1b\\\x1b[38;2;0;0;" + std::to_string(id) + "m"
             + "\xf4\x8e\xbb\xae\xcc\x85\xcc\x85\x1b[0m\r\n";
    feedBatch(w, out);
    QImage canvas(w.size(), QImage::Format_ARGB32_Premultiplied);
    w.render(&canvas);
    ASSERT_EQ(w.kittyScaleCountForTest(), 9) << "setup: each image is scaled once";
    EXPECT_GT(w.kittyScaledBytesForTest(), 0);
    EXPECT_LE(w.kittyScaledBytesForTest(), qint64{64} << 20);
}

// INV-21
TEST(TerminalWidgetReviewFixes, ARunningCommandIsNotAFailedOne) {
    TerminalWidget w;
    w.grid()->setOsc133KeyForTest(QByteArray());
    const std::string start = "\x1B]133;A\x07$ \x1B]133;B\x07x\r\n\x1B]133;C\x07";
    feedBatch(w, start + "\x1B]133;D;3\x07");
    EXPECT_EQ(w.finishedCommandFailure(), 3);
    feedBatch(w, start + "working\r\n");
    EXPECT_EQ(w.finishedCommandFailure(), 0) << "3 belongs to the command before this one";
    feedBatch(w, "\x1B]133;D;0\x07");
    EXPECT_EQ(w.finishedCommandFailure(), 0);
}

// INV-22
TEST(TerminalWidgetReviewFixes, ARecordingStartsAtZero) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    TerminalWidget w;
    w.startRecording(dir.filePath(QStringLiteral("a.cast")));
    ASSERT_TRUE(w.isRecording());
    QThread::msleep(40);
    feedBatch(w, "hello");
    w.stopRecording();
    QFile cast(dir.filePath(QStringLiteral("a.cast")));
    ASSERT_TRUE(cast.open(QIODevice::ReadOnly));
    cast.readLine();
    const double at = QJsonDocument::fromJson(cast.readLine()).array().at(0).toDouble(-1);
    EXPECT_GE(at, 0.04) << "seconds since the recording started";
    EXPECT_LT(at, 30);
}

// INV-23
TEST(TerminalWidgetReviewFixes, AnImagePartlyScrolledOffStillShows) {
    TerminalWidget w;
    w.resize(640, 400);
    const QColor colour(10, 200, 30);
    QImage image(48, 48, QImage::Format_RGB888);
    image.fill(colour);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    const auto pixels = [&] {
        QImage canvas(w.size(), QImage::Format_RGB32);
        w.render(&canvas);
        int count = 0;
        for (int y = 0; y < canvas.height(); ++y)
            for (int x = 0; x < canvas.width(); ++x)
                if (canvas.pixelColor(x, y) == colour) ++count;
        return count;
    };
    feedBatch(w, "\x1b[1;1H\x1b_Ga=T,f=100,i=1,c=6,r=4,C=1,q=2;" + png.toBase64().toStdString()
                     + "\x1b\\");
    const int whole = pixels();
    ASSERT_GT(whole, 0);
    feedBatch(w, "\x1b[" + std::to_string(w.grid()->rows()) + ";1H\n\n");
    const int half = pixels();
    EXPECT_NEAR(half, whole / 2, whole / 10);
}

// INV-24 (ANTS-8069)
TEST(TerminalWidgetReviewFixes, AWheelGlideEnds) {
    TerminalWidget w;
    w.resize(640, 240);
    feedBatch(w, lines(200, "fill"));
    wheel(w, 120);
    ASSERT_TRUE(w.smoothScrollRunningForTest());
    EXPECT_TRUE(waitFor([&w] { return !w.smoothScrollRunningForTest(); }))
        << "the glide stepped past its target and back for ever";
    EXPECT_EQ(w.scrollOffset(), 3) << "one wheel notch is three lines";
}

// INV-25
TEST(TerminalWidgetReviewFixes, AJumpStopsAGlide) {
    TerminalWidget w;
    w.resize(640, 240);
    feedBatch(w, lines(200, "fill"));
    wheel(w, 1200);
    ASSERT_TRUE(waitFor([&w] { return w.scrollOffset() > 0; }));
    sendKey(&w, Qt::Key_End, Qt::ShiftModifier);
    waitFor([] { return false; }, 200);
    EXPECT_EQ(w.scrollOffset(), 0) << "the glide pulled the view off the bottom again";
}

// INV-26
TEST(TerminalWidgetReviewFixes, BackToBackSyncFramesAreShown) {
    TerminalWidget w;
    w.resize(640, 240);
    feedBatch(w, "\x1b[?2026h\x1b[1;1Hfirst");
    feedBatch(w, "\x1b[?2026l\x1b[?2026h\x1b[1;1Hother");
    EXPECT_EQ(wordAt(w, 0, 1), QStringLiteral("first"))
        << "the finished frame was not shown, or the half-drawn one was";
    feedBatch(w, "\x1b[?2026l");
    EXPECT_EQ(wordAt(w, 0, 1), QStringLiteral("other"));
}

// INV-27
TEST(TerminalWidgetReviewFixes, ASelectionMovesWithItsLines) {
    TerminalWidget w;
    w.resize(640, 240);
    w.setMaxScrollback(kCap);
    feedBatch(w, lines(kCap + 100, "fill"));
    feedBatch(w, "MARK");
    ASSERT_EQ(w.grid()->scrollbackSize(), kCap);
    ASSERT_EQ(wordAt(w, w.grid()->cursorRow(), 1), QStringLiteral("MARK"));
    feedBatch(w, "\r\n" + lines(10, "next"));
    EXPECT_EQ(w.selectedText(), QStringLiteral("MARK"))
        << "the selection stayed on its old line numbers";
    feedBatch(w, lines(kCap + 100, "next"));
    EXPECT_TRUE(w.selectedText().isEmpty()) << "the selected line is gone";
}

// INV-28
TEST(TerminalWidgetReviewFixes, ALogThatCannotOpenTurnsLoggingOff) {
    QTemporaryDir data;
    ASSERT_TRUE(data.isValid());
    const QByteArray old = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", QFile::encodeName(data.path()));
    ASSERT_TRUE(QDir().mkpath(data.filePath(QStringLiteral("ants-terminal/logs"))));
    TerminalWidget w;
    int failures = 0;
    QObject::connect(&w, &TerminalWidget::captureFailed, &w,
                     [&failures](const QString &) { ++failures; });
    {
        const LowerLimit noNewFiles(RLIMIT_NOFILE, 3);
        w.setSessionLogging(true);
    }
    qputenv("XDG_DATA_HOME", old);
    EXPECT_FALSE(w.sessionLogging()) << "logging reads as on with no log file";
    EXPECT_EQ(failures, 1);
}

// INV-29
TEST(TerminalWidgetReviewFixes, ARecordingThatCannotBeWrittenSaysSo) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    TerminalWidget w;
    int failures = 0;
    QObject::connect(&w, &TerminalWidget::captureFailed, &w,
                     [&failures](const QString &) { ++failures; });
    w.startRecording(dir.filePath(QStringLiteral("a.cast")));
    ASSERT_TRUE(w.isRecording());
    auto *before = std::signal(SIGXFSZ, SIG_IGN);
    {
        const LowerLimit fullDisk(RLIMIT_FSIZE, 512);
        feedBatch(w, std::string(400, 'a'));   // fits in the file's buffer
        feedBatch(w, std::string(400, 'b'));
        w.stopRecording();
    }
    std::signal(SIGXFSZ, before);
    EXPECT_FALSE(w.isRecording());
    EXPECT_EQ(failures, 1) << "a cut-off recording was reported as saved";
}

// INV-30
TEST(TerminalWidgetReviewFixes, ASelectionEndsThoughShiftIsLetGoFirst) {
    TerminalWidget w;
    w.resize(640, 240);
    QByteArray sent;
    w.setPtyCaptureForTest([&sent](const QByteArray &d) { sent += d; });
    feedBatch(w, "\x1b[?1002h\x1b[?1006hhello world");
    const auto at = [&w](int col) { return w.cellRectForTest(0, col).center(); };
    sendMouse(w, QEvent::MouseButtonPress, at(0), Qt::ShiftModifier);
    sendMouse(w, QEvent::MouseMove, at(2), Qt::ShiftModifier);
    sendMouse(w, QEvent::MouseMove, at(4));
    sendMouse(w, QEvent::MouseButtonRelease, at(4));
    const QString selected = w.selectedText();
    EXPECT_EQ(selected, QStringLiteral("hello"));
    sendMouse(w, QEvent::MouseMove, at(9), Qt::ShiftModifier);
    EXPECT_EQ(w.selectedText(), selected) << "the drag went on after the button was up";
    EXPECT_TRUE(sent.isEmpty()) << "half of the drag went to the program";
}

// INV-31
TEST(TerminalWidgetReviewFixes, ARightClickTheProgramTookOpensNoMenu) {
    TerminalWidget w;
    w.resize(640, 240);
    w.show();
    feedBatch(w, "\x1b[?1000h\x1b[?1006h");
    const auto opensMenu = [&w](QContextMenuEvent::Reason reason, Qt::KeyboardModifiers mods) {
        bool opened = false;
        QTimer closer;
        closer.setInterval(5);
        QObject::connect(&closer, &QTimer::timeout, [&opened] {
            if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                opened = true;
                menu->close();
            }
        });
        closer.start();
        const QPoint at(20, 20);
        QContextMenuEvent ev(reason, at, w.mapToGlobal(at), mods);
        QCoreApplication::sendEvent(&w, &ev);
        return opened;
    };
    EXPECT_FALSE(opensMenu(QContextMenuEvent::Mouse, Qt::NoModifier));
    EXPECT_TRUE(opensMenu(QContextMenuEvent::Mouse, Qt::ShiftModifier));
    EXPECT_TRUE(opensMenu(QContextMenuEvent::Keyboard, Qt::NoModifier));
}

// INV-32
TEST(TerminalWidgetReviewFixes, ACancelledScratchpadSendKeepsItsText) {
    TerminalWidget w;
    w.resize(640, 400);
    QByteArray sent;
    w.setPtyCaptureForTest([&sent](const QByteArray &d) { sent += d; });
    w.showScratchpad();
    auto *pad = w.findChild<QPlainTextEdit *>();
    ASSERT_NE(pad, nullptr);
    const QString text = QStringLiteral("one\ntwo");
    const auto sendAndAnswer = [&](const QString &answer) {
        sendKey(pad, Qt::Key_Return, Qt::ControlModifier);
        auto *ask = w.findChild<QDialog *>(QStringLiteral("confirmPasteDialog"));
        ASSERT_NE(ask, nullptr) << "two lines are confirmed before they are sent";
        for (auto *b : ask->findChildren<QPushButton *>())
            if (b->text() == answer) b->click();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    pad->setPlainText(text);
    sendAndAnswer(QStringLiteral("Cancel"));
    EXPECT_EQ(pad->toPlainText(), text) << "the text was lost with nothing sent";
    EXPECT_TRUE(sent.isEmpty());
    w.showScratchpad();
    sendAndAnswer(QStringLiteral("&Paste"));
    EXPECT_TRUE(pad->toPlainText().isEmpty());
    EXPECT_TRUE(sent.contains("two\r")) << sent.toStdString();
}

// INV-33
TEST(TerminalWidgetReviewFixes, AHeldViewKeepsItsLinks) {
    TerminalWidget w;
    w.resize(640, 240);
    feedBatch(w, lines(100, "fill"));
    feedBatch(w, "\x1b[3;1H\x1b[2K\x1b]8;;https://example.com/x\x07" "docs" "\x1b]8;;\x07");
    const int line = w.grid()->scrollbackSize() + 2;
    ASSERT_EQ(w.urlSpanColumnsForTest(line).size(), 1u);
    sendKey(&w, Qt::Key_PageUp, Qt::ShiftModifier);
    ASSERT_GT(w.scrollOffset(), 0);
    feedBatch(w, "\x1b[3;1H\x1b[2Kplain");
    EXPECT_EQ(w.urlSpanColumnsForTest(line).size(), 1u)
        << "the text shown is the held one, its link is the live row's";
}

// INV-34
TEST(TerminalWidgetReviewFixes, AFileGoesToItsDefaultAppOnlyOnceAgreed) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString target = dir.filePath(QStringLiteral("run.txt"));
    const QString opened = dir.filePath(QStringLiteral("opened"));
    const auto put = [](const QString &path, const QByteArray &data) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
    };
    ASSERT_TRUE(put(target, "x"));
    const QString fake = dir.filePath(QStringLiteral("xdg-open"));
    ASSERT_TRUE(put(fake, "#!/bin/sh\n: > '" + QFile::encodeName(opened) + "'\n"));
    ASSERT_TRUE(QFile::setPermissions(fake, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    TerminalWidget w;
    w.resize(1200, 240);
    w.setEditorCommand(fake);
    feedBatch(w, target.toStdString());
    int asked = 0;
    const auto click = [&](QMessageBox::StandardButton answer) {
        QTimer answerer;
        answerer.setInterval(5);
        QObject::connect(&answerer, &QTimer::timeout, [&] {
            if (auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                ++asked;
                box->button(answer)->click();
            }
        });
        answerer.start();
        sendMouse(w, QEvent::MouseButtonPress, w.cellRectForTest(0, 4).center(),
                  Qt::ControlModifier);
    };
    click(QMessageBox::Cancel);
    EXPECT_EQ(asked, 1) << "a file named by output went to its default application unasked";
    EXPECT_FALSE(waitFor([&] { return QFile::exists(opened); }, 300));
    click(QMessageBox::Open);
    EXPECT_TRUE(waitFor([&] { return QFile::exists(opened); }));
}

// INV-35
TEST(TerminalWidgetReviewFixes, ATriggerCanMatchTheEndOfALine) {
    TerminalWidget w;
    w.grid()->resize(kRows, 40);
    QJsonObject rule;
    rule[QStringLiteral("pattern")] = QStringLiteral("done$");
    rule[QStringLiteral("action_type")] = QStringLiteral("notify");
    rule[QStringLiteral("action_value")] = QStringLiteral("x");
    rule[QStringLiteral("instant")] = false;
    w.setTriggerRules(QJsonArray{rule});
    int fired = 0;
    QObject::connect(&w, &TerminalWidget::triggerFired, &w, [&fired] { ++fired; });
    feedBatch(w, "done with step one\r\nall done\r\n");
    EXPECT_EQ(fired, 1) << "the blanks padding the row stood after the text";
}

// INV-36
TEST(TerminalWidgetReviewFixes, AReopenedSearchBarSearchesAgain) {
    TerminalWidget w;
    w.resize(640, 240);
    feedBatch(w, "find me");
    const auto openBar = [&w] {
        sendKey(&w, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
    };
    openBar();
    auto *bar = w.findChild<QWidget *>(QStringLiteral("searchBar"));
    auto *input = w.findChild<QLineEdit *>();
    ASSERT_TRUE(bar && input && bar->isVisibleTo(&w));
    input->setText(QStringLiteral("me"));
    const int line = w.grid()->scrollbackSize();
    ASSERT_TRUE(waitFor([&] { return w.searchMatchColumnsForTest(line).size() == 1; }));
    sendKey(&w, Qt::Key_Escape);
    ASSERT_FALSE(bar->isVisibleTo(&w));
    openBar();
    ASSERT_EQ(input->text(), QStringLiteral("me"));
    EXPECT_EQ(w.searchMatchColumnsForTest(line).size(), 1u)
        << "the bar shows the old text with nothing found";
}

// INV-37
TEST(TerminalWidgetReviewFixes, ANewWidthKeepsBookmarksAndMatchesOnTheirText) {
    TerminalWidget w;
    w.resize(900, 240);
    w.show();
    waitFor([] { return false; }, 200);   // the first size settles
    const int before = w.grid()->cols();
    feedBatch(w, lines(30, std::string(static_cast<std::size_t>(before) - 2, 'x')) + "MARK");
    w.toggleBookmark();
    feedBatch(w, "\r\n" + lines(100, "next"));
    sendKey(&w, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
    auto *input = w.findChild<QLineEdit *>();
    ASSERT_NE(input, nullptr);
    input->setText(QStringLiteral("MARK"));
    ASSERT_TRUE(waitFor([&w] {
        return w.searchMatchColumnsForTest(w.bookmarks().front()).size() == 1;
    }));
    ASSERT_FALSE(wordAt(w, 0, 1).isEmpty());

    w.resize(500, 240);
    ASSERT_TRUE(waitFor([&] { return w.grid()->cols() < before; }));
    ASSERT_EQ(w.bookmarks().size(), 1u);
    const int bm = w.bookmarks().front();
    ASSERT_LT(bm, w.grid()->scrollbackSize());
    EXPECT_TRUE(lineStartsWith(w.grid(), bm, "MARK")) << "the bookmark is on other text";
    EXPECT_TRUE(waitFor([&] { return w.searchMatchColumnsForTest(bm).size() == 1; }))
        << "the match is on its old line";
    EXPECT_TRUE(w.selectedText().isEmpty()) << "a selection the re-wrap moved away was kept";
}

// INV-38
TEST(TerminalWidgetReviewFixes, AltRightIsNotTheSuggestionKey) {
    QTemporaryDir home;
    ASSERT_TRUE(home.isValid());
    QFile history(home.filePath(QStringLiteral(".bash_history")));
    ASSERT_TRUE(history.open(QIODevice::WriteOnly));
    history.write("zqx later\n");
    history.close();
    const QByteArray old = qgetenv("HOME");
    qputenv("HOME", QFile::encodeName(home.path()));
    TerminalWidget w;
    w.grid()->setOsc133KeyForTest(QByteArray());
    QByteArray sent;
    w.setPtyCaptureForTest([&sent](const QByteArray &d) { sent += d; });
    feedBatch(w, "\x1b]133;A\x07$ \x1b]133;B\x07z");
    waitFor([] { return false; }, 200);   // the history arrives from a worker
    qputenv("HOME", old);
    feedBatch(w, "qx");
    sendKey(&w, Qt::Key_Right, Qt::AltModifier);
    EXPECT_EQ(sent, QByteArray("\x1b[1;3C"));
    sent.clear();
    feedBatch(w, "\b \b");
    feedBatch(w, "x");
    sendKey(&w, Qt::Key_Right);
    EXPECT_EQ(sent, QByteArray(" later")) << "setup: there was no suggestion to take";
}

// INV-39
TEST(TerminalWidgetReviewFixes, APasteWarningSeesEveryShellAndControl) {
    for (const char *risky : {"curl x | sh", "curl x | /bin/sh", "curl x |& bash",
                              "wget -qO- x | sudo -E bash", "curl x | /usr/bin/env -i A=1 zsh",
                              "a\xc2\x9b" "31m", "a\x1b[31m"})
        EXPECT_FALSE(TerminalWidget::pasteRiskReasons(risky).isEmpty()) << risky;
    for (const char *plain : {"ls | sort", "curl x | jq .", "caf\xc3\xa9", "a\tb"})
        EXPECT_TRUE(TerminalWidget::pasteRiskReasons(plain).isEmpty()) << plain;
}

// INV-40
TEST(TerminalWidgetReviewFixes, AStoppedLogStaysStoppedUntilSwitchedOff) {
    QTemporaryDir data;
    ASSERT_TRUE(data.isValid());
    const QByteArray old = qgetenv("XDG_DATA_HOME");
    qputenv("XDG_DATA_HOME", QFile::encodeName(data.path()));
    TerminalWidget w;
    int failures = 0;
    QObject::connect(&w, &TerminalWidget::captureFailed, &w,
                     [&failures](const QString &) { ++failures; });
    w.setSessionLogging(true);
    ASSERT_TRUE(w.sessionLogging());
    auto *before = std::signal(SIGXFSZ, SIG_IGN);
    {
        const LowerLimit fullDisk(RLIMIT_FSIZE, 512);
        feedBatch(w, std::string(400, 'a'));
        feedBatch(w, std::string(400, 'b'));
        EXPECT_TRUE(waitFor([&failures] { return failures > 0; })) << "the full disk went unseen";
    }
    std::signal(SIGXFSZ, before);
    EXPECT_FALSE(w.sessionLogging());
    w.setSessionLogging(true);   // what applying the settings does
    EXPECT_FALSE(w.sessionLogging()) << "a new log began";
    w.setSessionLogging(false);
    w.setSessionLogging(true);
    EXPECT_TRUE(w.sessionLogging());
    qputenv("XDG_DATA_HOME", old);
}

// INV-41
TEST(TerminalWidgetReviewFixes, AnImageFolderNeedNotExistYet) {
    QTemporaryDir home;
    QTemporaryDir outside;
    ASSERT_TRUE(home.isValid() && outside.isValid());
    const QByteArray old = qgetenv("HOME");
    qputenv("HOME", QFile::encodeName(home.path()));
    const QString wanted = home.filePath(QStringLiteral("new/sub"));
    const QString fallback = home.path() + QStringLiteral("/Pictures/ClaudePaste");
    ASSERT_TRUE(QFile::link(outside.path(), home.filePath(QStringLiteral("way-out"))));
    EXPECT_EQ(TerminalWidget::imagePasteFolder(wanted), wanted);
    EXPECT_EQ(TerminalWidget::imagePasteFolder(QString()), fallback);
    EXPECT_EQ(TerminalWidget::imagePasteFolder(home.path() + "-evil/x"), fallback);
    EXPECT_EQ(TerminalWidget::imagePasteFolder(home.filePath("new/../../x")), fallback);
    EXPECT_EQ(TerminalWidget::imagePasteFolder(home.filePath("way-out/new/sub")), fallback);
    qputenv("HOME", old);
}

// INV-42
TEST(TerminalWidgetReviewFixes, EnterSearchesWhatWasJustTyped) {
    TerminalWidget w;
    w.resize(640, 240);
    feedBatch(w, "find me");
    sendKey(&w, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
    auto *input = w.findChild<QLineEdit *>();
    ASSERT_NE(input, nullptr);
    const int line = w.grid()->scrollbackSize();
    input->setText(QStringLiteral("me"));
    sendKey(input, Qt::Key_Return);
    EXPECT_EQ(w.searchMatchColumnsForTest(line).size(), 1u);
    EXPECT_EQ(w.currentSearchMatchForTest(), 0);

    input->setText(QStringLiteral("find"));
    sendKey(&w, Qt::Key_Escape);
    waitFor([] { return false; }, 200);
    EXPECT_TRUE(w.searchMatchColumnsForTest(line).empty()) << "a closed bar searched";
}

// INV-43
TEST(TerminalWidgetReviewFixes, ASecondFastMiddleClickPastes) {
    QClipboard *clipboard = QGuiApplication::clipboard();
    if (!clipboard->supportsSelection()) GTEST_SKIP() << "no selection clipboard here";
    clipboard->setText(QStringLiteral("again"), QClipboard::Selection);
    TerminalWidget w;
    QByteArray sent;
    w.setPtyCaptureForTest([&sent](const QByteArray &d) { sent += d; });
    for (QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonDblClick}) {
        QMouseEvent ev(type, QPointF(5, 5), w.mapToGlobal(QPointF(5, 5)), Qt::MiddleButton,
                       Qt::MiddleButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&w, &ev);
    }
    EXPECT_EQ(sent, QByteArray("againagain"));
}

// INV-44
TEST(TerminalWidgetReviewFixes, ALinkKeepsAReferenceItsPatternLacks) {
    TerminalWidget w;
    w.grid()->resize(kRows, 40);
    QJsonObject rule;
    rule[QStringLiteral("pattern")] = QStringLiteral("T-(\\d+)(x)?");
    rule[QStringLiteral("action_type")] = QStringLiteral("make_hyperlink");
    rule[QStringLiteral("action_value")] = QStringLiteral("https://e.example/$1/$2/$5");
    w.setTriggerRules(QJsonArray{rule});
    feedBatch(w, "see T-12\r\n");
    const auto &spans = w.grid()->screenHyperlinks(0);
    ASSERT_EQ(spans.size(), 1u);
    EXPECT_EQ(spans[0].uri, "https://e.example/12//$5");
}

// INV-45
TEST(TerminalWidgetReviewFixes, TheSearchBarAndScratchpadFollowAResize) {
    TerminalWidget w;
    w.resize(900, 600);
    w.show();
    w.showScratchpad();
    sendKey(&w, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
    auto *pad = w.findChild<QWidget *>(QStringLiteral("scratchpad"));
    auto *bar = w.findChild<QWidget *>(QStringLiteral("searchBar"));
    ASSERT_TRUE(pad && bar);
    w.resize(450, 300);
    EXPECT_EQ(bar->width(), 450);
    EXPECT_TRUE(w.rect().contains(pad->geometry()));
}
