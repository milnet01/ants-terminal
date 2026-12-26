// Feature-conformance test for the read_region MCP tool (ANTS-2021).
// Behavioural invariants exercise the pure ReadRegion::extract helper;
// wiring invariants source-scrape the registration sites.
// See spec.md + docs/specs/ANTS-2021-read-region-mcp-tool-read.md.

#include "../../_support/expect.h"
#include "readregion.h"

#include <cstdio>
#include <string>

#include <gtest/gtest.h>

#include "claudeintegration.h"
#include "mcpprojection.h"
#include "../../_support/peak_memory.h"
#include "../../_support/srcgrep.h"
#include <QFile>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include "../../_support/testfiles.h"

#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef SRC_REMOTECONTROL_H_PATH
#error "SRC_REMOTECONTROL_H_PATH compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef ANTS_SOURCE_DIR
#error "ANTS_SOURCE_DIR compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

// Write `lines` (each gets a trailing \n) to a fresh file; return path.
QString writeFile(const QTemporaryDir &dir, const QString &name,
                  const QStringList &lines) {
    QString path = dir.path() + "/" + name;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    f.write(lines.join('\n').toUtf8());
    if (!lines.isEmpty()) f.write("\n");
    f.close();
    return path;
}

QStringList linesOf(const QJsonObject &env) {
    QStringList out;
    for (const auto &v : env.value("lines").toArray()) out << v.toString();
    return out;
}

const QStringList kFixture = {
    "line one",      // 1
    "line two",      // 2
    "line three",    // 3
    "line four",     // 4
    "line five",     // 5
};

ReadRegion::Options lineOpts(int start, int end) {
    ReadRegion::Options o; o.hasLine = true; o.startLine = start; o.endLine = end;
    return o;
}

// ANTS-6502 — `head`, then a 32 MiB run of NUL bytes with no newline: one
// line far over any cap. The run is a sparse hole, so it costs no disk.
QString writeHugeTail(const QTemporaryDir &dir, const QString &name,
                      const QByteArray &head) {
    QString path = dir.path() + "/" + name;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    f.write(head);
    if (!f.resize(qint64(32) * 1024 * 1024)) return {};
    return path;
}

}  // namespace

// W1 — wiring across the registration sites.
TEST(McpReadRegion, WiringContract) {
    expect_reset();
    const std::string rcHdr = ants_test::slurpFile(SRC_REMOTECONTROL_H_PATH);
    const std::string rcCpp = ants_test::stripComments(ants_test::slurpRemoteControl());
    const std::string ciCpp = ants_test::slurpClaudeIntegration();
    const std::string mwCpp = ants_test::stripComments(ants_test::slurpMainWindow());
    const std::string handler = ants_test::slurpFunctionBody(
        rcCpp, "RemoteControl::cmdReadRegion(const QJsonObject");
    const std::string schema = ants_test::mcpToolDescriptor(
        ants_test::toolSchemaPiecesText(ciCpp), "read_region");
    const std::string entry = ants_test::regionBetween(
        mwCpp, "registerToolProvider(\"read_region\"", "registerToolProvider(");
    const QString verb = QStringLiteral("read_region");

    expect(ants_test::contains(rcHdr, "cmdReadRegion(const QJsonObject &req)"), "W1 decl",
           "remotecontrol.h missing cmdReadRegion declaration");
    expect(ants_test::contains(handler, "ReadRegion::extract("),
           "W1 impl", "cmdReadRegion must call ReadRegion::extract");
    expect(ants_test::contains(handler, "PathValidation::validatePath("),
           "W1 pathvalidation", "cmdReadRegion must validate the path arg");
    expect(!schema.empty(), "W1 contract+schema",
           "claudeintegration.cpp missing read_region registration");
    expect(ClaudeIntegration::callerCwdContractFor(verb) ==
               ClaudeIntegration::CallerCwdContract::Required,
           "W1 Required", "read_region must be callerCwdContractFor → Required");
    expect(ClaudeIntegration::isEtagSupportedTool(verb),
           "W1 etag", "read_region must be in isEtagSupportedTool");

    const char *props[] = {
        "\"start_line\"", "\"end_line\"", "\"symbol\"", "\"max_bytes\"",
    };
    for (const char *p : props) {
        char label[64]; std::snprintf(label, sizeof label, "W1 prop %s", p);
        expect(ants_test::contains(schema, p), label, "read_region schema missing a property");
    }
    // ANTS-4524 — `fields=` needs no enrolment now; what read_region is still
    // a member of is the compaction table in mcpprojection.cpp.
    expect(mcp::isDefaultCompactTool(verb), "W1 compact",
           "mcpprojection.cpp's compaction table must include read_region");
    expect(ants_test::contains(entry, "&RemoteControl::cmdReadRegion"), "W1 dispatch",
           "the read_region registration must delegate to cmdReadRegion");
    EXPECT_EQ(0, expect_failures());
}

// B1 — line-range mode: exact slice, EOF clamp, effective echo (INV-1).
TEST(McpReadRegion, LineRange) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeFile(dir, "f.txt", kFixture);
    ASSERT_FALSE(p.isEmpty());

    const QJsonObject env = ReadRegion::extract(p, lineOpts(2, 4));
    EXPECT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("start_line").toInt(), 2);
    EXPECT_EQ(env.value("end_line").toInt(), 4);
    EXPECT_EQ(env.value("returned").toInt(), 3);
    const QStringList got = linesOf(env);
    ASSERT_EQ(got.size(), 3);
    EXPECT_EQ(got.at(0), "line two");
    EXPECT_EQ(got.at(2), "line four");

    // end_line clamps to EOF.
    const QJsonObject clamp = ReadRegion::extract(p, lineOpts(4, 99));
    EXPECT_TRUE(clamp.value("ok").toBool());
    EXPECT_EQ(clamp.value("end_line").toInt(), 5);  // clamped to last line
    EXPECT_EQ(clamp.value("returned").toInt(), 2);
}

// B2 — start past EOF → ok:true, empty (INV-1).
TEST(McpReadRegion, PastEof) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeFile(dir, "f.txt", kFixture);
    const QJsonObject env = ReadRegion::extract(p, lineOpts(10, 12));
    EXPECT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("returned").toInt(), 0);
    EXPECT_TRUE(env.value("lines").toArray().isEmpty());
}

// ANTS-6772 — a file that exists but cannot be opened is read_failed, not
// not_found; an absent one stays not_found.
TEST(McpReadRegion, Ants6772UnopenableFileIsReadFailed) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeFile(dir, "f.txt", kFixture);
    ASSERT_TRUE(QFile::setPermissions(p, QFileDevice::Permissions()));
    QFile probe(p);
    if (probe.open(QIODevice::ReadOnly))
        GTEST_SKIP() << "running with rights that open a mode-0 file";
    const QJsonObject env = ReadRegion::extract(p, lineOpts(1, 2));
    QFile::setPermissions(p, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(), QStringLiteral("read_failed"));
    const QJsonObject gone = ReadRegion::extract(dir.filePath("absent.txt"), lineOpts(1, 2));
    EXPECT_EQ(gone.value("code").toString(), QStringLiteral("not_found"));
}

// B3 — symbol-body mode resolves a qualified member definition (INV-2),
// the realistic "read Class::method" query. file_outline catches
// class/struct/namespace + Class::method forms.
TEST(McpReadRegion, SymbolBody) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QStringList src = {
        "struct Box {",                      // 1  (class outline)
        "    int side;",                     // 2
        "};",                                // 3
        "",                                  // 4
        "int Box::area() {",                 // 5  (Box::area outline)
        "    return side * side;",           // 6
        "}",                                 // 7
    };
    const QString p = writeFile(dir, "s.cpp", src);
    ReadRegion::Options o; o.symbol = "Box::area";
    const QJsonObject env = ReadRegion::extract(p, o);
    ASSERT_TRUE(env.value("ok").toBool()) << env.value("error").toString().toStdString();
    EXPECT_EQ(env.value("symbol").toString(), "Box::area");
    EXPECT_EQ(env.value("start_line").toInt(), 5);
    // Box::area is the last outline symbol → body runs to EOF.
    EXPECT_EQ(env.value("end_line").toInt(), 7);
    const QStringList got = linesOf(env);
    ASSERT_FALSE(got.isEmpty());
    EXPECT_TRUE(got.at(0).contains("Box::area"));
}

// ANTS-7443 (F440) — a CMake function ends at its endfunction(), the rule
// FileOutline::bodyEndFor gives function_sizes too. A `${ARGN}` holds
// balanced braces, so a brace scan stopped on the function's second line.
TEST(McpReadRegion, Ants7443CmakeFunctionEndsAtEndfunction) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QStringList src = {
        "function(add_bundle name)",                         // 1
        "    cmake_parse_arguments(B \"\" \"\" \"SOURCES\" ${ARGN})",  // 2
        "    add_executable(${name} ${B_SOURCES})",          // 3
        "endfunction()",                                     // 4
        "",                                                  // 5
        "set(UNRELATED 1)",                                  // 6
        "",                                                  // 7
        "function(other)",                                   // 8
        "endfunction()",                                     // 9
    };
    const QString p = writeFile(dir, "CMakeLists.txt", src);
    ReadRegion::Options o; o.symbol = "add_bundle";
    const QJsonObject env = ReadRegion::extract(p, o);
    ASSERT_TRUE(env.value("ok").toBool()) << env.value("error").toString().toStdString();
    EXPECT_EQ(env.value("start_line").toInt(), 1);
    EXPECT_EQ(env.value("end_line").toInt(), 4);
}

// ANTS-5991 — braces in a raw string spanning lines do not end or extend a body.
TEST(McpReadRegion, Ants5991RawStringSpanningLinesIsLiteral) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QStringList src = {
        "void h() {",              // 1
        "    auto s = R\"x(",       // 2
        "{",                       // 3
        ")\"",                     // 4
        ")x\";",                   // 5
        "}",                       // 6
        "",                        // 7
        "void after() {",          // 8
        "}",                       // 9
    };
    const QString p = writeFile(dir, "raw.cpp", src);
    ReadRegion::Options o; o.symbol = "h";
    const QJsonObject env = ReadRegion::extract(p, o);
    ASSERT_TRUE(env.value("ok").toBool()) << env.value("error").toString().toStdString();
    EXPECT_EQ(env.value("start_line").toInt(), 1);
    EXPECT_EQ(env.value("end_line").toInt(), 6);
}

// ANTS-3399 / ANTS-3404 — a bare method name resolves an unambiguous
// qualified outline entry via the suffix fallback (`area` → `Box::area`),
// so a caller that knows only the method name need not spell the class.
TEST(McpReadRegion, BareNameQualifiedSuffixMatch) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QStringList src = {
        "struct Box {",                      // 1
        "    int side;",                     // 2
        "};",                                // 3
        "",                                  // 4
        "int Box::area() {",                 // 5  outline: Box::area
        "    return side * side;",           // 6
        "}",                                 // 7
    };
    const QString p = writeFile(dir, "s.cpp", src);
    ReadRegion::Options o; o.symbol = "area";   // bare — no class qualifier
    const QJsonObject env = ReadRegion::extract(p, o);
    ASSERT_TRUE(env.value("ok").toBool())
        << env.value("error").toString().toStdString();
    EXPECT_EQ(env.value("start_line").toInt(), 5);
}

// ANTS-3434 (verification) — read_region symbol-mode via a BARE method name
// on a member whose out-of-line definition carries a TWO-WORD return type
// (`unsigned int Grid::cellCount`). Before ANTS-3433 that member was dropped
// from the outline entirely, so no name — bare or qualified — could resolve
// it and read_region returned symbol_not_found (the ANTS-3434 symptom). With
// ANTS-3433 keeping the outline entry, the ANTS-3399 suffix fallback resolves
// the bare name. This locks the two fixes together end-to-end.
TEST(McpReadRegion, BareNameTwoWordReturnTypeMember) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QStringList src = {
        "struct Grid {",                              // 1
        "    int rows;",                              // 2
        "};",                                         // 3
        "",                                           // 4
        "unsigned int Grid::cellCount() const {",     // 5  outline: Grid::cellCount
        "    return rows * rows;",                     // 6
        "}",                                          // 7
    };
    const QString p = writeFile(dir, "g.cpp", src);
    // Qualified name resolves...
    ReadRegion::Options oq; oq.symbol = "Grid::cellCount";
    const QJsonObject envq = ReadRegion::extract(p, oq);
    ASSERT_TRUE(envq.value("ok").toBool())
        << envq.value("error").toString().toStdString();
    EXPECT_EQ(envq.value("start_line").toInt(), 5);
    // ...and so does the BARE name via the suffix fallback.
    ReadRegion::Options ob; ob.symbol = "cellCount";
    const QJsonObject envb = ReadRegion::extract(p, ob);
    ASSERT_TRUE(envb.value("ok").toBool())
        << envb.value("error").toString().toStdString();
    EXPECT_EQ(envb.value("start_line").toInt(), 5);
}

// ANTS-3513 — the COMPLEMENT of ANTS-3399. When the flat outline indexes only
// the BARE identifier (a namespace free function, `AntsHelper::driftCheck`'s
// outline entry is bare `driftCheck`) but the caller PASTES the qualified name
// (the instinct from find_definition / grep output), the exact pass misses and
// — because the name contains `::` — the bare-suffix fallback is skipped, so
// the pre-fix code returned symbol_not_found. The qualified→bare tail fallback
// resolves it, so both spellings work.
TEST(McpReadRegion, QualifiedNameResolvesBareOutlineEntry) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QStringList src = {
        "namespace ns {",                    // 1  outline: ns (namespace)
        "int display() {",                   // 2  outline: display (bare)
        "    return 7;",                     // 3
        "}",                                 // 4
        "}",                                 // 5
    };
    const QString p = writeFile(dir, "n.cpp", src);
    // Bare name resolves (sanity: the outline entry is bare)...
    ReadRegion::Options ob; ob.symbol = "display";
    const QJsonObject envb = ReadRegion::extract(p, ob);
    ASSERT_TRUE(envb.value("ok").toBool())
        << envb.value("error").toString().toStdString();
    EXPECT_EQ(envb.value("start_line").toInt(), 2);
    // ...and so does the QUALIFIED paste via the tail fallback.
    ReadRegion::Options oq; oq.symbol = "ns::display";
    const QJsonObject envq = ReadRegion::extract(p, oq);
    ASSERT_TRUE(envq.value("ok").toBool())
        << envq.value("error").toString().toStdString();
    EXPECT_EQ(envq.value("start_line").toInt(), 2);
}

// ANTS-3513 — an ambiguous qualified paste (the bare tail matches two symbols)
// must still fall through to symbol_not_found, not silently pick one.
TEST(McpReadRegion, QualifiedNameAmbiguousTailRejected) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QStringList src = {
        "int A::run() { return 1; }",        // 1  outline: A::run
        "int B::run() { return 2; }",        // 2  outline: B::run
    };
    const QString p = writeFile(dir, "s.cpp", src);
    ReadRegion::Options o; o.symbol = "C::run";   // tail `run` matches A::run AND B::run
    const QJsonObject env = ReadRegion::extract(p, o);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(), "symbol_not_found");
}

// ANTS-3399 / ANTS-3404 — an AMBIGUOUS bare name (two classes share a method
// name) must NOT silently pick one; it falls through to symbol_not_found so
// the caller re-queries with the qualified name.
TEST(McpReadRegion, BareNameAmbiguousSuffixRejected) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QStringList src = {
        "int A::run() { return 1; }",        // 1  outline: A::run
        "int B::run() { return 2; }",        // 2  outline: B::run
    };
    const QString p = writeFile(dir, "s.cpp", src);
    ReadRegion::Options o; o.symbol = "run";    // matches A::run AND B::run
    const QJsonObject env = ReadRegion::extract(p, o);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(), "symbol_not_found");
}

// B4 — unknown symbol → symbol_not_found (INV-2).
TEST(McpReadRegion, SymbolNotFound) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeFile(dir, "s.cpp", {"int alpha() { return 1; }"});
    ReadRegion::Options o; o.symbol = "nope";
    const QJsonObject env = ReadRegion::extract(p, o);
    EXPECT_FALSE(env.value("ok").toBool());
    EXPECT_EQ(env.value("code").toString(), "symbol_not_found");
}

// B5 — selector exclusivity + range validity (INV-3).
TEST(McpReadRegion, SelectorExclusivity) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeFile(dir, "f.txt", kFixture);

    // Neither selector.
    ReadRegion::Options none;
    EXPECT_EQ(ReadRegion::extract(p, none).value("code").toString(), "bad_args");

    // Both selectors.
    ReadRegion::Options both = lineOpts(1, 2); both.symbol = "x";
    EXPECT_EQ(ReadRegion::extract(p, both).value("code").toString(), "bad_args");

    // start < 1 and end < start.
    EXPECT_EQ(ReadRegion::extract(p, lineOpts(0, 2)).value("code").toString(), "bad_args");
    EXPECT_EQ(ReadRegion::extract(p, lineOpts(4, 2)).value("code").toString(), "bad_args");
}

// B6 — byte cap keeps the head, stops early, clamps over ceiling (INV-8).
TEST(McpReadRegion, ByteCapHead) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeFile(dir, "f.txt", kFixture);

    // Tiny cap → only the head survives, truncated set, end_line < requested.
    ReadRegion::Options o = lineOpts(1, 5);
    o.maxBytes = 12;  // ~one "line one\n" (8 + 3 cost) fits, next would overflow
    const QJsonObject env = ReadRegion::extract(p, o);
    EXPECT_TRUE(env.value("ok").toBool());
    EXPECT_TRUE(env.value("truncated").toBool());
    EXPECT_GE(env.value("returned").toInt(), 1);
    EXPECT_LT(env.value("end_line").toInt(), 5);
    EXPECT_EQ(linesOf(env).at(0), "line one");  // head kept

    // Over-ceiling max_bytes sets bytes_cap_clamped.
    ReadRegion::Options big = lineOpts(1, 5);
    big.maxBytes = ReadRegion::kMaxBytesCeiling + 1;
    const QJsonObject benv = ReadRegion::extract(p, big);
    EXPECT_TRUE(benv.value("bytes_cap_clamped").toBool());
    EXPECT_FALSE(benv.value("truncated").toBool());  // whole small file fits
}

// ANTS-4700 — the per-line clip. The report's case is a region whose weight
// sits in a few very long lines: a 113-line slice of a hard-wrapped standard
// was 29,244 bytes of which six loop-log rows were 20,446, so a byte cap that
// keeps the head returned neither the structure nor the tail. Clipping per
// line, BEFORE the cap is charged, is what lets the later rows be reached.
TEST(McpReadRegion, Ants4700PerLineClipMakesRoomForMoreLines) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    // Three fat lines then three thin ones. Any head-keeping byte cap large
    // enough to reach the thin rows must otherwise carry the fat ones whole.
    QStringList body;
    for (int i = 0; i < 3; ++i)
        body << QStringLiteral("FAT%1 ").arg(i) + QString(400, QLatin1Char('x'));
    body << QStringLiteral("thin one") << QStringLiteral("thin two")
         << QStringLiteral("thin three");
    const QString p = writeFile(dir, "wide.txt", body);

    // Without the clip the cap is spent on the fat lines.
    ReadRegion::Options plain = lineOpts(1, 6);
    plain.maxBytes = 600;
    const QJsonObject bare = ReadRegion::extract(p, plain);
    ASSERT_TRUE(bare.value("ok").toBool());
    ASSERT_TRUE(bare.value("truncated").toBool())
        << "precondition: the cap must actually bite, or this proves nothing";
    const int bareReturned = bare.value("returned").toInt();
    EXPECT_FALSE(bare.contains("max_line_bytes"))
        << "no clip requested, so no clip keys";
    EXPECT_FALSE(bare.contains("lines_clipped"));

    // With it, the same cap reaches every line.
    ReadRegion::Options clip = lineOpts(1, 6);
    clip.maxBytes     = 600;
    clip.maxLineBytes = 60;
    const QJsonObject env = ReadRegion::extract(p, clip);
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_GT(env.value("returned").toInt(), bareReturned)
        << "the clip must make ROOM, not merely shorten what already fitted";
    EXPECT_EQ(env.value("returned").toInt(), 6);
    EXPECT_FALSE(env.value("truncated").toBool());
    EXPECT_EQ(env.value("max_line_bytes").toInt(), 60);
    EXPECT_EQ(env.value("lines_clipped").toInt(), 3)
        << "the three fat lines, and only those";

    // ANTS-4708's own lesson, applied here: hoist once and ASSERT the size
    // before indexing. The EXPECTs above are non-fatal, so on a build where
    // the clip does not fire this ran on to .at(3) of a one-element list and
    // SEGFAULTED the bundle -- which is what it did during this feature's own
    // red check. A crash reports that the binary died rather than which
    // assertion failed, and under a parallel run the surviving output is
    // whichever test happened to be writing.
    const QStringList got = linesOf(env);
    ASSERT_GE(got.size(), 4)
        << "only " << got.size() << " line(s) came back; the assertions below "
           "index into four";
    // The marker is the one workspace_search uses, and the clipped line still
    // carries its identity — the row label a caller recognises.
    const QString &first = got.at(0);
    EXPECT_TRUE(first.startsWith(QStringLiteral("FAT0 ")))
        << "got: " << first.toStdString();
    EXPECT_TRUE(first.endsWith(QChar(0x2026)))
        << "the clip marker must be U+2026, as max_match_bytes emits it";
    EXPECT_LE(first.toUtf8().size(), 60);
    // A thin line is untouched — no marker on something that already fitted.
    EXPECT_EQ(got.at(3), "thin one");
}

// ANTS-4700 — the range is the one `max_match_bytes` uses, and an out-of-range
// value is clamped and SAID SO, rather than silently becoming something else.
// ANTS-5281 — section mode exists so a caller need not know line numbers, and on
// a long append-only log it handed them back as the only route to the newest
// rows. The fixture has a following section: the tail must stop at the section's
// end, not the file's.
TEST(McpReadRegion, Ants5281SectionTailNeedsNoLineNumbers) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeFile(dir, "log.md",
        {"# Doc", "", "## Log", "| 1 |", "| 2 |", "| 3 |", "| 4 |", "", "## Next", "later"});

    ReadRegion::Options tail;
    tail.section   = QStringLiteral("Log");
    tail.tailLines = 3;
    const QJsonObject env = ReadRegion::extract(p, tail);
    ASSERT_TRUE(env.value("ok").toBool());
    EXPECT_EQ(env.value("start_line").toInt(), 6);
    EXPECT_EQ(env.value("end_line").toInt(), 8);
    EXPECT_EQ(env.value("lines").toArray().at(0).toString(), QStringLiteral("| 3 |"));
    EXPECT_FALSE(env.value("truncated").toBool());
    EXPECT_EQ(env.value("section_end_line").toInt(), 8);

    // More than the section holds: the whole section, never the line before it.
    tail.tailLines = 100;
    EXPECT_EQ(ReadRegion::extract(p, tail).value("start_line").toInt(), 3);

    // The other route: a head cut short says where the section really ends.
    ReadRegion::Options head;
    head.section  = QStringLiteral("Log");
    head.maxBytes = 12;
    const QJsonObject cut = ReadRegion::extract(p, head);
    EXPECT_TRUE(cut.value("truncated").toBool());
    EXPECT_LT(cut.value("end_line").toInt(), 8);
    EXPECT_EQ(cut.value("section_end_line").toInt(), 8);

    // Only a section has a tail worth naming without line numbers.
    ReadRegion::Options noSection = lineOpts(1, 4);
    noSection.tailLines = 2;
    EXPECT_EQ(ReadRegion::extract(p, noSection).value("code").toString(), QStringLiteral("bad_args"));
}

// INV-9 (ANTS-6502) — peak memory stays near max_bytes whatever the file's
// size. Each fixture ends in one 32 MiB line; every mode used to read that
// line, or the whole file, into memory before applying any cap.
TEST(McpReadRegion, Ants6502PeakMemoryStaysBounded) {
    ANTS_TEST_SKIP_UNDER_ASAN();
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString txt = writeHugeTail(dir, "a.txt", "first\n");
    const QString cpp = writeHugeTail(dir, "a.cpp", "void f() {\n");
    const QString md  = writeHugeTail(dir, "a.md", "# A\n\nbody\n");
    ASSERT_FALSE(txt.isEmpty() || cpp.isEmpty() || md.isEmpty());

    ReadRegion::Options sym; sym.symbol = QStringLiteral("f");
    ReadRegion::Options sec; sec.section = QStringLiteral("A");
    const struct { const char *mode; QString path; ReadRegion::Options opts; } cases[] = {
        {"line range", txt, lineOpts(1, 2)},
        {"symbol", cpp, sym},
        {"section", md, sec},
    };
    for (const auto &c : cases) {
        const int grew = ants_test::peakGrowthMiB([&] {
            const QJsonObject env = ReadRegion::extract(c.path, c.opts);
            return env.value("ok").toBool() && env.value("truncated").toBool();
        });
        EXPECT_NE(grew, 251) << c.mode << ": the read must succeed and say it was cut";
        EXPECT_GE(grew, 0) << c.mode << ": fork failed";
        EXPECT_LE(grew, 16) << c.mode << ": peak memory grew " << grew
                            << " MiB reading a 32 MiB line";
    }
}

TEST(McpReadRegion, Ants4700ClampsAndReportsTheLineCap) {
    QTemporaryDir dir; ASSERT_TRUE(dir.isValid());
    const QString p = writeFile(dir, "f.txt", kFixture);

    ReadRegion::Options low = lineOpts(1, 5);
    low.maxLineBytes = 1;
    const QJsonObject lenv = ReadRegion::extract(p, low);
    ASSERT_TRUE(lenv.value("ok").toBool());
    EXPECT_EQ(lenv.value("max_line_bytes").toInt(), ReadRegion::kMinLineBytes);
    EXPECT_TRUE(lenv.value("line_cap_clamped").toBool());
    // Below the floor a clipped line would be all marker and no content, which
    // is why there is a floor rather than an honest 1.
    EXPECT_EQ(lenv.value("lines_clipped").toInt(), 0)
        << "the fixture's lines are short; clamping must not invent clipping";

    ReadRegion::Options high = lineOpts(1, 5);
    high.maxLineBytes = ReadRegion::kMaxLineBytes + 1;
    const QJsonObject henv = ReadRegion::extract(p, high);
    EXPECT_EQ(henv.value("max_line_bytes").toInt(), ReadRegion::kMaxLineBytes);
    EXPECT_TRUE(henv.value("line_cap_clamped").toBool());
}

// ANTS-4394 — the `~global` sentinel is documented on read_region and
// read_regions.
//
// This one is a DOCUMENTATION defect, not a capability gap, and the
// difference is the whole finding: cmdReadRegion has resolved the sentinel
// through ants::expandGlobalConfigSentinel since it was written, exactly as
// file_outline (ANTS-1390) and doc_integrity (ANTS-3719) do. The schema never
// said so, so a session wanting § 5.4 of a global standard passed an absolute
// ~/.claude path with its PROJECT caller_cwd, got the correct `bad_path`
// refusal, concluded the verb could not reach the tree, and fell back to
// `Bash sed -n '405,430p'` — the raw-tool fallback the SessionStart hook
// exists to avoid, and a line-number guess against a file that shifts as it
// is edited, when `section=` is precisely the right tool.
//
// An undocumented capability is an absent one.
TEST(McpReadRegion, Ants4394GlobalSentinelIsDocumented) {
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string ci =
        ants_test::slurpClaudeIntegration();

    // The capability: both handlers resolve the sentinel.
    EXPECT_NE(ants_test::stripComments(ants_test::slurpFunctionBody(
                  rc, "RemoteControl::cmdReadRegion(const QJsonObject"))
                  .find("resolveRootOrGlobal(m_roots, req)"),
              std::string::npos)
        << "read_region must resolve its root with the ~global-aware helper";
    EXPECT_NE(ants_test::stripComments(
                  ants_test::slurpFunctionBody(rc, "QString resolveRootOrGlobal("))
                  .find("expandGlobalConfigSentinel("),
              std::string::npos)
        << "that helper resolves ~global through the shared sentinel";

    // The documentation, which is what was missing. Scoped to each verb's own
    // descriptor block so a mention in a sibling cannot satisfy it.
    // ANTS-3681 — each block runs to its own `tools.append(`.
    const std::string rrBlock = ants_test::regionBetween(
        ci, "rrTool[\"description\"]", "tools.append(");
    const std::string rrsBlock = ants_test::regionBetween(
        ci, "rrsTool[\"description\"]", "tools.append(");
    ASSERT_FALSE(rrBlock.empty());
    ASSERT_FALSE(rrsBlock.empty());
    EXPECT_NE(rrBlock.find("~global"), std::string::npos)
        << "read_region's schema must name the sentinel — a capability the "
           "schema does not mention is one callers do not have";
    EXPECT_NE(rrsBlock.find("~global"), std::string::npos)
        << "and read_regions' too, since it shares the resolution path";
}

// ANTS-6642 — with redactSecrets on, a token is blanked and every line of a
// private-key block reads [REDACTED:private_key], including a region that
// starts inside the block; `redacted` counts them. Off, the text is verbatim.
// The handler sets the switch from claude.mcp_redact_secrets per call.
TEST(McpReadRegion, Ants6642RedactsSecretsWhenAsked) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString token = "ghp_" + QString(36, QChar('a'));
    const QString kind = QStringLiteral("OPENSSH PRIVATE") + QStringLiteral(" KEY-----");
    const QStringList fixture = {
        "push with " + token,            // 1
        "plain line",                    // 2
        "-----BEGIN " + kind,            // 3
        "b3BlbnNzaC1rZXktdjEAAAAA",      // 4
        "-----END " + kind,              // 5
        "after",                         // 6
    };
    const QString p = writeFile(dir, "s.txt", fixture);
    const QString key = QStringLiteral("[REDACTED:private_key]");

    ReadRegion::Options on = lineOpts(1, 6);
    on.redactSecrets = true;
    const QJsonObject env = ReadRegion::extract(p, on);
    const QStringList got = linesOf(env);
    EXPECT_EQ(got.size(), 6) << "redaction must keep one line per line";
    EXPECT_FALSE(got.value(0).contains(token));
    EXPECT_TRUE(got.value(0).startsWith("push with [REDACTED:")) << got.value(0).toStdString();
    EXPECT_EQ(got.value(1), "plain line");
    EXPECT_EQ(got.value(2), key);
    EXPECT_EQ(got.value(3), key);
    EXPECT_EQ(got.value(4), key);
    EXPECT_EQ(got.value(5), "after");
    EXPECT_EQ(env.value("redacted").toInt(), 4);

    ReadRegion::Options inside = lineOpts(4, 6);
    inside.redactSecrets = true;
    const QJsonObject ienv = ReadRegion::extract(p, inside);
    EXPECT_EQ(linesOf(ienv), (QStringList{key, key, "after"}))
        << "a region starting inside a key block must not leak its body";
    EXPECT_EQ(ienv.value("redacted").toInt(), 2);

    const QJsonObject off = ReadRegion::extract(p, lineOpts(1, 6));
    EXPECT_EQ(linesOf(off), fixture);
    EXPECT_FALSE(off.contains("redacted"));
}

// ANTS-6642 — the handler sets the switch from the config key on each call.
TEST(McpReadRegion, Ants6642HandlerReadsTheRedactSwitch) {
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string body =
        ants_test::slurpFunctionBody(rc, "RemoteControl::cmdReadRegion(const QJsonObject");
    ASSERT_FALSE(body.empty()) << "cmdReadRegion body not found";
    EXPECT_NE(body.find("opts.redactSecrets = rcRedactSecrets()"),
              std::string::npos)
        << "read_region must take the switch from claude.mcp_redact_secrets";
}

// ANTS-7017 — the read keeps max_bytes + 1 (plus a look-ahead) of a line, so
// a BEGIN marker past that cut must still open the key block, and a token the
// cut splits must not leave its head behind the clip. Offset 4290 straddles
// the kept head at max_bytes 200 (200 + 1 + 4096 look-ahead); 100000 sits in
// a drained piece.
TEST(McpReadRegion, Ants7017KeyMarkerPastTheCutStillBlanks) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString kind = QStringLiteral("OPENSSH PRIVATE") + QStringLiteral(" KEY-----");
    const QString key = QStringLiteral("[REDACTED:private_key]");
    const QString body = QStringLiteral("b3BlbnNzaC1rZXktdjEAAAAA");
    for (const int offset : {4290, 100000}) {
        const QStringList fixture = {
            QString(offset, QChar('x')) + "-----BEGIN " + kind,   // 1
            body,                                                // 2
            "-----END " + kind,                                  // 3
            "after",                                             // 4
        };
        const QString p = writeFile(dir, QStringLiteral("k%1.txt").arg(offset), fixture);

        ReadRegion::Options from2 = lineOpts(2, 4);
        from2.maxBytes = 200;
        from2.redactSecrets = true;
        EXPECT_EQ(linesOf(ReadRegion::extract(p, from2)), (QStringList{key, key, "after"}))
            << "offset " << offset << ": a BEGIN past the cut must still blank the body";

        ReadRegion::Options from1 = lineOpts(1, 4);
        from1.maxBytes = 200;
        from1.redactSecrets = true;
        const QStringList got = linesOf(ReadRegion::extract(p, from1));
        ASSERT_EQ(got.size(), 4) << "offset " << offset;
        EXPECT_EQ(got[1], key) << "offset " << offset << ": the body leaked";
    }

    // A token the max_bytes + 1 cut would split: the clip must not keep its head.
    const QString token = "ghp_" + QString(36, QChar('a'));
    const QString p = writeFile(dir, "t.txt",
                                {QString(190, QChar('x')) + " " + token + " tail"});
    ReadRegion::Options o = lineOpts(1, 1);
    o.maxBytes = 200;
    o.redactSecrets = true;
    const QStringList got = linesOf(ReadRegion::extract(p, o));
    ASSERT_EQ(got.size(), 1);
    EXPECT_FALSE(got[0].contains("ghp_")) << got[0].toStdString();
}

// ANTS-7124 — a line cut at read time whose redaction shrinks it under
// max_bytes is still a cut line: " tail" was never read, so say truncated.
TEST(McpReadRegion, Ants7124RedactedCutLineSaysTruncated) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString jwt = QStringLiteral("eyJhbGciOiJIUzI1NiJ9.eyJ")
                        + QString(5000, QChar('a')) + "." + QString(100, QChar('b'));
    const QString p = writeFile(dir, "j.txt", {"pre " + jwt + " tail"});
    ReadRegion::Options o = lineOpts(1, 1);
    o.maxBytes = 200;
    o.redactSecrets = true;
    const QJsonObject env = ReadRegion::extract(p, o);
    const QStringList got = linesOf(env);
    ASSERT_EQ(got.size(), 1);
    ASSERT_FALSE(got[0].contains(QStringLiteral(" tail"))) << "setup: the line was not cut";
    EXPECT_TRUE(env.value(QStringLiteral("truncated")).toBool()) << got[0].toStdString();
}

// ANTS-7125 — what the 4 KiB look-ahead alone missed. A URL password whose
// '@' lies past it must not show its head in the clip, and a key-block
// marker longer than the 128-byte carry, split across the read's pieces,
// must still open the block. With max_bytes 200 the kept head is 4297 bytes
// and each later piece 65535, so offset 4147 straddles the first cut and
// 69682 the second; a 70000-byte label spans three pieces.
TEST(McpReadRegion, Ants7125LongSecretPastTheLookAheadStillBlanks) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());

    const QString url = writeFile(dir, "u.txt", {QString(180, QChar('x'))
        + " https://user:" + QString(5000, QChar('Q')) + "@host/repo tail"});
    ReadRegion::Options o = lineOpts(1, 1);
    o.maxBytes = 200;
    o.redactSecrets = true;
    QStringList got = linesOf(ReadRegion::extract(url, o));
    ASSERT_EQ(got.size(), 1);
    EXPECT_FALSE(got[0].contains("QQ")) << got[0].toStdString();
    EXPECT_TRUE(got[0].contains("https://user:")) << "the user and scheme stay";

    const QString key = QStringLiteral("[REDACTED:private_key]");
    const QString kind = QStringLiteral(" OPENSSH PRIVATE") + QStringLiteral(" KEY-----");
    struct Case { int offset; int label; };
    for (const Case c : {Case{4147, 300}, Case{69682, 300}, Case{4147, 70000}}) {
        const QString p = writeFile(dir, QStringLiteral("k%1_%2.txt").arg(c.offset).arg(c.label), {
            QString(c.offset, QChar('x')) + "-----BEGIN " + QString(c.label, QChar('A')) + kind,
            QStringLiteral("b3BlbnNzaC1rZXktdjEAAAAA"),
            "-----END" + kind,
            "after",
        });
        ReadRegion::Options from2 = lineOpts(2, 4);
        from2.maxBytes = 200;
        from2.redactSecrets = true;
        EXPECT_EQ(linesOf(ReadRegion::extract(p, from2)), (QStringList{key, key, "after"}))
            << "offset " << c.offset << " label " << c.label;
    }
}

// ANTS-7135 — a jwt that starts before the clip but whose kept bytes end
// inside it matches no scrub() rule, so the cut line blanks it from its
// header on. With max_bytes 200 the kept head is 4297 bytes: the cut lands
// in the header, in the payload, and 6 bytes into the signature, short of
// the 10 the jwt rule needs.
TEST(McpReadRegion, Ants7135LongJwtPastTheLookAheadStillBlanks) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString head = QString(180, QChar('x')) + " ";
    const QString shortPart = "eyJ" + QString(20, QChar('h'));
    const QStringList jwts = {
        "eyJ" + QString(5000, QChar('A')) + ".eyJpayload0123.sig0123456789",
        shortPart + ".eyJ" + QString(5000, QChar('P')) + ".sig0123456789",
        shortPart + ".eyJ" + QString(4082, QChar('P')) + "." + QString(40, QChar('S')),
    };
    for (int i = 0; i < jwts.size(); ++i) {
        const QString p = writeFile(dir, QStringLiteral("j%1.txt").arg(i),
                                    {head + jwts[i] + " tail"});
        ReadRegion::Options o = lineOpts(1, 1);
        o.maxBytes = 200;
        o.redactSecrets = true;
        const QJsonObject env = ReadRegion::extract(p, o);
        const QStringList got = linesOf(env);
        ASSERT_EQ(got.size(), 1) << "case " << i;
        EXPECT_EQ(got[0], head + "[REDACTED:jwt]") << "case " << i;
        EXPECT_EQ(env.value("redacted").toInt(), 1) << "case " << i;
    }
}

// ANTS-7149 — a cut line that is one long run of jwt headers which never
// complete. Rescanning the run from each header made this take over 30 s;
// skipping past the run takes milliseconds, so 5 s holds on a loaded machine.
// The token after the run is still found.
TEST(McpReadRegion, Ants7149LineOfOpenJwtHeadersScansFast) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString run = QStringLiteral("-eyJ").repeated(64 * 1024);
    const QString jwt = QStringLiteral("eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0.sig0123456789");
    const QString p = writeFile(dir, "r.txt", {run + " " + jwt + " " + QString(9000, QChar('.'))});
    ReadRegion::Options o = lineOpts(1, 1);
    o.maxBytes = int(run.size()) + 200;
    o.redactSecrets = true;
    QElapsedTimer timer;
    timer.start();
    const QStringList got = linesOf(ReadRegion::extract(p, o));
    EXPECT_LT(timer.elapsed(), 5000);
    ASSERT_EQ(got.size(), 1);
    EXPECT_TRUE(got[0].startsWith(run + " [REDACTED:jwt] ."));
}

// ANTS-7137 — a cut line packed with alternating key-block markers. Inside a
// block, END..BEGIN keeps the block open; outside, END..BEGIN..END is itself
// a key line and leaves the block closed. Keeping only the first marker runs
// gets the first wrong, and keeping only the last marker the second
// (ANTS-7146). A 32 MiB such line must not raise peak memory past INV-9's
// bound, as every marker on it collected used to.
TEST(McpReadRegion, Ants7137LinePackedWithKeyMarkersStaysBounded) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QByteArray kind = QByteArray("OPENSSH PRIVATE") + " KEY-----";
    const QByteArray begin = "-----BEGIN " + kind;
    const QByteArray end = "-----END " + kind;
    const QString key = QStringLiteral("[REDACTED:private_key]");
    // `lines`, with `packed` replaced by `size` bytes of END BEGIN pairs.
    const auto write = [&](const QString &name, const QList<QByteArray> &lines,
                           qint64 size, bool endLast) {
        const QString path = dir.path() + "/" + name;
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return QString();
        const QByteArray pair = end + " " + begin + " ";
        for (const QByteArray &l : lines) {
            if (l == "packed") {
                for (qint64 n = 0; n < size; n += pair.size()) f.write(pair);
                if (endLast) f.write(end);
            } else {
                f.write(l);
            }
            f.write("\n");
        }
        return path;
    };
    const QList<QByteArray> inBlock = {begin, "b3BlbnNzaC1r", "packed", "ZXktdjEAAAAA",
                                       end, "after"};
    const QStringList inBlockWant = {key, key, key, key, "after"};
    ReadRegion::Options o = lineOpts(2, 6);
    o.maxBytes = 200;
    o.redactSecrets = true;

    const QString small = write("in.txt", inBlock, 200000, false);
    ASSERT_FALSE(small.isEmpty());
    EXPECT_EQ(linesOf(ReadRegion::extract(small, o)), inBlockWant)
        << "a packed line ending in BEGIN keeps the block open";

    const QString out = write("out.txt", {"plain", "packed", "plain too"}, 200000, true);
    ASSERT_FALSE(out.isEmpty());
    ReadRegion::Options o2 = lineOpts(1, 3);
    o2.maxBytes = 200;
    o2.redactSecrets = true;
    EXPECT_EQ(linesOf(ReadRegion::extract(out, o2)), (QStringList{"plain", key, "plain too"}))
        << "a packed line ending in END leaves no block open";

#ifndef ANTS_TEST_UNDER_ASAN
    const QString big = write("big.txt", inBlock, qint64(32) * 1024 * 1024, false);
    ASSERT_FALSE(big.isEmpty());
    const int grew = ants_test::peakGrowthMiB([&] {
        return linesOf(ReadRegion::extract(big, o)) == inBlockWant;
    });
    EXPECT_NE(grew, 251) << "the packed line must still redact";
    EXPECT_GE(grew, 0) << "fork failed";
    EXPECT_LE(grew, 16) << "peak memory grew " << grew << " MiB reading a 32 MiB line";
#endif
}

// ANTS-7138 — a key-block marker in a markdown inline code span is prose: a
// quoted BEGIN opens no block, so the lines after it read verbatim, and a
// quoted END inside a real block does not close it. A backtick only before
// the marker is no span, so that marker still opens a block.
TEST(McpReadRegion, Ants7138MarkerInInlineCodeIsProse) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString key = QStringLiteral("[REDACTED:private_key]");
    const QString pgp = QStringLiteral("PGP PRIVATE") + QStringLiteral(" KEY BLOCK-----");
    const QString rsa = QStringLiteral("RSA PRIVATE") + QStringLiteral(" KEY-----");
    const QStringList fixture = {
        "armour opens with `-----BEGIN " + pgp + "` in a doc",   // 1
        "later prose",                                          // 2
        "-----BEGIN " + rsa,                                    // 3
        "MIIEkeybodyone",                                       // 4
        "see `-----END " + rsa + "` here",                      // 5
        "MIIEkeybodytwo",                                       // 6
        "-----END " + rsa,                                      // 7
        "after",                                                // 8
        "a stray ` then -----BEGIN " + rsa,                     // 9
        "MIIEkeybodythree",                                     // 10
    };
    const QString p = writeFile(dir, "q.md", fixture);
    ReadRegion::Options on = lineOpts(1, 10);
    on.redactSecrets = true;
    EXPECT_EQ(linesOf(ReadRegion::extract(p, on)),
              (QStringList{fixture[0], "later prose", key, key, key, key, key,
                           "after", key, key}));
}

// ANTS-7147 — on a cut line too, a key-block marker in an inline code span is
// prose: a quoted BEGIN opens no block and a quoted END does not close a real
// one. A backtick only before the marker is no span, so that marker still
// opens a block. The markers straddle the kept head (offset 4290) or sit in
// a drained piece (offset 100000), at max_bytes 200.
TEST(McpReadRegion, Ants7147QuotedMarkerOnACutLineIsProse) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString kind = QStringLiteral("RSA PRIVATE") + QStringLiteral(" KEY-----");
    const QString key = QStringLiteral("[REDACTED:private_key]");
    for (const int offset : {4290, 100000}) {
        const QString pad(offset, QChar('x'));
        ReadRegion::Options o = lineOpts(1, 6);
        o.maxBytes = 200;
        o.redactSecrets = true;

        const QString opens = writeFile(dir, QStringLiteral("qo%1.md").arg(offset),
            {pad + " see `-----BEGIN " + kind + "` here", "later prose"});
        ReadRegion::Options from2 = lineOpts(2, 2);
        from2.maxBytes = 200;
        from2.redactSecrets = true;
        EXPECT_EQ(linesOf(ReadRegion::extract(opens, from2)), (QStringList{"later prose"}))
            << "offset " << offset << ": a quoted BEGIN on a cut line opened a block";

        const QString closes = writeFile(dir, QStringLiteral("qc%1.md").arg(offset), {
            "-----BEGIN " + kind, "MIIEkeybodyone", pad + " see `-----END " + kind + "` here",
            "MIIEkeybodytwo", "-----END " + kind, "after"});
        EXPECT_EQ(linesOf(ReadRegion::extract(closes, o)),
                  (QStringList{key, key, key, key, key, "after"}))
            << "offset " << offset << ": a quoted END on a cut line closed a real block";

        const QString stray = writeFile(dir, QStringLiteral("qs%1.md").arg(offset),
            {pad + " a stray ` then -----BEGIN " + kind, "MIIEkeybodythree"});
        EXPECT_EQ(linesOf(ReadRegion::extract(stray, o)), (QStringList{key, key}))
            << "offset " << offset << ": a BEGIN after a lone backtick must still open a block";
    }
}

// ANTS-7146 — a line's last key-block marker decides whether a block is open
// after it. Outside a block, BEGIN..END..BEGIN opens one, so the body after
// it is blanked; inside, END..BEGIN..END closes it, so the line after it
// reads verbatim. Each case on a short line, and on a cut line with
// max_bytes 200 whose markers straddle the kept head (offset 4290) or sit in
// a drained piece (offset 100000).
TEST(McpReadRegion, Ants7146LastKeyMarkerDecidesTheBlock) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString kind = QStringLiteral("OPENSSH PRIVATE") + QStringLiteral(" KEY-----");
    const QString begin = "-----BEGIN " + kind;
    const QString end = "-----END " + kind;
    const QString key = QStringLiteral("[REDACTED:private_key]");
    for (const int offset : {0, 4290, 100000}) {
        const QString pad(offset, QChar('x'));
        const QString opens = writeFile(dir, QStringLiteral("o%1.txt").arg(offset), {
            pad + begin + " MIIEold " + end + " " + begin,   // 1
            "MIIEkeybodyone",                               // 2
            end,                                            // 3
            "after",                                        // 4
        });
        const QString closes = writeFile(dir, QStringLiteral("c%1.txt").arg(offset), {
            begin,                                          // 1
            "MIIEkeybodytwo",                               // 2
            pad + end + " " + begin + " MIIEnew " + end,    // 3
            "after",                                        // 4
        });
        ReadRegion::Options o = lineOpts(1, 4);
        o.maxBytes = 200;
        o.redactSecrets = true;
        EXPECT_EQ(linesOf(ReadRegion::extract(opens, o)), (QStringList{key, key, key, "after"}))
            << "offset " << offset << ": BEGIN..END..BEGIN must leave the block open";
        EXPECT_EQ(linesOf(ReadRegion::extract(closes, o)), (QStringList{key, key, key, "after"}))
            << "offset " << offset << ": END..BEGIN..END must leave the block closed";
    }
}
