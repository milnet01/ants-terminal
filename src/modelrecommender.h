// ANTS-1226 — Passive model-tier recommender for the status-bar chip.
// Free function: score(transcriptPath) → Tier + reason. Memoised; see score().
#pragma once
#include <QString>
#include <QtGlobal>   // qint64 (ANTS-1944)

namespace ModelRecommender {

enum class Tier { Haiku, Sonnet, Opus };

struct Result {
    Tier    tier         = Tier::Sonnet;
    QString reason;       // short rationale for the tooltip
    QString currentModel; // message.model from most-recent assistant turn
    // ANTS-1940 — task-shape signal: true when the last scoring window shows
    // purely mechanical work (fileWriteCount==0 && toolDiversity<=2). While the
    // auto-switch gate is calibrating with a high regret rate, it halves the
    // extra dwell (conservatismDwellMultiplier).
    bool    isMechanical = false;
    // ANTS-1944 — provenance of currentModel, so the auto-switch gate can tell a
    // stale assistant-turn read from an authoritative /model command (and anchor
    // `current` to the actuator's last switch when the transcript is stale).
    bool    currentModelFromCommand = false;  // true: read from a /model command
    qint64  currentModelTsMs        = 0;       // assistant turn's parsed ts (ms);
                                               // 0 = none / unparseable / from cmd
};

// The number of trailing assistant turns score() reads. Its many_writes
// threshold is derived from it.
constexpr int kScoreWindowTurns = 20;

// score() reads at most 512 KB from the tail of the JSONL transcript
// at transcriptPath, scores the last kScoreWindowTurns assistant turns.
// Returns the home tier if the file is absent or has no assistant turns.
// Memoised per (path, mtime, size, homeTier); GUI-thread only, not thread-safe.
// ANTS-1974 — `homeTier` is the user's baseline/neutral tier. The default
// Tier::Sonnet reproduces the pre-1974 mapping byte-for-byte (so every existing
// caller + test is unchanged). The memo cache keys on homeTier too.
Result score(const QString &transcriptPath, Tier homeTier = Tier::Sonnet);

// ANTS-1974 — pure band helper: maps a task-shape score + mechanical flag to a
// tier RELATIVE to the home (baseline) tier. Tier is ordered Haiku<Sonnet<Opus.
//   sc >= 2 (up)                       -> min(home+1, Opus)
//   -2 < sc < 2 (neutral)              -> home
//   sc <= -2, not mechanical (mild)    -> max(home-1, Haiku)
//   sc <= -2, mechanical (strong)      -> max(home-2, Haiku)
// home == Sonnet reproduces the legacy mapping (up->Opus, down->Haiku, else
// Sonnet). Pure; no I/O.
Tier tierForScore(int sc, bool mechanical, Tier homeTier);

// tierName() converts a Tier to the /model command argument string.
// Haiku → "haiku", Sonnet → "sonnet", Opus → "opus".
QString tierName(Tier tier);

// tierFromModelId() maps a Claude model ID string to a Tier.
// Contains "haiku" → Haiku, contains "opus" → Opus, else → Sonnet.
Tier tierFromModelId(const QString &modelId);

// ANTS-6750 — whether `modelId` names one of the three families Tier can
// express (haiku, sonnet, opus). tierFromModelId answers Sonnet for every
// other id, so code that would ACT on the tier asks this first.
bool isTierFamily(const QString &modelId);

// ANTS-6748 — the name a person reads for a model id: family, then version.
// "claude-fable-5-2" → "Fable 5.2"; "claude-sonnet-4-5-20250929" →
// "Sonnet 4.5"; "claude-3-5-sonnet-20241022" → "Sonnet 3.5"; a bare /model
// argument "opus" → "Opus". Empty when the id names no family (for example
// "<synthetic>"), so a caller can hide rather than guess. Pure; no I/O.
QString modelDisplayName(const QString &modelId);

// ANTS-6749 — the thinking effort Claude Code recorded for the session's
// latest turn: the top-level `perTurnEffort` (else `effort`) of the newest
// assistant record that carries one, lower-cased ("low" … "max"). Empty when
// the transcript is missing, no record carries one, or the value is not a
// plain word. Tail-reads like score(). Pure; no Qt threading.
QString effortFromLatestAssistantTurn(const QString &transcriptPath);

// ANTS-1890 — Pure stem-regex over the latest user prompt's text. Returns
// true when any of `commit/push/stage/bump/rebase` (plus their `-ed`/`-ing`/
// `-s` inflections, optional `/`-prefix for `/commit` style slash commands)
// matches as a word-boundary stem. Substrings inside other words (e.g.
// "committee", "pushcart", "thinkpad") do NOT match. Caller pre-lowercases
// `latestUserText` via QString::toLower() — the helper matches plain ASCII.
// Pure; O(N) in input length; no I/O. Drives the score() hard override.
bool hasCommitIntent(const QString &latestUserText);

// ANTS-1890 — Recency weight for a turn at zero-based index `idx` within a
// window of `total` turns (idx=total-1 is the LATEST turn). Returns a
// double in [1.0, 3.0]: linear, w = 1.0 + 2.0 * (idx / max(1, total-1)).
// w(0,n)==1.0 for all n>=1; w(total-1,total)==3.0 for total>=2;
// w(0,1)==1.0. Undefined for total<1 — caller must short-circuit on empty
// windows. Pure; no I/O.
double weightForTurnIndex(int idx, int total);

}  // namespace ModelRecommender
