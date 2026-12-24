// get_scrollback's line cap and truncation marker — see spec.md. ANTS-5219.

#include "remotecontrol.h"
#include "scrollbackreply.h"
#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>

#include <QJsonDocument>
#include <QJsonObject>

#include <string>

#ifndef ANTS_MAINWINDOW_SOURCES
#  error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#  error "ANTS_RC_SOURCES compile definition required"
#endif

namespace {

std::string squash(const std::string &s) {
    std::string out;
    for (char c : s)
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') out.push_back(c);
    return out;
}

std::size_t count(const std::string &hay, const std::string &needle) {
    std::size_t n = 0;
    for (std::size_t p = hay.find(needle); p != std::string::npos;
         p = hay.find(needle, p + needle.size()))
        ++n;
    return n;
}

std::string provider() { return ants_test::scrollbackProviderBody(); }

}  // namespace

// INV-1
TEST(McpGetScrollbackCap, Inv1RequestIsCapped) {
    const int cap = RemoteControl::kGetTextMaxLines;
    struct Case { int requested, available, fallback, lines, capped; };
    const Case cases[] = {
        {50, 100000, 0, 50, 0},
        {cap + 500, 100000, 0, cap, 500},
        {cap + 500, 200, 0, cap, 0},
        {cap + 500, cap + 100, 0, cap, 100},
        {0, 100000, 0, 0, 0},
        {-3, 100000, 0, 0, 0},
        {0, 100000, 100, 100, 0},
    };
    for (const Case &c : cases) {
        const auto r = RemoteControl::capScrollbackRequest(c.requested, c.available,
                                                           c.fallback);
        EXPECT_EQ(r.lines, c.lines) << "INV-1: lines for requested " << c.requested
                                    << ", available " << c.available;
        EXPECT_EQ(r.linesCapped, c.capped) << "INV-1: linesCapped for requested "
                                           << c.requested << ", available "
                                           << c.available;
    }
}

// ANTS-7332 — the reply is built by scrollbackreply::build from the text the
// provider read; INV-2 to INV-4 drive it directly.
// INV-2
TEST(McpGetScrollbackCap, Inv2PlainReplyMarksACap) {
    scrollbackreply::Read r;
    r.text = QStringLiteral("ls\n");
    r.requested = 10500;
    r.req = RemoteControl::capScrollbackRequest(10500, 20000, 0);
    ASSERT_EQ(r.req.linesCapped, 500) << "setup";
    EXPECT_TRUE(scrollbackreply::build(r).startsWith(
        QStringLiteral("<capped at 10000 of 10500 requested lines>\n")))
        << "INV-2: a capped plain reply has no cap marker";
    r.req = RemoteControl::capScrollbackRequest(50, 20000, 0);
    EXPECT_EQ(scrollbackreply::build(r), QStringLiteral("ls\n"))
        << "INV-2: an uncapped plain reply carries a marker";
}

// INV-3
TEST(McpGetScrollbackCap, Inv3EveryReadIsByteTrimmed) {
    const std::string p = squash(provider());
    ASSERT_FALSE(p.empty()) << "setup: the get_scrollback provider was not found";
    EXPECT_EQ(count(p, "recentLogicalOutput("), 1u)
        << "INV-3: the provider reads the tab other than through its one read";
    EXPECT_NE(p.find("read.text=t->recentLogicalOutput(read.req.lines)"), std::string::npos)
        << "INV-3: the provider's read does not reach scrollbackreply::build";
    EXPECT_EQ(count(p, "scrollbackreply::build(read)"), 1u)
        << "INV-3: the inline reply path skips scrollbackreply::build";
    EXPECT_EQ(count(p, "scrollbackreply::buildOnWorker(read)"), 1u)
        << "INV-3: the worker reply path skips scrollbackreply::buildOnWorker";

    const int cap = RemoteControl::kGetTextDefaultBytesCap;
    scrollbackreply::Read r;
    r.req.lines = 1;
    r.text = QString(cap, QLatin1Char('x')) + QStringLiteral("\nkept\n");
    const QString out = scrollbackreply::build(r);
    EXPECT_TRUE(out.startsWith(QStringLiteral("<truncated "))) << "INV-3: not trimmed";
    EXPECT_TRUE(out.endsWith(QStringLiteral("\nkept\n"))) << "INV-3: the tail was lost";
    EXPECT_EQ(scrollbackreply::buildOnWorker(r), out)
        << "INV-3: the worker path builds a different reply";

    // ANTS-5169 — redaction runs first: a token's marker is shorter than the
    // token, so a text 10 bytes over the cap fits once redacted.
    const QString token = QStringLiteral("ghp_") + QString(36, QLatin1Char('a'));
    const QString line = QStringLiteral("export GH=") + token + QStringLiteral("\n");
    r.text = QString(cap + 10 - line.size() - 1, QLatin1Char('x'))
             + QStringLiteral("\n") + line;
    ASSERT_EQ(r.text.toUtf8().size(), cap + 10) << "setup";
    const QString redacted = scrollbackreply::build(r);
    EXPECT_TRUE(redacted.startsWith(QStringLiteral("<redacted 1 secrets>\n")));
    EXPECT_FALSE(redacted.contains(QStringLiteral("<truncated ")))
        << "INV-3: trimmed before redacting";
}

// INV-4
TEST(McpGetScrollbackCap, Inv4EnvelopeReportsTheCut) {
    scrollbackreply::Read r;
    r.envelope = true;
    r.text = QStringLiteral("ls\n");
    r.requested = 10500;
    r.req.lines = 10000;
    r.req.linesCapped = 3;
    const QJsonObject env =
        QJsonDocument::fromJson(scrollbackreply::build(r).toUtf8()).object();
    EXPECT_TRUE(env.value(QStringLiteral("truncated")).toBool())
        << "INV-4: the envelope never sets truncated";
    EXPECT_EQ(env.value(QStringLiteral("lines_dropped")).toInteger(), 3)
        << "INV-4: lines_dropped";
    EXPECT_EQ(env.value(QStringLiteral("bytes_dropped")).toInteger(), 0)
        << "INV-4: bytes_dropped";
    EXPECT_EQ(env.value(QStringLiteral("content")).toString(), QStringLiteral("ls\n"))
        << "INV-4: the cap line appears outside the plain reply";

    r.req.linesCapped = 0;
    const QJsonObject whole =
        QJsonDocument::fromJson(scrollbackreply::build(r).toUtf8()).object();
    EXPECT_FALSE(whole.value(QStringLiteral("truncated")).toBool(true));
    EXPECT_FALSE(whole.contains(QStringLiteral("lines_dropped")));
}

// INV-5
TEST(McpGetScrollbackCap, Inv5GetTextSharesTheLineCap) {
    const std::string body = ants_test::stripComments(ants_test::slurpFunctionBody(
        ants_test::slurpRemoteControl(), "QJsonDocument RemoteControl::cmdGetText("));
    ASSERT_FALSE(body.empty()) << "setup: cmdGetText body not found";
    EXPECT_NE(body.find("kGetTextMaxLines"), std::string::npos)
        << "INV-5: cmdGetText does not read kGetTextMaxLines";
    EXPECT_EQ(body.find("10000"), std::string::npos)
        << "INV-5: cmdGetText keeps a literal line cap of its own";
}

// ANTS-5819 — a reset or clear drops lines the cursor still counts.
TEST(McpGetScrollbackCap, Ants5819ClearedLinesMakeTheCursorStale) {
    const std::string body = squash(ants_test::stripComments(ants_test::slurpFunctionBody(
        ants_test::slurpMainWindow(), "static int sinceCursorLines(")));
    ASSERT_FALSE(body.empty());
    EXPECT_NE(body.find("currentPushed-since>static_cast<uint64_t>(grid.scrollbackSize())"),
              std::string::npos)
        << "a cursor older than the scrollback reads as current";
}

// INV-6 (ANTS-8080) — one long line is cut between characters.
TEST(McpGetScrollbackCap, Ants8080AHardCutKeepsCharactersWhole) {
    const QString line = QString(100, QChar(0x20ac));   // three bytes each
    for (int cap : {28, 29, 30}) {
        const auto r = RemoteControl::trimScrollbackForGetText(line, cap);
        ASSERT_TRUE(r.truncated);
        EXPECT_FALSE(r.text.contains(QChar(0xfffd))) << cap;
        EXPECT_EQ(r.text.count(QChar(0x20ac)), cap / 3) << cap;
    }
}
