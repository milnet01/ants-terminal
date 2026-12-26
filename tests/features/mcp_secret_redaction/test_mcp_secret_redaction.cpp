// Secrets hidden from the terminal-reading MCP verbs — see spec.md. ANTS-5169.

#include "remotecontrol.h"
#include "claudeintegration.h"
#include "scrollbackreply.h"
#include "selectiontail.h"
#include "config.h"
#include "terminalgrid.h"
#include "terminalwidget.h"
#include "vtparser.h"
#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <string>
#include "../../_support/testfiles.h"

#ifndef ANTS_MAINWINDOW_SOURCES
#  error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#  error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_SOURCE_DIR
#  error "ANTS_SOURCE_DIR compile definition required"
#endif

namespace {

// A GitHub classic token shape: ghp_ + 36 alphanumerics.
QString token() { return QStringLiteral("ghp_") + QString(36, QLatin1Char('a')); }

std::string between(const std::string &s, const std::string &from,
                    const std::string &to) {
    const std::size_t a = s.find(from);
    if (a == std::string::npos) return {};
    const std::size_t b = s.find(to, a + from.size());
    if (b == std::string::npos) return {};
    return s.substr(a, b - a);
}

// True when `first` occurs in `s` and before any `second`.
bool before(const std::string &s, const std::string &first,
            const std::string &second) {
    const std::size_t a = s.find(first);
    const std::size_t b = s.find(second);
    return a != std::string::npos && b != std::string::npos && a < b;
}

std::string rcSource() {
    return ants_test::stripComments(ants_test::slurpRemoteControl());
}

std::string verbBody(const std::string &name) {
    return between(rcSource(), "QJsonDocument RemoteControl::" + name + "(",
                   "\nQJsonDocument RemoteControl::");
}

// ANTS-7355 — the verbs read the switch through rcRedactSecrets(), which
// re-reads config.json when it changes (Ants7355SwitchFollowsConfigEdits).
constexpr const char *kSwitch = "rcRedactSecrets()";
// ANTS-7332 — the two MainWindow providers read the window's config.
constexpr const char *kWindowSwitch = "m_config.claudeMcpRedactSecrets()";

}  // namespace

// INV-1
TEST(McpSecretRedaction, Inv1RedactsWhenEnabled) {
    const QString raw = QStringLiteral("export GH=") + token() + QStringLiteral("\nls\n");
    const auto on = RemoteControl::redactForClaude(raw, true);
    EXPECT_FALSE(on.text.contains(token())) << on.text.toStdString();
    EXPECT_TRUE(on.text.contains(QStringLiteral("[REDACTED:github_pat]")));
    EXPECT_EQ(on.redacted, 1);

    const auto off = RemoteControl::redactForClaude(raw, false);
    EXPECT_EQ(off.text, raw);
    EXPECT_EQ(off.redacted, 0);
}

// INV-2
TEST(McpSecretRedaction, Inv2SwitchDefaultsOn) {
    const std::string cfg = ants_test::slurpFile(ANTS_SOURCE_DIR "/src/config.cpp");
    EXPECT_TRUE(ants_test::contains(cfg, "value(\"claude.mcp_redact_secrets\").toBool(true)"));
}

// ANTS-7355 — the verbs' switch is parsed once per config.json version: an
// edit reaches the next read, and an unchanged file is not parsed again.
namespace rcdetail { bool rcRedactSecrets(); }
TEST(McpSecretRedaction, Ants7355SwitchFollowsConfigEdits) {
    const QString path = Config::configPath();
    ASSERT_FALSE(path.startsWith(QDir::homePath() + QStringLiteral("/.config/")))
        << "the bundle must sandbox XDG_CONFIG_HOME: " << path.toStdString();
    const auto writeSwitch = [&](const char *json) {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(json);
    };
    writeSwitch(R"({"claude.mcp_redact_secrets":false})");
    EXPECT_FALSE(rcdetail::rcRedactSecrets());
    EXPECT_FALSE(rcdetail::rcRedactSecrets()) << "unchanged file, same answer";
    writeSwitch(R"({"claude.mcp_redact_secrets":true})");
    EXPECT_TRUE(rcdetail::rcRedactSecrets()) << "an edit reaches the next read";
    QFile::remove(path);
    EXPECT_TRUE(rcdetail::rcRedactSecrets()) << "no config file: the default, on";
}

// INV-3 + INV-4
TEST(McpSecretRedaction, Inv3EveryVerbRedacts) {
    const std::string getText = verbBody("cmdGetText");
    ASSERT_FALSE(getText.empty());
    EXPECT_TRUE(ants_test::contains(getText, kSwitch));
    EXPECT_TRUE(before(getText, "redactForClaude(", "trimScrollbackForGetText("));
    EXPECT_TRUE(ants_test::contains(getText, "out[\"redacted\"]"));

    for (const char *verb : {"cmdRecentErrors", "cmdLastSelection"}) {
        const std::string body = verbBody(verb);
        EXPECT_FALSE(body.empty()) << verb;
        if (body.empty()) continue;
        EXPECT_TRUE(ants_test::contains(body, kSwitch)) << verb;
        EXPECT_TRUE(ants_test::contains(body, "redactForClaude(")) << verb;
        EXPECT_TRUE(ants_test::contains(body, "\"redacted\"")) << verb;
    }

    // ANTS-7332 — get_scrollback reads the switch from the window's config,
    // which reloads when config.json changes, and scrollbackreply::build
    // redacts; mcp_get_scrollback_cap INV-3 holds the order against the trim.
    const std::string sb = ants_test::scrollbackProviderBody();
    ASSERT_FALSE(sb.empty());
    EXPECT_TRUE(ants_test::contains(sb, "read.redact = " + std::string(kWindowSwitch)));
    const QString raw = QStringLiteral("export GH=") + token() + QStringLiteral("\n");
    scrollbackreply::Read r;
    r.text = raw;
    EXPECT_EQ(scrollbackreply::build(r),
              QStringLiteral("<redacted 1 secrets>\nexport GH=[REDACTED:github_pat]\n"));
    r.redact = false;
    EXPECT_EQ(scrollbackreply::build(r), raw);
    r.redact = true;
    r.envelope = true;
    const QJsonObject env =
        QJsonDocument::fromJson(scrollbackreply::build(r).toUtf8()).object();
    EXPECT_EQ(env.value(QStringLiteral("redacted")).toInt(), 1);

    // ANTS-6375 — get_last_command redacts before building either mode,
    // and reads the output nowhere else.
    const std::string lc =
        ants_test::providerMethodBody("get_last_command", "mcpGetLastCommand");
    ASSERT_FALSE(lc.empty());
    EXPECT_TRUE(ants_test::contains(lc, kWindowSwitch));
    EXPECT_TRUE(before(lc, "redactForClaude(", "output.split("));
    EXPECT_TRUE(before(lc, "redactForClaude(", "info[\"output\"]"));
    EXPECT_TRUE(ants_test::contains(lc, "info[\"redacted\"]"));
    EXPECT_TRUE(ants_test::contains(lc, "addInjectionWarning(info"));
}

// ANTS-7246 — a D with no exit code leaves the grid's code at 0 and marks it
// unknown (ANTS-7083), so get_last_command reports null, not success.
TEST(McpSecretRedaction, Ants7246UnknownExitCodeIsNull) {
    const std::string lc =
        ants_test::providerMethodBody("get_last_command", "mcpGetLastCommand");
    ASSERT_FALSE(lc.empty());
    EXPECT_TRUE(ants_test::contains(lc, "lastExitCodeKnown()"));
    EXPECT_TRUE(ants_test::contains(lc, "QJsonValue::Null"));
}

// ANTS-5098 — last_selection had no size cap. It now goes through get_text's
// trim, after redaction, so the cap bounds what is sent and never cuts a
// secret in half; it takes max_bytes and reports truncated as get_text does.
TEST(McpSecretRedaction, Ants5098LastSelectionTrimsAfterRedacting) {
    const std::string body = verbBody("cmdLastSelection");
    ASSERT_FALSE(body.empty());
    EXPECT_TRUE(before(body, "redactForClaude(", "trimScrollbackForGetText("));
    EXPECT_TRUE(ants_test::contains(body, "\"max_bytes\""));
    EXPECT_TRUE(ants_test::contains(body, "\"truncated\""));
}

// ANTS-5623 — the cap now applies where the selection is BUILT, on the GUI
// thread: assembly runs from the last line backwards and stops once the cap
// is held, so a selection over the whole scrollback builds a few lines.
TEST(McpSecretRedaction, Ants5623SelectionBuildStopsAtCap) {
    constexpr int kLines = 1000000;
    int built = 0;
    const auto tail = assembleSelectionTail(0, kLines - 1, [&](int gl) {
        ++built;
        return QStringLiteral("line %1").arg(gl);
    }, 100);
    EXPECT_LT(built, 50);
    EXPECT_GE(tail.text.size(), 100);
    EXPECT_TRUE(tail.text.endsWith(QStringLiteral("\nline 999999")))
        << tail.text.right(40).toStdString();
    EXPECT_EQ(tail.linesSkipped, kLines - built);

    // Uncapped, the join is the one selectedText() always produced.
    const auto all = assembleSelectionTail(0, 2, [](int gl) {
        return QString::number(gl);
    }, -1);
    EXPECT_EQ(all.text, QStringLiteral("0\n1\n2"));
    EXPECT_EQ(all.linesSkipped, 0);

    // The widget builds through it, and last_selection passes its cap.
    const std::string tw = ants_test::stripComments(
        ants_test::slurpFile(ANTS_SOURCE_DIR "/src/terminalwidget.cpp"));
    EXPECT_TRUE(ants_test::contains(between(tw, "QString TerminalWidget::selectedText(qsizetype",
                            "\n}\n"),
                    "assembleSelectionTail("));
    const std::string body = verbBody("cmdLastSelection");
    EXPECT_TRUE(ants_test::contains(body, "->selectedText(cap, &selLinesSkipped,"));
}

// ANTS-5623 — a cap that cuts a private key between its BEGIN and END lines
// leaves an END with no BEGIN, which scrub() cannot match. The cut head is
// redacted through that END line, so no key line is sent.
TEST(McpSecretRedaction, Ants5623CutPrivateKeyIsRedacted) {
    // The markers are joined at run time so the source holds no key shape
    // for the pre-push secret scan to flag; the body is filler.
    const QString kind = QStringLiteral("RSA PRIVATE") + QStringLiteral(" KEY-----");
    QStringList sel{QStringLiteral("$ cat id_rsa"), QStringLiteral("-----BEGIN ") + kind};
    for (int i = 0; i < 40; ++i)
        sel << QString(64, QLatin1Char('A' + i % 26));
    sel << QStringLiteral("-----END ") + kind << QStringLiteral("$ ls");
    const auto tail = assembleSelectionTail(0, int(sel.size()) - 1,
        [&](int gl) { return sel.at(gl); }, 1000);
    ASSERT_GT(tail.linesSkipped, 2) << "the cut must fall inside the key";

    QString text = tail.text;
    EXPECT_EQ(SecretRedact::scrubCutPemHead(text), 1);
    EXPECT_EQ(text, QStringLiteral("[REDACTED:private_key]\n$ ls"));

    // A whole block is left to scrub(), and text with no END is untouched.
    QString whole = sel.join(QLatin1Char('\n'));
    const QString wholeBefore = whole;
    EXPECT_EQ(SecretRedact::scrubCutPemHead(whole), 0);
    EXPECT_EQ(whole, wholeBefore);
    QString plain = QStringLiteral("abc\ndef");
    EXPECT_EQ(SecretRedact::scrubCutPemHead(plain), 0);
    EXPECT_EQ(plain, QStringLiteral("abc\ndef"));

    // ANTS-8064 — every read of the terminal is such a window.
    const auto clean = RemoteControl::redactForClaude(tail.text, true);
    EXPECT_EQ(clean.text, QStringLiteral("[REDACTED:private_key]\n$ ls"));
    EXPECT_EQ(clean.redacted, 1);
    EXPECT_EQ(RemoteControl::redactForClaude(tail.text, false).text, tail.text);
}

// INV-5
TEST(McpSecretRedaction, Inv5SecretFileNames) {
    for (const char *p : {".env", "/proj/.env.local", "/etc/ssl/server.pem",
                          "/home/u/.ssh/id_ed25519", "id_rsa.pub"})
        EXPECT_TRUE(ClaudeIntegration::isSecretFileName(QString::fromUtf8(p))) << p;
    for (const char *p : {"README.md", "/proj/src/environment.ts", "/proj/id.txt",
                          "/srv/.env/notes.txt", "/proj/pem.cpp", ""})
        EXPECT_FALSE(ClaudeIntegration::isSecretFileName(QString::fromUtf8(p))) << p;
}

// INV-6
TEST(McpSecretRedaction, Inv6ReadOfSecretFileWarns) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString session = QStringLiteral("aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa");
    const QString secret = QStringLiteral("/proj/.env");
    ClaudeIntegration ci;
    // A focused tab, so the hook passes its session gate.
    ci.setTranscriptPathForTest(tmp.path() + QLatin1Char('/') + session +
                                QStringLiteral(".jsonl"));
    QSignalSpy spy(&ci, &ClaudeIntegration::sensitiveFileRead);

    const QJsonObject postRead{
        {"hook_event_name", "PostToolUse"}, {"session_id", session},
        {"tool_name", "Read"}, {"tool_input", QJsonObject{{"file_path", secret}}}};
    ci.processHookEventForTest(postRead);
    ci.processHookEventForTest(postRead);
    ASSERT_EQ(spy.count(), 2) << "each hook-reported read warns, a second one too";
    EXPECT_EQ(spy.at(0).at(0).toString(), secret);

    // ANTS-6626 — a transcript re-parse sees that read's tool_use again on
    // every write, so it never warns.
    const QString transcript = tmp.path() + QStringLiteral("/read.jsonl");
    QFile f(transcript);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(R"({"type":"assistant","message":{"stop_reason":"tool_use","content":)"
            R"([{"type":"tool_use","name":"Read","input":{"file_path":"/proj/.env"}}]}})" "\n");
    f.close();
    ci.parseTranscriptForState(transcript);
    ci.parseTranscriptForState(transcript);
    EXPECT_EQ(spy.count(), 2) << "a transcript re-parse warned about a read already reported";

    const std::string sw = ants_test::slurpClaudeStatusWidgets();
    EXPECT_TRUE(ants_test::contains(sw, "&ClaudeIntegration::sensitiveFileRead"));
}

// INV-3a (ANTS-8051) — a token that wraps onto the next row reaches the
// redaction rules in one piece, by every route text takes to Claude.
TEST(McpSecretRedaction, Ants8051WrappedSecretIsReadWhole) {
    TerminalWidget w;
    w.resize(640, 240);
    TerminalGrid &grid = *w.grid();
    grid.resize(6, 30);
    grid.setOsc133KeyForTest(QByteArray());   // whatever the host has
    VtParser parser([&grid](const VtAction &a) { grid.processAction(a); });
    const QString token = QStringLiteral("gh") + QStringLiteral("p_")
        + QStringLiteral("0123456789abcdefghijklmnopqrstuvwxyz");
    const std::string out = "\x1b]133;A\x07$ \x1b]133;B\x07x\r\n\x1b]133;C\x07token is: "
        + token.toStdString() + " end\r\n";
    parser.feed(out.data(), static_cast<int>(out.size()));

    const auto at = [&w](QEvent::Type type, QPointF pos, Qt::MouseButton button) {
        QMouseEvent ev(type, pos, w.mapToGlobal(pos), button, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&w, &ev);
    };
    at(QEvent::MouseButtonPress, {2, 2}, Qt::LeftButton);
    at(QEvent::MouseMove, {639, 239}, Qt::NoButton);

    int skipped = 0;
    for (const QString &text : {w.recentLogicalOutput(5), w.lastCommandOutput(),
                                w.selectedText(-1, &skipped, true)}) {
        EXPECT_TRUE(text.contains(token)) << text.toStdString();
        const auto clean = RemoteControl::redactForClaude(text, true);
        EXPECT_EQ(clean.redacted, 1);
        EXPECT_FALSE(clean.text.contains(token.right(6))) << clean.text.toStdString();
    }
    EXPECT_FALSE(w.selectedText().contains(token)) << "copying still gives one line per row";

    // Cut inside the token: its last part goes too, as no rule could match it.
    const QString tail = w.selectedText(8, &skipped, true);
    ASSERT_GT(skipped, 0);
    EXPECT_FALSE(tail.contains(token.right(6))) << tail.toStdString();
    EXPECT_TRUE(tail.contains(QStringLiteral("end"))) << tail.toStdString();

    EXPECT_TRUE(ants_test::contains(verbBody("cmdGetText"), "recentLogicalOutput("));
    // verbBody() turns the argument's name comment into a space.
    EXPECT_TRUE(ants_test::contains(verbBody("cmdLastSelection"),
                    "selectedText(cap, &selLinesSkipped,  true)"));
}
