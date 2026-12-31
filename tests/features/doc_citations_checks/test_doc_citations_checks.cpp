#include "../../_support/expect.h"
#include "../doc_citations/fixture.h"
#include "remotecontrol.h"

#include <gtest/gtest.h>

ANTS_TEST_SCOPE();

using namespace doccit_test;

TEST(DocCitationsChecks, FullRange) {
    Fixture f;
    f.write("src/a.cpp", "first\nsecond\n");
    const QString doc = f.doc("`first` at `src/a.cpp:1-2`\nsrc/a.cpp:1\nplain\n");
    const QJsonArray checks{QJsonObject{{"doc_line", 1}, {"substring", "econ"}},
                            QJsonObject{{"doc_line", 2}, {"substring", "second"}},
                            QJsonObject{{"doc_line", 3}, {"substring", "absent"}}};
    auto opts = RemoteControl::docCitationsClampOptions({{"expect", checks}});
    opts.maxRangeLines = 1;
    opts.maxTextBytes = 5;
    const auto r = DocCitations::check(f.root, doc, opts);
    expect_reset();
    expect(cite(r, 0)["anchor_found"].toBool() && cite(r, 0)["expect_found"].toBool(),
           "INV-1: matches beyond the emitted lines and byte clip", render(r));
    expect(cite(r, 1)["expect_found"] == QJsonValue(false),
           "INV-1: outside the range is false", render(r));
    opts.offset = 1;
    const auto page = DocCitations::check(f.root, doc, opts);
    expect(page["expect_unmatched"].toArray() == QJsonArray{3},
           "INV-1: only the line with no citation is unmatched", render(page));
    EXPECT_EQ(0, expect_failures());
}

TEST(DocCitationsChecks, Validate) {
    Fixture f;
    f.write("docs/a.md", "plain");
    const auto validate = [&](QJsonValue checks, QString path = "docs/a.md") {
        return RemoteControl::docCitationsValidate(f.root, {{"path", path}, {"expect", checks}});
    };
    const QJsonObject good{{"doc_line", 1}, {"substring", "word"}};
    QJsonArray many;
    for (int i = 0; i < 101; ++i) many.append(good);
    const QJsonArray invalid{false, QJsonArray{1}, QJsonArray{QJsonObject{}},
        QJsonArray{QJsonObject{{"doc_line", 1.5}, {"substring", "x"}}},
        QJsonArray{QJsonObject{{"doc_line", 0}, {"substring", "x"}}},
        QJsonArray{QJsonObject{{"doc_line", 1}, {"substring", ""}}},
        QJsonArray{QJsonObject{{"doc_line", 1}, {"substring", QString(501, 'x')}}}, many};
    expect_reset();
    for (const auto &v : invalid)
        expect(validate(v)["code"] == "bad_args", "INV-2: malformed expect",
               render({{"expect", v}}));
    expect(validate(QJsonArray{}, "docs")["code"] == "bad_args",
           "INV-2: directory rejects even an empty expect");
    expect(validate(QJsonArray{good}).isEmpty(), "INV-2: valid file request");
    EXPECT_EQ(0, expect_failures());
}

TEST(DocCitationsChecks, Digest) {
    Fixture f;
    f.write("src/a.cpp", "present\n");
    f.write("docs/z.md", "`:1` src/a.cpp:2\n");
    f.write("docs/n/a.md", "src/a.cpp:1\n`gone` at `src/a.cpp:1`\n");
    f.write("docs/.hidden/a.md", "src/a.cpp:3");
    f.write("docs/b.txt", "src/a.cpp:4");
    const auto docs = RemoteControl::docIntegrityEnumerate(f.root, "docs", {});
    DocCitations::Options opts;
    opts.maxCitations = 1;
    const auto r = DocCitations::digest(f.root, docs, opts);
    const QJsonArray rows = r["stale"].toArray();
    expect_reset();
    expect(r["checked_docs"] == 2 && r["count"] == 4 && r["counts"]["ok"] == 2
               && r["counts"]["out_of_range"] == 1 && r["counts"]["unresolved"] == 1
               && r["total"] == 3 && r["truncated"].toBool(),
           "INV-3: cap limits rows only", render(r));
    const QJsonObject first{{"doc", "docs/n/a.md"}, {"doc_line", 2},
                            {"raw", "src/a.cpp:1"}, {"reason", "anchor_missing"}};
    expect(rows == QJsonArray{first} && !render(r).contains("present"),
           "INV-3: first stale row only, no source text", render(r));
    opts.maxCitations = 3;
    const auto all = DocCitations::digest(f.root, docs, opts);
    expect(!all["truncated"].toBool(true) && all["stale"][1]["reason"] == "unresolved"
               && all["stale"][2]["reason"] == "out_of_range",
           "INV-3: unresolved and out of range are distinct", render(all));
    const auto empty = DocCitations::digest(f.root, {}, opts);
    expect(empty["counts"]["ok"] == 0 && empty["counts"]["unresolved"] == 0,
           "INV-3: an empty directory still has status counts", render(empty));
    EXPECT_EQ(0, expect_failures());
}

TEST(DocCitationsChecks, SkippedDocuments) {
    Fixture f;
    f.write("docs/bad.md", QByteArray(1, char(0xff)));
    f.write("docs/large.md", "123456789");
    f.write("docs/ok.md", "`:1`");
    const auto docs = RemoteControl::docIntegrityEnumerate(f.root, "docs", {});
    DocCitations::Options opts;
    opts.maxDocBytes = 8;
    const QJsonObject bad{{"path", "docs/bad.md"}, {"reason", "invalid_utf8"}};
    const QJsonObject large{{"path", "docs/large.md"}, {"reason", "too_large"}};
    const auto all = DocCitations::digest(f.root, docs, opts);
    expect_reset();
    expect(all["skipped"] == QJsonArray{bad, large} && all["checked_docs"] == 1
               && all["skipped_docs"] == 2 && all["truncated"].toBool(),
           "INV-4: identify both skipped documents and keep scanning", render(all));
    opts.maxCitations = 1;
    const auto capped = DocCitations::digest(f.root, docs, opts);
    expect(capped["skipped"] == QJsonArray{bad} && capped["skipped_docs"] == 2
               && capped["stale"].toArray().size() == 1,
           "INV-4: cap skipped separately from stale and preserve the total", render(capped));
    EXPECT_EQ(0, expect_failures());
}
