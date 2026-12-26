// ANTS-5083 — the audit dialog skips oversized project files. Contract:
// spec.md beside this file.

#include "auditdialog.h"
#include "config.h"

#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#include "../../_support/xdg_guard.h"
#include "../../_support/testfiles.h"

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QtGlobal>

namespace {

// Well past the cap, whatever it is retuned to (spec.md § Out of scope).
constexpr qint64 kPadBytes = 40LL * 1024 * 1024;

constexpr char kRulePack[] = R"({"rules":[{"id":"cap_probe","command":"true"}]})";

using ants_test::writeFile;

bool hasCheck(const AuditDialog &dlg, const QString &id) {
    for (const AuditCheck &c : dlg.checksForTest())
        if (c.id == id) return true;
    return false;
}

QString functionBody(const QString &src, const QString &signature) {
    return QString::fromStdString(
        ants_test::slurpFunctionBody(src.toStdString(), signature.toStdString()));
}

class AuditStateFileCaps : public ::testing::Test {
protected:
    void SetUp() override { m_env.setEnv("ANTS_AUDIT_TRUST_UNSAFE", "1"); }
    ants_test::XdgGuard m_env;
};

}  // namespace

// INV-1
TEST_F(AuditStateFileCaps, OversizedRulePackIsSkipped) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    QByteArray padded = kRulePack;
    padded.append(QByteArray(kPadBytes, ' '));
    ASSERT_TRUE(writeFile(tmp.filePath(QStringLiteral("audit_rules.json")), padded));

    Config cfg;
    AuditDialog dlg(tmp.path(), nullptr, &cfg);
    EXPECT_FALSE(hasCheck(dlg, QStringLiteral("cap_probe")))
        << "an oversized audit_rules.json was read and loaded";
}

// INV-2
TEST_F(AuditStateFileCaps, NormalRulePackLoads) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(tmp.filePath(QStringLiteral("audit_rules.json")), kRulePack));

    Config cfg;
    AuditDialog dlg(tmp.path(), nullptr, &cfg);
    EXPECT_TRUE(hasCheck(dlg, QStringLiteral("cap_probe")))
        << "a normal audit_rules.json no longer loads";
}

// INV-3, second sentence — a refused read appends and converts nothing.
TEST_F(AuditStateFileCaps, OversizedSuppressFileIsAppendedToNotRewritten) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString path = tmp.filePath(QStringLiteral(".audit_suppress"));
    // A v1 line first: a converting rewrite would be visible.
    const QByteArray original = "legacy-key\n#" + QByteArray(kPadBytes, 'x') + "\n";
    ASSERT_TRUE(writeFile(path, original));

    Config cfg;
    AuditDialog dlg(tmp.path(), nullptr, &cfg);
    ASSERT_TRUE(dlg.saveSuppressionForTest(QStringLiteral("new-key")));

    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    const QByteArray after = f.readAll();
    EXPECT_TRUE(after.startsWith(original)) << "the oversized file was rewritten";
    EXPECT_TRUE(after.mid(original.size()).contains("\"key\":\"new-key\""))
        << "the entry was not appended";
}

// INV-6 of audit_learned_fp_filtering — a .audit_suppress entry with a context
// hides its finding only while the code is the same; one without always does.
TEST_F(AuditStateFileCaps, SuppressionLapsesWhenItsCodeChanges) {
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(writeFile(tmp.filePath(QStringLiteral("a.c")), "one\ntwo\nthree\n"));
    Finding f;
    f.checkId = QStringLiteral("rule");
    f.file = QStringLiteral("a.c");
    f.line = 2;
    f.message = QStringLiteral("bad");
    f.dedupKey = QString(24, QLatin1Char('a'));
    const QByteArray context =
        ants::auditfp::Ledger(tmp.path()).contextAt(f.file, f.line).toLatin1();
    ASSERT_FALSE(context.isEmpty());

    const auto hidden = [&](const QByteArray &source, const QByteArray &extra) {
        EXPECT_TRUE(writeFile(tmp.filePath(QStringLiteral("a.c")), source));
        EXPECT_TRUE(writeFile(tmp.filePath(QStringLiteral(".audit_suppress")),
                              "{\"key\":\"" + f.dedupKey.toLatin1() + "\"" + extra + "}\n"));
        f.context = ants::auditfp::Ledger(tmp.path()).contextAt(f.file, f.line);
        Config cfg;
        AuditDialog dlg(tmp.path(), nullptr, &cfg);
        return dlg.isSuppressedForTest(f);
    };
    const QByteArray held = ",\"context\":\"" + context + "\"";
    EXPECT_TRUE(hidden("one\ntwo\nthree\n", held));
    EXPECT_FALSE(hidden("one\nTWO\nthree\n", held)) << "the code changed";
    EXPECT_TRUE(hidden("one\nTWO\nthree\n", "")) << "an older entry";
}

// INV-3
TEST_F(AuditStateFileCaps, EveryReaderUsesTheCappedRead) {
    const QString src = QString::fromStdString(
        ants_test::stripComments(ants_test::slurpAuditDialog()));
    ASSERT_FALSE(src.isEmpty()) << "AuditDialog sources not readable";
    const char *const readers[] = {
        "int AuditDialog::loadUserRules()",
        "void AuditDialog::loadSuppressions()",
        "bool AuditDialog::saveSuppression(",
        "void AuditDialog::loadBaseline()",
        "AuditDialog::TrendSnapshot AuditDialog::loadLastSnapshot() const",
        "void AuditDialog::appendSnapshot(",
    };
    for (const char *sig : readers) {
        const QString body = functionBody(src, QString::fromLatin1(sig));
        ASSERT_FALSE(body.isEmpty()) << sig << " not found";
        EXPECT_TRUE(body.contains(QStringLiteral("readAuditStateFile(")))
            << sig << " does not use the capped read";
        EXPECT_FALSE(body.contains(QStringLiteral("readAll()")))
            << sig << " still reads the file whole";
    }
}
