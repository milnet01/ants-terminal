// AI context redaction — OWASP LLM06. See spec.md.
//
// Behavioral corpus drives SecretRedact::scrub through the 14 secret
// shapes listed in the spec plus 6 negative controls. Source-grep
// invariants (INV-7) assert AiDialog::sendRequest wires scrub() to
// both m_terminalContext and the userMessage.

#include "../../_support/expect.h"
#include "secretredact.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <QElapsedTimer>
#include <QString>

#include <cstdio>
#include <string>

#ifndef SRC_AIDIALOG_CPP_PATH
#error "SRC_AIDIALOG_CPP_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

const char *g_currentCase = "<unset>";

void fail(const char *msg)
{
    expect(false, g_currentCase, msg);
}

// Assert that `out` does NOT contain the raw secret substring and DOES
// contain a [REDACTED:<expectedKind>] label. Used for positive cases.
void expectRedacted(const QString &out, const QString &rawSecret, const QString &expectedKind)
{
    if (rawSecret.isEmpty()) {
        fail("test bug: rawSecret is empty — specify the actual secret substring");
        return;
    }
    if (out.contains(rawSecret)) {
        std::fprintf(stderr, "  output still contains raw secret: %s\n",
                     rawSecret.toLocal8Bit().constData());
        std::fprintf(stderr, "  full output: %s\n", out.toLocal8Bit().constData());
        fail("raw secret survived scrub() — leak");
    }
    const QString expectedLabel = QStringLiteral("[REDACTED:") + expectedKind + QLatin1Char(']');
    if (!out.contains(expectedLabel)) {
        std::fprintf(stderr, "  expected label: %s\n",
                     expectedLabel.toLocal8Bit().constData());
        std::fprintf(stderr, "  got: %s\n", out.toLocal8Bit().constData());
        fail("missing or mislabeled [REDACTED:*] token");
    }
}

// Positive case: surrounding text must survive. Caller provides the
// portions that should appear verbatim.
void expectSurvives(const QString &out, const QString &expectedFragment)
{
    if (expectedFragment.isEmpty()) return;
    if (!out.contains(expectedFragment)) {
        std::fprintf(stderr, "  missing surrounding fragment: %s\n",
                     expectedFragment.toLocal8Bit().constData());
        std::fprintf(stderr, "  full output: %s\n", out.toLocal8Bit().constData());
        fail("surrounding text was eaten by scrub()");
    }
}


} // namespace

TEST(AiContextRedaction, Main) {
    expect_reset();

    // ─────────────────────────────────────────────────────────────
    // INV-1: SecretRedact::scrub exists with the documented signature.
    // (Compile-time check — if this file builds, the signature matches.)
    // ─────────────────────────────────────────────────────────────

    // ─────────────────────────────────────────────────────────────
    // INV-2, INV-3, INV-6: the 14 secret shapes redact with the correct
    // <kind> label. Each line is a plausible terminal-output context.
    // ─────────────────────────────────────────────────────────────

    struct PositiveCase {
        const char *label{};
        QString input;
        QString rawSecret;
        QString expectedKind;
        QString expectedFragment; // text that must survive
    };

    // Anthropic: sk-ant- + 90+ chars from [A-Za-z0-9_-]. Payload built
    // explicitly so a later reader can count on sight.
    const QString antPayload90 = QStringLiteral(
        "abcdefghijklmnopqrstuvwxyz") +   // 26
        QStringLiteral("0123456789") +    // 10 → 36
        QStringLiteral("ABCDEFGHIJKLMNOPQRSTUVWXYZ") + // 26 → 62
        QStringLiteral("-_") +            //  2 → 64
        QStringLiteral("abcdefghijklmnopqrstuvwxyz"); // 26 → 90
    const QString antKey = QStringLiteral("sk-ant-") + antPayload90;
    // OpenAI project: sk-proj- + 80+ chars.
    const QString openaiProjPayload80 = QStringLiteral(
        "abcdefghijklmnopqrstuvwxyz") +   // 26
        QStringLiteral("0123456789") +    // 10 → 36
        QStringLiteral("ABCDEFGHIJKLMNOPQRSTUVWXYZ") + // 26 → 62
        QStringLiteral("-_") +            //  2 → 64
        QStringLiteral("abcdefghijklmnop"); // 16 → 80
    const QString openaiProjKey = QStringLiteral("sk-proj-") + openaiProjPayload80;
    // ANTS-5104 — service-account and admin keys share the project body.
    const QString openaiSvcKey   = QStringLiteral("sk-svcacct-") + openaiProjPayload80;
    const QString openaiAdminKey = QStringLiteral("sk-admin-") + openaiProjPayload80;
    // 48-char payload for legacy OpenAI.
    const QString openaiLegacyKey = QStringLiteral("sk-") +
        QStringLiteral("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUV"); // 48 chars
    // Classic GitHub PAT: ghp_ + exactly 36 alphanum. Same length for
    // gho_ and ghs_ variants — the token format is documented by GitHub.
    const QString ghPayload36 = QStringLiteral(
        "abcdefghijklmnopqrstuvwxyz0123456789"); // 26 + 10 = 36
    const QString ghPat   = QStringLiteral("ghp_") + ghPayload36;
    const QString ghOAuth = QStringLiteral("gho_") + ghPayload36;
    const QString ghApp   = QStringLiteral("ghs_") + ghPayload36;
    // Fine-grained: github_pat_ + 82 chars from [A-Za-z0-9_].
    const QString ghFine = QStringLiteral("github_pat_") +
        QStringLiteral("abcdefghijklmnopqrstuvwxyz0123456789") + // 36
        QStringLiteral("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") + // 36 → 72
        QStringLiteral("_abcdefghi"); // 10 → total 82
    // Slack token (xoxb-…). Prefix split across QStringLiteral chunks
    // so static secret scanners (GitHub push protection, trufflehog
    // pre-commit) don't flag the source file — the runtime-concatenated
    // string still exercises the regex identically.
    const QString slackTok = QStringLiteral("xox") + QStringLiteral("b-") +
                             QStringLiteral("1234567890-abcdefghij");
    // Stripe live secret key. Same split rationale as above.
    const QString stripeKey = QStringLiteral("sk_") + QStringLiteral("live_") +
                              QStringLiteral("abcdefghij0123456789ABCD");
    // JWT: header.payload.signature.
    const QString jwt = QStringLiteral(
        "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9."
        "eyJzdWIiOiIxMjM0NTY3ODkwIiwibmFtZSI6IkpvaG4ifQ."
        "SflKxwRJSMeKKF2QT4fwpMeJf36POk6yJV_adQssw5c");

    std::vector<PositiveCase> positives = {
        { "AWS_AKIA",
          QStringLiteral("export AWS_ACCESS_KEY_ID=AKIAIOSFODNN7EXAMPLE"),
          QStringLiteral("AKIAIOSFODNN7EXAMPLE"),
          QStringLiteral("aws_access_key"),
          QStringLiteral("export AWS_ACCESS_KEY_ID=") },
        { "AWS_ASIA_STS",
          QStringLiteral("ASIAQGB5QRX42EXAMPLE"),
          QStringLiteral("ASIAQGB5QRX42EXAMPLE"),
          QStringLiteral("aws_access_key"),
          QStringLiteral("") },
        { "GitHub_PAT_classic",
          QStringLiteral("git clone https://") + ghPat + QStringLiteral("@github.com/me/repo.git"),
          ghPat,
          QStringLiteral("github_pat"),
          QStringLiteral("git clone https://") },
        { "GitHub_OAuth",
          QStringLiteral("Authorization: token ") + ghOAuth,
          ghOAuth,
          QStringLiteral("github_oauth"),
          QStringLiteral("Authorization: ") },
        { "GitHub_App",
          QStringLiteral("env GHS=") + ghApp + QStringLiteral(" run"),
          ghApp,
          QStringLiteral("github_app"),
          QStringLiteral("env GHS=") },
        { "GitHub_fine_grained_PAT",
          QStringLiteral("export GH_TOKEN=") + ghFine,
          ghFine,
          QStringLiteral("github_fine_grained_pat"),
          QStringLiteral("export GH_TOKEN=") },
        { "Anthropic",
          QStringLiteral("ANTHROPIC_API_KEY=") + antKey,
          antKey,
          QStringLiteral("anthropic"),
          QStringLiteral("ANTHROPIC_API_KEY=") },
        { "OpenAI_project",
          QStringLiteral("OPENAI_API_KEY=") + openaiProjKey,
          openaiProjKey,
          QStringLiteral("openai_project"),
          QStringLiteral("OPENAI_API_KEY=") },
        { "OpenAI_service_account",
          QStringLiteral("OPENAI_API_KEY=") + openaiSvcKey,
          openaiSvcKey,
          QStringLiteral("openai_service_account"),
          QStringLiteral("OPENAI_API_KEY=") },
        { "OpenAI_admin",
          QStringLiteral("OPENAI_ADMIN_KEY=") + openaiAdminKey,
          openaiAdminKey,
          QStringLiteral("openai_admin"),
          QStringLiteral("OPENAI_ADMIN_KEY=") },
        { "OpenAI_legacy",
          openaiLegacyKey,
          openaiLegacyKey,
          QStringLiteral("openai"),
          QStringLiteral("") },
        { "Slack_xoxb",
          QStringLiteral("curl -X POST ... ") + slackTok,
          slackTok,
          QStringLiteral("slack"),
          QStringLiteral("curl -X POST ... ") },
        { "Stripe_live",
          QStringLiteral("STRIPE=") + stripeKey,
          stripeKey,
          QStringLiteral("stripe"),
          QStringLiteral("STRIPE=") },
        { "JWT",
          QStringLiteral("cookie: session=") + jwt + QStringLiteral("; Path=/"),
          jwt,
          QStringLiteral("jwt"),
          QStringLiteral("cookie: session=") },
        { "Bearer_header",
          QStringLiteral("curl -H \"Authorization: Bearer abc123def456ghi789jklmnop\""),
          QStringLiteral("abc123def456ghi789jklmnop"),
          QStringLiteral("bearer"),
          QStringLiteral("Authorization: ") },
        { "Generic_secret_assignment",
          QStringLiteral("password = \"hunter2longenough\""),
          QStringLiteral("hunter2longenough"),
          QStringLiteral("generic_secret"),
          QStringLiteral("password = ") },
        { "Generic_api_key_colon",
          QStringLiteral("api_key: sneakyvalue123"),
          QStringLiteral("sneakyvalue123"),
          QStringLiteral("generic_secret"),
          QStringLiteral("api_key:") },
        // ANTS-8052 — a keyword that goes on before the separator.
        { "Aws_secret_access_key",
          QStringLiteral("AWS_SECRET_ACCESS_KEY=") + QString(40, QLatin1Char('q')),
          QString(40, QLatin1Char('q')),
          QStringLiteral("generic_secret"),
          QStringLiteral("AWS_SECRET_ACCESS_KEY=") },
        { "Secret_key_base",
          QStringLiteral("SECRET_KEY_BASE: sneakyvalue123"),
          QStringLiteral("sneakyvalue123"),
          QStringLiteral("generic_secret"),
          QStringLiteral("SECRET_KEY_BASE:") },
        { "Password_with_punctuation_quoted",
          QStringLiteral("{\"password\": \"P@ss,w(0)rd!23\"}"),
          QStringLiteral("P@ss,w(0)rd!23"),
          QStringLiteral("generic_secret"),
          QStringLiteral("{\"password\": \"") },
        { "Password_with_punctuation_env",
          QStringLiteral("DB_PASSWORD=P@ss#word!1 next"),
          QStringLiteral("P@ss#word!1"),
          QStringLiteral("generic_secret"),
          QStringLiteral(" next") },
        { "Google_key_ending_in_a_dash",
          QStringLiteral("key AIza") + QString(34, QLatin1Char('b')) + QStringLiteral("-\n"),
          QStringLiteral("AIza") + QString(34, QLatin1Char('b')) + QStringLiteral("-"),
          QStringLiteral("google_api_key"),
          QStringLiteral("key ") },
        { "Private_key_cut_before_its_end",
          QStringLiteral("$ head -4 id_rsa\n"
                         "-----BEGIN RSA PRIVATE KEY-----\n"
                         "Proc-Type: 4,ENCRYPTED\n\n"
                         "MIIEpAIBAAKCAQEAxyzABCdef123/4567890\n"
                         "KEYMATERIALFOLLOWSFORALINE+/12345678\n"
                         "$ ls"),
          QStringLiteral("KEYMATERIALFOLLOWSFORALINE+/12345678"),
          QStringLiteral("private_key"),
          QStringLiteral("$ ls") },
        // One broken character used to switch every rule off.
        { "Token_after_a_lone_surrogate",
          QString(QChar(0xD800)) + QStringLiteral(" api_key: sneakyvalue123"),
          QStringLiteral("sneakyvalue123"),
          QStringLiteral("generic_secret"),
          QStringLiteral("api_key:") },
        // ANTS-6638 — the quote closing a JSON key used to stop the match.
        { "Generic_secret_json",
          QStringLiteral("{\"password\": \"hunter22xyzlong\"}"),
          QStringLiteral("hunter22xyzlong"),
          QStringLiteral("generic_secret"),
          QStringLiteral("{\"password\": \"") },
        { "Basic_header",
          QStringLiteral("curl -H \"Authorization: Basic dXNlcjpwYXNzd29yZDEyMw==\""),
          QStringLiteral("dXNlcjpwYXNzd29yZDEyMw"),
          QStringLiteral("basic_auth"),
          QStringLiteral("Authorization: ") },
        { "URL_credentials",
          QStringLiteral("git clone https://alice:s3cr3tpassw0rd@example.com/repo.git"),
          QStringLiteral("s3cr3tpassw0rd"),
          QStringLiteral("url_credentials"),
          QStringLiteral("@example.com/repo.git") },
        // ANTS-8140 — an @ in the user name or the password, the separators
        // := and =>, escaped quotes, and names ending in _PASS or _PWD.
        { "URL_user_with_at",
          QStringLiteral("smtp://me@example.com:hunter22xyzlong@smtp.example.com"),
          QStringLiteral("hunter22xyzlong"),
          QStringLiteral("url_credentials"),
          QStringLiteral("smtp://me@example.com:") },
        { "URL_password_with_at",
          QStringLiteral("postgres://user:p@hunter22xyzlong@host/db"),
          QStringLiteral("hunter22xyzlong"),
          QStringLiteral("url_credentials"),
          QStringLiteral("@host/db") },
        { "Generic_secret_walrus",
          QStringLiteral("token := \"hunter22xyzlong\""),
          QStringLiteral("hunter22xyzlong"),
          QStringLiteral("generic_secret"),
          QStringLiteral("token := \"") },
        { "Generic_secret_arrow",
          QStringLiteral("\"api_key\" => \"hunter22xyzlong\""),
          QStringLiteral("hunter22xyzlong"),
          QStringLiteral("generic_secret"),
          QStringLiteral("\"api_key\" => \"") },
        { "Generic_secret_json_in_a_string",
          QStringLiteral("\"{\\\"token\\\": \\\"hunter22xyzlong\\\"}\""),
          QStringLiteral("hunter22xyzlong"),
          QStringLiteral("generic_secret"),
          QStringLiteral("\\\"}\"") },
        { "Generic_secret_escaped_quote_inside",
          QStringLiteral("{\"password\": \"a\\\"hunter22xyzlong\", \"port\": 1}"),
          QStringLiteral("hunter22xyzlong"),
          QStringLiteral("generic_secret"),
          QStringLiteral("\", \"port\": 1}") },
        { "Generic_secret_numbered_token",
          QStringLiteral("API_TOKEN=12|hunter22xyzlong"),
          QStringLiteral("hunter22xyzlong"),
          QStringLiteral("generic_secret"),
          QStringLiteral("API_TOKEN=") },
        { "Generic_secret_pwd_suffix",
          QStringLiteral("DB_PWD=hunter22xyzlong"),
          QStringLiteral("hunter22xyzlong"),
          QStringLiteral("generic_secret"),
          QStringLiteral("DB_PWD=") },
        { "Generic_secret_pass_suffix",
          QStringLiteral("SMTP_PASS=hunter22xyzlong"),
          QStringLiteral("hunter22xyzlong"),
          QStringLiteral("generic_secret"),
          QStringLiteral("SMTP_PASS=") },
        { "Bearer_keeps_the_text_after_it",
          QStringLiteral("{\"auth\":\"Bearer hunter22xyzlonghunter22\",\"next\":\"kept\"}"),
          QStringLiteral("hunter22xyzlonghunter22"),
          QStringLiteral("bearer"),
          QStringLiteral("\",\"next\":\"kept\"}") },
        { "PEM_private_key_multiline",
          QStringLiteral("$ cat ~/.ssh/id_rsa\n"
                         "-----BEGIN RSA PRIVATE KEY-----\n"
                         "MIIEpAIBAAKCAQEAxyzABCdef123/4567890\n"
                         "KEYMATERIALFOLLOWS==\n"
                         "-----END RSA PRIVATE KEY-----\n"
                         "$ "),
          QStringLiteral("KEYMATERIALFOLLOWS=="),
          QStringLiteral("private_key"),
          QStringLiteral("$ cat ~/.ssh/id_rsa") },
    };

    for (const auto &pc : positives) {
        g_currentCase = pc.label;
        const auto r = SecretRedact::scrub(pc.input);
        if (r.redactedCount < 1) {
            fail("redactedCount must be >= 1 for a positive case (INV-4)");
        }
        expectRedacted(r.text, pc.rawSecret, pc.expectedKind);
        expectSurvives(r.text, pc.expectedFragment);

        // INV-6: one marker replaces the whole block, BEGIN/END included,
        // and the lines around it stay.
        if (QLatin1String(pc.label) == QLatin1String("PEM_private_key_multiline")
            && r.text != QStringLiteral("$ cat ~/.ssh/id_rsa\n"
                                        "[REDACTED:private_key]\n"
                                        "$ ")) {
            fail("INV-6: PEM block must become one marker with the lines around it kept");
        }
    }

    // ─────────────────────────────────────────────────────────────
    // INV-5: negative controls pass through unchanged and report
    // redactedCount == 0.
    // ─────────────────────────────────────────────────────────────

    struct NegativeCase {
        const char *label{};
        QString input;
    };

    std::vector<NegativeCase> negatives = {
        { "empty",                   QStringLiteral("") },
        { "plain_ls",                QStringLiteral("ls -la /etc") },
        { "url_no_creds",            QStringLiteral("https://github.com/user/repo.git") },
        { "uuid",                    QStringLiteral("550e8400-e29b-41d4-a716-446655440000") },
        { "commit_sha_40hex",        QStringLiteral("a1b2c3d4e5f6789012345678901234567890abcd") },
        { "prose_about_tokens",      QStringLiteral("please set your api token in the config") },
        { "password_is_a_variable",  QStringLiteral("PASSWORD=$DB_PASSWORD_FILE password: \"${DB_PASSWORD}\"") },
        { "password_is_a_template",  QStringLiteral("password: \"{{vault.db.password}}\" token=<your-token>") },
        { "key_marker_alone",        QStringLiteral("grep -- '-----BEGIN RSA PRIVATE KEY-----' src\n") },
        { "prose_basic_auth",        QStringLiteral("use Basic authentication for the proxy") },
        { "url_with_port",           QStringLiteral("http://localhost:8080/path?q=1") },
        { "url_with_port_then_mail", QStringLiteral("{\"api\":\"http://localhost:3000\",\"contact\":\"dev@example.com\"}") },
        { "shell_folder",            QStringLiteral("PWD=/home/sam/stargazer") },
    };

    for (const auto &nc : negatives) {
        g_currentCase = nc.label;
        const auto r = SecretRedact::scrub(nc.input);
        if (r.redactedCount != 0) {
            std::fprintf(stderr, "  redactedCount = %d (expected 0)\n", r.redactedCount);
            std::fprintf(stderr, "  output: %s\n", r.text.toLocal8Bit().constData());
            fail("INV-5: negative control should not redact anything");
        }
        if (r.text != nc.input) {
            std::fprintf(stderr, "  output differs from input\n");
            std::fprintf(stderr, "  input : %s\n", nc.input.toLocal8Bit().constData());
            std::fprintf(stderr, "  output: %s\n", r.text.toLocal8Bit().constData());
            fail("INV-5: negative control output MUST equal input byte-for-byte");
        }
    }

    // ─────────────────────────────────────────────────────────────
    // INV-4: cumulative count across multiple secrets.
    // ─────────────────────────────────────────────────────────────
    {
        g_currentCase = "cumulative_count";
        const QString combined =
            QStringLiteral("line1 ") + ghPat + QLatin1Char('\n') +
            QStringLiteral("line2 ") + jwt + QLatin1Char('\n') +
            QStringLiteral("line3 AKIAIOSFODNN7EXAMPLE\n");
        const auto r = SecretRedact::scrub(combined);
        if (r.redactedCount != 3) {
            std::fprintf(stderr, "  redactedCount = %d (expected 3)\n", r.redactedCount);
            std::fprintf(stderr, "  output: %s\n", r.text.toLocal8Bit().constData());
            fail("INV-4: three distinct secrets must count as three redactions");
        }
    }

    // ─────────────────────────────────────────────────────────────
    // INV-3 precedence: sk-ant-… must be labeled "anthropic", not
    // mislabeled as legacy "openai".
    // ─────────────────────────────────────────────────────────────
    {
        g_currentCase = "precedence_sk_ant_vs_sk";
        const auto r = SecretRedact::scrub(antKey);
        if (!r.text.contains(QStringLiteral("[REDACTED:anthropic]"))) {
            std::fprintf(stderr, "  got: %s\n", r.text.toLocal8Bit().constData());
            fail("INV-3: sk-ant-… must be labeled anthropic, not openai — "
                 "priority ordering in rules() is wrong");
        }
        if (r.text.contains(QStringLiteral("[REDACTED:openai]"))) {
            fail("INV-3: sk-ant-… incorrectly produced an openai label — "
                 "legacy sk- pattern stole the match");
        }
    }

    // ─────────────────────────────────────────────────────────────
    // INV-7: AiDialog::sendRequest wires SecretRedact::scrub to both
    // inbound strings before either reaches the JSON body.
    // ─────────────────────────────────────────────────────────────

    {
        g_currentCase = "sendRequest_wires_scrub";
        const std::string src = ants_test::slurpFile(SRC_AIDIALOG_CPP_PATH);
        const std::string marker = "AiDialog::sendRequest";
        const auto pos = src.find(marker);
        if (pos == std::string::npos) {
            fail("INV-7a: AiDialog::sendRequest definition not found in source");
        } else {
            // The whole function body, not a byte window that a growing
            // body slides past (ANTS-5105).
            const std::string body = ants_test::slurpFunctionBody(
                src, "void AiDialog::sendRequest(const QString &userMessage)");
            const std::string needleCtx  = "SecretRedact::scrub(context)";
            const std::string needleUser = "SecretRedact::scrub(userMessage)";
            if (body.find(needleCtx) == std::string::npos ||
                body.find("QString context = m_terminalContext;") == std::string::npos ||
                body.find("scrubCutPemHead(context)") == std::string::npos) {
                fail("INV-7b: sendRequest must scrub a copy of m_terminalContext, cut key first — "
                     "without it the scrollback is shipped verbatim (OWASP LLM06)");
            }
            if (body.find(needleUser) == std::string::npos) {
                fail("INV-7c: sendRequest must call SecretRedact::scrub(userMessage) — "
                     "pasted secrets in the question itself are equally exposed");
            }
            // The scrubbed values must actually feed the JSON body (as
            // opposed to being computed and discarded).
            if (body.find(".arg(scrubbedContext.text)") == std::string::npos) {
                fail("INV-7d: scrubbedContext.text must feed the systemMsg content (.arg(...))"
                     " — the scrubbed value must actually reach the wire");
            }
            if (body.find("scrubbedUser.text") == std::string::npos) {
                fail("INV-7e: scrubbedUser.text must populate userMsg[\"content\"] — "
                     "a dangling scrub call with no consumer is a silent regression");
            }
            // The raw values must not also reach the request.
            const std::string code = ants_test::stripComments(body);
            for (const char *raw : {".arg(m_terminalContext)", "userPrompt = userMessage",
                                    "[\"content\"] = userMessage", "+ userMessage",
                                    "+ m_terminalContext"}) {
                if (code.find(raw) != std::string::npos) {
                    std::fprintf(stderr, "  raw use: %s\n", raw);
                    fail("INV-7f: sendRequest must not put an unscrubbed value on the wire");
                }
            }
        }
    }

    // ─────────────────────────────────────────────────────────────
    // INV-8: on positive redactedCount the user is informed.
    // Heuristic: sendRequest body contains an appendMessage("System", …)
    // gated on a redactedCount-sourced condition.
    // ─────────────────────────────────────────────────────────────

    {
        g_currentCase = "user_informed_on_redaction";
        const std::string src = ants_test::slurpFile(SRC_AIDIALOG_CPP_PATH);
        const auto pos = src.find("AiDialog::sendRequest");
        if (pos != std::string::npos) {
            const std::string body = ants_test::slurpFunctionBody(
                src, "void AiDialog::sendRequest(const QString &userMessage)");
            // The notice must sit inside the count's own block.
            const std::string code = ants_test::stripComments(body);
            std::string gate = ants_test::slurpFunctionBody(code, "if (totalRedacted > 0)");
            if (gate.empty())
                gate = ants_test::slurpFunctionBody(code, "redactedCount > 0)");
            const bool hasAppendSystem = gate.find("appendMessage(QStringLiteral(\"System\")") != std::string::npos
                                      || gate.find("appendMessage(\"System\"") != std::string::npos;
            const bool gatedOnCount = !gate.empty();
            if (!hasAppendSystem) {
                fail("INV-8a: sendRequest should call appendMessage(\"System\", …) to surface "
                     "redactions — silent redaction is worse than visible redaction");
            }
            if (!gatedOnCount) {
                fail("INV-8b: the user-notice appendMessage must be gated on a redactedCount "
                     "(>0) check — unconditional notices spam every request");
            }
        }
    }

    // ─────────────────────────────────────────────────────────────
    // INV-9: the "You:" line in the chat shows what the user typed; only
    // the request is redacted.
    // ─────────────────────────────────────────────────────────────
    {
        g_currentCase = "chat_history_shows_typed_text";
        const std::string src = ants_test::stripComments(
            ants_test::slurpFile(SRC_AIDIALOG_CPP_PATH));
        const std::string append =
            ants_test::slurpFunctionBody(src, "void AiDialog::appendMessage(");
        if (src.find("appendMessage(\"You\", text);") == std::string::npos) {
            fail("INV-9: the chat must show the typed text, not a scrubbed copy");
        }
        if (append.empty() || append.find("SecretRedact") != std::string::npos) {
            fail("INV-9: appendMessage must not redact");
        }
    }

    ASSERT_EQ(0, expect_finish());
}

TEST(AiContextRedaction, OverlappingMatches) {
    expect_reset();
    const QString awsKey = QStringLiteral("AKIA") + QStringLiteral("0123456789ABCDEF");
    const QString basic = QStringLiteral("Basic ") + QStringLiteral("QUJDREVGR0hJSktM==");
    const struct {
        const char *name;
        QString input;
        QString output;
        int count;
    } cases[] = {
        {"same start", QStringLiteral("password=") + awsKey + QStringLiteral("!rest-of-the-password"),
         QStringLiteral("password=[REDACTED:aws_access_key]"), 1},
        {"partial overlap", QStringLiteral("https://user:password=demo-tail@host/path end"),
         QStringLiteral("https://user:[REDACTED:url_credentials] end"), 1},
        {"contained", QStringLiteral("Bearer ") + awsKey,
         QStringLiteral("[REDACTED:bearer]"), 1},
        {"overlap chain", QStringLiteral("Bearer https://user:masked-head\\tail:password=demo-tail@host/path end"),
         QStringLiteral("[REDACTED:bearer] end"), 1},
        {"touching", basic + awsKey,
         QStringLiteral("[REDACTED:basic_auth][REDACTED:aws_access_key]"), 2},
    };
    for (const auto &test : cases) {
        const auto result = SecretRedact::scrub(test.input);
        expect(result.text == test.output, test.name,
               QStringLiteral("expected %1, got %2").arg(test.output, result.text));
        expect(result.redactedCount == test.count, test.name,
               QStringLiteral("expected count %1, got %2").arg(test.count).arg(result.redactedCount));
    }
    ASSERT_EQ(0, expect_finish());
}

// ANTS-8080 — GitHub has made its tokens longer before: a longer one of a known
// family is a secret too, and is replaced whole.
TEST(AiContextRedaction, Ants8080LongerGitHubTokens) {
    for (const char *family : {"ghp_", "gho_", "ghs_", "ghu_", "ghr_"}) {
        const QString token = QString::fromLatin1(family) + QString(60, QLatin1Char('k'));
        const auto r = SecretRedact::scrub(QStringLiteral("x %1 y").arg(token));
        EXPECT_FALSE(r.text.contains(QStringLiteral("kkkk"))) << family;
    }
}

// ANTS-8080 — a long run of letters and dots takes no time to look through.
TEST(AiContextRedaction, Ants8080LongDottedRunIsQuick) {
    const QString text = QStringLiteral("a.").repeated(256 * 1024);
    QElapsedTimer clock;
    clock.start();
    EXPECT_EQ(SecretRedact::scrub(text).text, text);
    EXPECT_LT(clock.elapsed(), 10'000);
}
