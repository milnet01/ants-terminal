// Feature-conformance test for spec.md — asserts:
//   (A) filterControlChars strips the dangerous C0 subset + DEL while
//       preserving HT / LF / CR and all UTF-8 bytes >= 0x80.
//   (B) Config API round-trip for `remote_control_enabled` — the gate
//       the listener-start path reads — plus structural confirmation
//       that `RemoteControl::start()` is call-gated, not unconditional.
//   (C) source-grep invariants on raw-bypass wiring inside cmdSendText.
//
// (A) exercises the filter function directly — pure, no Qt dialog
// infrastructure needed. (B) replaces the earlier "grep for the getter
// name" gate test: a refactor that renames Config::remoteControlEnabled()
// now fails at compile-time (the test calls the getter directly), and
// a refactor that hoists start() out of any conditional is caught by
// the structural pattern match rather than the fragile 400-char
// lookback. (C) lives unchanged — the raw-bypass path is still a
// natural structural check.
//
// Exit 0 = all assertions hold. Non-zero = regression.

#include "../../_support/expect.h"
#include "../../_support/xdg_guard.h"
#include "config.h"
#include "remotecontrol.h"
#include "rootprovider.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <algorithm>
#include <string>


#include <gtest/gtest.h>
#include "../../_support/srcgrep.h"
#ifndef ANTS_RC_SOURCES
#error "ANTS_RC_SOURCES compile definition required"
#endif
#ifndef ANTS_MAINWINDOW_SOURCES
#error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {



void testFilter() {
    // Pure payload: nothing stripped.
    {
        int n = 0;
        QByteArray out = RemoteControl::filterControlChars(
            QByteArray("hello world\n"), &n);
        expect(out == "hello world\n" && n == 0,
               "filter: printable + LF passes through");
    }

    // HT / LF / CR preserved.
    {
        int n = 0;
        QByteArray in; in.append('\t').append('\n').append('\r');
        QByteArray out = RemoteControl::filterControlChars(in, &n);
        expect(out == in && n == 0, "filter: HT/LF/CR preserved");
    }

    // ESC stripped — the headline vector.
    {
        int n = 0;
        // "A\x1B[2JB" — ESC [ 2 J = clear screen. ESC alone dropped,
        // [2J are printable so they survive — consumer sees "A[2JB"
        // which is harmless literal text, NOT a terminal command.
        QByteArray in; in.append('A').append('\x1B').append("[2J").append('B');
        QByteArray out = RemoteControl::filterControlChars(in, &n);
        expect(out == "A[2JB" && n == 1, "filter: ESC (0x1B) stripped");
    }

    // NUL / BS / DEL stripped.
    {
        int n = 0;
        QByteArray in; in.append('x').append('\x00').append('\x08')
                         .append('\x7F').append('y');
        QByteArray out = RemoteControl::filterControlChars(in, &n);
        expect(out == "xy" && n == 3, "filter: NUL/BS/DEL stripped");
    }

    // All of 0x00-0x08 and 0x0B-0x1F stripped.
    {
        int n = 0;
        QByteArray in;
        for (int b = 0x00; b <= 0x1F; ++b) in.append(static_cast<char>(b));
        in.append('\x7F');
        QByteArray out = RemoteControl::filterControlChars(in, &n);
        // Only HT LF CR survive out of C0; DEL removed.
        expect(out.size() == 3, "filter: C0 range stripped to {HT,LF,CR}");
        expect(out.contains('\t') && out.contains('\n') && out.contains('\r'),
               "filter: HT/LF/CR survived sweep");
        expect(n == 30, "filter: stripped count = (0x00..0x1F = 32) + DEL - (HT+LF+CR) = 30");
    }

    // UTF-8 bytes >= 0x80 pass through (e.g. 'é' = 0xC3 0xA9).
    {
        int n = 0;
        QByteArray in; in.append("caf").append('\xC3').append('\xA9');
        QByteArray out = RemoteControl::filterControlChars(in, &n);
        expect(out == in && n == 0, "filter: UTF-8 multi-byte preserved");
    }

    // The canonical attack: inject a newline-terminated shell command.
    // Attacker payload: BS-over-user-input + CR-to-start-of-line + ESC[
    // sequence + shell command + LF to execute. After filter, the
    // shell command text survives but its delivery mechanism (CR + ESC)
    // is declawed — the user would SEE "rm -rf ~" appended to their
    // current line rather than having it execute.
    {
        int n = 0;
        QByteArray attack;
        attack.append('\x08')           // BS
              .append('\r')             // CR — kept (legitimate keystroke)
              .append('\x1B').append("[2K")  // ESC[2K = erase line
              .append("rm -rf ~")
              .append('\n');
        QByteArray out = RemoteControl::filterControlChars(attack, &n);
        // CR + "[2K" + "rm -rf ~\n" — the ESC is gone, so what reaches
        // the PTY is harmless text. The `rm -rf ~` string is present
        // but the `\r` ahead of it is just a keystroke, not a sequence.
        expect(!out.contains('\x1B'), "filter: attack ESC stripped");
        expect(!out.contains('\x08'), "filter: attack BS stripped");
        expect(out.contains("rm -rf ~"), "filter: benign literal survives (by design)");
        expect(n == 2, "filter: attack stripped exactly ESC + BS");
    }
}


void testSourceInvariants() {
    const std::string rc = ants_test::slurpRemoteControl();
    const std::string mw = ants_test::squashWhitespace(
        ants_test::stripComments(ants_test::slurpMainWindow()));
    const std::string send = ants_test::squashWhitespace(
        ants_test::slurpFunctionBody(ants_test::stripComments(rc),
                                     "RemoteControl::cmdSendText"));

    // INV-A: cmdSendText consults the raw-bypass flag.
    expect(send.find("rawBypass = req.value(\"raw\").toBool(false)")
               != std::string::npos,
           "source: cmdSendText reads raw bypass flag");

    // INV-B: the unfiltered bytes go out only on that flag.
    expect(send.find("rawBypass ? rawBytes : RemoteControl::filterControlChars("
                     "rawBytes, &stripped)") != std::string::npos,
           "source: cmdSendText delegates to filterControlChars unless raw");
    expect(send.find("sendToPty(payload)") != std::string::npos,
           "source: cmdSendText writes the filtered payload");
    expect(send.find("if (!rawBypass && stripped > 0) { out[\"stripped\"] = stripped;")
               != std::string::npos,
           "source: cmdSendText reports the stripped count");

    // ANTS-2119 M2 — the ANTS-1176 dispatch log records whether the raw-bypass
    // flag was set, so a same-UID-attack post-mortem can tell a filtered send
    // from a raw control-byte injection.
    expect(rc.find("text_bytes=%d raw=%d") != std::string::npos,
           "source: dispatch log records the raw-bypass flag (raw=%d)");
    // ANTS-6134 — text_bytes is a byte count, not a UTF-16 length.
    expect(rc.find("req.value(\"text\").toString().toUtf8().size()") != std::string::npos,
           "source: dispatch log measures text_bytes in UTF-8 bytes");

    // ANTS-5093 — the peer's `cmd` reaches that log line through
    // DebugLog::write, which escapes every message (CWE-117); that is
    // tested behaviourally in debuglog_perms (WriteEscapesEveryMessage).

    // INV-C (structural): start() sits inside the gate, and the gate reads
    // the config flag, which defaults to off.
    {
        const size_t startCall = mw.find("m_remoteControl->start()");
        const bool found = (startCall != std::string::npos);
        expect(found, "source: RemoteControl::start() call present");
        if (found) {
            expect(mw.find("if (remoteControlGate || e2eMode) { "
                           "m_remoteControl->start();") != std::string::npos,
                   "source: start() lives inside the listener's gate");
            expect(mw.find("remoteControlGate = m_config.remoteControlEnabled();")
                       != std::string::npos,
                   "source: the gate reads remoteControlEnabled()");
        }
    }
}

// Config round-trip — the behavioral piece that replaces the fragile
// "grep for remoteControlEnabled" lookback. A refactor that renames
// the getter fails at compile-time here; a refactor that changes the
// default from false fails at the default-check; a refactor that
// breaks save/load persistence fails at the round-trip.
void testGateBehavioral() {
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        expect(false, "gate-behavioral: QTemporaryDir failed to create");
        return;
    }
    // Sandbox XDG so Config::configPath() writes into tmp, not the
    // user's real ~/.config/ants-terminal. Do NOT use
    // QStandardPaths::setTestModeEnabled — it routes to a Qt-test-
    // specific path that ignores XDG and has collided with real user
    // configs in practice (see config_parse_failure_guard/test).
    // ANTS-2062 — RAII guard restores XDG_CONFIG_HOME on scope exit, even
    // if an expect() short-circuits, so it never leaks to bundle siblings.
    ants_test::XdgGuard xdg;
    xdg.setEnv("XDG_CONFIG_HOME", tmp.path().toLocal8Bit());

    // 1. Default: fresh Config → flag is false.
    {
        Config cfg;
        expect(cfg.remoteControlEnabled() == false,
               "gate-behavioral: fresh Config defaults remote_control_enabled=false");
    }

    // 2. Setter round-trip — set true, re-read same instance.
    {
        Config cfg;
        cfg.setRemoteControlEnabled(true);
        expect(cfg.remoteControlEnabled() == true,
               "gate-behavioral: setRemoteControlEnabled(true) round-trips in-memory");
    }

    // 3. Persistence round-trip — set true, discard, reload.
    {
        {
            Config cfg;
            cfg.setRemoteControlEnabled(true);
        }
        Config cfg2;
        expect(cfg2.remoteControlEnabled() == true,
               "gate-behavioral: remote_control_enabled persists across Config instances");
    }

    // 4. Setter round-trip back to false.
    {
        {
            Config cfg;
            cfg.setRemoteControlEnabled(false);
        }
        Config cfg2;
        expect(cfg2.remoteControlEnabled() == false,
               "gate-behavioral: setRemoteControlEnabled(false) round-trips across instances");
    }
}

}  // namespace

static int runMain() {
    expect_reset();
    // QCoreApplication app(argc, argv);  // ANTS-1217: bundle_main creates the app

    testFilter();
    testSourceInvariants();
    testGateBehavioral();

    return expect_finish();
}

TEST(RemoteControlOptIn, Main) {
    ASSERT_EQ(0, runMain());
}

// Invariant 5 (ANTS-6637) — a tab index that is not a whole int is refused,
// never read as tab 0. send-text needs a live MainWindow, so the helper is
// called and the handler is checked to use it.
TEST(RemoteControlOptIn, Ants6637TabMustBeAWholeNumber) {
    EXPECT_EQ(RemoteControl::wholeIntArg(QJsonValue(3.0)).value_or(-99), 3);
    EXPECT_EQ(RemoteControl::wholeIntArg(QJsonValue(0)).value_or(-99), 0);
    EXPECT_EQ(RemoteControl::wholeIntArg(QJsonValue(-2)).value_or(-99), -2);
    EXPECT_FALSE(RemoteControl::wholeIntArg(QJsonValue(1.5)).has_value());
    EXPECT_FALSE(RemoteControl::wholeIntArg(QJsonValue(1e10)).has_value());
    EXPECT_FALSE(RemoteControl::wholeIntArg(QJsonValue(-1e10)).has_value());
    EXPECT_FALSE(RemoteControl::wholeIntArg(QJsonValue(QStringLiteral("3"))).has_value());
    EXPECT_FALSE(RemoteControl::wholeIntArg(QJsonValue()).has_value());

    const std::string body = ants_test::slurpFunctionBody(
        ants_test::stripComments(ants_test::slurpRemoteControl()),
        "RemoteControl::cmdSendText");
    ASSERT_FALSE(body.empty()) << "cmdSendText body not found";
    EXPECT_NE(body.find("wholeIntArg(tabVal)"), std::string::npos)
        << "send-text must read `tab` through wholeIntArg";
}

namespace {

// Three open tabs; `tabs` holds each one's folder.
class TabsProvider final : public ants::RootProvider {
public:
    explicit TabsProvider(QStringList tabs) : m_tabs(std::move(tabs)) {}
    QString fallbackRoot() const override { return m_tabs.value(0); }
    QString fallbackRoadmapPath() const override { return {}; }
    std::optional<int> fallbackTab() const override { return 0; }
    ants::ResolvedRoot::Source fallbackSource() const override {
        return ants::ResolvedRoot::Source::EmptyFallback;
    }
    std::optional<int> tabForCwd(const QString &canonical) const override {
        const qsizetype i = m_tabs.indexOf(canonical);
        return i < 0 ? std::nullopt : std::optional<int>(int(i));
    }

private:
    QStringList m_tabs;
};

}  // namespace

// Invariant 6 (ANTS-6273) — with no `tab`, the write verbs use the caller's
// own tab. The verbs need a live MainWindow, so the lookup is called and the
// handlers are checked to use it.
TEST(RemoteControlOptIn, Ants6273WriteVerbsUseTheCallersTab) {
    QTemporaryDir one, two, none;
    ASSERT_TRUE(one.isValid() && two.isValid() && none.isValid());
    const auto canon = [](const QTemporaryDir &d) {
        return QFileInfo(d.path()).canonicalFilePath();
    };
    const TabsProvider roots({canon(one), canon(two)});
    const auto tabFor = [&roots](const QString &cwd) {
        return RemoteControl::callerTabIndex(
            &roots, QJsonObject{{QStringLiteral("caller_cwd"), cwd}});
    };
    EXPECT_EQ(tabFor(two.path()), std::optional<int>(1));
    EXPECT_EQ(tabFor(none.path()), std::optional<int>(-1))
        << "a folder with no open tab must refuse, not fall back";
    EXPECT_EQ(tabFor(none.path() + QStringLiteral("/gone")), std::optional<int>(-1));
    EXPECT_EQ(RemoteControl::callerTabIndex(&roots, QJsonObject()), std::nullopt)
        << "no caller_cwd keeps the focused-tab default";
    EXPECT_EQ(tabFor(QString()), std::optional<int>(-1))
        << "an empty caller_cwd must not type into the focused tab";

    const std::string rc = ants_test::stripComments(ants_test::slurpRemoteControl());
    for (const char *fn : {"RemoteControl::cmdSendText(", "RemoteControl::cmdSetTitle("}) {
        const std::string body = ants_test::slurpFunctionBody(rc, fn);
        ASSERT_FALSE(body.empty()) << fn;
        EXPECT_NE(body.find("callerTabIndex(m_roots, req)"), std::string::npos) << fn;
        EXPECT_NE(body.find("no open tab in caller_cwd"), std::string::npos) << fn;
    }
}
