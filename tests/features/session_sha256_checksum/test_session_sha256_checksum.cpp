// SHA-256 envelope on session files — source-grep regression test.
// See spec.md. Fails non-zero if serialize stops writing the envelope,
// restore stops verifying it, or the envelope constants drift.

#include <cstdio>
#include <regex>
#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef SRC_SESSIONMANAGER_CPP_PATH
#  error "SRC_SESSIONMANAGER_CPP_PATH compile definition required"
#endif
#ifndef SRC_SESSIONMANAGER_H_PATH
#  error "SRC_SESSIONMANAGER_H_PATH compile definition required"
#endif


// Locate the body of a member function by qualified name (e.g.
// "SessionManager::serialize"). Brace counter skips char literals,
// plain string literals, and raw string literals so braces inside
// them don't shift depth.
static std::string extractFnBody(const std::string &src, const char *qualName) {
    // Match common signatures we care about. Return type can be
    // QByteArray, bool, or void; the function may have parameters
    // spread across multiple lines (so consume non-greedy to the
    // first `{`).
    std::string pat = std::string("(?:QByteArray|bool|void|QString|SessionManager::Decoded)\\s+") +
                      qualName + R"(\s*\([\s\S]*?\)\s*(?:const\s*)?\{)";
    std::regex re(pat);
    std::smatch m;
    if (!std::regex_search(src, m, re)) return {};
    return ants_test::slurpFunctionBody(src.substr(m.position(0)), m.str());
}

static int runMain() {
    const std::string cpp = ants_test::slurpFile(SRC_SESSIONMANAGER_CPP_PATH);
    const std::string hdr = ants_test::slurpFile(SRC_SESSIONMANAGER_H_PATH);
    int failures = 0;
    auto fail = [&](const char *msg) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++failures;
    };

    // INV-1 — serialize writes the envelope. ANTS-5131 moved the envelope
    // into SessionManager::seal so the worker-thread save can share it.
    const std::string serBody = extractFnBody(cpp, "SessionManager::serialize");
    const std::string sealBody = extractFnBody(cpp, "SessionManager::seal");
    if (serBody.empty() || sealBody.empty()) {
        fail("precondition: SessionManager::serialize or ::seal body not located.");
    } else {
        if (serBody.find("return seal(") == std::string::npos)
            fail("INV-1: serialize does not return seal(...). "
                 "The qCompress output must be wrapped in the V4 envelope, "
                 "not returned raw.");
        if (sealBody.find("ENVELOPE_MAGIC") == std::string::npos)
            fail("INV-1: seal body does not reference ENVELOPE_MAGIC. "
                 "The qCompress output must be wrapped in the V4 envelope, "
                 "not returned raw.");
        if (sealBody.find("ENVELOPE_VERSION") == std::string::npos)
            fail("INV-1: seal body does not reference ENVELOPE_VERSION. "
                 "The envelope header must include the version field so "
                 "future format bumps can be detected.");
        std::regex shaCall(
            R"(QCryptographicHash::hash\s*\([^)]*QCryptographicHash::Sha256)");
        if (!std::regex_search(sealBody, shaCall))
            fail("INV-1: seal body lacks a "
                 "QCryptographicHash::hash(..., QCryptographicHash::Sha256) "
                 "call. The envelope must include a SHA-256 over the "
                 "compressed payload.");
    }

    // INV-2 — restore peeks magic and verifies the hash, in unpack(), the
    // decoder restore() and peek() share (ANTS-5225).
    // restore() parses through decode() (ANTS-7934).
    if (extractFnBody(cpp, "SessionManager::decode").find("unpack(") == std::string::npos)
        fail("precondition: SessionManager::decode no longer calls unpack().");
    const std::string resBody = extractFnBody(cpp, "SessionManager::unpack");
    if (resBody.empty()) {
        fail("precondition: SessionManager::unpack body not located.");
    } else {
        if (resBody.find("ENVELOPE_MAGIC") == std::string::npos)
            fail("INV-2: restore body does not reference ENVELOPE_MAGIC. "
                 "Without the magic peek, V4 envelopes look like garbage to "
                 "the legacy decoder.");
        std::regex shaCall(
            R"(QCryptographicHash::hash\s*\([^)]*QCryptographicHash::Sha256)");
        if (!std::regex_search(resBody, shaCall))
            fail("INV-2: restore body does not recompute the SHA-256. "
                 "The hash field must be verified before decompression.");
        // Tolerate either `actual != sha` or `sha != actual`; require a
        // mismatch-→-return-false somewhere in the body.
        std::regex hashCmpReturn(
            R"((?:!=|==)[^;]*(?:sha|hash)[\s\S]{0,80}return\s+false)",
            std::regex::icase);
        if (!std::regex_search(resBody, hashCmpReturn))
            fail("INV-2: restore body has the SHA-256 recomputation but "
                 "no `return false` gated on the comparison. A hash that "
                 "is computed and not checked is decoration, not defense.");
    }

    // INV-3 — envelope constants exist on SessionManager.
    std::regex magicDecl(
        R"(static\s+constexpr\s+uint32_t\s+ENVELOPE_MAGIC\s*=\s*0x53484543)");
    if (!std::regex_search(hdr, magicDecl))
        fail("INV-3: SessionManager::ENVELOPE_MAGIC missing from "
             "sessionmanager.h, or value drifted from 0x53484543. The "
             "magic must be unique enough to disambiguate from qCompress's "
             "uncompressed-length prefix.");
    std::regex versionDecl(
        R"(static\s+constexpr\s+uint32_t\s+ENVELOPE_VERSION\s*=\s*(\d+))");
    std::smatch m;
    if (!std::regex_search(hdr, m, versionDecl)) {
        fail("INV-3: SessionManager::ENVELOPE_VERSION missing from "
             "sessionmanager.h.");
    } else if (m[1].str() != "1") {
        fail("INV-4: ENVELOPE_VERSION drifted from 1. Bumping it requires "
             "updating this test deliberately and writing a migration "
             "story for existing V4 files.");
    }

    if (failures > 0) {
        std::fprintf(stderr,
            "\n%d invariant(s) failed — see "
            "tests/features/session_sha256_checksum/spec.md for context\n",
            failures);
        return 1;
    }
    std::printf("OK: V4 envelope writes & verifies SHA-256 over payload\n");
    return 0;
}

TEST(SessionSha256Checksum, Main) {
    ASSERT_EQ(0, runMain());
}
