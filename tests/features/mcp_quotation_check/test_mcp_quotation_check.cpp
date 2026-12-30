// ANTS-5502 — quotation_check. Contract: docs/specs/ANTS-5502-quotation-check.md;
// the test for each invariant is named in spec.md beside this file.

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/testfiles.h"

#include "jsonpresentkeys.h"
#include "quotationcheckverb.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonArray>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>

#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <sstream>

namespace {

const QString kVectors =
    QStringLiteral(ANTS_SRC_DIR "/../tests/features/mcp_quotation_check/vectors");

using ants_test::writeFile;

QJsonObject item(const QString &path, const QString &text)
{
    return QJsonObject{{QStringLiteral("path"), path}, {QStringLiteral("text"), text}};
}

QJsonObject call(const QString &root, const QJsonArray &items, const QJsonObject &extra = {},
                 qsizetype heldBudget = QuotationCheck::kMaxHeldSubjectBytes)
{
    QJsonObject args = extra;
    args[QStringLiteral("items")] = items;
    return QuotationCheck::run(root, args, heldBudget);
}

QString resultAt(const QJsonObject &env, int i)
{
    return env.value(QStringLiteral("results")).toArray().at(i).toObject()
        .value(QStringLiteral("result")).toString();
}

QJsonObject findingFor(const QJsonObject &env, int index)
{
    for (const QJsonValue &v : env.value(QStringLiteral("findings")).toArray()) {
        if (v.toObject().value(QStringLiteral("index")).toInt(-1) == index)
            return v.toObject();
    }
    return {};
}

// "HIT" / "MISS" / "ERROR" per vector, from expected.tsv.
QList<QPair<QString, QString>> expectations()
{
    QList<QPair<QString, QString>> out;
    const QList<QByteArray> rows = ants_test::slurpBytes(kVectors + QStringLiteral("/expected.tsv")).split('\n');
    for (const QByteArray &row : rows) {
        const QList<QByteArray> cols = row.split('\t');
        if (cols.size() == 2)
            out.append({QString::fromUtf8(cols[0]), QString::fromUtf8(cols[1])});
    }
    return out;
}

QString scriptVerdict(const QString &result)
{
    if (result == QStringLiteral("hit"))
        return QStringLiteral("HIT");
    if (result == QStringLiteral("miss"))
        return QStringLiteral("MISS");
    if (result == QStringLiteral("not_run"))
        return QStringLiteral("ERROR");
    return QStringLiteral("?") + result;
}

int git(const QString &dir, const QStringList &args)
{
    QProcess p;
    p.setWorkingDirectory(dir);
    // The host's git config (hooks, signing) stays out of the fixture.
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("GIT_CONFIG_GLOBAL"), QStringLiteral("/dev/null"));
    env.insert(QStringLiteral("GIT_CONFIG_NOSYSTEM"), QStringLiteral("1"));
    p.setProcessEnvironment(env);
    p.start(QStringLiteral("git"),
            QStringList{QStringLiteral("-c"), QStringLiteral("user.name=t"),
                        QStringLiteral("-c"), QStringLiteral("user.email=t@t")}
                + args);
    if (!p.waitForFinished(10000))
        return -1;
    return p.exitCode();
}

} // namespace

// INV-1
TEST(QuotationCheck, Inv1VectorsMatchCommittedExpectations)
{
    const auto rows = expectations();
    ASSERT_GE(rows.size(), 14) << "expected.tsv not found under " << kVectors.toStdString();
    for (const auto &[name, want] : rows) {
        const QString quote = QString::fromUtf8(ants_test::slurpBytes(kVectors + "/" + name + ".quote"));
        const QJsonObject env = call(kVectors, QJsonArray{item(name + ".subject", quote)});
        EXPECT_EQ(scriptVerdict(resultAt(env, 0)), want) << name.toStdString();
    }
}

// INV-1, the script half.
TEST(QuotationCheck, Inv1ScriptAgreesWithExpectations)
{
    const QString script =
        QDir::home().filePath(QStringLiteral(".claude/skills/_shared/quotation-check.sh"));
    if (!QFileInfo::exists(script))
        GTEST_SKIP() << "quotation-check.sh is not installed at " << script.toStdString()
                     << "; the committed expectations were checked without it";
    for (const auto &[name, want] : expectations()) {
        QProcess p;
        // The script asks the locale which characters are letters, and the push
        // gate runs in the C one. The verb always reads UTF-8.
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.remove(QStringLiteral("LC_ALL"));
        env.insert(QStringLiteral("LC_CTYPE"), QStringLiteral("C.UTF-8"));
        p.setProcessEnvironment(env);
        p.setWorkingDirectory(kVectors);
        p.start(QStringLiteral("bash"), {script, name + ".subject", name + ".quote"});
        ASSERT_TRUE(p.waitForFinished(10000)) << name.toStdString();
        const int rc = p.exitCode();
        const QString got = rc == 0 ? QStringLiteral("HIT")
                          : rc == 1 ? QStringLiteral("MISS") : QStringLiteral("ERROR");
        EXPECT_EQ(got, want) << name.toStdString();
    }
}

// INV-2
TEST(QuotationCheck, Inv2OneResultPerItemInOrder)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeFile(dir.filePath("a.md"), "alpha beta gamma\n"));
    QJsonObject displaced = item("a.md", "gamma");
    displaced["line"] = 9;  // ANTS-5732: found on line 1, cited at 9
    const QJsonObject env = call(dir.path(), QJsonArray{
        item("a.md", "beta"), item("a.md", "delta"), item("gone.md", "x"),
        item("../outside.md", "x"), displaced});
    ASSERT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().toStdString();
    const QJsonArray results = env.value("results").toArray();
    ASSERT_EQ(results.size(), 5);
    for (int i = 0; i < 5; ++i)
        EXPECT_EQ(results.at(i).toObject().value("index").toInt(-1), i);
    EXPECT_EQ(resultAt(env, 0), "hit");
    EXPECT_EQ(resultAt(env, 1), "miss");
    EXPECT_EQ(resultAt(env, 2), "not_run");
    EXPECT_EQ(resultAt(env, 3), "outside_allowed");
    EXPECT_EQ(resultAt(env, 4), "hit_displaced");
    EXPECT_EQ(env.value("items_checked").toInt(), 5);
    const QJsonObject c = env.value("counts").toObject();
    EXPECT_EQ(c.value("hit").toInt() + c.value("hit_displaced").toInt()
                  + c.value("miss").toInt() + c.value("not_run").toInt()
                  + c.value("outside_allowed").toInt(),
              5);
    EXPECT_EQ(env.value("normaliser").toString(), QString::fromLatin1(QuotationCheck::kNormaliser));
}

// INV-3
TEST(QuotationCheck, Inv3EachReasonIsNotRun)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeFile(dir.filePath("a.md"), "alpha\n"));
    ASSERT_TRUE(writeFile(dir.filePath("locked.md"), "alpha\n"));
    QFile::setPermissions(dir.filePath("locked.md"), QFileDevice::Permissions());
    ASSERT_TRUE(QDir(dir.path()).mkdir("sub"));
    ASSERT_TRUE(writeFile(dir.filePath("big.md"),
                          QByteArray(QuotationCheck::kMaxSubjectBytes + 1, 'x')));

    QList<QPair<QJsonObject, QString>> cases = {
        {item("a\\b.md", "alpha"), "bad_path"},
        {item("gone.md", "alpha"), "not_found"},
        {item("sub", "alpha"), "not_a_file"},
        {item("locked.md", "alpha"), "unreadable"},
        {item("big.md", "alpha"), "too_large"},
        {item("a.md", QString(QuotationCheck::kMaxTextBytes + 1, 'a')), "text_too_long"},
        {item("a.md", " ** `` "), "empty_text"},
        {QJsonObject{{"path", "a.md"}, {"text", "alpha"}, {"ref", "a b"}}, "bad_ref"},
        {QJsonObject{{"path", "a.md"}, {"text", "alpha"}, {"ref", "HEAD"}}, "ref_unreadable"},
    };
    if (::geteuid() == 0) {
        std::fprintf(stderr, "running as root: the `unreadable` case is skipped, "
                             "as root reads a file with no permissions\n");
        cases.removeIf([](const auto &c) { return c.second == QLatin1String("unreadable"); });
    }
    QJsonArray items;
    for (const auto &c : cases)
        items.append(c.first);
    const QJsonObject env = call(dir.path(), items);
    QFile::setPermissions(dir.filePath("locked.md"), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    ASSERT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().toStdString();
    const QJsonArray errors = env.value("check_errors").toArray();
    ASSERT_EQ(errors.size(), cases.size());
    for (int i = 0; i < cases.size(); ++i) {
        EXPECT_EQ(resultAt(env, i), "not_run") << cases[i].second.toStdString();
        const QJsonObject f = findingFor(env, i);
        EXPECT_EQ(f.value("kind").toString(), "not_run") << cases[i].second.toStdString();
        EXPECT_EQ(f.value("reason").toString(), cases[i].second);
        EXPECT_EQ(errors.at(i).toObject().value("reason").toString(), cases[i].second);
    }
}

// INV-4
TEST(QuotationCheck, Inv4MaxBytesNeverTrimsFindings)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeFile(dir.filePath("a.md"), "alpha\n"));
    const QJsonObject env = call(dir.path(),
        QJsonArray{item("a.md", "omega"), item("gone.md", "x"), item("../o.md", "x")},
        QJsonObject{{"max_bytes", 1}});
    ASSERT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().toStdString();
    EXPECT_TRUE(env.value("truncated").toBool());
    EXPECT_LT(env.value("results").toArray().size(), 3);
    EXPECT_EQ(env.value("findings").toArray().size(), 3);
    EXPECT_EQ(env.value("check_errors").toArray().size(), 1);
}

// INV-5
TEST(QuotationCheck, Inv5SymlinkOutsideRootIsOutsideAllowed)
{
    QTemporaryDir dir, other;
    ASSERT_TRUE(dir.isValid() && other.isValid());
    ASSERT_TRUE(writeFile(other.filePath("secret.md"), "the quoted text\n"));
    ASSERT_TRUE(QFile::link(other.filePath("secret.md"), dir.filePath("link.md")));
    const QJsonObject env = call(dir.path(), QJsonArray{item("link.md", "the quoted text")});
    EXPECT_EQ(resultAt(env, 0), "outside_allowed");
}

// INV-5
TEST(QuotationCheck, Inv5AllowedGlobsMatchResolvedPath)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeFile(dir.filePath("src/a.md"), "shared words\n"));
    ASSERT_TRUE(writeFile(dir.filePath("docs/x/b.md"), "shared words\n"));
    ASSERT_TRUE(QFile::link(dir.filePath("src/a.md"), dir.filePath("docs/l.md")));
    const QJsonObject env = call(dir.path(),
        QJsonArray{item("src/a.md", "shared words"), item("docs/x/b.md", "shared words"),
                   item("docs/l.md", "shared words")},
        QJsonObject{{"allowed", QJsonArray{"docs/**"}}});
    EXPECT_EQ(resultAt(env, 0), "outside_allowed");
    EXPECT_EQ(resultAt(env, 1), "hit");
    EXPECT_EQ(resultAt(env, 2), "outside_allowed");

    EXPECT_TRUE(QuotationCheck::globMatch("docs/**", "docs/x/b.md"));
    EXPECT_FALSE(QuotationCheck::globMatch("docs/*", "docs/x/b.md"));
    EXPECT_TRUE(QuotationCheck::globMatch("docs/*.md", "docs/b.md"));
    EXPECT_TRUE(QuotationCheck::globMatch("docs/?.md", "docs/b.md"));
    EXPECT_FALSE(QuotationCheck::globMatch("docs/?.md", "docs/bb.md"));
    EXPECT_FALSE(QuotationCheck::globMatch("docs/[b].md", "docs/b.md"));
}

// ANTS-5444 — a caller's glob of nothing but stars is `**`, and matching it
// does not recurse once per star until the stack overflows.
TEST(QuotationCheck, Ants5444LongStarRunMatchesLikeDoubleStar)
{
    EXPECT_TRUE(QuotationCheck::globMatch(QString(400000, QLatin1Char('*')), "docs/b.md"));
    EXPECT_TRUE(QuotationCheck::globMatch("docs/***.md", "docs/x/b.md"));
    EXPECT_FALSE(QuotationCheck::globMatch("docs/*.md", "docs/x/b.md"));
}

// INV-6
TEST(QuotationCheck, Inv6RefReadsTheBlob)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_EQ(git(dir.path(), {"init", "-q"}), 0);
    ASSERT_TRUE(writeFile(dir.filePath("a.md"), "text A alpha\n"));
    ASSERT_EQ(git(dir.path(), {"add", "a.md"}), 0);
    ASSERT_EQ(git(dir.path(), {"commit", "-q", "-m", "A"}), 0);
    ASSERT_TRUE(writeFile(dir.filePath("a.md"), "text B beta\n"));
    const QJsonObject env = call(dir.path(), QJsonArray{
        QJsonObject{{"path", "a.md"}, {"text", "text A alpha"}, {"ref", "HEAD"}},
        item("a.md", "text A alpha"),
        QJsonObject{{"path", "a.md"}, {"text", "text A alpha"}, {"ref", "-p"}}});
    EXPECT_EQ(resultAt(env, 0), "hit");
    EXPECT_EQ(resultAt(env, 1), "miss");
    EXPECT_EQ(resultAt(env, 2), "not_run");
    EXPECT_EQ(findingFor(env, 2).value("reason").toString(), "bad_ref");
    EXPECT_EQ(findingFor(env, 0), QJsonObject());
}

// INV-7
TEST(QuotationCheck, Inv7MissPointsAtNearestText)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QByteArray line7 = "0123456789abcdefghij and then the tail differs";
    ASSERT_TRUE(writeFile(dir.filePath("a.md"),
                          "one\ntwo\nthree\nfour\nfive\nsix\n" + line7 + "\neight\n"));
    const QJsonObject env =
        call(dir.path(), QJsonArray{item("a.md", "0123456789abcdefghijXYZ not here")});
    EXPECT_EQ(resultAt(env, 0), "miss");
    const QJsonObject f = findingFor(env, 0);
    EXPECT_EQ(f.value("matched_prefix_chars").toInt(), 20);
    EXPECT_EQ(f.value("line").toInt(), 7);
    EXPECT_TRUE(f.value("nearest").toString().startsWith(QString::fromUtf8(line7)))
        << f.value("nearest").toString().toStdString();
}

// INV-8
TEST(QuotationCheck, Inv8SubjectReadOncePerCall)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeFile(dir.filePath("a.md"), "alpha beta\n"));
    const QJsonObject env = call(dir.path(),
        QJsonArray{item("a.md", "alpha"), item("a.md", "beta"), item("a.md", "gamma")});
    EXPECT_EQ(env.value("files_read").toInt(), 1);
    EXPECT_EQ(env.value("items_checked").toInt(), 3);
}

// INV-8 (ANTS-6500) — past kMaxHeldSubjectBytes the least recently used
// subject is dropped, and read again when a later item names it.
TEST(QuotationCheck, Inv8HeldSubjectsStayUnderTheBudget)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QByteArray filler(qsizetype{9} * 1024, 'x');
    ASSERT_TRUE(writeFile(dir.filePath("a.md"), "alpha\n" + filler + "\n"));
    ASSERT_TRUE(writeFile(dir.filePath("b.md"), "beta\n" + filler + "\n"));
    // A budget that holds one of the two subjects, not both.
    const QJsonObject env = call(dir.path(),
        QJsonArray{item("a.md", "alpha"), item("b.md", "beta"), item("a.md", "alpha")},
        {}, qsizetype{16} * 1024);
    EXPECT_EQ(env.value("files_read").toInt(), 3)
        << "two subjects over the budget were held at once";
    EXPECT_EQ(QuotationCheck::kMaxHeldSubjectBytes, QuotationCheck::kMaxSubjectBytes)
        << "the default budget is one subject of the largest size";
    EXPECT_EQ(env.value("counts").toObject().value("hit").toInt(), 3);
}

// INV-9
TEST(QuotationCheck, Inv9Caps)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeFile(dir.filePath("a.md"), "alpha\n"));
    QJsonArray many;
    for (int i = 0; i <= QuotationCheck::kMaxItems; ++i)
        many.append(item("a.md", "alpha"));
    const QJsonObject over = call(dir.path(), many);
    EXPECT_FALSE(over.value("ok").toBool(true));
    EXPECT_EQ(over.value("code").toString(), "bad_args");

    const QJsonObject env = call(dir.path(), QJsonArray{
        item("a.md", QString(QuotationCheck::kMaxTextBytes + 1, 'a'))});
    EXPECT_EQ(resultAt(env, 0), "not_run");
    EXPECT_EQ(findingFor(env, 0).value("reason").toString(), "text_too_long");

    const QJsonObject none = QuotationCheck::run(dir.path(), QJsonObject{});
    EXPECT_EQ(none.value("code").toString(), "bad_args");
}

// INV-10
TEST(QuotationCheck, Inv10Registration)
{
    const auto slurp = [](const char *rel) {
        return ants_test::slurpFile(std::string(ANTS_SRC_DIR) + rel);
    };
    const std::string reg = slurp("/mcptoolregistry.cpp");
    const std::string ci = ants_test::slurpClaudeIntegration();
    ASSERT_FALSE(reg.empty());
    ASSERT_FALSE(ci.empty());
    const auto at = reg.find("registerToolProvider(\"quotation_check\"");
    ASSERT_NE(at, std::string::npos);
    // ANTS-3681 — the registration entry, bounded by the next one.
    EXPECT_NE(ants_test::regionBetween(reg, "registerToolProvider(\"quotation_check\"",
                                       "registerToolProvider(")
                  .find("CallerCwdContract::Required"),
              std::string::npos);
    const auto scoped = reg.find("registerProjectScopedVerbs");
    ASSERT_NE(scoped, std::string::npos);
    EXPECT_LT(scoped, at);
    EXPECT_NE(ci.find("toolName == QStringLiteral(\"quotation_check\"))"), std::string::npos);
    const auto schema = ci.find("t[\"name\"] = \"quotation_check\";");
    ASSERT_NE(schema, std::string::npos);
    const auto end = ci.find("tools.append(t);", schema);
    ASSERT_NE(end, std::string::npos);
    const std::string body = ci.substr(schema, end - schema);
    EXPECT_NE(body.find("schema[\"type\"] = \"object\";"), std::string::npos);
}

// INV-11 (ANTS-5732)
TEST(QuotationCheck, Inv11DisplacedQuoteNearestOccurrenceDecides)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QByteArray subject;
    for (int n = 1; n <= 45; ++n) {
        if (n == 4)
            subject += "the needle text here, then wrapped\n";
        else if (n == 5)
            subject += "needle continues\n";
        else if (n == 40)
            subject += "the needle text here\n";
        else
            subject += "filler " + QByteArray::number(n) + "\n";
    }
    ASSERT_TRUE(writeFile(dir.filePath("s.md"), subject));
    const auto cited = [](const QString &text, int line, int tol = -1) {
        QJsonObject o = item("s.md", text);
        o["line"] = line;
        if (tol >= 0)
            o["tolerance"] = tol;
        return o;
    };
    const QString q = QStringLiteral("the needle text here");
    const QJsonObject env = call(dir.path(), QJsonArray{
        cited(q, 41), cited(q, 10), cited(q, 10, 6),
        cited(QStringLiteral("wrapped needle continues"), 4, 0)});
    ASSERT_TRUE(env.value("ok").toBool()) << QJsonDocument(env).toJson().toStdString();
    EXPECT_EQ(resultAt(env, 0), "hit") << "only the first occurrence was tested";
    EXPECT_EQ(resultAt(env, 1), "hit_displaced");
    EXPECT_EQ(findingFor(env, 1).value("line").toInt(), 4);
    EXPECT_EQ(resultAt(env, 2), "hit");
    EXPECT_EQ(resultAt(env, 3), "hit") << "a wrapped quotation takes the line it starts on";
    EXPECT_EQ(env.value("counts").toObject().value("hit_displaced").toInt(), 1);

    // ANTS-6989 — the walk stops at the first occurrence on or past the cited
    // line; the nearest still wins, and the earlier on a tie.
    const QJsonObject walk = call(dir.path(), QJsonArray{
        cited(q, 22, 0), cited(q, 30, 0), cited(q, 1, 0)});
    ASSERT_TRUE(walk.value("ok").toBool()) << QJsonDocument(walk).toJson().toStdString();
    EXPECT_EQ(findingFor(walk, 0).value("line").toInt(), 4) << "a tie takes the earlier";
    EXPECT_EQ(findingFor(walk, 1).value("line").toInt(), 40);
    EXPECT_EQ(findingFor(walk, 2).value("line").toInt(), 4);

    // The item's tolerance wins over the call's.
    const QJsonObject callTol = call(dir.path(), QJsonArray{cited(q, 10, 0)},
                                     QJsonObject{{"tolerance", 6}});
    EXPECT_EQ(resultAt(callTol, 0), "hit_displaced");
    const QJsonObject callOnly = call(dir.path(), QJsonArray{cited(q, 10)},
                                      QJsonObject{{"tolerance", 6}});
    EXPECT_EQ(resultAt(callOnly, 0), "hit") << "the call-level tolerance is not read";

    // ANTS-8147 — found on the retry, it is measured in the text searched then.
    ASSERT_TRUE(writeFile(dir.filePath("c.cpp"), QByteArray("// a\n").repeated(20) + "// one two\n// three four\n"));
    QJsonObject wrapped = item("c.cpp", "two three");
    wrapped["line"] = 21;
    wrapped["tolerance"] = 0;
    QJsonObject far = wrapped;
    far["line"] = 2;
    const QJsonObject retried = call(dir.path(), QJsonArray{wrapped, far});
    EXPECT_EQ(resultAt(retried, 0), "hit");
    EXPECT_EQ(resultAt(retried, 1), "hit_displaced");
    EXPECT_EQ(findingFor(retried, 1).value("line").toInt(), 21);
}

// INV-12 (ANTS-5732)
TEST(QuotationCheck, Inv12NoLineChangesNothingAndShapesRefuse)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QByteArray subject;
    for (int n = 1; n <= 45; ++n)
        subject += n == 40 ? QByteArray("far down here\n") : "filler " + QByteArray::number(n) + "\n";
    ASSERT_TRUE(writeFile(dir.filePath("s.md"), subject));
    const QJsonObject env = call(dir.path(), QJsonArray{item("s.md", "far down here")});
    EXPECT_EQ(resultAt(env, 0), "hit");
    EXPECT_TRUE(env.value("counts").toObject().contains("hit_displaced"));
    EXPECT_EQ(env.value("counts").toObject().value("hit_displaced").toInt(), 0);

    const auto refusesAtIndex = [&](const QString &key, const QJsonValue &v) {
        QJsonObject o = item("s.md", "far down here");
        o[key] = v;
        const QJsonObject r = call(dir.path(), QJsonArray{o});
        EXPECT_EQ(r.value("code").toString(), "bad_args") << key.toStdString();
        EXPECT_TRUE(r.value("error").toString().contains("items[0]"))
            << r.value("error").toString().toStdString();
    };
    refusesAtIndex("line", 0);
    refusesAtIndex("line", 1.5);
    refusesAtIndex("line", "3");
    refusesAtIndex("tolerance", -1);
    const QJsonObject callBad = call(dir.path(), QJsonArray{item("s.md", "x")},
                                     QJsonObject{{"tolerance", -1}});
    EXPECT_EQ(callBad.value("code").toString(), "bad_args");

    // The handler forwards the call-level tolerance, and the schema declares
    // both new arguments (ANTS-4621: a strict client refuses an undeclared one).
    std::ifstream h(std::string(ANTS_SRC_DIR) + "/remotecontrol_quotation_check.cpp");
    std::stringstream hs;
    hs << h.rdbuf();
    // ANTS-7435 — forwarded through pickPresentKeys with the other arguments.
    const std::string fwd = hs.str().substr(hs.str().find("ants::pickPresentKeys("));
    EXPECT_NE(fwd.substr(0, fwd.find(';')).find("\"tolerance\""), std::string::npos);
    const std::string ci = ants_test::slurpClaudeIntegration();
    const auto schema = ci.find("t[\"name\"] = \"quotation_check\";");
    ASSERT_NE(schema, std::string::npos);
    const std::string body = ci.substr(schema, ci.find("tools.append(t);", schema) - schema);
    EXPECT_NE(body.find("props[\"tolerance\"]"), std::string::npos);
    EXPECT_NE(body.find("ip[\"line\"]"), std::string::npos);
    EXPECT_NE(body.find("ip[\"tolerance\"]"), std::string::npos);
}

// ANTS-7435 (F361) — the "copy the named keys that are present" loop lives
// once, in jsonpresentkeys.h; the handler calls it and holds no copy.
TEST(QuotationCheck, Ants7435PresentKeysSharedHelper) {
    const std::string src = ants_test::slurpFile(ANTS_SRC_DIR "/remotecontrol_quotation_check.cpp");
    ASSERT_FALSE(src.empty());
    EXPECT_NE(src.find("ants::pickPresentKeys("), std::string::npos);
    EXPECT_EQ(ants_test::countOccurrences(src, "req.contains("), 0u);

    const QJsonObject req{{"items", 1}, {"allowed", QJsonValue::Null}, {"other", 2}};
    const QJsonObject got = ants::pickPresentKeys(req, {"items", "allowed", "tolerance"});
    EXPECT_EQ(got.size(), 2);
    EXPECT_TRUE(got.contains(QStringLiteral("allowed")));  // a present null is kept
    EXPECT_FALSE(got.contains(QStringLiteral("tolerance")));
}
