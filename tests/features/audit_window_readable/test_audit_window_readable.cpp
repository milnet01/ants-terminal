// ANTS-8019 — the Project Audit window reads whole. Contract: spec.md beside
// this file.

#include "auditdialog.h"
#include "config.h"
#include "themes.h"
#include "toggleswitch.h"
#include "../../_support/srcgrep.h"

#include <gtest/gtest.h>
#include "../../_support/app_sheet.h"
#include "../../_support/xdg_guard.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScopeGuard>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextFrame>

#include <algorithm>

namespace {

// Words a finding can carry that look like the window's own markup.
const QString kColourWords = QStringLiteral("style='color:#8B0000;'");

// One check per severity; each finds line 2 of a.txt.
QList<AuditCheck> onePerSeverity() {
    QList<AuditCheck> checks;
    for (const Severity s : {Severity::Blocker, Severity::Critical, Severity::Major,
                             Severity::Minor, Severity::Info}) {
        AuditCheck c;
        c.id = QStringLiteral("check%1").arg(static_cast<int>(s));
        c.name = c.id;
        c.category = QStringLiteral("General");
        c.severity = s;
        c.light = true;
        c.timeoutMs = 30000;
        c.command = QStringLiteral("echo \"a.txt:2: ") + kColourWords
                    + QStringLiteral(" %1\"").arg(c.id);
        checks << c;
    }
    return checks;
}

void run(AuditDialog &dlg) {
    dlg.runChecksForTest(onePerSeverity());
    QElapsedTimer t;
    t.start();
    while (!dlg.runFinishedForTest() && t.elapsed() < 20000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    ASSERT_TRUE(dlg.runFinishedForTest());
}

QTextBrowser *resultsOf(const AuditDialog &dlg) {
    for (QTextBrowser *b : dlg.findChildren<QTextBrowser *>())
        if (b->toPlainText().contains(QStringLiteral("Audit Summary"))) return b;
    return nullptr;
}

void openDetails(QTextBrowser *results, const AuditDialog &dlg) {
    for (const CheckResult &r : dlg.resultsForTest())
        for (const Finding &f : r.findings)
            emit results->anchorClicked(QUrl(QStringLiteral("ants-expand://") + f.dedupKey));
}

// What is painted behind `fragment`: its own background, else its block's,
// else that of the nearest frame that has one, else the page's.
QColor behind(const QTextFragment &fragment, const QTextBlock &block, const QColor &page) {
    if (fragment.charFormat().background().style() != Qt::NoBrush)
        return fragment.charFormat().background().color();
    if (block.blockFormat().background().style() != Qt::NoBrush)
        return block.blockFormat().background().color();
    for (QTextFrame *f = QTextCursor(block).currentFrame(); f; f = f->parentFrame())
        if (f->frameFormat().background().style() != Qt::NoBrush)
            return f->frameFormat().background().color();
    return page;
}

bool makeProject(const QTemporaryDir &project) {
    QFile f(project.filePath(QStringLiteral("a.txt")));
    return f.open(QIODevice::WriteOnly) && f.write("one\ntwo\nthree\n") > 0;
}

}  // namespace

// INV-1
TEST(AuditWindowReadable, ButtonsShowTheirWholeLabels) {
    ants_test::XdgGuard env;
    const QFont before = QApplication::font();
    const auto restore = qScopeGuard([&] { QApplication::setFont(before); });
    for (const int points : {9, 14, 20}) {
        SCOPED_TRACE(points);
        QFont font = before;
        font.setPointSize(points);
        QApplication::setFont(font);
        ants_test::AppSheet sheet;
        QTemporaryDir project;
        ASSERT_TRUE(project.isValid() && makeProject(project));
        Config cfg;
        AuditDialog dlg(project.path(), nullptr, &cfg);
        dlg.show();
        run(dlg);
        QCoreApplication::processEvents();

        int seen = 0;
        QList<QRect> placed;
        for (const QPushButton *b : dlg.findChildren<QPushButton *>()) {
            if (!b->isVisible()) continue;
            ++seen;
            EXPECT_GE(b->width(), b->sizeHint().width()) << b->text().toStdString();
            const QRect at(b->mapTo(&dlg, QPoint(0, 0)), b->size());
            EXPECT_TRUE(dlg.rect().contains(at)) << b->text().toStdString() << " is outside";
            for (const QRect &other : std::as_const(placed))
                EXPECT_FALSE(at.intersects(other)) << b->text().toStdString() << " is overlapped";
            placed << at;
        }
        EXPECT_GE(seen, 15) << "the run's own buttons are not showing";
        EXPECT_EQ(dlg.width(), 1050) << "the buttons widened the window";
    }
}

// INV-2
TEST(AuditWindowReadable, EverySwitchIsInView) {
    ants_test::XdgGuard env;
    ants_test::AppSheet sheet;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid() && makeProject(project));
    // A check whose description is far longer than the window is wide.
    env.setEnv("ANTS_AUDIT_TRUST_UNSAFE", "1");
    const QString longText = QStringLiteral("long description ").repeated(30).trimmed();
    QFile rules(project.filePath(QStringLiteral("audit_rules.json")));
    ASSERT_TRUE(rules.open(QIODevice::WriteOnly));
    rules.write(QStringLiteral(R"({"rules":[{"id":"long","name":"Long","category":"General",)"
                               R"("description":"%1","command":"true"}]})").arg(longText).toUtf8());
    rules.close();
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    dlg.show();
    QCoreApplication::processEvents();
    const auto labels = dlg.findChildren<QLabel *>();
    EXPECT_TRUE(std::any_of(labels.begin(), labels.end(), [&](const QLabel *l) {
        return l->text().endsWith(QChar(0x2026)) && l->toolTip().contains(longText);
    })) << "the long description is not shortened, or its tooltip is not whole";

    int lists = 0;
    for (const QScrollArea *area : dlg.findChildren<QScrollArea *>()) {
        if (area->findChildren<ToggleSwitch *>().isEmpty()) continue;
        ++lists;
        EXPECT_EQ(area->horizontalScrollBar()->maximum(), 0)
            << "the check list is wider than its scroll area";
    }
    EXPECT_EQ(lists, 1);
}

// INV-3 — the stylesheet names the theme on show, and the config stays on
// Dark: an auto-profile shows a theme without saving it.
TEST(AuditWindowReadable, TextReadsInEveryThemeSwitchedTo) {
    ants_test::XdgGuard env;
    const ants_test::AppSheet restoreAfter;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid() && makeProject(project));
    Config cfg;
    AuditDialog dlg(project.path(), nullptr, &cfg);
    run(dlg);
    QTextBrowser *results = resultsOf(dlg);
    ASSERT_NE(results, nullptr);
    openDetails(results, dlg);

    for (const Theme &theme : Themes::all()) {
        SCOPED_TRACE(theme.name.toStdString());
        qApp->setStyleSheet(themedstylesheet::buildAppStylesheet(theme));
        QCoreApplication::processEvents();   // the window recolours after the switch
        const QString text = results->toPlainText();
        EXPECT_EQ(text.count(kColourWords), 5) << "a finding's own words were changed";
        EXPECT_TRUE(text.contains(QStringLiteral("three"))) << "no details were opened";

        int coloured = 0;
        for (QTextBlock b = results->document()->begin(); b.isValid(); b = b.next()) {
            for (auto it = b.begin(); !it.atEnd(); ++it) {
                const QTextFragment part = it.fragment();
                if (part.text().trimmed().isEmpty()) continue;
                const QBrush own = part.charFormat().foreground();
                const QColor ink = own.style() == Qt::NoBrush ? theme.textPrimary : own.color();
                if (own.style() != Qt::NoBrush) ++coloured;
                const QColor under = behind(part, b, theme.bgPrimary);
                EXPECT_GE(Themes::contrastRatio(ink, under), 4.5)
                    << ink.name().toStdString() << " on " << under.name().toStdString()
                    << ": " << part.text().left(40).toStdString();
            }
        }
        EXPECT_GE(coloured, 20) << "the walk saw no coloured text";

        // The labels carry their colour in their sheet or their markup.
        static const QRegularExpression colour(QStringLiteral("color: ?(#[0-9a-f]{6})"));
        int labels = 0;
        for (const QLabel *l : dlg.findChildren<QLabel *>()) {
            const auto m = colour.match(l->styleSheet() + l->text());
            if (!m.hasMatch()) continue;
            ++labels;
            EXPECT_GE(Themes::contrastRatio(QColor(m.captured(1)), theme.bgSecondary), 4.5)
                << m.captured(1).toStdString() << ": " << l->text().left(40).toStdString();
        }
        EXPECT_GE(labels, 10);
    }
}

// INV-4
TEST(AuditWindowReadable, PillAndProgressLabelsStandOutFromTheirFill) {
    ants_test::XdgGuard env;
    QTemporaryDir project;
    ASSERT_TRUE(project.isValid() && makeProject(project));
    // The best contrast any pixel of `area` has with `fill`.
    auto labelContrast = [](const QImage &img, const QRect &area, const QColor &fill) {
        double best = 1;
        for (int y = area.top(); y <= area.bottom(); ++y)
            for (int x = area.left(); x <= area.right(); ++x)
                best = std::max(best, Themes::contrastRatio(img.pixelColor(x, y), fill));
        return best;
    };
    for (const Theme &theme : Themes::all()) {
        SCOPED_TRACE(theme.name.toStdString());
        ants_test::AppSheet sheet(theme.name);
        Config cfg;
        AuditDialog dlg(project.path(), nullptr, &cfg);

        auto *bar = dlg.findChild<QProgressBar *>();
        ASSERT_NE(bar, nullptr);
        bar->resize(300, 24);
        bar->setRange(0, 1);
        for (const int value : {0, 1}) {
            bar->setValue(value);
            const QImage img = bar->grab().toImage();
            const QColor fill = img.pixelColor(20, 12);
            EXPECT_EQ(fill, value ? theme.accent : theme.bgPrimary);
            EXPECT_GE(labelContrast(img, img.rect().adjusted(100, 4, -100, -4), fill), 4.5)
                << "percentage on " << fill.name().toStdString();
        }

        int pills = 0;
        for (QPushButton *b : dlg.findChildren<QPushButton *>()) {
            if (!QStringList{"BLK", "CRT", "MAJ", "MIN", "INF"}.contains(b->text())) continue;
            ++pills;
            const QImage img = b->grab().toImage();
            const QColor fill = img.pixelColor(img.width() / 2, 3);
            EXPECT_GE(labelContrast(img, img.rect().adjusted(6, 6, -6, -6), fill), 4.5)
                << b->text().toStdString() << " on " << fill.name().toStdString();
        }
        EXPECT_EQ(pills, 5);
    }
}

// INV-5 — ANTS-5841: a switch's state-change event names the bit that changed.
TEST(AuditWindowReadable, SwitchAnnouncesItsCheckedChange) {
    const QString path = QFileInfo(QString::fromUtf8(__FILE__)).absolutePath()
                         + QStringLiteral("/../../../src/toggleswitch.cpp");
    const std::string src = ants_test::stripComments(
        ants_test::slurpFile(path.toUtf8().constData()));
    ASSERT_FALSE(src.empty());
    EXPECT_NE(src.find("changed.checked = true;"), std::string::npos);
    EXPECT_NE(src.find("QAccessibleStateChangeEvent ev(obj, changed);"), std::string::npos)
        << "the event carries no changed state";
}
