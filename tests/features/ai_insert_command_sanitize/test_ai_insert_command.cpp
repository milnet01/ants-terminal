// Feature-conformance test for spec.md — exercises
// AiDialog::extractAndSanitizeCommand (pure, no UI needed) and
// source-greps the click handler to confirm the confirmation-dialog
// guard is still wired before the insertCommand signal emit.
//
// Exit 0 = all assertions hold. Non-zero = regression.

#include "../../_support/expect.h"
#include "aidialog.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include <string>

#ifndef SRC_AIDIALOG_CPP_PATH
#error "SRC_AIDIALOG_CPP_PATH compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {



void testExtraction() {
    // Fenced block with language hint
    {
        int n = 0;
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "Here:\n```bash\ngit status\n```\nAll done.", &n);
        expect(cmd == "git status", "extract: fenced block with bash hint",
               QString("got: '%1'").arg(cmd));
        expect(n == 0, "extract: nothing stripped from clean input");
    }
    // Fenced block without language
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "```\nls -la\n```");
        expect(cmd == "ls -la", "extract: bare fenced block");
    }
    // No fenced block → last non-empty line
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "Try this:\n\nls\n");
        expect(cmd == "ls", "extract: fallback to last non-empty line");
    }
    // Empty response
    {
        QString cmd = AiDialog::extractAndSanitizeCommand("");
        expect(cmd.isEmpty(), "extract: empty input → empty output");
    }

    // The first line inside an untagged fence is the command, never a
    // language hint (`foo bar` was once eaten as one).
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "```\nfoo bar\nls\n```");
        expect(cmd.startsWith("foo bar"),
               "extract: short first line with space is NOT a lang hint",
               QString("got: '%1'").arg(cmd));
    }
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "```\ncol1\tcol2\nline2\n```");
        expect(cmd.startsWith("col1\tcol2"),
               "extract: short first line with tab is NOT a lang hint",
               QString("got: '%1'").arg(cmd));
    }
    // Single-token language ID on first line DOES get stripped
    // (regression guard that the fix didn't go too far).
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "```python\nprint('hi')\n```");
        expect(cmd == "print('hi')",
               "extract: single-token lang hint still stripped",
               QString("got: '%1'").arg(cmd));
    }
    // ANTS-6015 — the tag is the text on the opening fence's own line,
    // whatever its length (a 10-character tag was kept as a command line).
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "```powershell\nGet-ChildItem\n```");
        expect(cmd == "Get-ChildItem",
               "extract: 10-char lang tag stripped",
               QString("got: '%1'").arg(cmd));
    }
    // ANTS-6015 — with no tag, the first line inside the fence is the
    // command, even a short single token ("make" was taken for a tag).
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "```\nmake\nmake install\n```");
        expect(cmd == "make\nmake install",
               "extract: untagged short first line kept",
               QString("got: '%1'").arg(cmd));
    }
    // ANTS-6015 — the whole opening line is the info string, spaces
    // included (CommonMark), so none of it reaches the command.
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "```bash title\nls\n```");
        expect(cmd == "ls",
               "extract: info string with a space stripped",
               QString("got: '%1'").arg(cmd));
    }
    // ANTS-6830 — an empty last fenced block yields no command, never the
    // closing fence that the last-line fallback would find.
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "Here:\n```\n```");
        expect(cmd.isEmpty(), "extract: empty fenced block → empty",
               QString("got: '%1'").arg(cmd));
    }
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "Here:\n```bash\n```\n");
        expect(cmd.isEmpty(), "extract: empty tagged fenced block → empty",
               QString("got: '%1'").arg(cmd));
    }
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            "Here:\n```bash\nls -la\n```\n");
        expect(cmd == "ls -la",
               "extract: a non-empty block still extracts beside the fix",
               QString("got: '%1'").arg(cmd));
    }
    // ANTS-7180 — a lone opening fence opens a block that runs to the end
    // of the reply, so a reply ending in one offers no command, never the
    // fence itself.
    {
        QString cmd = AiDialog::extractAndSanitizeCommand("Run this:\n```");
        expect(cmd.isEmpty(), "extract: lone unclosed fence → empty",
               QString("got: '%1'").arg(cmd));
    }
    {
        QString cmd = AiDialog::extractAndSanitizeCommand("```bash");
        expect(cmd.isEmpty(), "extract: lone fence at the start → empty",
               QString("got: '%1'").arg(cmd));
    }
    {
        QString cmd = AiDialog::extractAndSanitizeCommand("Run:\n```bash\nls -la\n");
        expect(cmd == "ls -la", "extract: unclosed fence keeps the text after it",
               QString("got: '%1'").arg(cmd));
    }
}

void testSanitization() {
    // ESC injection via fenced block — the headline attack.
    {
        QString resp;
        resp += "```\n";
        resp += "rm -rf ~";
        resp += QChar(0x1B);   // ESC
        resp += "[2J";
        resp += "\n```";
        int n = 0;
        QString cmd = AiDialog::extractAndSanitizeCommand(resp, &n);
        expect(cmd == "rm -rf ~[2J",
               "sanitize: ESC (0x1B) stripped, the rest kept",
               QString("got: '%1'").arg(cmd));
        expect(n >= 1,
               "sanitize: stripped count reports >=1",
               QString("n=%1").arg(n));
    }

    // NUL byte — truncates downstream C-string handling
    {
        QString resp = QStringLiteral("```\nfoo");
        resp += QChar(0x00);
        resp += QStringLiteral("bar\n```");
        QString cmd = AiDialog::extractAndSanitizeCommand(resp);
        expect(cmd == "foobar", "sanitize: NUL stripped, remainder joined");
    }

    // DEL + BS
    {
        QString resp = QStringLiteral("```\ncmd");
        resp += QChar(0x08);   // BS
        resp += QChar(0x7F);   // DEL
        resp += QStringLiteral("\n```");
        QString cmd = AiDialog::extractAndSanitizeCommand(resp);
        expect(cmd == "cmd", "sanitize: BS + DEL stripped");
    }

    // HT preserved — use a realistic fenced block with language hint
    // on the first line so the pre-existing "strip language identifier
    // if first line < 10 chars" heuristic doesn't eat our payload.
    {
        QString resp = QStringLiteral("```bash\ncol1\tcol2\nline2\n```");
        QString cmd = AiDialog::extractAndSanitizeCommand(resp);
        expect(cmd.contains('\t'), "sanitize: HT preserved",
               QString("got: '%1'").arg(cmd));
        expect(cmd.contains('\n'), "sanitize: LF preserved");
    }

    // UTF-8 multi-byte preserved
    {
        QString resp = QStringLiteral("```\necho \"café\"\n```");
        QString cmd = AiDialog::extractAndSanitizeCommand(resp);
        expect(cmd.contains(QStringLiteral("café")),
               "sanitize: UTF-8 multi-byte preserved");
    }

    // Expanded strip set (0.7.12 re-review): C1 controls, line/para
    // separators, bidi overrides, zero-width codepoints.
    // "Trojan Source" (CVE-2021-42574): bidi overrides can make the
    // confirmation preview display text different from what executes.
    // All of these must be stripped so the preview is truthful.
    {
        QString resp = QStringLiteral("```bash\ncmd");
        resp += QChar(0x0085);  // NEL
        resp += QStringLiteral("next\n```");
        QString cmd = AiDialog::extractAndSanitizeCommand(resp);
        expect(cmd == "cmdnext", "sanitize: NEL (U+0085) stripped",
               QString("got: '%1'").arg(cmd));
    }
    {
        QString resp = QStringLiteral("```bash\nrm");
        resp += QChar(0x2028);  // LINE SEPARATOR
        resp += QStringLiteral("rf ~\n```");
        QString cmd = AiDialog::extractAndSanitizeCommand(resp);
        expect(cmd == "rmrf ~",
               "sanitize: LINE SEPARATOR (U+2028) stripped",
               QString("got: '%1'").arg(cmd));
    }
    {
        QString resp = QStringLiteral("```bash\nsafe");
        resp += QChar(0x202E);  // RIGHT-TO-LEFT OVERRIDE
        resp += QStringLiteral("evil\n```");
        QString cmd = AiDialog::extractAndSanitizeCommand(resp);
        expect(cmd == "safeevil",
               "sanitize: RTL OVERRIDE (U+202E) stripped (Trojan Source)",
               QString("got: '%1'").arg(cmd));
    }
    {
        QString resp = QStringLiteral("```bash\nrm");
        resp += QChar(0x200B);  // ZERO WIDTH SPACE
        resp += QStringLiteral("alias-kill\n```");
        QString cmd = AiDialog::extractAndSanitizeCommand(resp);
        expect(cmd == "rmalias-kill",
               "sanitize: ZERO WIDTH SPACE (U+200B) stripped",
               QString("got: '%1'").arg(cmd));
    }
    {
        QString resp = QStringLiteral("```bash\ncafe");
        resp += QChar(0xFEFF);  // ZWNBSP / BOM-as-ZWSP
        resp += QStringLiteral("\n```");
        QString cmd = AiDialog::extractAndSanitizeCommand(resp);
        expect(cmd == "cafe", "sanitize: ZWNBSP (U+FEFF) stripped",
               QString("got: '%1'").arg(cmd));
    }
    // Invariant 2 — CR is allowed whitespace, like HT and LF.
    {
        QString cmd = AiDialog::extractAndSanitizeCommand(
            QStringLiteral("```bash\nline1\r\nline2\n```"));
        expect(cmd == "line1\r\nline2", "sanitize: CR preserved",
               QString("got: '%1'").arg(cmd));
    }
    // Sanity: a legitimate accented character near the strip range is
    // preserved. U+00E9 (é) is > 0x9F so not in the C1 range.
    {
        QString resp = QStringLiteral("```bash\necho \"passé\"\n```");
        QString cmd = AiDialog::extractAndSanitizeCommand(resp);
        expect(cmd.contains(QChar(0x00E9)),
               "sanitize: regular Latin-1 accent (é, U+00E9) preserved");
    }
}

void testLengthCap() {
    // 5000 bytes of a fenced block → truncated to 4096 after strip
    QString big = QStringLiteral("```\n");
    big.append(QString('x').repeated(5000));
    big.append(QStringLiteral("\n```"));

    int n = 0;
    QString cmd = AiDialog::extractAndSanitizeCommand(big, &n);
    expect(cmd.size() == AiDialog::kInsertCommandMaxChars,
           "cap: output is exactly 4096 chars",
           QString("size=%1 cap=%2").arg(cmd.size())
                                     .arg(AiDialog::kInsertCommandMaxChars));
    expect(n >= 5000 - AiDialog::kInsertCommandMaxChars,
           "cap: stripped count includes truncation amount");
}


void testSourceInvariants() {
    const std::string src = ants_test::slurpFile(SRC_AIDIALOG_CPP_PATH);

    // All checks read the click handler alone: the helper's own definition
    // elsewhere in the file must not satisfy them.
    const std::string click = ants_test::stripComments(
        ants_test::slurpFunctionBody(src, "void AiDialog::onInsertCommand("));
    expect(!click.empty(), "source: onInsertCommand found");

    // The click handler calls extractAndSanitizeCommand.
    expect(click.find("extractAndSanitizeCommand(") != std::string::npos,
           "source: click handler uses extractAndSanitizeCommand");

    // And shows a QMessageBox::question BEFORE emitting insertCommand.
    const size_t qboxPos = click.find("QMessageBox::question");
    const size_t emitPos = click.find("emit insertCommand(cmd)");
    expect(qboxPos != std::string::npos,
           "source: click handler shows QMessageBox::question");
    expect(emitPos != std::string::npos,
           "source: click handler emits insertCommand");
    expect(qboxPos < emitPos,
           "source: question appears BEFORE emit (confirmation gate)");

    // ANTS-6644 — insertCommand reaches TerminalWidget::writeCommand, which
    // adds Enter, so the confirmation must say the command will be run.
    expect(click.find("active terminal and run if you confirm.") != std::string::npos,
           "source: confirmation says the command will be run");

    // ANTS-6014 — the two counts are of QString units, not bytes.
    expect(click.find("byte(s)") == std::string::npos
               && click.find("additional character(s)") != std::string::npos,
           "source: the preview and filter counts say characters");

    // Invariant 5 — the dialog text is built from the sanitized `cmd`.
    expect(click.find(": cmd).toHtmlEscaped()") != std::string::npos
               && click.find(".arg(preview)") != std::string::npos,
           "source: confirmation text is built from cmd");
}

}  // namespace


TEST(AiInsertCommandSanitize, Extraction) {
    const int before = expect_failures();
    testExtraction();
    if (expect_failures() > before) FAIL();
}

TEST(AiInsertCommandSanitize, Sanitization) {
    const int before = expect_failures();
    testSanitization();
    if (expect_failures() > before) FAIL();
}

TEST(AiInsertCommandSanitize, LengthCap) {
    const int before = expect_failures();
    testLengthCap();
    if (expect_failures() > before) FAIL();
}

TEST(AiInsertCommandSanitize, SourceInvariants) {
    const int before = expect_failures();
    testSourceInvariants();
    if (expect_failures() > before) FAIL();
}

