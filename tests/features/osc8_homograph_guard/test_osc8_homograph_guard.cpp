// Feature-conformance test for spec.md (ANTS-2119 terminalwidget M2).
//
// INV-1..6: pure classification of the OSC 8 phishing guard — no widget, no
// modal dialog. classifyHyperlink is a static policy function split out of
// openHyperlink. INV-8 and INV-9 drive a widget headless and answer the dialog.

#include <gtest/gtest.h>
#include "terminalwidget.h"
#include "../../_support/srcgrep.h"

#include "terminalgrid.h"
#include "vtparser.h"

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QKeyEvent>
#include <QMessageBox>
#include <QString>
#include <QTimer>
#include <QUrl>

#include <string>
#include <vector>

// INV-8 — stands in for the desktop's browser launcher, so no test run opens
// a real browser. QDesktopServices calls a handler by slot name.
class Osc8UrlRecorder : public QObject {
    Q_OBJECT
public:
    std::vector<QUrl> opened;
public slots:
    void open(const QUrl &url) { opened.push_back(url); }
};

namespace {
using HW = TerminalWidget::HyperlinkWarning;

HW classify(const char *label, const char *url) {
    return TerminalWidget::classifyHyperlink(QString::fromUtf8(label),
                                             QString::fromUtf8(url));
}
}  // namespace

// INV-1 — label host matches URL host → no warning (www. stripped).
TEST(Osc8HomographGuard, Inv1MatchingHostNoWarn) {
    EXPECT_EQ(classify("github.com", "https://github.com/anthropics"), HW::None);
    EXPECT_EQ(classify("www.github.com", "https://github.com/x"), HW::None);
    EXPECT_EQ(classify("github.com", "https://www.github.com/x"), HW::None);
}

// INV-2 — label looks like host A, URL is host B → LabelHostMismatch.
TEST(Osc8HomographGuard, Inv2MismatchedHostWarns) {
    EXPECT_EQ(classify("github.com", "https://evil.example/login"),
              HW::LabelHostMismatch);
    // Embedded host in a longer label still counts.
    EXPECT_EQ(classify("visit github.com now", "https://evil.example/x"),
              HW::LabelHostMismatch);
}

// INV-3 — benign descriptive label (no host token) over a benign host → no
// warning (no confirmation fatigue). NB: a label that itself looks like a host
// (e.g. "report.pdf" — dot + 2+ letters) is still treated as a host claim by the
// existing regex and can mismatch; that pre-existing ambiguity is out of scope
// for this M2 fix, which only broadens the label-*less* case.
TEST(Osc8HomographGuard, Inv3BenignLabelBenignHostNoWarn) {
    EXPECT_EQ(classify("Download", "https://github.com/releases"), HW::None);
    EXPECT_EQ(classify("click here", "https://docs.example.org/guide"), HW::None);
    EXPECT_EQ(classify("Open the release", "https://github.com/x"), HW::None);
}

// INV-4 — non-host label + punycode/IDN destination → SuspiciousDestination.
TEST(Osc8HomographGuard, Inv4PunycodeDestinationWarns) {
    EXPECT_EQ(classify("Download", "https://xn--pypal-4ve.com/login"),
              HW::SuspiciousDestination);
}

// INV-5 — non-host label + bare public IP → SuspiciousDestination; loopback and
// link-local stay None so dev-server links don't nag.
TEST(Osc8HomographGuard, Inv5RawIpDestination) {
    EXPECT_EQ(classify("click here", "http://203.0.113.7/payload"),
              HW::SuspiciousDestination);
    EXPECT_EQ(classify("open", "http://127.0.0.1:8888/notebook"), HW::None);
    EXPECT_EQ(classify("local", "http://[::1]:3000/"), HW::None);
    EXPECT_EQ(classify("dev", "http://169.254.10.1/"), HW::None);  // link-local
}

// INV-6 — no host at all (mailto:) → None.
TEST(Osc8HomographGuard, Inv6NoHostNoWarn) {
    EXPECT_EQ(classify("email me", "mailto:someone@example.com"), HW::None);
}

// INV-7 — openHyperlink owns its span (ANTS-5028). The warning dialog runs a
// nested event loop that can clear the span cache, so a reference into the
// cache would dangle. Source scrape: the dialog path needs a modal.
TEST(Osc8HomographGuard, Inv7OpenHyperlinkTakesSpanByValue) {
    const std::string header = ants_test::squashWhitespace(
        ants_test::slurpFile(SRC_TERMINALWIDGET_H_PATH));
    ASSERT_FALSE(header.empty()) << "terminalwidget.h not readable";
    EXPECT_NE(header.find("void openHyperlink(UrlSpan span);"),
              std::string::npos)
        << "openHyperlink must take its UrlSpan by value";
}

// INV-8 (ANTS-6967) — URL quick-select opens an OSC 8 link through the same
// check a click gets. Drives the widget: an OSC 8 link whose text ("click
// here") hides a raw public IP, quick-select on, then the label key.
namespace {

constexpr const char *kHiddenUrl = "http://203.0.113.7/payload";
constexpr const char *kSchemes[] = {"http", "https", "mailto"};

struct QuickSelectHarness {
    TerminalWidget w;
    VtParser parser{[this](const VtAction &a) { w.grid()->processAction(a); }};
    Osc8UrlRecorder recorder;
    QString dialogTitle;   // the warning's title, empty when none was shown

    // One OSC 8 link on screen: `text` over `url`.
    explicit QuickSelectHarness(const char *url = kHiddenUrl,
                                const char *text = "click here") {
        w.grid()->resize(6, 60);
        for (const char *scheme : kSchemes)
            QDesktopServices::setUrlHandler(QString::fromLatin1(scheme), &recorder, "open");
        // A null url prints `text` alone, with no link round it.
        const std::string link =
            url ? std::string("\x1B]8;;") + url + "\x07" + text + "\x1B]8;;\x07\r\n"
                : std::string(text) + "\r\n";
        parser.feed(link.data(), static_cast<int>(link.size()));
    }
    ~QuickSelectHarness() {
        for (const char *scheme : kSchemes)
            QDesktopServices::unsetUrlHandler(QString::fromLatin1(scheme));
    }

    // Quick-select, press the only label ("a"), and answer any warning with
    // `answer`. The warning runs a nested event loop; the timer fires inside it.
    // `output` arrives while the labels are shown.
    void pickOnlyLabel(QMessageBox::StandardButton answer, const char *stray = nullptr,
                       const std::string &output = {}) {
        QTimer answerer;
        answerer.setInterval(10);
        QObject::connect(&answerer, &QTimer::timeout, [&] {
            for (QWidget *top : QApplication::topLevelWidgets()) {
                auto *box = qobject_cast<QMessageBox *>(top);
                if (!box || !box->isVisible()) continue;
                dialogTitle = box->windowTitle();
                answerer.stop();
                if (QAbstractButton *b = box->button(answer)) b->click();
                else box->reject();
                return;
            }
        });
        answerer.start();
        w.enterUrlQuickSelect();
        parser.feed(output.data(), static_cast<int>(output.size()));
        if (stray) {
            QKeyEvent miss(QEvent::KeyPress, Qt::Key_Z, Qt::NoModifier, QString::fromLatin1(stray));
            QCoreApplication::sendEvent(&w, &miss);
        }
        QKeyEvent key(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QCoreApplication::sendEvent(&w, &key);
        answerer.stop();
    }
};

}  // namespace

TEST(Osc8HomographGuard, Inv8QuickSelectWarnsAndCancelKeepsLinkClosed) {
    QuickSelectHarness h;
    h.pickOnlyLabel(QMessageBox::Cancel);
    EXPECT_EQ(h.dialogTitle.toStdString(), "Suspicious hyperlink")
        << "quick-select opened the OSC 8 link without the lookalike-link check";
    EXPECT_TRUE(h.recorder.opened.empty())
        << "the link opened although the warning was cancelled";
}

TEST(Osc8HomographGuard, Inv8QuickSelectOpensAfterConfirm) {
    QuickSelectHarness h;
    h.pickOnlyLabel(QMessageBox::Open);
    EXPECT_EQ(h.dialogTitle.toStdString(), "Suspicious hyperlink")
        << "quick-select opened the OSC 8 link without the lookalike-link check";
    ASSERT_EQ(h.recorder.opened.size(), 1u);
    EXPECT_EQ(h.recorder.opened.front().toString().toStdString(), kHiddenUrl);
}

// INV-9 (ANTS-6977) — quick-select opens a non-http OSC 8 link as a click
// does, not copy it. "email me" holds no address, so no email label competes.
TEST(Osc8HomographGuard, Inv9QuickSelectOpensMailtoLinkAsAClickDoes) {
    QuickSelectHarness h("mailto:someone@example.com", "email me");
    h.pickOnlyLabel(QMessageBox::Open);
    EXPECT_TRUE(h.dialogTitle.isEmpty()) << "a mailto: link needs no warning";
    ASSERT_EQ(h.recorder.opened.size(), 1u)
        << "quick-select did not open the mailto: link a click opens";
    EXPECT_EQ(h.recorder.opened.front().toString().toStdString(),
              "mailto:someone@example.com");
}

// INV-9 — a plain-text SHA is copied, not opened.
TEST(Osc8HomographGuard, Inv9QuickSelectCopiesAPlainTextSha) {
    QApplication::clipboard()->clear();
    QuickSelectHarness h(nullptr, "commit 1a2b3c4d5e6f");
    h.pickOnlyLabel(QMessageBox::Cancel);
    EXPECT_EQ(QApplication::clipboard()->text().toStdString(), "1a2b3c4d5e6f");
    EXPECT_TRUE(h.recorder.opened.empty()) << "quick-select opened a plain-text match";
}

// INV-10 (ANTS-5825) — a letter that matches no label does not stop the next.
TEST(Osc8HomographGuard, Inv10QuickSelectRecoversFromAStrayLetter) {
    QuickSelectHarness h("mailto:someone@example.com", "email me");
    h.pickOnlyLabel(QMessageBox::Open, "z");
    ASSERT_EQ(h.recorder.opened.size(), 1u)
        << "after one unmatched letter no label matched";
}

// INV-11 (ANTS-8069) — a host split over two links is read whole.
TEST(Osc8HomographGuard, Inv11TouchingLinksReadAsOneLabel) {
    QuickSelectHarness h("http://evil.example/a",
                         "goo\x1B]8;;\x07\x1B]8;;http://evil.example/b\x07gle.com");
    h.pickOnlyLabel(QMessageBox::Cancel);
    EXPECT_EQ(h.dialogTitle.toStdString(), "Suspicious hyperlink")
        << "google.com over evil.example passed as two harmless labels";
    EXPECT_TRUE(h.recorder.opened.empty());
}

// INV-12 (ANTS-8069) — the check reads the text the user picked.
TEST(Osc8HomographGuard, Inv12LaterOutputDoesNotChangeTheLabel) {
    QuickSelectHarness h("http://evil.example/a", "github.com");
    h.pickOnlyLabel(QMessageBox::Cancel, nullptr, "\x1b[1;1H\x1b[2Kdownload");
    EXPECT_EQ(h.dialogTitle.toStdString(), "Suspicious hyperlink")
        << "the row was rewritten, and the check read the new text";
    EXPECT_TRUE(h.recorder.opened.empty());
}

// AUTOMOC: Osc8UrlRecorder is a QObject declared in this file.
#include "test_osc8_homograph_guard.moc"
