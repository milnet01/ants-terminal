// ANTS-7279 — every --remote refusal carries a code. Contract: spec.md
// beside this file.

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTemporaryDir>

#include "../../_support/xdg_guard.h"
#include "remotecontrol.h"

namespace {

// One request line over the socket, and the reply it gets.
QJsonObject ask(const QString &path, const QByteArray &line) {
    QLocalSocket s;
    s.connectToServer(path);
    if (!s.waitForConnected(2000)) return {};
    s.write(line + '\n');
    QByteArray reply;
    QElapsedTimer clock;
    clock.start();
    while (!reply.endsWith('\n') && clock.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        reply += s.readAll();
    }
    return QJsonDocument::fromJson(reply).object();
}

}  // namespace

// INV-1
TEST(RcRefusalCodes, Inv1EveryRefusalCarriesACode) {
    QTemporaryDir dir;
    const QString path = dir.path() + QStringLiteral("/rc.sock");
    RemoteControl rc(nullptr);
    bool started = false;
    {
        ants_test::XdgGuard envGuard;
        envGuard.setEnv("ANTS_REMOTE_SOCKET", path.toLocal8Bit());
        started = rc.start();
    }
    ASSERT_TRUE(started);
    const struct { const char *line; const char *code; } cases[] = {
        {R"({"cmd":"send-text"})", "bad_args"},
        {R"({"cmd":"send-text","text":"x","tab":1.5})", "bad_args"},
        {R"({"cmd":"select-window"})", "bad_args"},
        {R"({"cmd":"set-title"})", "bad_args"},
        {R"({"cmd":"set-title","title":"t","tab":1.5})", "bad_args"},
        {R"({"cmd":"launch"})", "bad_args"},
        {R"({"cmd":"no-such-command"})", "bad_mode"},
        {"not json", "bad_args"},
    };
    for (const auto &c : cases) {
        const QJsonObject r = ask(path, c.line);
        EXPECT_FALSE(r.value(QStringLiteral("ok")).toBool(true)) << c.line;
        EXPECT_EQ(r.value(QStringLiteral("code")).toString(), QLatin1String(c.code))
            << c.line << " -> " << QJsonDocument(r).toJson(QJsonDocument::Compact).toStdString();
    }
}
