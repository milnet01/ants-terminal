// The --remote control socket, and the class whose methods handle the MCP
// tools' requests.

#pragma once

#include <QObject>
#include <QString>
#include <QHash>
#include <QSet>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "auditengine.h"  // ANTS-1254 — AuditSummary value member below
#include "docintegrity.h"  // ANTS-3601 — DocIntegrity::Finding in helper sig
#include "doccitations.h"  // ANTS-3636 — DocCitations::Options in helper sig
#include "secretredact.h"  // ANTS-5169 — redactForClaude below
#include "injectionhint.h"  // ANTS-5184 — redactForClaude below
#include "docsymbols.h"    // ANTS-3661 — DocSymbols::Symbol in helper sig
                           // (pulls docfinding.h for DocFinding::Finding)
#include "docdedup.h"
#include "doclint.h"      // ANTS-3660 — DocDedup::Result in helper sig
#include "changelogquery.h"  // ANTS-3533 — changelog_query parse-cache member
#include "coldeyesengine.h"  // ANTS-1319 — cold-eyes partition cache
#include "roadmapindex.h"  // ANTS-1287 — heading-index cache members
#include "roadmapparse.h"  // ANTS-3793 — BulletRecord, roadmapBullets()'s return

#include <QDate>       // ANTS-4501 — buildRoadmapReportEnvelope's window args
#include <QDateTime>   // ANTS-6399 — buildCiReportBlock's clock
#include <cmath>       // ANTS-6637 — wholeIntArg
#include <functional>  // ANTS-3543 — downshiftMatches lean-projector callback
#include <limits>
#include <memory>
#include <optional>   // ANTS-4501 — scope:"all" is a nullopt project id

class QLocalServer;
class QLocalSocket;
class QTimer;
class QWidget;                 // ANTS-2049 — e2eResolveTarget return type
class MainWindow;
class TerminalWidget;            // ANTS-6886 — terminalForRequest
namespace ants { class RootProvider; }
class ClaudeIntegration;
namespace VerifyTrust { class Client; }
// ANTS-3793 § 4 — the read seam reaches this header by forward declaration and
// NOT by #include: roadmapstore.h includes <QSqlDatabase>, and ants_core_lib
// links ants_roadmapstore_lib PRIVATE precisely so Qt6::Sql stops at core. A
// consumer of this header (mainwindow.cpp, claudeintegration.cpp, the test
// bundles) has no Sql include path, so including it here would break them all.
class RoadmapStore;
class QTemporaryDir;   // ANTS-6997 — RoadmapRebuildPreview
// ANTS-3863 — RoadmapText joins ReadError here, and by declaration for the same
// reason: the three seam wrappers take it by reference, so no definition is
// needed to declare them.
namespace RoadmapSource { enum class ReadError; class RoadmapText; }
// ANTS-6176 — append_batch's checked plan; defined where it is filled.
namespace rcdetail { struct AppendBatchPlan; }

// Remote-control server for Ants Terminal. Kitty-style JSON envelopes
// over a Unix domain socket — unlocks scripting, IDE integration, CI.
// The command set is RemoteControl::dispatch's `cmd` chain, summarised in
// docs/subsystems.md § remotecontrol (ANTS-5093: this comment used to say
// only `ls` existed).
//
// Protocol: one JSON object per line (LF-terminated). Request shape:
//   {"cmd": "<name>", ...args}
// Response shape on success:
//   {"ok": true, ...result-fields}
// Response shape on error:
//   {"ok": false, "error": "<message>"}
//
// Socket path resolution (in order):
//   1. `$ANTS_REMOTE_SOCKET` env var — explicit override, used by
//      client + server together for multi-instance scenarios
//   2. `$XDG_RUNTIME_DIR/ants-terminal.sock` — XDG standard dir,
//      user-scoped, survives tmp-cleaner sweeps
//   3. `/tmp/ants-<uid>/ants-terminal.sock` — fallback when XDG runtime
//      dir is unset, inside a per-user 0700 directory (ANTS-1365) so
//      another user cannot pre-create the path
//
// Server-side: if `listen()` fails because the path is already in use
// (another Ants instance owns it), we log and give up — remote-control
// is optional, we don't want to take the main window down with us.
// A future enhancement could fall back to a per-PID path; for now
// single-instance-per-user is the documented behaviour, and
// multi-instance users set the env var explicitly.
class RemoteControl : public QObject {
    Q_OBJECT

public:
    // ANTS-4932 § 2.4 — `roots` answers every host read a project-scoped
    // verb makes (rootprovider.h). The terminal passes its focused-tab
    // provider; ants-mcpd passes one built on its process cwd and a null
    // `main`. Null `roots` = no host: the verbs that need one refuse.
    explicit RemoteControl(MainWindow *main, QObject *parent = nullptr,
                           ants::RootProvider *roots = nullptr);
    ~RemoteControl() override;

    // Start listening. Returns true on success; false if another
    // instance already owns the socket. Either way, MainWindow
    // construction continues (remote-control is non-critical).
    bool start();

    // Default socket path — see header doc for resolution order.
    static QString defaultSocketPath();

    // ANTS-5144 — whether this window is on screen. The shared listener
    // prefers a visible window when it picks who serves a connection. Read
    // each time; unset reads as visible.
    void setWindowVisibleProbe(std::function<bool()> probe) {
        m_windowVisibleProbe = std::move(probe);
    }

    // ANTS-1337 Phase 2 — install the verify-changes trust client.
    // Called from MainWindow construction with a chrome-layer
    // VerifyTrust::ModalClient. RemoteControl takes ownership. nullptr
    // (default) means cmdVerifyChanges runs without a trust gate,
    // preserving pre-ANTS-1337 behaviour — used by tests / headless
    // CI / ANTS_VERIFY_TRUST_AUTOTRUST=1.
    void setVerifyTrustClient(std::unique_ptr<VerifyTrust::Client> c);
    VerifyTrust::Client *verifyTrustClient() const {
        return m_verifyTrustClient.get();
    }

    // ANTS-2049 — E2E mode gate. Set true only by MainWindow when the
    // `--e2e` CLI flag was passed; the sole enabler of the inject verbs
    // (inject-key / inject-click / resize-window / grab-image) in dispatch().
    // Never set true from config/env — synthetic input is arbitrary control.
    void setE2eMode(bool on) { m_e2eMode = on; }
    bool e2eMode() const { return m_e2eMode; }

    // Client entry point — connects, sends one JSON request, reads
    // one JSON response, writes it to stdout. Called from main.cpp
    // when `--remote <cmd>` is passed. Returns process exit code
    // (0 on success, 1 on connect/parse error, 2 on server error
    // response).
    //
    // `command` is the raw command name (e.g. `"ls"`); `args` is an
    // already-constructed JSON object that will be merged into the
    // envelope under the `cmd` field at runtime.
    static int runClient(const QString &command,
                         const QJsonObject &args,
                         const QString &socketPath);

    // How long runClient waits between chunks of a reply that has started.
    // Tests lower it; nothing else writes it.
    static inline int s_clientChunkWaitMs = 2000;
    // How long it waits for a reply to start. Longer than the 30 s a search may
    // be given (timeout_sec), or the client gives up on a verb still at work.
    static inline int s_clientFirstByteWaitMs = 40 * 1000;

    // Strips C0 control bytes (0x00..0x1F minus HT/LF/CR), DEL (0x7F),
    // and the UTF-8 encoding of C1 control codepoints U+0080..U+009F
    // (encoded as 0xC2 0x80 .. 0xC2 0x9F) from an rc-socket payload
    // before it reaches the PTY. Both classes — 7-bit ESC-led and
    // 8-bit C1-led — would otherwise drive vtparser into CSI/OSC/DCS/
    // APC states (cursor reprogramming, OSC 52 clipboard overwrites,
    // bracketed-paste toggle, Sixel/APC image injection) from
    // untrusted same-UID input. ANTS-1335 closed the C1 byte vector
    // (the C0 strip alone was added by ANTS-0.7.52).
    //
    // Preserves HT/LF/CR (regular PTY keystrokes), all printable
    // ASCII, all multi-byte UTF-8 not in the C1 range, and any
    // malformed pre-existing input — the filter does not synthesise
    // meaning from invalid bytes.
    //
    // Returns the filtered payload. `out_stripped`, if non-null, is
    // set to the number of bytes removed (a C1 strip increments by 2
    // since the U+0080..U+009F UTF-8 sequence is two bytes; a C0 or
    // DEL strip increments by 1).
    //
    // The `send-text` request JSON may carry `"raw": true` to bypass
    // this filter; see tests/features/remote_control_opt_in/spec.md.
    //
    // Defined inline so feature tests can exercise it without pulling
    // in the full MainWindow dep chain.
    static inline QByteArray filterControlChars(const QByteArray &in,
                                                int *out_stripped = nullptr) {
        QByteArray out;
        out.reserve(in.size());
        int removed = 0;
        const int n = in.size();
        for (int i = 0; i < n; ++i) {
            const unsigned char b = static_cast<unsigned char>(in[i]);

            // ANTS-1335 — C1 8-bit form: 0xC2 followed by 0x80..0x9F
            // is the UTF-8 encoding of U+0080..U+009F (CSI / OSC /
            // DCS / APC / PM / SOS introducers). Strip both bytes
            // atomically. No other valid UTF-8 sequence can encode
            // U+0080..U+009F, so this match is unambiguous; bare
            // 0xC2 at end-of-input or followed by an out-of-range
            // byte passes through (don't synthesise meaning from
            // partial/invalid UTF-8).
            if (b == 0xC2 && i + 1 < n) {
                const unsigned char b1 =
                    static_cast<unsigned char>(in[i + 1]);
                if (b1 >= 0x80 && b1 <= 0x9F) {
                    removed += 2;
                    ++i;  // skip both bytes
                    continue;
                }
            }

            const bool isAllowedWhitespace =
                (b == 0x09 || b == 0x0A || b == 0x0D);
            const bool isC0Bad = (b < 0x20) && !isAllowedWhitespace;
            const bool isDel = (b == 0x7F);
            if (isC0Bad || isDel) {
                ++removed;
                continue;
            }
            out.append(static_cast<char>(b));
        }
        if (out_stripped) *out_stripped = removed;
        return out;
    }

    // ANTS-6637 — a JSON number that is a whole `int`, else nullopt.
    // QJsonValue::toInt() returns its default for 1.5 or 1e10, which a
    // handler then reads as a real 0. Inline for the reason above.
    static inline std::optional<int> wholeIntArg(const QJsonValue &v) {
        if (!v.isDouble()) return std::nullopt;
        const double d = v.toDouble();
        if (d != std::floor(d) || d < std::numeric_limits<int>::min() ||
            d > std::numeric_limits<int>::max())
            return std::nullopt;
        return static_cast<int>(d);
    }

    // ANTS-6273 — the tab a write verb (send-text, set-title) uses when the
    // request names no `tab`: caller_cwd's, as the read verbs use. nullopt
    // without a caller_cwd, so the verb takes its focused default; -1 when it
    // is empty or no open tab has it, which the verb refuses rather than write
    // to another project's tab.
    static std::optional<int> callerTabIndex(const ants::RootProvider *roots,
                                             const QJsonObject &req);

    // ANTS-1348 — server-side byte cap on `get-text` responses.
    //
    // Default cap matches the MCP bridge's 1 MiB receive budget so the
    // happy path never trips the transport limit; over-ceiling values
    // (e.g. a curious test passing 256 MiB) silently clamp at 16 MiB
    // and surface via `capClamped` in the result.
    static constexpr int kGetTextDefaultBytesCap  = 1 * 1024 * 1024;   // 1 MiB
    static constexpr int kGetTextMaxBytesCeiling  = 16 * 1024 * 1024;  // 16 MiB

    // ANTS-5219 — the most trailing lines get_text and get_scrollback return.
    static constexpr int kGetTextMaxLines = 10000;

    // ANTS-5219 — a line request after the cap.
    struct ScrollbackRequest {
        int lines = 0;         // lines to read
        int linesCapped = 0;   // lines the caller asked for and exist but were cut
    };
    // Clamps `requested` to [1, kGetTextMaxLines]; a value <= 0 returns
    // `fallback` unclamped. `available` is the lines the terminal holds.
    // Defined inline for the same reason as trimScrollbackForGetText.
    static inline ScrollbackRequest capScrollbackRequest(int requested,
                                                         int available,
                                                         int fallback) {
        ScrollbackRequest r;
        if (requested <= 0) {
            r.lines = fallback;
            return r;
        }
        r.lines = std::min(requested, kGetTextMaxLines);
        r.linesCapped = std::max(0, std::min(requested, available) - r.lines);
        return r;
    }

    // Result of `trimScrollbackForGetText`. `text` is the (possibly
    // truncation-prefixed) string to put in the response; the other
    // fields surface as response-envelope flags.
    struct GetTextTrim {
        QString text;
        qint64  bytesDropped = 0;
        qint64  linesDropped = 0;
        bool    truncated = false;
        bool    capClamped = false;
    };

    // Trim a scrollback string to fit `maxBytes` of UTF-8. Drops from
    // the *head* (oldest output) so the newest tail always survives;
    // snaps the cut to the next '\n' so the result never starts with
    // a partial line. When truncation happens, the returned text is
    // prefixed with a `<truncated N bytes / M lines>\n` sentinel so
    // line-based consumers see an unambiguous boundary marker.
    //
    // `maxBytes <= 0` falls back to the 1 MiB default. Values above
    // the 16 MiB ceiling are silently clamped (and `capClamped` is set
    // in the result). The `\n` snap is safe across multi-byte UTF-8
    // because 0x0A is never a continuation byte in any valid UTF-8
    // sequence.
    //
    // Defined inline so feature tests can exercise it without pulling
    // in the full MainWindow dep chain. See ANTS-1348 spec.
    static inline GetTextTrim trimScrollbackForGetText(
            const QString &raw, int maxBytes) {
        GetTextTrim r;

        int cap = maxBytes;
        if (cap > kGetTextMaxBytesCeiling) {
            cap = kGetTextMaxBytesCeiling;
            r.capClamped = true;
        }
        if (cap <= 0) cap = kGetTextDefaultBytesCap;

        const QByteArray utf8 = raw.toUtf8();
        if (utf8.size() <= cap) {
            r.text = raw;
            return r;
        }

        const int cut = static_cast<int>(utf8.size()) - cap;
        int snap = utf8.indexOf('\n', cut);
        if (snap >= 0) {
            ++snap;  // skip the newline itself
        } else {
            // No newline: a hard cut, moved on past the rest of a character.
            snap = cut;
            while (snap < utf8.size() && (static_cast<uchar>(utf8.at(snap)) & 0xC0) == 0x80) ++snap;
        }

        const QByteArray kept = utf8.mid(snap);
        r.bytesDropped = snap;
        // ANTS-5093 — counted without copying the dropped prefix: every
        // newline is either in the dropped part or in `kept`.
        r.linesDropped = static_cast<int>(utf8.count('\n') - kept.count('\n'));
        r.text = QStringLiteral("<truncated %1 bytes / %2 lines>\n")
                     .arg(r.bytesDropped).arg(r.linesDropped)
                 + QString::fromUtf8(kept);
        r.truncated = true;
        return r;
    }

    // ANTS-5169 — terminal text bound for Claude, with secrets replaced
    // when `enabled` (config claude.mcp_redact_secrets). Contract:
    // tests/features/mcp_secret_redaction/spec.md.
    // ANTS-5184 — `injection` names the instruction-like phrases in the
    // text, redaction on or off. Contract:
    // tests/features/mcp_prompt_injection_hint/spec.md.
    struct ClaudeText {
        QString     text;
        int         redacted = 0;
        QStringList injection;
    };
    static inline ClaudeText redactForClaude(const QString &text, bool enabled) {
        QStringList injection = InjectionHint::scan(SecretRedact::validUtf16(text));
        if (!enabled) return {text, 0, std::move(injection)};
        // Terminal text is a window that can start inside a private key, whose
        // BEGIN line scrub() needs (ANTS-8064).
        QString whole = text;
        const int cutKeys = SecretRedact::scrubCutPemHead(whole);
        SecretRedact::Result r = SecretRedact::scrub(whole);
        return {std::move(r.text), r.redactedCount + cutKeys, std::move(injection)};
    }
    // ANTS-5184 — the reply field a terminal-reading verb carries when
    // redactForClaude found instruction-like text; nothing when it found none.
    static inline void addInjectionWarning(QJsonObject &out, const QStringList &kinds) {
        if (!kinds.isEmpty())
            out[QStringLiteral("possible_prompt_injection")] =
                QJsonArray::fromStringList(kinds);
    }

    // ANTS-1293 — server-side byte cap for structured read-tool responses
    // whose payload is a JSON array (file_outline `symbols[]`,
    // workspace_search `matches[]`). Count caps (max_symbols / max_results)
    // bound the *number* of items; this bounds the *total size* so a few
    // pathologically long items can't blow the transport budget. Mirrors
    // the get_text cap (ANTS-1348) but trims the array from the TAIL so the
    // leading items (earliest symbols / first matches) always survive.
    //
    // Defined inline so feature tests can exercise it without the full
    // MainWindow dep chain.
    static constexpr int kReadToolDefaultBytesCap = 512 * 1024;      // 512 KiB
    static constexpr int kReadToolMaxBytesCeiling = 4 * 1024 * 1024; // 4 MiB

    struct ArrayByteCap {
        int  itemsDropped = 0;
        bool truncated    = false;
        bool capClamped   = false;
    };

    // Trim `env[arrayField]` from the tail until the compact serialization
    // of `env` fits within `maxBytes`. Mutates env in place; on trim sets
    // env["truncated"]=true and env[droppedField]=<dropped count>.
    // `maxBytes <= 0` → default cap; `> ceiling` → clamp + capClamped.
    static inline ArrayByteCap capJsonArrayToBytes(
            QJsonObject &env, const QString &arrayField,
            const QString &droppedField, int maxBytes) {
        ArrayByteCap r;
        int cap = maxBytes;
        if (cap > kReadToolMaxBytesCeiling) {
            cap = kReadToolMaxBytesCeiling;
            r.capClamped = true;
        }
        if (cap <= 0) cap = kReadToolDefaultBytesCap;

        // Fast path: whole envelope already fits.
        if (QJsonDocument(env).toJson(QJsonDocument::Compact).size() <= cap) {
            return r;
        }

        const QJsonArray items = env.value(arrayField).toArray();
        // Base envelope size with an empty array stand-in for the field AND
        // the metadata fields we will add on trim reserved at worst-case
        // size, so the final serialized env (incl. truncated + dropped
        // count) stays within `cap`.
        QJsonObject base = env;
        base[arrayField]   = QJsonArray();
        base["truncated"]  = true;
        base[droppedField] = items.size();
        int running =
            QJsonDocument(base).toJson(QJsonDocument::Compact).size();

        QJsonArray kept;
        for (const auto &v : items) {
            // Standalone element size: `[X]` minus the two bracket bytes.
            const int itemSize =
                QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact)
                    .size() - 2;
            const int delta = itemSize + (kept.isEmpty() ? 0 : 1);  // comma
            if (running + delta > cap) break;
            running += delta;
            kept.append(v);
        }

        r.itemsDropped = items.size() - kept.size();
        if (r.itemsDropped > 0) {
            r.truncated       = true;
            env[arrayField]   = kept;
            env["truncated"]  = true;
            env[droppedField] = r.itemsDropped;
        }
        return r;
    }

    // ANTS-3543 — workspace_search auto-downshift. Applies the byte-cap to
    // out["matches"]; iff the cap dropped rows AND the caller isn't already
    // lean, re-projects the FULL pre-cap matches via `leanProjector`
    // (the handler passes rcApplyHeadlineOnly) and re-caps, so a scanning
    // caller keeps every file:line instead of losing the tail. Sets
    // downshifted / headline_only / results_dropped / bytes_cap_clamped and an
    // HONEST truncated. `scanTruncated` is out["truncated"] BEFORE this call
    // (its SCAN-cutoff meaning, set at the handler's out["truncated"]=truncated
    // — capJsonArrayToBytes overwrites truncated to true on a trim and clears
    // nothing on a fit, so the honest value is recomputed here). The projector
    // is a callback because this header cannot include
    // remotecontrol_internal.h, which declares rcApplyHeadlineOnly; a pure
    // test can then drive this socket-free, mirroring capJsonArrayToBytes.
    static inline void downshiftMatches(
            QJsonObject &out, bool alreadyLean, bool scanTruncated, int maxBytes,
            const std::function<void(QJsonArray &)> &leanProjector) {
        const QJsonArray fullMatches = out.value("matches").toArray();  // pre-cap
        auto cap = capJsonArrayToBytes(out, QStringLiteral("matches"),
                                       QStringLiteral("results_dropped"), maxBytes);
        const bool capClamped = cap.capClamped;
        if (out.contains("results_dropped") && !alreadyLean) {
            QJsonArray lean = fullMatches;
            leanProjector(lean);                 // handler passes rcApplyHeadlineOnly
            out["matches"] = lean;
            out.remove("results_dropped");       // the fat-cap drop no longer applies
            out["downshifted"]  = true;
            out["headline_only"] = true;         // reflect the shape now emitted
            capJsonArrayToBytes(out, QStringLiteral("matches"),
                                QStringLiteral("results_dropped"), maxBytes);
            // (same maxBytes ⇒ capClamped is unchanged from the first cap.)
            // HONEST truncated: scan cutoff OR the lean re-cap still dropped.
            // Without this the stale fat-cap truncated:true would falsely signal
            // "incomplete" on a fully-returned lean list — the exact signal
            // ANTS-3543 § 1 exists to prevent.
            out["truncated"] = scanTruncated || out.contains("results_dropped");
        }
        if (capClamped) out["bytes_cap_clamped"] = true;   // preserve ANTS-1293 echo
    }

    // ANTS-5699 — the body half of one session_message inbox row. A body
    // that is one short line, or any body when `wholeBody`, is returned as
    // {body}. Otherwise {subject, body_bytes}: the first non-empty line,
    // clipped, and the size of what was left out.
    static QJsonObject mailBodyFields(const QString &body, bool wholeBody);
    // ANTS-7825 — op:"send"'s `subject` as the body's first line, the line
    // mailBodyFields shows as an inbox row's subject. Either may be empty.
    static QString mailBodyWithSubject(const QString &subject, const QString &body);

    // ANTS-2220 — the function/method enclosing `line`, given a file_outline
    // `symbols[]` array (each {line, name}). Nearest-preceding symbol by
    // start line; empty when `line` precedes the first symbol (e.g. a match
    // up in the includes). Used by cmdWorkspaceSearch's `enclosing_symbol`
    // annotation. Defined inline (like capJsonArrayToBytes above) so the
    // feature test can exercise the heuristic without the MainWindow chain.
    static inline QString enclosingSymbolForLine(const QJsonArray &symbols,
                                                 int line) {
        QString best;
        int bestLine = -1;  // greatest start line <= `line`
        for (const auto &sv : symbols) {
            const QJsonObject so = sv.toObject();
            const int sl = so.value(QStringLiteral("line")).toInt();
            if (sl <= line && sl > bestLine) {
                bestLine = sl;
                best     = so.value(QStringLiteral("name")).toString();
            }
        }
        return best;
    }

    // ANTS-7276 — the symbols[] enclosingSymbolForLine reads, from one
    // FileOutline::compute reply. The outline keeps at most kMaxSymbolsCap
    // symbols; when it dropped some, a line past the last kept symbol may sit
    // in a dropped one. An empty-named marker one line after the last kept
    // symbol ends attribution there, so such a line gets no name rather than
    // the last kept symbol's.
    static inline QJsonArray enclosingSymbols(const QJsonObject &outline) {
        if (!outline.value(QStringLiteral("ok")).toBool()) return {};
        QJsonArray syms = outline.value(QStringLiteral("symbols")).toArray();
        if (outline.value(QStringLiteral("truncated")).toBool() && !syms.isEmpty()) {
            int last = 0;
            for (const auto &sv : std::as_const(syms))
                last = std::max(last, sv.toObject().value(QStringLiteral("line")).toInt());
            syms.append(QJsonObject{{QStringLiteral("line"), last + 1},
                                    {QStringLiteral("name"), QString()}});
        }
        return syms;
    }

    // ANTS-1347 — path-side byte hygiene for the `cwd` field on
    // `launch` and `new-tab`. Reject-not-strip semantics: silently
    // mutating a path would change its identity and mislead the
    // caller; reject the request instead and let the caller fix it.
    //
    // Rejects:
    //   - C0 controls U+0000..U+001F (all of them — HT/LF/CR are
    //     never legitimate in a path argument; the filterControlChars
    //     allowlist for those bytes applies only to text payloads).
    //   - Backslash U+005C (Windows-path-confusion vector — every
    //     Ants path is forward-slash-separated, no exceptions).
    //   - C1 controls U+0080..U+009F (path-side counterpart to
    //     ANTS-1335's byte-strip on text payloads).
    //
    // NFC-normalises the input before scanning so a decomposed-form
    // path (e.g. "café" as 'c' 'a' 'f' 'e' U+0301) doesn't sneak
    // around the U+0080..U+009F check via the combining-acute byte.
    //
    // Defined inline so feature tests can exercise it without
    // pulling in the full MainWindow dep chain.
    static inline bool cwdHasBadByte(const QString &raw) {
        const QString nfc = raw.normalized(QString::NormalizationForm_C);
        for (QChar c : nfc) {
            const ushort u = c.unicode();
            if (u < 0x20) return true;                  // C0
            if (u == 0x5C) return true;                 // backslash
            if (u >= 0x80 && u <= 0x9F) return true;    // C1
        }
        return false;
    }

    // ANTS-1244: read-only verbs promoted to public so the MCP server
    // in ClaudeIntegration can delegate to them without duplicating
    // bodies. Provider lambdas in MainWindow::setupClaudeMcpProviders
    // call these on the existing m_remoteControl instance, sharing
    // the roadmap-query cache (INV-7 in the spec).
    //
    // ANTS-1247: cmdRoadmapQuery accepts an optional `status` filter
    // in `req`. Zero-arg-equivalent (empty req) is back-compat with
    // ANTS-1244 callers — returns the full unfiltered array.
    QJsonDocument cmdRoadmapQuery(const QJsonObject &req = {});
    // ANTS-4501 — roadmap_query mode:"report". Its own builder, on the
    // buildRoadmapBundlesEnvelope precedent below, so a test can drive it
    // directly. Returns {} on a store error, with `error` set.
    // Reads only — INV-10.
    static QJsonObject buildRoadmapReportEnvelope(
        RoadmapStore &store, std::optional<qint64> projectId, const QDate &today,
        const QDate &since, const QDate &until, QString *error);

    // ANTS-1922 — pure work-bundle builder for roadmap_query
    // mode:"bundles". Static + public so the feature test drives it
    // directly with hand-authored fixtures (the bundles branch calls it
    // on m_roadmapCacheBullets). softCapBytes bounds the emitted
    // bundles[]; truncation drops whole trailing bundles. See
    // docs/specs/ANTS-1922-roadmap-query-mode-bundles-work.md.
    static QJsonObject buildRoadmapBundlesEnvelope(
        const QJsonArray &cacheBullets, int softCapBytes);
    // ANTS-1964 / ANTS-4896 — session_orient's cross-session feedback backlog
    // block. Static + public on the precedent above, so the feature test drives
    // the scan directly: cmdSessionOrient refuses without a MainWindow and this
    // needs none. Returns {} when the maintainer gate (the format-standard doc
    // the project ships) does not fire, and the caller then omits the key.
    static QJsonObject buildFeedbackPendingBlock(const QString &rootCanonical);
    // ANTS-4622 / ANTS-5667 — session_orient's mail_pending block, static and
    // public on the same precedent. Returns {} when nothing is unacked or the
    // project has no mailbox, and the caller then omits the key.
    static QJsonObject buildMailPendingBlock(const QString &rootCanonical);
    // ANTS-6399 § 4.6 — session_orient's ci_report block, from the saved
    // report only: no process, no network. Returns {} unless the report holds
    // a `problem` finding, and the caller then omits the key.
    static QJsonObject buildCiReportBlock(const QString &rootCanonical, const QDateTime &nowUtc);
    // ANTS-5667 — rcdetail::findRoadmapUnder() for callers outside the
    // remotecontrol sources, which may not include remotecontrol_internal.h.
    // MainWindow's Roadmap button asks this, so it shows exactly where
    // roadmap_query finds a roadmap.
    static QString roadmapFileFor(const QString &canonicalDir);
    // ANTS-5734 § 2.7 — the bullets roadmap_query reads for `rootCanonical`,
    // for trace's roadmap_items: the store where the project is migrated, else
    // its roadmap file. nullopt with `*error` set: the source refused.
    // nullopt with no error: no roadmap file.
    std::optional<QVector<RoadmapParse::BulletRecord>>
    roadmapBulletsForTrace(const QString &rootCanonical, QString *error) const;
    // ANTS-1922 — test-only soft-cap override for the bundles branch
    // (0 = use PaginationEngine::softCapBytes()). The pure builder above
    // takes the cap directly; this lets a live-verb path force truncation.
    void setBundleSoftCapOverride(int bytes) { m_bundleSoftCapOverride = bytes; }
    // ANTS-5052 — test-only override for the rg stdout byte ceiling
    // (0 = use the default). Lets a test reach the cap with a small tree.
    void setRgStdoutCapOverride(qint64 bytes) { m_rgStdoutCapOverride = bytes; }
    // ANTS-6245 — test-only: workspace_search skips its first scan and treats
    // it as stopped at the wall budget with nothing parsed.
    void setSearchTimeoutForced(bool on) { m_searchTimeoutForced = on; }
    // ANTS-5096 — test-only override for spec_query gate_drift's walk budget
    // in ms (-1 = the default). 0 spends it before the first spec.
    void setGateDriftBudgetOverride(int ms) { m_gateDriftBudgetOverride = ms; }
    QJsonDocument cmdTabList();
    QJsonDocument cmdGetText(const QJsonObject &req);

    // ANTS-2049 — e2e harness inject verbs. Socket-dispatch-only (hyphenated
    // on-wire keys inject-key / inject-click / resize-window / grab-image),
    // gated behind m_e2eMode (set only via setE2eMode on the --e2e launch
    // path). Deliberately NOT MCP-registered, so unreachable through the
    // agent's MCP toolset against the user's live instance (security property,
    // spec §5). e2eResolveTarget is the shared offscreen-safe widget resolver
    // (never QApplication::activeWindow()). See docs/specs/ANTS-2049-end-end-harness-drive-ants.md.
    QWidget *e2eResolveTarget(const QString &objectName) const;
    QJsonDocument cmdInjectKey(const QJsonObject &req);
    QJsonDocument cmdInjectClick(const QJsonObject &req);
    QJsonDocument cmdResizeWindow(const QJsonObject &req);
    QJsonDocument cmdGrabImage(const QJsonObject &req);

    // ANTS-1301: recent_errors — scan the focused terminal's recent
    // scrollback with a per-language regex bank (ScrollbackErrors) and
    // return structured errors[]. Resolves the terminal exactly as
    // cmdGetText. MCP-only (no IPC dispatch verb, like get_scrollback).
    // See docs/specs/ANTS-1301-recent-errors-mcp-extract-compile.md.
    QJsonDocument cmdRecentErrors(const QJsonObject &req);

    // ANTS-3374: attach a `likely_fix` add_include hint to every entry in
    // `errors` whose message names an undeclared symbol that resolves to a
    // project header (BuildFixHint). Dedups by symbol and bounds the number
    // of distinct header lookups. Best-effort — an empty `root` is a no-op.
    // Shared by cmdRecentErrors + cmdBuildStatus. See
    // tests/features/mcp_likely_fix/spec.md.
    void enrichLikelyFixes(QJsonArray &errors, const QString &root) const;

    // ANTS-1312: last_selection — return the focused (or routed)
    // terminal's current selection text. Delegates to
    // TerminalWidget::selectedText(). Tab routing mirrors cmdGetText /
    // cmdRecentErrors: explicit `tab` int wins, else caller_cwd →
    // terminalForCaller → focused fallback. MCP-only.
    QJsonDocument cmdLastSelection(const QJsonObject &req);

    // ANTS-1636: find_sources — topic-to-files discovery. Project-
    // scoped read (Required caller_cwd). Delegates to
    // FindSources::findSources after resolving the project root.
    QJsonDocument cmdFindSources(const QJsonObject &req);

    // ANTS-1248: ripgrep wrapper. Public for the same reason as the
    // ANTS-1244 trio — MCP server lambda in MainWindow delegates here
    // so the body is reused across IPC + MCP transports. Argv-only
    // QProcess::start (no shell), hard-killed after
    // kWorkspaceSearchHardKillMs + kWorkspaceSearchKillGraceMs, results
    // clamped to kWorkspaceSearchMaxResultsCap. See docs/specs/ANTS-1248-workspace-search-mcp-tool-ripgrep.md.
    QJsonDocument cmdWorkspaceSearch(const QJsonObject &req);

    // ANTS-3368 — co_change_family: every edit site of one settings field,
    // grouped by file. Shares this TU's rcRunRg() call site; the matching
    // rule itself is the pure seam in cochangefamily.h.
    QJsonDocument cmdCoChangeFamily(const QJsonObject &req);

    // ANTS-3716: cited_by — given the anchors a review loop changed, which
    // documents cite which of them. One rg run per anchor so attribution is by
    // construction; the caller records the verdicts. Beside cmdWorkspaceSearch
    // in remotecontrol_workspace.cpp, whose rg runner it shares.
    // See docs/specs/ANTS-3716-cited-by-sweep.md.
    QJsonDocument cmdCitedBy(const QJsonObject &req);

    // ANTS-1249: file outline (regex scanner over a file, returns
    // header_doc + symbols[] for cpp / py / md / unknown). Shares
    // PathValidation::validatePath with cmdWorkspaceSearch.
    // See docs/specs/ANTS-1249-file-outline-mcp-tool.md.
    QJsonDocument cmdFileOutline(const QJsonObject &req);
    // ANTS-3745 — build_target_for: which build target owns a source, plus
    // the `cmake --build --target` and `ctest -R` lines that answer follows
    // from. Static, from CMakeLists.txt; engine in buildtargets.cpp.
    QJsonDocument cmdBuildTargetFor(const QJsonObject &req);
    // ANTS-4398 — mutation_probe: mutate, run, restore.
    QJsonDocument cmdMutationProbe(const QJsonObject &req);
    // ANTS-1855 — read_log: filter a log file (Ants debug log by
    // default, or a caller_cwd-relative path) via ReadLog::filter.
    QJsonDocument cmdReadLog(const QJsonObject &req);

    // Finished commands in the caller's project, including closed tabs.
    QJsonDocument cmdCommandHistory(const QJsonObject &req);
    // ANTS-5173 — instructions and memory loaded at startup.
    QJsonDocument cmdSessionLoad(const QJsonObject &req);
    // ANTS-2021 — read_region: return a line range or a named symbol's
    // body from a caller_cwd-relative project file via ReadRegion::extract.
    QJsonDocument cmdReadRegion(const QJsonObject &req);
    // ANTS-2219 — read_regions: batched multi-selector read. Each item is a
    // {path, symbol|start_line/end_line|section, etag_match?}; returns one
    // slice envelope per item (per-item etag → individual 304) under a shared
    // max_bytes budget. The read-side mirror of apply_edits' batched writes.
    QJsonDocument cmdReadRegions(const QJsonObject &req);
    // ANTS-2022 — apply_edits: apply N {path, old, new} edits across M
    // project files in one call, atomic per file (ApplyEdits::applyToContent
    // + QSaveFile), with per-edit skipped[] accounting.
    QJsonDocument cmdApplyEdits(const QJsonObject &req);
    // ANTS-2094 — read_spill: re-read a result spilled by the offload path,
    // by its content-addressed handle, byte-paged. Not project-scoped
    // (global content-addressed cache), so caller_cwd is Optional. Resolves
    // ONLY under the spill dir via mcp::readSpill.
    QJsonDocument cmdReadSpill(const QJsonObject &req);
    // ANTS-1637 — codebase_index: serve a pre-computed project structural map
    // (symbol / lane / file_path / summary) via CodebaseIndex::serve.
    QJsonDocument cmdCodebaseIndex(const QJsonObject &req);
    // ANTS-2139 — docs_index: serve a pre-computed project documentation map
    // (summary / topic / doc_path / id) via DocsIndex::serve.
    QJsonDocument cmdDocsIndex(const QJsonObject &req);
    // ANTS-3601 — doc_integrity: deterministic dead-anchor / broken-link / TOC
    // checks over a project-relative doc set (DocIntegrity::check).
    QJsonDocument cmdDocIntegrity(const QJsonObject &req);
    // Pure helpers extracted for headless testing (the handler needs a live
    // MainWindow). `docIntegrityEnumerate` maps a validated `path` → the sorted
    // project-relative doc set (dir → recursive *.md; file → one; empty → the
    // docsDirDefault walk; non-existent → empty). `docIntegrityBuildResponse`
    // filters findings + counts by `kinds` (empty = all).
    // ANTS-5623 — a directory walk stops after `maxEntries` entries visited
    // (files and directories alike) or kDocWalkMaxDocs markdown files kept,
    // and sets *truncated. Both sit above DocIntegrity's maxDocsPerRun, so
    // the sorted-then-capped doc set is unchanged below them.
    static constexpr int kDocWalkMaxEntries = 200000;
    static constexpr int kDocWalkMaxDocs    = 5000;
    static QStringList docIntegrityEnumerate(const QString &rootCanonical,
                                             const QString &rawPath,
                                             const QString &docsDirDefault,
                                             bool *truncated = nullptr,
                                             int maxEntries = kDocWalkMaxEntries);
    // ANTS-4106 — the `paths:[…]` form: the de-duplicated, sorted union of
    // each entry's enumeration. An empty list yields an empty set (the caller
    // falls back to the single-`path` walk), so "no paths given" and "paths
    // matched nothing" stay distinguishable at the call site.
    static QStringList docIntegrityEnumerateMany(const QString &rootCanonical,
                                                 const QStringList &rawPaths,
                                                 const QString &docsDirDefault,
                                                 bool *truncated = nullptr);
    static QJsonObject docIntegrityBuildResponse(
        const QList<DocIntegrity::Finding> &findings,
        const QSet<QString> &kinds, const QStringList &checkedDocs);
    // ANTS-3737 — content fingerprint of the checked doc set, emitted as
    // `docs_digest` by doc_integrity / doc_symbols / spec_lint. These three
    // report FINDINGS rather than content, so without it the central ETag
    // (a sha256 of the response body) cannot see a doc edit that changes no
    // finding — and `etag_match` returns a false 304 on the post-fix re-check.
    // Public-static for the same headless-test reason as the pair above.
    static QString docSetDigest(const QString &rootCanonical,
                                const QStringList &checkedDocs);
    // ANTS-3661 — doc_symbols: resolve the identifiers a doc asserts something
    // about (DocSymbols::scan). Reuses docIntegrityEnumerate for the walk
    // rather than cloning it — one *.md enumeration, not two that can drift.
    QJsonDocument cmdDocSymbols(const QJsonObject &req);
    // Pure, for the same headless-test reason as the pair above. `truncated`
    // is the run-wide OR; counts are occurrence counts across every document.
    // ANTS-3689 — `only` narrows symbols[] to one resolution class
    // ("all" | "unresolved" | "not_checked"; empty reads as "all").
    // `counts` stays whole-document under every value: it answers what
    // the scan found, not what this call chose to print. An unrecognised
    // value is refused by the verb before it reaches here, so this stays
    // total and a test can call it with anything.
    // ANTS-5265 — `countOnly` drops symbols[] and findings[] and adds
    // findings_count, for a caller who wants the totals and not the rows.
    static QJsonObject docSymbolsBuildResponse(
        const QVector<DocSymbols::Symbol> &symbols,
        const QList<DocFinding::Finding> &findings, bool truncated,
        const QStringList &checkedDocs, const QString &only = {},
        bool countOnly = false);
    // ANTS-5313 — pure: DocSymbols::locate() → the mode:"locator" reply.
    static QJsonObject docSymbolsBuildLocatorResponse(
        const DocSymbols::Locators &l, bool truncated,
        const QStringList &checkedDocs);
    // ANTS-3662 — spec_lint: the greppable half of the spec-format contract
    // (SpecLint::check). Walks `specs_dir`, not `docs_dir` — a README has no
    // invariants to check — but reuses docIntegrityEnumerate for the walk, for
    // the same reason doc_symbols does.
    QJsonDocument cmdSpecLint(const QJsonObject &req);
    // ANTS-4848 — how many of the headings FOLLOWING an `after_section` a new
    // section at `newLevel` must be placed past, so it does not adopt them.
    //
    // `levelsAfter` is the heading levels that follow the anchor, in document
    // order. The answer is the length of the leading run DEEPER than
    // `newLevel`: those are the anchor's trailing children, and a heading
    // spliced in front of them silently re-parents the lot.
    //
    // Keyed on the NEW section's level, not the anchor's. That is the whole
    // fix: a caller asking for a level-2 section after a level-3 one means a
    // peer of the level-3's PARENT, which the anchor's own level cannot say.
    //
    // ONE rule for both write paths deliberately — the store path works in
    // `position` and the markdown path in line numbers, but the question is the
    // same, and stating it twice is how the two would drift. Public and static
    // for the reason specLintBuildResponse is: it is the part most worth
    // testing directly, and remotecontrol_internal.h is barred from tests by
    // ANTS-3833 INV-5.
    static int createSectionSkipCount(const QVector<int> &levelsAfter,
                                      int newLevel);

    // ANTS-4127 — the surface pair has no default: a caller that forgets it
    // fails to compile rather than ship a silent zero, which is exactly the
    // "nobody checked, reported as clean" state the pair exists to prevent.
    struct SpecLintSurfaces {
        SpecLintSurfaces(int resolvedCount, bool wasChecked)
            : resolved(resolvedCount), checked(wasChecked) {}
        int  resolved;
        bool checked;
    };
    // What one spec_lint walk produced, filled by field name (ANTS-6821) so
    // its four flags cannot be swapped at a call.
    struct SpecLintRun {
        QList<DocFinding::Finding> findings{};
        // ALWAYS emitted: the one field distinguishing "every required section
        // is there" from "nobody checked" (spec § 2.1).
        bool sectionsChecked = false;
        // ANTS-4623 — the § Invariants <-> § Tests parity flag, reported for
        // the same reason: a check that could not run must not read as clean.
        bool testCoverageChecked = false;
        QJsonObject lineCounts{};
        bool truncated = false;
        QStringList checkedDocs{};
        SpecLintSurfaces surfaces;
        // ANTS-4373/4390 — the standard path actually consulted, empty when
        // none resolved, so a caller is told what to fix.
        QString sectionsSource{};
        // ANTS-4737 — the caller's max_findings. Applied in the builder so
        // `counts` and `findings_total` are taken over the full list before
        // findings[] is trimmed: a count taken after the cap voids a
        // before/after comparison.
        int maxFindings = std::numeric_limits<int>::max();
        // ANTS-4926 — WHY the project's own standard did not answer. Empty
        // omits both keys; cmdSpecLint always supplies one.
        QString sectionsSourceReason{};
        // ANTS-5537 — a scoped run's findings outside the diff; `findings`
        // then holds the in-diff ones. Set, `counts` covers both and
        // counts_in_diff / counts_out_of_diff split them. Unset on an
        // unscoped run, which emits no split.
        std::optional<QList<DocFinding::Finding>> outOfDiff{};
    };
    // Pure, for the same headless-test reason as the doc_* builders above.
    static QJsonObject specLintBuildResponse(const SpecLintRun &run);
    // ANTS-4926 — `~global/` on sections_source says the global standard
    // answered; it does NOT say the project adopted none. A conforming project
    // keeps no local copy at all (spec-format.md forbids one), so it lands on
    // the same prefix as a project that never adopted anything, and a caller
    // that drops the section findings on that prefix drops REAL ones. Public
    // and static for the reason specLintBuildResponse is: it reads the disk and
    // nothing else, so it is the part worth testing directly, and
    // remotecontrol_internal.h is barred from tests by ANTS-3833 INV-5.
    static QString specLintSectionsSourceReason(const QString &rootCanonical,
                                                const QString &sectionsSource);
    // ANTS-4108 — spec_conformance: RUN the patterns a spec prescribes against
    // the expectation table beside them (SpecConformance::run). Reads ONE
    // document, so `path` is required — there is no tree walk to default to.
    QJsonDocument cmdSpecConformance(const QJsonObject &req);
    // Pure, for the same headless-test reason as the pairs above, and because
    // this verb's ETag 304 is HANDLER-LOCAL rather than central: the envelope
    // carries a measured-microsecond `observations[]` row per case, so the
    // dispatcher's hash-the-whole-response etag would differ on every run and
    // never match. The engine hashes the envelope minus `observations` (spec
    // INV-9) and this compares it. `relPath` replaces the engine's absolute
    // `path` — the envelope crosses the wire. A refusal passes through
    // untouched: it carries no etag, and 304-ing one would report "unchanged"
    // for a call that never ran.
    static QJsonObject specConformanceBuildResponse(const QJsonObject &engineOut,
                                                    const QString &relPath,
                                                    const QString &etagMatch);
    // ANTS-3660 — doc_dedup: near-duplicate passages across a doc set
    // (DocDedup::Accumulator). Reuses docIntegrityEnumerate for the walk like
    // its two siblings. The ONE verb in this family whose engine is
    // corpus-scoped: it accumulates every document then scores once, so there
    // is no per-document result to build a response from.
    QJsonDocument cmdDocDedup(const QJsonObject &req);
    // Pure, for the same headless-test reason as the pairs above. `pairs[]` and
    // `clusters[]` live only in this envelope — DocFinding::Finding has no
    // second-location field, so a findings row cannot carry both ends of a
    // pair, and ANTS-3663 hoists both arrays whole.
    // ANTS-6757 — `kinds` (empty: all) narrows findings, pairs and clusters,
    // never `counts`. docLintBuildResponse takes it the same way.
    static QJsonObject docDedupBuildResponse(const DocDedup::Result &result,
                                             const QStringList &checkedDocs,
                                             const QStringList &kinds = {});
    // ANTS-3663 — doc_lint: the six deterministic doc checkers in one call.
    // Reuses docIntegrityEnumerate for the walk like its siblings; the CAPS
    // belong to the engine, because eliding a document is an observable outcome
    // a test must be able to drive. NOT ETag-eligible, by design: see the
    // handler's comment and INV-13.
    QJsonDocument cmdDocLint(const QJsonObject &req);
    // Pure, for the same headless-test reason as the pairs above. The cap is
    // applied after the engine's total sort and `counts` before it, so the
    // retained page is a deterministic prefix.
    // `fix` and `dryRun` decide PRESENCE, not content: the fix keys are absent
    // under fix:false so a report-only envelope cannot be misread as "nothing
    // needed repairing" (ANTS-3669).
    static QJsonObject docLintBuildResponse(const DocLint::Result &result,
                                            int maxFindings, bool fix = false,
                                            bool dryRun = false,
                                            const QStringList &kinds = {});
    // ANTS-3661 § 2.4 — the registry-sourced half of DocSymbols'
    // `excludedNames`. Injected because ants_core_lib is Qt6::Core-only and the
    // library dependency runs core → claude: RemoteControl cannot see
    // ClaudeIntegration, so MainWindow (which sees both) installs this from its
    // constructor, immediately after `m_remoteControl` is allocated.
    //
    // ANTS-3688 — that position is load-bearing and is asserted by
    // `tests/features/doc_symbols_verb/`. This setter takes the object eagerly,
    // unlike the rcDelegate registrations, so installing it from
    // setupClaudeMcpProviders() (which runs far earlier, from
    // setupClaudeServices()) silently did nothing. An absent provider is NOT a
    // benign "noisier run": it drops every MCP verb name from the exclusion
    // set, and the verb whose purpose is a short unresolved list then reports
    // ~74 of them as findings on every document that names one.
    void setMcpVerbVocabularyProvider(std::function<QStringList()> p) {
        m_mcpVerbVocabularyProvider = std::move(p);
    }
    // ANTS-5506 — doc_facts' verb -> accepted-argument map (spec § 2.6). The
    // provider must return a published COPY, never read the GUI thread's
    // schema map: cmdDocLint runs on a dispatch worker. Empty until the first
    // tools/list, and then verb_arg_unknown reports itself unavailable.
    void setMcpVerbArgsProvider(
        std::function<QHash<QString, QSet<QString>>()> p) {
        m_mcpVerbArgsProvider = std::move(p);
    }
    // ANTS-2132 § 2.7 — how the socket reaches the MCP dispatch worker.
    // Injected for the same reason as the provider above: MainWindow installs
    // it, forwarding to ClaudeIntegration::postWorkerJob, before start(). The
    // poster returns false when the queue is full or shutting down. With none
    // installed every route runs inline, which is what a bare RemoteControl in
    // a test gets.
    void setDispatchWorkerPoster(
            std::function<bool(std::function<void()>)> poster) {
        m_dispatchWorkerPoster = std::move(poster);
    }
    // ANTS-2132 § 2.7 — true for a dispatch() route whose MCP twin runs off the
    // GUI thread: a handler over the same cmd*, registered through the
    // OffThreadHandler overload with a contract other than TabSpecific. Written out
    // because RemoteControl cannot ask the registry; INV-13 keeps it equal to
    // that rule.
    static bool routeRunsOnDispatchWorker(const QString &cmd);
    // ANTS-3636 — doc_citations: resolve a doc's path:line citations against the
    // files and return the cited line text (DocCitations::check).
    QJsonDocument cmdDocCitations(const QJsonObject &req);
    // Pure statics, for the same reason as the pair above: the handler needs a
    // live MainWindow and these must run in a unit test that has none.
    // `docCitationsValidate` takes rootCanonical rather than resolving it (that
    // resolution is what needs the MainWindow) and returns a refusal envelope,
    // or an empty object for input it accepts. It never decodes the doc:
    // undecodable-as-UTF-8 is the same read_failed to the caller but is raised
    // by DocCitations::check, which is about to read the file anyway.
    // `docCitationsClampOptions` needs no root at all — request args in,
    // Options out, coercing out-of-domain values rather than refusing.
    static QJsonObject docCitationsValidate(const QString &rootCanonical,
                                            const QJsonObject &req);
    static DocCitations::Options docCitationsClampOptions(const QJsonObject &req);

    // ANTS-4728 — the markdown basename supplement, factored out of the
    // handler so it can be driven without a live MainWindow (the handler needs
    // one; a directory walk does not). Appends `basename -> relpath` into
    // `index` and returns the number of files scanned. Deliberately APPENDS:
    // a basename that ends up with two paths takes the engine's existing
    // `ambiguous` arm rather than being resolved here by a guess.
    // ANTS-5098 — `maxEntries` caps every directory entry the walk VISITS,
    // not only the markdown it keeps, and `truncated` says when it bit.
    static int docCitationsMdScan(const QString &rootCanonical,
                                  QHash<QString, QStringList> *index,
                                  int maxEntries = 200000,
                                  bool *truncated = nullptr);
    // ANTS-2161 — project_settings: detect a misplaced layout + create/update
    // .ants/project.json (ops detect / init / set) via ProjectSettings.
    QJsonDocument cmdProjectSettings(const QJsonObject &req);

    // ANTS-1961 — feedback_query: read the un-triaged tail of a
    // *_Ants_MCP_Feedback.md file (delegates to FeedbackFile::parse).
    // ANTS-1962 — feedback_log: append a contributor finding block or a
    // maintainer tracking block (delegates to FeedbackFile renderers).
    // Both are m_main-independent (absolute path used as-is; relative
    // path resolved off caller_cwd canonicalisation).
    QJsonDocument cmdFeedbackQuery(const QJsonObject &req);
    QJsonDocument cmdFeedbackLog(const QJsonObject &req);
    // ANTS-1963 — spec_log: flip Status / append a cold-eyes loop entry /
    // append an INV bullet in docs/specs|phases/<id>.md (delegates to the
    // pure SpecLog transforms). m_main-independent (caller_cwd canonical
    // + filesystem only, mirroring changelog_log).
    QJsonDocument cmdSpecLog(const QJsonObject &req);
    // ANTS-2129 — audit_falsepos_log: append a confirmed false positive to
    // <root>/.ants_review_falsepos.jsonl (delegates to the pure
    // ants::falsepos::appendEntry, which does the atomic O_APPEND). Resolves
    // the root via resolveCallerCwdRoot (m_main-dependent for the tab
    // fallback, like the other root-resolving verbs).
    QJsonDocument cmdAuditFalseposLog(const QJsonObject &req);
    // ANTS-1713 — audit_dismiss: record a learned-false-positive verdict
    // into <root>/.audit_cache/learned-fp.jsonl (delegates to the pure
    // ants::auditfp::recordEntries). Deferred v2 of ANTS-1708, which shipped
    // the ledger + GUI recording path but no MCP write side. Takes either a
    // `fingerprint` or (`file`, `message`) the server hashes via
    // computeFingerprint. Distinct from cmdAuditFalseposLog: that writes the
    // PROSE ledger the review skills read; this writes the FINGERPRINT
    // ledger both audit_run and the Audit dialog filter on. op:"revoke" lifts
    // a dismissal with an appended tombstone row (ANTS-5410).
    QJsonDocument cmdAuditDismiss(const QJsonObject &req);

    // ANTS-1303: find_definition / find_caller — tree-wide regex
    // symbol scanner. Delegate to SymbolQuery; resolve the root via
    // resolveRootCanonical, validate `symbol` (→ bad_args). Public so
    // the MCP provider lambdas in MainWindow delegate here.
    // See docs/specs/ANTS-1303-find-definition-find-caller-mcp.md.
    QJsonDocument cmdFindDefinition(const QJsonObject &req);
    QJsonDocument cmdFindCaller(const QJsonObject &req);

    // ANTS-1305: similar_code — tree-wide shape matcher. Reuses the
    // FileOutline extractor + ranks signatures by token-set Jaccard
    // similarity to a free-text `shape` query. Delegate to SimilarCode;
    // resolve the root via resolveRootCanonical, validate `shape`
    // (→ bad_args). Public so the MCP provider lambda in MainWindow
    // delegates here. See docs/specs/ANTS-1305-similar-code-mcp-pattern-matcher.md.
    QJsonDocument cmdSimilarCode(const QJsonObject &req);

    // ANTS-1250: git_state — single tool, dispatches on `op` field
    // (status / log / diff). Wraps gitwrap.cpp's shell-less QProcess
    // helper. Argv-only, --separator + ./ prefix on -leading paths,
    // strict regex on the diff range (rejects leading -). Public so
    // the MCP provider lambda in MainWindow delegates here.
    // See docs/specs/ANTS-1250-git-state-mcp-tool-consolidated.md.
    QJsonDocument cmdGitState(const QJsonObject &req);

    // ANTS-1251: subsystem — single tool, dispatches on `op` field
    // (map / files / recent_changes). Parses the project's CLAUDE.md
    // Module map, returns per-lane file lists, and (via cmdGitState
    // composition) per-lane git history. Public so the MCP provider
    // lambda in MainWindow delegates here.
    // See docs/specs/ANTS-1251-subsystem-mcp-tool-consolidated-map.md.
    QJsonDocument cmdSubsystem(const QJsonObject &req);

    // ANTS-1254: last_audit_summary — opens latest .audit_cache/audit-*.sarif
    // and returns compact summary (counts + top_findings). Single-entry
    // mtime-keyed cache; SARIF parsing delegated to
    // AuditEngine::summariseSarif. See docs/specs/ANTS-1254-last-audit-summary-mcp-tool.md.
    QJsonDocument cmdLastAuditSummary(const QJsonObject &req);

    // ANTS-1569: one-call session-start state recovery.
    // Aggregates cmdRoadmapQuery (active filter) + cmdGitState(status)
    // + cmdLastAuditSummary + .claude/workflow.md best-effort parse +
    // docs/specs/<active-id>.md probe into a single envelope. Pure
    // composer — no new file reads or cache layer beyond what the
    // upstream verbs already do. ANTS-5485 — no longer a verb of its
    // own; cmdSessionOrient builds its `current_state` block from it.
    QJsonDocument cmdCurrentState(const QJsonObject &req);
    // ANTS-1883: bundle of current_state + project_layout +
    // roadmap_query mode:section_index status:active in one
    // envelope under a single ETag — for fresh-session orientation.
    QJsonDocument cmdSessionOrient(const QJsonObject &req);
    // ANTS-1723: per-project, per-skill step/phase store for superpowers skills.
    QJsonDocument cmdWorkflowState(const QJsonObject &req);

    // ANTS-1306: task_priors — given a free-text task description,
    // return ranked context buckets (matching specs, ROADMAP cards,
    // recent commits touching named paths, related ADRs) in one call.
    // Pure composer over cmdRoadmapQuery + cmdGitState + the spec
    // parser; no new lib, no cache, MCP-only. See docs/specs/ANTS-1306-task-priors-mcp-bundled-context.md.
    QJsonDocument cmdTaskPriors(const QJsonObject &req);

    // ANTS-1307: project_conventions — return the curated subset of
    // project conventions relevant to a task_type (feature/bugfix/
    // refactor/docs/test), each {rule, source} with a source-existence
    // check. Static table, MCP-only. See docs/specs/ANTS-1307-project-conventions-mcp-compact.md.
    QJsonDocument cmdProjectConventions(const QJsonObject &req);

    // ANTS-1302: focused_test — run only the ctest subset touching the
    // changed files. Resolves changed_files (or auto-derives from git
    // status) to ctest -R patterns via tests/coverage-map.json (or a
    // heuristic, or full-suite fallback), runs ctest, and returns the
    // test_results (ANTS-1300) envelope shape plus selection metadata.
    // Re-entrancy-gated, Expensive, MCP-only. See docs/specs/ANTS-1302-focused-test-mcp-run-only.md.
    QJsonDocument cmdFocusedTest(const QJsonObject &req);

    // ANTS-1309: spec_query — parse a single docs/specs/<id>.md file
    // and return {title, status, kind, invariants[], path}. Token-
    // frugal alternative to a full Read of a spec when the caller
    // only wants the invariant list. MCP-only; no IPC dispatch.
    QJsonDocument cmdSpecQuery(const QJsonObject &req);

    // ANTS-1308: invariant_check — given a `files[]` array (project-
    // relative paths), scan docs/specs/*.md for specs that mention
    // any of those files and return their parsed invariant lists.
    // Shares the spec parser with cmdSpecQuery. MCP-only.
    QJsonDocument cmdInvariantCheck(const QJsonObject &req);

    // ANTS-1299: build_status — record/read the most recent build's
    // {exit_code, errors:[], warnings_count} summary at
    // <root>/.audit_cache/build.json. op ∈ {record, read} (default
    // read). MCP-only. See docs/specs/ANTS-1299-build-status-mcp-cached-build.md.
    QJsonDocument cmdBuildStatus(const QJsonObject &req);

    // ANTS-1300: test_results — record/read the most recent ctest run's
    // {passed, failed, skipped, total, failing_tests:[…]} summary at
    // <root>/.audit_cache/tests.json. op ∈ {record, read} (default
    // read); op=read also accepts detail=<name> to return one
    // failing test's full excerpt. MCP-only.
    QJsonDocument cmdTestResults(const QJsonObject &req);

    // ANTS-1112 — the `indie_review_*` MCP tools. All resolve the
    // active project via the focused TerminalWidget's shellCwd
    // (matches git_state / subsystem / last_audit_summary). Pure
    // delegation to IndieReviewEngine. See docs/specs/ANTS-1112-fold-indie-review-orchestration-into.md.
    QJsonDocument cmdIndieReviewPartition(const QJsonObject &req);
    QJsonDocument cmdIndieReviewCorroborate(const QJsonObject &req);
    // ANTS-4814 — drive corroboration against a synthetic caller_cwd without
    // a MainWindow. m_main only supplies the focused-tab fallback, so the
    // pass itself is independent of it. See
    // tests/features/indie_review_shared_symbol/spec.md.
    QJsonDocument cmdIndieReviewCorroborateForTest(const QJsonObject &req);
    QJsonDocument corroborateWithRoot(const QJsonObject &req,
                                      const QString &root);

    // ANTS-1352 — server-side dispatch orchestrator. Fires N parallel
    // HTTP POSTs to Config::aiEndpoint, saves each response under
    // reports_dir. See docs/specs/ANTS-1352-indie-review-dispatch-mcp-verb.md. ANTS-5024 — `root` is resolved
    // by the caller on the GUI thread; this runs on a worker the GUI thread
    // joins, so it must not marshal to the GUI thread.
    QJsonDocument cmdIndieReviewDispatch(const QJsonObject &req,
                                         const QString &root);

    // ANTS-1289 — verify_changes. Drives the project's build → tests →
    // lint gates and returns structured pass/fail. Pure delegation to
    // VerifyEngine. See docs/specs/ANTS-1289-verify-changes-mcp-tool.md.
    QJsonDocument cmdVerifyChanges(const QJsonObject &req);

    // ANTS-1284 — token_usage. Reads ClaudeIntegration's
    // TokenUsageEngine::Tracker and returns the per-tool dispatch
    // report. See docs/specs/ANTS-1284-token-usage-mcp-telemetry-tool.md.
    //
    // ANTS-1422 pull 3 — `explicitCi` is the canonical path. The
    // MCP lambda in mainwindow.cpp passes the captured
    // `m_claudeIntegration` directly. The pull-1/2 fallback through
    // `m_main->claudeIntegration()` was deleted: it returned null
    // on a live build (no static-analysis explanation, bug class
    // unreproducible after the bypass), and the only call site
    // (the lambda) always supplies `explicitCi`.
    QJsonDocument cmdTokenUsage(const QJsonObject &req,
                                ClaudeIntegration *ci);

    // ANTS-1319 — the `cold_eyes_*` MCP tools. Pure delegation to
    // ColdEyesEngine. See docs/specs/ANTS-1319-cold-eyes-mcp-fold.md.
    QJsonDocument cmdColdEyesPartition(const QJsonObject &req);
    QJsonDocument cmdColdEyesBrief(const QJsonObject &req);

    // ANTS-1283 — session_memory KV. Per-cwd key-value persistence to
    // ~/.cache/ants-terminal/mcp-state/<cwd-hash>.json. Pure
    // delegation to SessionMemoryEngine::execute. See
    // docs/specs/ANTS-1283-session-memory-mcp-key-value.md.
    QJsonDocument cmdSessionMemory(const QJsonObject &req);

    // ANTS-1430 — project_layout read verb. Scan-if-stale wrapper
    // over ProjectLayoutEngine + SessionMemoryEngine (well-known
    // key `project_layout`). Required contract; gateErrorEnvelope
    // on caller_cwd mismatch. See docs/specs/ANTS-1430-session-memory-project-layout-scan.md.
    QJsonDocument cmdProjectLayout(const QJsonObject &req);

    // ANTS-1424 — roadmap_log. Append a new bullet to ROADMAP.md.
    // Mutates project state (counter + markdown). Required contract
    // gates absent caller_cwd; PathValidation anchors paths to the
    // caller's project root. See docs/specs/ANTS-1424-roadmap-log-mcp-write-verb.md.
    //
    // ANTS-1428 — adapter mode adds `op:"flip"` for GFM-format
    // roadmaps; cmdRoadmapLog routes to cmdRoadmapLogFlip on that
    // value. Default `op:"append"` preserves ANTS-1424 behaviour
    // byte-for-byte. See docs/specs/ANTS-1428-adapter-mode-non-ants-roadmap.md § Tier 2.
    QJsonDocument cmdRoadmapLog(const QJsonObject &req);
    // ANTS-5359 — cmdRoadmapLog's op dispatch. cmdRoadmapLog holds the write
    // lock, calls this, and adds the reply-wide advisories every op shares.
    QJsonDocument cmdRoadmapLogDispatch(const QJsonObject &req);

    // ANTS-3855 — roadmap_migrate: load one project's markdown roadmap into
    // the roadmap store. The ONLY production entry point into the migration
    // engine. This handler resolves the caller's root, stamps the clock once
    // and names RoadmapStore::defaultPath(); everything that happens to a
    // store is RoadmapMigrateVerb::run(), which takes the path as a parameter
    // so a test can drive it against a QTemporaryDir instead of the user's
    // real store. See docs/specs/ANTS-3855-roadmap-migrate-verb.md § 2.1.1.
    QJsonDocument cmdRoadmapMigrate(const QJsonObject &req);

    // ANTS-5086 — the roadmap busy guard (ANTS-2132 § 2.10). Process-wide,
    // because each MainWindow owns its own RemoteControl, and cross-process
    // through a per-root lock file, because ants-mcpd writes the same store
    // (ANTS-4932 § 2.7). A root carries one
    // exclusive hold (a migration) or any number of shared holds (writers),
    // never both. tryHoldRoadmapExclusive waits up to `waitMs` for shared
    // holds to be released. Every successful hold is released exactly once.
    static constexpr int kRoadmapMigrationHoldWaitMs = 5000;
    static bool tryHoldRoadmapShared(const QString &root);
    static void releaseRoadmapShared(const QString &root);
    static bool tryHoldRoadmapExclusive(const QString &root, int waitMs);
    static void releaseRoadmapExclusive(const QString &root);
    // The key a writer holds: rcProjectRootFor() of the canonical caller_cwd,
    // or empty when caller_cwd does not resolve (the writer refuses on its own).
    static QString roadmapWriterRoot(const QString &callerCwd);
    // The refusal both sides return: code roadmap_busy, retry_after_ms.
    static QJsonObject roadmapBusyRefusal(const QString &verb);
    // Scoped shared hold for a writer. held() false means refuse.
    class RoadmapWriteHold {
    public:
        explicit RoadmapWriteHold(const QString &callerCwd);
        ~RoadmapWriteHold();
        RoadmapWriteHold(const RoadmapWriteHold &) = delete;
        RoadmapWriteHold &operator=(const RoadmapWriteHold &) = delete;
        bool held() const { return m_held; }
    private:
        QString m_root;
        bool m_held = false;
    };
    // ANTS-5420 — a writer's turn on its root: one roadmap_log call at a
    // time, in this process and across processes. Waits up to `waitMs` for
    // the writer ahead; held() false means refuse roadmap_busy.
    static constexpr int kRoadmapWriterTurnWaitMs = 5000;
    class RoadmapWriterTurn {
    public:
        explicit RoadmapWriterTurn(const QString &callerCwd,
                                   int waitMs = kRoadmapWriterTurnWaitMs);
        ~RoadmapWriterTurn();
        RoadmapWriterTurn(const RoadmapWriterTurn &) = delete;
        RoadmapWriterTurn &operator=(const RoadmapWriterTurn &) = delete;
        bool held() const { return m_held; }
    private:
        int  m_fd   = -1;
        bool m_held = true;
    };

    // ANTS-4622 — the cross-session mailbox (ops send / inbox / ack).
    QJsonDocument cmdSessionMessage(const QJsonObject &req);
    // ANTS-4908 — Colony's work queue (src/remotecontrol_colony.cpp).
    QJsonDocument cmdColony(const QJsonObject &req);
    // ANTS-4909 — opens a worker's tab (src/remotecontrol_terminal.cpp). GUI
    // thread only.
    QJsonDocument cmdColonySpawn(const QJsonObject &req);
    // ANTS-6310 — know_how: the machine-global store of how-to facts.
    QJsonDocument cmdKnowHow(const QJsonObject &req);

    // ANTS-5299 — run_trace: a review run records its trace-index row
    // (ops start / finish / get). Seam: src/runtraceverb.h.
    QJsonDocument cmdRunTrace(const QJsonObject &req);

    // ANTS-5515 — dependency_inventory: what the project pins, read offline.
    // Seam: src/dependencyinventory.h.
    QJsonDocument cmdDependencyInventory(const QJsonObject &req);

    // ANTS-6399 — ci_report: a project's GitHub Actions run history, read
    // through gh and analysed. Seams: src/cihistory.h, src/cireport.h,
    // src/ciworkflows.h. Handler: src/remotecontrol_ci.cpp.
    QJsonDocument cmdCiReport(const QJsonObject &req);

    // ANTS-5347 — github_file: one file of a GitHub repository at a tag, branch
    // or commit, through gh. Seam: src/githubfile.h.
    QJsonDocument cmdGithubFile(const QJsonObject &req);

    // ANTS-5510 — version_check: lockstep against .claude/bump.json. Seam:
    // src/versioncheck.h.
    QJsonDocument cmdVersionCheck(const QJsonObject &req);
    // ANTS-1108 — version_bump: changes that version in every listed file or in
    // none. Same seam.
    QJsonDocument cmdVersionBump(const QJsonObject &req);

    // ANTS-5502 — quotation_check: many quotations checked in one call.
    // Seam: src/quotationcheckverb.h.
    QJsonDocument cmdQuotationCheck(const QJsonObject &req);

    // ANTS-5698 — session_cost: a session's context rent from its transcript.
    // Seam: src/sessioncostverb.h.
    QJsonDocument cmdSessionCost(const QJsonObject &req);
    // ANTS-4746 — session_returns: the helper-agent returns in a session's
    // transcript.
    QJsonDocument cmdSessionReturns(const QJsonObject &req);

    // ANTS-5787 — function_sizes: the longest functions in given paths.
    // Seam: src/functionsizes.h. Handler TU: remotecontrol_readability.cpp.
    QJsonDocument cmdFunctionSizes(const QJsonObject &req);

    // ANTS-5602 — source_scrapes: the tests that read a file as text.
    // Seam: src/sourcescrapes.h. Handler TU: remotecontrol_readability.cpp.
    QJsonDocument cmdSourceScrapes(const QJsonObject &req);

    // ANTS-5786 — comment_claims: comments whose claims can be checked.
    // Seam: src/commentclaims.h. Handler TU: remotecontrol_readability.cpp.
    QJsonDocument cmdCommentClaims(const QJsonObject &req);

    // ANTS-5785 — duplicate_blocks: code written out more than once.
    // Seam: src/duplicateblocks.h. Handler TU: remotecontrol_readability.cpp.
    QJsonDocument cmdDuplicateBlocks(const QJsonObject &req);

    // ANTS-1548 — changelog_log: token-frugal Keep-a-Changelog writer.
    // op:"add" renders a bullet under a category in `## [Unreleased]`;
    // op:"add_from_roadmap" reuses a ROADMAP bullet's prose verbatim by
    // id. caller_cwd-required (write op); atomic via QSaveFile.
    // Contract: tests/features/changelog_log_writer/spec.md.
    QJsonDocument cmdChangelogLog(const QJsonObject &req);

    // ANTS-3533 — changelog_query: read-only structured reader over
    // CHANGELOG.md (mirror of cmdRoadmapQuery). Modes entries /
    // version_index / headline_only; version/category/query/id/ids
    // filters; mtime+TTL parse cache. See docs/specs/ANTS-3533-changelog-query-read-verb-mirror.md.
    QJsonDocument cmdChangelogQuery(const QJsonObject &req);

    // ANTS-2044 — op:"add_batch": N entries, one read + one atomic
    // QSaveFile commit (parity with roadmap_log op:append_batch). Each
    // entry resolves by auto-detected mode — `summary` → add,
    // `id`-only → add_from_roadmap; per-entry failures land in
    // skipped[] while the rest apply. m_main-independent.
    QJsonDocument cmdChangelogLogAddBatch(const QJsonObject &req);

    // ANTS-5208 — drop the roadmap, section and changelog parse caches and
    // this thread's roadmap parse memo. Call it on the thread that serves
    // roadmap_query and changelog_query, once no call is queued there; the
    // next query refills them.
    void releaseIdleCaches();
    // ANTS-5208 — test-only: whether the bullets cache holds a parse.
    bool roadmapCacheHeldForTest() const { return !m_roadmapCachePath.isEmpty(); }
    bool changelogCacheHeldForTest() const { return !m_changelogCachePath.isEmpty(); }
    bool coldEyesCacheHeldForTest() const { return !m_coldEyesCachePath.isEmpty(); }

    // ANTS-1346 test-only inspectors for the section-cache LRU.
    int sectionCacheSizeForTest() const {
        return m_roadmapSectionCache.size();
    }
    QStringList sectionLruForTest() const {
        return QStringList(m_roadmapSectionLru.cbegin(),
                           m_roadmapSectionLru.cend());
    }
    // ANTS-5094 — one cached section's bullets, as stored.
    QJsonArray sectionCacheEntryForTest(const QString &slug) const {
        return m_roadmapSectionCache.value(slug);
    }

    // ANTS-1359 — test-only entry point + cache inspectors. Bypasses
    // the MainWindow / RcGate path so tests can drive cmdVerifyChanges
    // against a synthetic project root inside a QTemporaryDir without
    // standing up a real MainWindow. See docs/specs/ANTS-1359-verify-changes-session-build-cache.md § 3.
    QJsonDocument cmdVerifyChangesWithRoot(const QString &root,
                                           const QJsonObject &req);
    int verifyCacheSizeForTest() const { return m_verifyCache.size(); }
    QStringList verifyCacheLruForTest() const {
        return QStringList(m_verifyCacheLru.cbegin(),
                           m_verifyCacheLru.cend());
    }
    void putVerifyCacheForTest(const QString &key,
                               const QJsonObject &response);
    QJsonObject tryGetVerifyCacheForTest(const QString &key) const;
    void clearVerifyCacheForTest() {
        m_verifyCache.clear();
        m_verifyCacheLru.clear();
    }
    // Makes every entry `ms` older, so a test reaches the TTL without waiting.
    void ageVerifyCacheForTest(qint64 ms) {
        for (auto &e : m_verifyCache) e.stampMs -= ms;
    }
    bool verifyInFlightForTest() const { return m_verifyInFlight; }
    void setVerifyInFlightForTest(bool v) { m_verifyInFlight = v; }
    // Lowers verify_changes' timeout floor, so a timeout test need not wait
    // out the real one.
    void setVerifyTimeoutFloorForTest(int sec) { m_verifyTimeoutFloorSec = sec; }
    // Above 0, replaces workspace_search's wall budget, so a hang test need
    // not wait out the 1 s floor.
    static inline int s_searchBudgetMsForTest = 0;
    // How long one second of mutation_probe's transport budget lasts; a test
    // shortens it to use short builds.
    static inline int s_probeBudgetSecondMsForTest = 1000;

    // ANTS-1433 — test-only seam for the two-stage QSaveFile commit in
    // cmdRoadmapLog. setForceCounterCommitFailForTest(true) forces the
    // .roadmap-counter commit to fail so the ROADMAP.md rollback path
    // can be asserted; cmdRoadmapLogAppendForTest drives the append
    // path against a synthetic caller_cwd without a MainWindow. See
    // tests/features/mcp_roadmap_log_atomicity/spec.md.
    static void setForceCounterCommitFailForTest(bool on);
    QJsonDocument cmdRoadmapLogAppendForTest(const QJsonObject &req);
    // ANTS-4884 — the READ-side counterpart. roadmapBullets() is private and
    // roadmap_query had no seam, so which backend served a read could only be
    // observed from a live session. See
    // tests/features/roadmap_subdir_dispatch/spec.md.
    QJsonDocument cmdRoadmapQueryForTest(const QJsonObject &req);
    // ANTS-1962 / ANTS-1963 — test-only QSaveFile commit-failure seams,
    // mirroring setForceCounterCommitFailForTest. Force the atomic write
    // in cmdFeedbackLog / cmdSpecLog to fail so the atomicity tests can
    // assert the original file is left byte-for-byte untouched. See
    // tests/features/mcp_feedback_log/spec.md + mcp_spec_log/spec.md.
    static void setForceFeedbackWriteFailForTest(bool on);
    // Stops the ancestor search for a feedback corpus at `dir`; empty resets.
    static void setFeedbackWalkCeilingForTest(const QString &dir);
    static void setForceSpecWriteFailForTest(bool on);
    // ANTS-1717/1793 — drive the flip/annotate path (note append +
    // status flip) against a synthetic caller_cwd without a MainWindow.
    // Flip is m_main-independent. See
    // tests/features/roadmap_log_annotate/spec.md.
    QJsonDocument cmdRoadmapLogFlipForTest(const QJsonObject &req);
    // ANTS-3406 — drive the amend_body path (exact single-line body
    // patch) against a synthetic caller_cwd without a MainWindow.
    // m_main-independent. See tests/features/roadmap_log_amend_body/spec.md.
    QJsonDocument cmdRoadmapLogAmendBodyForTest(const QJsonObject &req);
    QJsonDocument cmdRoadmapLogAmendHeadlineForTest(const QJsonObject &req);
    // ANTS-4808 — op:"set_body", same seam as the two above.
    QJsonDocument cmdRoadmapLogSetBodyForTest(const QJsonObject &req);
    // ANTS-4667 — op:"amend_field": store-only, so the seam is the
    // section ops' shape (no MainWindow, no counter).
    QJsonDocument cmdRoadmapLogAmendFieldForTest(const QJsonObject &req);
    // ANTS-1690 — drive the batch-flip path against a synthetic
    // caller_cwd without a MainWindow. See
    // tests/features/roadmap_log_flip_batch/spec.md.
    QJsonDocument cmdRoadmapLogFlipBatchForTest(const QJsonObject &req);
    // ANTS-1878 — drive the create_section path against a synthetic
    // caller_cwd without a MainWindow. m_main-independent.
    QJsonDocument cmdRoadmapLogCreateSectionForTest(const QJsonObject &req);
    // ANTS-1879 — drive the append_batch path against a synthetic
    // caller_cwd without a MainWindow. m_main-independent (counter +
    // markdown only).
    QJsonDocument cmdRoadmapLogAppendBatchForTest(const QJsonObject &req);
    // ANTS-1691 — drive the bundle_row path against a synthetic
    // caller_cwd without a MainWindow. m_main-independent (filesystem
    // only). See tests/features/roadmap_log_bundle_row/spec.md.
    QJsonDocument cmdRoadmapLogBundleRowForTest(const QJsonObject &req);
    // ANTS-4070 — drive rotate_minor / retitle_section against a synthetic
    // caller_cwd without a MainWindow. Store-only ops, so m_main-independent.
    // See tests/features/roadmap_rotate_minor/spec.md.
    QJsonDocument cmdRoadmapLogRotateMinorForTest(const QJsonObject &req);
    QJsonDocument cmdRoadmapLogRetitleSectionForTest(const QJsonObject &req);
    // ANTS-4949 — drive set_intro / set_preamble without a MainWindow.
    QJsonDocument cmdRoadmapLogSetIntroForTest(const QJsonObject &req, bool preamble);
    QJsonDocument cmdRoadmapLogDeleteSectionForTest(const QJsonObject &req);
    QJsonDocument cmdRoadmapLogMoveSectionForTest(const QJsonObject &req);
    // ANTS-4501 § 2.3 — drive the git backfill against a synthetic caller_cwd
    // without a MainWindow. See docs/specs/ANTS-4501-roadmap-report.md.
    QJsonDocument cmdRoadmapLogBackfillDatesForTest(const QJsonObject &req);
    // ANTS-4585 phase 2 — drive the trailer repair against a synthetic
    // caller_cwd. See tests/features/roadmap_repair_trailers/spec.md.
    QJsonDocument cmdRoadmapLogRepairTrailersForTest(const QJsonObject &req);

    // ANTS-4614 — render: publish the store to ROADMAP.md with no semantic
    // change, so a migration's normalisation can be landed on demand instead
    // of waiting for the next unrelated write. Store-only, m_main-independent.
    // See tests/features/roadmap_write_half/spec.md.
    QJsonDocument cmdRoadmapLogRenderForTest(const QJsonObject &req);

    // ANTS-4491 — store-only and m_main-independent, so the seam is the
    // section ops' shape. See tests/features/roadmap_convert/spec.md.
    QJsonDocument cmdRoadmapLogConvertForTest(const QJsonObject &req);
    // ANTS-3822 § 2.3.2 — lower the history cap this instance opens its store
    // with, so a test can reach the cap without 250 MiB of real history. Must be
    // called BEFORE the first verb, since the store is opened lazily and cached.
    // See tests/features/roadmap_write_history/spec.md.
    // Defined in remotecontrol_roadmap_shared.cpp, not inline: it discards the
    // cached store, and ~unique_ptr<RoadmapStore> needs the complete type, which
    // this header does not have (see m_roadmapStore's comment).
    void setRoadmapHistoryCapForTest(qint64 bytes);
    // ANTS-5141 — open the cached store on the calling thread, and say whether
    // one is still cached, so a test can see it released when that thread
    // finishes. See tests/features/mcp_async_dispatch/spec.md.
    bool openRoadmapStoreForTest();
    bool roadmapStoreHeldForTest() const { return m_roadmapStore != nullptr; }
    // ANTS-4416 — record ONE history row and flush it through the real
    // rcdetail::rlFlushHistory(), so a test can drive § 2.3's abort branch
    // without including remotecontrol_internal.h (rc_tu_split INV-5 keeps that
    // header to the RemoteControl sources).
    static bool flushHistoryForTest(RoadmapStore &store, const QString &changedAt,
                                    qint64 itemPk, const QString &field,
                                    const QString &oldValue,
                                    const QString &newValue, QString *error);

    // ANTS-5093 — once a reply is written, abort the connection if the peer
    // stops draining it for `idleMs`. Every bytesWritten restarts the timer,
    // so a slow reader that keeps reading is never cut; a peer that never
    // reads no longer pins the socket and its write buffer. Public and static
    // so tests/features/rc_reply_drain_guard can drive it on a bare socket.
    static void armReplyDrainGuard(QLocalSocket *socket, int idleMs);
    static constexpr int kReplyDrainIdleMs = 30'000;

private:
    // Not a slot: LocalSocketHub calls it through a lambda. As a slot, the
    // moc in ants_mcpcore_lib would name it, and it is defined GUI-side with
    // the rest of the --remote socket (ANTS-4932 § 2.2).
    void onNewConnection();
    // One readyRead on a --remote connection: buffer, and once a whole line
    // is in, parse it and reply, inline or through the dispatch worker.
    // `buf` is the connection's own buffer, owned by its readyRead lambda.
    void handleSocketLine(QLocalSocket *socket, QTimer *idleTimer, QByteArray &buf);
    // ANTS-6886 — the terminal get_text, recent_errors and last_selection
    // read: the tab at `tab` (woken if suspended), else caller_cwd's tab, else
    // the focused one (ANTS-1392). Null when there is none, with the
    // no_window refusal (ANTS-6945) in *refusal. `tabVal` is already known to
    // be a whole number or absent. GUI thread only: all three are TabSpecific.
    TerminalWidget *terminalForRequest(const QJsonObject &req, const QJsonValue &tabVal,
                                       const char *verb, QJsonDocument *refusal);

    // ANTS-3661 — see setMcpVerbVocabularyProvider.
    std::function<QStringList()> m_mcpVerbVocabularyProvider;
    // ANTS-5506 — see setMcpVerbArgsProvider.
    std::function<QHash<QString, QSet<QString>>()> m_mcpVerbArgsProvider;
    // ANTS-2132 § 2.7 — see setDispatchWorkerPoster.
    std::function<bool(std::function<void()>)> m_dispatchWorkerPoster;

    QJsonDocument dispatch(const QJsonObject &req);
    // ANTS-1428 — adapter-mode write path for GFM-format roadmaps.
    // Dispatched from cmdRoadmapLogDispatch when req["op"] == "flip". See
    // docs/specs/ANTS-1428-adapter-mode-non-ants-roadmap.md § Tier 2.
    QJsonDocument cmdRoadmapLogFlip(const QJsonObject &req);
    // ANTS-4667 — op:"amend_field": write one trailer column of one item.
    QJsonDocument cmdRoadmapLogAmendField(const QJsonObject &req);
    // ANTS-4669 — op:"amend_batch": amend_body's edit on N items, one commit.
    QJsonDocument cmdRoadmapLogAmendBatch(const QJsonObject &req);
    // ANTS-5760 — op:"replace_text": one literal string replaced in every
    // stored body in scope, one commit.
    QJsonDocument cmdRoadmapLogReplaceText(const QJsonObject &req);
    // ANTS-5385 — op:"amend_field_batch": N column changes, one commit.
    QJsonDocument cmdRoadmapLogAmendFieldBatch(const QJsonObject &req);
    // ANTS-4948 — amend_field's field:"section": moves items to another section.
    QJsonDocument cmdRoadmapLogAmendSection(const QJsonObject &req);
    // ANTS-3406 — amend_body: patch a bullet's continuation body prose
    // in place (exact single-line old_text→new_text). Dispatched from
    // cmdRoadmapLogDispatch when req["op"] == "amend_body". Standalone (not
    // threaded into cmdRoadmapLogFlip); reuses the shared walk/scrub
    // helpers. See tests/features/roadmap_log_amend_body/spec.md.
    // ANTS-4372 — `headlineMode` retargets the same locate / format-gate /
    // write machinery at the bullet's HEADLINE line instead of its body span.
    // A shared parameter rather than a sibling handler: the locate (id >
    // anchor > headline), the fenced-block refusal, the pass-headings gate,
    // the unique-match guard and the atomic write are identical, and a second
    // copy of ~400 lines is how the two drift.
    // ANTS-4808 — `setBodyMode` is op:"set_body": the same locate, store
    // write, trailer re-derivation and history row, with the match step
    // removed. A third mode for the reason the second is a mode.
    QJsonDocument cmdRoadmapLogAmendBody(const QJsonObject &req,
                                         bool headlineMode = false,
                                         bool setBodyMode  = false);
    // ANTS-1690 — batch flip: flip N bullets to one to_status in a
    // single read + single QSaveFile commit. Dispatched from
    // cmdRoadmapLogDispatch when req["op"] == "flip_batch".
    QJsonDocument cmdRoadmapLogFlipBatch(const QJsonObject &req);
    // ANTS-1433 — append path, split out of cmdRoadmapLog so the
    // mcp_roadmap_log_atomicity test can drive it without the m_main
    // guard. cmdRoadmapLogDispatch routes op:"append" here.
    // ANTS-5379 — `replaceNarrationAt` >= 0 files the item AT that position of
    // the section and removes the narration element there in the same write:
    // op:"promote_element", which has checked the element is narration.
    QJsonDocument cmdRoadmapLogAppend(const QJsonObject &req,
                                      int replaceNarrationAt = -1);
    // ANTS-5379 — list_elements, amend_element, delete_element and
    // promote_element: a section's narration and table elements. Store-only.
    QJsonDocument cmdRoadmapLogElement(const QJsonObject &req);
    // ANTS-1878 — create_section: splice a new ## / ### heading after
    // an existing section. No counter touch; single atomic write.
    QJsonDocument cmdRoadmapLogCreateSection(const QJsonObject &req);
    // ANTS-1879 — append_batch: append N bullets to one section in a
    // single read + single atomic commit. Mirrors flip_batch's
    // partial-apply contract (ok:true even when all-skipped); shared
    // bullet-formatting helper extracted from cmdRoadmapLogAppend.
    QJsonDocument cmdRoadmapLogAppendBatch(const QJsonObject &req);
    // ANTS-6176 — append_batch's write on a project edited as a file. A
    // member because it formats through formatRoadmapBullet; the store write
    // is a free function beside it.
    QJsonDocument appendBatchToFile(rcdetail::AppendBatchPlan &plan);
    // ANTS-1691 — bundle_row: append a row to the Markdown table under a
    // named section (the "## 📊 Bundle progress" cross-session table),
    // pipe/newline-escaping each cell; find-or-create the table. No
    // counter touch; single atomic write.
    QJsonDocument cmdRoadmapLogBundleRow(const QJsonObject &req);
    // ANTS-4070 — rotate_minor: move a closed minor's sections (and their
    // descendants) to docs/roadmap/<M>.<N>.md, re-slugging them the way the
    // importer will. retitle_section: change a section's heading, recomputing
    // its slug. Both are store-only — they refuse op_unsupported on a project
    // the migration has not taken over. See
    // docs/specs/ANTS-4070-rotation-and-section-title.md.
    QJsonDocument cmdRoadmapLogRotateMinor(const QJsonObject &req);
    // ANTS-6737 — a closed unversioned ## section → docs/roadmap/unversioned.md.
    QJsonDocument cmdRoadmapLogArchiveSection(const QJsonObject &req);
    QJsonDocument cmdRoadmapLogRetitleSection(const QJsonObject &req);
    // ANTS-4949 / ANTS-4968 — set_intro replaces a section's intro prose;
    // set_preamble replaces the live file's root intro, which holds the
    // roadmap's title. One handler, store-only.
    QJsonDocument cmdRoadmapLogSetIntro(const QJsonObject &req, bool preamble);
    // ANTS-5615 — set_legend changes the status legend's wording, which the
    // project holds as one JSON object and the render owns. Store-only.
    QJsonDocument cmdRoadmapLogSetLegend(const QJsonObject &req);
    // ANTS-4958 — delete_section removes an emptied section; move_section
    // moves a section and its subsections. Store-only; the store owns the
    // roadmap's structure (user decision 2026-09-19).
    QJsonDocument cmdRoadmapLogDeleteSection(const QJsonObject &req);
    QJsonDocument cmdRoadmapLogMoveSection(const QJsonObject &req);
    // ANTS-4079 § 2.2 — link / unlink: write or remove authored relationship
    // rows. Store-only. See docs/specs/ANTS-4079-item-links.md.
    QJsonDocument cmdRoadmapLogLink(const QJsonObject &req);
    // ANTS-4501 § 2.3 — backfill_dates: walk this project's git history over
    // its roadmap files and fill `created` / `shipped` for the rows that
    // predate § 2.2's forward stamping. One-off and opt-in; never a side
    // effect of a read, because INV-10 forbids the report from writing at all.
    // Store-only, like the two above: `project_not_registered` on a project the
    // migration has not taken over. See docs/specs/ANTS-4501-roadmap-report.md.
    QJsonDocument cmdRoadmapLogBackfillDates(const QJsonObject &req);
    // ANTS-5315 step 4 — place_by_release: file each shipped item under the
    // release its CHANGELOG citation or git tag names. Store-only, and applies
    // only a plan from its own dry run.
    // See docs/specs/ANTS-5315-release-sections-migration.md.
    QJsonDocument cmdRoadmapLogPlaceByRelease(const QJsonObject &req);
    // ANTS-4585 phase 2 — repair_trailers: re-parse each item's surviving
    // prose and extend the trailer columns migration cut short. Guarded by
    // strict prefix, so it can only ever lengthen a value with more of the
    // author's own adjacent text. Store-only, like the ops above.
    // See tests/features/roadmap_repair_trailers/spec.md.
    QJsonDocument cmdRoadmapLogRepairTrailers(const QJsonObject &req);

    // ANTS-4614 — render: the shared write sequence with a mutate that does
    // nothing, so the canonical file can be published without inventing a
    // semantic write to trigger it. Body in remotecontrol_roadmap_publish.cpp.
    QJsonDocument cmdRoadmapLogRender(const QJsonObject &req);

    // ANTS-4491 § 4.3 — op:"convert": re-import a github-task-list roadmap and
    // republish it as canonical ants-v1, with the source_format flip and the
    // file rewrite inside one commitAndRender() sequence. It resolves its
    // project by ROOT rather than through roadmapSectionOpTarget(), because
    // that resolver serves only ants-v1 and would refuse the one input this op
    // takes. See docs/specs/ANTS-4491-dialect-convert.md and
    // tests/features/roadmap_convert/spec.md.
    QJsonDocument cmdRoadmapLogConvert(const QJsonObject &req);
    // ANTS-1879 INV-10 — shared bullet-formatting helper extracted from
    // cmdRoadmapLogAppend so cmdRoadmapLogAppendBatch
    // can format each bullet through the same code path. scrubbedNames
    // is an out-param fed by rcScrubLeakedToolXml.
    QString formatRoadmapBullet(const QJsonObject &bulletReq,
                                const QString    &idStr,
                                const QString    &statusEmoji,
                                QStringList      &scrubbedNames,
                                int              *unnamedRemovals = nullptr,
                                // ANTS-4938 — the TEXT of each unnamed
                                // removal, so the warning can say what went.
                                QStringList      *removedFragments = nullptr);
    QJsonDocument cmdLs();
    QJsonDocument cmdSendText(const QJsonObject &req);
    QJsonDocument cmdNewTab(const QJsonObject &req);
    QJsonDocument cmdSelectWindow(const QJsonObject &req);
    QJsonDocument cmdSetTitle(const QJsonObject &req);
    QJsonDocument cmdLaunch(const QJsonObject &req);

    // ANTS-3793 § 2.1 — the owner wrapper. Returns the records for
    // `projectRoot`: from the store when that project is migrated, from
    // `markdown` when it is not. The three-outcome branch, the process-owned
    // RoadmapStore and § 2.2's stat-and-open all live here, once, rather than
    // at each read site.
    //
    // `*why` is written on EVERY path, success included, and a caller must
    // branch on it before trusting the result: a refusal returns an empty
    // vector, which is otherwise indistinguishable from a roadmap with no
    // bullets. rcRoadmapSourceRefused() maps it to the refusal envelope.
    //
    // An EMPTY `projectRoot` takes the markdown path with `*why == None`. That
    // is § 2.2 rule 1 one step earlier, not a silent fallback: the seam refuses
    // a root it cannot resolve, so a caller that could not name a project must
    // not reach it. Every roadmap verb resolves one from `caller_cwd`; the
    // focused-tab back-compat path has none.
    //
    // ANTS-3863 — `text` is a provider rather than the text: the dispatch reads
    // only the detector's window through it, and full() is reached ONLY on the
    // unmigrated fall-through below, which is the one case that was always
    // going to need the whole file.
    QVector<RoadmapParse::BulletRecord>
    roadmapBullets(const QString &projectRoot, RoadmapSource::RoadmapText &text,
                   bool includeArchive, RoadmapSource::ReadError *why,
                   QString *error,
                   const QSet<QString> *onlySlugs = nullptr) const;  // ANTS-7349 — store only

    // ANTS-6164 — one roadmap_query call; defined beside cmdRoadmapQuery.
    struct RoadmapQueryCall;

    // ANTS-3793 § 2.2 — the dispatch alone: true iff the store serves this
    // project, with NO records materialised. One site needs it, and needs it in
    // this shape. roadmap_query's `section=` path slices the section's text and
    // parses the slice; a store holds records and not lines, so that path has
    // to know which backend answers BEFORE it decides how to read — and
    // answering by calling roadmapBullets() would read the whole project, which
    // is exactly what ANTS-1287 INV-9 keeps section mode away from.
    bool roadmapStoreServes(const QString &projectRoot,
                            RoadmapSource::RoadmapText &text,
                            RoadmapSource::ReadError *why,
                            QString *error) const;

    // ANTS-3809 § 2.1 — the write-side companion to roadmapBullets(). Hands
    // back the process-owned store rather than records, because the eight
    // roadmap_log ops mutate rows and then let RoadmapWrite::commitAndRender()
    // re-render the file.
    //
    // It is storeFor() plus migratedProject() and nothing else — the same two
    // calls the read seam makes, the same three outcomes, the same
    // Access::Interactive connection. A second dispatch rule here would be a
    // second answer to "is this project migrated", and the read and write
    // halves of one verb call must not be able to disagree.
    //
    // nullopt with `*why == None` means NOT migrated: splice markdown exactly
    // as today. nullopt with `*why != None` is a refusal and never a fallback.
    struct RoadmapWriteTarget {
        RoadmapStore *store = nullptr;
        qint64 projectId = 0;
    };
    std::optional<RoadmapWriteTarget>
    roadmapWriteTarget(const QString &projectRoot,
                       RoadmapSource::RoadmapText &text,
                       RoadmapSource::ReadError *why, QString *error) const;
    // ANTS-7400 — roadmapWriteTarget() for a write op: a read that refused
    // sets `*refusal` to the envelope to return, and leaves it null
    // otherwise. The QString form reads `markdown` from memory (ANTS-3863).
    std::optional<RoadmapWriteTarget>
    writeTargetOrRefusal(const QString &projectRoot, RoadmapSource::RoadmapText &text,
                         QJsonDocument *refusal) const;
    std::optional<RoadmapWriteTarget>
    writeTargetOrRefusal(const QString &projectRoot, const QString &markdown,
                         QJsonDocument *refusal) const;
    // ANTS-7400 — the highest `prefix` id taken anywhere a markdown-path
    // allocation must clear, so a stale .roadmap-counter cannot reissue one:
    // `bullets` (ANTS-2179), the committed corpus beside `counterPath`
    // (ANTS-3450) and the store's allocation floor for `projectRoot`
    // (ANTS-4493, ANTS-5639). op:"append" and op:"append_batch" both take it.
    // nullopt, with `error` set, when a registered project's floor cannot be
    // read (ANTS-5868).
    std::optional<qint64> rlTakenIdFloor(const QVector<RoadmapParse::BulletRecord> &bullets,
                                         const QString &prefix, const QString &counterPath,
                                         const QString &projectRoot, QString *error) const;

    // ANTS-7077 — cmdRoadmapLogFlip's three paths, one per way the roadmap is
    // served. RlFlipCall carries the checked arguments; defined beside them.
    struct RlFlipCall;
    QJsonDocument rlFlipPassStore(const RlFlipCall &c,
                                  const RoadmapWriteTarget &target);
    std::optional<QJsonDocument> rlFlipAntsV1Store(const RlFlipCall &c,
                                                   const QStringList &lines);
    QJsonDocument rlFlipMarkdown(const RlFlipCall &c, QStringList lines);

    // ANTS-5638 — roadmap-format.md § 3.5.1's rebuild, run by the allocating
    // ops (op:append, op:append_batch) just before roadmapWriteTarget(). When
    // the store has no row for the project's root
    // (deregistered rows count as rows), `roadmapPath` carries the
    // generated-file notice, and it classifies ants-v1 on evidence, the store
    // is rebuilt from the files through RoadmapMigrateVerb::run(), raising the
    // header mark first. A root under the temp dir is never rebuilt: ANTS-4600's
    // rule for roadmap_migrate holds here too.
    //
    // ANTS-6997 — a dry run passes `preview`. The live store is then only
    // dry-run migrated, for its refusals; the rebuild goes into a throwaway
    // store that `preview` holds, so the caller previews the store path the
    // real call takes.
    //
    // nullopt: nothing was rebuilt. Otherwise ok:true carries the reply's
    // `store_rebuilt` object, and ok:false is a refusal to return as is.
    struct RoadmapRebuildPreview {
        std::shared_ptr<QTemporaryDir> dir;   // declared first: outlives `store`
        std::shared_ptr<RoadmapStore> store;
        qint64 projectId = 0;
    };
    std::optional<QJsonObject> roadmapRebuildIfAbsent(const QString &callerCanonical,
                                                      const QString &roadmapPath,
                                                      RoadmapRebuildPreview *preview = nullptr);

    // ANTS-4070 — the prologue rotate_minor and retitle_section share:
    // canonicalise caller_cwd, find the live roadmap, read it, resolve the
    // store. Returns nullopt with *refusal set on every failure — including
    // `op_unsupported` on a project the migration has NOT taken over, which is
    // the one outcome the seam cannot express: it returns nullopt with
    // ReadError::None and the existing ops fall through to their markdown
    // path. These two have none, so the fall-through would reach nothing.
    std::optional<RoadmapWriteTarget>
    roadmapSectionOpTarget(const QJsonObject &req, QString *projectRoot,
                           QString *roadmapPath, QJsonDocument *refusal) const;
    // ANTS-6247 — what a store-only op returns when roadmapSectionOpTarget()
    // refused. Its `op_unsupported` becomes rcdetail::rlNotStoreServedRefusal's
    // answer, or `store_failed` if the store will not open; any other refusal
    // passes through. `opLead` and `noRowAdvice` are that function's.
    QJsonDocument rlStoreOnlyOpRefusal(const QJsonDocument &refusal,
                                       const QString &projectRoot,
                                       const QString &roadmapPath,
                                       const QString &opLead,
                                       const QString &noRowAdvice) const;

    // § 2.2 rules 1 and 2 (absent → nullptr, no error; present but unopenable
    // → nullptr with *why set), plus the connection caching the p95 budget
    // needs. Both readers above go through it.
    RoadmapStore *roadmapStoreOrNull(RoadmapSource::ReadError *why,
                                     QString *error) const;

    // ANTS-6243 — the guard roadmapBullets(), roadmapStoreServes() and
    // roadmapWriteTarget() share. `*root` gets the root the store keys
    // `projectRoot` on (ANTS-4884), empty only for an empty path, which has no
    // project to ask. Returns the store, or nullptr: no root, no store file,
    // or a refusal to open, which sets *openWhy. Pass a local, never the
    // caller's own `why`, so a dropped out-param cannot turn a refusal into a
    // markdown fall-through (INV-1).
    RoadmapStore *roadmapStoreFor(const QString &projectRoot, QString *root,
                                  RoadmapSource::ReadError *openWhy,
                                  QString *error) const;

    // ANTS-3802 — feedback_query's cross-repo id resolver (compact_resolved,
    // its other caller, was retired by ANTS-4513). ANTS-3793 made it a member: the sibling
    // roadmaps it opens may themselves be migrated, so it reads through
    // roadmapBullets() and therefore needs the owner's store connection.
    // Returns id → {status, resolved_from, shipped_date?}.
    QHash<QString, QJsonObject> rlResolveForeignFeedbackIds(
        const QString &feedbackFilePath,
        const QString &callerRoadmapPath,
        const QSet<QString> &callerPrefixes,
        const QStringList &wantedIds,
        const QSet<QString> &alreadyResolved) const;

    // § 2.2's last rule — ONE long-lived Access::Interactive connection for
    // RoadmapStore::defaultPath(), opened on the first dispatch that finds a
    // store file and never per call: opening SQLite, applying pragmas and
    // warming the page cache is the dominant term in § 4's p95 budget. The
    // MARKER is still resolved per call (inside the seam), so a project
    // migrated mid-session is picked up. Held by unique_ptr to a
    // forward-declared type — ~RemoteControl() is defined in the .cpp, which is
    // where the complete type is.
    mutable std::unique_ptr<RoadmapStore> m_roadmapStore;
    // ANTS-5141 — releases m_roadmapStore when the worker thread that opened
    // it finishes, so the connection closes on its own thread. Empty when the
    // store was opened on the GUI thread.
    mutable QMetaObject::Connection m_roadmapStoreRelease;

    // ANTS-3822 § 2.3.2 — the history cap this instance opens its store with.
    // Production always uses the default; a test lowers it so the cap is
    // reachable at all.
    //
    // Without this the cap can only be set BELOW the verb (RoadmapStore's
    // constructor) while `history_note` is only built ABOVE it (the handler's
    // envelope), so the invariant guarding INV-14's "fails AND reports" could be
    // made neither red nor green — the only honest route being 250 MiB of real
    // history, which ANTS-3756's INV-14 already refuses for its own legs.
    // -1 means "not overridden — use RoadmapStore::kDefaultHistoryCapBytes".
    // A sentinel rather than the constant itself because RoadmapStore is only
    // forward-declared here (see m_roadmapStore's comment above), so its static
    // cannot be named in this header.
    qint64 m_roadmapHistoryCap = -1;

    // Cached parse of `m_main->roadmapPathForRemote()` content. Refreshed
    // on `roadmap-query` when EITHER the mtime advances OR the wall-clock
    // age of the cache exceeds `kRoadmapCacheTtlMs`. INV-10 contract is
    // both bounds ANDed: "≤ 100 ms cache lifetime" plus mtime detection
    // for the rare edit-then-re-edit-within-the-same-tick case.
    // ANTS-1123 indie-review F1 fold-in.
    mutable QString m_roadmapCachePath;
    mutable qint64 m_roadmapCacheMtimeMs = 0;
    mutable qint64 m_roadmapCacheStampMs = 0;  // epoch ms of last refresh
    mutable QJsonArray m_roadmapCacheBullets;
    // ANTS-1646 — duplicate-ID descriptor cache, recomputed every time
    // m_roadmapCacheBullets refills. Emitted on the envelope as
    // `duplicate_ids` only when non-empty so a clean roadmap stays at
    // its existing envelope shape.
    mutable QJsonArray m_roadmapCacheDuplicateIds;
    // ANTS-4402 — which backend answered the last refill, and the two
    // high-water marks that say whether ROADMAP.md holds ids the store has
    // never seen. Cached beside the bullets they describe: the id scan is one
    // regex pass over the roadmap, so it is paid once per mtime change rather
    // than per query, and it is reset in lockstep with m_roadmapCacheBullets
    // (mcp-caches.md — same key, never a second shadowing cache).
    mutable QString m_roadmapCacheSource;
    mutable qint64 m_roadmapCacheFileMaxId = 0;
    mutable qint64 m_roadmapCacheStoreHighWater = 0;
    // ANTS-7349 — the last id scan's answer and what it read. The scan reads
    // every byte of ROADMAP.md, and releaseIdleCaches() empties the cache
    // above after nearly every call, so a refill of an unchanged file reuses
    // this instead. A few bytes, so the idle release keeps it; path-keyed, so
    // it never shadows (mcp-caches.md).
    struct FileMaxIdScan {
        QString path, prefix;
        qint64 mtimeMs = 0, size = -1, maxId = 0;
    };
    mutable FileMaxIdScan m_lastFileMaxIdScan;
    // ANTS-3533 — changelog_query parse cache (mtime+TTL, same shape as
    // the roadmap cache; single-slot + path-keyed so it never shadows
    // across projects — docs/standards/mcp-caches.md). Holds the parsed
    // CHANGELOG plus the roadmap prefix P sniffed once per parse.
    mutable QString m_changelogCachePath;
    mutable qint64 m_changelogCacheMtimeMs = 0;
    mutable qint64 m_changelogCacheStampMs = 0;
    mutable ChangelogQuery::ParseResult m_changelogCache;
    mutable QString m_changelogCachePrefix;
    // ANTS-1922 — test-only soft-cap override for bundles mode (0 =
    // default PaginationEngine::softCapBytes()). Set via
    // setBundleSoftCapOverride; never written on the live path.
    int m_bundleSoftCapOverride = 0;
    // ANTS-5052 — test-only rg stdout ceiling override (0 = default). Set via
    // setRgStdoutCapOverride; never written on the live path.
    qint64 m_rgStdoutCapOverride = 0;
    bool m_searchTimeoutForced = false;   // ANTS-6245, test-only
    int m_gateDriftBudgetOverride = -1;   // ANTS-5096
    // ANTS-1287 — heading index + section-slice bullet cache. Shares
    // (path, mtime, stamp) keys with the bullets cache; cleared on
    // mtime advance or TTL expiry. See docs/specs/ANTS-1287-roadmap-query-indexed-parser-cache.md § 2.3.
    mutable QVector<RoadmapIndex::Section> m_roadmapIndex;
    mutable QHash<QString, QJsonArray>     m_roadmapSectionCache;
    // ANTS-1696 — per-section shape hint for non-bullet sections.
    // When parseBullets returns zero entries for a section but the
    // slice has table / prose content, callers want to know to use
    // Read instead of falling back blindly. Cached alongside the
    // bullets so the helper runs once per slug. Stored value is
    // {shape:"table"|"prose"|"empty", non_bullet_lines:N}; emit-
    // time skips when shape == "empty" (matches INV-3 contract).
    mutable QHash<QString, QJsonObject>    m_roadmapSectionShape;
    // ANTS-1907 — per-section ETag cache. Derived from the section's
    // sliced byte content (SHA-256 prefix) so two sections with
    // identical bodies hash identically and an edit to one section
    // never invalidates another. Lives in lockstep with the section
    // bullets cache: keys cleared together on mtime advance / TTL
    // expiry, LRU evicts the same slugs. Used by both the section=
    // mode (emit + accept section_etag_match for 304 short-circuit)
    // and the section_index mode (emit per-section section_etag so
    // a multi-section caller can ask "did any of these change?").
    mutable QHash<QString, QString>        m_roadmapSectionEtags;
    // ANTS-1346 — MRU-front list bounding the section cache at 64
    // slugs. Hit-path bumps the slug to the front; insert-path evicts
    // the tail when size > kRoadmapSectionCacheCap. Cleared together
    // with the cache on the mtime-stale wipe path.
    mutable QList<QString>                 m_roadmapSectionLru;
    static constexpr int    kRoadmapSectionCacheCap = 64;
    static constexpr qint64 kRoadmapCacheTtlMs = 100;
    // ANTS-1429 — minimum file size (bytes) above which an empty
    // parseBullets result is treated as `unrecognised_format`
    // rather than the legitimate "no work pending" envelope. 1 KB
    // is conservative: a structured stub (intro paragraph +
    // headings) lands ~600 B; real roadmaps clear by ≥ 100×.
    static constexpr qint64 kRoadmapMinParseableSize = 1024;
    // INV-9 / ANTS-1429 / ANTS-1463 — the unrecognised_format refusal of a write
    // that would splice into `markdown` although it parsed to no bullets. Runs
    // before any index is built, so a foreign dialect gets this typed error
    // instead of a misleading bad_section. Empty when the file parsed or is too
    // small to judge. A non-empty `error` replaces the splice wording with the
    // caller op's own.
    static std::optional<QJsonDocument> rlUnrecognisedFormat(const QString &roadmapPath,
                                                              const QString &markdown,
                                                              bool parsedNothing,
                                                              const QString &error = {});

    // ANTS-1319 — mtime-cached partition result (INV-12). Single-entry
    // cache keyed on (path, scope, stamp). TTL = 5 s, picked to cover
    // the typical N-lane parallel dispatch within Phase 2 of /cold-eyes
    // without holding stale state past a doc edit cycle.
    mutable QString m_coldEyesCachePath;
    mutable qint64  m_coldEyesCacheStampMs = 0;
    mutable ColdEyesEngine::Scope m_coldEyesCacheScope = ColdEyesEngine::Scope::Default;
    mutable ColdEyesEngine::PartitionResult m_coldEyesCache;
    static constexpr qint64 kColdEyesCacheTtlMs = 5000;

    // ANTS-1359 — session-scoped verify_changes build-cache. Entries
    // keyed on (projectRoot, git HEAD, git status SHA, trust outcome,
    // autotrust env, canonicalised options) — see docs/specs/ANTS-1359-verify-changes-session-build-cache.md
    // § 2.3. Excludes bad_config / none / verify_untrusted / non-git /
    // not-naturally-completed gates / mid-run snapshot drift per § 2.5.
    struct VerifyChangesCacheEntry {
        qint64       stampMs = 0;
        QString      key;
        QJsonObject  response;
    };
    mutable QHash<QString, VerifyChangesCacheEntry> m_verifyCache;
    mutable QList<QString>                          m_verifyCacheLru;
    mutable bool m_verifyInFlight = false;
    // ANTS-1302 — focused_test re-entrancy gate (mirrors m_verifyInFlight).
    mutable bool m_focusedTestInFlight = false;
    static constexpr int    kVerifyCacheCap   = 8;
    static constexpr qint64 kVerifyCacheTtlMs = 300'000;   // 5 min
    int m_verifyTimeoutFloorSec = 0;   // 0: VerifyOptions' own floors
    QJsonDocument cmdVerifyChangesImpl(const QString &root,
                                        const QJsonObject &req);
    void insertVerifyCache(const QString &key, const QJsonObject &response,
                           qint64 stampMs);

    // ANTS-5144 — non-owning: ants::LocalSocketHub owns the server, and other
    // windows may be serving it.
    QLocalServer *m_server = nullptr;
    QString m_socketPath;
    int m_liveConnections = 0;  // ANTS-5093 — see ants::admitLiveConnection
    std::function<bool()> m_windowVisibleProbe;
    MainWindow *m_main;  // non-owning; MainWindow owns us via QObject parent
    ants::RootProvider *m_roots = nullptr;  // non-owning; ANTS-4932 § 2.4
    bool m_e2eMode = false;  // ANTS-2049 — inject-verb gate (see setE2eMode)
    // ANTS-5801 — cmdRoadmapQuery returns every filtered row, uncut by limit or
    // byte budget, to a caller here that reads them rather than sends them. Set
    // only with a QScopedValueRollback around the call; no request can set it.
    bool m_roadmapQueryWhole = false;

    // ANTS-1337 — verify_changes content-trust gate. nullptr by
    // default; MainWindow constructs the chrome-layer modal client
    // and installs it via setVerifyTrustClient.
    std::unique_ptr<VerifyTrust::Client> m_verifyTrustClient;

    // ANTS-1254 — single-entry summary cache. Keyed on
    // (path, mtime, topN, floor) per spec INV-2.
    mutable QString  m_auditSummaryPath;
    mutable qint64   m_auditSummaryMtimeMs    = 0;
    mutable AuditEngine::AuditSummary m_auditSummaryCache;
    mutable int      m_auditSummaryCachedTopN = -1;
    mutable QString  m_auditSummaryCachedFloor;

    // ANTS-3444a — project roots whose find_sources candidate files have
    // already been page-cache-warmed this session (see cmdSessionOrient).
    // Accessed only on the MCP request thread, so it needs no lock.
    QSet<QString> m_prewarmedRoots;
};
