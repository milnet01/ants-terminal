// Feature-conformance test for spec.md —
//
// I1: sessionmanager.h VERSION == 4.
// I2: serialize(grid, cwd, pinned) + restore round-trips pinned.
// I3: V2 stream (no pinnedTitle) loads, leaves out-param empty.
// I4: mainwindow.cpp saveAllSessions loop passes m_tabTitlePins.value(w)
//     as the 4th arg of SessionManager::saveSession.
// I5: mainwindow.cpp restoreSessions reads the pin with peekSession (ANTS-5225)
//     and populates m_tabTitlePins[terminal] from savedPinnedTitle.
//
// Exit 0 = all invariants hold. Non-zero = regression.

#include "../../_support/expect.h"
#include "sessionmanager.h"
#include "terminalgrid.h"

#include <QByteArray>
#include <QDataStream>
#include <QFile>
#include <QString>

#include <cstdio>
#include <regex>
#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"

ANTS_TEST_SCOPE();

namespace {



QString slurp(const QString &path) {
    QFile f(path);
    // ANTS-2060 — return empty (not std::exit, which would abort the whole
    // shared gtest bundle); a missing source then fails just this test.
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    return QString::fromUtf8(f.readAll());
}

// I1: VERSION constant bumped.
void checkI1() {
    const QString hdr = slurp(QStringLiteral(SRC_SESSIONMANAGER_H_PATH));
    expect(hdr.contains(QStringLiteral(" VERSION = 4")),
           "I1/schema-version-4",
           QStringLiteral("sessionmanager.h no longer declares "
                          "`VERSION = 4` — schema bump lost?"));
}

// I2: round-trip pinnedTitle (non-empty, empty, long) via serialize/restore.
void checkI2() {
    for (const QString &pin : {
             QStringLiteral("Deploy"),
             QStringLiteral(""),
             QStringLiteral("this is a 64-char tab rename to confirm "
                            "no silent truncat"),
         }) {
        TerminalGrid grid(24, 80);
        const QString cwd = QStringLiteral("/home/user/src");

        const QByteArray payload =
            SessionManager::serialize(&grid, cwd, pin);
        expect(!payload.isEmpty(), "I2/serialize-produces-output");

        TerminalGrid restored(24, 80);
        QString cwdOut;
        QString pinOut;
        const bool ok = SessionManager::restore(&restored, payload,
                                                &cwdOut, &pinOut);
        expect(ok, "I2/restore-returns-true");
        expect(cwdOut == cwd, "I2/cwd-round-trip",
               QStringLiteral("cwd round-trip wrong: got '%1' expected '%2'")
                   .arg(cwdOut, cwd));
        expect(pinOut == pin,
               "I2/pinnedTitle-round-trip",
               QStringLiteral("pinnedTitle round-trip wrong: got '%1' "
                              "expected '%2' (length %3 → %4)")
                   .arg(pinOut, pin)
                   .arg(pin.size())
                   .arg(pinOut.size()));
    }
}

// I3: V2-era file (no pinnedTitle field) loads, leaves out-param empty.
// Hand-craft a minimal V2 stream so we don't depend on a 0.7.16-tarball
// fixture lying in tree.
void checkI3() {
    constexpr uint32_t MAGIC = 0x414E5453;  // "ANTS"

    QByteArray raw;
    {
        QDataStream out(&raw, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_6_0);
        out << MAGIC << uint32_t{2};                    // V2 header
        out << int32_t{24} << int32_t{80};              // rows, cols
        out << int32_t{0} << int32_t{0};                // cursor
        out << int32_t{0};                              // scrollback count
        out << int32_t{24};                             // screen rows
        for (int r = 0; r < 24; ++r) {
            out << int32_t{80};                         // col count
            for (int c = 0; c < 80; ++c) {
                out << uint32_t{' '};                   // codepoint
                out << QColor(Qt::white).rgba();        // fg
                out << QColor(Qt::black).rgba();        // bg
                out << uint8_t{0};                      // flags
            }
            out << int32_t{0};                          // combining count
        }
        out << QString();                               // window title
        out << QStringLiteral("/home/test");            // V2 cwd
        // Deliberately no V3 pinnedTitle — simulating an old file.
    }
    const QByteArray compressed = qCompress(raw, 6);

    TerminalGrid restored(24, 80);
    QString cwdOut;
    QString pinOut = QStringLiteral("POISON");  // must be cleared to empty
    const bool ok = SessionManager::restore(&restored, compressed,
                                            &cwdOut, &pinOut);
    expect(ok, "I3/v2-file-loads-successfully",
           QStringLiteral("V2 back-compat: restore returned false"));
    expect(cwdOut == QStringLiteral("/home/test"),
           "I3/v2-cwd-still-works",
           QStringLiteral("V2 cwd field not preserved: got '%1'")
               .arg(cwdOut));
    expect(pinOut.isEmpty(),
           "I3/v2-pinnedTitle-out-param-empty",
           QStringLiteral("V2 file → pinnedTitle out-param should be "
                          "empty, got '%1' (restore must not leave the "
                          "POISON sentinel if the field is absent)")
               .arg(pinOut));
}

// Production-binding invariants — grep mainwindow.cpp.
void checkI4I5() {
    const QString src = QString::fromStdString(ants_test::slurpMainWindow());

    // I4: saveSession call in the save loop passes a pin lookup. Anchored
    // on the construct rather than the full argument list — ANTS-5030
    // renamed the locals the call reads from, which is not a regression.
    // One regex, so the async save's pin cannot stand in for this call's.
    const std::string code = ants_test::stripComments(ants_test::slurpMainWindow());
    expect(std::regex_search(code, std::regex(
               R"(SessionManager::saveSession\([^;]*,\s*pinnedTitle\s*,\s*key\.screenUsed\))")),
           "I4/saveSession-threads-pinnedTitle",
           QStringLiteral("mainwindow.cpp saveAllSessions loop no longer "
                          "passes a pinnedTitle to SessionManager::"
                          "saveSession — rename won't survive restart"));

    // The pin lookup itself must resolve from m_tabTitlePins.value(w).
    expect(src.contains(QStringLiteral("m_tabTitlePins.value(w)")),
           "I4/pin-lookup-keyed-by-outer-tab-widget",
           QStringLiteral("pinnedTitle save-side lookup must use "
                          "m_tabTitlePins.value(w) — the outer tab "
                          "widget, which may be a QSplitter for split "
                          "tabs"));

    // I5: restore path reads pinnedTitle and writes it back into the map.
    expect(src.contains(QStringLiteral(
               "SessionManager::peekSession(tabId, &saved)")),
           "I5/peekSession-reads-pinnedTitle",
           QStringLiteral("mainwindow.cpp restoreSessions no longer "
                          "peeks the saved session — pin survives on "
                          "disk but never reloaded"));
    expect(src.contains(QStringLiteral(
               "m_tabTitlePins[terminal] = saved.pinnedTitle")),
           "I5/pin-map-populated-from-restore",
           QStringLiteral("m_tabTitlePins[terminal] = saved.pinnedTitle "
                          "missing from restoreSessions — without it, "
                          "next titleChanged re-labels the tab"));
    expect(std::regex_search(code, std::regex(
               R"(if\s*\(\s*!saved\.pinnedTitle\.isEmpty\(\)\s*\)\s*\{\s*m_tabTitlePins\[terminal\] = saved\.pinnedTitle)")),
           "I5/pin-only-when-saved-non-empty",
           QStringLiteral("the saved pin is assigned without an isEmpty() "
                          "guard — an empty title would be pinned"));
}

}  // namespace

TEST(TabRenamePersist, Main) {    checkI1();
    checkI2();
    checkI3();
    checkI4I5();

    ASSERT_EQ(0, expect_finish());
    std::fprintf(stderr, "\nall invariants hold\n");
    return;
}

