// Previous / Next Prompt in a Claude Code tab. Contract: spec.md. ANTS-1331.

#include "../../_support/testfiles.h"
#include "../../_support/window_sandbox.h"
#include "../../_support/widgetfeed.h"

#include <QPushButton>
#include <QTemporaryDir>

#include <gtest/gtest.h>

using ants_test::FedWidget;
using ants_test::waitUntil;

namespace {

// A pane whose shell runs a full-screen program called `name`. The program
// answers Ctrl+O and Esc as Claude Code does, and writes down each key it gets,
// after "early" when one came before the transcript showed.
struct FullScreenPane {
    QTemporaryDir tmp;
    FedWidget pane;
    TerminalWidget &w = pane.w;

    void start(const QString &name) {
        const QString program = tmp.filePath(name);
        script(program, "stty raw -echo\n"
                        "printf '\\033[?1049h\\033[2Jready'\n"
                        "while IFS= read -r -N1 key; do\n"
                        "  printf '%s' \"$key\" | od -An -tx1 >> '" + tmp.filePath("keys") + "'\n"
                        "  case $key in\n"
                        "    $'\\x0f') printf opening; sleep 0.1; read -t 0 && echo early >> '" + tmp.filePath("keys") + "'\n"
                        "      printf '\\033[2J\\033[99;3HShowing detailed transcript' ;;\n"
                        "    $'\\x1b') printf '\\033[2Jready' ;;\n"
                        "  esac\n"
                        "done\n");
        // Job control gives the program its own foreground group, as a shell does.
        script(tmp.filePath("shell"), "set -m\n'" + program + "'\n");
        ASSERT_TRUE(w.startShell(QString(), tmp.filePath("shell")));
        ASSERT_TRUE(waitUntil([this] { return pane.viewport().find("ready") != std::string::npos; }));
    }

    static void script(const QString &path, const QString &body) {
        ASSERT_TRUE(ants_test::writeFile(path, "#!/bin/bash\n" + body));
        ASSERT_TRUE(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    }

    bool got(const QByteArray &keys) {
        return waitUntil([&] { return ants_test::slurpBytes(tmp.filePath("keys")).simplified() == keys; });
    }

    QByteArray firstKey() {
        const auto keys = [this] { return ants_test::slurpBytes(tmp.filePath("keys")).simplified(); };
        waitUntil([&] { return !keys().isEmpty(); });
        return keys().left(2);
    }

    QPushButton *button(const char *name) { return w.findChild<QPushButton *>(name); }
};

const char *const kButtons[] = {"promptPrevBtn", "promptNextBtn", "scrollToBottomBtn"};

}  // namespace

TEST(ClaudePromptJump, Inv1To4FullScreenJumpsInItsTranscript) {
    FullScreenPane p;
    p.start("claude");
    p.w.navigatePrompt(-1);
    p.w.navigatePrompt(-1);  // INV-1: still opening
    EXPECT_TRUE(p.got("0f 7b"));
    for (const char *name : kButtons) EXPECT_FALSE(p.button(name)->isHidden()) << name;

    p.button("promptPrevBtn")->click();
    p.button("promptNextBtn")->click();
    EXPECT_TRUE(p.got("0f 7b 7b 7d"));
    p.button("scrollToBottomBtn")->click();
    EXPECT_TRUE(p.got("0f 7b 7b 7d 1b"));
    EXPECT_TRUE(waitUntil([&p] { return p.button("scrollToBottomBtn")->isHidden(); }));
    for (const char *name : kButtons) EXPECT_TRUE(p.button(name)->isHidden()) << name;
}

// Each types an x after the press, so the first key shows what the press sent.
TEST(ClaudePromptJump, Inv2NextDoesNotOpenTheTranscript) {
    FullScreenPane p;
    p.start("claude");
    p.w.navigatePrompt(1);
    p.w.writeCommand("x");
    EXPECT_EQ(p.firstKey(), "78");
}

TEST(ClaudePromptJump, Inv3AnotherProgramGetsNoKeys) {
    FullScreenPane p;
    p.start("editor");
    p.w.navigatePrompt(-1);
    p.w.writeCommand("x");
    EXPECT_EQ(p.firstKey(), "78");
}

TEST(ClaudePromptJump, Inv5ClassicViewScrollsToThePrompt) {
    FedWidget h;
    const auto fill = [&h](const std::string &word) {
        for (int i = 0; i < 30; ++i) h.feed(word + std::to_string(i) + "\r\n");
    };
    const auto ask = [&h](const std::string &text) {
        h.feed("\x1b[48;2;50;50;50m\xe2\x9d\xaf " + text + "\x1b[m\r\n");
    };
    const auto top = [&h] {
        const std::string view = h.viewport();
        return view.substr(0, view.find_first_of(" \n", 4));
    };
    fill("before");
    ask("first");
    fill("one");
    h.feed("\x1b]133;A\x07$ \x1b]133;B\x07ls\r\n");
    fill("listing");
    h.feed("\xe2\x9d\xaf plain\r\n");
    fill("two");
    ask("second");
    fill("end");

    h.w.navigatePrompt(-1);
    EXPECT_EQ(top(), "\xe2\x9d\xaf second");
    h.w.navigatePrompt(-1);
    EXPECT_EQ(h.viewport().substr(0, 4), "$ ls");
    h.w.navigatePrompt(-1);
    EXPECT_EQ(top(), "\xe2\x9d\xaf first");
    h.w.navigatePrompt(1);
    EXPECT_EQ(h.viewport().substr(0, 4), "$ ls");
    h.w.navigatePrompt(1);
    EXPECT_EQ(top(), "\xe2\x9d\xaf second");
    h.w.navigatePrompt(1);
    EXPECT_EQ(h.w.scrollOffset(), 0);
}

TEST(ClaudePromptJump, Inv5NoPromptLeavesTheViewAlone) {
    FedWidget h;
    for (int i = 0; i < 60; ++i) h.feed("line\r\n");
    h.scrollUp(5);
    h.w.navigatePrompt(-1);
    EXPECT_EQ(h.w.scrollOffset(), 5);
    h.w.navigatePrompt(1);
    EXPECT_EQ(h.w.scrollOffset(), 5);
}

// A classic Claude Code's prompt is in the scrollback; an editor is in front.
TEST(ClaudePromptJump, Inv5AFullScreenProgramStaysInView) {
    FedWidget h;
    h.feed("\x1b[48;2;50;50;50m\xe2\x9d\xaf asked\x1b[m\r\n");
    for (int i = 0; i < 60; ++i) h.feed("line\r\n");
    h.feed("\x1b[?1049heditor");
    h.w.navigatePrompt(-1);
    EXPECT_EQ(h.w.scrollOffset(), 0);
}
