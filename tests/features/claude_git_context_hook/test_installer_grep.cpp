// Claude Code UserPromptSubmit git-context hook — installer source-grep
// regression test. See spec.md.
//
// Asserts that SettingsDialog::installClaudeGitContextHook exists, writes
// the canonical script, targets UserPromptSubmit, preserves existing
// entries via the dedup loop, and refuses to overwrite a corrupt
// ~/.claude/settings.json.

#include <cstdio>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include <regex>
#include <string>

#ifndef SRC_SETTINGSDIALOG_CPP_PATH
#error "SRC_SETTINGSDIALOG_CPP_PATH compile definition required"
#endif
#ifndef SRC_SETTINGSDIALOG_H_PATH
#error "SRC_SETTINGSDIALOG_H_PATH compile definition required"
#endif
#ifndef SRC_CLAUDESETUP_CPP_PATH
#error "SRC_CLAUDESETUP_CPP_PATH compile definition required"
#endif
#ifndef SRC_CONFIGPATHS_H
#error "SRC_CONFIGPATHS_H compile definition required"
#endif


TEST(ClaudeGitContextHook, Main) {
    int failures = 0;

    const std::string sdH   = ants_test::slurpFile(SRC_SETTINGSDIALOG_H_PATH);
    const std::string sdCpp = ants_test::slurpFile(SRC_SETTINGSDIALOG_CPP_PATH);
    const std::string cpH   = ants_test::slurpFile(SRC_CONFIGPATHS_H);
    // ANTS-5558 — the installer's file work moved to ants::claude_setup;
    // SettingsDialog keeps the button, the status label and the wiring.
    const std::string csCpp = ants_test::slurpFile(SRC_CLAUDESETUP_CPP_PATH);

    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // INV-1a: ConfigPaths helper exists for the script path.
    if (cpH.find("antsClaudeGitContextScript") == std::string::npos) {
        fail("INV-1a: ConfigPaths::antsClaudeGitContextScript() must exist "
             "(src/configpaths.h) so the script path has a single source of truth");
    }
    if (cpH.find("claude-git-context.sh") == std::string::npos) {
        fail("INV-1b: ConfigPaths::antsClaudeGitContextScript() must point at "
             "the canonical 'claude-git-context.sh' filename");
    }

    // INV-5a: SettingsDialog declares the installer + refresh methods.
    if (sdH.find("installClaudeGitContextHook") == std::string::npos) {
        fail("INV-5a: SettingsDialog::installClaudeGitContextHook() must be "
             "declared in settingsdialog.h");
    }
    if (sdH.find("refreshClaudeGitContextStatus") == std::string::npos) {
        fail("INV-5a (cont): SettingsDialog::refreshClaudeGitContextStatus() "
             "must be declared alongside the installer");
    }

    // INV-5 (main): locate the installer body. Anchor on the method
    // definition ("void SettingsDialog::installClaudeGitContextHook"),
    // not any earlier mention in the file — the UI-wiring line
    // "&SettingsDialog::installClaudeGitContextHook" also contains the
    // identifier but lives hundreds of lines before the body, so a
    // substring match there would slice the wrong region.
    const std::string anchor = "Outcome installGitContextHook()";
    const std::size_t installerPos = csCpp.find(anchor);
    if (installerPos == std::string::npos) {
        fail("INV-5 (def): ants::claude_setup::installGitContextHook() "
             "definition missing from claudesetup.cpp");
        std::fprintf(stderr, "\n%d invariant(s) failed — see spec.md\n", failures);
        FAIL();
    }
    // Span from the installer definition to the next top-level
    // `void SettingsDialog::` (or end of file). The script body alone
    // is ~2 KiB of string literal; a naive 6 KiB slice truncated the
    // latter half of the function on an earlier iteration.
    std::size_t nextDef = csCpp.find("\n// ---", installerPos + anchor.size());
    if (nextDef == std::string::npos) nextDef = csCpp.size();
    const std::string installer = csCpp.substr(installerPos, nextDef - installerPos);

    // INV-1 (runtime use): the installer writes the path from the
    // ConfigPaths helper, not a hard-coded string.
    if (installer.find("antsClaudeGitContextScript") == std::string::npos &&
        installer.find("gitContextScriptPath") == std::string::npos) {
        fail("INV-1 (use): installer must derive the script path from "
             "ConfigPaths::antsClaudeGitContextScript() (directly or via a "
             "file-local helper) — no hard-coded path literals");
    }

    // INV-3: the script body contains all six contract-line markers so a
    // future edit can't silently change the emitted format.
    for (const char *needle : {"<git-context>", "</git-context>",
                               "Branch: ", "Upstream: ",
                               "Staged: ", "Unstaged: ", "Untracked: "}) {
        if (installer.find(needle) == std::string::npos) {
            std::fprintf(stderr, "  missing needle: %s\n", needle);
            fail("INV-3: the installed script body must contain every "
                 "contract-line marker — see spec.md Invariant 3");
        }
    }

    // INV-3 (CLAUDE_PROJECT_DIR): the script respects Claude Code's
    // canonical cwd env var.
    if (installer.find("CLAUDE_PROJECT_DIR") == std::string::npos) {
        fail("INV-8: the script must honor $CLAUDE_PROJECT_DIR — without it "
             "the hook runs git in whatever cwd Claude Code happened to "
             "spawn it, which may not match the session's project root");
    }

    // INV-5c: installer targets UserPromptSubmit in the merged JSON.
    if (installer.find("UserPromptSubmit") == std::string::npos) {
        fail("INV-5c: installer must target hooks.UserPromptSubmit in "
             "~/.claude/settings.json — that's the event Claude Code fires "
             "before each user message");
    }

    // INV-5d: parse-error-refuse pattern — the corrupt settings file is
    // rotated aside, not clobbered. ANTS-5558: both installers read the file
    // through one helper, readClaudeSettings, which does the rotation; the
    // installer must go through it and return on its refusal. ANTS-6296: the
    // installer reaches it only through lockAndReadSettings, which reads under
    // the settings lock and returns the reader's result.
    auto body = [&csCpp](const std::string &def) {
        const std::size_t at = csCpp.find(def);
        return at == std::string::npos
            ? std::string()
            : csCpp.substr(at, csCpp.find("\n}\n", at) - at);
    };
    const std::string reader = body("Outcome readClaudeSettings(");
    const std::string locked = body("Outcome lockAndReadSettings(");
    if (reader.find("rotateCorruptFileAside") == std::string::npos ||
        locked.find("return readClaudeSettings(settingsPath, root);") == std::string::npos ||
        installer.find("lockAndReadSettings(") == std::string::npos ||
        installer.find("readClaudeSettings(") != std::string::npos) {
        fail("INV-5d: installer must read only through lockAndReadSettings → "
             "readClaudeSettings, which calls rotateCorruptFileAside() on a "
             "parse failure — matches the 0.7.12 /indie-review cross-cutting "
             "fix shape (the settings file may contain unrelated Claude-Code "
             "config the user hand-edited)");
    }
    // And the refusal path must return before writing: the helper returns a
    // failed Outcome after the rotation, and the installer returns it.
    std::regex refuseAndReturn(R"(rotateCorruptFileAside[\s\S]{0,1500}?return\s+fail\()");
    std::regex installerReturns(R"(lockAndReadSettings\([\s\S]{0,200}?if\s*\(!read\.ok\)\s*return\s+read;)");
    if (!std::regex_search(reader, refuseAndReturn) ||
        !std::regex_search(installer, installerReturns)) {
        fail("INV-5d (cont): after rotateCorruptFileAside, installer must "
             "return without writing — otherwise a corrupt settings.json "
             "gets silently overwritten");
    }

    // INV-5: the script is written atomically and left executable (0755).
    const std::string writer = body("Outcome writeScript(");
    if (installer.find("writeScript(scriptPath") == std::string::npos ||
        writer.find("QSaveFile sf(scriptPath)") == std::string::npos ||
        writer.find("sf.commit()") == std::string::npos ||
        writer.find("QFile::setPermissions(scriptPath") == std::string::npos ||
        writer.find("QFileDevice::ExeOwner") == std::string::npos ||
        writer.find("QFileDevice::ExeGroup") == std::string::npos ||
        writer.find("QFileDevice::ExeOther") == std::string::npos) {
        fail("INV-5: the script must be written through QSaveFile::commit() "
             "and set to mode 0755");
    }

    // INV-5e + INV-6 + INV-10: dedup loop prevents appending the same
    // entry twice and preserves user-added sibling entries.
    if (installer.find("ourHookPresent") == std::string::npos &&
        installer.find("eventRuns(") == std::string::npos) {
        fail("INV-6/10: installer must dedup before appending via an "
             "`ourHookPresent` (or equivalent) scan of existing entries — "
             "prevents (a) duplicates on re-install (INV-6) and (b) clobbering "
             "pre-existing user hooks on the same event (INV-10)");
    }

    // INV-7: installer writes the global settings file, not a project-
    // scope one. `.claude/settings.json` appearing as a substring alone
    // would be fine because the GLOBAL path also ends in that suffix, but
    // we guard against anyone reaching for a project path by requiring
    // the claudeSettingsPath() helper OR the ConfigPaths equivalent.
    if (installer.find("claudeSettingsPath") == std::string::npos &&
        installer.find("claudeSettingsJson") == std::string::npos) {
        fail("INV-7: installer must use claudeSettingsPath() / "
             "ConfigPaths::claudeSettingsJson() — the global ~/.claude/"
             "settings.json path. Project-scope installs would narrow the "
             "feature and write into arbitrary project dirs (forbidden)");
    }

    // INV-9: dedicated UI button wired to installClaudeGitContextHook
    // via a connect() that references the button by name. Upper bound
    // covers the button's tooltip + sibling-label init lines that live
    // between the assignment and the connect.
    const std::regex btnWire(
        R"(connect\(\s*m_installClaudeGitContextBtn\b[\s\S]{0,200}?installClaudeGitContextHook)");
    if (!std::regex_search(sdCpp, btnWire)) {
        fail("INV-9: Settings dialog must wire m_installClaudeGitContextBtn "
             "to installClaudeGitContextHook via QPushButton::clicked — the "
             "user-facing opt-in surface");
    }

    if (failures > 0) {
        std::fprintf(stderr, "\n%d invariant(s) failed — see spec.md\n", failures);
        FAIL();
    }
    std::printf("OK: claude_git_context_hook installer invariants present\n");
}

