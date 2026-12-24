// VerifyTrustClient — content-trust gate for `.ants/verify.json`
// (ANTS-1337). Qt::Core only, no widgets — the modal that grants
// trust lives in a separate chrome-layer client that overrides
// `prompt()`. Spec: docs/specs/ANTS-1337-first-run-trust-gate-ants.md.
//
// The gate sits between `VerifyEngine::loadGateConfig` and its
// caller. When a `.ants/verify.json` is found in the project root,
// the engine asks the client whether the file's SHA-256 (or the
// canonical project path) is trusted. If yes, the bespoke gates
// load as today. If no, the engine falls through to auto-detect —
// the same path as a project with no `.ants/verify.json`.
//
// This defends against a hostile cloned repo silently running
// arbitrary shell via the MCP `verify_changes` tool: the user has
// to confirm trust once per (SHA, repo) pair before the bespoke
// `command` fields are honoured. This header is the data layer; the
// prompt is ModalClient (verifytrustmodal.h).

#pragma once

#include <QHash>
#include <QString>

namespace VerifyTrust {

// Outcome of asking the client whether a particular `.ants/verify.json`
// is trusted. The engine falls through to auto-detect on both
// non-Trusted outcomes, but answerPromptRequest reports them apart
// ("denied" and "headless"), so keep them distinct.
enum class Outcome {
    Trusted,           // SHA in trusted_shas OR (repo, sha) match
    UntrustedFellBack, // the user (or AlwaysDenyClient) denied
    Headless,          // no prompt was possible, or the trust save failed
};

// Single trust decision result. `outcome` says what happened.
// `shaHex` is the SHA-256 hex of the `.ants/verify.json` bytes the
// client checked — caller can surface it in MCP responses /
// telemetry.
struct Decision {
    Outcome outcome = Outcome::Headless;
    QString shaHex;
};

// Abstract client interface. Tests inject fakes; production code
// uses `FilePersistedTrustClient` below.
class Client {
public:
    virtual ~Client() = default;

    // Look up a (projectPath, configBytes) pair against the trust
    // store. Computes SHA-256 over `configBytes` (raw, no
    // normalisation), then checks `trusted_shas` and
    // `trusted_repos`. If neither matches, calls `prompt()` (the
    // GUI-bearing subclass shows a modal; the base class returns
    // Headless). The return value's `outcome` field tells the
    // caller whether to honour the bespoke gates or fall back.
    //
    // `configBytes` is the exact bytes of `.ants/verify.json` —
    // the SHA is computed over them as-is (no whitespace or JSON
    // normalisation), so byte-identical configs across repos share
    // one trust entry.
    virtual Decision outcomeForConfig(const QString &projectPath,
                                      const QByteArray &configBytes) = 0;

    // Persist a SHA-trust entry. Re-adding a trusted SHA keeps its
    // firstTrusted and replaces its note. Returns true on success.
    virtual bool addTrustedSha(const QString &shaHex,
                               const QString &note = {}) = 0;

    // Persist a new repo-trust entry. `untilShaChanges=true`
    // (default) records the current SHA and re-prompts when the
    // file is edited; `untilShaChanges=false` is the power-user
    // "trust this repo forever" form.
    virtual bool addTrustedRepo(const QString &canonicalProjectPath,
                                const QString &currentShaHex,
                                bool untilShaChanges = true) = 0;

    // Clear the in-RAM session cache of "denied this session" SHAs.
    // The cache prevents prompt-fatigue (a misbehaving Claude that
    // retries verify_changes on every turn doesn't re-prompt for
    // the same SHA in the same Ants session). Tests use this to
    // exercise the prompt logic after an initial Deny.
    virtual void clearSessionCache() = 0;
};

// TEST ONLY. When set, runs after a trust file has been read and found
// corrupt, before it is moved aside.
inline void (*g_afterCorruptReadForTest)() = nullptr;

// Production trust client — backed by `~/.config/ants-terminal/
// verify-trust.json` (mode 0600, atomic write via tmpfile + rename
// + fsyncParentDir). The path can be overridden at construction
// for tests. The chrome-layer modal client overrides `prompt()`. The base class's
// `outcomeForConfig` returns Outcome::Headless when prompting is
// reached — i.e., a `FilePersistedTrustClient` constructed
// directly (no subclass) effectively means "no modal available;
// untrusted configs fall back to auto-detect."
class FilePersistedTrustClient : public Client {
public:
    // Default ctor uses ~/.config/ants-terminal/verify-trust.json.
    // Test ctor accepts an explicit path.
    FilePersistedTrustClient();
    explicit FilePersistedTrustClient(const QString &trustFilePath);

    Decision outcomeForConfig(const QString &projectPath,
                              const QByteArray &configBytes) override;
    bool addTrustedSha(const QString &shaHex,
                       const QString &note = {}) override;
    bool addTrustedRepo(const QString &canonicalProjectPath,
                        const QString &currentShaHex,
                        bool untilShaChanges = true) override;
    void clearSessionCache() override;

    // Where the file lives. Useful for tests + log messages.
    QString trustFilePath() const { return m_path; }

protected:
    // Subclass hook: invoked when neither SHA nor repo is trusted.
    // The base class returns Decision{Headless, shaHex} so calls
    // through a default-constructed client never run untrusted
    // configs (defense-in-depth: if a caller forgets to
    // construct the chrome-layer subclass, the worst case is
    // "auto-detect fallback", not "arbitrary shell").
    //
    // Subclasses show a modal and return Trusted (with side-effect
    // of persisting via addTrustedSha / addTrustedRepo), or
    // UntrustedFellBack on Deny/Cancel.
    virtual Decision prompt(const QString &projectPath,
                            const QString &shaHex,
                            const QByteArray &configBytes);

    // True when the trust file, re-read if it changed, holds `shaHex` or a
    // repo pin for `projectPath` that covers it. ANTS-5464 — a subclass
    // whose prompt ran in another process checks the outcome here.
    bool isTrustedNow(const QString &projectPath, const QString &shaHex);

private:
    bool loadFromDisk();
    bool saveToDisk() const;

    // ANTS-5411 — another process (the terminal granting trust from its
    // prompt) may rewrite the file after this client loaded it; ants-mcpd
    // holds one client for its lifetime. Every lookup and add re-reads the
    // file when its identity changed. The save is tmp + rename, so each
    // save is a new inode even inside one mtime tick.
    struct FileStamp {
        bool exists = false;
        quint64 inode = 0;
        qint64 size = 0;
        qint64 mtimeNs = 0;
        bool operator==(const FileStamp &) const = default;
    };
    static FileStamp stampOf(const QString &path);
    void reloadIfChanged();
    FileStamp m_loadedStamp;

    // Compute SHA-256 over raw bytes; return hex digest.
    static QString sha256Hex(const QByteArray &bytes);

    QString m_path;

    // Set while this client holds the trust file's write lock.
    bool m_holdsLock = false;

    // ANTS-1825 — set when loadFromDisk saw a `version` greater than
    // kSchemaVersion (a file written by a newer Ants whose schema this
    // build doesn't understand). When true, trust falls closed (no
    // entries loaded) and saveToDisk no-ops so the older client can't
    // downgrade-clobber the newer file.
    bool m_futureSchema = false;

    // Set when the file is there but cannot be opened: saveToDisk refuses.
    bool m_unreadable = false;

    // Trusted SHA → optional note + the date it was first trusted.
    // ANTS-5082 — firstTrusted is stamped when the entry is added and kept
    // across saves; empty only for a loaded entry whose file had none.
    struct ShaEntry {
        QString note;
        QString firstTrusted;  // ISO 8601
    };
    QHash<QString, ShaEntry> m_trustedShas;
    // Trusted canonical repo path → (SHA pin, untilShaChanges flag,
    // first-trusted date, as for ShaEntry).
    struct RepoEntry {
        QString shaHex;
        bool    untilShaChanges = true;
        QString firstTrusted;  // ISO 8601
    };
    QHash<QString, RepoEntry> m_trustedRepos;

    // In-RAM denied-this-session SHA cache. Not persisted — cleared
    // on Ants restart.
    QHash<QString, bool> m_sessionDenied;
};

// Test fake: trusts everything. Tests only.
class AlwaysTrustClient : public Client {
public:
    Decision outcomeForConfig(const QString &projectPath,
                              const QByteArray &configBytes) override {
        Q_UNUSED(projectPath);
        Q_UNUSED(configBytes);
        return {Outcome::Trusted, {}};
    }
    bool addTrustedSha(const QString &, const QString &) override { return true; }
    bool addTrustedRepo(const QString &, const QString &, bool) override { return true; }
    void clearSessionCache() override {}
};

// Test fake: denies everything (forces auto-detect fallback).
class AlwaysDenyClient : public Client {
public:
    Decision outcomeForConfig(const QString &projectPath,
                              const QByteArray &configBytes) override {
        Q_UNUSED(projectPath);
        Q_UNUSED(configBytes);
        return {Outcome::UntrustedFellBack, {}};
    }
    bool addTrustedSha(const QString &, const QString &) override { return true; }
    bool addTrustedRepo(const QString &, const QString &, bool) override { return true; }
    void clearSessionCache() override {}
};

}  // namespace VerifyTrust
