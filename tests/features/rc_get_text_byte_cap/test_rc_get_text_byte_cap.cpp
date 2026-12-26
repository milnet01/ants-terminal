// Feature-conformance test for spec.md (canonical:
// docs/specs/ANTS-1348-server-side-byte-cap-cmdgettext.md). Pins the server-side byte cap on
// cmdGetText via the pure RemoteControl::trimScrollbackForGetText
// helper, plus source-grep on the cmdGetText body.
//
// GT-1..GT-10 exercise the helper directly (no Qt event loop).
// WI-1..WI-3 grep remotecontrol.cpp / .h for the wiring.

#include "../../_support/expect.h"
#include "remotecontrol.h"

#include <QByteArray>
#include <QString>

#include <string>

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {


// Build a scrollback fixture: N lines of `length` ASCII chars each
// (plus a trailing newline per line). Lines are numbered so trim
// direction (head vs tail) is verifiable: line 0 is oldest, line
// N-1 is newest.
QString fixture(int lines, int chars_per_line) {
    QString out;
    out.reserve((chars_per_line + 1) * lines);
    for (int i = 0; i < lines; ++i) {
        QString line = QString::number(i).rightJustified(4, '0') + ':';
        const int pad = chars_per_line - line.size();
        if (pad > 0) line += QString(pad, 'x');
        out += line;
        out += '\n';
    }
    return out;
}

// ---- Engine tests --------------------------------------------------

// ---- Wiring tests (source-grep) -----------------------------------

}  // namespace

TEST(RcGetTextByteCap, GT1HappyPath) {
    expect_reset();
    // GT-1 happy path — small scrollback, no truncation.
    {
        const QString raw = fixture(32, 80);
        const auto r =
            RemoteControl::trimScrollbackForGetText(raw, 1 * 1024 * 1024);
        expect(!r.truncated && r.bytesDropped == 0 && r.linesDropped == 0,
               "GT-1 happy path — no truncation flags");
        expect(r.text == raw, "GT-1 happy path — text unchanged");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcGetTextByteCap, GT2TripCapDefault1MiBConstruct) {
    expect_reset();
    // GT-2 trip cap at default 1 MiB.
    // Construct a scrollback large enough to exceed 1 MiB: 14000 lines
    // of 80 chars = ~1.14 MiB.
    {
        const QString raw = fixture(14000, 80);
        const int maxBytes = 1 * 1024 * 1024;
        const auto r =
            RemoteControl::trimScrollbackForGetText(raw, maxBytes);
        expect(r.truncated, "GT-2 cap tripped");
        expect(r.bytesDropped > 0, "GT-2 bytesDropped > 0");
        expect(r.linesDropped > 0, "GT-2 linesDropped > 0");
        expect(r.text.toUtf8().size() <= maxBytes + 64 /* sentinel slack */,
               "GT-2 returned text bounded by cap (+ small sentinel)");
        expect(r.text.startsWith("<truncated "),
               "GT-2 sentinel prefix present");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcGetTextByteCap, GT3CustomMaxBytesBelowDefault) {
    expect_reset();
    // GT-3 custom max_bytes below default.
    {
        const QString raw = fixture(20, 80);  // ~1.6 KiB
        const auto r = RemoteControl::trimScrollbackForGetText(raw, 1024);
        expect(r.truncated, "GT-3 small cap tripped");
        expect(r.text.toUtf8().size() <= 1024 + 64,
               "GT-3 text within cap + sentinel slack");
        expect(r.text.startsWith("<truncated "),
               "GT-3 sentinel prefix");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcGetTextByteCap, GT4TrimSnapsNBoundary) {
    expect_reset();
    // GT-4 trim snaps to \n boundary.
    // Three short lines, cap that lands mid-line-1; expect line-1
    // dropped entirely, kept output starts at line-2 boundary.
    {
        // "aaaaaaaaa\nbbbbbbbbb\nccccccccc\n" — 30 bytes
        const QString raw = QStringLiteral(
            "aaaaaaaaa\nbbbbbbbbb\nccccccccc\n");
        const auto r = RemoteControl::trimScrollbackForGetText(raw, 15);
        expect(r.truncated, "GT-4 cap tripped");
        // Kept text (after the sentinel line) must NOT contain `a`s
        // (the oldest line was dropped) and MUST start with the
        // `b` or `c` line (newest survives).
        // Sentinel ends at first \n; everything after that is kept.
        const int nl = r.text.indexOf('\n');
        expect(nl >= 0, "GT-4 sentinel line ends with newline");
        const QString kept = r.text.mid(nl + 1);
        expect(!kept.contains('a'), "GT-4 oldest line dropped");
        expect(kept.contains('c'), "GT-4 newest line preserved");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcGetTextByteCap, GT5SingleLongLineNewlineHardCut) {
    expect_reset();
    // GT-5 single long line, no newline → hard cut + sentinel.
    {
        QString raw;
        raw.fill('z', 2 * 1024 * 1024);  // 2 MiB of 'z', no \n
        const auto r =
            RemoteControl::trimScrollbackForGetText(raw, 1 * 1024 * 1024);
        expect(r.truncated, "GT-5 cap tripped on single-long-line");
        expect(r.text.startsWith("<truncated "),
               "GT-5 sentinel prefix");
        // bytesDropped should be ~1 MiB; the kept payload is the tail
        // of the 'z' buffer.
        expect(r.bytesDropped >= 1 * 1024 * 1024 - 64,
               "GT-5 bytesDropped reflects head-cut");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcGetTextByteCap, GT6CeilingClamp) {
    expect_reset();
    // GT-6 ceiling clamp — over-ceiling silently clamped, flagged.
    // Helper returns the clamp flag in the bytesDropped/linesDropped
    // pair indirectly: we test via the boolean `capClamped` field.
    {
        const QString raw = fixture(32, 80);
        const auto r =
            RemoteControl::trimScrollbackForGetText(raw,
                256 * 1024 * 1024);  // 256 MiB → clamped to 16 MiB
        expect(r.capClamped, "GT-6 cap-clamped flag set");
        expect(!r.truncated, "GT-6 small fixture still fits — no truncation");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcGetTextByteCap, GT6bClamp16MiB) {
    expect_reset();
    // GT-6b the clamp is to 16 MiB: 17 MiB of 1 KiB lines loses the first
    // 1025 lines, and the sentinel says so.
    {
        const QString line = QString(1023, QLatin1Char('q')) + QLatin1Char('\n');
        const QString raw = line.repeated(17 * 1024);
        const auto r = RemoteControl::trimScrollbackForGetText(raw,
                                                               32 * 1024 * 1024);
        expect(r.capClamped && r.truncated, "GT-6b over-ceiling input is trimmed");
        expect(r.text.startsWith("<truncated 1049600 bytes / 1025 lines>\n"),
               "GT-6b sentinel names what a 16 MiB cap drops");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcGetTextByteCap, GT7TruncatedFalseHappyPathAlwaysPresent) {
    expect_reset();
    // GT-7 truncated == false on happy path (always present).
    {
        const QString raw = fixture(10, 40);
        const auto r =
            RemoteControl::trimScrollbackForGetText(raw, 1 * 1024 * 1024);
        expect(!r.truncated,
               "GT-7 happy-path truncated flag is false (still present)");
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcGetTextByteCap, GT8LinesDroppedCountsCorrectly) {
    expect_reset();
    // GT-8 linesDropped counts correctly.
    // 100 lines of 100 chars (~10 KiB total). Cap at 5 KiB → drop
    // approximately the first 50 lines.
    {
        const QString raw = fixture(100, 100);
        const auto r = RemoteControl::trimScrollbackForGetText(raw, 5 * 1024);
        expect(r.truncated, "GT-8 cap tripped");
        expect(r.linesDropped >= 40 && r.linesDropped <= 60,
               (std::string("GT-8 linesDropped in expected range, got ")
                + std::to_string(r.linesDropped)).c_str());
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcGetTextByteCap, GT9ByteAccounting) {
    expect_reset();
    // GT-9 byte accounting: bytesDropped + kept_payload_bytes +
    // sentinel_bytes == original_utf8_bytes (within ±1 for the
    // newline-snap rounding).
    {
        const QString raw = fixture(200, 100);
        const qint64 origBytes = raw.toUtf8().size();
        const auto r = RemoteControl::trimScrollbackForGetText(raw, 5 * 1024);
        expect(r.truncated, "GT-9 cap tripped");
        // The sentinel is the first line of r.text up through the
        // first '\n'.
        const int nl = r.text.indexOf('\n');
        const qint64 sentinelBytes =
            r.text.left(nl + 1).toUtf8().size();
        const qint64 keptBytes =
            r.text.mid(nl + 1).toUtf8().size();
        const qint64 acctTotal =
            r.bytesDropped + keptBytes + sentinelBytes - sentinelBytes;
        // Original bytes = dropped + kept (sentinel is added on top,
        // so it doesn't enter the conservation equation).
        expect(r.bytesDropped + keptBytes == origBytes,
               (std::string("GT-9 bytes_dropped (")
                + std::to_string(r.bytesDropped) + ") + kept ("
                + std::to_string(keptBytes) + ") == orig ("
                + std::to_string(origBytes) + ")").c_str());
        (void)acctTotal;
    }
    EXPECT_EQ(0, expect_finish());
}

TEST(RcGetTextByteCap, GT10MultiByteUTF8CutSafety) {
    expect_reset();
    // GT-10 multi-byte UTF-8 cut safety. Scrollback contains CJK +
    // emoji; the \n snap means we never split a multi-byte sequence,
    // so the result must round-trip through QString::toUtf8 without
    // U+FFFD replacement characters appearing in the kept tail.
    {
        QString raw;
        for (int i = 0; i < 500; ++i) {
            raw += QStringLiteral("hello 日本語 🦀 line ");
            raw += QString::number(i);
            raw += '\n';
        }
        const auto r =
            RemoteControl::trimScrollbackForGetText(raw, 2 * 1024);
        expect(r.truncated, "GT-10 cap tripped");
        // Kept tail (post-sentinel) must contain the proper CJK
        // codepoints, no replacement chars.
        const int nl = r.text.indexOf('\n');
        const QString kept = r.text.mid(nl + 1);
        expect(!kept.contains(QChar(0xFFFD)),
               "GT-10 no U+FFFD in kept tail");
        expect(kept.contains(QStringLiteral("日本語")),
               "GT-10 CJK round-trip preserved");
    }
    EXPECT_EQ(0, expect_finish());
}

void verifyWI1CmdGetTextBodyReferencesMaxBytesExactly() {
    const std::string rc = ants_test::slurpRemoteControl();
    // Anchor on the cmdGetText body in remotecontrol.cpp.
    const size_t gtPos = rc.find("RemoteControl::cmdGetText");
    expect(gtPos != std::string::npos,
           "wiring anchor: cmdGetText definition present");
    if (gtPos == std::string::npos) return;
    // ANTS-1474 — brace-balanced body, not a fixed 3 KiB window.
    const std::string body =
        ants_test::slurpFunctionBody(rc, "RemoteControl::cmdGetText");
    // WI-1 — cmdGetText body references "max_bytes" exactly once
    // (the optional new request field).
    {
        size_t count = 0;
        size_t pos = 0;
        const std::string needle = "\"max_bytes\"";
        while ((pos = body.find(needle, pos)) != std::string::npos) {
            ++count; pos += needle.size();
        }
        expect(count == 1,
               (std::string("WI-1 expected 1 'max_bytes' literal in "
                            "cmdGetText body, found ")
                + std::to_string(count)).c_str());
    }
}

TEST(RcGetTextByteCap, WI1CmdGetTextBodyReferencesMaxBytesExactly) {
    expect_reset();
    verifyWI1CmdGetTextBodyReferencesMaxBytesExactly();
    EXPECT_EQ(0, expect_finish());
}

void verifyWI2DefaultCeilingConstantsPresentRemotecontrolH() {
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string hdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    // Anchor on the cmdGetText body in remotecontrol.cpp.
    const size_t gtPos = rc.find("RemoteControl::cmdGetText");
    expect(gtPos != std::string::npos,
           "wiring anchor: cmdGetText definition present");
    if (gtPos == std::string::npos) return;
    // WI-2 — default + ceiling constants present in remotecontrol.h
    // (the helper lives in the header inline alongside
    // filterControlChars).
    {
        expect(hdr.find("1 * 1024 * 1024") != std::string::npos
               || hdr.find("1048576") != std::string::npos,
               "WI-2a 1 MiB default cap constant present in header");
        expect(hdr.find("16 * 1024 * 1024") != std::string::npos
               || hdr.find("16777216") != std::string::npos,
               "WI-2b 16 MiB ceiling constant present in header");
    }
}

TEST(RcGetTextByteCap, WI2DefaultCeilingConstantsPresentRemotecontrolH) {
    expect_reset();
    verifyWI2DefaultCeilingConstantsPresentRemotecontrolH();
    EXPECT_EQ(0, expect_finish());
}

void verifyWI3CmdGetTextBodySetsOutTruncatedSo() {
    const std::string rc = ants_test::slurpRemoteControl();
    // Anchor on the cmdGetText body in remotecontrol.cpp.
    const size_t gtPos = rc.find("RemoteControl::cmdGetText");
    expect(gtPos != std::string::npos,
           "wiring anchor: cmdGetText definition present");
    if (gtPos == std::string::npos) return;
    // ANTS-1474 — brace-balanced body, not a fixed 3 KiB window.
    const std::string body =
        ants_test::slurpFunctionBody(rc, "RemoteControl::cmdGetText");
    // WI-3 — cmdGetText body sets out["truncated"] so the field is
    // always emitted.
    {
        expect(body.find("\"truncated\"") != std::string::npos,
               "WI-3 cmdGetText sets out[\"truncated\"]");
    }
}

TEST(RcGetTextByteCap, WI3CmdGetTextBodySetsOutTruncatedSo) {
    expect_reset();
    verifyWI3CmdGetTextBodySetsOutTruncatedSo();
    EXPECT_EQ(0, expect_finish());
}

void verifyWI4TrimCountsDroppedLinesWithoutCopying() {
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string hdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    // Anchor on the cmdGetText body in remotecontrol.cpp.
    const size_t gtPos = rc.find("RemoteControl::cmdGetText");
    expect(gtPos != std::string::npos,
           "wiring anchor: cmdGetText definition present");
    if (gtPos == std::string::npos) return;
    // WI-4 (ANTS-5093) — the trim counts dropped lines without copying the
    // dropped prefix. GT-1..GT-10 keep the counts themselves pinned.
    {
        const std::string trim = ants_test::slurpFunctionBody(
            ants_test::stripComments(hdr),
            "static inline GetTextTrim trimScrollbackForGetText(");
        expect(!trim.empty(), "WI-4 trimScrollbackForGetText body found");
        for (const char *copy : {"utf8.left(", "utf8.first(", "utf8.chopped(",
                                 "utf8.sliced(0", "utf8.mid(0", "utf8.chop("}) {
            expect(trim.find(copy) == std::string::npos,
                   (std::string("WI-4 the dropped prefix is not copied: ")
                    + copy).c_str());
        }
    }
}

TEST(RcGetTextByteCap, WI4TrimCountsDroppedLinesWithoutCopying) {
    expect_reset();
    verifyWI4TrimCountsDroppedLinesWithoutCopying();
    EXPECT_EQ(0, expect_finish());
}
