// ANTS-1679, ANTS-1789 — start-up constants stay inside their file. See spec.md.

#include "../../_support/srcgrep.h"

#include <QDir>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <gtest/gtest.h>

TEST(StaticInitOrder, NoFileScopeConstantCallsAnotherFile) {
    // Column 0 is file or namespace scope in this code. The type holds no `&`,
    // so a function returning a reference is not read as an object.
    static const QRegularExpression object(
        QStringLiteral(R"(^(?:static |inline )*const [\w:<>, ]+?\b(\w+)\s*[=({]([^;]*);)"),
        QRegularExpression::MultilineOption);
    static const QRegularExpression call(QStringLiteral(R"(\b(?!Q[A-Z])[A-Z]\w*::[a-z]\w*\()"));
    const QStringList exempt{
        QStringLiteral("RoadmapParse::statusWordsProse("),   // inline; reads constexpr kStatuses
    };

    const QDir src(QStringLiteral(ANTS_RC_SRC_DIR));
    const QStringList files = src.entryList({QStringLiteral("*.cpp")}, QDir::Files);
    ASSERT_GT(files.size(), 50);
    QStringList found;
    int objects = 0;
    for (const QString &name : files) {
        const QString text = QString::fromStdString(ants_test::stripComments(
            ants_test::slurpFile(src.filePath(name).toStdString())));
        for (auto it = object.globalMatch(text); it.hasNext();) {
            const auto m = it.next();
            ++objects;
            for (auto calls = call.globalMatch(m.captured(2)); calls.hasNext();) {
                const QString callee = calls.next().captured(0);
                if (!exempt.contains(callee))
                    found << name + QStringLiteral(": ") + m.captured(1) + QStringLiteral(" calls ")
                                 + callee + QLatin1Char(')');
            }
        }
    }
    EXPECT_GT(objects, 20) << "the pattern no longer finds the constants";
    EXPECT_EQ(found.join(QLatin1Char('\n')).toStdString(), "");
}
