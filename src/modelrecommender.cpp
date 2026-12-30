// ANTS-1226 — ModelRecommender implementation.
#include "modelrecommender.h"
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <optional>

namespace ModelRecommender {

namespace {

// Each stem with its inflections, as kCommitIntentAlternations spells them;
// "plan" doubles its n (ANTS-6644: "planned", "planning").
const QStringList kPlanKeywords{
    QStringLiteral("spec(?:s|ed|ing)?"),
    QStringLiteral("design(?:s|ed|ing)?"),
    QStringLiteral("architecture(?:s|ed|ing)?"),
    QStringLiteral("review(?:s|ed|ing)?"),
    QStringLiteral("plan(?:s|ned|ning)?"),
    QStringLiteral("refactor(?:s|ed|ing)?"),
};

// ANTS-2010 — word-boundary guard. A bare contains() matched each stem inside
// unrelated words ("plan" in "explanation", "spec" in "especially"/"respect"/
// "unspecified", "design" in "designated"), inflating the Opus plan-score on
// prose that carried no planning intent. Anchor each stem at word boundaries
// with the same idiom hasCommitIntent uses, allowing its inflections
// (true signal: "reviewed the spec", "refactoring the parser")
// while rejecting substrings of unrelated words. Lazy-built once per process;
// linear, no nested quantifiers — no ReDoS surface.
const QVector<QRegularExpression> &planKeywordPatterns() {
    static const QVector<QRegularExpression> pats = [] {
        QVector<QRegularExpression> out;
        out.reserve(kPlanKeywords.size());
        for (const QString &kw : kPlanKeywords) {
            out.append(QRegularExpression(
                QStringLiteral("(?:^|\\W)") + kw + QStringLiteral("(?:\\W|$)"),
                QRegularExpression::CaseInsensitiveOption));
        }
        return out;
    }();
    return pats;
}

bool hasPlanKeyword(const QString &text) {
    for (const QRegularExpression &re : planKeywordPatterns()) {
        if (re.match(text).hasMatch()) return true;
    }
    return false;
}

// The transcript's lines from its last 512 KB, trimmed, blanks dropped; a
// line cut by the seek is dropped too. nullopt when the file cannot be opened.
std::optional<QStringList> readTranscriptTail(const QString &path)
{
    // ANTS-1756 — no QIODevice::Text: its CRLF→LF translation would desync
    // the read against the byte-offset seek.
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
    constexpr qint64 kMaxTailBytes = 512LL * 1024LL;
    const bool didTailSeek = (f.size() > kMaxTailBytes);
    if (didTailSeek) f.seek(f.size() - kMaxTailBytes);

    QStringList lines;
    while (!f.atEnd()) {
        const QString ln = QString::fromUtf8(f.readLine()).trimmed();
        if (!ln.isEmpty()) lines.append(ln);
    }
    if (didTailSeek && !lines.isEmpty()) lines.removeFirst();   // truncated head
    return lines;
}

// The text of a transcript user line; empty for a line of tool results only.
QString userLineText(const QJsonObject &line)
{
    // content is a bare string, or an array of blocks (text/image/tool_result).
    const QJsonValue cv = line.value(QStringLiteral("message")).toObject()
                              .value(QStringLiteral("content"));
    if (cv.isString()) return cv.toString();
    QStringList parts;
    for (const auto elems = cv.toArray(); const auto &blk : elems) {
        const QJsonObject b = blk.toObject();
        if (b.value(QStringLiteral("type")).toString() == QStringLiteral("text"))
            parts.append(b.value(QStringLiteral("text")).toString());
    }
    return parts.join(QLatin1Char(' '));
}

// ANTS-1916 — extract the tier arg from a `/model <tier>` slash command.
// Claude Code records these as `{type:"system", subtype:"local_command"}`
// events whose top-level `content` string is e.g.
//   <command-name>/model</command-name>
//   <command-message>model</command-message>
//   <command-args>haiku</command-args>
// Returns the argument (any
// name, lower-cased, trimmed) or an empty string when the event is not a
// /model command or carries no arg (the user opened the picker without
// choosing). The model field on assistant
// turns only updates on the NEXT assistant turn, so a /model command that
// is more recent than the last assistant turn is the true current model —
// without this both chips lag a full turn behind.
QString modelTierFromLocalCommand(const QJsonObject &ev) {
    if (ev.value(QStringLiteral("type")).toString() != QStringLiteral("system"))
        return {};
    if (ev.value(QStringLiteral("subtype")).toString()
            != QStringLiteral("local_command"))
        return {};
    const QString content = ev.value(QStringLiteral("content")).toString();
    if (!content.trimmed().startsWith(
            QStringLiteral("<command-name>/model</command-name>")))
        return {};
    static const QRegularExpression argRe(
        QStringLiteral("<command-args>(.*?)</command-args>"),
        QRegularExpression::DotMatchesEverythingOption);
    const auto m = argRe.match(content);
    return m.hasMatch() ? m.captured(1).trimmed().toLower() : QString();
}

// ANTS-1890 — narrow stem regex over the latest user prompt. Per-keyword
// alternations handle the actual English morphology of each verb (a flat
// `(?:ed|ing|s)?` would miss `committed` / `pushes` / `rebased`):
//
//   commit  → commit | commits | committed | committing   (double-t)
//   push    → push   | pushes  | pushed    | pushing      (-es plural)
//   stage   → stage  | stages  | staged    | staging      (final-e elision)
//   bump    → bump   | bumps   | bumped    | bumping      (regular)
//   rebase  → rebase | rebases | rebased   | rebasing     (final-e elision)
//
// Each compiled as `(?:^|\W)/?<alt>(?:\W|$)`: word-boundary stem, optional
// `/`-prefix for `/commit` slash-command form. Lazy-built once per process.
// Linear; no nested quantifiers — no ReDoS surface.
const QStringList kCommitIntentAlternations{
    QStringLiteral("commit(?:s|ted|ting)?"),
    QStringLiteral("push(?:es|ed|ing)?"),
    QStringLiteral("stage(?:s|d|ing)?"),
    QStringLiteral("bump(?:s|ed|ing)?"),
    QStringLiteral("rebase(?:s|d|ing)?"),
};

const QVector<QRegularExpression> &commitIntentPatterns() {
    static const QVector<QRegularExpression> pats = [] {
        QVector<QRegularExpression> out;
        out.reserve(kCommitIntentAlternations.size());
        for (const QString &alt : kCommitIntentAlternations) {
            out.append(QRegularExpression(
                QStringLiteral("(?:^|\\W)/?") + alt +
                QStringLiteral("(?:\\W|$)")));
        }
        return out;
    }();
    return pats;
}

}  // namespace

bool hasCommitIntent(const QString &latestUserText) {
    if (latestUserText.isEmpty()) return false;
    for (const QRegularExpression &re : commitIntentPatterns()) {
        if (re.match(latestUserText).hasMatch()) return true;
    }
    return false;
}

double weightForTurnIndex(int idx, int total) {
    if (total <= 1) return 1.0;
    return 1.0 + 2.0 * (static_cast<double>(idx) / (total - 1));
}

Tier tierForScore(int sc, bool mechanical, Tier homeTier)
{
    // Tier is enum class {Haiku=0, Sonnet=1, Opus=2}. Step relative to home in
    // int space, clamp to [Haiku, Opus], re-cast. See ANTS-1974 §Band design.
    const int home = static_cast<int>(homeTier);
    const auto clampTier = [](int v) -> Tier {
        if (v < static_cast<int>(Tier::Haiku)) v = static_cast<int>(Tier::Haiku);
        if (v > static_cast<int>(Tier::Opus))  v = static_cast<int>(Tier::Opus);
        return static_cast<Tier>(v);
    };
    if (sc >= 2)  return clampTier(home + 1);          // up
    if (sc <= -2) return clampTier(home - (mechanical ? 2 : 1));  // strong / mild down
    return homeTier;                                   // neutral
}

Result score(const QString &transcriptPath, Tier homeTier)
{
    Result def;
    def.reason = QStringLiteral("default");
    def.tier   = homeTier;   // ANTS-1974 — absent transcript ⇒ home, not hardcoded Sonnet.

    // ANTS-1927 — memoize the score by (mtime, size). The controller ticks
    // score() every ~2 s per focused tab (both model
    // chips ask), yet the transcript only changes when Claude
    // writes a turn. An unchanged file returns the cached Result without
    // re-tail-reading + re-parsing up to 512 KB. A transcript append always
    // grows `size`, so size+mtime keying can never serve a stale parse.
    // GUI-thread only (the controller's QTimer) — the static cache is deliberately unsynchronised.
    // Bounded: cleared past kCacheCap distinct paths so a long multi-tab
    // session can't grow it without limit (RAM budget — one entry per live
    // transcript path, a handful at most in practice).
    struct CacheEntry { qint64 mtimeMs = 0; qint64 size = -1; Result result; };
    static QHash<QString, CacheEntry> cache;
    constexpr int kCacheCap = 16;

    const QFileInfo fi(transcriptPath);
    const bool fileExists = fi.exists();
    const qint64 mtimeMs  = fi.lastModified().toMSecsSinceEpoch();
    const qint64 fsize    = fi.size();
    // ANTS-1974 — the home tier shifts the band mapping, so the same transcript
    // scored under two home tiers yields different tiers. Fold homeTier into the
    // cache key so a home change is never served a stale tier.
    const QString cacheKey = transcriptPath + QLatin1Char('\x1f')
                           + QString::number(static_cast<int>(homeTier));
    if (fileExists) {
        const auto it = cache.constFind(cacheKey);
        if (it != cache.constEnd() && it->mtimeMs == mtimeMs && it->size == fsize)
            return it->result;
    }
    // Single store-point for every computed (post-open) return below. Skipped
    // on the open-failure path (def returned directly) so a not-yet-existing
    // transcript is re-probed each tick rather than pinning an empty result.
    const auto memoize = [&](const Result &r) -> Result {
        if (fileExists) {
            if (cache.size() >= kCacheCap) cache.clear();
            cache.insert(cacheKey, {mtimeMs, fsize, r});
        }
        return r;
    };

    // INV-7: tail-read at most 512 KB.
    const std::optional<QStringList> tail =
        readTranscriptTail(transcriptPath);
    if (!tail) return def;
    const QStringList &allLines = *tail;

    // INV-8: collect the last kScoreWindowTurns assistant turns. Walk in
    // reverse, append, then reverse once — O(n) total (avoids prepend's O(n)
    // per call).
    // ANTS-1890 (INV-5): same single pass also collects the latest
    // `{type:"user"}` line's joined text (skipping tool_result-only user
    // lines), feeding the commit-intent hard override. No second tail-read.
    // The walk stops at kScoreWindowTurns assistant turns, so a user line
    // older than that is never seen: latestUserText stays empty.
    QVector<QJsonObject> turns;
    turns.reserve(kScoreWindowTurns);
    QString latestUserText;
    bool latestUserFound = false;
    // ANTS-1916 — capture a `/model <tier>` command that is MORE RECENT than
    // the newest assistant turn. Walking in reverse, the first assistant turn
    // hit is the newest; any /model command seen before it (higher index) is
    // newer still, and is the true current model. Guard with isEmpty() so we
    // keep only the most-recent command, and stop honouring it once we pass
    // the newest assistant turn.
    QString pendingModelTier;
    bool sawAssistantTurn = false;
    for (int i = allLines.size() - 1; i >= 0 && turns.size() < kScoreWindowTurns; --i) {
        const QJsonObject obj =
            QJsonDocument::fromJson(allLines[i].toUtf8()).object();
        const QString type = obj.value(QStringLiteral("type")).toString();
        if (type == QStringLiteral("assistant")) {
            turns.append(obj);
            sawAssistantTurn = true;
        } else if (!sawAssistantTurn && pendingModelTier.isEmpty()) {
            const QString tier = modelTierFromLocalCommand(obj);
            if (!tier.isEmpty()) pendingModelTier = tier;
        }
        if (!latestUserFound && type == QStringLiteral("user")) {
            const QString joined = userLineText(obj);
            if (!joined.isEmpty()) {   // empty: a tool reply, keep walking
                latestUserText = joined.toLower();
                latestUserFound = true;
            }
        }
    }
    std::reverse(turns.begin(), turns.end());

    // Capture currentModel from the most-recent assistant turn BEFORE the
    // override branch — the override returns currentModel verbatim and
    // empty is acceptable on a fresh-session commit-intent.
    // ANTS-8005 — Claude Code's "<synthetic>" records name no model; skip them,
    // as effortFromLatestAssistantTurn does, or the chips blink off until the
    // next real turn.
    for (auto it = turns.crbegin(); it != turns.crend(); ++it) {
        const QString model = it->value(QStringLiteral("message")).toObject()
                                  .value(QStringLiteral("model")).toString();
        if (model == QLatin1String("<synthetic>")) continue;
        def.currentModel = model;
        break;
    }
    // ANTS-1916 — a /model command newer than the last assistant turn is the
    // real current model. tierFromModelId() substring-matches on the tier
    // name, so the raw argument flows through unchanged.
    if (!pendingModelTier.isEmpty()) def.currentModel = pendingModelTier;

    // INV-2 — commit-intent hard override. Fires AFTER the walk (so
    // currentModel is captured) and BEFORE the empty-window short-circuit
    // (so a fresh-session "commit and push" routes to Haiku).
    if (hasCommitIntent(latestUserText)) {
        Result r = def;   // keeps currentModel
        r.tier         = Tier::Haiku;
        r.reason       = QStringLiteral("commit_intent");
        return memoize(r);
    }

    if (turns.isEmpty()) return memoize(def);

    // --- extract features ---
    // ANTS-1890 (INV-4): count-based features (fileWriteCount, avgLen) are
    // recency-weighted via weightForTurnIndex(idx, total) so a tail of
    // recent activity is not drowned by the window's older turns. toolDiversity (set
    // cardinality) and planKeyword (window-wide OR) stay UNWEIGHTED —
    // weighting is meaningless for them. fileWriteCount also stays as an
    // unweighted int so the `fileWriteCount == 0` mechanical-feature
    // predicate keeps its v1 semantics.
    int fileWriteCount      = 0;        // unweighted — mechanical predicate
    double weightedWrites   = 0.0;      // weighted sum, vs kManyWritesThreshold
    double weightedMsgLen   = 0.0;
    double weightedMsgCount = 0.0;
    bool planKeyword        = false;
    QSet<QString> toolNames;

    const int totalTurns = turns.size();
    for (int t = 0; t < totalTurns; ++t) {
        const double w = weightForTurnIndex(t, totalTurns);
        const QJsonArray content =
            turns[t].value(QStringLiteral("message"))
                .toObject()
                .value(QStringLiteral("content"))
                .toArray();
        for (const QJsonValue &cv : content) {
            const QJsonObject c = cv.toObject();
            const QString type = c.value(QStringLiteral("type")).toString();
            if (type == QStringLiteral("tool_use")) {
                const QString name =
                    c.value(QStringLiteral("name")).toString();
                toolNames.insert(name);
                if (name == QStringLiteral("Edit") ||
                        name == QStringLiteral("Write")) {
                    ++fileWriteCount;
                    weightedWrites += w;
                }
            } else if (type == QStringLiteral("text")) {
                const QString text =
                    c.value(QStringLiteral("text")).toString();
                weightedMsgLen   += w * text.length();
                weightedMsgCount += w;
                if (hasPlanKeyword(text)) planKeyword = true;
            }
        }
    }

    const int toolDiversity = toolNames.size();
    // Weighted-average length: ratio of weighted-total to weighted-count
    // (both scale with the same weights, so the >= 500 threshold is
    // unchanged from v1).
    const double avgLen = (weightedMsgCount > 0.0)
        ? (weightedMsgLen / weightedMsgCount) : 0.0;

    // --- score ---
    // weightForTurnIndex runs 1..3 (mean 2), so a full window's weight mass
    // is 2 × kScoreWindowTurns. many_writes trips at a fifth of that mass, as
    // v1's `>= 4` did over equal weights: 8 at 20 turns. Calibration is 1:1
    // only under a uniform distribution; recent clustering trips earlier, old
    // clustering trips later, by design.
    constexpr double kManyWritesThreshold = 2.0 * kScoreWindowTurns / 5.0;
    int sc = 0;
    QString reasons;
    // tierForScore() steps further down on mechanical work.
    const bool mechanical = (fileWriteCount == 0 && toolDiversity <= 2);
    if (weightedWrites >= kManyWritesThreshold) { sc += 2; reasons += QStringLiteral("many_writes "); }
    if (toolDiversity >= 6)      { sc += 1; reasons += QStringLiteral("tool_diversity "); }
    if (planKeyword)             { sc += 2; reasons += QStringLiteral("plan_keyword "); }
    if (avgLen >= 500.0)         { sc += 1; reasons += QStringLiteral("long_prompts "); }
    if (mechanical)              { sc -= 2; reasons += QStringLiteral("mechanical "); }

    Result r = def;   // keeps currentModel
    // ANTS-1930 — rebalanced thresholds for symmetric upgrades/downgrades
    // (>= 2 up, <= -2 down). ANTS-1974 — the up/neutral/down decision is now
    // RELATIVE to the user's home tier via tierForScore(); home==Sonnet
    // reproduces the pre-1974 Opus/Sonnet/Haiku mapping exactly.
    r.tier   = tierForScore(sc, mechanical, homeTier);
    r.reason = reasons.trimmed();
    return memoize(r);
}

QString tierName(Tier tier)
{
    switch (tier) {
    case Tier::Haiku: return QStringLiteral("haiku");
    case Tier::Opus:  return QStringLiteral("opus");
    default:          return QStringLiteral("sonnet");
    }
}

Tier tierFromModelId(const QString &modelId)
{
    if (modelId.contains(QStringLiteral("haiku"), Qt::CaseInsensitive))
        return Tier::Haiku;
    if (modelId.contains(QStringLiteral("opus"),  Qt::CaseInsensitive))
        return Tier::Opus;
    return Tier::Sonnet;
}

bool isTierFamily(const QString &modelId)
{
    return tierFromModelId(modelId) != Tier::Sonnet
        || modelId.contains(QStringLiteral("sonnet"), Qt::CaseInsensitive);
}

QString modelDisplayName(const QString &modelId)
{
    // Keep what follows the last "claude-" (a cloud provider prefixes the id)
    // and drop a "[1m]", "@date" or ":0" tail.
    QString id = modelId.trimmed().toLower();
    const QLatin1String prefix("claude-");
    const int at = id.lastIndexOf(prefix);
    if (at >= 0) id = id.mid(at + prefix.size());
    static const QRegularExpression tail(QStringLiteral("[\\[@:].*$"));
    id.remove(tail);

    // Words name the family; numbers are the version, wherever they sit.
    // An eight-digit number is a release date, and "v1" is neither.
    static const QRegularExpression word(QStringLiteral("^[a-z]+$"));
    static const QRegularExpression number(QStringLiteral("^[0-9]{1,7}$"));
    QStringList family, version;
    const QStringList parts = id.split(QLatin1Char('-'), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        if (word.match(part).hasMatch())
            family << part.at(0).toUpper() + part.mid(1);
        else if (number.match(part).hasMatch())
            version << part;
    }
    if (family.isEmpty()) return {};
    QString name = family.join(QLatin1Char(' '));
    if (!version.isEmpty())
        name += QLatin1Char(' ') + version.join(QLatin1Char('.'));
    return name;
}

QString effortFromLatestAssistantTurn(const QString &transcriptPath)
{
    const QStringList lines =
        readTranscriptTail(transcriptPath).value_or(QStringList());
    // The value goes on screen: accept a plain word and nothing else.
    static const QRegularExpression plainWord(QStringLiteral("^[a-z]{1,16}$"));
    for (int i = lines.size() - 1; i >= 0; --i) {
        const QJsonObject obj = QJsonDocument::fromJson(lines[i].toUtf8()).object();
        if (obj.value(QLatin1String("type")).toString() != QLatin1String("assistant"))
            continue;
        QJsonValue v = obj.value(QLatin1String("perTurnEffort"));
        if (v.isUndefined()) v = obj.value(QLatin1String("effort"));
        if (v.isUndefined()) continue;   // a synthetic record carries neither
        const QString effort = v.toString().toLower();
        return plainWord.match(effort).hasMatch() ? effort : QString();
    }
    return {};
}

}  // namespace ModelRecommender
