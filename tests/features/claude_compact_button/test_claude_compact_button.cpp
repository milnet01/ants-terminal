// ANTS-7212 — the status bar's Compact button. Contract: spec.md here.

#include "../../_support/window_sandbox.h"

#include "claudeaddon.h"
#include "claudestatuswidgets.h"
#include "claudeupdatewrapper.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLayout>
#include <QProcess>
#include <QPushButton>
#include <QStatusBar>
#include <QString>

#include <memory>

#include <sys/stat.h>
#include <unistd.h>

namespace {

constexpr qint64 kMinute = 60 * 1000;
const QString kMe = QStringLiteral("c17cfddc-0438-4f68-b104-d728c37aedc9");
const QString kOther = QStringLiteral("f437ba4c-7556-4b48-85ea-faf614592950");

using Offer = ClaudeStatusBarController::CompactOffer;

Offer bigChat(const QString &session = kMe) {
    return {.session = session, .tokens = 100000, .compactions = 1, .hears = true};
}

QByteArray asked() {
    QFile f(ClaudeAddon::requestsPath());
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

class CompactButton : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(m_box.init());
        ASSERT_TRUE(QDir().mkpath(QFileInfo(ClaudeAddon::requestsPath()).path()));
        m_bar = std::make_unique<QStatusBar>();
        m_bar->resize(1600, 30);
        m_controller = std::make_unique<ClaudeStatusBarController>(m_bar.get(), nullptr);
        m_controller->applyTheme(QStringLiteral("Dark"));
        m_button = m_bar->findChild<QPushButton *>(QStringLiteral("claudeCompactBtn"));
        ASSERT_NE(m_button, nullptr);
    }
    bool shownFor(const Offer &offer, qint64 nowMs = QDateTime::currentMSecsSinceEpoch()) {
        m_controller->offerCompact(offer, nowMs);
        return !m_button->isHidden();
    }
    // With `claude.compact_offer_tokens` at `tokens`.
    static void setOfferTokens(const QByteArray &tokens) {
        const QString path = qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/ants-terminal/config.json");
        QDir().mkpath(QFileInfo(path).path());
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("{\"claude.compact_offer_tokens\":" + tokens + "}");
        f.close();
        ASSERT_TRUE(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner));
    }

    ants_test::WindowSandbox m_box;
    std::unique_ptr<QStatusBar> m_bar;
    std::unique_ptr<ClaudeStatusBarController> m_controller;
    QPushButton *m_button = nullptr;
};

}  // namespace

TEST_F(CompactButton, Inv4OfferedForABigChatThatCanHear) {
    EXPECT_FALSE(shownFor({}));
    EXPECT_TRUE(shownFor(bigChat()));
    EXPECT_EQ(m_button->text(), QStringLiteral("Compact"));
    EXPECT_TRUE(m_button->toolTip().contains(QStringLiteral("100,000 tokens")));
    Offer offer = bigChat();
    offer.tokens = 99999;
    EXPECT_FALSE(shownFor(offer));
    offer = bigChat();
    offer.hears = false;
    EXPECT_FALSE(shownFor(offer));
}

TEST_F(CompactButton, Inv4TheSizeIsASetting) {
    setOfferTokens("5000");
    Offer offer = bigChat();
    offer.tokens = 5000;
    EXPECT_TRUE(shownFor(offer));
    setOfferTokens("0");
    EXPECT_FALSE(shownFor(bigChat()));
}

TEST_F(CompactButton, Inv4OnlyAProcessThatListens) {
    // This process stands in for Claude, with the add-on's own command.
    EXPECT_FALSE(ClaudeAddon::hears(::getpid()));
    const auto tailOf = [](QProcess &tail, const QString &path) {
        tail.start(QStringLiteral("tail"), {"-q", "-n", "0", "-F", path});
        if (!tail.waitForStarted()) return false;
        // Linux shows a new program's command line a moment after it starts.
        return ants_test::waitUntil([&] {
            QFile line(QStringLiteral("/proc/%1/cmdline").arg(tail.processId()));
            return line.open(QIODevice::ReadOnly) && line.readAll().contains("tail");
        });
    };
    const QString mod = QFileInfo(ClaudeAddon::requestsPath()).path() + QStringLiteral("/claude-mod");
    QProcess other, own;
    ASSERT_TRUE(tailOf(other, mod + QStringLiteral("/../another-file")));
    EXPECT_FALSE(ClaudeAddon::hears(::getpid()));
    ASSERT_TRUE(tailOf(own, mod + QStringLiteral("/../session-requests")));
    EXPECT_TRUE(ClaudeAddon::hears(::getpid()));
    EXPECT_FALSE(ClaudeAddon::hears(0));
    for (QProcess *tail : {&other, &own}) {
        tail->kill();
        tail->waitForFinished();
    }
    EXPECT_FALSE(ClaudeAddon::hears(::getpid()));
}

TEST_F(CompactButton, Inv4OnlyWhereThereIsRoom) {
    const int least = m_bar->minimumSizeHint().width();
    const int width = qMax(m_button->minimumWidth(), m_button->sizeHint().width());
    m_bar->resize(least + width + 100, 30);
    EXPECT_FALSE(shownFor(bigChat()));
    m_bar->resize(least + width + 200, 30);
    EXPECT_TRUE(shownFor(bigChat()));
    m_bar->layout()->activate();   // as the event loop would
    EXPECT_TRUE(shownFor(bigChat())) << "the answer must not flip while nothing changes";

    // The plan pill holds the only room, and gives it up.
    auto *plan = m_bar->findChild<QLabel *>(QStringLiteral("claudePlanChip"));
    ASSERT_NE(plan, nullptr);
    EXPECT_FALSE(shownFor({}));
    plan->setText(QStringLiteral("Plan: 5 h 45% · week 6%"));
    plan->show();
    m_bar->layout()->activate();   // as the event loop would
    EXPECT_TRUE(shownFor(bigChat()));
    EXPECT_TRUE(plan->isHidden());
}

TEST_F(CompactButton, Inv5APressAsksOnce) {
    // Beside the add-on's folder, where requests.js listens.
    EXPECT_EQ(QFileInfo(ClaudeAddon::requestsPath()).path(),
              QFileInfo(ClaudeUpdateWrapper::defaultDir()).path());
    ASSERT_TRUE(shownFor(bigChat()));
    const mode_t umaskBefore = ::umask(022);
    m_button->click();
    ::umask(umaskBefore);
    EXPECT_EQ(asked(), "compact " + kMe.toLatin1() + '\n');
    EXPECT_EQ(QFileInfo(ClaudeAddon::requestsPath()).permissions() & (QFile::ReadGroup | QFile::ReadOther),
              QFile::Permissions());
    EXPECT_FALSE(m_button->isHidden());
    EXPECT_EQ(m_button->text(), QStringLiteral("Compacting…"));
    EXPECT_FALSE(m_button->isEnabled());

    EXPECT_TRUE(shownFor(bigChat(kOther)));
    EXPECT_TRUE(m_button->isEnabled()) << "another tab's chat";
    m_button->click();
    EXPECT_EQ(asked(), "compact " + kMe.toLatin1() + "\ncompact " + kOther.toLatin1() + '\n');

    Offer done = bigChat();
    done.compactions = 2;
    done.tokens = 8000;
    EXPECT_FALSE(shownFor(done));
    done.tokens = 100000;
    EXPECT_TRUE(shownFor(done));
    EXPECT_TRUE(m_button->isEnabled()) << "it compacted, then grew again";
}

TEST_F(CompactButton, Inv5AnUnansweredPressCanBeRepeated) {
    ASSERT_TRUE(shownFor(bigChat()));
    m_button->click();
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    QString said;
    QObject::connect(m_controller.get(), &ClaudeStatusBarController::statusMessageRequested,
                     m_controller.get(), [&](const QString &text, int) { said = text; });
    Offer busy = bigChat();
    busy.busy = true;
    EXPECT_TRUE(shownFor(busy, now += 60 * kMinute));
    EXPECT_FALSE(m_button->isEnabled()) << "a long turn keeps the request";
    EXPECT_TRUE(shownFor(bigChat(), now += 4 * kMinute));
    EXPECT_FALSE(m_button->isEnabled());
    EXPECT_TRUE(shownFor(bigChat(kOther), now += 4 * kMinute));
    EXPECT_TRUE(shownFor(bigChat(), now));
    EXPECT_FALSE(m_button->isEnabled()) << "nobody looked at this chat for a while";
    EXPECT_TRUE(said.isEmpty());
    EXPECT_TRUE(shownFor(bigChat(), now += 6 * kMinute));
    EXPECT_TRUE(m_button->isEnabled());
    EXPECT_TRUE(said.contains(QStringLiteral("/compact"))) << said.toStdString();
}

TEST_F(CompactButton, Inv5OnlyASessionIdIsWritten) {
    EXPECT_FALSE(ClaudeAddon::askToCompact(QStringLiteral("../x")));
    EXPECT_FALSE(ClaudeAddon::askToCompact(QString()));
    EXPECT_FALSE(ClaudeAddon::askToCompact(kMe + QLatin1Char('\n') + kOther));
    EXPECT_TRUE(asked().isEmpty());
}
