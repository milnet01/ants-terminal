// Feature-conformance test for ANTS-2156 — similar_code `include_bodies`:
// return the FULL enclosing definition for the top matches so a session
// copies an in-repo idiom in one call instead of N follow-up Reads.
// The behavioural half drives cmdSimilarCode on a bare RemoteControl; the
// wiring half source-greps the handler + schema. See spec.md + ROADMAP ANTS-2156.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"
#include "remotecontrol.h"

#include <gtest/gtest.h>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <string>

#ifndef ANTS_SOURCE_DIR
#error "ANTS_SOURCE_DIR compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {
bool has(const std::string &hay, const char *needle) {
    return hay.find(needle) != std::string::npos;
}
}  // namespace

// INV-1 — a shape query locates a func, and `include_bodies` returns its full
// definition, through the verb's own signature-to-symbol parse.
TEST(SimilarCodeBodies, FindThenExtractFullBody) {
    QTemporaryDir dir;
    const QString root = QFileInfo(dir.path()).canonicalFilePath();
    QDir().mkpath(root + "/src");
    QFile f(root + "/src/widget.cpp");
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(
        "void renderFrame(int w, int h) {\n"
        "    int total = w * h;\n"
        "    (void)total;\n"
        "}\n"
        "int unrelatedThing(int n) { return n; }\n");
    f.close();

    QJsonObject req;
    req["caller_cwd"]     = root;
    req["shape"]          = QStringLiteral("void renderFrame(int w, int h)");
    req["include_bodies"] = true;
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdSimilarCode(req).object();
    ASSERT_TRUE(out.value("ok").toBool());
    const QJsonArray matches = out.value("matches").toArray();
    ASSERT_FALSE(matches.isEmpty());
    const QJsonObject top = matches.first().toObject();
    EXPECT_TRUE(top.value("signature").toString().contains(QStringLiteral("renderFrame")));
    // The body spans the whole definition (signature line + interior).
    const QJsonArray body = top.value("body").toArray();
    EXPECT_GE(body.size(), 3);
    bool sawInterior = false;
    for (const auto &lv : body)
        if (lv.toString().contains(QStringLiteral("w * h"))) sawInterior = true;
    EXPECT_TRUE(sawInterior) << "full body should include the function interior";
}

// INV-2 — verb + schema wiring: cmdSimilarCode honours include_bodies and
// reuses ReadRegion; the schema advertises the option.
TEST(SimilarCodeBodies, VerbAndSchemaWiring) {
    const std::string rc = ants_test::stripComments(ants_test::slurpFunctionBody(
        ants_test::slurpRemoteControl(), "RemoteControl::cmdSimilarCode("));
    const std::string ci = ants_test::slurpClaudeIntegration();
    EXPECT_TRUE(has(rc, "include_bodies"));
    EXPECT_TRUE(has(rc, "ReadRegion::extract"));
    EXPECT_TRUE(has(rc, "scSymbolFromSignature"));
    EXPECT_TRUE(has(rc, "body_unavailable"));
    EXPECT_TRUE(has(ci, "include_bodies"));   // advertised in the similar_code schema
}

// INV-3 (ANTS-6642) — a name the file defines twice gives `body_unavailable`,
// as find_definition's include_body does: the symbol extractor returns the
// first definition, which may be another overload than the match.

TEST(SimilarCodeBodies, Ants6642AmbiguousNameGivesNoBody) {
    QTemporaryDir dir;
    const QString root = QFileInfo(dir.path()).canonicalFilePath();
    QDir().mkpath(root + "/src");
    QFile f(root + "/src/widget.cpp");
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(
        "int scale(int a) {\n"
        "    return a * 2;\n"
        "}\n"
        "double scale(double a, double b) {\n"
        "    double r = a * b;\n"
        "    return r;\n"
        "}\n");
    f.close();

    QJsonObject req;
    req["caller_cwd"]     = root;
    req["shape"]          = QStringLiteral("double scale(double a, double b)");
    req["include_bodies"] = true;
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdSimilarCode(req).object();
    ASSERT_TRUE(out.value("ok").toBool());
    bool sawMatch = false;
    for (const auto &v : out.value("matches").toArray()) {
        const QJsonObject m = v.toObject();
        if (!m.value("signature").toString().contains(QStringLiteral("scale"))) continue;
        sawMatch = true;
        EXPECT_TRUE(m.value("body_unavailable").toBool())
            << m.value("signature").toString().toStdString();
        EXPECT_FALSE(m.contains("body"));
    }
    EXPECT_TRUE(sawMatch);
}

// INV-4 (ANTS-7016) — include_bodies blanks secrets as read_region does. The
// bundle main sandboxes XDG_CONFIG_HOME, so claude.mcp_redact_secrets is at
// its default (on).
TEST(SimilarCodeBodies, Ants7016BodiesBlankSecrets) {
    QTemporaryDir dir;
    const QString root = QFileInfo(dir.path()).canonicalFilePath();
    QDir().mkpath(root + "/src");
    const QString token = "ghp_" + QString(36, QChar('a'));
    QFile f(root + "/src/push.cpp");
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(("int pushToken(int a) {\n"
             "    const char *t = \"" + token + "\";\n"
             "    return a + (t != nullptr);\n"
             "}\n").toUtf8());
    f.close();

    QJsonObject req;
    req["caller_cwd"]     = root;
    req["shape"]          = QStringLiteral("int pushToken(int a)");
    req["include_bodies"] = true;
    RemoteControl rc(nullptr);
    const QJsonObject out = rc.cmdSimilarCode(req).object();
    ASSERT_TRUE(out.value("ok").toBool());
    bool sawBody = false;
    for (const auto &v : out.value("matches").toArray()) {
        const QJsonObject m = v.toObject();
        if (!m.contains("body")) continue;
        sawBody = true;
        bool redacted = false;
        for (const auto &line : m.value("body").toArray()) {
            EXPECT_FALSE(line.toString().contains(token)) << line.toString().toStdString();
            redacted = redacted || line.toString().contains(QStringLiteral("[REDACTED:"));
        }
        EXPECT_TRUE(redacted);
    }
    EXPECT_TRUE(sawBody) << "no match carried a body";
}

// INV-5 (ANTS-7127) — a body with a blanked secret says how many were blanked.
// INV-6 (ANTS-5234) — each body is capped, by default and by max_body_bytes.
TEST(SimilarCodeBodies, Ants5234And7127BodyIsCappedAndCountsRedactions) {
    QTemporaryDir dir;
    const QString root = QFileInfo(dir.path()).canonicalFilePath();
    QDir().mkpath(root + "/src");
    QByteArray src = "int hugeOne(int a) {\n    const char *t = \"ghp_" + QByteArray(36, 'a') + "\";\n";
    for (int i = 0; i < 600; ++i)
        src += "    a += " + QByteArray::number(i) + ";  // filler to make this line long\n";
    src += "    return a + (t != nullptr);\n}\n";
    QFile f(root + "/src/huge.cpp");
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(src);
    f.close();

    RemoteControl rc(nullptr);
    const auto match = [&](int maxBody) {
        QJsonObject req;
        req["caller_cwd"]     = root;
        req["shape"]          = QStringLiteral("int hugeOne(int a)");
        req["include_bodies"] = true;
        if (maxBody >= 0) req["max_body_bytes"] = maxBody;
        return rc.cmdSimilarCode(req).object().value("matches").toArray().first().toObject();
    };
    const auto bytes = [](const QJsonObject &m) {
        qsizetype n = 0;
        for (const auto &l : m.value("body").toArray()) n += l.toString().toUtf8().size() + 1;
        return n;
    };
    const QJsonObject dflt = match(-1);
    EXPECT_EQ(dflt.value("redacted").toInt(), 1);
    EXPECT_TRUE(dflt.value("body_truncated").toBool());
    EXPECT_GT(bytes(dflt), 1000);
    EXPECT_LE(bytes(dflt), 8193);
    EXPECT_LE(bytes(match(1000)), 1001);
    EXPECT_FALSE(match(0).value("body_truncated").toBool());
}
