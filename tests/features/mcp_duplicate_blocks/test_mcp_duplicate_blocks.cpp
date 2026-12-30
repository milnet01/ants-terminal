// ANTS-5785 — duplicate_blocks. Contract: spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

#include "duplicateblocks.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QHashSeed>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QTemporaryDir>

#include <fstream>
#include <memory>
#include <sstream>
#include "../../_support/testfiles.h"

namespace {

void writeFile(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(bytes);
}

// Six compared lines: the lone `}` is not compared.
const QByteArray kBlock =
    "int total = 0;\n"
    "for (int i = 0; i < n; ++i) {\n"
    "    total += values[i] * weight;\n"
    "    if (total > limit) break;\n"
    "    log(total);\n"
    "}\n"
    "return total;\n";

// kBlock with its fourth compared line edited.
const QByteArray kDrifted =
    "int total = 0;\n"
    "for (int i = 0; i < n; ++i) {\n"
    "    total += values[i] * weight;\n"
    "    if (total >= cap) return -1;\n"
    "    log(total);\n"
    "}\n"
    "return total;\n";

// kBlock with every name changed.
const QByteArray kRenamed =
    "int sum = 0;\n"
    "for (int j = 0; j < count; ++j) {\n"
    "    sum += data[j] * factor;\n"
    "    if (sum > cap) break;\n"
    "    trace(sum);\n"
    "}\n"
    "return sum;\n";

// A five-line block, smaller than kBlock.
const QByteArray kSmall =
    "auto a = open(path);\n"
    "if (!a.ok()) return fail(a);\n"
    "auto b = parse(a.text());\n"
    "store(b);\n"
    "notify(b.size());\n";

// Two unique lines, a comment, then `body`: the body's first line is line 4.
QByteArray wrap(const char *tag, const QByteArray &body) {
    return QByteArray("int ") + tag + "_head();\nint " + tag + "_neck();\n// note\n" + body
         + "int " + tag + "_tail();\n";
}

QTemporaryDir *dirWith(const QMap<QString, QByteArray> &files) {
    auto *dir = new QTemporaryDir;
    for (auto it = files.cbegin(); it != files.cend(); ++it) writeFile(dir->filePath(it.key()), it.value());
    return dir;
}

QJsonObject call(const QTemporaryDir &dir, const QJsonObject &args = {}) {
    return DuplicateBlocks::run(QFileInfo(dir.path()).canonicalFilePath(), args);
}

QJsonArray groups(const QJsonObject &r) { return r.value(QStringLiteral("groups")).toArray(); }

// INV-5 over any reply: no two sites of a group overlap in one file.
bool sitesOverlap(const QJsonObject &r) {
    for (const QJsonValue gv : groups(r)) {
        const QJsonArray sites = gv.toObject().value(QStringLiteral("sites")).toArray();
        for (int i = 0; i < sites.size(); ++i)
            for (int j = i + 1; j < sites.size(); ++j) {
                const QJsonObject a = sites.at(i).toObject(), b = sites.at(j).toObject();
                if (a.value(QStringLiteral("file")) != b.value(QStringLiteral("file"))) continue;
                if (a.value(QStringLiteral("start")).toInt() <= b.value(QStringLiteral("end")).toInt()
                    && b.value(QStringLiteral("start")).toInt() <= a.value(QStringLiteral("end")).toInt())
                    return true;
            }
    }
    return false;
}

} // namespace

TEST(DuplicateBlocks, Inv1ExactCopiesFormAGroup) {
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", wrap("a", kBlock)},
                                                {"src/b.cpp", wrap("b", kBlock)}}));
    const QJsonObject r = call(*dir);
    ASSERT_TRUE(r.value(QStringLiteral("ok")).toBool()) << QJsonDocument(r).toJson().constData();
    ASSERT_EQ(groups(r).size(), 1) << QJsonDocument(r).toJson().constData();
    const QJsonObject g = groups(r).first().toObject();
    EXPECT_EQ(g.value(QStringLiteral("lines")).toInt(), 6);
    EXPECT_EQ(g.value(QStringLiteral("copies")).toInt(), 2);
    EXPECT_FALSE(g.value(QStringLiteral("diverged")).toBool());
    EXPECT_FALSE(g.value(QStringLiteral("finding_shape")).toBool());
    const QJsonObject site = g.value(QStringLiteral("sites")).toArray().first().toObject();
    EXPECT_EQ(site.value(QStringLiteral("file")).toString(), QStringLiteral("src/a.cpp"));
    EXPECT_EQ(site.value(QStringLiteral("start")).toInt(), 4);
    EXPECT_EQ(site.value(QStringLiteral("end")).toInt(), 10);
}

// ANTS-6628 — copies that open with three identical lines: the seed made of
// those lines is skipped, so the match starts at the next seed rather than
// never being reported.
TEST(DuplicateBlocks, Inv1CopiesAfterARepeatedLineFormAGroup) {
    const QByteArray body = QByteArray("x();\nx();\nx();\n") + kBlock;
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", wrap("a", body)},
                                                {"src/b.cpp", wrap("b", body)}}));
    const QJsonObject r = call(*dir);
    ASSERT_EQ(groups(r).size(), 1) << QJsonDocument(r).toJson().constData();
    const QJsonObject g = groups(r).first().toObject();
    EXPECT_EQ(g.value(QStringLiteral("copies")).toInt(), 2);
    EXPECT_GE(g.value(QStringLiteral("lines")).toInt(), 6);
}

TEST(DuplicateBlocks, Inv2DivergedCopiesStayOneGroup) {
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", wrap("a", kBlock)},
                                                {"src/d.cpp", wrap("d", kDrifted)}}));
    const QJsonObject r = call(*dir);
    ASSERT_EQ(groups(r).size(), 1) << QJsonDocument(r).toJson().constData();
    const QJsonObject g = groups(r).first().toObject();
    EXPECT_TRUE(g.value(QStringLiteral("diverged")).toBool());
    EXPECT_TRUE(g.value(QStringLiteral("finding_shape")).toBool());
    EXPECT_EQ(g.value(QStringLiteral("lines")).toInt(), 5);
    QStringList diff;
    for (const QJsonValue v : g.value(QStringLiteral("diff")).toArray())
        diff.append(v.toObject().value(QStringLiteral("text")).toString());
    EXPECT_TRUE(diff.contains(QStringLiteral("if (total >= cap) return -1;")));
    EXPECT_TRUE(diff.contains(QStringLiteral("if (total > limit) break;")));

    EXPECT_TRUE(groups(call(*dir, {{QStringLiteral("similarity"), 0.9}})).isEmpty())
        << "5 of 6 is under 0.9";
}

// Two long copies differing on every tenth line: 48 changed lines, 20 listed.
TEST(DuplicateBlocks, Inv2DiffIsCapped) {
    QByteArray a, b;
    for (int i = 0; i < 240; ++i) {
        const QByteArray head = "val_" + QByteArray::number(i) + " = ";
        const QByteArray tail = "(" + QByteArray::number(i) + ");\n";
        a += head + "step" + tail;
        b += head + (i % 10 == 5 ? "other" : "step") + tail;
    }
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", a}, {"src/b.cpp", b}}));
    const QJsonObject r = call(*dir);
    ASSERT_EQ(groups(r).size(), 1) << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(groups(r).first().toObject().value(QStringLiteral("diff")).toArray().size(), 20);
}

TEST(DuplicateBlocks, Inv3ThreeCopiesAreOneGroup) {
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", wrap("a", kBlock)},
                                                {"src/b.cpp", wrap("b", kBlock)},
                                                {"src/c.cpp", wrap("c", kBlock)}}));
    const QJsonObject r = call(*dir);
    ASSERT_EQ(groups(r).size(), 1) << QJsonDocument(r).toJson().constData();
    const QJsonObject g = groups(r).first().toObject();
    EXPECT_EQ(g.value(QStringLiteral("copies")).toInt(), 3);
    EXPECT_TRUE(g.value(QStringLiteral("finding_shape")).toBool());
    EXPECT_FALSE(g.value(QStringLiteral("diverged")).toBool());
}

TEST(DuplicateBlocks, Inv4NormaliseNames) {
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", wrap("a", kBlock)},
                                                {"src/e.cpp", wrap("e", kRenamed)}}));
    EXPECT_TRUE(groups(call(*dir)).isEmpty());
    const QJsonObject r = call(*dir, {{QStringLiteral("normalise_names"), true}});
    ASSERT_EQ(groups(r).size(), 1) << QJsonDocument(r).toJson().constData();
    EXPECT_TRUE(groups(r).first().toObject().value(QStringLiteral("diverged")).toBool());
}

TEST(DuplicateBlocks, Inv5NoSelfOverlap) {
    QByteArray repeated;
    for (int i = 0; i < 12; ++i) repeated += "x += 1;\n";
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/r.cpp", repeated},
                                                {"src/t.cpp", wrap("t", kBlock) + wrap("u", kBlock)}}));
    const QJsonObject r = call(*dir);
    ASSERT_EQ(groups(r).size(), 1) << QJsonDocument(r).toJson().constData();
    const QJsonArray sites = groups(r).first().toObject().value(QStringLiteral("sites")).toArray();
    ASSERT_EQ(sites.size(), 2);
    EXPECT_EQ(sites.at(0).toObject().value(QStringLiteral("file")).toString(), QStringLiteral("src/t.cpp"));
    EXPECT_LT(sites.at(0).toObject().value(QStringLiteral("end")).toInt(),
              sites.at(1).toObject().value(QStringLiteral("start")).toInt());

    // Nested and staggered copies of one block in one file, the shape that
    // made sites overlap before they were merged.
    const QByteArray nested = kBlock + kSmall + "int gap_one();\n" + kBlock + "int gap_two();\n"
                            + kSmall + "int gap_three();\n" + kBlock + kSmall;
    std::unique_ptr<QTemporaryDir> n(dirWith({{"src/n.cpp", nested}, {"src/m.cpp", kBlock + kSmall}}));
    EXPECT_FALSE(sitesOverlap(call(*n))) << QJsonDocument(call(*n)).toJson().constData();
}

TEST(DuplicateBlocks, Inv6StableIdAndOrder) {
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", wrap("a", kBlock) + kSmall},
                                                {"src/b.cpp", wrap("b", kBlock)},
                                                {"src/f.cpp", wrap("f", kSmall)}}));
    const QJsonObject r = call(*dir);
    ASSERT_EQ(groups(r).size(), 2) << QJsonDocument(r).toJson().constData();
    EXPECT_EQ(groups(r).at(0).toObject().value(QStringLiteral("lines")).toInt(), 6);
    EXPECT_EQ(groups(r).at(1).toObject().value(QStringLiteral("lines")).toInt(), 5);
    const QString id = groups(r).at(0).toObject().value(QStringLiteral("id")).toString();
    EXPECT_TRUE(QRegularExpression(QStringLiteral("^dup:[0-9a-f]{12}$")).match(id).hasMatch()) << id.toStdString();

    std::unique_ptr<QTemporaryDir> moved(dirWith({{"src/a.cpp", "int moved_down();\n" + wrap("a", kBlock)},
                                                  {"src/b.cpp", wrap("b", kBlock)}}));
    EXPECT_EQ(groups(call(*moved)).first().toObject().value(QStringLiteral("id")).toString(), id);
}

TEST(DuplicateBlocks, Inv7ScopeAndCounts) {
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", wrap("a", kBlock) + kSmall},
                                                {"src/b.cpp", wrap("b", kBlock)},
                                                {"src/f.cpp", wrap("f", kSmall)},
                                                {"tests/test_x.cpp", wrap("x", kBlock)},
                                                {"src/moc_g.cpp", wrap("g", kBlock)}}));
    const QJsonObject r = call(*dir, {{QStringLiteral("paths"), QJsonArray{QStringLiteral(".")}}});
    const QJsonObject s = r.value(QStringLiteral("scanned")).toObject();
    EXPECT_EQ(s.value(QStringLiteral("skipped_tests")).toInt(), 1);
    EXPECT_EQ(s.value(QStringLiteral("skipped_generated")).toInt(), 1);
    EXPECT_EQ(r.value(QStringLiteral("top")).toInt(), 50) << "the default top";
    EXPECT_GT(s.value(QStringLiteral("lines_compared")).toInt(), 0);
    EXPECT_EQ(s.value(QStringLiteral("groups_total")).toInt(), 2);
    EXPECT_FALSE(s.value(QStringLiteral("rows_truncated")).toBool());
    EXPECT_EQ(groups(r).first().toObject().value(QStringLiteral("copies")).toInt(), 2);

    const QJsonObject withTests = call(*dir, {{QStringLiteral("paths"), QJsonArray{QStringLiteral(".")}},
                                              {QStringLiteral("include_tests"), true}});
    EXPECT_EQ(groups(withTests).first().toObject().value(QStringLiteral("copies")).toInt(), 3);

    const QJsonObject capped = call(*dir, {{QStringLiteral("top"), 1}});
    EXPECT_EQ(groups(capped).size(), 1);
    EXPECT_TRUE(capped.value(QStringLiteral("scanned")).toObject()
                    .value(QStringLiteral("rows_truncated")).toBool());
}

TEST(DuplicateBlocks, Inv8Refusals) {
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", kBlock}}));
    const auto code = [&](const QJsonObject &args) {
        return call(*dir, args).value(QStringLiteral("code")).toString();
    };
    EXPECT_EQ(code({{QStringLiteral("min_lines"), 1}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("min_lines"), 201}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("similarity"), 0.4}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("similarity"), 1.1}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("top"), 0}}), QStringLiteral("bad_args"));
    // ANTS-7442 — a non-integer refuses, as every other verb's bound does.
    EXPECT_EQ(code({{QStringLiteral("min_lines"), QStringLiteral("six")}}),
              QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("top"), 2.5}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("paths"), QJsonArray{1}}}), QStringLiteral("bad_args"));
    EXPECT_EQ(code({{QStringLiteral("paths"), QJsonArray{QStringLiteral("../outside")}}}),
              QStringLiteral("bad_path"));
    EXPECT_EQ(code({{QStringLiteral("paths"), QJsonArray{QStringLiteral("missing")}}}),
              QStringLiteral("bad_path"));
}

// ANTS-7922 — a list written alike in many files is no copied code.
TEST(DuplicateBlocks, Inv11ImportListsAndTableHeadsAreNotCode) {
    const QByteArray py = "from app.models import (\n    Alpha,\n    Beta,\n    Gamma,\n    Delta,\n    Epsilon,\n)\n";
    const QByteArray js = "import {\n  alpha,\n  beta,\n  gamma,\n  delta,\n  epsilon,\n} from './lib';\n";
    const QByteArray rs = "use crate::models::{\n    Alpha,\n    Beta,\n    Gamma,\n    Delta,\n    Epsilon,\n};\n";
    const QByteArray head = "<thead class=\"t\">\n<tr>\n<th>Name</th>\n<th>Phone</th>\n<th>Email</th>\n"
                            "<th>City</th>\n<th>Notes</th>\n</tr>\n</thead>\n";
    std::unique_ptr<QTemporaryDir> lists(dirWith({{"src/a.py", py}, {"src/b.py", py},
                                                  {"src/a.js", js}, {"src/b.js", js},
                                                  {"src/a.rs", rs}, {"src/b.rs", rs},
                                                  {"src/a.html", head}, {"src/b.html", head}}));
    EXPECT_TRUE(groups(call(*lists)).isEmpty()) << QJsonDocument(call(*lists)).toJson().constData();

    // The code after a list is still compared, and an exported function is code.
    const QByteArray fn = "export function run(values) {\n  let total = 0;\n  total += values.length;\n"
                          "  store(total);\n  notify(total);\n  return total;\n}\n";
    std::unique_ptr<QTemporaryDir> code(dirWith({{"src/a.js", js + fn}, {"src/b.js", js + fn}}));
    const QJsonArray g = groups(call(*code));
    ASSERT_EQ(g.size(), 1);
    EXPECT_EQ(g.first().toObject().value(QStringLiteral("sites")).toArray().first().toObject()
                  .value(QStringLiteral("start")).toInt(), 8);
}

// ANTS-7922 — `ignore` drops the lines a caller names, whatever block they make.
TEST(DuplicateBlocks, Inv12IgnoreDropsMatchingLines) {
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", kBlock}, {"src/b.cpp", kBlock}}));
    ASSERT_EQ(groups(call(*dir)).size(), 1);
    const QJsonArray total{QStringLiteral("\\btotal\\b")};
    EXPECT_TRUE(groups(call(*dir, {{QStringLiteral("ignore"), total}})).isEmpty());
    const auto code = [&](const QJsonValue &ignore) {
        return call(*dir, {{QStringLiteral("ignore"), ignore}}).value(QStringLiteral("code")).toString();
    };
    EXPECT_EQ(code(QJsonArray{QStringLiteral("(")}), QStringLiteral("bad_args"));
    EXPECT_EQ(code(QStringLiteral("total")), QStringLiteral("bad_args"));
}

// ANTS-8138 — with names ignored, one type's members look like any other's.
TEST(DuplicateBlocks, Inv14TypeMembersLookAlike) {
    const QByteArray fn = "export function run(values: number[]) {\n  let total = 0;\n  total += values.length;\n"
                          "  store(total);\n  notify(total);\n  return total;\n}\n";
    const QByteArray a = "export interface Star<T = string> extends Body {\n  name: string;\n  mass?: number;\n"
                         "  // a stray }\n  at: { ra: number; dec: number };\n  mark: '}';\n  rows: {\n    one: T;\n"
                         "    two: T;\n  }[];\n}\n";
    QByteArray b = a;
    b.replace("Star", "Moon").replace("name", "title").replace("mass", "glow").replace("one", "left");
    QByteArray alias = a;
    alias.replace("export interface Star<T = string> extends Body {", "type Comet<T = string> = Body & {");
    const QJsonObject names{{QStringLiteral("normalise_names"), true}};

    std::unique_ptr<QTemporaryDir> types(dirWith({{"src/a.ts", a}, {"src/b.tsx", b}, {"src/c.ts", alias}}));
    EXPECT_TRUE(groups(call(*types, names)).isEmpty()) << QJsonDocument(call(*types, names)).toJson().constData();
    std::unique_ptr<QTemporaryDir> copied(dirWith({{"src/a.ts", a}, {"src/b.ts", a}}));
    EXPECT_EQ(groups(call(*copied)).size(), 1) << "a type copied word for word";

    // Heads and unions spread over lines, and shapes that leave a brace open:
    // the code after each is still compared.
    const char *const shapes[] = {
        "export interface Props\n  extends A,\n    B {\n  one: string;\n  two: number;\n}\n",
        "interface Props\n{\n  one: string;\n  two: number;\n}\n",
        "export type Reply =\n  | { kind: \"a\"; one: string }\n  | { kind: \"b\"; two: number }\n  | { kind: \"c\" };\n",
        "type Reply =\n  | {\n      one: string\n      two: number\n    }\n  | string\n",
        "export type Picked = Pick<\n  Query,\n  \"one\" | \"two\"\n>;\n",
        "type Fn = (\n  one: string,\n  two: number\n) => void;\n",
        "type Open = `{${string}`;\n",
        "interface Odd {\n  one: string; /* form: {org */\n  two: number;\n}\n",
        "interface Odd {\n  /* a note\n     { left open\n  */\n  two: number;\n}\n"};
    for (const char *shape : shapes) {
        std::unique_ptr<QTemporaryDir> d(dirWith({{"src/a.ts", QByteArray(shape) + fn}, {"src/b.ts", fn}}));
        const QJsonArray found = groups(call(*d, names));
        ASSERT_EQ(found.size(), 1) << shape;
        EXPECT_EQ(found.first().toObject().value(QStringLiteral("lines")).toInt(), 6) << shape;
        const QByteArray other = QByteArray(shape).replace("one", "uno").replace("two", "dos");
        std::unique_ptr<QTemporaryDir> same(dirWith({{"src/a.ts", shape}, {"src/b.ts", other}}));
        EXPECT_TRUE(groups(call(*same, {{QStringLiteral("normalise_names"), true}, {QStringLiteral("min_lines"), 2}})).isEmpty()) << shape;
    }
    // A brace that never closes hides nothing.
    std::unique_ptr<QTemporaryDir> open(dirWith({{"src/a.ts", "interface Odd {\n" + fn}, {"src/b.ts", "interface Odd {\n" + fn}}));
    EXPECT_EQ(groups(call(*open, names)).size(), 1);

    // The code after a type is compared, and a one-line type opens no body.
    std::unique_ptr<QTemporaryDir> code(dirWith({{"src/a.ts", a + "type Id = { n: number };\n" + fn}, {"src/b.ts", b + fn}}));
    const QJsonArray g = groups(call(*code, names));
    ASSERT_EQ(g.size(), 1);
    const QJsonArray sites = g.first().toObject().value(QStringLiteral("sites")).toArray();
    EXPECT_EQ(sites.at(0).toObject().value(QStringLiteral("start")).toInt(), 13);
    EXPECT_EQ(sites.at(1).toObject().value(QStringLiteral("start")).toInt(), 12);
}

// ANTS-8138 — the changed lines are most of a reply over a big tree.
TEST(DuplicateBlocks, Inv15MaxDiff) {
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", wrap("a", kBlock)}, {"src/e.cpp", wrap("e", kRenamed)}}));
    const auto diffOf = [&](const QJsonValue &most) {
        const QJsonObject r = call(*dir, {{QStringLiteral("normalise_names"), true}, {QStringLiteral("max_diff"), most}});
        const QJsonObject group = groups(r).first().toObject();
        return group.value(QStringLiteral("diverged")).toBool() ? int(group.value(QStringLiteral("diff")).toArray().size()) : -1;
    };
    EXPECT_EQ(diffOf(20), 18);
    EXPECT_EQ(diffOf(3), 3);
    EXPECT_EQ(diffOf(0), 0);
    for (const int bad : {-1, 21})
        EXPECT_EQ(call(*dir, {{QStringLiteral("max_diff"), bad}}).value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
}

// ANTS-7869 — `exclude` leaves files out, and a directory walk reads CSS.
TEST(DuplicateBlocks, Inv13ExcludeAndStyleSheets) {
    const QByteArray css = "#panel {\n  color: red;\n  --gap: 4px;\n  margin: 0 auto;\n  padding: 2px;\n  border: 0;\n}\n";
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.css", css}, {"src/b.css", css},
                                                {"src/i18n/help_de.css", css}}));
    const QJsonObject all = call(*dir);
    ASSERT_EQ(groups(all).size(), 1) << QJsonDocument(all).toJson().constData();
    EXPECT_EQ(groups(all).first().toObject().value(QStringLiteral("copies")).toInt(), 3);
    EXPECT_EQ(groups(all).first().toObject().value(QStringLiteral("lines")).toInt(), 6)
        << "#panel and --gap are CSS, not comments";

    for (const char *glob : {"help_*.css", "src/i18n/", "src/i18n/help_*.css"}) {
        const QJsonObject r = call(*dir, {{QStringLiteral("exclude"), QJsonArray{QLatin1String(glob)}}});
        ASSERT_EQ(groups(r).size(), 1) << glob;
        EXPECT_EQ(groups(r).first().toObject().value(QStringLiteral("copies")).toInt(), 2) << glob;
        EXPECT_EQ(r.value(QStringLiteral("scanned")).toObject()
                      .value(QStringLiteral("skipped_excluded")).toInt(), 1) << glob;
    }
    EXPECT_EQ(call(*dir, {{QStringLiteral("exclude"), QStringLiteral("*.css")}})
                  .value(QStringLiteral("code")).toString(), QStringLiteral("bad_args"));
}

TEST(DuplicateBlocks, Inv9Wiring) {
    const auto slurp = [](const char *rel) {
        return ants_test::slurpFile(std::string(ANTS_SRC_DIR) + rel);
    };
    const std::string reg = slurp("/mcptoolregistry.cpp");
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(reg.empty());
    ASSERT_FALSE(ci.empty());
    const auto at = reg.find("registerToolProvider(\"duplicate_blocks\"");
    ASSERT_NE(at, std::string::npos);
    // ANTS-3681 — the registration entry, bounded by the next one.
    EXPECT_NE(ants_test::regionBetween(reg, "registerToolProvider(\"duplicate_blocks\"",
                                       "registerToolProvider(")
                  .find("CallerCwdContract::Required"),
              std::string::npos);
    // The entry sits in the forwards list, which registerProjectScopedVerbs
    // runs. test_mcp_undeclared_args_refused owns the closed-schema check.
    EXPECT_NE(ants_test::slurpFunctionBody(
                  reg, "void registerRcForwards(ToolSink &sink, const RemoteControlGetter &rc) {")
                  .find("registerToolProvider(\"duplicate_blocks\""),
              std::string::npos);
    EXPECT_NE(ants_test::slurpFunctionBody(reg, "void registerProjectScopedVerbs(")
                  .find("registerRcForwards(sink, rc);"),
              std::string::npos);
    EXPECT_NE(ci.find("toolName == QStringLiteral(\"duplicate_blocks\"))"), std::string::npos);
    const auto schema = ci.find("t[\"name\"] = \"duplicate_blocks\";");
    ASSERT_NE(schema, std::string::npos);
    const auto end = ci.find("tools.append(t);", schema);
    ASSERT_NE(end, std::string::npos);
    const std::string body = ci.substr(schema, end - schema);
    EXPECT_NE(body.find("schema[\"type\"] = \"object\";"), std::string::npos);
}

// ANTS-7285 (LD708) — a '"' character literal does not open a string, so the
// trailing comment after it is dropped and the copies still match exactly.
TEST(DuplicateBlocks, Ants7285CharLiteralQuoteDoesNotHideTheComment) {
    const auto block = [](const char *note) {
        return QByteArray("auto a = open(path);\n"
                          "if (c == '\"') a.skip(); // ") + note + "\n"
             + "auto b = parse(a.text());\n"
               "store(b);\n"
               "notify(b.size());\n"
               "finish(a, b);\n";
    };
    std::unique_ptr<QTemporaryDir> dir(dirWith({{"src/a.cpp", wrap("a", block("!"))},
                                                {"src/b.cpp", wrap("b", block("?"))}}));
    const QJsonObject r = call(*dir);
    ASSERT_EQ(groups(r).size(), 1) << QJsonDocument(r).toJson().constData();
    EXPECT_FALSE(groups(r).first().toObject().value(QStringLiteral("diverged")).toBool())
        << QJsonDocument(r).toJson().constData();
}

// ANTS-7371 — the answer does not depend on the process's hash seed: the
// seed buckets are visited in position order, not QHash order. The source
// tree is the fixture because its overlapping copies are what exposed it.
TEST(DuplicateBlocks, Ants7371GroupsDoNotDependOnTheHashSeed) {
    const QString root = QFileInfo(QStringLiteral(ANTS_SRC_DIR)).canonicalFilePath();
    ASSERT_FALSE(root.isEmpty());
    const auto groupsOnce = [&] {
        return QJsonDocument(DuplicateBlocks::run(root, {})
                                 .value(QStringLiteral("groups")).toArray())
            .toJson(QJsonDocument::Compact);
    };
    QHashSeed::resetRandomGlobalSeed();
    const QByteArray first = groupsOnce();
    ASSERT_FALSE(first.isEmpty());
    for (int i = 0; i < 2; ++i) {
        QHashSeed::resetRandomGlobalSeed();
        EXPECT_EQ(groupsOnce(), first) << "run " << i + 2;
    }
    QHashSeed::setDeterministicGlobalSeed();
}
