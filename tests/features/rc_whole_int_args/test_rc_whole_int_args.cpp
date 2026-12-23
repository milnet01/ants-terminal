// Terminal verbs refuse a number that is not a whole int — see spec.md.
// ANTS-6989.

#include "remotecontrol.h"
#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>

#include <QJsonDocument>
#include <QJsonObject>

#include <initializer_list>
#include <string>

#ifndef ANTS_RC_SOURCES
#  error "ANTS_RC_SOURCES compile definition required"
#endif

namespace {

std::string verbBody(const std::string &verb) {
    return ants_test::slurpFunctionBody(
        ants_test::stripComments(ants_test::slurpRemoteControl()),
        "RemoteControl::" + verb);
}

bool readsWholeInts(const std::string &body) {
    return body.find("anyNotWholeInt(") != std::string::npos ||
           body.find("wholeIntArg(") != std::string::npos;
}

}  // namespace

namespace {

using Handler = QJsonDocument (RemoteControl::*)(const QJsonObject &);

// The scrape comes first: before the fix each verb calls MainWindow with a
// null pointer, and the ASSERT stops the test before that call can crash the
// bundle.
void refusesBadNumbers(const char *verb, Handler fn,
                       std::initializer_list<const char *> args) {
    RemoteControl rc(nullptr);
    const std::string body = verbBody(verb);
    ASSERT_FALSE(body.empty()) << verb << " body not found";
    ASSERT_TRUE(readsWholeInts(body))
        << verb << " must check its numbers with wholeIntArg";
    for (const char *arg : args) {
        for (const QJsonValue &bad : {QJsonValue(1.5), QJsonValue(1e10),
                                      QJsonValue(QStringLiteral("2")), QJsonValue(true)}) {
            const std::string shown =
                QJsonDocument(QJsonObject{{QStringLiteral("value"), bad}})
                    .toJson(QJsonDocument::Compact).toStdString();
            QJsonObject req;
            req[QString::fromLatin1(arg)] = bad;
            const QJsonObject r = (rc.*fn)(req).object();
            EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool(true))
                << verb << " " << arg << " " << shown;
            EXPECT_EQ(r.value(QStringLiteral("code")).toString(),
                      QStringLiteral("bad_args"))
                << verb << " " << arg << " " << shown << ": "
                << QJsonDocument(r).toJson().toStdString();
        }
    }
}

}  // namespace

// INV-1 — the three public verbs, driven on a bare RemoteControl, one test
// each so one verb's failure does not hide the others. The check runs before
// any tab is looked up, so no MainWindow is needed.
TEST(RcWholeIntArgs, Inv1FractionOrHugeNumberRefusesBadArgs) {
    refusesBadNumbers("cmdGetText", &RemoteControl::cmdGetText,
                      {"tab", "lines", "max_bytes"});
}

TEST(RcWholeIntArgs, Inv1RecentErrorsRefusesBadArgs) {
    refusesBadNumbers("cmdRecentErrors", &RemoteControl::cmdRecentErrors,
                      {"tab", "lines", "max_results"});
}

TEST(RcWholeIntArgs, Inv1LastSelectionRefusesBadArgs) {
    refusesBadNumbers("cmdLastSelection", &RemoteControl::cmdLastSelection,
                      {"tab", "max_bytes"});
}

// INV-3 — the MCP bridge hands get_text's numbers on as they came, so the
// check above sees them. toInt() there turned 1.5 into tab 0.
TEST(RcWholeIntArgs, Inv3McpGetTextPassesTheNumbersAsSent) {
    const std::string body = ants_test::slurpFunctionBody(
        ants_test::stripComments(ants_test::slurpMainWindow()), "MainWindow::mcpGetText");
    ASSERT_FALSE(body.empty()) << "mcpGetText body not found";
    EXPECT_EQ(body.find("toInt("), std::string::npos)
        << "mcpGetText must not convert the numbers itself";
}

// INV-2 — select-window and set-title are private, so their bodies are
// checked, as send-text's is (remote_control_opt_in, ANTS-6637).
TEST(RcWholeIntArgs, Inv2SelectWindowAndSetTitleCheckTheTab) {
    for (const char *verb : {"cmdSelectWindow", "cmdSetTitle"}) {
        const std::string body = verbBody(verb);
        ASSERT_FALSE(body.empty()) << verb << " body not found";
        EXPECT_TRUE(readsWholeInts(body))
            << verb << " must read `tab` through wholeIntArg";
    }
}
