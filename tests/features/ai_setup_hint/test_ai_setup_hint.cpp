// ANTS-7300 — the AI Assistant dialog's setup hint. Contract: spec.md
// beside this file.

#include "aidialog.h"

#include <QLabel>

#include <gtest/gtest.h>

namespace {

// The status label's text: the one label that mentions the endpoint.
QString endpointHint(const AiDialog &d) {
    for (QLabel *l : d.findChildren<QLabel *>())
        if (l->text().contains(QStringLiteral("endpoint"), Qt::CaseInsensitive))
            return l->text();
    return {};
}

}  // namespace

TEST(AiSetupHint, Inv1HintNamesTheSettingsTab) {
    for (const QString &endpoint : {QString(), QStringLiteral("file:///etc/passwd")}) {
        AiDialog d;
        d.setConfig(endpoint, QString(), QStringLiteral("m"), 10);
        const QString hint = endpointHint(d);
        ASSERT_FALSE(hint.isEmpty()) << endpoint.toStdString();
        EXPECT_TRUE(hint.contains(QStringLiteral("Settings")))
            << hint.toStdString();
        EXPECT_TRUE(hint.contains(QStringLiteral("AI Assistant")))
            << hint.toStdString();
        EXPECT_FALSE(hint.contains(QStringLiteral("config.json")))
            << hint.toStdString();
    }
}
