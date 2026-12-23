// ANTS-1882 — roadmap_query per-section ETag invariance.
// Source-grep + pure-function tests.

#include "../../_support/expect.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "remotecontrol.h"

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <string>

#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {


bool contains(const std::string &hay, const std::string &needle) {
    return hay.find(needle) != std::string::npos;
}


// Section "alpha" is clean; ANTS-9502 is duplicated inside "beta" only.
const QByteArray kDupInBeta =
    "# Roadmap\n\n## Alpha\n\n"
    "- \xF0\x9F\x93\x8B [ANTS-9501] **One.**\n\n"
    "## Beta\n\n"
    "- \xF0\x9F\x93\x8B [ANTS-9502] **Two.**\n"
    "- \xF0\x9F\x93\x8B [ANTS-9502] **Two again.**\n";

// The `slug` section of `md`, written under `dir`. The whole file is read
// first: only that fills the duplicate list a section reply draws on.
QJsonObject sectionReply(const QTemporaryDir &dir, const QByteArray &md,
                         const char *slug) {
    QFile f(dir.filePath(QStringLiteral("ROADMAP.md")));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    f.write(md);
    f.close();
    RemoteControl rc(nullptr);
    rc.cmdRoadmapQuery({{QStringLiteral("caller_cwd"), dir.path()}});
    return rc.cmdRoadmapQuery({{QStringLiteral("caller_cwd"), dir.path()},
                               {QStringLiteral("section"),
                                QString::fromLatin1(slug)}}).object();
}

}  // namespace

// INV-1 — filter helper signature + contract (source-grep, since the
// helper lives in remotecontrol.cpp's anonymous namespace).
TEST(roadmap_query_per_section_etag, Inv1FilterContract) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // Helper definition with the expected signature.
    expect(contains(cpp,
        "QJsonArray rcFilterDuplicateIdsForSection(const QJsonArray "
        "&dupes,"),
           "INV-1: helper signature matches "
           "(const QJsonArray &dupes, const QString &sectionSlug)");
    // Returns empty on empty inputs.
    expect(contains(cpp, "dupes.isEmpty() || sectionSlug.isEmpty()"),
           "INV-1: empty-input guard returns empty QJsonArray");
    // Iterates occurrences[] and keys on section_slug equality.
    expect(contains(cpp, "occurrences"),
           "INV-1: filter walks the entry's occurrences[] array");
    expect(contains(cpp, "section_slug"),
           "INV-1: filter compares each occurrence's section_slug");
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QJsonObject alpha = sectionReply(dir, kDupInBeta, "alpha");
    ASSERT_TRUE(alpha.value(QStringLiteral("ok")).toBool());
    EXPECT_FALSE(alpha.contains(QStringLiteral("duplicate_ids")));
    const QJsonArray beta = sectionReply(dir, kDupInBeta, "beta")
                                .value(QStringLiteral("duplicate_ids")).toArray();
    ASSERT_EQ(beta.size(), 1);
    EXPECT_EQ(beta.at(0).toObject().value(QStringLiteral("id")).toString(),
              QStringLiteral("ANTS-9502"));
    EXPECT_EQ(0, expect_failures());
}

// INV-2 — section path uses the filter.
TEST(roadmap_query_per_section_etag, Inv2SectionPathFilters) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    expect(contains(cpp, "rcFilterDuplicateIdsForSection("),
           "INV-2: filter helper called somewhere in remotecontrol.cpp");
    // Anchor: section path's call site references sec->slug.
    expect(contains(cpp,
        "rcFilterDuplicateIdsForSection(\n            rc.m_roadmapCacheDuplicateIds, sec->slug)") ||
        contains(cpp,
        "rcFilterDuplicateIdsForSection(rc.m_roadmapCacheDuplicateIds, sec->slug)"),
           "INV-2: section path calls filter with sec->slug");
    EXPECT_EQ(0, expect_failures());
}

// INV-3 — guard on the non-empty gate at the section-path call site.
TEST(roadmap_query_per_section_etag, Inv3SectionResponseInvariantUnderUnrelatedEdit) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // The new code emits duplicate_ids only when the scoped array is
    // non-empty (matches the existing emptiness-gate for the bare
    // cache field). This keeps the envelope absent on the common
    // "no duplicates touching this section" path → byte-identity
    // across unrelated edits.
    expect(contains(cpp, "if (!scoped.isEmpty())"),
           "INV-3: section path's scoped emit guarded on non-empty");
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QJsonObject before = sectionReply(dir, kDupInBeta, "alpha");
    const QJsonObject again = sectionReply(
        dir, kDupInBeta + "- \xF0\x9F\x93\x8B [ANTS-9503] **New work.**\n"
                          "- \xF0\x9F\x93\x8B [ANTS-9503] **A collision.**\n",
        "alpha");
    ASSERT_TRUE(before.value(QStringLiteral("ok")).toBool());
    EXPECT_EQ(QJsonDocument(again).toJson(), QJsonDocument(before).toJson());
    EXPECT_EQ(0, expect_failures());
}

// INV-4 — the roadmap-wide shapes (section_index, export) still emit the
// unscoped duplicate_ids; ANTS-7350 scoped the list and id/ids replies.
TEST(roadmap_query_per_section_etag, Inv4FullFilePathUnchanged) {
    expect_reset();
    const std::string cpp = ants_test::slurpRemoteControl();
    // Count the bare-cache assignments:
    //   out["duplicate_ids"] = m_roadmapCacheDuplicateIds;
    // At least 2: section_index and export.
    int hits = 0;
    size_t pos = 0;
    const std::string needle = "out[\"duplicate_ids\"] = rc.m_roadmapCacheDuplicateIds";
    while ((pos = cpp.find(needle, pos)) != std::string::npos) {
        ++hits;
        pos += needle.size();
    }
    expect(hits >= 2,
           "INV-4: at least two unscoped emit sites remain "
           "(section_index + export)");
    EXPECT_EQ(0, expect_failures());
}
