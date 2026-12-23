// ANTS-5010 — plaintext-prompt warning: AiDialog chat surface (INV-1) +
// AuditDialog triage call-site source-grep (INV-2). See
// docs/specs/ANTS-5010-plaintext-prompt-warning.md § 3 INV-2 / INV-4 for
// the full contract; this directory's own spec.md explains why these two
// surfaces live here rather than extending an existing paired test file.
//
// INV-1 AiDialog::sendRequest warns once per new endpoint, still sends.
// INV-2 AuditDialog::onBatchTriageClicked / onDebtTriageClicked /
//       requestAiTriage each call LlmClient::plaintextPromptWarning.

#include "aidialog.h"
#include "auditdialog.h"
#include "auditengine.h"
#include "config.h"
#include "elidedlabel.h"
#include "llmclient.h"

#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkReply>
#include <QPushButton>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QTextEdit>
#include <QTimer>

#ifndef ANTS_AUDITDIALOG_SOURCES
#error "ANTS_AUDITDIALOG_SOURCES compile definition required"
#endif

namespace {

// Neither the input field, the chat history, nor the Send button has a
// dedicated accessor (same situation review_dialog_base's
// findDispatchButton documents for its own Dispatch button) — locate by
// type / label via findChild, exactly as a screen-reader or a real click
// would.
QPushButton *findButtonByText(QWidget *w, const QString &text) {
    for (QPushButton *b : w->findChildren<QPushButton *>()) {
        if (b->text() == text) return b;
    }
    return nullptr;
}

QString expectedWarning(const QString &host) {
    return QStringLiteral(
        "Not encrypted: this request goes to %1 over plain http, so anyone "
        "on the network path can read it. Use https:// to protect it.")
        .arg(host);
}

}  // namespace

// ANTS-5010 § 3 INV-2 — AiDialog::sendRequest with a keyless remote
// plain-http endpoint appends one "System" chat message carrying
// LlmClient::plaintextPromptWarning's text, and the request is still sent
// (no "Refused" message, Send disabled as the in-flight indicator). A
// second send to the SAME endpoint adds no second copy. An https or
// loopback endpoint adds none.
TEST(PlaintextPromptWarning, INV1_AiDialogWarnsOncePerEndpointStillSends) {
    const QString host = QStringLiteral("192.0.2.1");   // TEST-NET-1 (RFC 5737)
    const QString remoteEndpoint =
        QStringLiteral("http://%1/v1/chat/completions").arg(host);
    const QString warning = expectedWarning(host);

    // --- Case A: keyless remote plain-http — warns, still sends. ---
    {
        AiDialog dlg;
        dlg.setConfig(remoteEndpoint, QString(), QStringLiteral("gpt-4"), 50);

        auto *input = dlg.findChild<QLineEdit *>();
        auto *chat  = dlg.findChild<QTextEdit *>();
        QPushButton *sendBtn = findButtonByText(&dlg, QStringLiteral("Send"));
        ASSERT_NE(input, nullptr);
        ASSERT_NE(chat, nullptr);
        ASSERT_NE(sendBtn, nullptr);
        ASSERT_TRUE(sendBtn->isEnabled()) << "test bug: Send must start enabled";

        input->setText(QStringLiteral("first message"));
        sendBtn->click();

        const QString afterFirst = chat->toPlainText();
        EXPECT_TRUE(afterFirst.contains(warning))
            << "INV-1: a keyless remote plain-http send must append the "
               "warning text verbatim; chat history was:\n"
            << afterFirst.toStdString();
        EXPECT_FALSE(afterFirst.contains(QStringLiteral("Refused"), Qt::CaseInsensitive))
            << "INV-1: the request must still be SENT, not refused, "
               "despite the warning (ANTS-5010 — warn and still send)";
        // Send goes disabled on sendRequest's first line, before it decides
        // to send or refuse, so it proves nothing. The dialog's own client,
        // holding a reply in flight, does.
        auto *client = dlg.findChild<LlmClient *>();
        ASSERT_NE(client, nullptr) << "test bug: AiDialog owns no LlmClient child";
        EXPECT_TRUE(client->busy())
            << "INV-1: the request must still be SENT after the warning: the "
               "dialog's LlmClient must hold a reply in flight";

        // Second send to the SAME endpoint. onSend returns while a reply is
        // in flight (ANTS-6644), so stop the first one; abort() emits no
        // finished(), so Send stays off and the second send goes by Enter,
        // which is not gated on the button. QTest::keyClick is the
        // codebase's key-injection idiom (tests/features/roadmap_search_keybinds).
        client->abort();
        input->setText(QStringLiteral("second message, same endpoint"));
        QTest::keyClick(input, Qt::Key_Return);

        const QString afterSecond = chat->toPlainText();
        ASSERT_TRUE(afterSecond.contains(QStringLiteral("second message, same endpoint")))
            << "fixture premise: the second message was sent";
        const auto warningCount = afterSecond.count(warning, Qt::CaseSensitive);
        EXPECT_EQ(warningCount, 1)
            << "INV-1: a second send to the SAME endpoint must add no "
               "second copy of the warning; chat history was:\n"
            << afterSecond.toStdString();
    }
}

// Case B: https — no warning at all.
TEST(PlaintextPromptWarning, INV1_AiDialogHttpsAddsNoWarning) {
    const QString host = QStringLiteral("192.0.2.1");   // TEST-NET-1 (RFC 5737)
    AiDialog dlg;
    dlg.setConfig(QStringLiteral("https://%1/v1/chat/completions").arg(host),
                  QString(), QStringLiteral("gpt-4"), 50);
    auto *input = dlg.findChild<QLineEdit *>();
    auto *chat  = dlg.findChild<QTextEdit *>();
    QPushButton *sendBtn = findButtonByText(&dlg, QStringLiteral("Send"));
    ASSERT_NE(input, nullptr);
    ASSERT_NE(chat, nullptr);
    ASSERT_NE(sendBtn, nullptr);

    input->setText(QStringLiteral("https message"));
    sendBtn->click();

    EXPECT_FALSE(chat->toPlainText().contains(QStringLiteral("Not encrypted")))
        << "INV-1: https must never show the plaintext warning; chat "
           "history was:\n" << chat->toPlainText().toStdString();
}

// Case C: loopback plain-http — no warning at all. Port nothing
// listens on, per the owning spec's § 6 test-endpoint convention.
TEST(PlaintextPromptWarning, INV1_AiDialogLoopbackAddsNoWarning) {
    AiDialog dlg;
    dlg.setConfig(QStringLiteral("http://127.0.0.1:9/v1/chat/completions"),
                  QString(), QStringLiteral("gpt-4"), 50);
    auto *input = dlg.findChild<QLineEdit *>();
    auto *chat  = dlg.findChild<QTextEdit *>();
    QPushButton *sendBtn = findButtonByText(&dlg, QStringLiteral("Send"));
    ASSERT_NE(input, nullptr);
    ASSERT_NE(chat, nullptr);
    ASSERT_NE(sendBtn, nullptr);

    input->setText(QStringLiteral("loopback message"));
    sendBtn->click();

    EXPECT_FALSE(chat->toPlainText().contains(QStringLiteral("Not encrypted")))
        << "INV-1: a loopback endpoint must never show the plaintext "
           "warning; chat history was:\n"
        << chat->toPlainText().toStdString();
}

// ANTS-5010 § 3 INV-4 — the bodies of AuditDialog::onBatchTriageClicked,
// AuditDialog::onDebtTriageClicked, and AuditDialog::requestAiTriage each
// call LlmClient::plaintextPromptWarning. Source-grep only: none of the
// three is reachable offscreen without a live AI server or a modal
// QMessageBox::question click (docs/specs/ANTS-5010-plaintext-prompt-warning.md
// § 7's own "Partial" note for this invariant).
TEST(PlaintextPromptWarning, INV2_AuditDialogCallSitesCallPredicate) {
    const std::string src = ants_test::slurpAuditDialog();
    ASSERT_FALSE(src.empty()) << "could not read the AuditDialog sources";

    const std::string needle = "LlmClient::plaintextPromptWarning(";

    struct Site {
        const char *label;
        std::string signatureAnchor;
    };
    const Site sites[] = {
        { "AuditDialog::onBatchTriageClicked",
          "void AuditDialog::onBatchTriageClicked()" },
        { "AuditDialog::onDebtTriageClicked",
          "void AuditDialog::onDebtTriageClicked()" },
        { "AuditDialog::requestAiTriage",
          "void AuditDialog::requestAiTriage(const QString &dedupKey)" },
    };

    for (const Site &site : sites) {
        const std::string body =
            ants_test::slurpFunctionBody(src, site.signatureAnchor);
        ASSERT_FALSE(body.empty())
            << "INV-2: could not locate the body of " << site.label
            << " (signature anchor changed?)";
        EXPECT_NE(body.find(needle), std::string::npos)
            << "INV-2: " << site.label
            << " must call LlmClient::plaintextPromptWarning and surface "
               "its result in the text it shows the user (ANTS-5010 § 2.4)";
    }
}

// ANTS-5105 — Send is usable again after a request that never reaches the
// client's finished(). sendRequest disabled Send before the plaintext-key
// refusal returned, and resetTransient's abort suppresses finished(), so in
// both cases Send stayed disabled for good.
TEST(PlaintextPromptWarning, Ants5105SendReenabledAfterRefusalAndReset) {
    const QString remote = QStringLiteral("http://192.0.2.1/v1/chat/completions");
    {   // Refused: an API key over remote plain http.
        AiDialog dlg;
        dlg.setConfig(remote, QStringLiteral("sk-test"), QStringLiteral("gpt-4"), 50);
        auto *input = dlg.findChild<QLineEdit *>();
        auto *chat  = dlg.findChild<QTextEdit *>();
        QPushButton *sendBtn = findButtonByText(&dlg, QStringLiteral("Send"));
        ASSERT_TRUE(input && chat && sendBtn);
        input->setText(QStringLiteral("hello"));
        sendBtn->click();
        ASSERT_TRUE(chat->toPlainText().contains(QStringLiteral("Refused")))
            << "fixture premise: the request is refused";
        EXPECT_TRUE(sendBtn->isEnabled()) << "Send must be usable after a refusal";
    }
    {   // In flight, then the dialog's transient state is reset.
        AiDialog dlg;
        dlg.setConfig(remote, QString(), QStringLiteral("gpt-4"), 50);
        auto *input = dlg.findChild<QLineEdit *>();
        QPushButton *sendBtn = findButtonByText(&dlg, QStringLiteral("Send"));
        auto *client = dlg.findChild<LlmClient *>();
        ASSERT_TRUE(input && sendBtn && client);
        input->setText(QStringLiteral("hello"));
        sendBtn->click();
        ASSERT_TRUE(client->busy()) << "fixture premise: a reply is in flight";
        dlg.resetTransient();
        EXPECT_FALSE(client->busy());
        EXPECT_TRUE(sendBtn->isEnabled())
            << "Send must be usable after an in-flight request is reset";
    }
}

// ANTS-5105 — the reply streams into the chat as LlmClient emits chunk(),
// and finished() replaces the streamed text rather than appending a copy.
TEST(PlaintextPromptWarning, Ants5105ReplyStreamsIntoChat) {
    AiDialog dlg;
    dlg.setConfig(QStringLiteral("https://192.0.2.1/v1/chat/completions"),
                  QString(), QStringLiteral("gpt-4"), 50);
    auto *input  = dlg.findChild<QLineEdit *>();
    auto *chat   = dlg.findChild<QTextEdit *>();
    auto *client = dlg.findChild<LlmClient *>();
    QPushButton *sendBtn = findButtonByText(&dlg, QStringLiteral("Send"));
    ASSERT_TRUE(input && chat && client && sendBtn);
    input->setText(QStringLiteral("question"));
    sendBtn->click();
    ASSERT_TRUE(client->busy()) << "fixture premise: a reply is in flight";

    emit client->chunk(QStringLiteral("strea"));
    emit client->chunk(QStringLiteral("med\nsecond line"));
    const QString during = chat->toPlainText();
    EXPECT_TRUE(during.contains(QStringLiteral("AI: streamed")))
        << "the partial reply must show before finished(); chat was:\n"
        << during.toStdString();
    EXPECT_TRUE(during.contains(QStringLiteral("second line")));

    client->abort();   // stop the real request; abort() emits no finished()
    LlmResult done;
    done.ok = true;
    done.text = QStringLiteral("streamed\nsecond line");
    emit client->finished(done);
    const QString after = chat->toPlainText();
    EXPECT_EQ(after.count(QStringLiteral("streamed")), 1)
        << "finished() must replace the streamed text, not repeat it; chat was:\n"
        << after.toStdString();
    EXPECT_TRUE(after.contains(QStringLiteral("You: question")))
        << "replacing the stream must not remove earlier messages";
    EXPECT_TRUE(sendBtn->isEnabled());

    // A second reply streams into its own message, leaving the first intact.
    input->setText(QStringLiteral("again"));
    sendBtn->click();
    emit client->chunk(QStringLiteral("next"));
    client->abort();
    LlmResult done2;
    done2.ok = true;
    done2.text = QStringLiteral("next");
    emit client->finished(done2);
    const QString last = chat->toPlainText();
    EXPECT_EQ(last.count(QStringLiteral("streamed")), 1) << last.toStdString();
    EXPECT_EQ(last.count(QStringLiteral("AI: next")), 1) << last.toStdString();
}

// ANTS-5105 — INV-3: a reply far over AiDialog::kMaxShownReplyChars is
// shortened for display while it streams and once it finishes, and the
// chat says so. 'z' appears nowhere else in the chat.
TEST(PlaintextPromptWarning, Ants5105LongReplyIsShortenedForDisplay) {
    AiDialog dlg;
    dlg.setConfig(QStringLiteral("https://192.0.2.1/v1/chat/completions"),
                  QString(), QStringLiteral("gpt-4"), 50);
    auto *input  = dlg.findChild<QLineEdit *>();
    auto *chat   = dlg.findChild<QTextEdit *>();
    auto *client = dlg.findChild<LlmClient *>();
    QPushButton *sendBtn = findButtonByText(&dlg, QStringLiteral("Send"));
    ASSERT_TRUE(input && chat && client && sendBtn);
    input->setText(QStringLiteral("question"));
    sendBtn->click();
    ASSERT_TRUE(client->busy()) << "fixture premise: a reply is in flight";

    const int cap = AiDialog::kMaxShownReplyChars;
    // Not a divisor of the cap, so the second chunk straddles it.
    const QString piece(cap / 2 + 7, QLatin1Char('z'));
    for (int i = 0; i < 6; ++i) emit client->chunk(piece);
    const qsizetype streamed = chat->toPlainText().count(QLatin1Char('z'));
    EXPECT_GT(streamed, 0) << "the start of the reply must still stream";
    EXPECT_LE(streamed, cap) << "streamed text must stop at the display cap";

    client->abort();   // stop the real request; abort() emits no finished()
    LlmResult done;
    done.ok = true;
    done.text = QString(qsizetype{3} * cap, QLatin1Char('z'));
    emit client->finished(done);
    const QString after = chat->toPlainText();
    EXPECT_EQ(after.count(QLatin1Char('z')), cap)
        << "the finished reply must show exactly its first kMaxShownReplyChars";
    EXPECT_TRUE(after.contains(QStringLiteral("shortened")))
        << "the chat must say the reply was shortened";
    EXPECT_TRUE(sendBtn->isEnabled());
}

// ANTS-6644 — Enter while a reply streams leaves that reply running and
// sends nothing. Before the fix, returnPressed() reached onSend(), whose
// sendRequest() aborted the streaming reply without a word.
TEST(PlaintextPromptWarning, Ants6644EnterWhileStreamingKeepsTheReply) {
    AiDialog dlg;
    dlg.setConfig(QStringLiteral("https://192.0.2.1/v1/chat/completions"),
                  QString(), QStringLiteral("gpt-4"), 50);
    auto *input  = dlg.findChild<QLineEdit *>();
    auto *chat   = dlg.findChild<QTextEdit *>();
    auto *client = dlg.findChild<LlmClient *>();
    QPushButton *sendBtn = findButtonByText(&dlg, QStringLiteral("Send"));
    ASSERT_TRUE(input && chat && client && sendBtn);
    input->setText(QStringLiteral("question"));
    sendBtn->click();
    ASSERT_TRUE(client->busy()) << "fixture premise: a reply is in flight";
    emit client->chunk(QStringLiteral("partial answer"));

    input->setText(QStringLiteral("follow-up"));
    QTest::keyClick(input, Qt::Key_Return);

    const QString chatText = chat->toPlainText();
    EXPECT_FALSE(chatText.contains(QStringLiteral("You: follow-up")))
        << "Enter mid-stream must not send; chat was:\n" << chatText.toStdString();
    EXPECT_TRUE(client->busy()) << "the streaming reply must not be aborted";
    EXPECT_EQ(input->text(), QStringLiteral("follow-up"))
        << "the unsent text must stay in the input field";

    // The streaming reply still lands when it finishes.
    client->abort();   // stop the real request; abort() emits no finished()
    LlmResult done;
    done.ok = true;
    done.text = QStringLiteral("partial answer, finished");
    emit client->finished(done);
    EXPECT_TRUE(chat->toPlainText().contains(QStringLiteral("partial answer, finished")));
    EXPECT_TRUE(sendBtn->isEnabled());
}

// ANTS-6644 — a reply cut at LlmClient's size cap arrives with ok == true
// and truncated == true; Insert Cmd stays off for it, as for a failed reply.
TEST(PlaintextPromptWarning, Ants6644TruncatedReplyLeavesInsertOff) {
    AiDialog dlg;
    dlg.setConfig(QStringLiteral("https://192.0.2.1/v1/chat/completions"),
                  QString(), QStringLiteral("gpt-4"), 50);
    auto *client = dlg.findChild<LlmClient *>();
    QPushButton *insertBtn = findButtonByText(&dlg, QStringLiteral("Insert Cmd"));
    ASSERT_TRUE(client && insertBtn);

    LlmResult whole;
    whole.ok = true;
    whole.text = QStringLiteral("Try:\n```bash\nls -la\n```");
    emit client->finished(whole);
    ASSERT_TRUE(insertBtn->isEnabled()) << "fixture premise: a whole reply enables Insert";

    LlmResult cut = whole;
    cut.truncated = true;
    cut.text += QStringLiteral("\n[response truncated]");
    emit client->finished(cut);
    EXPECT_FALSE(insertBtn->isEnabled())
        << "a reply cut at the size cap must not enable Insert Cmd";
}

// ANTS-7250 — INV-8: clicking one finding's triage link with a keyless
// remote plain-http endpoint asks first, with the warning in the question;
// No sends nothing, Yes sends. An https endpoint sends with no question.
namespace {

struct TriageClick {
    bool asked = false;
    QString question;
    QString status;   // the dialog's status line once the click returns
    bool sent = false;
};

// Clicks one finding's triage link with `endpoint` configured, answering
// any question with `answer`. A reply object under the dialog means the
// POST went out.
TriageClick clickTriage(const QString &endpoint, QMessageBox::StandardButton answer) {
    TriageClick out;
    ants_test::XdgGuard env;
    QTemporaryDir configHome;
    QTemporaryDir project;
    if (!configHome.isValid() || !project.isValid()) return out;
    env.setEnv("XDG_CONFIG_HOME", configHome.path().toUtf8());
    Config cfg;
    cfg.setAiEnabled(true);
    cfg.setAiEndpoint(endpoint);
    AuditDialog dlg(project.path(), nullptr, &cfg);

    CheckResult r;
    r.checkId = QStringLiteral("secrets_scan");
    r.checkName = QStringLiteral("Secrets");
    Finding f;
    f.checkId = r.checkId;
    f.checkName = r.checkName;
    f.message = QStringLiteral("possible key");
    f.dedupKey = QStringLiteral("k1");
    r.findings = {f};
    r.findingCount = 1;

    QTimer answerer;
    answerer.setInterval(10);
    QObject::connect(&answerer, &QTimer::timeout, [&]() {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) return;
        out.asked = true;
        out.question = box->text();
        if (QAbstractButton *b = box->button(answer)) b->click();
    });
    answerer.start();
    dlg.requestAiTriageForTest({r}, f.dedupKey);
    answerer.stop();
    out.sent = !dlg.findChildren<QNetworkReply *>().isEmpty();
    // ElidedLabel has no Q_OBJECT, so it is found among the QLabels.
    for (QLabel *label : dlg.findChildren<QLabel *>())
        if (auto *elided = dynamic_cast<ElidedLabel *>(label))
            if (elided->fullText().contains(QStringLiteral("AI triage: querying")))
                out.status = elided->fullText();
    return out;
}

}  // namespace

TEST(PlaintextPromptWarning, Ants7250SingleTriageAsksBeforePlainHttp) {
    const QString host = QStringLiteral("192.0.2.1");   // TEST-NET-1 (RFC 5737)
    const QString plain = QStringLiteral("http://%1/v1").arg(host);

    const TriageClick no = clickTriage(plain, QMessageBox::No);
    EXPECT_TRUE(no.asked)
        << "a plain-http triage click must ask before sending";
    EXPECT_FALSE(no.sent) << "answering No must send nothing";
    EXPECT_TRUE(no.question.contains(expectedWarning(host)))
        << "the question must carry the plain-http warning; it was:\n"
        << no.question.toStdString();

    const TriageClick yes = clickTriage(plain, QMessageBox::Yes);
    EXPECT_TRUE(yes.asked);
    EXPECT_TRUE(yes.sent) << "answering Yes must send the request";
    // The status line elides from the right, so the warning leads it.
    EXPECT_TRUE(yes.status.startsWith(expectedWarning(host)))
        << "the status line was:\n" << yes.status.toStdString();

    const TriageClick https =
        clickTriage(QStringLiteral("https://%1/v1").arg(host), QMessageBox::No);
    EXPECT_FALSE(https.asked) << "an https triage click must not ask";
    EXPECT_TRUE(https.sent) << "an https triage click must send at once";
}
