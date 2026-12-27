// ANTS-7223 — ants-secret-box: asks the user for one value and saves it. It
// reads one JSON request line on standard input, answers one JSON line on
// standard output, and closes without saving when its input ends.
// Contract: docs/specs/ANTS-7223-secret-box.md § 2.3.

#include "appimageenv.h"
#include "config.h"
#include "dialogchrome.h"
#include "envsecret.h"
#include "secretbox.h"
#include "themedstylesheet.h"
#include "themes.h"

#include <QApplication>
#include <QJsonDocument>
#include <QSocketNotifier>

#include <cerrno>
#include <cstdio>
#include <memory>

#include <unistd.h>

namespace {

constexpr qsizetype kMaxRequestBytes = 64 * 1024;

void answer(const QJsonObject &reply) {
    const QByteArray line = QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n';
    std::fwrite(line.constData(), 1, size_t(line.size()), stdout);
    std::fflush(stdout);
}

// The window, or null once a refusal has been answered.
std::unique_ptr<SecretBox> open(const QByteArray &line) {
    const QJsonObject o = QJsonDocument::fromJson(line).object();
    const SecretBox::Request request{o.value(QStringLiteral("root")).toString(),
                                     o.value(QStringLiteral("name")).toString(),
                                     o.value(QStringLiteral("file")).toString(),
                                     o.value(QStringLiteral("reason")).toString()};
    const EnvSecret::Result now = EnvSecret::check(request.root, request.file, request.name);
    if (!now.code.isEmpty()) {
        answer({{QStringLiteral("code"), now.code}, {QStringLiteral("error"), now.error}});
        return nullptr;
    }
    auto box = std::make_unique<SecretBox>(request, now.replaced);
    QObject::connect(box.get(), &QDialog::finished, qApp, [b = box.get()] {
        answer(b->answer());
        QCoreApplication::quit();
    });
    box->show();
    QApplication::alert(box.get());
    return box;
}

}  // namespace

int main(int argc, char **argv) {
    AppImageEnv::dropForeignImage();
    QApplication app(argc, argv);
    // The terminal's name, so the settings are found.
    app.setApplicationName(QStringLiteral("Ants Terminal"));
    app.setQuitOnLastWindowClosed(false);
    Config config;
    DialogChrome::setConfig(&config);   // keeps the window's size
    DialogChrome::setActiveTheme(config.theme());
    app.setStyleSheet(themedstylesheet::buildAppStylesheet(Themes::byName(config.theme())));

    std::unique_ptr<SecretBox> box;
    QByteArray request;
    bool asked = false;
    QSocketNotifier input(STDIN_FILENO, QSocketNotifier::Read);
    QObject::connect(&input, &QSocketNotifier::activated, &app, [&] {
        char chunk[4096];
        const ssize_t n = ::read(STDIN_FILENO, chunk, sizeof chunk);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) return;
        if (n <= 0 || request.size() > kMaxRequestBytes) {
            input.setEnabled(false);
            QCoreApplication::quit();   // whoever asked is gone
            return;
        }
        if (asked) return;
        request.append(chunk, n);
        const qsizetype end = request.indexOf('\n');
        if (end < 0) return;
        asked = true;
        box = open(request.left(end));
        if (!box) QCoreApplication::quit();
    });
    const int status = QApplication::exec();
    box.reset();
    DialogChrome::setConfig(nullptr);
    return status;
}
