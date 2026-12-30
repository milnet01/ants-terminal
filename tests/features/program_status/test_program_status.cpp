// Contract: spec.md beside this file (ANTS-8107).

#include "programstatus.h"
#include "terminalgrid.h"
#include "vtparser.h"

#include <gtest/gtest.h>

#include <QByteArray>

#include <string>

namespace {

using State = ProgramStatus::State;
using Need = ProgramStatus::Need;

struct Terminal {
    TerminalGrid grid;
    VtParser parser;
    std::string sent;
    int changes = 0;

    Terminal() : grid(24, 80), parser([this](const VtAction &a) { grid.processAction(a); }) {
        grid.setResponseCallback([this](const std::string &data) { sent += data; });
        grid.setProgramStatusCallback([this] { ++changes; });
    }
    void feed(const std::string &s) { parser.feed(s.data(), static_cast<int>(s.size())); }
    void report(const std::string &pairs) { feed("\x1b]7501;" + pairs + "\x1b\\"); }
    std::size_t held() const { return grid.programStatus().size(); }
    // The one shown; at rest and without a name where there is none.
    ProgramStatus shown() const { return grid.programStatus().foremost().value_or(ProgramStatus{}); }
};

std::string text(const char *plain) { return QByteArray(plain).toBase64().toStdString(); }

}  // namespace

// INV-1
TEST(ProgramStatus, AReportReplacesItsRecord) {
    Terminal t;
    t.report("state=blocked:kind=permission:progress=40:app=terraform:title=" + text("Plan") + ":msg="
             + text("Apply 3 changes?"));
    EXPECT_EQ(t.shown().state, State::Blocked);
    EXPECT_EQ(t.shown().need, Need::Permission);
    EXPECT_EQ(t.shown().percent, 40);
    EXPECT_EQ(t.shown().text().toStdString(),
              "terraform · Plan: needs your permission — Apply 3 changes?");
    t.report("state=working");
    EXPECT_EQ(t.held(), 1U);
    EXPECT_EQ(t.shown().text().toStdString(), "A program: working");
    EXPECT_EQ(t.changes, 2);

    // What belongs to another state is not taken, nor a value out of range.
    t.report("state=working:kind=auth:progress=101");
    EXPECT_EQ(t.shown().need, Need::Unknown);
    EXPECT_EQ(t.shown().percent, -1);
    t.report("state=done:progress=50");
    EXPECT_EQ(t.shown().percent, -1);
    // The last of two wins, spaces do not count, and an unknown key is left out.
    t.report("state=idle: later = 1 : state = working :progress=07");
    EXPECT_EQ(t.shown().state, State::Working);
    EXPECT_EQ(t.shown().percent, 7);
}

// INV-1
TEST(ProgramStatus, WhatIsMalformedIsLeftOut) {
    Terminal t;
    t.report("nonsense:=x:app=a!b:state=working");
    EXPECT_EQ(t.shown().state, State::Working);
    EXPECT_TRUE(t.shown().app.isEmpty());

    t.report("state=done:app=kept");
    const int before = t.changes;
    for (const std::string &bad : {std::string("state=resting"), std::string("app=x"), std::string("state=idle:id="),
                                   std::string("state=idle:id=a//b"), std::string("state=idle:id=a,b"),
                                   "state=idle:id=" + std::string(33, 'a'), std::string("state=idle:id=1/2/3/4/5/6/7/8/9"),
                                   "state=idle:app=" + std::string(33, 'a'), "state=idle:" + std::string(17, 'k') + "=1",
                                   "state=idle:title=" + text(std::string(193, 't').c_str()),
                                   "state=idle:msg=" + text(std::string(2049, 'm').c_str()),
                                   "state=idle:" + std::string(4090, 'x')})
        t.report(bad);
    EXPECT_EQ(t.changes, before);
    EXPECT_EQ(t.shown().app, "kept");

    // Each limit itself is allowed.
    t.report("state=working:id=1/2/3/4/5/6/7/" + std::string(32, 'a') + ":app=" + std::string(32, 'b') + ":title="
             + text(std::string(192, 't').c_str()) + ":msg=" + text(std::string(2048, 'm').c_str()));
    EXPECT_EQ(t.held(), 2U);
    EXPECT_EQ(t.shown().message.size(), 2048);
    EXPECT_LT(t.shown().text().size(), 500);
}

// INV-2
TEST(ProgramStatus, ItsTextIsUntrusted) {
    Terminal t;
    for (const std::string &bad : {text("two\nlines"), text("bell\x07"), text("\xc2\x9b" "31m"), text("\xff\xfe"), text("abc\xc3"),
                                   std::string("YWJjZ"), std::string("YW-_"), std::string("Y=Wj")}) {
        t.report("state=working:msg=" + bad);
        t.report("state=working:title=" + bad);
        EXPECT_EQ(t.held(), 0U) << bad;
    }
    t.report("state=working:msg=YWJj!");   // a byte no value may hold: a malformed pair
    EXPECT_EQ(t.held(), 1U);
    EXPECT_TRUE(t.shown().message.isEmpty());

    t.report("state=done:msg=" + text("a\xe2\x80\xae" "b\xe2\x80\x8b" "c\xe2\x80\xa8" "d <b>"));
    EXPECT_EQ(t.shown().message.toStdString(), "abc d <b>");
    t.report("state=done:msg=w7w");   // without padding
    EXPECT_EQ(t.shown().message.toStdString(), "\xc3\xbc");
    EXPECT_TRUE(t.sent.empty());
}

// A long message is cut between two characters.
TEST(ProgramStatus, ALongMessageIsCut) {
    ProgramStatus status;
    status.message = QString(199, 'm') + QString::fromUtf8("\xf0\x9f\x98\x80\xf0\x9f\x98\x80");
    EXPECT_EQ(status.text(), "A program: at rest — " + QString(199, 'm') + "…");
}

// INV-3
TEST(ProgramStatus, ARecordEnds) {
    Terminal t;
    const auto fill = [&t] {
        t.report("state=working");
        t.report("state=blocked:id=build");
        t.report("state=idle:id=build/test");
        t.report("state=done:id=build/docs");
        t.report("state=error:id=builder");
    };
    fill();
    t.report("state=clear:id=build");
    EXPECT_EQ(t.held(), 2U) << "a name that only starts alike was cleared, or a child kept";
    t.report("state=clear");
    EXPECT_EQ(t.held(), 0U);
    const int before = t.changes;
    t.report("state=clear");
    EXPECT_EQ(t.changes, before);

    fill();
    t.feed("\x1b]133;A\x07");
    EXPECT_EQ(t.held(), 2U);
    EXPECT_EQ(t.shown().state, State::Error);
    t.grid.markProgramStatusSeen();
    EXPECT_EQ(t.held(), 0U);

    fill();
    t.grid.markProgramStatusSeen();
    EXPECT_EQ(t.held(), 3U);
    t.feed("\x1b[?1049h\x1b[!p\x1b[?1049l");
    EXPECT_EQ(t.held(), 3U) << "another screen or a soft reset is no end";
    const int beforeReset = t.changes;
    t.feed("\x1b" "c");
    EXPECT_EQ(t.held(), 0U);
    EXPECT_EQ(t.changes, beforeReset + 1);
    t.report("state=working");
    EXPECT_EQ(t.changes, beforeReset + 2) << "a reset lost the callback";
}

// INV-4
TEST(ProgramStatus, TheOldestMakesRoom) {
    Terminal t;
    for (int i = 0; i < 256; ++i) t.report("state=idle:id=n" + std::to_string(i));
    t.report("state=blocked:id=n0");
    t.report("state=working:id=new");
    EXPECT_EQ(t.held(), 256U);
    EXPECT_EQ(t.shown().state, State::Blocked) << "one updated since was dropped";
    t.report("state=clear:id=n1");
    EXPECT_EQ(t.held(), 256U) << "n1 was the oldest";
}

// INV-5
TEST(ProgramStatus, AQuestionIsAnswered) {
    Terminal t;
    t.report("?");
    EXPECT_EQ(t.sent, "\x1b]7501;?:states=idle,working,done,blocked,error:kinds=permission,question,auth\x1b\\");
    EXPECT_EQ(t.held(), 0U);
    const std::size_t one = t.sent.size();
    for (int i = 0; i < 5000; ++i) t.report("?");
    EXPECT_LT(t.sent.size(), 5000 * one) << "a flood of questions is answered in full";
}

// INV-6
TEST(ProgramStatus, TheMostPressingIsShown) {
    Terminal t;
    t.report("state=idle:id=d/a:title=" + text("a"));
    t.report("state=done:id=d/b:title=" + text("b"));
    EXPECT_EQ(t.shown().title, "b");
    t.report("state=working:id=d/c:title=" + text("c"));
    EXPECT_EQ(t.shown().title, "c");
    t.report("state=error:id=d/e:title=" + text("e"));
    EXPECT_EQ(t.shown().title, "e");
    t.report("state=blocked:id=d/f/g:title=" + text("f"));
    EXPECT_EQ(t.shown().text().toStdString(), "f: is waiting for you");
    t.report("state=working:app=deploy");
    EXPECT_EQ(t.shown().app, "deploy");
    t.report("state=working:id=d/f:app=nearer");
    EXPECT_EQ(t.shown().app, "nearer");
}

// A state's time is kept while it stays the same.
TEST(ProgramStatus, SinceWhenItIsSo) {
    ProgramStatusBook book;
    book.report("state=blocked", 1000);
    book.report("state=blocked:kind=auth", 2000);
    EXPECT_EQ(book.foremost()->sinceMs, 1000);
    book.report("state=working", 3000);
    EXPECT_EQ(book.foremost()->sinceMs, 3000);
}

// INV-9
TEST(ProgramStatus, APercentageIsProgress) {
    Terminal t;
    t.feed("\x1b]9;4;3\x07");
    t.report("state=working");
    EXPECT_EQ(t.grid.progressState(), ProgressState::None);
    t.report("state=working:progress=30");
    t.feed("\x1b]9;4;2;90\x07");
    EXPECT_EQ(t.grid.progressState(), ProgressState::Normal);
    EXPECT_EQ(t.grid.progressValue(), 30);
    t.report("state=blocked:progress=30");
    EXPECT_EQ(t.grid.progressState(), ProgressState::Warning);
    t.report("state=clear");
    EXPECT_EQ(t.grid.progressState(), ProgressState::None);
    t.feed("\x1b]9;4;1;90\x07");
    EXPECT_EQ(t.grid.progressValue(), 90);

    // One at its end leaves the strip to the next program.
    t.report("state=done");
    t.feed("\x1b]9;4;1;20\x07");
    EXPECT_EQ(t.grid.progressValue(), 20);

    // What stays the same is told once.
    int told = 0;
    t.grid.setProgressCallback([&told](ProgressState, int) { ++told; });
    t.report("state=working:progress=50");
    t.report("state=working:progress=50:id=other");
    t.report("state=working:progress=50");
    EXPECT_EQ(told, 1);
}
