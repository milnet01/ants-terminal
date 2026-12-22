// Audit incremental output drain — source-grep regression test.
// See spec.md. Fails non-zero if the audit runner reverts to the
// readAllStandardOutput-once pattern, drops the cap, or stops resetting
// per-check buffers.

#include <cstdio>
#include <regex>
#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef ANTS_AUDITDIALOG_SOURCES
#  error "ANTS_AUDITDIALOG_SOURCES compile definition required"
#endif
#ifndef SRC_AUDITDIALOG_H_PATH
#  error "SRC_AUDITDIALOG_H_PATH compile definition required"
#endif


static std::string extractFnBody(const std::string &src, const char *qualName) {
    std::string pat = std::string("(?:void|int)\\s+") + qualName +
                      R"(\s*\([^)]*\)\s*\{)";
    std::regex re(pat);
    std::smatch m;
    if (!std::regex_search(src, m, re)) return {};
    size_t start = m.position(0) + m.length(0);
    int depth = 1;
    size_t i = start;
    while (i < src.size() && depth > 0) {
        char c = src[i];
        if (c == '{') ++depth;
        else if (c == '}') --depth;
        ++i;
    }
    if (depth != 0) return {};
    return src.substr(start, i - start - 1);
}

TEST(AuditIncrementalOutputDrain, Main) {
    const std::string cpp = ants_test::slurpAuditDialog();
    const std::string hdr = ants_test::slurpFile(SRC_AUDITDIALOG_H_PATH);
    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // INV-1 — readyReadStandardOutput / readyReadStandardError connections.
    std::regex readyReadOut(
        R"(connect\s*\([^;]*&QProcess::readyReadStandardOutput)");
    std::regex readyReadErr(
        R"(connect\s*\([^;]*&QProcess::readyReadStandardError)");
    if (!std::regex_search(cpp, readyReadOut)) {
        fail("INV-1: no connect(...&QProcess::readyReadStandardOutput) found. "
             "Without incremental drain, all output buffers in QProcess "
             "until finished() — pathological tools can buffer GB.");
    }
    if (!std::regex_search(cpp, readyReadErr)) {
        fail("INV-1: no connect(...&QProcess::readyReadStandardError) found. "
             "Stderr drain is required so error spew also gets bounded.");
    }

    // INV-2 — per-check buffer members (AuditDialog::CheckRun).
    if (hdr.find("QByteArray currentOutput") == std::string::npos) {
        fail("INV-2: no currentOutput buffer member in src/auditdialog.h.");
    }
    if (hdr.find("QByteArray currentError") == std::string::npos) {
        fail("INV-2: no currentError buffer member in src/auditdialog.h.");
    }

    // INV-3 — MAX_TOOL_OUTPUT_BYTES cap declared (>= 4 MiB).
    // Accept the named constant; verify the literal cap is reasonable.
    if (cpp.find("MAX_TOOL_OUTPUT_BYTES") == std::string::npos &&
        hdr.find("MAX_TOOL_OUTPUT_BYTES") == std::string::npos) {
        fail("INV-3: MAX_TOOL_OUTPUT_BYTES cap symbol not found in "
             "auditdialog.{h,cpp}. Without the cap, runaway tools OOM "
             "the GUI.");
    }
    // Verify a defensible value (>= 4 MiB; pragmatic upper bound: < 1 GiB).
    std::regex capDecl(
        // An integer suffix (64LL) is allowed; it widens the product, not the value.
        R"(MAX_TOOL_OUTPUT_BYTES\s*=\s*(\d+)[uUlL]*\s*\*\s*(\d+)[uUlL]*\s*\*\s*(\d+)[uUlL]*)");
    std::smatch capMatch;
    bool capOk = false;
    if (std::regex_search(hdr, capMatch, capDecl) ||
        std::regex_search(cpp, capMatch, capDecl)) {
        long long product = 1;
        for (int g = 1; g <= 3; ++g)
            product *= std::stoll(capMatch[g].str());
        if (product >= 4LL * 1024 * 1024 && product < (1LL << 30)) capOk = true;
    }
    if (!capOk) {
        fail("INV-3: MAX_TOOL_OUTPUT_BYTES value is missing or out of "
             "the 4 MiB ≤ cap < 1 GiB defensible range.");
    }

    // INV-4 — each check starts with empty buffers: startCheck makes a new
    // CheckRun before it starts the process.
    const std::string startBody = extractFnBody(cpp, "AuditDialog::startCheck");
    if (startBody.empty()) {
        // An empty extraction is a test defect, not a pass: the INV would
        // otherwise be silently skipped (e.g. if the signature changed and
        // the extractFnBody regex no longer matches). Fail loudly instead.
        fail("INV-4: could not extract AuditDialog::startCheck body — "
             "signature changed or extraction failed; INV-4 not verified.");
    } else {
        const size_t fresh = startBody.find("std::make_unique<CheckRun>()");
        const size_t start = startBody.find("process->start(");
        if (fresh == std::string::npos || start == std::string::npos || fresh > start) {
            fail("INV-4: startCheck does not make a new CheckRun before the "
                 "process starts. Output from check N+1 will concatenate "
                 "with check N's tail.");
        }
    }

    // INV-5 — onCheckFinished reads from buffers, not the live process.
    const std::string finishedBody =
        extractFnBody(cpp, "AuditDialog::onCheckFinished");
    if (finishedBody.empty()) {
        fail("INV-5: could not extract AuditDialog::onCheckFinished body — "
             "signature changed or extraction failed; INV-5 not verified.");
    } else {
        if (finishedBody.find("currentOutput") == std::string::npos) {
            fail("INV-5: onCheckFinished does not reference currentOutput. "
                 "Reverted to the live-process readAll pattern, defeating "
                 "the incremental drain.");
        }
        // Direct readAllStandardOutput on the process is allowed only as a
        // tail-drain (Qt may buffer between last readyRead and finished()),
        // but the *primary* read must come from currentOutput. We allow
        // up to one such call.
        std::regex liveReadAll(
            R"(process->readAllStandardOutput\s*\(\s*\))");
        auto begin = std::sregex_iterator(
            finishedBody.begin(), finishedBody.end(), liveReadAll);
        auto end = std::sregex_iterator();
        const auto count = std::distance(begin, end);
        // Every live read tops up the buffer; none replaces it.
        std::regex tailDrain(
            R"(currentOutput\.append\(\s*run\.process->readAllStandardOutput\s*\(\s*\))");
        const auto drained = std::distance(
            std::sregex_iterator(finishedBody.begin(), finishedBody.end(), tailDrain), end);
        if (count != drained) {
            fail("INV-5: onCheckFinished reads the live process other than "
                 "to append it to currentOutput.");
        }
        if (finishedBody.find("if (run.outputOverflowed)") == std::string::npos) {
            fail("INV-6: onCheckFinished does not report an overflowed run.");
        }
        if (count > 1) {
            fail("INV-5: more than one process->readAllStandardOutput() "
                 "call inside onCheckFinished — likely a regression to the "
                 "pre-fix one-shot read pattern.");
        }
    }

    // INV-6 — overflow path kills the process. Look for kill() inside the
    // drain slot, which serves both channels.
    bool killInDrain = false;
    for (const char *fn : {
        "AuditDialog::onCheckOutputReady",
    }) {
        const std::string body = extractFnBody(cpp, fn);
        if (body.empty()) continue;
        if (body.find("MAX_TOOL_OUTPUT_BYTES") != std::string::npos &&
            body.find("outputOverflowed = true") != std::string::npos &&
            body.find("kill") != std::string::npos) {
            killInDrain = true;
            break;
        }
    }
    if (!killInDrain) {
        fail("INV-6: neither drain slot tests against MAX_TOOL_OUTPUT_BYTES "
             "and calls kill() on overflow. Without this, a runaway tool "
             "is bounded only by the timeout — and 30 s of unbounded "
             "buffering can still OOM the GUI.");
    }

    if (failures > 0) {
        std::fprintf(stderr,
            "\n%d invariant(s) failed — see "
            "tests/features/audit_incremental_output_drain/spec.md for context\n",
            failures);
        FAIL();
    }
}
