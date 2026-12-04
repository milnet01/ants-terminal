// Audit regex-DoS watchdog — source-grep regression test.
// See spec.md. Fails non-zero if the shape-rejection helper disappears,
// the LIMIT_MATCH PCRE2 prefix is dropped, the user-pattern entry points
// (dropIfMatches, allowlist line_regex) bypass the helpers, or the
// rejection path stops emitting a qWarning.

#include <cstdio>
#include <regex>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "regexharden.h"

#include <QString>

#ifndef ANTS_AUDITDIALOG_SOURCES
#  error "ANTS_AUDITDIALOG_SOURCES compile definition required"
#endif
#ifndef SRC_AUDITDIALOG_H_PATH
#  error "SRC_AUDITDIALOG_H_PATH compile definition required"
#endif


// Brace counter skips '{' / '}' char literals + string + raw-string
// literals so source-grep extraction works on functions that contain
// `if (line.startsWith('{'))`-style code.
static std::string extractFnBody(const std::string &src, const char *qualName) {
    // ANTS-3615 — `QList<AllowlistEntry>` joined the alternation when
    // loadAllowlist moved to AuditEngine and gained a real return type.
    std::string pat =
        std::string("(?:void|int|bool|QString|QList<AllowlistEntry>)\\s+") +
        qualName + R"(\s*\([^)]*\)\s*(?:const\s*)?\{)";
    std::regex re(pat);
    std::smatch m;
    if (!std::regex_search(src, m, re)) return {};
    size_t start = m.position(0) + m.length(0);
    int depth = 1;
    size_t i = start;
    while (i < src.size() && depth > 0) {
        char c = src[i];
        if (c == '\'') {
            ++i;
            if (i < src.size() && src[i] == '\\') i += 2;
            else ++i;
            if (i < src.size() && src[i] == '\'') ++i;
            continue;
        }
        if (c == 'R' && i + 1 < src.size() && src[i + 1] == '"') {
            i += 2;
            std::string delim;
            while (i < src.size() && src[i] != '(') { delim += src[i]; ++i; }
            ++i;
            std::string close = ")" + delim + "\"";
            size_t end = src.find(close, i);
            i = (end == std::string::npos) ? src.size() : end + close.size();
            continue;
        }
        if (c == '"') {
            ++i;
            while (i < src.size() && src[i] != '"') {
                if (src[i] == '\\' && i + 1 < src.size()) i += 2;
                else ++i;
            }
            if (i < src.size()) ++i;
            continue;
        }
        if (c == '{') ++depth;
        else if (c == '}') --depth;
        ++i;
    }
    if (depth != 0) return {};
    return src.substr(start, i - start - 1);
}

TEST(AuditRegexDosWatchdog, Main) {
    // ANTS-1119 v1: applyFilter (which calls the catastrophic-regex
    // shape check + LIMIT_MATCH harden) lives in auditengine.cpp; the
    // dropIfMatches / loadAllowlist entry points live in auditdialog.cpp.
    // ANTS-1665: the shape detector + LIMIT_MATCH bodies were extracted to
    // ants_core_lib (regexharden.cpp); auditengine.cpp now forwards. Search
    // all three so the INVs see the helper definitions (regexharden.cpp), the
    // forwarders + applyFilter call (auditengine.cpp), and the dropIfMatches /
    // loadAllowlist entry points (auditdialog.cpp) together.
    // ANTS-3615: loadAllowlist itself moved to auditengine.cpp (the headless
    // audit_run path needed it), so the allowlist INVs now resolve against
    // the engine body — which is exactly the point: the guard must live
    // wherever the loader does, and there is now only one loader.
    const std::string dialogCpp = ants_test::slurpAuditDialog();
#ifdef SRC_AUDITENGINE_CPP_PATH
    const std::string engineCpp = ants_test::slurpFile(SRC_AUDITENGINE_CPP_PATH);
#else
    const std::string engineCpp;
#endif
#ifdef SRC_REGEXHARDEN_CPP_PATH
    const std::string regexhardenCpp = ants_test::slurpFile(SRC_REGEXHARDEN_CPP_PATH);
#else
    const std::string regexhardenCpp;
#endif
    const std::string cpp = dialogCpp + engineCpp + regexhardenCpp;
    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // INV-1 — a shape-rejection helper exists. Match flexible naming:
    // any function whose name contains "Catastrophic", "Dangerous",
    // or "RegexShape" (case-insensitive) and returns bool.
    std::regex helperDef(
        R"(bool\s+(?:AuditDialog::)?\w*(?:[Cc]atastrophic|[Dd]angerous|[Rr]egex[Ss]hape)\w*\s*\()");
    std::smatch helperMatch;
    if (!std::regex_search(cpp, helperMatch, helperDef)) {
        fail("INV-1: no shape-rejection helper found "
             "(expected name like isCatastrophicRegex / isDangerousRegex). "
             "Without the helper, user patterns aren't shape-checked.");
    }

    // It must be invoked at the dropIfMatches site AND the allowlist site.
    // Use proximity: any helper-call within ~600 chars of "dropIfMatches"
    // and another within the loadAllowlist body.
    {
        // Find dropIfMatches mention; require helper invocation nearby.
        size_t pos = cpp.find("dropIfMatches");
        bool dropOk = false;
        while (pos != std::string::npos) {
            size_t winStart = pos > 600 ? pos - 600 : 0;
            size_t winEnd   = std::min(pos + 600, cpp.size());
            std::string win = cpp.substr(winStart, winEnd - winStart);
            std::regex helperCall(
                R"(\w*(?:[Cc]atastrophic|[Dd]angerous|[Rr]egex[Ss]hape)\w*\s*\()");
            if (std::regex_search(win, helperCall)) { dropOk = true; break; }
            pos = cpp.find("dropIfMatches", pos + 1);
        }
        if (!dropOk)
            fail("INV-1: shape-helper not invoked anywhere within 600 "
                 "chars of a `dropIfMatches` reference. The dropIfMatches "
                 "filter is the primary user-pattern entry point.");
    }
    {
        const std::string body = extractFnBody(cpp, "loadAllowlist");
        if (body.empty()) {
            fail("precondition: loadAllowlist body not located.");
        } else {
            std::regex helperCall(
                R"(\w*(?:[Cc]atastrophic|[Dd]angerous|[Rr]egex[Ss]hape)\w*\s*\()");
            if (!std::regex_search(body, helperCall)) {
                fail("INV-1: shape-helper not invoked inside loadAllowlist. "
                     ".audit_allowlist.json's line_regex is the second "
                     "user-pattern entry point and must also be guarded.");
            }
        }
    }

    // INV-2 — at least ONE helper body in the audit pipeline must
    // contain a shape literal that detects nested-quantifier shapes.
    // Iterate ALL helper definitions found across the joined source
    // (ANTS-1119 v1 split engine + ANTS-1123 unification: a forward
    // body in auditdialog.cpp delegates to the real engine impl —
    // satisfying INV-2 requires the engine impl, not the forward.)
    bool shapeLiteralFound = false;
    {
        std::regex shapeLiteral(R"(\[\s*\+\s*\*\s*\])");
        std::regex altLiteral(R"(\\\+[^"]*\\\*|\\\*[^"]*\\\+)");
        std::regex defAll(
            R"(bool\s+(?:AuditDialog::)?(?:AuditEngine::)?\w*(?:[Cc]atastrophic|[Dd]angerous|[Rr]egex[Ss]hape)\w*\s*\()");
        auto it = std::sregex_iterator(cpp.begin(), cpp.end(), defAll);
        auto endIt = std::sregex_iterator();
        for (; it != endIt; ++it) {
            const size_t defStart = static_cast<size_t>(it->position(0));
            const size_t openBrace = cpp.find('{', defStart);
            if (openBrace == std::string::npos) continue;
            int depth = 1;
            size_t i = openBrace + 1;
            while (i < cpp.size() && depth > 0) {
                if (cpp[i] == '{') ++depth;
                else if (cpp[i] == '}') --depth;
                ++i;
            }
            const std::string body =
                cpp.substr(openBrace + 1, i - openBrace - 2);
            if (std::regex_search(body, shapeLiteral) ||
                std::regex_search(body, altLiteral)) {
                shapeLiteralFound = true;
                break;
            }
        }
    }
    if (helperMatch.size() > 0 && !shapeLiteralFound) {
        fail("INV-2: no shape-helper body across the audit pipeline "
             "(auditdialog.cpp + auditengine.cpp + regexharden.cpp) contains "
             "a regex literal that detects nested-quantifier shapes "
             "(expected `[+*]` or escaped `\\+ ... \\*`).");
    }

    // INV-3 — PCRE2 LIMIT_MATCH=N applied. Look for the literal anywhere
    // in auditdialog.cpp, with N in [1000, 1000000].
    std::regex limitMatch(R"(LIMIT_MATCH=(\d+))");
    std::smatch lm;
    if (!std::regex_search(cpp, lm, limitMatch)) {
        fail("INV-3: no `(*LIMIT_MATCH=N)` PCRE2 cap found anywhere in the "
             "audit pipeline (auditdialog.cpp + auditengine.cpp + "
             "regexharden.cpp). The step-limit is the second-line defense "
             "for adversarial patterns that slip past shape rejection.");
    } else {
        const int n = std::stoi(lm[1].str());
        if (n < 1000 || n > 1000000) {
            std::fprintf(stderr, "LIMIT_MATCH=%d out of [1000, 1000000]\n", n);
            fail("INV-3: LIMIT_MATCH value outside the sane range. Too "
                 "low and legitimate patterns fail-soft; too high and "
                 "the cap doesn't bound match-time meaningfully.");
        }
    }

    // INV-4 — qWarning on rejection somewhere in the user-pattern entry path.
    // Search the loadAllowlist body specifically.
    {
        const std::string body = extractFnBody(cpp, "loadAllowlist");
        if (!body.empty()) {
            std::regex warn(R"((?:qWarning|qCritical)\s*\()");
            if (!std::regex_search(body, warn)) {
                fail("INV-4: loadAllowlist body emits no qWarning. The "
                     "rejection path must surface bad patterns to the "
                     "user via the standard warning channel.");
            }
        }
    }

    if (failures > 0) {
        std::fprintf(stderr,
            "\n%d invariant(s) failed — see "
            "tests/features/audit_regex_dos_watchdog/spec.md for context\n",
            failures);
        FAIL();
    }
}

// INV-5 (ANTS-6628) — a pattern's own (*LIMIT_…) prefix keeps the backstop.
TEST(AuditRegexDosWatchdog, Ants6628OwnLimitCannotLiftTheBackstop) {
    using ants::regex::hardenUserRegex;
    const QString cap = QStringLiteral("(*LIMIT_MATCH=100000)");
    for (const char *p : {"a+b", "(*LIMIT_HEAP=100)a+b", "(*LIMIT_DEPTH=100)a+b",
                          "(*LIMIT_MATCH=10000000)a+b"})
        EXPECT_EQ(hardenUserRegex(QString::fromLatin1(p)), cap + QString::fromLatin1(p)) << p;
    EXPECT_TRUE(hardenUserRegex(QString()).isEmpty());
}
