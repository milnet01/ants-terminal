// Feature-conformance test for spec.md —
//
// Invariant 1 — after saveSettings(), the final settings file is 0600.
// Invariant 2 — both pre- and post-commit setOwnerOnlyPerms calls exist
//               in src/claudeallowlist.cpp (source-grep).
// Invariant 3 — commit-failure path doesn't chmod a path that may not
//               have been created (exercised via source-grep, not a
//               runtime test — the "commit false" branch is hard to
//               fake without mocking QSaveFile internals).
// Invariant 4 — first-run creation lands 0600 even with a permissive
//               umask (0022).
// Invariant 5 — a save keeps the other keys inside "permissions".
//
// Links against src/claudeallowlist.cpp. Runs under
// QT_QPA_PLATFORM=offscreen because ClaudeAllowlistDialog is a QDialog.
// Exit 0 = all invariants hold. Non-zero = regression.

#include "../../_support/expect.h"
#include "../../_support/scoped_umask.h"
#include "claudeallowlist.h"

#include <gtest/gtest.h>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QString>
#include <QUuid>

#include <sys/stat.h>

#include <cstdio>

ANTS_TEST_SCOPE();

namespace {



// Returns the POSIX mode bits (0..07777) of `path`, or -1 if stat fails.
int statMode(const QString &path) {
    struct stat st{};
    if (::stat(path.toLocal8Bit().constData(), &st) != 0) return -1;
    return static_cast<int>(st.st_mode & 07777);
}

// Invariant 1 + Invariant 4: saveSettings lands a 0600 file under a
// permissive umask.
void checkPermsAfterSave() {
    // Umask 0022 — the POSIX default. If the code relied on umask to set
    // perms (instead of an explicit chmod), fresh files would land 0644
    // here and the invariant would fail.
    const ants_test::ScopedUmask um(0022);

    // Isolated path under TempLocation so parallel test runs don't race.
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::TempLocation)
        + QStringLiteral("/ants-allowlist-perms-")
        + QUuid::createUuid().toString(QUuid::Id128);
    QDir().mkpath(dir);
    const QString path = dir + QStringLiteral("/settings.local.json");

    // Invariant 4: file does not exist yet — exercise the first-run path.
    expect(!QFileInfo::exists(path),
           "I4/precondition: settings file does not exist pre-save");

    ClaudeAllowlistDialog dlg;
    dlg.setSettingsPath(path);
    const bool saved = dlg.saveSettings();
    expect(saved, "I1/save-returns-true", path);

    expect(QFileInfo::exists(path),
           "I1/file-exists-after-save", path);

    const int mode = statMode(path);
    expect(mode == 0600,
           "I1+I4/first-run-perms-are-0600",
           QStringLiteral("expected 0600, got 0%1")
               .arg(mode, 4, 8, QLatin1Char('0')));

    // Invariant 1 repeat — run saveSettings again (file exists + parses
    // path). Permissions must stay 0600.
    const bool savedAgain = dlg.saveSettings();
    expect(savedAgain, "I1/second-save-returns-true");
    const int modeAgain = statMode(path);
    expect(modeAgain == 0600,
           "I1/repeat-save-perms-are-0600",
           QStringLiteral("expected 0600, got 0%1")
               .arg(modeAgain, 4, 8, QLatin1Char('0')));

    // Cleanup — test harness courtesy, not part of the invariant.
    QFile::remove(path);
    QDir().rmdir(dir);
}

// Invariant 5 (ANTS-6484): a save rewrites only the three rule lists
// inside "permissions"; its other keys and the file's other keys stay.
void checkOtherPermissionKeysKept() {
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::TempLocation)
        + QStringLiteral("/ants-allowlist-keys-")
        + QUuid::createUuid().toString(QUuid::Id128);
    QDir().mkpath(dir);
    const QString path = dir + QStringLiteral("/settings.local.json");
    {
        QFile seed(path);
        expect(seed.open(QIODevice::WriteOnly), "I5/seed-open", path);
        seed.write(R"j({"model":"opus","permissions":{"allow":["Bash(ls)"],)j"
                   R"j("defaultMode":"acceptEdits",)j"
                   R"j("additionalDirectories":["/srv/data"]}})j");
    }

    ClaudeAllowlistDialog dlg;
    dlg.setSettingsPath(path);
    // Change the rules first, so a save that writes nothing cannot pass.
    dlg.prefillRule(QStringLiteral("Bash(make test)"));
    expect(dlg.saveSettings(), "I5/save-returns-true", path);

    QFile back(path);
    expect(back.open(QIODevice::ReadOnly), "I5/readback-open", path);
    const QJsonObject root = QJsonDocument::fromJson(back.readAll()).object();
    const QJsonObject perms = root.value("permissions").toObject();
    expect(perms.value("defaultMode").toString() == "acceptEdits",
           "I5/defaultMode-kept");
    expect(perms.value("additionalDirectories").toArray()
               == QJsonArray{QStringLiteral("/srv/data")},
           "I5/additionalDirectories-kept");
    const QJsonArray allow = perms.value("allow").toArray();
    expect(allow.contains(QStringLiteral("Bash(ls)"))
               && allow.contains(QStringLiteral("Bash(make *)")),
           "I5/allow-rewritten");
    expect(root.value("model").toString() == "opus", "I5/top-level-key-kept");

    back.close();
    QFile::remove(path);
    QDir().rmdir(dir);
}

// Invariant 2: both perm-setting call sites remain in the source. A
// refactor that drops either one silently exposes the file to the
// race the spec describes.
void checkSourceBindings() {
    const QString path = QStringLiteral(SRC_CLAUDEALLOWLIST_CPP_PATH);
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        std::fprintf(stderr,
                     "[FAIL] I2/source-open: cannot read %s\n",
                     qUtf8Printable(path));
        expect(false, "setup-error", "");
        return;
    }
    const QString src = QString::fromUtf8(f.readAll());
    f.close();

    expect(src.contains(QStringLiteral("setOwnerOnlyPerms(file)")),
           "I2/pre-commit-fd-chmod-retained",
           QStringLiteral("src/claudeallowlist.cpp lost the pre-commit "
                          "setOwnerOnlyPerms(file) call"));

    expect(src.contains(QStringLiteral("setOwnerOnlyPerms(m_settingsPath)")),
           "I1+I2/post-commit-path-chmod-present",
           QStringLiteral("src/claudeallowlist.cpp lost the post-commit "
                          "setOwnerOnlyPerms(m_settingsPath) call"));

    // Invariant 3: the post-commit chmod must be gated on commit()
    // returning true — it appears AFTER the commit() call, not before
    // or alongside it. A regression that moves it up would chmod a
    // file that may not exist in the filesystem yet. We use
    // lastIndexOf on the chmod-call needle so block-comment
    // occurrences in the source don't shadow the actual call site;
    // the commit() sentinel only appears in code, so indexOf is fine.
    const int chmodIdx = src.lastIndexOf(
        QStringLiteral("setOwnerOnlyPerms(m_settingsPath)"));
    const int commitIdx = src.indexOf(
        QStringLiteral("if (!file.commit()) return false;"));
    expect(chmodIdx > 0 && commitIdx > 0 && commitIdx < chmodIdx,
           "I3/post-commit-chmod-gated-on-commit-success",
           QStringLiteral("expected `if (!file.commit()) return false;` "
                          "to precede the setOwnerOnlyPerms(m_settingsPath) "
                          "call; commitIdx=%1 chmodIdx=%2")
               .arg(commitIdx).arg(chmodIdx));
}

}  // namespace

TEST(AllowlistPermsPostcommit, Main) {
expect_reset();

    checkPermsAfterSave();
    checkOtherPermissionKeysKept();
    checkSourceBindings();

    ASSERT_EQ(0, expect_finish());
}

