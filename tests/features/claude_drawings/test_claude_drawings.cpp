// Feature-conformance test for the Claude panel's Drawings page — see spec.md.

#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"
#include "claudedrawings.h"
#include "claudedrawingspage.h"
#include "terminalgrid.h"
#include "vtparser.h"

#include <gtest/gtest.h>

#include <QBuffer>
#include <QCoreApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScrollArea>
#include <QTemporaryDir>

#include <functional>
#include <memory>

namespace {

const QDateTime kStart = QDateTime::fromMSecsSinceEpoch(1'767'000'000'000).toUTC();
const QString kDiagram = QStringLiteral("Here it is:\n\n```typst\n#diagram()\n```\n");

QImage picture(int shade, QSize size = {40, 30}) {
    QImage img(size, QImage::Format_RGB32);
    img.fill(qRgb(shade, 0, 0));
    return img;
}

struct Transcript {
    QTemporaryDir dir;
    QString path = dir.filePath(QStringLiteral("s.jsonl"));
    QByteArray all;

    void says(const QString &text, int atSecs) {
        all += QJsonDocument(QJsonObject{
                   {"type", "assistant"},
                   {"timestamp", kStart.addSecs(atSecs).toString(Qt::ISODateWithMs)},
                   {"message", QJsonObject{{"content", QJsonArray{QJsonObject{{"type", "text"},
                                                                              {"text", text}}}}}}})
                   .toJson(QJsonDocument::Compact) + '\n';
        ASSERT_TRUE(ants_test::writeFile(path, all));
    }
};

bool waitFor(const std::function<bool()> &done, int ms = 30000) {
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    return done();
}

QDateTime at(double secs) { return kStart.addMSecs(qRound64(secs * 1000)); }

// The seconds after kStart of each drawing kept.
QList<double> times(const ClaudeDrawings &drawings, const QObject *terminal) {
    QList<double> out;
    for (const ClaudeDrawing &d : drawings.of(terminal)) out.append(kStart.msecsTo(d.at) / 1000.0);
    return out;
}

// Reads the chat at once, and collects from before it began.
struct Drawings : ClaudeDrawings {
    explicit Drawings(const Transcript &chat, int settleMs = 0)
        : ClaudeDrawings([&chat](QObject *) { return chat.path; }, nullptr, settleMs) {
        setCollecting(true, at(-100));
    }
};

}  // namespace

TEST(ClaudeDrawings, Inv1TheChatSaysWhichPicturesAreDrawings) {
    Transcript chat;
    chat.says("Plain words about `typst`.", 0);
    chat.says(kDiagram, 10);
    chat.says("Now the tests.", 20);
    chat.says("~~~ Mermaid\ngraph TD\n~~~", 100);
    chat.says(kDiagram, 200);
    Drawings drawings(chat);
    QObject terminal;
    int shade = 0;
    // 14: a redraw of the reply drawn at 11. 231: too late to be the first.
    for (double secs : {-5.0, 1.0, 11.0, 12.5, 14.0, 21.0, 129.0, 231.0})
        drawings.offer(&terminal, 0, picture(++shade), at(secs));
    ASSERT_TRUE(waitFor([&] { return drawings.of(&terminal).size() >= 3; }));
    EXPECT_EQ(times(drawings, &terminal), (QList<double>{11, 12.5, 129}));
    QImage kept;
    ASSERT_TRUE(kept.loadFromData(drawings.of(&terminal).first().png));
    EXPECT_EQ(kept.pixel(0, 0), qRgb(3, 0, 0));

    // Later text is read on from there, and what was drawn is remembered.
    chat.says(kDiagram, 300);
    drawings.offer(&terminal, 0, picture(98), at(130));
    drawings.offer(&terminal, 0, picture(99), at(302));
    ASSERT_TRUE(waitFor([&] { return times(drawings, &terminal).last() == 302; }));
    EXPECT_EQ(drawings.of(&terminal).size(), 5);
    drawings.offer(&terminal, 0, picture(100), at(131.5));
    drawings.offer(&terminal, 0, picture(101), at(303));
    ASSERT_TRUE(waitFor([&] { return times(drawings, &terminal).last() == 303; }));
    EXPECT_EQ(drawings.of(&terminal).size(), 6) << "a redraw of the reply drawn at 129";
}

TEST(ClaudeDrawings, Inv1ATextWrittenAfterItsPictureCounts) {
    Transcript chat;
    chat.says("Plain.", 0);
    Drawings drawings(chat, 1000);
    QObject terminal;
    QElapsedTimer t;
    t.start();
    const auto until = [&t](int ms) { waitFor([&] { return t.elapsed() >= ms; }); };
    drawings.offer(&terminal, 0, picture(1), at(1));
    until(800);
    drawings.offer(&terminal, 0, picture(2), at(6));
    until(1200);   // the first is judged by now, the second is not
    chat.says(kDiagram, 5);
    ASSERT_TRUE(waitFor([&] { return !drawings.of(&terminal).isEmpty(); }, 10000));
    EXPECT_EQ(times(drawings, &terminal), (QList<double>{6}));
}

TEST(ClaudeDrawings, Inv2AResentPictureIsKeptOnce) {
    Transcript chat;
    chat.says(kDiagram, 0);
    Drawings drawings(chat);
    QObject terminal;
    drawings.offer(&terminal, 7, picture(1), at(1));
    drawings.offer(&terminal, 7, picture(2), at(1.2));   // a selection drawn on it
    drawings.offer(&terminal, 8, picture(1), at(1.4));   // the same under a new id
    drawings.offer(&terminal, 9, picture(3), at(1.6));
    ASSERT_TRUE(waitFor([&] { return drawings.of(&terminal).size() >= 2; }));
    EXPECT_EQ(times(drawings, &terminal), (QList<double>{1, 1.6}));

    // The id is free again for another picture later.
    chat.says(kDiagram, 60);
    drawings.offer(&terminal, 7, picture(4), at(61));
    EXPECT_TRUE(waitFor([&] { return drawings.of(&terminal).size() == 3; }));
}

TEST(ClaudeDrawings, Inv3MemoryIsBounded) {
    Transcript chat;
    chat.says(kDiagram, 0);
    Drawings drawings(chat);
    auto terminal = std::make_unique<QObject>();
    // Noise does not compress: about 9 MB each.
    for (int i = 0; i < 5; ++i) {
        QImage noise(1750, 1750, QImage::Format_RGB888);
        QRandomGenerator random(i);
        for (int y = 0; y < noise.height(); ++y)
            random.fillRange(reinterpret_cast<quint32 *>(noise.scanLine(y)), noise.bytesPerLine() / 4);
        drawings.offer(terminal.get(), 0, noise, at(1 + i / 10.0));
    }
    ASSERT_TRUE(waitFor([&] { return !drawings.of(terminal.get()).isEmpty(); }));
    EXPECT_EQ(times(drawings, terminal.get()), (QList<double>{1.2, 1.3, 1.4})) << "the oldest go first";
    const QObject *gone = terminal.get();
    terminal.reset();
    EXPECT_TRUE(drawings.of(gone).isEmpty());

    // Two of these fill what may wait for the chat to be read.
    QObject video;
    const QImage frame = picture(1, {4096, 4096});
    drawings.offer(&video, 0, frame, at(1));
    drawings.offer(&video, 0, frame, at(1.1));
    drawings.offer(&video, 0, picture(2), at(1.2));
    ASSERT_TRUE(waitFor([&] { return !drawings.of(&video).isEmpty(); }));
    EXPECT_EQ(times(drawings, &video), (QList<double>{1}));
}

TEST(ClaudeDrawings, Inv6CollectsOnlyWhileOn) {
    Transcript chat;
    for (int secs : {0, 100, 200}) chat.says(kDiagram, secs);
    Drawings drawings(chat);
    QObject terminal;
    drawings.setCollecting(false);
    drawings.offer(&terminal, 0, picture(1), at(1));
    drawings.setCollecting(true, at(105));
    drawings.setCollecting(true, at(300));   // on already
    drawings.offer(&terminal, 0, picture(2), at(106));
    drawings.offer(&terminal, 0, picture(3), at(201));
    ASSERT_TRUE(waitFor([&] { return !drawings.of(&terminal).isEmpty(); }));
    EXPECT_EQ(times(drawings, &terminal), (QList<double>{201}));
}

TEST(ClaudeDrawings, Inv4ThePageShowsOneAtATime) {
    Transcript chat;
    chat.says(kDiagram, 0);
    Drawings drawings(chat);
    QObject terminal, other;
    const QObject *current = &terminal;
    ClaudeDrawingsPage page(&drawings, [&] { return current; });
    page.resize(300, 500);
    page.show();
    EXPECT_LE(page.minimumSizeHint().width(), 120) << "claude_panel_width can be this small";
    for (const QWidget *w : page.findChildren<QWidget *>())
        EXPECT_EQ(w->focusPolicy() & Qt::ClickFocus, 0) << "a click would take the keyboard from the shell";
    const auto *where = page.findChild<QLabel *>("claudeDrawingWhere");
    const auto *view = page.findChild<QLabel *>("claudeDrawingView");
    auto *older = page.findChild<QPushButton *>("claudeDrawingOlder");
    auto *newer = page.findChild<QPushButton *>("claudeDrawingNewer");
    const auto place = [&] { page.refresh(); return where->text().section(QStringLiteral(" · "), 0, 0); };
    const auto draw = [&](int shade, QSize size) {
        const qsizetype before = drawings.of(&terminal).size();
        drawings.offer(&terminal, 0, picture(shade, size), at(shade));
        return waitFor([&] { return drawings.of(&terminal).size() == before + 1; });
    };
    EXPECT_EQ(place(), QStringLiteral("Diagrams Claude draws in this tab from now on are kept here."));
    EXPECT_FALSE(older->isEnabled() || newer->isEnabled());

    ASSERT_TRUE(draw(1, {40, 30}));
    EXPECT_EQ(place(), QStringLiteral("1 of 1"));
    EXPECT_EQ(view->pixmap().size(), QSize(40, 30)) << "never scaled up";
    ASSERT_TRUE(draw(2, {1200, 600}));
    EXPECT_EQ(place(), QStringLiteral("2 of 2"));
    EXPECT_EQ(view->pixmap().size(), QSize(view->width(), view->width() / 2));
    older->click();
    EXPECT_EQ(place(), QStringLiteral("1 of 2"));
    ASSERT_TRUE(draw(3, {40, 30}));
    EXPECT_EQ(place(), QStringLiteral("1 of 3")) << "an older one stays on show";
    newer->click();
    newer->click();
    EXPECT_EQ(place(), QStringLiteral("3 of 3"));
    EXPECT_TRUE(older->isEnabled());
    EXPECT_FALSE(newer->isEnabled());

    older->click();
    page.findChild<QPushButton *>("claudeDrawingOpen")->click();
    const auto *dialog = page.findChild<QDialog *>("claudeDrawingDialog");
    ASSERT_TRUE(dialog);
    EXPECT_EQ(dialog->findChild<QScrollArea *>()->findChild<QLabel *>()->pixmap().size(), QSize(1200, 600));

    current = &other;
    EXPECT_EQ(place(), QStringLiteral("Diagrams Claude draws in this tab from now on are kept here."));
    current = &terminal;
    EXPECT_EQ(place(), QStringLiteral("3 of 3"));
}

TEST(ClaudeDrawings, Inv5TheGridReportsEachPictureSent) {
    TerminalGrid grid{24, 80};
    VtParser parser{[&](const VtAction &a) { grid.processAction(a); }};
    QList<std::pair<uint32_t, QSize>> got;
    grid.setKittyPictureCallback([&](uint32_t id, const QImage &p) { got.append({id, p.size()}); });
    QByteArray png;
    QBuffer buffer(&png);
    ASSERT_TRUE(buffer.open(QIODevice::WriteOnly) && picture(1).save(&buffer, "PNG"));
    const auto send = [&](const std::string &keys, const QByteArray &data) {
        const std::string bytes = "\x1b_G" + keys + ";" + data.toBase64().toStdString() + "\x1b\\";
        parser.feed(bytes.data(), static_cast<int>(bytes.size()));
    };
    send("a=q,i=3,f=100", png);
    EXPECT_TRUE(got.isEmpty());
    send("a=t,i=5,f=100", png);
    send("a=p,i=5", {});
    send("a=T,f=100", png);
    send("a=t,i=6,f=100", "not a picture");
    EXPECT_EQ(got, (QList<std::pair<uint32_t, QSize>>{{5, {40, 30}}, {0, {40, 30}}}));

    const std::string window = ants_test::slurpMainWindow();
    EXPECT_NE(window.find("if (m_claudeDrawings) m_claudeDrawings->offer(terminal, id, picture);"),
              std::string::npos);
    EXPECT_NE(ants_test::slurpFunctionBody(window, "void MainWindow::applyClaudePanelConfig(")
                  .find("m_claudeDrawings->setCollecting(show);"), std::string::npos);
}
