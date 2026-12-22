// The tab tooltip has one writer — see spec.md. ANTS-5081.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>

#include <gtest/gtest.h>

#include "../../_support/srcgrep.h"


namespace {

QString sibling(const char *name) {
    const QDir src = QDir(QStringLiteral(SRC_DIR));
    QFile f(src.filePath(QString::fromLatin1(name)));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return QString();
    return QString::fromUtf8(f.readAll());
}

QString functionBody(const QString &src, const QString &signature) {
    const int start = src.indexOf(signature);
    if (start < 0) return QString();
    const int brace = src.indexOf(QChar('{'), start);
    if (brace < 0) return QString();
    int depth = 1;
    int i = brace + 1;
    while (i < src.size() && depth > 0) {
        if (src.at(i) == QChar('{')) ++depth;
        else if (src.at(i) == QChar('}')) --depth;
        ++i;
    }
    return src.mid(brace, i - brace);
}

}  // namespace

// INV-1
TEST(TabTooltipSingleWriter, TabBarPaintWritesNoTooltip) {
    const QString body = functionBody(sibling("coloredtabbar.cpp"),
        QStringLiteral("void ColoredTabBar::paintEvent("));
    ASSERT_FALSE(body.isEmpty()) << "ColoredTabBar::paintEvent not found";
    EXPECT_FALSE(body.contains(QStringLiteral("setTabToolTip(")))
        << "paintEvent overwrites the controller's per-tool tab tooltip";
}

// INV-2
TEST(TabTooltipSingleWriter, ControllerWritesTheTooltip) {
    const QString src = QString::fromStdString(ants_test::slurpClaudeStatusWidgets());
    ASSERT_FALSE(src.isEmpty()) << "claudestatuswidgets.cpp not readable";
    // Scoped to attach(), where the tooltip is built from the tracker's
    // state: a coarse "Claude: <state>" string would not name the tool.
    const std::string code = ants_test::squashWhitespace(
        ants_test::stripComments(src.toStdString()));
    const std::string attach = ants_test::slurpFunctionBody(
        code, "void ClaudeStatusBarController::attach(");
    ASSERT_FALSE(attach.empty()) << "ClaudeStatusBarController::attach not found";
    EXPECT_NE(attach.find("stateFace(claudestate::fromShell(m_tracker->shellState("),
              std::string::npos) << "the tooltip no longer reads the tracker's state";
    EXPECT_NE(attach.find("const QString tip = face.tip.isEmpty() ? face.text : face.tip; "
                          "m_tabWidget->setTabToolTip(i, tip);"),
              std::string::npos) << "the tab tooltip is not the state's own text";
    EXPECT_NE(ants_test::slurpFunctionBody(code, "StateFace stateFace(const claudestate::Resolved")
                  .find("r.tool"),
              std::string::npos) << "the state text no longer names the tool in use";
}
