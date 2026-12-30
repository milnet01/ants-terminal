// Feature-conformance test for the request_secret verb: INV-1, INV-3 and INV-9
// of docs/specs/ANTS-7223-secret-box.md. A shell script stands in for
// ants-secret-box and writes down each request it is given.

#include "secretrequests.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QThread>

#include <memory>

namespace {

constexpr const char *kSaved = R"(echo '{"status":"saved","replaced":true,"gitignore_added":false}')";
// Answers once the test makes the file `go`.
constexpr const char *kWaitForGo = R"(while [ ! -e go ]; do sleep 0.02; done; )";

struct Verb {
    QTemporaryDir project;
    QTemporaryDir stage;
    std::unique_ptr<SecretRequests> owned = std::make_unique<SecretRequests>(stage.filePath("program"));
    SecretRequests &requests = *owned;
    QList<QJsonObject> replies;
    bool cancelled = false;   // the calls reach nobody, as after Esc in Claude Code

    explicit Verb(const QByteArray &body) {
        QFile f(stage.filePath("program"));
        EXPECT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("#!/bin/sh\ncd \"$(dirname \"$0\")\" || exit 1\nread -r line\n"
                "printf '%s\\n' \"$line\" >> asked\n" + body + "\n");
        f.close();
        f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }
    void ask(const QString &name, QJsonObject more = {}) {
        QJsonObject args{{"name", name}, {"reason", "for a test"}};
        for (auto it = more.constBegin(); it != more.constEnd(); ++it) args.insert(it.key(), it.value());
        requests.ask(project.path(), args, [this](const QJsonObject &r) {
            if (!cancelled) replies.append(r);
            return !cancelled;
        });
    }
    bool until(const std::function<bool()> &done) const {
        QElapsedTimer t;
        t.start();
        while (!done() && t.elapsed() < 10000) {
            QCoreApplication::processEvents();
            QThread::msleep(5);
        }
        return done();
    }
    bool answered(int n) const { return until([&] { return replies.size() >= n; }); }
    QByteArrayList asked() const {
        QFile f(stage.filePath("asked"));
        return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed().split('\n') : QByteArrayList();
    }
    void go() const { EXPECT_TRUE(QFile(stage.filePath("go")).open(QIODevice::WriteOnly)); }
    QString last(const char *key) const { return replies.value(replies.size() - 1).value(QLatin1String(key)).toString(); }
};

}  // namespace

TEST(SecretRequests, ASavedValueIsReportedByName) {
    Verb v(kSaved);
    v.ask("STRIPE_KEY");
    EXPECT_TRUE(v.replies.isEmpty()) << "nothing has asked the user yet";
    ASSERT_TRUE(v.answered(1));
    const QJsonObject r = v.replies.first();
    EXPECT_TRUE(r.value("ok").toBool());
    EXPECT_EQ(r.value("status").toString(), "saved");
    EXPECT_EQ(r.value("name").toString(), "STRIPE_KEY");
    EXPECT_EQ(r.value("file").toString(), ".env");
    EXPECT_TRUE(r.value("replaced").toBool());
    EXPECT_TRUE(r.contains("gitignore_added"));
    EXPECT_TRUE(r.value("hint").toString().contains("set -a; . ./.env; set +a")) << v.last("hint").toStdString();
    const QJsonObject request = QJsonDocument::fromJson(v.asked().value(0)).object();
    EXPECT_EQ(request.value("reason").toString(), "for a test");
    EXPECT_EQ(request.value("root").toString(), QFileInfo(v.project.path()).canonicalFilePath());
}

TEST(SecretRequests, Inv1NothingElseTheProgramWritesIsPassedOn) {
    Verb v(R"(echo marker-4471 >&2; echo '{"status":"saved","replaced":"marker-4471","value":"marker-4471"}')");
    v.ask("KEY");
    ASSERT_TRUE(v.answered(1));
    EXPECT_EQ(v.last("status"), "saved");
    EXPECT_FALSE(QJsonDocument(v.replies.first()).toJson().contains("marker"));

    Verb d(R"(echo '{"status":"declined","last_error":"write_failed","value":"marker-4471"}')");
    d.ask("KEY");
    ASSERT_TRUE(d.answered(1));
    EXPECT_EQ(d.last("status"), "declined");
    EXPECT_EQ(d.last("last_error"), "write_failed");
    EXPECT_FALSE(QJsonDocument(d.replies.first()).toJson().contains("marker"));
}

TEST(SecretRequests, Inv3ABadRequestOpensNoWindow) {
    Verb v(kSaved);
    const auto code = [&v](const QString &name, const QJsonObject &more) {
        v.replies.clear();
        v.ask(name, more);
        return v.replies.size() == 1 ? v.last("code").toStdString() : std::string("no answer");
    };
    QTemporaryDir other;
    QFile::link(other.path(), v.project.filePath("out"));
    for (const char *file : {"../.env", "/etc/.env", "missing/.env", "out/.env"})
        EXPECT_EQ(code("KEY", {{"file", file}}), "bad_path") << file;
    for (const char *file : {"src/main.cpp", ".env.example", ".env.local.sample", ""})
        EXPECT_EQ(code("KEY", {{"file", file}}), "bad_args") << file;
    EXPECT_EQ(code("KEY", {{"file", 3}}), "bad_args");
    for (const char *name : {"", "1A", "A-B", "A\n", "A B"}) EXPECT_EQ(code(name, {}), "bad_args") << name;
    EXPECT_EQ(code("KEY", {{"reason", " \n"}}), "bad_args");
    EXPECT_EQ(code("KEY", {{"reason", QString(301, 'x')}}), "bad_args");
    QCoreApplication::processEvents();
    EXPECT_TRUE(v.asked().isEmpty());
}

TEST(SecretRequests, Inv9TheSameCallJoinsTheOpenWindow) {
    Verb v(QByteArray(kWaitForGo) + kSaved);
    v.ask("KEY");
    v.ask("KEY", {{"file", "./.env"}});
    ASSERT_TRUE(v.until([&] { return !v.asked().isEmpty(); }));
    v.go();
    ASSERT_TRUE(v.answered(2));
    EXPECT_EQ(v.replies.at(0), v.replies.at(1));
    EXPECT_EQ(v.asked().size(), 1);
}

TEST(SecretRequests, Inv9ASlowAnswerGoesToTheNextSameCallOnce) {
    Verb v(QByteArray(kWaitForGo) + kSaved + "\necho done >> ended");
    v.requests.setTimes(/*waitMs=*/300, /*keepMs=*/60000);
    v.ask("KEY");
    ASSERT_TRUE(v.answered(1));
    EXPECT_EQ(v.last("status"), "waiting");
    EXPECT_TRUE(v.replies.first().value("ok").toBool());
    v.go();
    ASSERT_TRUE(v.until([&] { return QFile::exists(v.stage.filePath("ended")); }));
    for (int i = 0; i < 20; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    v.ask("KEY");
    ASSERT_EQ(v.replies.size(), 2) << "the kept answer is given at once";
    EXPECT_EQ(v.last("status"), "saved");
    EXPECT_EQ(v.asked().size(), 1);
    v.ask("KEY");
    ASSERT_TRUE(v.answered(3));
    EXPECT_EQ(v.asked().size(), 2) << "a kept answer is given once";
}

TEST(SecretRequests, Inv9TheAnswerToACancelledCallGoesToTheNextSameCall) {
    Verb v(QByteArray(kWaitForGo) + kSaved + "\necho done >> ended");
    v.ask("KEY");
    ASSERT_TRUE(v.until([&] { return !v.asked().isEmpty(); }));
    v.cancelled = true;
    v.go();
    ASSERT_TRUE(v.until([&] { return QFile::exists(v.stage.filePath("ended")); }));
    for (int i = 0; i < 20; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    EXPECT_TRUE(v.replies.isEmpty());
    v.cancelled = false;
    v.ask("KEY");
    ASSERT_EQ(v.replies.size(), 1) << "the kept answer is given at once";
    EXPECT_EQ(v.last("status"), "saved");
    EXPECT_FALSE(v.last("note").isEmpty()) << "an earlier answer says so";
    EXPECT_EQ(v.asked().size(), 1);

    // A window closed after the cancellation refuses nothing: the next call asks.
    Verb closed(QByteArray(kWaitForGo) + R"(echo '{"status":"declined"}'; echo done >> ended)");
    closed.ask("KEY");
    ASSERT_TRUE(closed.until([&] { return !closed.asked().isEmpty(); }));
    closed.cancelled = true;
    closed.go();
    ASSERT_TRUE(closed.until([&] { return QFile::exists(closed.stage.filePath("ended")); }));
    for (int i = 0; i < 20; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    closed.cancelled = false;
    closed.ask("KEY");
    ASSERT_TRUE(closed.until([&] { return closed.asked().size() == 2; }));
}

TEST(SecretRequests, Inv9AProgramWithNoAnswerIsReported) {
    for (const char *body : {"exit 1", "echo nonsense; sleep 5", "echo '{\"status\":\"other\"}'; sleep 5",
                             "head -c 20000 /dev/zero | tr '\\0' x; sleep 5"}) {
        Verb v(body);
        v.ask("KEY");
        ASSERT_TRUE(v.answered(1)) << body;
        EXPECT_EQ(v.last("code"), "prompt_unavailable") << body;
        EXPECT_FALSE(v.last("hint").isEmpty());
    }
    Verb gone(kSaved);
    QFile::remove(gone.stage.filePath("program"));
    gone.ask("KEY");
    ASSERT_TRUE(gone.answered(1));
    EXPECT_EQ(gone.last("code"), "prompt_unavailable");

    Verb refused(R"(echo '{"code":"file_tracked","error":"git tracks .env"}')");
    refused.ask("KEY");
    ASSERT_TRUE(refused.answered(1));
    EXPECT_EQ(refused.last("code"), "file_tracked");
}

TEST(SecretRequests, Inv9ThreeWindowsAtMostAndClosingAnswersThem) {
    Verb v(QByteArray(kWaitForGo) + kSaved);
    for (const char *name : {"A", "B", "C"}) v.ask(name);
    EXPECT_TRUE(v.replies.isEmpty());
    v.ask("D");
    ASSERT_EQ(v.replies.size(), 1);
    EXPECT_EQ(v.last("code"), "too_many_open");
    ASSERT_TRUE(v.until([&] { return v.asked().size() == 3; }));
    v.requests.closeAll();
    ASSERT_EQ(v.replies.size(), 4);
    EXPECT_EQ(v.last("code"), "prompt_unavailable");
    v.go();
    for (int i = 0; i < 40; ++i) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    EXPECT_EQ(v.replies.size(), 4) << "a call answered twice";
}

// A window that is saving when the session ends is let finish: killed, it
// would leave the value in a temporary file.
TEST(SecretRequests, ASaveUnderWayIsLetFinish) {
    Verb v("cat > /dev/null; sleep 0.3; echo > ended");
    v.ask("KEY");
    ASSERT_TRUE(v.until([&] { return !v.asked().isEmpty(); }));
    v.requests.closeAll();
    v.owned.reset();
    EXPECT_TRUE(QFile::exists(v.stage.filePath("ended")));
}
