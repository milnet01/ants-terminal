// ANTS-5319 TU 4/31 — Roadmap read ops, second half: the bundle, report and
// query builders, cmdRoadmapQuery, cmdRoadmapLog and the test hooks. Cut from
// TU 3 at a member boundary when it reached rc_tu_split INV-6's 6,000-line
// cap; inserted right after it, so the concatenated order is unchanged.
#include "remotecontrol.h"
#include "roadmapparse.h"   // ANTS-4989
#include <QRegularExpression>
#include "remotecontrol_internal.h"
#include "projectsettings.h"   // ANTS-3771 — the declared id format
#include "mcpspill.h"        // ANTS-2094 — read_spill
#include "jsonpresentkeys.h"
#include "mcpprojection.h"
#include "mcpquerymatch.h"
#include "regexharden.h"     // ANTS-6641 — the nested-quantifier refusal
#include "paginationengine.h"
#include "roadmapfoldin.h"
#include "roadmaplinks.h"   // ANTS-4079 — `links` on id fetches
#include "roadmapclock.h"   // ANTS-4501 § 2.2 — the report reads "today" through the seam
#include "roadmapledger.h"  // ANTS-5516 — mode:"ledger"
#include "gitwrap.h"        // ANTS-5516 — mode:"ledger" reads tags and the log
#include "roadmapwrite.h"   // ANTS-4462 — measureDrift, the read-side staleness check
#include <QDateTime>
#include <QFile>
#include <QSaveFile>   // ANTS-4635 — the shared .roadmap-counter cache refresh
#include <QFileInfo>
#include <QHash>       // ANTS-4119 — the sources rollup
#include <QMutex>      // ANTS-5735 — the batch hint's last-write times
#include <QDir>
#include <QRandomGenerator>   // ANTS-5704 — plan ids
#include <QSet>
#include <climits>     // ANTS-6734 — INT_MAX clamps
#include <cmath>
#include <optional>
#include <vector>
#include <algorithm>   // ANTS-4636 — std::max over the two high-water sources
#include <functional>  // ANTS-6825 — std::greater

using namespace rcdetail;  // ANTS-3833

// ANTS-1922 — the one builder of roadmap_query's bullet rows: every fill of
// the SHARED m_roadmapCacheBullets calls it, and so does section mode with its
// own body cap, so every mode sees the same fields. ANTS-1442 — section_slug
// must be on every row, or a later section_index call tallies zero for every
// section.
//
// ANTS-3793 — takes RECORDS rather than markdown now: the backend choice is the
// caller's (RemoteControl::roadmapBullets), and this builder has no
// RemoteControl to ask. Same array, same fields.
namespace {
QJsonArray rcBuildBulletCacheArray(
        const QVector<RoadmapParse::BulletRecord> &bullets,
        int bodyCap = kRoadmapQueryBodyCacheCap) {
    QJsonArray arr;
    for (const auto &b : bullets) {
        QJsonObject o;
        o["id"] = b.id;
        o["status"] = b.status;
        o["headline"] = b.headline;
        o["headline_oneline"] = rcHeadlineOneline(b.headline);
        rcMaybeEmitHeadlineFull(o, b);
        rcSetBodyFields(o, b.bodyProse, bodyCap);  // ANTS-4557  // ANTS-3402
        rcMaybeEmitComposedTrailers(o, b);  // ANTS-4813
        o["kind"] = b.kind;
        // ANTS-4985 — `source` is emitted like `kind` and `lanes`. It was the
        // only trailer column carrying a stored value with no field of its
        // own, which is why provenance was unreadable: roadmap-format.md
        // § 3.5.3 says outright that "nothing reads `Source:` values", and
        // that was true of every query surface. The value already appears in
        // `body` as a composed trailer when include_body is set, so this
        // exposes nothing new — it makes it selectable.
        o["source"] = b.source;
        // ANTS-8038 — gated: absent on an item that came from no review.
        if (RoadmapParse::sourceOrigin(b.source).fromReview) o["from_review"] = true;
        if (b.priority.band > 0) {   // ANTS-8039 — gated the same way
            o["priority"] = b.priority.band;
            if (!b.priority.reason.isEmpty()) o["priority_reason"] = b.priority.reason;
        }
        QJsonArray lanes;
        for (const QString &l : b.lanes) lanes.append(l);
        o["lanes"] = lanes;
        rcMaybeEmitEvidence(o, b);  // ANTS-3382
        o["section_slug"] = b.sectionSlug;
        if (b.format == QLatin1String("github-task-list")) {
            o["format"] = b.format;
        }
        if (b.synthetic) o["synthetic"] = true;
        if (!b.anchor.isEmpty()) o["anchor"] = b.anchor;
        if (!b.boldId.isEmpty()) o["bold_id"] = b.boldId;
        // ANTS-4575 — gated: absent when the id was declared.
        if (RoadmapParse::idWasInferred(b)) o["id_inferred"] = true;
        arr.append(o);
    }
    return arr;
}

// ANTS-7428 — a bullet's status glyph read through RoadmapParse's lifecycle
// table, so "active" and "shipped" mean the same everywhere in this verb.
struct RcStatusClass { bool active = false, shipped = false; };
RcStatusClass rcStatusClass(const QString &glyph) {
    const auto *st = RoadmapParse::statusByGlyph(glyph);
    // ANTS-6940 — compare the text, not the pointers: a build that does
    // not merge string literals (ASan) keeps one "✅" per object file.
    return {st && st->active,
            st && qstrcmp(st->glyph, RoadmapParse::kEmojiDone) == 0};
}
}  // namespace

// ANTS-1922 — pure work-bundle builder over a cached bullet array.
// Static + public (see remotecontrol.h) so the feature test drives it
// directly with hand-authored fixtures; cmdRoadmapQuery's bundles
// branch calls it on m_roadmapCacheBullets. Active subset = id-bearing
// 📋/🚧 bullets (same posture as the default bullets[] predicate — INV-1
// wants real ids). Clusters by the clusterEdge test below over headline
// tokens, via union-find; flags items a ✅ sibling may already cover
// (≥0.60) or a body gate-marker blocks, and bounds the emitted
// bundles[] at softCapBytes by dropping whole trailing bundles.
QJsonObject RemoteControl::buildRoadmapBundlesEnvelope(
        const QJsonArray &cacheBullets, int softCapBytes) {
    struct Item {
        QString id, status, headlineOneline, body;
        QString kind;                  // ANTS-3388 — Kind: facet, for the edge weight
        QString stem;                  // ANTS-3388 — <verb> <path> structural signature
        QStringList lanes;
        QSet<QString> laneSet;         // ANTS-7349 — `lanes`, built once for the pair test
        QSet<QString> tokens;          // raw headline tokens (labels + ✅-sibling check)
        QSet<QString> clusterTokens;   // ANTS-2155 — denoised, for the bundle edge
    };
    struct Shipped { QString id; QSet<QString> tokens; };
    QVector<Item> active;
    QVector<Shipped> shipped;

    // Tokenise every bullet's headline once (built for ✅ too, since the
    // sibling check needs shipped-item tokens). Tokens come from the
    // FULL headline; the emitted item carries headline_oneline.
    for (const auto &v : cacheBullets) {
        const QJsonObject o = v.toObject();
        const QString id       = o.value(QStringLiteral("id")).toString();
        const QString status   = o.value(QStringLiteral("status")).toString();
        const QString headline = o.value(QStringLiteral("headline")).toString();
        const QStringList toks = RoadmapParse::normaliseHeadline(headline)
                                     .split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const QSet<QString> tokset(toks.begin(), toks.end());
        const RcStatusClass sc = rcStatusClass(status);
        if (sc.shipped) {
            if (!id.isEmpty()) shipped.append({id, tokset});
            continue;
        }
        if (sc.active && !id.isEmpty()) {
            Item it;
            it.id = id;
            it.status = status;
            it.headlineOneline =
                o.value(QStringLiteral("headline_oneline")).toString();
            it.body = o.value(QStringLiteral("body")).toString();
            it.kind = o.value(QStringLiteral("kind")).toString();
            it.stem = rcStructuralStem(headline);   // ANTS-3388
            const QJsonArray la = o.value(QStringLiteral("lanes")).toArray();
            for (const auto &l : la) it.lanes.append(l.toString());
            it.laneSet = QSet<QString>(it.lanes.cbegin(), it.lanes.cend());
            it.tokens = tokset;
            active.append(it);
        }
    }

    const int activeTotal = active.size();

    // Label-only stop-word set (also used to denoise the clustering tokens
    // below) so a label never reads "the for" and a stop-word never forms
    // a bundle edge.
    static const QSet<QString> labelStops = {
        QStringLiteral("a"), QStringLiteral("an"), QStringLiteral("the"),
        QStringLiteral("of"), QStringLiteral("for"), QStringLiteral("to"),
        QStringLiteral("and"), QStringLiteral("or"), QStringLiteral("in"),
        QStringLiteral("on"), QStringLiteral("vs"), QStringLiteral("with"),
        QString::fromUtf8("\xE2\x80\x94"),   // em-dash —
    };

    // ANTS-2155 — build a DENOISED clustering-token set per item. The old
    // edge (token-Jaccard ≥ 0.50 over the FULL headline) divided by the
    // union, so long vocabulary-varied headlines that share 2-3 real topic
    // words scored well below 0.50 and never clustered (the real roadmap
    // produced all-singletons). Drop tokens that don't discriminate a
    // theme: stop-words, length ≤ 2, pure numbers ("6162"), and
    // file/path/qualified identifiers ("auditdialog.cpp"); then drop
    // corpus-ubiquitous tokens (TF-style) that would over-merge.
    const auto isNoiseToken = [](const QString &t) {
        if (t.size() <= 2) return true;
        bool allDigit = true;
        for (const QChar c : t) if (!c.isDigit()) { allDigit = false; break; }
        if (allDigit) return true;
        return t.contains(QLatin1Char('.')) || t.contains(QLatin1Char('/'));
    };
    // ANTS-4088 — a LABEL token gets the same denoiser plus per-token
    // punctuation stripping. RoadmapParse::normaliseHeadline only chops trailing
    // punctuation off the WHOLE headline, and isNoiseToken ran on the
    // cluster tokens but never on the label ones, so real labels read
    // `- be bookmarked` / `"most` / `57 blocks duplication:`. Returns an
    // empty string for a token that should not reach the label. The
    // CLUSTER tokens are deliberately left as they are: stripping there
    // would move bundle membership (INV-2 / INV-14), a separate change.
    const auto labelToken = [&isNoiseToken](const QString &raw) -> QString {
        QString t = raw;
        while (!t.isEmpty() && !t.front().isLetterOrNumber()) t.remove(0, 1);
        while (!t.isEmpty() && !t.back().isLetterOrNumber())  t.chop(1);
        if (t.isEmpty() || isNoiseToken(t)) return {};
        return t;
    };
    QHash<QString, int> df;
    for (const Item &it : active)
        for (const QString &t : it.tokens)
            if (!isNoiseToken(t) && !labelStops.contains(t)) df[t] += 1;
    const int dfDrop = std::max(8, (activeTotal * 2) / 5);   // > max(8, 40%) ⟹ too common
    for (int i = 0; i < activeTotal; ++i)
        for (const QString &t : std::as_const(active[i].tokens))
            if (!isNoiseToken(t) && !labelStops.contains(t) && df.value(t) <= dfDrop)
                active[i].clusterTokens.insert(t);

    // Union-find over a length-insensitive edge. Bundles are the connected
    // components (transitive closure). Edge ⟺ ≥ 2 shared denoised tokens
    // AND (overlap coefficient ≥ 0.5 — |∩| / min(|A|,|B|) — OR ≥ 3 shared
    // tokens OR a shared lane). Overlap-coefficient + the absolute-count
    // escape replace the union-penalising Jaccard; the lane assist catches
    // same-lane items that share exactly 2 topic words in long headlines.
    // ANTS-7185 — appended, not sized: GCC 11 cannot prove an int count
    // non-negative, and the value-initialising QVector(n) then warns of a
    // memset beyond any object under the Qt 6.2 floor build.
    QVector<int> parent;
    parent.reserve(activeTotal);
    for (int i = 0; i < activeTotal; ++i) parent.append(i);
    auto findRoot = [&parent](int x) {
        while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
        return x;
    };
    const auto sharedLane = [&active](int x, int y) -> bool {
        return active[x].laneSet.intersects(active[y].laneSet);
    };
    const auto clusterEdge = [&active, &sharedLane](int x, int y) -> bool {
        // ANTS-3388 — structural-template assist: same Kind + a shared lane +
        // an identical <verb> <path> stem clusters template bullets (per-module
        // "Author …/spec.md") whose only shared tokens are the paths/filenames
        // the denoiser strips. Runs BEFORE the token guard because such bullets
        // often have near-empty clusterTokens. Guarded on all three facets so a
        // bare same-kind/same-lane pair never over-merges.
        if (!active[x].stem.isEmpty() && active[x].stem == active[y].stem &&
            !active[x].kind.isEmpty() && active[x].kind == active[y].kind &&
            sharedLane(x, y)) {
            return true;
        }
        const QSet<QString> &tx = active[x].clusterTokens;
        const QSet<QString> &ty = active[y].clusterTokens;
        if (tx.isEmpty() || ty.isEmpty()) return false;
        const QSet<QString> &small = (tx.size() <= ty.size()) ? tx : ty;
        const QSet<QString> &large = (tx.size() <= ty.size()) ? ty : tx;
        int inter = 0;
        for (const QString &t : small) if (large.contains(t)) ++inter;
        if (inter < 2) return false;                                  // ≥2 shared-topic floor
        if (inter >= 3) return true;                                  // strong overlap
        if (static_cast<double>(inter) / small.size() >= 0.5) return true;  // overlap coefficient
        return sharedLane(x, y);   // lane assist (same-lane 2-token pairs)
    };
    // ANTS-7349 — test only the pairs that can have an edge: those sharing
    // a stem (the template assist) or at least 2 cluster tokens (every other
    // edge's floor). The components, and so the bundles, are the all-pairs
    // walk's; only the union order differs, and the bundles are sorted below.
    const auto link = [&](int i, int j) {
        if (!clusterEdge(i, j)) return;
        const int ri = findRoot(i), rj = findRoot(j);
        if (ri != rj) parent[ri] = rj;
    };
    QHash<QString, QVector<int>> byToken, byStem;
    for (int i = 0; i < activeTotal; ++i) {
        for (const QString &t : std::as_const(active[i].clusterTokens)) byToken[t].append(i);
        if (!active[i].stem.isEmpty()) byStem[active[i].stem].append(i);
    }
    std::vector<int> sharedTokens(static_cast<size_t>(activeTotal), 0);
    QVector<int> touched;
    for (int i = 0; i < activeTotal; ++i) {
        touched.clear();
        for (const QString &t : std::as_const(active[i].clusterTokens))
            for (const int j : byToken.value(t))
                if (j > i && sharedTokens[size_t(j)]++ == 0) touched.append(j);
        for (const int j : std::as_const(touched)) {
            if (sharedTokens[size_t(j)] >= 2) link(i, j);
            sharedTokens[size_t(j)] = 0;
        }
        if (!active[i].stem.isEmpty())
            for (const int j : byStem.value(active[i].stem))
                if (j > i) link(i, j);
    }
    QHash<int, QVector<int>> groups;
    for (int i = 0; i < activeTotal; ++i) groups[findRoot(i)].append(i);

    struct Bundle {
        QString label;
        QStringList lanes;
        QString lowestId;
        QJsonArray items;
        int size = 0;
    };
    QVector<Bundle> bundles;

    QHash<QString, QVector<int>> shippedByToken;   // ANTS-7349
    for (int k = 0; k < shipped.size(); ++k)
        for (const QString &t : std::as_const(shipped[k].tokens)) shippedByToken[t].append(k);
    std::vector<int> shippedShared(static_cast<size_t>(shipped.size()), 0);
    QVector<int> shippedTouched;

    for (auto git = groups.constBegin(); git != groups.constEnd(); ++git) {
        QVector<int> members = git.value();
        // Items sorted by id asc → byte-stable (union-find order is
        // otherwise unspecified). members.first() is then the lowest id.
        std::sort(members.begin(), members.end(), [&](int a, int b) {
            return rcRoadmapIdLess(active[a].id, active[b].id);
        });
        const int size = members.size();

        QJsonArray itemsArr;
        for (int mi : members) {
            const Item &m = active[mi];
            QJsonObject io;
            io["id"] = m.id;
            io["status"] = m.status;
            io["headline_oneline"] = m.headlineOneline;
            QStringList ml = m.lanes;
            std::sort(ml.begin(), ml.end());   // per-item lanes asc (verbatim)
            QJsonArray mla;
            for (const QString &l : ml) mla.append(l);
            io["lanes"] = mla;
            // Refinement 1 — possibly_resolved_by (max ✅ Jaccard ≥ 0.60).
            // ANTS-7349 — scored only against the ✅ items sharing at least
            // 2 tokens: rcHeadlineJaccard returns -1 below that floor.
            double best = -1.0;
            QString bestId;
            shippedTouched.clear();
            for (const QString &t : std::as_const(m.tokens)) {
                for (const int k : shippedByToken.value(t))
                    if (shippedShared[size_t(k)]++ == 0) shippedTouched.append(k);
            }
            // The all-items walk's order, so a tie the id order cannot
            // break resolves the same way.
            std::sort(shippedTouched.begin(), shippedTouched.end());
            for (const int k : std::as_const(shippedTouched)) {
                const bool candidate = shippedShared[size_t(k)] >= 2;
                shippedShared[size_t(k)] = 0;
                if (!candidate) continue;
                const Shipped &s = shipped[k];
                const double j = rcHeadlineJaccard(m.tokens, s.tokens);
                if (j >= 0.60 &&
                    (j > best || (j == best && rcRoadmapIdLess(s.id, bestId)))) {
                    best = j;
                    bestId = s.id;
                }
            }
            if (!bestId.isEmpty()) {
                io["possibly_resolved_by"] = bestId;
                // The dup detector's rounding (rcComputePossibleDuplicates)
                // so the score is byte-identical + stable (INV-11).
                io["possibly_resolved_score"] =
                    static_cast<int>(std::lround(best * 100.0));
            }
            // Refinement 2 — gate_note / blocked.
            const QString gate = rcExtractGateNote(m.body);
            if (!gate.isEmpty()) {
                io["gate_note"] = gate;
                io["blocked"] = true;
            }
            itemsArr.append(io);
        }

        // bundle_label: shared tokens (label stop-words dropped) in
        // ≥ ceil(size/2) members, sorted (freq desc, token asc), first 3.
        QHash<QString, int> tokFreq;
        for (int mi : members) {
            // ANTS-4088 — one vote per member, counted on the CLEANED token:
            // stripping can collapse two raw tokens of the same member
            // (`"most"` and `most`) onto one key, which would otherwise let a
            // single member vote twice and clear the majority gate alone.
            QSet<QString> counted;
            for (const QString &t : std::as_const(active[mi].tokens)) {
                const QString c = labelToken(t);
                if (c.isEmpty() || counted.contains(c)) continue;
                counted.insert(c);
                tokFreq[c] += 1;
            }
        }
        const int need = (size + 1) / 2;   // ceil(size/2)
        QStringList qualifying;
        for (auto t = tokFreq.constBegin(); t != tokFreq.constEnd(); ++t) {
            if (t.value() >= need && !labelStops.contains(t.key())) {
                qualifying.append(t.key());
            }
        }
        QString label;
        if (!qualifying.isEmpty()) {
            std::sort(qualifying.begin(), qualifying.end(),
                      [&](const QString &a, const QString &b) {
                          const int fa = tokFreq.value(a), fb = tokFreq.value(b);
                          if (fa != fb) return fa > fb;   // freq desc
                          return a < b;                    // token asc
                      });
            QStringList top;
            for (int k = 0; k < qualifying.size() && k < 3; ++k) {
                top.append(qualifying[k]);
            }
            label = top.join(QLatin1Char(' '));
        } else {
            // Fallback — most-common lane (case-folded tally, tie-break
            // ascending case-folded key); else lowest member id.
            QHash<QString, int> laneFreq;
            for (int mi : members) {
                for (const QString &l : std::as_const(active[mi].lanes)) {
                    laneFreq[l.toLower()] += 1;
                }
            }
            if (!laneFreq.isEmpty()) {
                QString bestLane;
                int bestCnt = -1;
                for (auto l = laneFreq.constBegin(); l != laneFreq.constEnd(); ++l) {
                    if (l.value() > bestCnt ||
                        (l.value() == bestCnt && l.key() < bestLane)) {
                        bestCnt = l.value();
                        bestLane = l.key();
                    }
                }
                label = bestLane;
            } else {
                label = active[members.first()].id;
            }
        }

        // lanes union — distinct, case-sensitive verbatim, sorted asc.
        QSet<QString> laneUnion;
        for (int mi : members) {
            for (const QString &l : std::as_const(active[mi].lanes)) laneUnion.insert(l);
        }
        QStringList laneList(laneUnion.begin(), laneUnion.end());
        std::sort(laneList.begin(), laneList.end());

        Bundle b;
        b.label = label;
        b.lanes = laneList;
        b.lowestId = active[members.first()].id;
        b.items = itemsArr;
        b.size = size;
        bundles.append(b);
    }

    // Sort bundles: size desc, tie-break lowest member id asc (this
    // already places 1-item bundles last).
    std::sort(bundles.begin(), bundles.end(),
              [](const Bundle &a, const Bundle &b) {
                  if (a.size != b.size) return a.size > b.size;
                  return rcRoadmapIdLess(a.lowestId, b.lowestId);
              });

    // Whole-bundle measure loop: stop before the first bundle that would
    // cross the soft cap; emitted bundles stay intact (INV-12, never
    // item-split). Always keep ≥1 bundle so a non-empty active set never
    // returns an empty bundles[] purely from the cap.
    QJsonArray bundlesArr;
    bool truncated = false;
    int runningBytes = 0;
    for (const Bundle &b : bundles) {
        QJsonObject bo;
        bo["bundle_label"] = b.label;
        QJsonArray la;
        for (const QString &l : b.lanes) la.append(l);
        bo["lanes"] = la;
        bo["size"] = b.size;
        bo["items"] = b.items;
        const int sz =
            QJsonDocument(bo).toJson(QJsonDocument::Compact).size();
        if (!bundlesArr.isEmpty() && runningBytes + sz > softCapBytes) {
            truncated = true;
            break;
        }
        bundlesArr.append(bo);
        runningBytes += sz;
    }

    QJsonObject out;
    out["ok"] = true;
    out["mode"] = QStringLiteral("bundles");
    out["active_total"] = activeTotal;
    out["bundle_count"] = bundlesArr.size();
    // ANTS-2155 — under truncation `bundle_count` is the EMITTED count;
    // total_bundle_count is the full pre-cap total so a caller can tell N
    // bundles were hidden (the old envelope made "173 active / 93 bundles"
    // read as if clustering had happened when it hadn't).
    out["total_bundle_count"] = bundles.size();
    out["bundles_omitted"] = static_cast<int>(bundles.size()) - bundlesArr.size();
    out["truncated"] = truncated;
    // ANTS-3388 — distinguish "grouped into all-singletons" (clustering ran
    // but nothing merged) from "found real clusters". True ⟺ no bundle in the
    // full pre-cap set reached size ≥ 2, so a caller never mistakes N size:1
    // bundles for a successful grouping. Measured over `bundles` (not the
    // cap-truncated `bundlesArr`), and vacuously true for an empty active set.
    bool anyCluster = false;
    for (const Bundle &b : bundles)
        if (b.size >= 2) { anyCluster = true; break; }
    out["no_clusters_found"] = !anyCluster;
    out["bundles"] = bundlesArr;
    return out;
}

// ------------------------------------------------------- ANTS-4119 / 4993 --
// roadmap_query mode:"sources". The `source` prefix filter needs a prefix,
// and the column is free text with no closed set, so a caller guessed one.
// This lists the vocabulary: each value (or its stem, the value with the first
// date and everything after it removed) with its open and shipped counts.
namespace {

QString rcSourceStem(const QString &source) {
    static const QRegularExpression kDate(QStringLiteral("\\d{4}-\\d{2}-\\d{2}"));
    const auto m = kDate.match(source);
    QString stem = m.hasMatch() ? source.left(m.capturedStart()) : source;
    while (!stem.isEmpty() && (stem.back().isSpace() || stem.back() == QLatin1Char('-')
                               || stem.back() == QLatin1Char('(')))
        stem.chop(1);
    return stem;
}

void rcEmitSourcesRollup(QJsonObject &out, const QJsonArray &bullets,
                         const QString &group, int limit) {
    struct Counts { int active = 0, shipped = 0, total = 0; };
    QHash<QString, Counts> by;
    for (const auto &v : bullets) {
        const QJsonObject b = v.toObject();
        const QString src = b.value(QStringLiteral("source")).toString().trimmed();
        Counts &c = by[group == QLatin1String("exact") ? src : rcSourceStem(src)];
        const RcStatusClass sc =
            rcStatusClass(b.value(QStringLiteral("status")).toString());
        if (sc.active) ++c.active;
        else if (sc.shipped) ++c.shipped;
        ++c.total;
    }
    QStringList keys = by.keys();
    std::sort(keys.begin(), keys.end(), [&by](const QString &a, const QString &b) {
        const Counts &x = by[a], &y = by[b];
        if (x.active != y.active) return x.active > y.active;
        if (x.total != y.total)   return x.total > y.total;
        return a < b;
    });
    // 200 by default: a whole-project exact listing runs to thousands of values,
    // and the count beside it says how many were left out. ANTS-7273 — a
    // caller's limit is capped as the list path caps it.
    const int cap = limit > 0 ? std::min(limit, PaginationEngine::kMaxLimit) : 200;
    QJsonArray rows;
    for (int i = 0; i < keys.size() && i < cap; ++i) {
        const Counts &c = by[keys.at(i)];
        QJsonObject r;
        r[QStringLiteral("source")]        = keys.at(i);
        r[QStringLiteral("active_count")]  = c.active;
        r[QStringLiteral("shipped_count")] = c.shipped;
        r[QStringLiteral("total_count")]   = c.total;
        rows.append(r);
    }
    out[QStringLiteral("ok")]             = true;
    out[QStringLiteral("mode")]           = QStringLiteral("sources");
    out[QStringLiteral("group")]          = group;
    out[QStringLiteral("sources")]        = rows;
    out[QStringLiteral("distinct_count")] = int(keys.size());
    out[QStringLiteral("items_counted")]  = int(bullets.size());
    if (keys.size() > cap) out[QStringLiteral("truncated")] = true;
}

}  // namespace

// ---------------------------------------------------------------- ANTS-4501 --
// roadmap_query mode:"report". Spec: docs/specs/ANTS-4501-roadmap-report.md.
//
// Its own builder, on the mode:"bundles" precedent above. It returns
// QJsonObject, as the bundles builder does — RoadmapQueryCall::report wraps it.
//
// INV-10: this writes nothing. No row, no file, no migration, no id
// allocation — every call below is a const reader on the store.
namespace {

// § 2.4 — every bucket is half-open [start, next_start), so an item falls in
// exactly one at each granularity (INV-8). Returned as the pair rather than a
// width, because a month and a year have no fixed width and computing one is
// where an off-by-one day enters.
struct RcBucket { QDate from, untilExclusive; };

RcBucket rcDayBucket(const QDate &d)   { return {d, d.addDays(1)}; }
RcBucket rcWeekBucket(const QDate &d)  {
    // ISO-8601, Monday-start. Qt's dayOfWeek() is already 1=Monday..7=Sunday,
    // so this needs no remapping — stated because the C library's tm_wday is
    // 0=Sunday and mixing the two is the usual defect here.
    return {d.addDays(-(d.dayOfWeek() - 1)), d.addDays(-(d.dayOfWeek() - 1) + 7)};
}
RcBucket rcMonthBucket(const QDate &d) {
    const QDate first(d.year(), d.month(), 1);
    return {first, first.addMonths(1)};
}
RcBucket rcYearBucket(const QDate &d)  {
    const QDate first(d.year(), 1, 1);
    return {first, first.addYears(1)};
}

QJsonObject rcWindowObj(const RoadmapStore::WindowCounts &w) {
    QJsonObject o;
    o[QStringLiteral("closed")] = w.closed;
    o[QStringLiteral("added")]  = w.added;
    o[QStringLiteral("net")]    = w.net();     // § 2.4 — added - closed
    return o;
}

// -1 medians mean "no sample" and must not serialise as a number a caller
// would read as zero days. Null is the honest JSON for it, and `sample` beside
// it is what INV-9 requires either way.
QJsonValue rcDaysOrNull(int days) {
    return days < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(days);
}

QJsonObject rcSpreadObj(const RoadmapStore::DaySpread &s, bool withOldest) {
    QJsonObject o;
    o[QStringLiteral("median_days")] = rcDaysOrNull(s.medianDays);
    if (withOldest) {
        o[QStringLiteral("oldest_days")] = rcDaysOrNull(s.oldestDays);
        o[QStringLiteral("over_90")]     = s.over90;
    }
    o[QStringLiteral("sample")] = s.sample;    // INV-9 — never the population
    return o;
}

// ANTS-5516 — mode:"ledger": in-progress items nobody has touched for
// `stale_days` (default 14), and commits in `range` (default: newest stable
// tag..HEAD) whose subject and body name no roadmap id. `out` arrives carrying the
// verb's envelope keys; a refusal returns it with ok:false.
QJsonObject rcLedgerEnvelope(const QJsonObject &req, RoadmapStore *store,
                             const QString &callerCanonical, QJsonObject out) {
    const auto refuse = [&out](const QString &code, const QString &msg) {
        out["ok"] = false;
        out["code"] = code;
        out["error"] = msg;
        return out;
    };
    constexpr int kCommitCap = 500;
    int staleDays = 14;
    if (req.contains(QStringLiteral("stale_days"))) {
        const QJsonValue v = req.value(QStringLiteral("stale_days"));
        if (!v.isDouble() || v.toDouble() < 1 || v.toDouble() != std::floor(v.toDouble()))
            return refuse(QStringLiteral("bad_args"),
                          QStringLiteral("stale_days must be an integer >= 1"));
        // toInt() turns a value past INT_MAX into 0, which would mark every
        // item stale (ANTS-6734); past INT_MAX days nothing is stale anyway.
        staleDays = int(std::min(v.toDouble(), double(INT_MAX)));
    }
    QString range = req.value(QStringLiteral("range")).toString().trimmed();
    // A range is passed to git as one argument; a leading '-' would be read as
    // an option.
    static const QRegularExpression rangeShape(QStringLiteral("^[A-Za-z0-9_./~^@{}-]+$"));
    if (!range.isEmpty() &&
        (range.startsWith(QLatin1Char('-')) || !rangeShape.match(range).hasMatch()))
        return refuse(QStringLiteral("bad_args"),
                      QStringLiteral("range must be a git revision range such as "
                                     "v0.7.114..HEAD"));
    if (!store)
        return refuse(QStringLiteral("store_unavailable"),
                      QStringLiteral("roadmap store unavailable"));
    if (callerCanonical.isEmpty())
        return refuse(QStringLiteral("caller_cwd_required"),
                      QStringLiteral("ledger mode needs caller_cwd to resolve the project"));
    const QString root = rcProjectRootFor(callerCanonical);
    QString err;
    const auto row = store->readProjectByRoot(root, &err);
    if (!row)
        return refuse(QStringLiteral("project_not_registered"),
                      err.isEmpty() ? QStringLiteral("project is not in the roadmap "
                                                     "store: %1 — run roadmap_migrate "
                                                     "first").arg(callerCanonical)
                                    : err);

    // Stale in-progress items. The status list is one query; the few
    // in-progress rows are then read for their headline and date.
    const auto all = store->itemsForDateBackfill(row->projectId, &err);
    if (!all) return refuse(QStringLiteral("store_error"), err);
    QVector<RoadmapLedger::InProgressItem> inProgress;
    for (const RoadmapStore::DateTarget &t : *all) {
        if (t.status != QLatin1String("in-progress")) continue;
        const auto item = store->readItem(t.itemPk, &err);
        if (!item) return refuse(QStringLiteral("store_error"), err);
        inProgress.push_back({t.id, item->headline, item->lastModified});
    }
    const QDate today = RoadmapClock::today();
    QJsonArray staleRows;
    for (const RoadmapLedger::StaleItem &s :
         RoadmapLedger::staleInProgress(inProgress, today, staleDays)) {
        QJsonObject o;
        o[QStringLiteral("id")]            = s.id;
        o[QStringLiteral("headline")]      = s.headline;
        o[QStringLiteral("last_modified")] = s.lastModified;
        o[QStringLiteral("days")]          = s.days < 0 ? QJsonValue(QJsonValue::Null)
                                                        : QJsonValue(s.days);
        staleRows.append(o);
    }
    out[QStringLiteral("stale_days")]        = staleDays;
    out[QStringLiteral("in_progress_count")] = int(inProgress.size());
    out[QStringLiteral("stale_in_progress")] = staleRows;

    // Commits naming no id. Not a repository: said, not refused, since the
    // stale half above still answered.
    const bool rangeGiven = !range.isEmpty();
    if (!rangeGiven) {
        const GitWrap::Result tags = GitWrap::run(
            root, {QStringLiteral("for-each-ref"),
                   QStringLiteral("--format=%(refname:short)"),
                   QStringLiteral("refs/tags")});
        const QString tag = (tags.started && tags.exitCode == 0)
            ? RoadmapLedger::newestStableTag(tags.stdoutBytes) : QString();
        range = tag.isEmpty() ? QStringLiteral("HEAD") : tag + QStringLiteral("..HEAD");
    }
    // ANTS-7808 — on a cold disk this log took 4.9 to 5.1 s over Vestige's 516
    // commits (measured 2026-12-17), against run()'s 5 s budget.
    constexpr int kLogBudgetMs = 30000;
    const GitWrap::Result log = GitWrap::runWithin(
        root, {QStringLiteral("log"), QStringLiteral("--no-merges"),
               QStringLiteral("-n"), QString::number(kCommitCap + 1),
               QStringLiteral("-z"), QString::fromLatin1(RoadmapLedger::kLogFormat), range,
               QStringLiteral("--")},
        GitWrap::kStdoutCapBytes, kLogBudgetMs, false);
    out[QStringLiteral("range")] = range;
    // ANTS-7808 — a range git rejects inside a repository is the caller's
    // mistake, so it is refused rather than tucked into commits_skipped.
    if (rangeGiven && log.started && !log.timedOut && !log.crashed && log.exitCode != 0 &&
        GitWrap::run(root, {QStringLiteral("rev-parse"), QStringLiteral("--git-dir")})
                .exitCode == 0)
        return refuse(QStringLiteral("bad_args"),
                      QStringLiteral("git log rejected range %1: %2")
                          .arg(range, GitWrap::failureReason(log)));
    if (!log.started || log.exitCode != 0) {
        out[QStringLiteral("commits_skipped")] =
            QStringLiteral("git log failed: ") + GitWrap::failureReason(log);  // ANTS-7245
    } else {
        // One NUL-ended record a commit (-z).
        int checked = int(log.stdoutBytes.count('\0'));
        const bool truncated = checked > kCommitCap;
        QByteArray body = log.stdoutBytes;
        if (truncated) {
            // Drop the probe record: it says only that more exist.
            body.truncate(body.lastIndexOf('\0', body.size() - 2) + 1);
            checked = kCommitCap;
        }
        // The file is read only when neither the project nor the store says.
        auto roadmap = RoadmapSource::RoadmapText::fromFile(rcdetail::findRoadmapUnder(root));
        const QString prefix = rcdetail::rlStoreCounterPrefix(
            *store, row->projectId, QString(), roadmap, root);
        QJsonArray rows;
        for (const RoadmapLedger::Commit &c : RoadmapLedger::commitsWithoutId(body, prefix)) {
            QJsonObject o;
            o[QStringLiteral("sha")]     = c.sha;
            o[QStringLiteral("subject")] = c.subject;
            rows.append(o);
        }
        out[QStringLiteral("commits_checked")]    = checked;
        out[QStringLiteral("commits_without_id")] = rows;
        if (truncated) out[QStringLiteral("commits_truncated")] = true;

        // ANTS-7868 — the ids those commits name, each with its first and last
        // commit date; the ones the store does not hold; and the items the
        // store shipped after the oldest commit's day that no commit names.
        // That day is left out: the commit cap or the range start can cut it
        // part-way, and an item shipped by a commit not read is not unnamed.
        QSet<QString> storeIds;
        for (const RoadmapStore::DateTarget &t : *all) storeIds.insert(t.id);
        QSet<QString> named;
        QJsonArray cited, notInStore;
        for (const RoadmapLedger::CitedId &c : RoadmapLedger::citedIds(body, prefix)) {
            named.insert(c.id);
            QJsonObject o;
            o[QStringLiteral("id")]      = c.id;
            o[QStringLiteral("first")]   = c.first;
            o[QStringLiteral("last")]    = c.last;
            o[QStringLiteral("commits")] = c.commits;
            cited.append(o);
            if (!storeIds.contains(c.id)) notInStore.append(c.id);
        }
        out[QStringLiteral("cited_ids")]        = cited;
        out[QStringLiteral("ids_not_in_store")] = notInStore;
        const QDate since =
            QDate::fromString(RoadmapLedger::oldestDate(body), Qt::ISODate).addDays(1);
        if (since.isValid()) {
            if (const auto shipped = store->idsShippedInWindow(
                    row->projectId, since, today.addDays(1), &err)) {
                QJsonArray unnamed;
                for (const QString &id : *shipped)
                    if (!named.contains(id)) unnamed.append(id);
                out[QStringLiteral("shipped_since")] = since.toString(Qt::ISODate);
                out[QStringLiteral("shipped_without_commit")] = unnamed;
            }
        }
    }
    out[QStringLiteral("ok")]   = true;
    out[QStringLiteral("mode")] = QStringLiteral("ledger");
    return out;
}

}  // namespace

QJsonObject RemoteControl::buildRoadmapReportEnvelope(
        RoadmapStore &store, std::optional<qint64> projectId, const QDate &today,
        const QDate &since, const QDate &until, QString *error) {
    QJsonObject out;

    const auto counts = store.reportCounts(projectId, error);
    if (!counts)
        return {};

    QJsonObject byStatus;
    for (auto it = counts->byStatus.constBegin(); it != counts->byStatus.constEnd(); ++it)
        byStatus[it.key()] = it.value();
    QJsonObject byKind;
    for (auto it = counts->byKind.constBegin(); it != counts->byKind.constEnd(); ++it)
        byKind[it.key()] = it.value();

    // § 2.5 — `open` is an ENUMERATION (planned + in-progress + considered),
    // never `status != 'shipped'`. The schema's CHECK admits `dropped`, and the
    // two forms disagree about it: a dropped item is not outstanding work.
    // `dropped` appears in totals.items and by_status and in no other figure,
    // so totals.items is the sum of by_status and open is that sum less
    // `shipped` and `dropped`.
    const int openCount = counts->byStatus.value(QStringLiteral("planned"))
                        + counts->byStatus.value(QStringLiteral("in-progress"))
                        + counts->byStatus.value(QStringLiteral("considered"));

    QJsonObject totals;
    totals[QStringLiteral("items")]       = counts->items;
    totals[QStringLiteral("open")]        = openCount;
    totals[QStringLiteral("in_progress")] = counts->byStatus.value(
                                                QStringLiteral("in-progress"));
    totals[QStringLiteral("shipped")]     = counts->byStatus.value(
                                                QStringLiteral("shipped"));

    // § 2.4 — `since` replaces the whole periods object with one entry, so a
    // caller never has to tell an absent bucket from an empty one. The window
    // is [since, until), half-open at the top like every standard bucket, and
    // `until` defaults to tomorrow's boundary so the default window includes
    // today.
    QJsonObject periods;
    if (since.isValid()) {
        const QDate hi = until.isValid() ? until : today.addDays(1);
        const auto w = store.countInWindow(projectId, since, hi, error);
        if (!w) return {};
        periods[QStringLiteral("since")] = rcWindowObj(*w);
    } else {
        const struct { const char *key; RcBucket b; } buckets[] = {
            {"day",   rcDayBucket(today)},
            {"week",  rcWeekBucket(today)},
            {"month", rcMonthBucket(today)},
            {"year",  rcYearBucket(today)},
        };
        for (const auto &e : buckets) {
            const auto w = store.countInWindow(projectId, e.b.from,
                                               e.b.untilExclusive, error);
            if (!w) return {};
            periods[QLatin1String(e.key)] = rcWindowObj(*w);
        }
    }

    // INV-1 — a periods block is NEVER emitted without the coverage block over
    // the same population. Written next to the emission rather than documented
    // elsewhere: the natural SQL is `WHERE shipped IS NOT NULL`, which reports
    // the survivors as the answer and turns a 2% sample into a confident total.
    QJsonObject coverage;
    coverage[QStringLiteral("shipped_dated")]   = counts->shippedDated;
    coverage[QStringLiteral("shipped_undated")] = counts->shippedUndated;
    coverage[QStringLiteral("created_dated")]   = counts->createdDated;
    coverage[QStringLiteral("created_undated")] = counts->createdUndated;

    const auto age = store.ageOfOpen(projectId, today, error);
    if (!age) return {};
    const auto ttc = store.timeToClose(projectId, error);
    if (!ttc) return {};

    out[QStringLiteral("ok")]            = true;
    out[QStringLiteral("mode")]          = QStringLiteral("report");
    out[QStringLiteral("scope")]         = projectId ? QStringLiteral("project")
                                                     : QStringLiteral("all");
    out[QStringLiteral("generated_for")] = today.toString(QStringLiteral("yyyy-MM-dd"));
    out[QStringLiteral("totals")]        = totals;
    out[QStringLiteral("by_status")]     = byStatus;
    out[QStringLiteral("by_kind")]       = byKind;
    // ANTS-5406 — kinds the import defaulted, beside the recorded ones.
    out[QStringLiteral("kind_not_recorded")] = counts->kindNotRecorded;
    out[QStringLiteral("periods")]       = periods;
    out[QStringLiteral("coverage")]      = coverage;
    out[QStringLiteral("age_open")]      = rcSpreadObj(*age, /*withOldest=*/true);
    out[QStringLiteral("time_to_close")] = rcSpreadObj(*ttc, /*withOldest=*/false);
    return out;
}

namespace {

// ANTS-4818 — the drift stamp, once, so the list path and mode:"report"
// cannot answer one check_sync differently. Returns true when a measurement
// was actually taken, which is what `sync_checked` reports.
bool rcStampDriftFields(QJsonObject &out, RoadmapStore &store, qint64 pid,
                        const QString &root, const QString &path) {
    const auto d = RoadmapWrite::measureDrift(store, pid, root, path);
    if (!d) return false;
    out[QStringLiteral("file_in_sync")] = (d->total == 0);
    if (d->total > 0) {
        // Rides the true arm only, like the write side's discarded_* fields:
        // on a healthy project every count is zero, and zeros emitted on
        // every check are fields nobody reads.
        out[QStringLiteral("drift_lines")]    = d->total;
        out[QStringLiteral("drift_restyled")] = d->restyled;
        if (d->repunctuated > 0)
            out[QStringLiteral("drift_repunctuated")] = d->repunctuated;
        if (d->restructured > 0)                           // ANTS-4965
            out[QStringLiteral("drift_restructured")] = d->restructured;
        out[QStringLiteral("drift_lost")]     = d->lost;
        if (d->gained > 0)                                 // ANTS-5350
            out[QStringLiteral("drift_gained")] = d->gained;
        if (!d->lostText.isEmpty())
            out[QStringLiteral("drift_lost_text")] =
                QJsonArray::fromStringList(d->lostText);
        // ANTS-5382 — which lines, not just how many. A side with no line is
        // omitted rather than emitted empty.
        QJsonArray sample;
        for (const auto &[file, render] : d->sample) {
            QJsonObject row;
            if (!file.isEmpty())   row[QStringLiteral("file")]   = file;
            if (!render.isEmpty()) row[QStringLiteral("render")] = render;
            sample.append(row);
        }
        if (!sample.isEmpty()) out[QStringLiteral("drift_sample")] = sample;
        if (d->headerOnly) out[QStringLiteral("drift_header_only")] = true;
        out[QStringLiteral("drift_cause")] = d->cause;   // ANTS-5381
    }
    return true;
}

// ANTS-4730, ANTS-7273 — check_sync's one answer for the list path, report and
// ledger: `sync_checked` is present whenever check_sync was asked, and true
// only where a measurement was taken. Its absence means nobody asked.
void rcAnswerCheckSync(QJsonObject &out, const QJsonObject &req, RoadmapStore *store,
                       std::optional<qint64> pid, const QString &root,
                       const QString &path) {
    if (!req.value(QStringLiteral("check_sync")).toBool()) return;
    out[QStringLiteral("sync_checked")] =
        store && pid && !root.isEmpty() && !path.isEmpty() &&
        rcStampDriftFields(out, *store, *pid, root, path);
}

// ANTS-5477 — shorten, then spill. A targeted fetch whose reply would be
// offloaded lost every body to the spill preview, though the caller had
// already bounded the rows. Re-elide the bodies with the same marker until the
// reply fits under the offload threshold; if it still does not fit at the
// floor, leave it for the spill. Headroom covers what the dispatcher appends
// after this (read hints, the etag nudge). Returns the cap applied, or 0.
// ANTS-5364 — `threshold` is the call's own (mcp::offloadThresholdFor), so a
// caller's max_body_bytes is not shrunk back under the default.
constexpr int kFitHeadroomBytes = 1024;
constexpr int kFitMinBodyCap    = 400;

// ANTS-7349 — a compact reply's size is its envelope with `bullets` empty,
// plus each row, plus a comma between rows. So the loop sizes each row once
// and, per pass, serialises again only the rows that pass shortened.
qint64 rcCompactBytes(const QJsonObject &o) {
    return QJsonDocument(o).toJson(QJsonDocument::Compact).size();
}

int rcShrinkBodiesToFit(QJsonObject &out, int cap, bool fromEnd,
                        qint64 threshold) {
    const qint64 budget = threshold - kFitHeadroomBytes;
    QJsonArray bullets = out.value(QStringLiteral("bullets")).toArray();
    QJsonObject envelope = out;
    envelope[QStringLiteral("bullets")] = QJsonArray();
    const qint64 envelopeBytes = rcCompactBytes(envelope);
    QList<qint64> rowBytes;
    for (const auto &v : std::as_const(bullets))
        rowBytes << rcCompactBytes(v.toObject());
    const auto bodyLength = [&bullets](qsizetype i) {
        return bullets.at(i).toObject().value(QStringLiteral("body")).toString().size();
    };
    qint64 bytes = envelopeBytes + qMax<qint64>(0, bullets.size() - 1);
    for (const qint64 b : std::as_const(rowBytes)) bytes += b;
    if (bytes < budget) return 0;
    int applied = 0;
    while (bytes >= budget && cap > kFitMinBodyCap) {
        int longBodies = 0;
        for (qsizetype i = 0; i < bullets.size(); ++i)
            if (bodyLength(i) > kFitMinBodyCap) ++longBodies;
        if (longBodies == 0) break;
        cap = qMax(kFitMinBodyCap,
                   cap - int((bytes - budget) / longBodies) - 64);
        QList<qsizetype> shortened;   // the rows rcCapBodyFields rewrites
        for (qsizetype i = 0; i < bullets.size(); ++i)
            if (bodyLength(i) > cap) shortened << i;
        rcCapBodyFields(bullets, cap, fromEnd);
        for (const qsizetype i : std::as_const(shortened)) {
            const qint64 now = rcCompactBytes(bullets.at(i).toObject());
            bytes += now - rowBytes[i];
            rowBytes[i] = now;
        }
        applied = cap;
    }
    if (applied > 0) out[QStringLiteral("bullets")] = bullets;
    return applied;
}

}  // namespace

// ANTS-6164 — one roadmap_query call: the request, the reply being built and
// the steps that fill it. Lives for the length of cmdRoadmapQuery(); one
// per call, so field order follows meaning, not size (ANTS-5454).
// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding)
struct RemoteControl::RoadmapQueryCall {
    RoadmapQueryCall(RemoteControl &owner, const QJsonObject &request)
        : rc(owner), req(request) {}

    RemoteControl &rc;
    const QJsonObject &req;
    QJsonObject out;   // the reply

    // The order of the steps; read this first.
    auto run() -> QJsonDocument;

    // --- Arguments. Each parse step fills its fields, or returns a refusal.
    auto parseStatus() -> std::optional<QJsonDocument>;
    auto parseTextFilters() -> std::optional<QJsonDocument>;
    auto parseKind() -> std::optional<QJsonDocument>;
    auto parseSource() -> std::optional<QJsonDocument>;
    auto parseFromReview() -> std::optional<QJsonDocument>;
    auto parsePriority() -> std::optional<QJsonDocument>;
    auto parseIdSelectors() -> std::optional<QJsonDocument>;
    auto parsePaging() -> std::optional<QJsonDocument>;
    auto parseMode() -> std::optional<QJsonDocument>;
    auto checkCombos() -> std::optional<QJsonDocument>;
    auto parseVersion() -> std::optional<QJsonDocument>;
    auto parseShippedWindow() -> std::optional<QJsonDocument>;
    void parseFlags();
    void readCallerRoot();

    QString filter;            // one status name, "all", or "set" for a list
    QStringList filterSet;
    QJsonValue filterEcho;
    QString sectionFilter;     // section_index's coarser view of the status
    QString section;
    QString queryArg;   // matched whole (ANTS-7297)
    QString queryEcho;  // queryArg capped and scrubbed for the reply
    mcp::QueryMode queryMode = mcp::QueryMode::Substring;
    bool queryHeadlineOnly = false;  // ANTS-7297 — skip the body
    QString bodyMatchArg;   // matched whole (ANTS-7297)
    QString bodyMatchEcho;  // capped and scrubbed for the reply
    bool bodyMatchActive = false;
    mcp::QueryMode bodyMatchMode = mcp::QueryMode::Substring;
    int bodyMatchContext = 0;  // ANTS-6996 — lines kept either side of a hit
    // ANTS-7809 — set by applyBodyMatch on a literal miss that reads as a
    // pattern; cmdRoadmapQuery returns it in place of the reply.
    std::optional<QJsonDocument> bodyMatchMissRefusal;
    QString kindArg;
    QStringList sourceArgs;
    int sourceFilteredOut = 0;
    std::optional<bool> fromReviewArg;   // unset: no filter
    int fromReviewFilteredOut = 0;
    QSet<int> priorityArgs;              // empty: no filter
    int priorityFilteredOut = 0;
    QString idArg;
    QStringList idsArg;
    QStringList idsArgInputOrder;   // INV-9 — first-occurrence ordering.
    int reqBodyCap = 0;
    bool singleIdFetch = false;
    int idBodyCap = 0;
    bool bodyCapClamped = false;
    int listBodyCap = 0;
    bool listCapClamped = false;
    bool callerPassedOffset = false;
    bool callerPassedLimit = false;
    int offsetArg = 0;
    int limitArg = -1;         // -1 = auto-pick
    bool hasModeArg = false;
    QString mode;
    QStringList bulletFields;
    QStringList bulletFieldsAvailable;
    QString sourceGroup;
    QString versionArg;
    bool wantShippedWindow = false;
    QDate shippedSince, shippedUntil;
    bool hasIncludeHeadersArg = false;
    bool includeSectionHeaders = false;
    bool hasIncludeNarratorsArg = false;
    bool includeNarratorBullets = false;
    bool hasIncludeBodyArg = false;
    bool includeBody = false;
    QString callerRaw;
    QString callerCanonical;   // empty when the caller named no cwd

    // --- Row filters and reply notes the modes share.
    bool keepStatus(const QString &s);
    void applyBodyMatch(QJsonArray &arr, bool dropMisses = false);
    void applyQueryFilter(QJsonArray &arr);
    void applyKindFilter(QJsonArray &arr);
    void applySourceFilter(QJsonArray &arr);
    void applyFromReviewFilter(QJsonArray &arr);
    void applyPriorityFilter(QJsonArray &arr);
    void echoSourceFilters();
    void echoPriorityFilter();
    void announceListCap(QJsonObject &reply);
    void shrinkToFit(QJsonObject &reply);
    void pageToFit();
    void projectAndReportBulletFields(QJsonArray &arr);
    static bool isRollupBullet(const QJsonValue &v);
    static bool isNarratorBullet(const QJsonValue &v);
    bool shouldDropUnnumbered(const QJsonValue &v);

    // --- The store-only modes.
    auto ledger() -> QJsonDocument;
    auto report() -> QJsonDocument;

    // --- The roadmap file and RemoteControl's bullet cache.
    auto resolveRoadmapFile() -> std::optional<QJsonDocument>;
    auto refuseRoadmapSource(RoadmapSource::ReadError srcWhy,
                             const QString &srcErr) -> QJsonDocument;
    void stampRoadmapSource();
    void openTextAndCheckSync();
    auto readFailed() -> QJsonDocument;
    auto refillCache() -> std::optional<QJsonDocument>;
    qint64 fileMaxDeclaredId(const QString &prefix);
    auto loadBulletCache() -> std::optional<QJsonDocument>;
    auto fillBulletsIfCold() -> std::optional<QJsonDocument>;
    auto fillIndexIfCold() -> std::optional<QJsonDocument>;
    auto refuseUnrecognisedFormat() -> std::optional<QJsonDocument>;

    QString path;
    QFileInfo fi;
    qint64 mtime = 0;
    qint64 nowMs = 0;
    bool fresh = false;        // the cache already holds this file
    std::optional<RoadmapSource::RoadmapText> textHolder;
    // run() calls openTextAndCheckSync(), which fills textHolder, before
    // every method that reads it.
    RoadmapSource::RoadmapText &loadedText() { return *textHolder; }  // NOLINT(bugprone-unchecked-optional-access)

    // --- One method per mode or path; each returns the finished reply.
    auto sectionIndex() -> QJsonDocument;
    // section_index's steps after the tallies, in the order it runs them.
    auto buildSectionRows(const QHash<QString, RoadmapIndex::SectionCounts> &direct,
                          const QHash<QString, RoadmapIndex::SectionCounts> &rolled,
                          bool useRawPredicate, QJsonArray &legacyFormatSections)
        -> QJsonArray;
    void warnOnEmptySectionIndex(const QJsonArray &sections);
    void filterSectionsByQuery(QJsonArray &sections);
    void emitSectionPage(const QJsonArray &sections);
    void emitSectionIndexHints(const QJsonArray &legacyFormatSections,
                               bool useRawPredicate, int rawActiveTotal,
                               int rawShippedTotal);
    auto bundles() -> QJsonDocument;
    auto sectionOrVersion() -> QJsonDocument;
    auto byId() -> QJsonDocument;
    auto byIds() -> QJsonDocument;
    auto list() -> QJsonDocument;
    auto exportAll() -> QJsonDocument;   // ANTS-7901 — mode:"export"
    auto exportNarrowingArgs() const -> QStringList;

    struct ListCounts { int beforeIdPrune = 0; int idBearing = 0; };
    auto pruneAndFilter(QJsonArray &filtered) -> ListCounts;
    void emitBulletPage(QJsonArray &filtered, const ListCounts &n, bool inSection);
    void attachLinks(QJsonArray &arr);
    void shapeTargetedRows(QJsonArray &matches);
    // ANTS-7350 — the ids a list or id/ids reply returns, read before a
    // projection can drop `id`; emitScopedDuplicateIds() scopes
    // duplicate_ids to them. The section path fills it too but scopes by
    // section (rcFilterDuplicateIdsForSection), so it never reads it.
    QSet<QString> emittedIds;
    QStringList emittedOrder;   // the same ids in row order, for pageToFit()
    void noteEmittedIds(const QJsonArray &rows);
    void emitScopedDuplicateIds();
};

// ANTS-6241 — the modes that answer with something other than item rows. A
// row-shaping or row-filtering argument (bullet_fields, body_match, version)
// is refused under them rather than ignored. headline_only emits rows, but
// owns their shape and carries no body, so those two checks name it too.
namespace {
bool modeEmitsRows(const QString &mode) {
    return mode != QLatin1String("section_index") && mode != QLatin1String("bundles")
        && mode != QLatin1String("report") && mode != QLatin1String("sources")
        && mode != QLatin1String("ledger");
}

// A kind's canonical spelling: lowercase, with an alias mapped to its value.
QString foldedKind(const QString &kind) {
    const QString lower = kind.trimmed().toLower();
    const QString mapped = RoadmapParse::mappedKind(lower);
    return mapped.isEmpty() ? lower : mapped;
}
}  // namespace

// ANTS-1117 v1: roadmap-query — parse the active tab's ROADMAP.md
// (cached on mtime; INV-10 rate-limit) into a structured bullet
// stream for Claude. Returns the unified `{ok, error, code}` shape
// when no roadmap is loaded for the active tab.
//
// ANTS-1247: accepts optional `req.status` filter
// ("all"/"active"/"shipped", case-insensitive). The cache continues
// to hold the FULL unfiltered array; filtering happens at response
// build time over the cached entries (sub-ms walk).
QJsonDocument RemoteControl::cmdRoadmapQuery(const QJsonObject &req) {  // ANTS-1247-INV-1
    RoadmapQueryCall call(*this, req);
    const QJsonDocument reply = call.run();
    return call.bodyMatchMissRefusal.value_or(reply);
}

// Trailing return types from here to the end of the verb: the tests that
// read this file take the verb's text to end at the next line that starts
// `QJsonDocument RemoteControl::`.
auto RemoteControl::RoadmapQueryCall::run() -> QJsonDocument {
    // Arguments, in the order their refusals have always been checked. Two
    // of these steps leave an echo in `out` that every later reply carries:
    // checkCombos writes `body_match`, parseVersion writes `version`.
    if (auto r = parseStatus()) return *r;
    if (auto r = parseTextFilters()) return *r;
    if (auto r = parseKind()) return *r;
    if (auto r = parseSource()) return *r;
    if (auto r = parseFromReview()) return *r;
    if (auto r = parsePriority()) return *r;
    if (auto r = parseIdSelectors()) return *r;
    if (auto r = parsePaging()) return *r;
    if (auto r = parseMode()) return *r;
    if (auto r = checkCombos()) return *r;
    if (auto r = parseVersion()) return *r;
    if (auto r = parseShippedWindow()) return *r;
    parseFlags();
    readCallerRoot();

    // The two modes that read the store and never the roadmap file.
    if (mode == QLatin1String("ledger")) return ledger();
    if (mode == QLatin1String("report")) return report();

    // Every mode below reads the file's cached bullets. After these three
    // steps `out` also holds the backend stamp (`source`, `file_ahead_of_store`
    // and its two ids) and, when check_sync was asked, the sync fields.
    if (auto r = resolveRoadmapFile()) return *r;
    openTextAndCheckSync();
    if (!fresh)
        if (auto r = refillCache()) return *r;

    if (mode == QLatin1String("export")) return exportAll();
    if (mode == QLatin1String("section_index")) return sectionIndex();
    if (mode == QLatin1String("bundles")) return bundles();
    if (!section.isEmpty() || !versionArg.isEmpty()) return sectionOrVersion();
    if (auto r = fillBulletsIfCold()) return *r;
    if (auto r = refuseUnrecognisedFormat()) return *r;
    if (!idArg.isEmpty()) return byId();
    if (!idsArg.isEmpty()) return byIds();
    return list();   // mode bullets, headline_only or sources
}

auto RemoteControl::RoadmapQueryCall::parseStatus() -> std::optional<QJsonDocument> {
    // ANTS-6365 — an argument sent under two of its names is refused.
    for (const QJsonObject &clash :
         {aliasClash(req, "roadmap_query", {"status", "filter"}),
          aliasClash(req, "roadmap_query", {"query", "q"}),
          aliasClash(req, "roadmap_query", {"limit", "max_results"})})
        if (!clash.isEmpty()) return QJsonDocument(clash);

    // ANTS-1247-INV-4: case-insensitive status parse; canonicalise
    // to lowercase. Anchor: filter parse.
    // ANTS-3698 — `filter` is accepted as an alias for `status`. The envelope
    // has always echoed the applied lifecycle as `filter`, so a caller who
    // reads a response and hand-writes the next call sends `filter:"active"` —
    // which was an unrecognised arg, silently dropped, and answered with the
    // FULL set under an echo (`filter:"all"`) that reads as confirmation a
    // filter was applied. Degrading on a near-miss is bad enough anywhere;
    // on this verb's own advertised lean-planning call it hands a planning
    // session a list of already-shipped ids. Both together refuse (above).
    QJsonValue statusVal = req.value(QStringLiteral("status"));
    if (statusVal.isUndefined() || statusVal.isNull()
        || (statusVal.isString() && statusVal.toString().isEmpty()))
        statusVal = req.value(QStringLiteral("filter"));
    // ANTS-7857 — any other shape (an object, a number) read as no filter and
    // was answered with every item.
    const bool unreadableStatus =
        !(statusVal.isUndefined() || statusVal.isNull()
          || statusVal.isString() || statusVal.isArray());
    // ANTS-5695 — the emoji the rendered roadmap shows mean their names, so
    // a caller copying one from the file is not refused. A trailing U+FE0F
    // (variation selector) is ignored.
    const auto statusName = [](QString s) {
        s = s.trimmed();
        if (s.endsWith(QChar(0xFE0F))) s.chop(1);
        return rcStatusWord(s);
    };
    QString statusArg = statusVal.toString();
    filter = statusName(statusArg).toLower();
    if (filter.isEmpty()) filter = QStringLiteral("all");
    // ANTS-5376 — an ARRAY is the union of its elements. `filterSet` is what
    // the predicates below read; a single value is a set of one. `filter`
    // stays a string for the "all" short-circuits: it is "all" when the set
    // holds "all", and otherwise names no single status.
    filterSet = QStringList{filter};
    if (statusVal.isArray()) {
        filterSet.clear();
        for (const auto elems = statusVal.toArray(); const auto &v : elems) {
            const QString s = statusName(v.toString()).toLower();
            if (!filterSet.contains(s)) filterSet.append(s);
        }
        filter = filterSet.contains(QLatin1String("all"))
                     ? QStringLiteral("all")
                     : QStringLiteral("set");
    }
    filterEcho =
        statusVal.isArray() ? QJsonValue(QJsonArray::fromStringList(filterSet))
                            : QJsonValue(filter);

    // ANTS-1247-INV-5: unknown status → bad_status, cache untouched.
    // ANTS-3400 — accept roadmap_log's lifecycle vocabulary
    // (planned / in-progress / considered) as first-class status
    // filters, not only the active/shipped/all aggregates. Two sessions
    // (MAME Curator, Album Builder) passed the write-side enum to this
    // read verb and hit bad_status with no accepted-set hint. The
    // granular names map to a single emoji in the bullets predicate
    // (planned→📋, in-progress→🚧, considered→💭); "active" stays the
    // 📋∪🚧 aggregate. On refusal we now echo the accepted set so the
    // caller self-corrects without guessing.
    // ANTS-1247-INV-11: <verbatim> echo capped at 64 bytes; bytes
    // < 0x20 replaced with '?' to prevent ANSI/control passthrough.
    static const QStringList kAcceptedStatusFilters =
        QStringList{QStringLiteral("all"), QStringLiteral("active")} + rcStatusWords();
    // ANTS-5376 — the first element outside the accepted set, or an empty
    // array, which would otherwise read as "all".
    QString unknownStatus;
    bool badStatus = false;
    if (statusVal.isArray()) {
        for (const QString &s : std::as_const(filterSet)) {
            if (!kAcceptedStatusFilters.contains(s)) {
                unknownStatus = s;
                badStatus = true;
                break;
            }
        }
        if (filterSet.isEmpty()) badStatus = true;
    } else {
        unknownStatus = statusArg;
        badStatus = unreadableStatus || !kAcceptedStatusFilters.contains(filter);
    }
    if (badStatus) {
        // ANTS-3698 — status or its alias.
        const QString verbatim = rcdetail::sanitiseEcho(unknownStatus);
        out["ok"] = false;
        out["error"] = QStringLiteral("unknown status filter: %1").arg(verbatim);
        out["code"] = QStringLiteral("bad_status");
        out["accepted"] = QJsonArray::fromStringList(kAcceptedStatusFilters);
        if (unreadableStatus)
            out["error"] = QStringLiteral(
                "status (or its alias filter) takes one status word or an "
                "array of them; nothing was filtered");
        // ANTS-7849 — a spelling roadmap_log's to_status takes (in_progress,
        // wip, done…) names the filter word it means.
        const QString meant = rcdetail::rlCanonicalToStatus(unknownStatus);
        if (meant != unknownStatus.toLower() && kAcceptedStatusFilters.contains(meant)) {
            out["did_you_mean"] = meant;
            out["error"] = QStringLiteral("unknown status filter: %1 — did you mean \"%2\"?")
                               .arg(verbatim, meant);
        }
        // ANTS-5351 — a list ("planned,in-progress") is the natural first try,
        // and `accepted` lists the union it wanted without saying so.
        if (statusArg.contains(QRegularExpression(QStringLiteral("[,|\\s]"))))
            out["hint"] = QStringLiteral(
                "status takes one value or an array of values, which is "
                "their union (ANTS-5376). \"active\" is planned + "
                "in-progress; \"all\" is every status.");
        return QJsonDocument(out);
    }

    // ANTS-3400 — section_index mode tallies only active/shipped (there
    // is no per-lifecycle SectionCounts field). Collapse the granular
    // lifecycle names to their aggregate for section discovery so the
    // fine-grained filter still applies on the bullets/section= path
    // while section_index stays coarse: planned/in-progress → active;
    // considered has no section tally, so it lists every section (a
    // caller after 💭 items uses the bullets path, which does filter).
    // ANTS-5376 — an array takes the union of its elements' aggregates, so
    // any mix of active and shipped, or anything with no tally, lists all.
    auto aggregateOf = [](const QString &f) {
        const auto *st = RoadmapParse::statusByWord(f);
        if (!st || f == QLatin1String("shipped")) return f;   // all, active, shipped
        return st->active ? QStringLiteral("active")
                          : QStringLiteral("all");   // considered, dropped (ANTS-4977)
    };
    sectionFilter = aggregateOf(filterSet.first());
    for (const QString &f : std::as_const(filterSet))
        if (aggregateOf(f) != sectionFilter) sectionFilter = QStringLiteral("all");
    return std::nullopt;
}

// ANTS-3408 / ANTS-5376 — one status predicate for both emission paths,
// over the whole set. It had been written out twice, once per path.
bool RemoteControl::RoadmapQueryCall::keepStatus(const QString &s) {
    // `s` is a bullet's glyph; a lifecycle word in the set keeps that word's
    // glyph. `active` is 📋 and 🚧 only: 💭 is open but is not active work.
    const QString word = rcStatusWord(s);
    const auto *st = RoadmapParse::statusByGlyph(s);
    for (const QString &f : filterSet) {
        if (f == QLatin1String("all") || (f == word && word != s) ||
            (f == QLatin1String("active") && st && st->active))
            return true;
    }
    return false;
}

auto RemoteControl::RoadmapQueryCall::parseTextFilters() -> std::optional<QJsonDocument> {
    // ANTS-1287-INV-1: optional `section` slug. Empty/missing → full-file
    // path (existing behaviour, INV-6).
    section = req.value(QStringLiteral("section")).toString();

    // ANTS-3391 — optional `query` case-insensitive keyword filter. A
    // list-path filter: it narrows the status/section-filtered bullets to
    // those whose headline (or headline_full) OR body contains the needle
    // (substring, case-folded), composing with status= and section=. It is
    // NOT a targeted selector, so it refuses to combine with id / ids /
    // mode:section_index / mode:bundles (guards below) rather than silently
    // no-op'ing the arg. Needle capped at 200 chars + C0 control bytes
    // scrubbed, matching the bad_status / id echo hygiene. The match runs
    // pre-pagination while the `body` field is still present
    // (rcStripBodyFields runs post-slice), so it works even when
    // include_body is false. It sees the whole body on every path.
    // ANTS-4927 — `q` is accepted as an alias for `query`. Third instance of
    // the same shape on this verb, after ANTS-3698's `filter`/`status` and
    // ANTS-4701's `max_results`/`limit`: a name a caller naturally reaches for
    // used to land in ignored_args, and the call then returned an UNFILTERED
    // page. That is the one result shape indistinguishable from an answer —
    // a full list reads as a search result at a glance — which is why this is
    // a fix rather than a convenience. Both together refuse (ANTS-6365).
    QJsonValue queryVal = req.value(QStringLiteral("query"));
    if (queryVal.isUndefined()) queryVal = req.value(QStringLiteral("q"));
    // ANTS-7297 — the match uses the whole text, control bytes included;
    // only the echo is capped and scrubbed. No length cap: a regex runs under
    // PCRE2's pattern-size limit and hardenUserRegex's step limit.
    queryArg  = queryVal.toString().trimmed();
    // ANTS-7827 — a clipped echo ends in an ellipsis, so it is not read as
    // the pattern that was matched.
    queryEcho = queryArg.size() > 200
        ? rcdetail::sanitiseEcho(queryArg, 199) + QChar(0x2026)
        : rcdetail::sanitiseEcho(queryArg, 200);
    // ANTS-4367 — narrowing knobs for `query`. `regex` wins when both are
    // sent (it is the more explicit request); `whole_word` is the cheap one a
    // caller reaches for without composing a pattern.
    const bool queryRegex = req.value(QStringLiteral("regex")).toBool(false);
    const bool queryWholeWord =
        req.value(QStringLiteral("whole_word")).toBool(false);
    queryHeadlineOnly =
        req.value(QStringLiteral("query_headline_only")).toBool(false);
    queryMode =
        queryRegex     ? mcp::QueryMode::Regex
        : queryWholeWord ? mcp::QueryMode::WholeWord
                         : mcp::QueryMode::Substring;
    // ANTS-6281 — a pattern is matched as written, so a typed "regex:" prefix
    // is searched for as text and its alternative finds nothing.
    if (queryRegex && queryArg.startsWith(QLatin1String("regex:")))
        out[QStringLiteral("query_hint")] = QStringLiteral(
            "`query` starts with \"regex:\", which is matched as literal "
            "text; regex:true is already set, so drop the prefix");
    // A malformed pattern is the caller's typo, and it must be REPORTED
    // rather than silently matching nothing — the predicate's fail-closed
    // rule keeps a typo from returning every bullet, but a caller who gets
    // zero hits and no explanation concludes the roadmap has no such items.
    if (queryMode == mcp::QueryMode::Regex && !queryArg.isEmpty() &&
        !QRegularExpression(queryArg).isValid()) {
        QJsonObject o;
        o[QStringLiteral("ok")]    = false;
        o[QStringLiteral("code")]  = QStringLiteral("bad_args");
        o[QStringLiteral("error")] = QStringLiteral(
            "roadmap_query: `query` is not a valid regular expression "
            "(regex:true was passed): %1")
                .arg(QRegularExpression(queryArg).errorString());
        return QJsonDocument(o);
    }
    // ANTS-6641 — a quantifier nested under a quantifier is refused up front.
    // The matcher's step limit is the backstop for shapes this cannot see.
    const auto nestedQuantifier = [](const char *arg, const QString &pattern)
            -> std::optional<QJsonDocument> {
        if (!ants::regex::isCatastrophicRegex(pattern)) return std::nullopt;
        QJsonObject o;
        o[QStringLiteral("ok")]    = false;
        o[QStringLiteral("code")]  = QStringLiteral("bad_args");
        o[QStringLiteral("error")] = QStringLiteral(
            "roadmap_query: `%1` nests a quantifier or an alternation under a "
            "quantifier, as (a+)+ or (a|b)+ do, which can backtrack without "
            "end; write it without the nesting").arg(QLatin1String(arg));
        return QJsonDocument(o);
    };
    if (queryMode == mcp::QueryMode::Regex)
        if (auto r = nestedQuantifier("query", queryArg)) return r;
    // ANTS-5468 — `body_match` bounds WHAT of each row comes back, where
    // `query` picks WHICH rows: each body keeps only the lines that match,
    // case-insensitively. Same matcher as `query`, so the two read alike.
    // ANTS-6641 — its echo takes the same 200-char cap and control-byte
    // scrub as `query`'s; ANTS-7297 — the match uses the whole text.
    bodyMatchArg  = req.value(QStringLiteral("body_match")).toString();
    bodyMatchEcho = rcdetail::sanitiseEcho(bodyMatchArg, 200);
    bodyMatchActive = !bodyMatchArg.isEmpty();
    bodyMatchMode =
        req.value(QStringLiteral("body_match_regex")).toBool(false)
            ? mcp::QueryMode::Regex : mcp::QueryMode::Substring;
    if (bodyMatchActive && bodyMatchMode == mcp::QueryMode::Regex &&
        !QRegularExpression(bodyMatchArg).isValid()) {
        QJsonObject o;
        o[QStringLiteral("ok")]    = false;
        o[QStringLiteral("code")]  = QStringLiteral("bad_args");
        o[QStringLiteral("error")] = QStringLiteral(
            "roadmap_query: `body_match` is not a valid regular expression "
            "(body_match_regex:true was passed): %1")
                .arg(QRegularExpression(bodyMatchArg).errorString());
        return QJsonDocument(o);
    }
    if (bodyMatchActive && bodyMatchMode == mcp::QueryMode::Regex)
        if (auto r = nestedQuantifier("body_match", bodyMatchArg)) return r;
    // ANTS-6996 — grep -C for body_match; 10 keeps a list reply bounded.
    const QJsonValue ctx = req.value(QStringLiteral("body_match_context"));
    if (!ctx.isUndefined()) {
        bodyMatchContext = ctx.toInt(-1);
        if (!ctx.isDouble() || ctx.toDouble() != bodyMatchContext ||
            bodyMatchContext < 0 || bodyMatchContext > 10) {
            QJsonObject o;
            o[QStringLiteral("ok")]    = false;
            o[QStringLiteral("code")]  = QStringLiteral("bad_args");
            o[QStringLiteral("error")] = QStringLiteral(
                "roadmap_query: `body_match_context` must be a whole number "
                "from 0 to 10");
            return QJsonDocument(o);
        }
    }
    return std::nullopt;
}

// Runs on the WHOLE body, before any emission cap, so a line past the cap
// is still found. Adds `body_lines_dropped` to each row it filters.
// ANTS-7809 — dropMisses (the list and section paths) also drops each row
// with no matching line; an id or ids fetch keeps the rows it was asked for.
void RemoteControl::RoadmapQueryCall::applyBodyMatch(QJsonArray &arr, bool dropMisses) {
    if (!bodyMatchActive) return;
    const mcp::QueryMatcher matcher(bodyMatchArg, bodyMatchMode);
    bool bodySeen = false;
    int rowsHit = 0;
    QJsonArray rows;
    for (const QJsonValue &v : std::as_const(arr)) {
        QJsonObject o = v.toObject();
        const auto it = o.constFind(QStringLiteral("body"));
        if (it == o.constEnd()) {
            if (!dropMisses) rows.append(o);
            continue;
        }
        bodySeen = true;
        const QStringList lines = it->toString().split(QLatin1Char('\n'));
        // ANTS-6996 — each hit also keeps bodyMatchContext lines either side.
        std::vector<bool> keep(lines.size(), false);
        bool hit = false;
        for (qsizetype n = 0; n < lines.size(); ++n) {
            if (!matcher.matches(lines[n])) continue;
            hit = true;
            const qsizetype last = std::min(lines.size() - 1, n + bodyMatchContext);
            for (qsizetype k = std::max<qsizetype>(0, n - bodyMatchContext); k <= last; ++k)
                keep[k] = true;
        }
        QStringList kept;
        for (qsizetype n = 0; n < lines.size(); ++n)
            if (keep[n]) kept.append(lines[n]);
        if (hit) ++rowsHit;
        else if (dropMisses) continue;
        o["body"] = kept.join(QLatin1Char('\n'));
        o["body_lines_dropped"] = int(lines.size() - kept.size());
        rows.append(o);
    }
    arr = std::move(rows);
    out["body_match_rows_hit"] = rowsHit;  // ANTS-7244
    // ANTS-6203, ANTS-7809 — a literal miss on text that reads like a pattern
    // is refused: an empty answer read as "nothing holds it". A lone `.` does
    // not count: "Bundle.h" is a filename far more often than a regex, and
    // regex mode would not rescue that miss.
    static const QRegularExpression regexMeta(
        QStringLiteral(R"([|^$\\()\[\]*+?])"));
    if (bodySeen && rowsHit == 0 && bodyMatchMode == mcp::QueryMode::Substring &&
        bodyMatchArg.contains(regexMeta) &&
        QRegularExpression(bodyMatchArg).isValid()) {
        QJsonObject o;
        o[QStringLiteral("ok")]    = false;
        o[QStringLiteral("code")]  = QStringLiteral("bad_args");
        o[QStringLiteral("error")] = QStringLiteral(
            "roadmap_query: body_match was read as plain text and matched no "
            "line, but it reads as a pattern; pass body_match_regex:true to "
            "read it as a regular expression");
        bodyMatchMissRefusal = QJsonDocument(o);
    }
}

void RemoteControl::RoadmapQueryCall::applyQueryFilter(QJsonArray &arr) {
    if (queryArg.isEmpty()) return;  // no filter → keep all, skip iteration
    // ANTS-5104 — compiled once for the whole array, not per bullet.
    const mcp::QueryMatcher matcher(queryArg, queryMode);
    QJsonArray kept;
    for (const auto &v : std::as_const(arr)) {
        if (matcher.matchesBullet(v.toObject(), queryHeadlineOnly))
            kept.append(v);
    }
    arr = std::move(kept);
}

auto RemoteControl::RoadmapQueryCall::parseKind() -> std::optional<QJsonDocument> {
    // ANTS-4836 — optional `kind` filter. Until now `kind` was write-only in
    // practice: roadmap_log sets it, every read surface returns it, and
    // nothing selected on it, so "which review fixes are still open?" meant
    // pulling every active bullet and sorting by hand.
    //
    // It REFUSES an unrecognised value, for the reason bad_status refuses one:
    // a silently ignored filter returns the FULL set, which reads as "nothing
    // matches that kind" — indistinguishable from a real empty result, and
    // the caller has no way to tell.
    //
    // The vocabulary is RoadmapParse::canonicalKinds(), the set roadmap_log
    // writes; sorted so the refusal's `accepted` list reads the same each time.
    static const QStringList kAcceptedKinds = [] {
        QStringList k(RoadmapParse::canonicalKinds().cbegin(),
                      RoadmapParse::canonicalKinds().cend());
        k.sort();
        return k;
    }();
    kindArg = req.value(QStringLiteral("kind")).toString().trimmed();
    if (!kindArg.isEmpty()) {
        // The status / id echoes' hygiene, so a stray value cannot smuggle
        // ANSI bytes into the refusal.
        kindArg = rcdetail::sanitiseEcho(kindArg);
        const QString folded = foldedKind(kindArg);
        if (!kAcceptedKinds.contains(folded)) {
            out["ok"]       = false;
            out["error"]    = QStringLiteral("unknown kind filter: %1")
                                  .arg(kindArg);
            out["code"]     = QStringLiteral("bad_kind");
            out["accepted"] = QJsonArray::fromStringList(kAcceptedKinds);
            return QJsonDocument(out);
        }
        kindArg = folded;
    }
    return std::nullopt;
}

void RemoteControl::RoadmapQueryCall::applyKindFilter(QJsonArray &arr) {
    if (kindArg.isEmpty()) return;
    QJsonArray kept;
    for (const auto &v : std::as_const(arr)) {
        if (foldedKind(v.toObject().value(QStringLiteral("kind")).toString())
            == kindArg)
            kept.append(v);
    }
    arr = std::move(kept);
}

auto RemoteControl::RoadmapQueryCall::parseSource() -> std::optional<QJsonDocument> {
    // ANTS-4985 — `source` provenance filter. PREFIX, not equality, and not an
    // enum: the recognised values are DATED (`indie-review-2026-05-13`), so
    // equality answers nothing a caller wants to ask, and the column is free
    // text — 2599 distinct values over 6706 items, measured 2026-09-09 — so
    // there is no accepted-list to refuse against the way `kind` has one.
    //
    // Accepts an ARRAY because the standard keeps two live spellings for one
    // provenance: § 3.5.3 adopted `code-quality-review-*` on 2026-08-12 and
    // says existing `indie-review-*` bullets keep theirs. A scalar-only filter
    // cannot ask "from any review" in one call.
    //
    // Why this is the right axis, recorded because a future reader will be
    // tempted to add provenance-shaped `kind` values instead: measured on this
    // project's active items, 36 are review-derived by source and only 6 carry
    // `review-fix` or `audit-fix`. The other 30 are `perf`, `doc`, `refactor`,
    // `marketing` — a review legitimately produces work of any kind, so
    // provenance and kind are orthogonal and `kind` cannot carry both.
    {
        const QJsonValue sv = req.value(QStringLiteral("source"));
        QStringList raw;
        if (sv.isString()) {
            raw << sv.toString();
        } else if (sv.isArray()) {
            // ANTS-5094 — every prefix is tested against every bullet, so the
            // list is bounded. Refused rather than truncated: a shortened
            // filter returns a result that looks complete.
            constexpr qsizetype kMaxSourcePrefixes = 32;
            const QJsonArray arr = sv.toArray();
            if (arr.size() > kMaxSourcePrefixes) {
                out["ok"]    = false;
                out["error"] = QStringLiteral(
                    "source takes at most %1 prefixes; %2 were given")
                        .arg(kMaxSourcePrefixes).arg(arr.size());
                out["code"]  = QStringLiteral("bad_args");
                return QJsonDocument(out);
            }
            for (const auto &e : arr) raw << e.toString();
        }
        for (QString one : raw) {
            one = one.trimmed();
            if (one.isEmpty()) continue;   // an empty prefix matches everything
            sourceArgs << rcdetail::sanitiseEcho(one).toLower();
        }
        // Present but empty after scrubbing: refuse rather than return the FULL
        // set, which reads as "everything came from there" and cannot be told
        // from no filter at all — the bad_kind reasoning.
        if (!sv.isUndefined() && !sv.isNull() && sourceArgs.isEmpty()) {
            out["ok"]    = false;
            out["error"] = QStringLiteral(
                "source filter is present but empty after trimming; an empty "
                "prefix matches every item, which cannot be told from no "
                "filter. Pass a prefix such as 'indie-review', or omit it.");
            out["code"]  = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }
    }
    return std::nullopt;
}

void RemoteControl::RoadmapQueryCall::applySourceFilter(QJsonArray &arr) {
    if (sourceArgs.isEmpty()) return;
    QJsonArray kept;
    for (const auto &v : std::as_const(arr)) {
        const QString src =
            v.toObject().value(QStringLiteral("source")).toString().toLower();
        bool hit = false;
        for (const QString &pfx : std::as_const(sourceArgs))
            if (src.startsWith(pfx)) { hit = true; break; }
        if (hit) kept.append(v); else ++sourceFilteredOut;
    }
    arr = std::move(kept);
}

// ANTS-8038 — whether the item came from a review, by RoadmapParse's one
// reading of `Source:`. The `source` prefix filter cannot ask it: a review has
// many spellings, and some names only end in `-review`.
auto RemoteControl::RoadmapQueryCall::parseFromReview() -> std::optional<QJsonDocument> {
    const QJsonValue v = req.value(QStringLiteral("from_review"));
    if (v.isUndefined() || v.isNull()) return std::nullopt;
    if (!v.isBool()) {
        out["ok"]    = false;
        out["error"] = QStringLiteral("from_review takes true or false");
        out["code"]  = QStringLiteral("bad_args");
        return QJsonDocument(out);
    }
    fromReviewArg = v.toBool();
    return std::nullopt;
}

void RemoteControl::RoadmapQueryCall::applyFromReviewFilter(QJsonArray &arr) {
    if (!fromReviewArg) return;
    QJsonArray kept;
    for (const auto &v : std::as_const(arr)) {
        if (v.toObject().value(QStringLiteral("from_review")).toBool() == *fromReviewArg)
            kept.append(v);
        else
            ++fromReviewFilteredOut;
    }
    arr = std::move(kept);
}

// ANTS-8039 — the `priority` filter: one band, or an array of them.
auto RemoteControl::RoadmapQueryCall::parsePriority() -> std::optional<QJsonDocument> {
    const QJsonValue v = req.value(QStringLiteral("priority"));
    if (v.isUndefined() || v.isNull()) return std::nullopt;
    const QJsonArray bands = v.isArray() ? v.toArray() : QJsonArray{v};
    bool valid = !bands.isEmpty();
    for (const auto &b : bands) {
        const int band = b.toInt(0);
        valid = valid && band >= 1 && band <= 5;
        priorityArgs.insert(band);
    }
    if (valid) return std::nullopt;
    out["ok"]    = false;
    out["error"] = QStringLiteral(
        "priority takes a whole number from 1 to 5, or an array of them");
    out["code"]  = QStringLiteral("bad_args");
    return QJsonDocument(out);
}

// An item that states no priority counts as the middle band, 3
// (roadmap-format.md § 3.5.2).
void RemoteControl::RoadmapQueryCall::applyPriorityFilter(QJsonArray &arr) {
    if (priorityArgs.isEmpty()) return;
    QJsonArray kept;
    for (const auto &v : std::as_const(arr)) {
        if (priorityArgs.contains(v.toObject().value(QStringLiteral("priority")).toInt(3)))
            kept.append(v);
        else
            ++priorityFilteredOut;
    }
    arr = std::move(kept);
}

void RemoteControl::RoadmapQueryCall::echoPriorityFilter() {
    if (priorityArgs.isEmpty()) return;
    QJsonArray bands;
    for (int band = 1; band <= 5; ++band)
        if (priorityArgs.contains(band)) bands.append(band);
    out["priority"] = bands;
    out["priority_filtered_out"] = priorityFilteredOut;
}

// The two provenance filters as applied, in the reply.
void RemoteControl::RoadmapQueryCall::echoSourceFilters() {
    if (!sourceArgs.isEmpty()) {   // ANTS-4985
        out["source"] = QJsonArray::fromStringList(sourceArgs);
        out["source_filtered_out"] = sourceFilteredOut;
    }
    if (fromReviewArg) {
        out["from_review"] = *fromReviewArg;
        out["from_review_filtered_out"] = fromReviewFilteredOut;
    }
}

auto RemoteControl::RoadmapQueryCall::parseIdSelectors() -> std::optional<QJsonDocument> {
    // ANTS-1856 — optional `id` single-item selector. When set, the
    // query returns just the bullet(s) whose id equals this value,
    // bypassing the status filter + pagination so a caller after one
    // item (e.g. "show me ANTS-1853") gets it in a single small call
    // instead of paging the whole roadmap. Match is case-sensitive
    // exact (ids are canonically the upper-case [PROJ-NNNN] token);
    // a case-only mismatch surfaces bad_case + canonical_id, mirroring
    // the section= contract (ANTS-1524). 64-byte + control-char hygiene
    // matches bad_status / bad_section so a stray id can't smuggle
    // ANSI/control bytes into the echoed envelope.
    idArg = rcdetail::sanitiseEcho(req.value(QStringLiteral("id")).toString());

    // ANTS-3402 — opt-in higher body cap for a TARGETED id/ids fetch. The
    // list default stays kRoadmapQueryBodyCap; an ids[] fetch may raise it
    // up to kRoadmapQueryBodyStoreCap, a single-id fetch up to
    // kRoadmapQueryBodySingleIdCap (ANTS-4630). The list and section paths read
    // the raw value instead (ANTS-5467, listBodyCap below).
    // ANTS-4091 — 0 ⟹ not supplied. The targeted default is DERIVED from the
    // id count once `ids` is parsed (below), so it is no longer the 2000 list
    // cap; an explicit value still wins.
    if (req.contains(QStringLiteral("max_body_bytes"))) {
        int req_cap = req.value(QStringLiteral("max_body_bytes")).toInt(
            kRoadmapQueryBodyCap);
        if (req_cap < kRoadmapQueryBodyCap)      req_cap = kRoadmapQueryBodyCap;
        // ANTS-4630 — the CEILING is applied below, once the id count is
        // known: a fetch naming one id may exceed the store cap, a wide
        // ids[] fetch may not.
        reqBodyCap = req_cap;
    }

    // ANTS-1726 — optional `ids` plural-selector. Same intent as `id`
    // (one-call fetch by stable ID) for callers that know N related
    // bullet ids (e.g. continuing a bundle: ANTS-1719..1724). Per-
    // element hygiene mirrors the singular branch: truncate to 64
    // bytes, replace C0 control bytes with `?`. Duplicates de-duped
    // here (first occurrence wins) so the document-order match loop
    // in the ids branch below doesn't have to. Empty array (zero
    // elements) is treated as absent so it falls through to the
    // normal list path. 100-element cap so a malformed caller can't
    // blow the cache scan budget.
    //
    // ANTS-3541 — malformed-`ids` hardening. Previously ONLY an array
    // was honoured: a caller who passed `ids` as a comma-joined string
    // ("ANTS-3537,ANTS-3538") fell silently through to the full
    // unfiltered list (N unrelated bullets) with no signal the arg was
    // mistyped. Now: (a) a string is COERCED — split on comma/
    // whitespace into the array form (saves the retry round-trip); and
    // (b) a present `ids` that is neither array nor string, or a
    // NON-EMPTY ids that yields zero valid ids after hygiene, REFUSES
    // bad_args rather than returning a large wrong result. An empty
    // array / empty string stays the documented "absent" fall-through.
    {
        const QJsonValue idsVal = req.value(QStringLiteral("ids"));
        QJsonArray arr;
        bool idsPresentNonEmpty = false;
        if (idsVal.isArray()) {
            arr = idsVal.toArray();
            idsPresentNonEmpty = !arr.isEmpty();
        } else if (idsVal.isString()) {
            const QString raw = idsVal.toString().trimmed();
            if (!raw.isEmpty()) {
                // ANTS-4784 — compiled once, not per call.
                static const QRegularExpression kIdListSep(
                    QStringLiteral("[,\\s]+"));
                const QStringList toks =
                    raw.split(kIdListSep, Qt::SkipEmptyParts);
                for (const QString &t : toks) arr.append(t);
                idsPresentNonEmpty = !arr.isEmpty();
            }
        } else if (!idsVal.isUndefined() && !idsVal.isNull()) {
            // Present but neither array nor string (number/bool/object):
            // fail loud instead of silently dumping the full list.
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "ids must be a JSON array of id strings or a "
                "comma-separated string; got a non-string scalar");
            out["code"] = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }

        if (arr.size() > 100) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "ids array must contain at most 100 elements; "
                "got %1").arg(arr.size());
            out["code"] = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }
        for (const auto &v : std::as_const(arr)) {
            if (!v.isString()) continue;  // skip non-string elements
            const QString s = rcdetail::sanitiseEcho(v.toString());
            if (s.isEmpty()) continue;
            if (!idsArg.contains(s)) {
                idsArg.append(s);
                idsArgInputOrder.append(s);
            }
        }
        // ANTS-3541 — present-but-yielded-nothing: a NON-EMPTY ids
        // (array or coerced string) whose every element was non-string /
        // empty / control-only refuses rather than falling through to
        // the full list. Empty array / empty string keeps the documented
        // absent behaviour (idsPresentNonEmpty stays false above).
        if (idsPresentNonEmpty && idsArg.isEmpty()) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "ids contained no valid id after hygiene; pass an array "
                "of id strings (e.g. [\"ANTS-1719\"])");
            out["code"] = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }
    }

    // ANTS-4091 — the TARGETED (id/ids) default body cap scales with how many
    // ids were named. Head+tail elision (ANTS-3736) keeps both ends and drops
    // the MIDDLE, so a bullet whose resume plan sits mid-body lost precisely
    // what the caller opened it to read. On a targeted fetch that cost is
    // avoidable: naming the ids has already narrowed the payload. The `/n`
    // divisor preserves the bound the 2000 default was really protecting —
    // total body payload on this path stays around the 16 KiB store cap
    // however many ids are named (from 9 ids up it is back at the 2000
    // floor). List / section / section_index paths are unchanged.
    // ANTS-4630 — an explicit max_body_bytes is ceiling-clamped by how many
    // ids were named. One id may exceed the store cap (a reply that large
    // offloads, and the caller pages the spill); a wide ids[] fetch may not.
    // The DEFAULT below is untouched — an absent max_body_bytes still
    // resolves exactly as ANTS-4091 set it.
    singleIdFetch =
        idsArg.size() == 1 || (idsArg.isEmpty() && !idArg.isEmpty());
    idBodyCap =
        reqBodyCap > 0
            ? qMin(reqBodyCap, singleIdFetch ? kRoadmapQueryBodySingleIdCap
                                             : kRoadmapQueryBodyStoreCap)
            : qBound(kRoadmapQueryBodyCap,
                     kRoadmapQueryBodyStoreCap / qMax(1, idsArg.size()),
                     kRoadmapQueryBodyStoreCap);
    // ANTS-4981 — say when the cap applied is not the one asked for. The floor
    // raised a small max_body_bytes to the list cap and the id-count ceiling
    // lowered a large one, both without a word, so a caller keeping the reply
    // inline got a larger one and could not tell why.
    bodyCapClamped =
        req.value(QStringLiteral("max_body_bytes")).isDouble()
        && req.value(QStringLiteral("max_body_bytes")).toInt() != idBodyCap;
    // ANTS-5467 — the list and section paths' body cap. max_body_bytes may
    // LOWER it, to the floor ANTS-5477 shortens to; the 2000 ceiling is
    // INV-3's payload bound across many rows. Read raw, not via reqBodyCap,
    // which is already floored at 2000.
    const bool listCapAsked =
        req.value(QStringLiteral("max_body_bytes")).isDouble();
    listBodyCap =
        listCapAsked
            ? qBound(kFitMinBodyCap,
                     req.value(QStringLiteral("max_body_bytes")).toInt(),
                     kRoadmapQueryBodyCap)
            : kRoadmapQueryBodyCap;
    listCapClamped =
        listCapAsked
        && req.value(QStringLiteral("max_body_bytes")).toInt() != listBodyCap;
    return std::nullopt;
}

// Called only where bodies are emitted: a clamp on a reply carrying none
// would describe nothing.
void RemoteControl::RoadmapQueryCall::announceListCap(QJsonObject &reply) {
    if (!listCapClamped) return;
    reply["body_cap_clamped"]         = true;
    reply["max_body_bytes_effective"] = listBodyCap;
}

// ANTS-5477 — shorten a targeted reply's bodies before it spills. Not on
// a single id asked for by size: ANTS-4630 made the spill the route to
// the middle of a long body there. An ids fetch pages first (pageToFit), so
// this shortens one row. ANTS-6825 — and say which limit forced it.
void RemoteControl::RoadmapQueryCall::shrinkToFit(QJsonObject &reply) {
    if (!mcp::offloadRequested(req)) return;
    if (singleIdFetch && reqBodyCap > 0) return;
    const qint64 threshold =
        mcp::offloadThresholdFor(QStringLiteral("roadmap_query"), req);
    const int cap = rcShrinkBodiesToFit(
        reply, idBodyCap,
        req.value(QStringLiteral("body_from_end")).toBool(false), threshold);
    if (cap > 0) {
        reply["bodies_shrunk_to_fit"]      = true;
        reply["max_body_bytes_effective"] = cap;
        reply["shrink_reason"] = QStringLiteral(
            "the reply would pass the %1-byte inline limit with this body "
            "whole").arg(threshold);
    }
}

// ANTS-7822 — an ids fetch whose reply would pass the inline limit returns the
// rows that fit whole, in document order, and names the rest in remaining_ids
// for the next call. Shortening every body instead cut the newest notes from
// each. At least one row is kept; shrinkToFit shortens it if it alone is over.
void RemoteControl::RoadmapQueryCall::pageToFit() {
    if (!mcp::offloadRequested(req)) return;
    const QJsonArray bullets = out.value(QStringLiteral("bullets")).toArray();
    // emittedOrder names these rows one for one; if a path ever stops calling
    // noteEmittedIds, remaining_ids would name the wrong ids, so shortening
    // (shrinkToFit) is the safer answer.
    if (bullets.size() < 2 || bullets.size() != emittedOrder.size()) return;
    const qint64 threshold =
        mcp::offloadThresholdFor(QStringLiteral("roadmap_query"), req);
    const qint64 budget = threshold - kFitHeadroomBytes;
    if (rcCompactBytes(out) < budget) return;
    const QString reason = QStringLiteral(
        "the reply would pass the %1-byte inline limit; pass remaining_ids "
        "as ids for the rest").arg(threshold);
    // Sized as if every row were left over: the most the paging keys add.
    QJsonObject envelope = out;
    envelope[QStringLiteral("bullets")] = QJsonArray();
    envelope[QStringLiteral("remaining_ids")] =
        QJsonArray::fromStringList(emittedOrder);
    envelope[QStringLiteral("page_reason")] = reason;
    qint64 bytes = rcCompactBytes(envelope);
    QJsonArray page;
    for (const auto &row : bullets) {
        const qint64 rowBytes =
            rcCompactBytes(row.toObject()) + (page.isEmpty() ? 0 : 1);
        if (!page.isEmpty() && bytes + rowBytes >= budget) break;
        bytes += rowBytes;
        page.append(row);
    }
    // duplicate_ids describes the rows returned (ANTS-7350).
    emittedIds = QSet<QString>(emittedOrder.cbegin(),
                               emittedOrder.cbegin() + page.size());
    // An id returned once is not named again: fetching it would return its
    // twin rows and page again. duplicate_ids already flags it.
    QStringList rest;
    for (const QString &id : emittedOrder.mid(page.size()))
        if (!emittedIds.contains(id) && !rest.contains(id)) rest << id;
    out["bullets"]       = page;
    out["count"]         = int(page.size());
    out["remaining_ids"] = QJsonArray::fromStringList(rest);
    out["page_reason"]   = reason;
    out.remove(QStringLiteral("duplicate_ids"));
    emitScopedDuplicateIds();
}

auto RemoteControl::RoadmapQueryCall::parsePaging() -> std::optional<QJsonDocument> {
    // ANTS-1436-INV-8 — optional `offset` + `limit` args. Forwarded
    // verbatim from the dispatch lambda (NOT type-gated there) so
    // we can emit bad_args on non-numeric. isUndefined() is the
    // "not passed" gate; isDouble() the "passed and well-formed"
    // gate. Negative values rejected at this layer too.
    const QJsonValue offsetVal = req.value(QStringLiteral("offset"));
    // ANTS-4701 — `max_results` is accepted as an alias for `limit`. Same
    // shape and same reason as ANTS-3698's `filter`/`status` alias on this
    // verb: workspace_search — the other list verb a session reaches for —
    // spells this cap `max_results`, so a caller alternating between the two
    // sends the sibling's name, has it dropped into ignored_args, and is
    // answered with the FULL set. Under mode:"headline_only" that is every
    // row, which then spills, so the wasted call is the whole result set —
    // and the cost lands on the caller who was being token-careful, which is
    // the wrong way round. Both together refuse (ANTS-6365).
    QJsonValue limitVal = req.value(QStringLiteral("limit"));
    if (limitVal.isUndefined())
        limitVal = req.value(QStringLiteral("max_results"));
    callerPassedOffset = !offsetVal.isUndefined();
    callerPassedLimit  = !limitVal.isUndefined();
    if (callerPassedOffset) {
        if (!offsetVal.isDouble()) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "offset must be a non-negative integer");
            out["code"] = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }
        // ANTS-6734 — toInt() turns 2.5 or 1e10 into 0, the first page. A
        // fraction is refused; a huge offset is past the end, so it clamps.
        const double offsetNum = offsetVal.toDouble();
        offsetArg = offsetNum != std::floor(offsetNum) ? -1
                  : int(std::clamp(offsetNum, -1.0, double(INT_MAX)));
        if (offsetArg < 0) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "offset must be a non-negative integer");
            out["code"] = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }
    }
    if (callerPassedLimit) {
        if (!limitVal.isDouble()) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "limit must be a positive integer (1..500)");
            out["code"] = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }
        limitArg = limitVal.toInt();
        if (limitArg < 1) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "limit must be a positive integer (1..500)");
            out["code"] = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }
    }
    return std::nullopt;
}

auto RemoteControl::RoadmapQueryCall::parseMode() -> std::optional<QJsonDocument> {
    // ANTS-1437-INV-1/2: optional `mode` arg. Default "bullets" (back-
    // compat). "section_index" returns a compact section index instead
    // of bullets. Unknown mode → bad_mode with the same 64-byte +
    // control-char hygiene as bad_status / bad_section.
    hasModeArg = req.contains(QStringLiteral("mode"));
    mode = req.value(QStringLiteral("mode")).toString().toLower();
    if (mode.isEmpty()) mode = QStringLiteral("bullets");
    // ANTS-4380 — `sections` is accepted as an alias for `section_index`,
    // because the RESPONSE key that mode returns is called `sections`, so the
    // name a caller reads out of a previous reply was exactly the name the
    // input rejected. Same class as the `status` input echoed as `filter`,
    // closed as ANTS-3698 — and the reporter framed this as the last known
    // member of it, which is why it was taken despite being self-correcting.
    if (mode == QLatin1String("sections")) mode = QStringLiteral("section_index");
    // ANTS-5284 — with an id named, "by_id" is the bullets lookup by another
    // name. Without one there is nothing to look up, and it refuses below.
    if (mode == QLatin1String("by_id") && !(idArg.isEmpty() && idsArg.isEmpty()))
        mode = QStringLiteral("bullets");
    // ANTS-3617 — one list, used both to validate and to tell the caller
    // what was allowed. Previously the four modes were spelled out as a
    // chain of `!=` and the refusal named only the rejected value, so a
    // caller who guessed wrong had to go read the schema to find the
    // right spelling. The sibling changelog_query already ships an
    // `accepted` array on its bad_mode (and roadmap_query's own
    // bad_status does too) — this closes the odd one out.
    static const QStringList kModes = { QStringLiteral("bullets"),
                                        QStringLiteral("section_index"),
                                        QStringLiteral("headline_only"),
                                        QStringLiteral("bundles"),   // ANTS-1922
                                        QStringLiteral("report"),    // ANTS-4501
                                        QStringLiteral("sources"),   // ANTS-4119
                                        QStringLiteral("ledger"),    // ANTS-5516
                                        QStringLiteral("export") };  // ANTS-7901
    if (!kModes.contains(mode)) {
        const QString verbatim =
            rcdetail::sanitiseEcho(req.value(QStringLiteral("mode")).toString());
        out["ok"] = false;
        out["error"] = QStringLiteral("unknown mode: %1").arg(verbatim);
        out["code"] = QStringLiteral("bad_mode");
        out["accepted"] = QJsonArray::fromStringList(kModes);
        // ANTS-4511 — `accepted` says what IS a mode; it cannot say how to
        // fetch one item, because that route is an ARGUMENT (id / ids[]) and
        // not a mode at all. So the single most common wrong guess —
        // mode:"by_id", on what the store makes the most common lookup — got
        // a refusal listing five names, none of which answers it, and burned
        // a round-trip per session that guessed it.
        //
        // Unconditional rather than special-cased to the "by_id" spelling:
        // "by-id", "single" and "item" leave a caller in exactly the same
        // position, and a hint that fires only on one spelling helps only the
        // caller who already guessed closest.
        // ANTS-4976 — and name `query` too. A hint explaining one argument
        // reads as the whole list, so a caller searching by subject concluded
        // nothing answered it and fell back to grepping the rendered file.
        out["hint"] = QStringLiteral(
            "to fetch specific items pass id / ids[] with mode bullets or "
            "headline_only — item lookup is an argument, not a mode. To find "
            "items by subject, pass `query` (alias `q`; add whole_word or "
            "regex to narrow it) with mode bullets or headline_only");
        return QJsonDocument(out);
    }
    // ANTS-1437-INV-3: section_index + section is conceptually
    // exclusive — section_index IS the section-discovery surface.
    if (mode == QLatin1String("section_index") && !section.isEmpty()) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "section_index mode does not accept section= filter");
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    // ANTS-4837 — `bullet_fields`, the caller-chosen ROW shape. `fields`
    // reaches top-level envelope keys only, so it cannot say "id, status and
    // kind per bullet"; mode:"headline_only" has a fixed four-key contract
    // (ANTS-4699) that cannot carry `kind`; and the wide shape a caller falls
    // back to emits `headline` and `headline_oneline` as byte-identical
    // strings on a single-line headline. One argument closes all three.
    {
        const QJsonValue bf = req.value(QStringLiteral("bullet_fields"));
        if (bf.isArray()) {
            const QJsonArray a = bf.toArray();
            for (const auto &v : a) {
                const QString k = v.toString();
                if (v.isString() && !k.isEmpty() && !bulletFields.contains(k))
                    bulletFields.append(k);
            }
        } else if (bf.isString() && !bf.toString().isEmpty()) {
            bulletFields.append(bf.toString());
        }
        // Present but yielding nothing usable is refused, never ignored: an
        // ignored projection returns FULL rows, which is the one shape a caller
        // cannot tell from an answer.
        if (!bf.isUndefined() && !bf.isNull() && bulletFields.isEmpty()) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "bullet_fields must be a non-empty array of key names, or one "
                "key name as a string");
            out["code"] = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }
    }
    // Refused rather than ignored, for the same reason. Each of these modes
    // OWNS its row shape: headline_only's four keys are a tested contract,
    // and the rest emit no bullets[] to project.
    if (!bulletFields.isEmpty()
        && (mode == QLatin1String("headline_only") || mode == QLatin1String("export")
            || !modeEmitsRows(mode))) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "bullet_fields does not combine with mode:\"%1\" — that mode owns "
            "its row shape. Use mode:\"bullets\" (the default) with "
            "bullet_fields to choose the keys yourself.").arg(mode);
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    return std::nullopt;
}

// One method for all three emission surfaces — the list path, the section
// path and the id/ids path — because a projection applied differently on
// one of them is exactly the kind of per-surface divergence ANTS-1881 INV-5
// exists to catch. It also writes bullet_fields and its _unmatched and
// _available echoes into `out`, so call it only on an array the reply carries.
void RemoteControl::RoadmapQueryCall::projectAndReportBulletFields(QJsonArray &arr) {
    if (bulletFields.isEmpty()) {
        // ANTS-7342 — a full row sends headline_oneline only where it
        // differs from headline (a multi-line headline). The lean rows
        // carry no headline, so they keep theirs.
        for (int i = 0; i < arr.size(); ++i) {
            QJsonObject o = arr.at(i).toObject();
            const auto h = o.constFind(QStringLiteral("headline"));
            if (h != o.constEnd()
                && o.value(QStringLiteral("headline_oneline")) == h.value()) {
                o.remove(QStringLiteral("headline_oneline"));
                arr.replace(i, o);
            }
        }
        return;
    }
    rcProjectBulletFields(arr, bulletFields, &bulletFieldsAvailable);
    out[QStringLiteral("bullet_fields")] =
        QJsonArray::fromStringList(bulletFields);
    // ANTS-7828 — no rows, no keys to judge by: every name would read as
    // unmatched, valid ones included.
    if (arr.isEmpty()) return;
    QJsonArray unmatched;
    for (const QString &k : bulletFields) {
        if (!bulletFieldsAvailable.contains(k))
            unmatched.append(k);
    }
    // Reported together, per ANTS-4930: `unmatched` alone cannot separate a
    // key this verb never emits from one that is merely gated off on these
    // rows, so the keys actually present ride alongside it.
    if (!unmatched.isEmpty()) {
        out[QStringLiteral("bullet_fields_unmatched")] = unmatched;
        out[QStringLiteral("bullet_fields_available")] =
            QJsonArray::fromStringList(bulletFieldsAvailable);
    }
}

auto RemoteControl::RoadmapQueryCall::checkCombos() -> std::optional<QJsonDocument> {
    // ANTS-1729 — section_index now ACCEPTS offset/limit (the future
    // spec the ANTS-1436-INV-6 refusal left room for). On a many-section
    // roadmap the active-filtered index can still run to tens of
    // sections (~10 KB), busting section_index's "compact discovery
    // surface" budget, so the same PaginationEngine slice + auto-truncate
    // the bullets path uses is applied to the sections[] array below.
    // offset/limit are validated for type/range above regardless of
    // mode, so no extra gating is needed here.
    // ANTS-1856 — `id` is a single-bullet selector that scans the whole
    // roadmap. section_index is the section-discovery surface and
    // section= is a sub-slice; neither composes with a global id lookup,
    // so reject loudly (vs silently ignoring one) — same stance as the
    // section_index combos above.
    if (!idArg.isEmpty() && mode == QLatin1String("section_index")) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "id selector does not combine with mode:section_index");
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    if (!idArg.isEmpty() && !section.isEmpty()) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "id selector searches the whole roadmap; do not combine "
            "with section");
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    // ANTS-1726 — `ids` combos. Same rationale as `id`: a multi-id
    // lookup scans the whole roadmap, section_index is the section-
    // discovery surface, section= is a sub-slice — neither composes
    // with a global id-set lookup. Also reject `ids` + `id` (caller
    // should pick one selector, not mix both).
    if (!idsArg.isEmpty() && !idArg.isEmpty()) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "ids selector does not combine with id; pick one");
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    if (!idsArg.isEmpty() && mode == QLatin1String("section_index")) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "ids selector does not combine with mode:section_index");
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    if (!idsArg.isEmpty() && !section.isEmpty()) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "ids selector does not combine with section; ids scans "
            "the whole roadmap");
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    // ANTS-1922 — `bundles` is a whole-roadmap active rollup (same
    // rationale as section_index), so it does not compose with the
    // section= sub-slice or the id / ids single-item selectors: bundles+section
    // and bundles+id are refused here, bundles+ids further down. The
    // mode-independent id+section / ids+id / ids+section guards fire above.
    if (mode == QLatin1String("bundles") && !section.isEmpty()) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "bundles mode does not accept section= filter");
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    if (mode == QLatin1String("bundles") && !idArg.isEmpty()) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "id selector does not combine with mode:bundles");
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    // ANTS-4501 § 2.5 — report is an aggregate over the whole project, so a
    // row selector is meaningless against it. Same three refusals bundles
    // carries, and for the same reason.
    if (mode == QLatin1String("report") &&
        (!section.isEmpty() || !idArg.isEmpty() || !idsArg.isEmpty())) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "report mode does not accept section=, id or ids selectors");
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    // ANTS-6734 — neither aggregate reads a list filter, and one it dropped
    // would read as applied. bundles + status stays ignored (ANTS-1922 INV-7).
    if (mode == QLatin1String("report") || mode == QLatin1String("bundles")) {
        const bool bundles = mode == QLatin1String("bundles");
        for (const char *k : {"query", "q", "kind", "source", "from_review", "priority", "status",
                              "filter"}) {
            const QLatin1String key(k);
            if (!req.contains(key)) continue;
            if (bundles && (key == QLatin1String("status") ||
                            key == QLatin1String("filter")))
                continue;
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "mode:\"%1\" is an aggregate and applies no list filter; it "
                "does not accept `%2`").arg(mode, key);
            out["code"] = QStringLiteral("bad_mode_combo");
            return QJsonDocument(out);
        }
    }
    // ANTS-8038, ANTS-8039 — and neither does the section index, the ledger or
    // a fetch by id.
    QString unfiltered;
    if (mode == QLatin1String("section_index") || mode == QLatin1String("ledger"))
        unfiltered = QStringLiteral("mode:\"%1\"").arg(mode);
    else if (!idArg.isEmpty())
        unfiltered = QStringLiteral("the id selector");
    else if (!idsArg.isEmpty())
        unfiltered = QStringLiteral("the ids selector");
    if (!unfiltered.isEmpty() && (fromReviewArg || !priorityArgs.isEmpty())) {
        out["ok"]    = false;
        out["error"] = QStringLiteral("%1 applies no list filter; it does not accept `%2`")
                           .arg(unfiltered, fromReviewArg ? QStringLiteral("from_review")
                                                          : QStringLiteral("priority"));
        out["code"]  = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    // ANTS-4119 / ANTS-4993 — sources is an aggregate like report: it counts
    // the filtered list, so a row selector has nothing to count.
    sourceGroup = QStringLiteral("stem");
    if (mode == QLatin1String("sources")) {
        if (!section.isEmpty() || !idArg.isEmpty() || !idsArg.isEmpty()) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "sources mode does not accept section=, id or ids selectors");
            out["code"] = QStringLiteral("bad_mode_combo");
            return QJsonDocument(out);
        }
        if (req.contains(QStringLiteral("source_group")))
            sourceGroup = req.value(QStringLiteral("source_group")).toString();
        if (sourceGroup != QLatin1String("stem") && sourceGroup != QLatin1String("exact")) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "source_group must be \"stem\" (the value with its date "
                "removed, the default) or \"exact\"");
            out["code"] = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }
    }
    if (mode == QLatin1String("bundles") && !idsArg.isEmpty()) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "ids selector does not combine with mode:bundles");
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    // ANTS-3391 — `query` is a list-path keyword filter; it composes with
    // status + section= but not with the targeted id/ids selectors (which
    // fetch specific bullets, bypassing the list) nor the aggregate
    // section_index / bundles modes (which emit no per-bullet text to
    // match). Refuse loudly rather than silently drop the arg — same stance
    // as the id / ids / bundles combos above.
    // ANTS-4610 — section_index is the EXCEPTION: `query` narrows it by
    // section name. It is the step before the most common write (resolving the
    // slug roadmap_log's `section` wants), and unnarrowable it cost 40 section
    // objects / ~4.7k tokens for one string. `fields` cannot help (it operates
    // on top-level keys, so ["sections"] keeps the whole array) and neither can
    // `compact` (it drops empty values, not rows).
    if (!queryArg.isEmpty()) {
        QString why;
        if (mode == QLatin1String("bundles"))
            why = QStringLiteral("query keyword filter does not combine "
                                 "with mode:bundles");
        else if (!idArg.isEmpty())
            why = QStringLiteral("query keyword filter does not combine "
                                 "with the id selector");
        else if (!idsArg.isEmpty())
            why = QStringLiteral("query keyword filter does not combine "
                                 "with the ids selector");
        if (!why.isEmpty()) {
            out["ok"] = false;
            out["error"] = why;
            out["code"] = QStringLiteral("bad_mode_combo");
            return QJsonDocument(out);
        }
    }
    // ANTS-5468 — refused where no body is emitted: an ignored body_match
    // would answer with rows that look filtered and are not.
    if (bodyMatchActive &&
        (mode == QLatin1String("headline_only") || !modeEmitsRows(mode) ||
         (req.contains(QStringLiteral("include_body")) &&
          !req.value(QStringLiteral("include_body")).toBool(true)))) {
        out["ok"] = false;
        out["error"] = QStringLiteral(
            "body_match filters body lines, so it needs a reply that carries "
            "bodies: it does not combine with include_body:false or with "
            "mode:%1").arg(mode);
        out["code"] = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    if (bodyMatchActive) out["body_match"] = bodyMatchEcho;
    if (bodyMatchContext > 0) out["body_match_context"] = bodyMatchContext;
    return std::nullopt;
}

auto RemoteControl::RoadmapQueryCall::parseVersion() -> std::optional<QJsonDocument> {
    // ANTS-5315 — `version:` names a release; the version IS its section's
    // title (claude-ab ruling 2026-09-24), so it resolves to that section and
    // then answers exactly as `section=` does.
    versionArg = req.value(QStringLiteral("version")).toString().trimmed();
    if (!versionArg.isEmpty()) {
        QString why;
        if (RoadmapIndex::versionOfTitle(versionArg).isEmpty() ||
            versionArg.size() > 32) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "`version` must be major.minor.patch or a patch stream "
                "major.minor.x, such as 0.10.0 or 0.4.x");
            out["code"] = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }
        if (!section.isEmpty())      why = QStringLiteral("section");
        else if (!idArg.isEmpty())   why = QStringLiteral("id");
        else if (!idsArg.isEmpty())  why = QStringLiteral("ids");
        else if (!modeEmitsRows(mode))
            why = QStringLiteral("mode:") + mode;
        if (!why.isEmpty()) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "version selects a section, so it does not combine with %1").arg(why);
            out["code"] = QStringLiteral("bad_mode_combo");
            return QJsonDocument(out);
        }
        out["version"] = versionArg.startsWith(QLatin1Char('v')) ? versionArg.mid(1)
                                                                 : versionArg;
    }
    return std::nullopt;
}

auto RemoteControl::RoadmapQueryCall::parseShippedWindow() -> std::optional<QJsonDocument> {
    // ANTS-4715 — `shipped_since` / `shipped_until`: WHICH items closed in a
    // window, where mode:"report" answers only how many. Without it the
    // natural release-time question — what shipped this cycle that the
    // changelog does not mention — was unanswerable through the verb, so this
    // project's own release gate opened roadmap.sqlite directly and a release
    // check came to depend on the schema rather than on the interface.
    //
    // On the LIST path deliberately, not in the report envelope: a report that
    // returned ids would spill on a wide window, while the list path already
    // carries the pagination and the projection.
    //
    // The dates are DATES — the column stores YYYY-MM-DD — so a caller gets day
    // granularity and cannot order within a day. Right for a release window,
    // wrong for a throughput chart, and said here rather than discovered.
    wantShippedWindow =
        req.contains(QStringLiteral("shipped_since")) ||
        req.contains(QStringLiteral("shipped_until"));
    if (wantShippedWindow) {
        bool badDate = false;
        auto parseDay = [&](const char *key, QDate *slot) {
            const QString raw =
                req.value(QLatin1String(key)).toString().trimmed();
            if (raw.isEmpty()) return;
            *slot = QDate::fromString(raw, QStringLiteral("yyyy-MM-dd"));
            if (!slot->isValid()) badDate = true;
        };
        parseDay("shipped_since", &shippedSince);
        parseDay("shipped_until", &shippedUntil);
        if (badDate) {
            out["ok"]    = false;
            out["error"] = QStringLiteral(
                "shipped_since / shipped_until take a YYYY-MM-DD date");
            out["code"]  = QStringLiteral("bad_args");
            return QJsonDocument(out);
        }
        // Half-open [since, until), matching mode:"report"'s buckets so two
        // adjacent windows tile without double-counting a boundary date.
        if (!shippedSince.isValid()) shippedSince = QDate(1970, 1, 1);
        if (!shippedUntil.isValid())
            shippedUntil = RoadmapClock::today().addDays(1);

        // Refused rather than ignored wherever the branch that would honour it
        // is not the branch that runs — the same stance the combos above take,
        // and it matters more here: an ignored window returns something that
        // looks like a release list and is not one.
        QString why;
        if (!idArg.isEmpty() || !idsArg.isEmpty())
            why = QStringLiteral("shipped_since / shipped_until narrow a list; "
                                 "the id / ids selectors already name their "
                                 "items");
        else if (mode == QLatin1String("section_index"))
            why = QStringLiteral("shipped_since / shipped_until narrow bullets, "
                                 "and mode:section_index returns sections");
        else if (mode == QLatin1String("bundles"))
            why = QStringLiteral("shipped_since / shipped_until do not combine "
                                 "with mode:bundles, which is active-only");
        else if (mode == QLatin1String("report"))
            why = QStringLiteral("mode:report has its own since / until; "
                                 "shipped_since / shipped_until narrow the "
                                 "list path");
        else if (!section.isEmpty() || !versionArg.isEmpty())   // ANTS-6730
            why = QStringLiteral("shipped_since / shipped_until are not applied "
                                 "on the section= or version= path");
        if (!why.isEmpty()) {
            out["ok"]    = false;
            out["error"] = why;
            out["code"]  = QStringLiteral("bad_mode_combo");
            return QJsonDocument(out);
        }
    }
    return std::nullopt;
}

void RemoteControl::RoadmapQueryCall::parseFlags() {
    // ANTS-1398-INV-1: `include_section_headers` opt-in. Default false
    // — section-rollup bullets (empty id + empty headline, status emoji
    // only) are dropped from `bullets[]` server-side so clients don't
    // have to scan for them. Pass true to retain the legacy shape for
    // any back-compat caller that wants them.
    hasIncludeHeadersArg =
        req.contains(QStringLiteral("include_section_headers"));
    includeSectionHeaders =
        req.value(QStringLiteral("include_section_headers")).toBool(false);
    // ANTS-1425 — `include_narrator_bullets` opt-in. Default false —
    // narrator bullets (empty id, non-empty headline; section-summary
    // prose like "Trust-model gaps in IPC sockets.") are also dropped
    // server-side. roadmap-format.md § 3.5.1 makes the stable
    // [PROJ-NNNN] ID mandatory for every actionable bullet, so the
    // empty-id signal is a sufficient non-actionable marker. Mirrors
    // the v1 design of `include_section_headers`; back-compat callers
    // who depend on narrator bullets can opt back in.
    hasIncludeNarratorsArg =
        req.contains(QStringLiteral("include_narrator_bullets"));
    includeNarratorBullets =
        req.value(QStringLiteral("include_narrator_bullets")).toBool(false);

    // ANTS-1517 — `include_body` opt-in. Default false. When true,
    // each bullet carries a `body` field (truncated to
    // kRoadmapQueryBodyCap chars; `body_truncated:true` set on
    // truncation). Saves the 3-5 follow-up Reads a session does to
    // pick up Kind / Lanes / Source prose from a dense bundle-
    // progress table whose headlines would otherwise blow the
    // harness budget. Cache always populates body — projection-out
    // happens at emission time via rcStripBodyFields when this flag
    // is false.
    hasIncludeBodyArg =
        req.contains(QStringLiteral("include_body"));
    // ANTS-5468 — body_match implies bodies; include_body:false with it is
    // refused above.
    includeBody =
        req.value(QStringLiteral("include_body")).toBool(false)
        || bodyMatchActive;
}

// ANTS-1398-INV-2: rollup predicate. A bullet is a section rollup
// iff its `id` and `headline` are both empty — the unambiguous
// signature of `parseBullets`'s status-only summary cards.
bool RemoteControl::RoadmapQueryCall::isRollupBullet(const QJsonValue &v) {
    const QJsonObject o = v.toObject();
    return o.value(QStringLiteral("id")).toString().isEmpty()
        && o.value(QStringLiteral("headline")).toString().isEmpty();
}

// ANTS-1425 — narrator predicate. Disjoint with isRollupBullet
// (rollup has empty headline, narrator has non-empty headline);
// both share empty id.
bool RemoteControl::RoadmapQueryCall::isNarratorBullet(const QJsonValue &v) {
    const QJsonObject o = v.toObject();
    return o.value(QStringLiteral("id")).toString().isEmpty()
        && !o.value(QStringLiteral("headline")).toString().isEmpty();
}

// ANTS-1425 — single drop helper that composes both opt-ins.
bool RemoteControl::RoadmapQueryCall::shouldDropUnnumbered(const QJsonValue &v) {
    if (isRollupBullet(v)   && !includeSectionHeaders)  return true;
    if (isNarratorBullet(v) && !includeNarratorBullets) return true;
    return false;
}

void RemoteControl::RoadmapQueryCall::readCallerRoot() {
    // ANTS-1391: when caller_cwd is present, derive the ROADMAP.md path
    // under that root (matching MainWindow::refreshRoadmapButton's
    // case-variant search) instead of relying on the focused tab's
    // pre-discovered m_roadmapPath. Falls back to the focused tab when
    // absent (back-compat).
    callerRaw = req.value(QStringLiteral("caller_cwd")).toString();
    // ANTS-3793 — the project root the store's dispatch marker is keyed on
    // (ANTS-3756 INV-8). Empty when the caller named no cwd — the focused-tab
    // back-compat path below — which roadmapBullets() reads as "markdown, as
    // today" rather than as a project it failed to resolve.
    callerCanonical =
        callerRaw.isEmpty() ? QString()
                            : QFileInfo(callerRaw).canonicalFilePath();
}

// ANTS-5516 — mode:"ledger" is store-and-git only, like report.
auto RemoteControl::RoadmapQueryCall::ledger() -> QJsonDocument {
    // Every row selector and list filter is refused, not ignored: the
    // ledger answers for the whole project, and a filter it dropped would
    // read as one it applied.
    static const QStringList kNotWithLedger = {
        QStringLiteral("section"), QStringLiteral("id"), QStringLiteral("ids"),
        QStringLiteral("version"), QStringLiteral("query"), QStringLiteral("q"),
        QStringLiteral("status"), QStringLiteral("filter"), QStringLiteral("kind"),
        QStringLiteral("from_review"), QStringLiteral("priority"),
        QStringLiteral("bullet_fields"), QStringLiteral("body_match"),
        QStringLiteral("shipped_since"), QStringLiteral("shipped_until")};
    for (const QString &k : kNotWithLedger)
        if (req.contains(k)) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "mode:\"ledger\" covers the whole project and takes only "
                "stale_days and range; it does not accept `%1`").arg(k);
            out["code"] = QStringLiteral("bad_mode_combo");
            return QJsonDocument(out);
        }
    RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
    QString storeErr;
    RoadmapStore *store = rc.roadmapStoreOrNull(&why, &storeErr);
    if (rcdetail::rcRoadmapSourceRefused(out, why, storeErr))
        return QJsonDocument(out);
    QJsonObject env = rcLedgerEnvelope(req, store, callerCanonical, out);
    // ANTS-7184 — answer check_sync as mode:"report" does (ANTS-4818) rather
    // than accepting it and dropping it.
    if (env.value(QStringLiteral("ok")).toBool() && req.value(QStringLiteral("check_sync")).toBool()) {
        const QString root = rcProjectRootFor(callerCanonical);
        const auto row = store->readProjectByRoot(root, nullptr);
        rcAnswerCheckSync(env, req, store,
                          row ? std::optional<qint64>(row->projectId) : std::nullopt,
                          root, findRoadmapUnder(callerCanonical));
    }
    return QJsonDocument(env);
}

// ANTS-4501 — mode:"report" dispatches HERE, before the roadmap-file
// search below, because it reads the store and never the markdown. A
// project whose ROADMAP.md has moved still has a store row and still has a
// truthful report; refusing no_roadmap_loaded for it would be wrong.
auto RemoteControl::RoadmapQueryCall::report() -> QJsonDocument {
    RoadmapSource::ReadError why = RoadmapSource::ReadError::None;
    // ANTS-4818 — check_sync is answered here too. See the list path's
    // block for what it measures and why it is opt-in; what matters at
    // THIS site is that the argument used to be accepted and dropped,
    // which is the one behaviour ANTS-4730's wording rules out: it tells a
    // caller that an absent `sync_checked` means nobody asked, so a caller
    // who DID ask read the absence as their own omission. Reported against
    // this project by a session that tried report first — which is the
    // natural place to ask a project-level question about the file.
    QString storeErr;
    RoadmapStore *store = rc.roadmapStoreOrNull(&why, &storeErr);
    if (rcdetail::rcRoadmapSourceRefused(out, why, storeErr))
        return QJsonDocument(out);
    if (!store) {
        out["ok"] = false;
        out["error"] = QStringLiteral("roadmap store unavailable");
        out["code"] = QStringLiteral("store_unavailable");
        return QJsonDocument(out);
    }

    // scope:"all" is nullopt — every registered project summed (§ 2.4).
    // Default is the project you are standing in.
    const QString scopeArg =
        req.value(QStringLiteral("scope")).toString(QStringLiteral("project"));
    if (scopeArg != QLatin1String("project") && scopeArg != QLatin1String("all")) {
        out["ok"] = false;
        out["error"] = QStringLiteral("unknown scope: %1 — expected "
                                      "\"project\" or \"all\"").arg(scopeArg);
        out["code"] = QStringLiteral("bad_args");
        return QJsonDocument(out);
    }
    std::optional<qint64> projectId;
    if (scopeArg == QLatin1String("project")) {
        // ANTS-3756 INV-8 keys a project on its CANONICAL root, so the
        // lookup canonicalises too — a raw path misses on every symlinked
        // root and would read as "not migrated".
        if (callerCanonical.isEmpty()) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "report mode needs caller_cwd to resolve the project");
            out["code"] = QStringLiteral("caller_cwd_required");
            return QJsonDocument(out);
        }
        QString sqlErr;
        // ANTS-4884 — keyed on the project ROOT, so a subdirectory caller
        // is not reported as an unregistered project.
        const auto row = store->readProjectByRoot(
            rcProjectRootFor(callerCanonical), &sqlErr);
        if (!row) {
            out["ok"] = false;
            out["error"] = sqlErr.isEmpty()
                ? QStringLiteral("project is not in the roadmap store: %1 "
                                 "— run roadmap_migrate first").arg(callerCanonical)
                : sqlErr;
            out["code"] = QStringLiteral("project_not_registered");
            return QJsonDocument(out);
        }
        projectId = row->projectId;
    }

    // § 2.2's seam, read here and not from QDate::currentDate(): the
    // report's own bucket boundaries are a read-path clock, and a seam
    // wired into stamping alone leaves INV-1 and INV-8 flaking at every
    // period boundary.
    const QDate today = RoadmapClock::today();
    const QString sinceRaw = req.value(QStringLiteral("since")).toString().trimmed();
    const QString untilRaw = req.value(QStringLiteral("until")).toString().trimmed();
    const QDate since = QDate::fromString(sinceRaw, QStringLiteral("yyyy-MM-dd"));
    const QDate until = QDate::fromString(untilRaw, QStringLiteral("yyyy-MM-dd"));
    // ANTS-5094 — refused as the list path refuses shipped_since: an
    // unparseable since silently became the default periods and an
    // unparseable until became tomorrow, so the window changed unasked.
    if ((!sinceRaw.isEmpty() && !since.isValid())
        || (!untilRaw.isEmpty() && !until.isValid())) {
        out["ok"]    = false;
        out["error"] = QStringLiteral("since / until take a YYYY-MM-DD date");
        out["code"]  = QStringLiteral("bad_args");
        return QJsonDocument(out);
    }
    QString repErr;
    QJsonObject env = buildRoadmapReportEnvelope(
        *store, projectId, today, since, until, &repErr);
    if (env.isEmpty()) {
        out["ok"] = false;
        out["error"] = repErr.isEmpty() ? QStringLiteral("report failed")
                                        : repErr;
        out["code"] = QStringLiteral("store_error");
        return QJsonDocument(out);
    }
    // ANTS-4818 — answer check_sync here rather than dropping it.
    //
    // `sync_checked` is emitted on BOTH arms, which is the whole of
    // ANTS-4730: absence must mean "not requested" and nothing else, so a
    // caller who asked and got no answer is never left reading their own
    // omission. scope:"all" measures nothing on purpose — the question is
    // about ONE file and that scope spans every registered project — so it
    // reports checked:false, which is true rather than evasive.
    //
    // The report branch runs before the list path resolves the roadmap file,
    // so it is resolved here rather than read from a variable not yet set.
    const bool measurable =
        req.value(QStringLiteral("check_sync")).toBool() && !callerCanonical.isEmpty();
    rcAnswerCheckSync(env, req, store, projectId,
                      measurable ? rcProjectRootFor(callerCanonical) : QString(),
                      measurable ? findRoadmapUnder(callerCanonical) : QString());
    return QJsonDocument(env);
}

auto RemoteControl::RoadmapQueryCall::resolveRoadmapFile() -> std::optional<QJsonDocument> {
    if (!callerRaw.isEmpty()) {
        // ANTS-1459 — shared findRoadmapUnder() helper widens the
        // search to docs/, docs/private/, docs/internal/, .github/.
        path = findRoadmapUnder(callerCanonical);
    }
    if (path.isEmpty() && callerRaw.isEmpty()) {
        // ANTS-4932 — the host's fallback roadmap; the provider marshals its
        // own reads. Empty (no provider, or shutting down) lets the existing
        // no-roadmap refusal fire rather than answering from a default.
        if (rc.m_roots) path = rc.m_roots->fallbackRoadmapPath();
    }
    if (path.isEmpty()) {
        // ANTS-4611 — the VERDICT here was always right; the wording
        // misdirected. Blaming "the active tab" when the caller named a root
        // sends them to diagnose tab misrouting, and nothing in the envelope
        // said where the verb had actually looked — so a project that simply
        // keeps no roadmap was indistinguishable from a misresolved root.
        // Name the tab only where the tab is what supplied the path.
        out["ok"] = false;
        if (!callerRaw.isEmpty()) {
            out["resolved_root"] = callerCanonical;
            out["error"] = QStringLiteral("no ROADMAP.md under %1")
                               .arg(callerCanonical);
        } else {
            out["error"] = QStringLiteral(
                "no ROADMAP.md detected for the active tab");
        }
        out["code"] = QStringLiteral("no_roadmap_loaded");
        return QJsonDocument(out);
    }

    fi = QFileInfo(path);
    mtime = fi.lastModified().toMSecsSinceEpoch();
    nowMs = QDateTime::currentMSecsSinceEpoch();
    // INV-10 wall-clock cap: even if mtime hasn't advanced (1-second
    // mtime resolution on some filesystems), force a refresh after
    // kRoadmapCacheTtlMs so an in-place edit within the same tick is
    // still picked up within the spec's "≤ 100 ms" budget.
    // ANTS-1247-INV-6: filter never invalidates the cache; the
    // TTL/mtime check is preserved exactly.
    // ANTS-1287-INV-5/8: section index + section-bullet cache share
    // the same freshness predicate.
    fresh = (rc.m_roadmapCachePath == path) &&
            (rc.m_roadmapCacheMtimeMs == mtime) &&
            (mtime != 0) &&
            (nowMs - rc.m_roadmapCacheStampMs <= kRoadmapCacheTtlMs);
    return std::nullopt;
}

// ANTS-3793 — a store refusal must not leave the cache looking fresh. The
// !fresh block below stamps path/mtime/now BEFORE it fills bullets, so a
// refusal partway through would leave an empty array warm and the next call
// inside the 100 ms TTL would serve it as "this roadmap has no bullets".
// Invalidate, then fill the envelope.
auto RemoteControl::RoadmapQueryCall::refuseRoadmapSource(RoadmapSource::ReadError srcWhy,
        const QString &srcErr) -> QJsonDocument {
    rc.m_roadmapCachePath.clear();
    rc.m_roadmapCacheMtimeMs = 0;
    rc.m_roadmapCacheStampMs = 0;
    rc.m_roadmapCacheBullets = QJsonArray();
    // ANTS-4402 — lockstep with the bullets cache: a witness left behind by
    // a refused refill would describe a backend this call never reached.
    rc.m_roadmapCacheSource.clear();
    rc.m_roadmapCacheFileMaxId = 0;
    rc.m_roadmapCacheStoreHighWater = 0;
    rcRoadmapSourceRefused(out, srcWhy, srcErr);
    return QJsonDocument(out);
}

// ANTS-4402 — say which backend answered. ANTS-3793 made the store primary
// for reads; ANTS-4141's standing workaround has this project editing
// ROADMAP.md BY HAND. A hand edit therefore lands in a file no reader
// reads, and the envelope gave no way to tell: it named ROADMAP.md as its
// `path`, returned ok:true, and served the store. Measured 2026-08-15 on
// this project — 59 ids present in the file and absent from the store, a
// bullet filed by hand returned in `missing_ids`, and two `✅` headlines
// reported as `📋`.
//
// `file_ahead_of_store` is ONE-DIRECTIONAL: an id above the store's mark
// proves the read is stale, but its absence proves nothing, because a
// status flip or a body edit moves no id. Reconciling the two backends is
// ANTS-4141's job and needs the render fixed first.
void RemoteControl::RoadmapQueryCall::stampRoadmapSource() {
    if (rc.m_roadmapCacheSource.isEmpty())
        return;
    out[QStringLiteral("source")] = rc.m_roadmapCacheSource;
    if (rc.m_roadmapCacheFileMaxId > rc.m_roadmapCacheStoreHighWater) {
        out[QStringLiteral("file_ahead_of_store")] = true;
        out[QStringLiteral("file_highest_id")] = rc.m_roadmapCacheFileMaxId;
        out[QStringLiteral("store_high_water")] = rc.m_roadmapCacheStoreHighWater;
    }
}

void RemoteControl::RoadmapQueryCall::openTextAndCheckSync() {
    if (fresh)
        stampRoadmapSource();

    // ANTS-4431 — ONE provider for the whole call, not one per branch. The
    // dispatch spends only the detector's window; the branches that genuinely
    // need every byte say so by calling full(), and each such call is annotated
    // with why (ANTS-3863). Construction reads nothing, so a cache hit that
    // reaches no branch below still opens no file, and openFailed() forces the
    // open exactly where each branch checks it today. Sharing is also the more
    // consistent answer than a second provider: the cache key was stamped from
    // one stat, so every branch sees the snapshot that stat described.
    textHolder.emplace(RoadmapSource::RoadmapText::fromFile(path));
    auto &text = *textHolder;

    // ANTS-4462 — the read half, OPT-IN. Stamped into `out` here, before the
    // branches, so every return path below carries it.
    //
    // `file_ahead_of_store` above is one-directional by construction: an id the
    // file declares above the store's mark proves the read is stale, and its
    // ABSENCE proves nothing, because a status flip or a body edit moves no id.
    // That is the whole reported defect — two ✅ headlines served as 📋, with an
    // ok:true envelope and no id anywhere out of range. This answers the same
    // question by content instead of by id, in both directions.
    //
    // Opt-in and never cached. One render of a 2,267-item store measured
    // ~204 ms warm, which is more than this verb's entire 100 ms bullet-cache
    // TTL — so it cannot ride every query, and a CACHED answer to "is my file
    // in sync right now?" would be worse than no answer. A session asks once,
    // at orientation, and pays once.
    // ANTS-7273 — a call with no caller_cwd is answered too: nothing is
    // measured without a project root, and sync_checked says so.
    if (req.value(QStringLiteral("check_sync")).toBool()) {
        RoadmapStore *store = nullptr;
        std::optional<qint64> pid;
        QString root;
        if (!callerCanonical.isEmpty()) {
            RoadmapSource::ReadError syncWhy = RoadmapSource::ReadError::None;
            root  = rcProjectRootFor(callerCanonical);
            store = rc.roadmapStoreOrNull(&syncWhy, nullptr);
            if (store)
                pid = RoadmapSource::migratedProject(   // ANTS-4884
                    *store, root, text, nullptr, &syncWhy);
        }
        // A project that is not store-backed, or a render that could not be
        // built, must NOT read as "in sync" — that is the ANTS-4463 lesson in
        // the other direction, where a present field asserted something nobody
        // checked. `checked:false` says nobody looked.
        //
        // ANTS-4730 — emitted on BOTH arms. The schema tells a caller to
        // branch on this field before trusting the answer, and a caller doing
        // exactly that reads an absent key as falsy — concluding nobody looked,
        // on the one response that proves somebody did. Stamping it only where
        // it would be false defeated the misread the field was added to
        // prevent, and did so for the CAREFUL caller. Absence now means one
        // thing: check_sync was not requested.
        rcAnswerCheckSync(out, req, store, pid, root, path);
    }
}

// The refusal for a roadmap file that would not open.
auto RemoteControl::RoadmapQueryCall::readFailed() -> QJsonDocument {
    out["ok"] = false;
    out["error"] = QStringLiteral("could not open %1 for reading").arg(path);
    out["code"] = QStringLiteral("read_failed");
    return QJsonDocument(out);
}

// ANTS-7349 — RoadmapFoldIn::maxDeclaredId over ROADMAP.md, reused while the
// file's path, mtime and size and the prefix are unchanged.
qint64 RemoteControl::RoadmapQueryCall::fileMaxDeclaredId(const QString &prefix) {
    auto &last = rc.m_lastFileMaxIdScan;
    if (mtime == 0 || last.path != path || last.mtimeMs != mtime ||
        last.size != fi.size() || last.prefix != prefix) {
        last = {path, prefix, mtime, fi.size(),
                RoadmapFoldIn::maxDeclaredId(loadedText().full(), prefix)};
    }
    return last.maxId;
}

auto RemoteControl::RoadmapQueryCall::refillCache() -> std::optional<QJsonDocument> {
    auto &text = loadedText();
    if (text.openFailed())
        return readFailed();
    // ANTS-1287-INV-5: stale cache → wipe both bullet caches AND
    // the heading index. Both regenerate lazily below.
    rc.m_roadmapIndex.clear();
    rc.m_roadmapSectionCache.clear();
    rc.m_roadmapSectionShape.clear();  // ANTS-1696 — lockstep with bullets cache.
    rc.m_roadmapSectionEtags.clear();  // ANTS-1907 — lockstep with bullets cache.
    rc.m_roadmapSectionLru.clear();   // ANTS-1346 — keep INV-2 in sync.
    rc.m_roadmapCacheDuplicateIds = QJsonArray();   // ANTS-1646
    rc.m_roadmapCachePath = path;
    rc.m_roadmapCacheMtimeMs = mtime;
    rc.m_roadmapCacheStampMs = nowMs;

    // ANTS-4402 — refill the backend witness in lockstep with the bullets.
    // The id scan runs over `markdown` alone, NOT RoadmapFoldIn::
    // corpusHighWater(), which re-reads CHANGELOG.md and every
    // docs/roadmap/*.md archive: several MB of regex is affordable once at
    // allocation time and not on a read verb.
    rc.m_roadmapCacheSource = QStringLiteral("markdown");
    rc.m_roadmapCacheFileMaxId = 0;
    rc.m_roadmapCacheStoreHighWater = 0;
    if (!callerCanonical.isEmpty()) {
        RoadmapSource::ReadError witnessWhy = RoadmapSource::ReadError::None;
        if (RoadmapStore *store = rc.roadmapStoreOrNull(&witnessWhy, nullptr)) {
            const auto pid = RoadmapSource::migratedProject(   // ANTS-4884
                *store, rcProjectRootFor(callerCanonical), text, nullptr,
                &witnessWhy);
            if (pid) {
                rc.m_roadmapCacheSource = QStringLiteral("store");
                const QString pfx = rcdetail::rlStoreCounterPrefix(
                    *store, *pid, QString(), text, callerCanonical);
                // ANTS-4636 — the HIGHER of the allocator's counter and
                // the ids the items actually hold, because either alone
                // is wrong in a different direction.
                //
                // idHighWater() reads the id_prefix row, and roadmapstore.h
                // says outright that MIGRATION DOES NOT WRITE ONE — only an
                // id-allocating append does. So a migrated-but-never-
                // appended project reported 0 here while holding every id
                // in its file, and `file_highest_id > 0` then pinned
                // `file_ahead_of_store` on for a store in perfect sync.
                // Album_Builder hit it with 357 items; the fixture in
                // roadmap_source_witness hits it with one, which is what
                // ANTS-4633 saw and could not explain.
                //
                // maxAllocatedId() alone is not the answer either: it is
                // derived from surviving items, so an id allocated and
                // then deleted leaves it BELOW the counter, and the flag
                // would start crying wolf the other way. Both reporters
                // guessed a prefix mismatch; `pfx` is in fact correct —
                // maxDeclaredId() filters strictly by it, so a wrong
                // prefix would have zeroed file_highest_id too and fired
                // nothing at all. The prefix was never the fault.
                QString hwErr;
                const auto counterHw = store->idHighWater(*pid, pfx, &hwErr);
                const auto itemsHw   = store->maxAllocatedId(*pid, pfx, &hwErr);
                rc.m_roadmapCacheStoreHighWater =
                    std::max(counterHw.value_or(0), itemsHw.value_or(0));
                // ANTS-4402's id scan needs every byte, so this is a
                // full() and ANTS-3863's saving does not reach this
                // branch — on a migrated project the body is read here
                // whatever the dispatch cost. Tracked separately; the
                // scan is this witness's contract, not this item's.
                //
                // ANTS-4631 — one shared rule with the allocator's floor
                // (RoadmapFoldIn::corpusHighWater), because this number
                // is the one a caller reads to decide the store is stale
                // and the other decides what id it gets. A local copy of
                // the scrape is what let a documented sample id pin
                // `file_ahead_of_store` on for a store in perfect sync.
                rc.m_roadmapCacheFileMaxId = fileMaxDeclaredId(pfx);
            }
        }
    }
    stampRoadmapSource();

    if (section.isEmpty()) {  // ANTS-1287-INV-6 — full-file path
        if (auto r = loadBulletCache()) return r;
    } else {
        // ANTS-1287-INV-9 — section mode does not pre-fill the
        // full bullets cache; that path is taken lazily on the
        // next no-section call. Build the index once.
        rc.m_roadmapCacheBullets = QJsonArray();
        // Built from lines, so this branch needs every byte — and it is
        // the branch the dispatch above did NOT take (ANTS-3863 § 2.4).
        rc.m_roadmapIndex = RoadmapIndex::buildIndex(text.full());
    }
    return std::nullopt;
}

// The one fill of the whole-roadmap bullet cache, for refillCache and
// fillBulletsIfCold. ANTS-3793 — the store when this project is migrated,
// `markdown` when it is not.
auto RemoteControl::RoadmapQueryCall::loadBulletCache() -> std::optional<QJsonDocument> {
    auto &text = loadedText();
    RoadmapSource::ReadError srcWhy = RoadmapSource::ReadError::None;
    QString srcErr;
    const auto bullets = rc.roadmapBullets(callerCanonical, text,
                                        /*includeArchive=*/false,
                                        &srcWhy, &srcErr);
    if (srcWhy != RoadmapSource::ReadError::None)
        return refuseRoadmapSource(srcWhy, srcErr);
    rc.m_roadmapCacheBullets = rcBuildBulletCacheArray(bullets);
    // ANTS-1646 — recompute duplicate-ID descriptors against
    // the freshly-populated cache. Stays empty on a clean
    // roadmap; emission gate suppresses the field then.
    rc.m_roadmapCacheDuplicateIds =
        rcComputeDuplicateIds(rc.m_roadmapCacheBullets);
    return std::nullopt;
}

// The bullet cache can be empty on a cache hit: a section= call fills only
// its own section. Every mode that reads all the bullets calls this first.
// A file that will not open leaves the cache empty; the format check after
// it answers for that.
auto RemoteControl::RoadmapQueryCall::fillBulletsIfCold() -> std::optional<QJsonDocument> {
    auto &text = loadedText();
    if (rc.m_roadmapCacheBullets.isEmpty() && (rc.m_roadmapCachePath == path) &&
        (rc.m_roadmapCacheMtimeMs == mtime)) {
        // ANTS-3863 — a pure dispatch site; no body read on the store path.
        // ANTS-4431 — the call's shared provider.
        if (!text.openFailed())
            return loadBulletCache();
    }
    return std::nullopt;
}

// The heading index can be empty on a cache hit taken in the other mode
// (ANTS-1287-INV-9). ANTS-4433 — through the shared provider, so a call that
// already read the body takes the memo instead of a second whole-file read.
auto RemoteControl::RoadmapQueryCall::fillIndexIfCold() -> std::optional<QJsonDocument> {
    auto &text = loadedText();
    if (rc.m_roadmapIndex.isEmpty()) {
        const QString &markdown = text.full();
        if (markdown.isEmpty() && text.openFailed())
            return readFailed();
        rc.m_roadmapIndex = RoadmapIndex::buildIndex(markdown);
    }
    return std::nullopt;
}

namespace {

// Tally counts per slug. parseBullets sets sectionSlug on every
// record (RoadmapParse::parseBullets). Empty headline + empty id is
// a rollup bullet (ANTS-1398-INV-2); INV-6 excludes those.
QHash<QString, RoadmapIndex::SectionCounts>
rcTallySections(const QJsonArray &bullets) {
    QHash<QString, RoadmapIndex::SectionCounts> direct;
    for (const auto &v : bullets) {
        const QJsonObject o = v.toObject();
        const QString id    = o.value(QStringLiteral("id")).toString();
        const QString hl    = o.value(QStringLiteral("headline")).toString();
        if (id.isEmpty() && hl.isEmpty()) continue;  // INV-6 rollup
        const QString slug  = o.value(QStringLiteral("section_slug")).toString();
        const QString s     = o.value(QStringLiteral("status")).toString();
        const bool hasId    = !id.isEmpty();
        RoadmapIndex::SectionCounts &t = direct[slug];
        const RcStatusClass sc = rcStatusClass(s);
        if (sc.active) {
            t.active++;
            if (hasId) t.activeWithId++;
        }
        if (sc.shipped) {
            t.shipped++;
            if (hasId) t.shippedWithId++;
        }
        t.total++;
        if (hasId) t.totalWithId++;
    }
    return direct;
}

// ANTS-2052 — legacy-roadmap fallback for the lean status filter.
// On a fully id-less roadmap every section's *_id_only tally is 0,
// so the ANTS-1848 row predicate would drop EVERY section and the
// flagship session_orient bundle reads as "no active work" even
// though the emoji counts are non-zero (RetroArch / Music Production
// cross-session reports, 2026-06-10). Worse, a section dropped by the
// filter never reaches the per-section legacy_format check, so the
// caller got sections:[] with no hint at all. Detect the
// exact dead-end — the id-only predicate keeps nothing AND the raw
// emoji count for the filter is > 0 — and fall back to the raw
// active/shipped predicate, flagging the envelope so the caller knows
// the surfaced counts are emoji-based, not id-based. raw totals come
// from `direct` (un-rolled) so they aren't double-counted by rollup.
struct RcRawFallback {
    int rawActiveTotal = 0, rawShippedTotal = 0;
    bool useRawPredicate = false;
};
RcRawFallback rcRawFallback(const QHash<QString, RoadmapIndex::SectionCounts> &direct,
                            const QHash<QString, RoadmapIndex::SectionCounts> &rolled,
                            const QVector<RoadmapIndex::Section> &index,
                            const QString &sectionFilter) {
    int rawActiveTotal = 0, rawShippedTotal = 0;
    for (auto it = direct.constBegin(); it != direct.constEnd(); ++it) {
        rawActiveTotal  += it.value().active;
        rawShippedTotal += it.value().shipped;
    }
    bool useRawPredicate = false;
    if (sectionFilter == QLatin1String("active") ||
        sectionFilter == QLatin1String("shipped")) {
        int idOnlySurvivors = 0;
        for (const auto &sec : index) {
            const auto t = rolled.value(sec.slug,
                                        RoadmapIndex::SectionCounts{});
            if ((sectionFilter == QLatin1String("active")  && t.activeWithId  > 0) ||
                (sectionFilter == QLatin1String("shipped") && t.shippedWithId > 0))
                ++idOnlySurvivors;
        }
        const int rawTotal = (sectionFilter == QLatin1String("active"))
                                 ? rawActiveTotal : rawShippedTotal;
        useRawPredicate = (idOnlySurvivors == 0 && rawTotal > 0);
    }
    return {rawActiveTotal, rawShippedTotal, useRawPredicate};
}

// ANTS-1907 — one section's etag. Honours the same per-slug cache as
// section= so the etag stays stable across mode swaps; on a cache miss
// the file is read and line-indexed once per call, then sliced per section.
struct RcSectionEtagSlicer {
    RcSectionEtagSlicer(RoadmapSource::RoadmapText &t, QHash<QString, QString> &c)
        : text(t), cache(c) {}

    RoadmapSource::RoadmapText &text;
    QHash<QString, QString> &cache;
    QString sectionEtagsMarkdown;   // lazy-loaded once per call
    QVector<int> sectionEtagsLineStarts;   // ANTS-7349 — one walk, every slice
    bool sectionEtagsMarkdownLoaded = false;

    QString etagFor(const RoadmapIndex::Section &sec) {
        QString etag = cache.value(sec.slug);
        if (etag.isEmpty()) {
            if (!sectionEtagsMarkdownLoaded) {
                sectionEtagsMarkdown = text.full();   // ANTS-4433
                sectionEtagsLineStarts =
                    RoadmapIndex::lineStarts(sectionEtagsMarkdown);
                sectionEtagsMarkdownLoaded = true;
            }
            if (!sectionEtagsMarkdown.isEmpty()) {
                const QString slice = RoadmapIndex::sliceSection(
                    sectionEtagsMarkdown, sectionEtagsLineStarts, sec);
                etag = rcComputeSectionEtag(slice);
                cache.insert(sec.slug, etag);
            }
        }
        return etag;
    }
};

}  // namespace

// ANTS-1437 — section_index branch. Returns a compact section
// index instead of bullets. Both caches (bullets + index) are
// populated lazily here if cold so the count tally has every
// bullet to look at.
auto RemoteControl::RoadmapQueryCall::sectionIndex() -> QJsonDocument {
    if (auto r = fillBulletsIfCold()) return *r;
    // Lazy-fill the index — same shape as the section-mode branch.
    if (auto r = fillIndexIfCold()) return *r;

    // ANTS-1437-INV-8 — `unrecognised_format` gate applies before
    // emission: the bullet-mode gate itself, with its ANTS-1462
    // header-inventory fallback and ANTS-4861 store exemption. The index
    // is built above, so the gate's own lazy build finds nothing new.
    if (auto r = refuseUnrecognisedFormat()) return *r;

    const auto direct = rcTallySections(rc.m_roadmapCacheBullets);

    // ANTS-1442 — INV-10. Roll up child-section tallies into
    // their parents so level-2 sections show non-zero totals
    // when bullets live under their level-3 children.
    const auto rolled = RoadmapIndex::rollupCounts(
        rc.m_roadmapIndex, direct);
    const auto [rawActiveTotal, rawShippedTotal, useRawPredicate] =
        rcRawFallback(direct, rolled, rc.m_roadmapIndex, sectionFilter);

    QJsonArray legacyFormatSections;
    QJsonArray sections = buildSectionRows(direct, rolled, useRawPredicate,
                                           legacyFormatSections);
    warnOnEmptySectionIndex(sections);
    filterSectionsByQuery(sections);

    out["ok"] = true;
    out["mode"] = mode;          // explicit in section_index path
    out["path"] = path;
    out["filter"] = filterEcho;      // status filter echo (ANTS-1848: now shapes emission)
    emitSectionPage(sections);
    emitSectionIndexHints(legacyFormatSections, useRawPredicate,
                          rawActiveTotal, rawShippedTotal);
    return QJsonDocument(out);
}

// INV-4 — emit EVERY indexed section, including empties, under
// the default status:all. ANTS-1848 amends ANTS-1437 INV-7: a
// status:active / status:shipped query drops sections whose
// matching *_id_only tally is 0 (the lean planning call), so the
// kept set matches the default bullets[] predicate. See spec.
// ANTS-1622 — emit the ID-only parallel counts alongside the
// emoji-only ones so callers see whether a section's bullets
// would survive the default `bullets[]` ID-filter predicate.
// The disagreement was the root of the cross-session bug: a
// legacy GFM-task-list section reports `active_count: 11`
// here but `roadmap_query(section=…, status="active")`
// returns `count: 0` because none of the 11 bullets carry a
// [PROJ-NNNN] token. Surfacing `active_count_id_only: 0`
// alongside makes that visible without a second call.
// ANTS-1907 — `include_section_etags:true` opt-in adds a
// `section_etag` field to each emitted section. The etags are
// computed lazily by slicing each kept section's bytes through
// the same SHA-256 path the section= branch uses; cached by
// slug so a follow-up section= call doesn't recompute. Default
// false keeps the envelope shape unchanged for back-compat
// callers (and skips the per-section slicing cost when the
// caller doesn't need the etag yet).
auto RemoteControl::RoadmapQueryCall::buildSectionRows(
        const QHash<QString, RoadmapIndex::SectionCounts> &direct,
        const QHash<QString, RoadmapIndex::SectionCounts> &rolled, bool useRawPredicate, QJsonArray &legacyFormatSections) -> QJsonArray {
    const bool includeSectionEtags =
        req.value(QStringLiteral("include_section_etags")).toBool(false);
    RcSectionEtagSlicer etags{loadedText(), rc.m_roadmapSectionEtags};
    QJsonArray sections;
    for (const auto &sec : std::as_const(rc.m_roadmapIndex)) {
        const auto t = rolled.value(sec.slug,
                                    RoadmapIndex::SectionCounts{});
        // ANTS-1848 — status filter drops zero-id-count sections.
        // ANTS-2052 — under the legacy fallback, drop by the raw emoji
        // count instead so an id-less roadmap still lists its sections.
        const bool dropActive  = (sectionFilter == QLatin1String("active")) &&
            (useRawPredicate ? t.active  == 0 : t.activeWithId  == 0);
        const bool dropShipped = (sectionFilter == QLatin1String("shipped")) &&
            (useRawPredicate ? t.shipped == 0 : t.shippedWithId == 0);
        if (dropActive || dropShipped) {
            continue;
        }
        QJsonObject obj;
        obj["slug"]                 = sec.slug;
        obj["headline"]             = sec.headingText;
        obj["level"]                = sec.level;
        obj["active_count"]         = t.active;
        obj["shipped_count"]        = t.shipped;
        obj["total_count"]          = t.total;
        obj["active_count_id_only"]  = t.activeWithId;
        obj["shipped_count_id_only"] = t.shippedWithId;
        obj["total_count_id_only"]   = t.totalWithId;
        // ANTS-4986 — the counts above include every subsection (INV-10),
        // so rows cannot be summed. These are the section's OWN items.
        const auto own = direct.value(sec.slug, RoadmapIndex::SectionCounts{});
        obj["direct_active_count"]   = own.active;
        obj["direct_shipped_count"]  = own.shipped;
        obj["direct_total_count"]    = own.total;
        // ANTS-1907 — per-section etag emission (opt-in).
        if (includeSectionEtags) {
            const QString etag = etags.etagFor(sec);
            if (!etag.isEmpty()) obj["section_etag"] = etag;
        }
        // Self-only (un-rolled) check: if this section directly
        // owns bullets, all of which lack IDs, it is legacy-format.
        // Surface the slug at the top level (ANTS-1622) AND mark
        // the per-section object (ANTS-1714b) so a caller spotting
        // the discrepancy doesn't have to grep the slug against
        // the top-level array. Absent on well-tagged sections so
        // the response shape is unchanged for the common case.
        const auto self = direct.value(sec.slug,
                                       RoadmapIndex::SectionCounts{});
        if (self.total > 0 && self.totalWithId == 0) {
            obj["legacy_format"] = true;
            legacyFormatSections.append(sec.slug);
        }
        sections.append(obj);
    }
    return sections;
}

// ANTS-4710 — an UNPARSEABLE roadmap and one with genuinely no
// sections answered identically: total:0, no slugs, and nothing in the
// envelope marking which. A shared skill prescribes this one call as
// the whole answer to "which copy of the roadmap is authoritative", so
// an empty index gets reported as "no sections" when the true answer
// is "this file is not a roadmap" — a wrong answer with nothing in the
// envelope marking it wrong. The list path already warns on this
// shape; this is its twin.
//
// The discriminator is whether any id-bearing bullet parsed. None means
// nothing about the file was recognised; some means the file parsed and
// simply carries no headings, which is a different and far less
// alarming answer.
//
// Measured BEFORE the query filter, deliberately: a filter that
// matched nothing leaves an empty array for a reason that has nothing
// to do with the parse, and that case already ships its own counters.
void RemoteControl::RoadmapQueryCall::warnOnEmptySectionIndex(
        const QJsonArray &sections) {
    if (sections.isEmpty()) {
        bool anyIdBearing = false;
        for (const auto &v : std::as_const(rc.m_roadmapCacheBullets)) {
            if (!v.toObject().value(QStringLiteral("id")).toString().isEmpty()) {
                anyIdBearing = true;
                break;
            }
        }
        out["warning"] = anyIdBearing
            ? QStringLiteral(
                  "this roadmap parsed but carries no section headings, so "
                  "there are no slugs to return. total:0 here means \"no "
                  "sections\", NOT \"unreadable\".")
            : QStringLiteral(
                  "no section headings parsed AND no [PROJ-NNNN]-tagged "
                  "bullets, so total:0 means \"format not recognised\", NOT "
                  "\"this roadmap has no sections\". Check `source` and the "
                  "file itself before reporting it as sectionless.");
    }
}

// ANTS-4610 — narrow by section NAME. Matched against the headline AND
// the slug: a caller who has already seen a slug spells the slug, and a
// filter that took only one of the two answers half of them. Applied
// BEFORE pagination, so it makes room rather than competing with the
// soft cap (same order file_outline's `filter` uses).
//
// An unexplained empty array reads as "this roadmap has no sections",
// so the counters ship with it: zero matches has to be distinguishable
// from nothing to match against.
void RemoteControl::RoadmapQueryCall::filterSectionsByQuery(QJsonArray &sections) {
    if (!queryArg.isEmpty()) {
        const int considered = sections.size();
        const mcp::QueryMatcher matcher(queryArg, queryMode);  // ANTS-5104
        QJsonArray kept;
        for (const auto &v : std::as_const(sections)) {
            const QJsonObject s = v.toObject();
            if (matcher.matches(
                    s.value(QStringLiteral("headline")).toString() +
                        QChar('\n') +
                        s.value(QStringLiteral("slug")).toString())) {
                kept.append(v);
            }
        }
        sections = std::move(kept);
        out["query"]                 = queryEcho;
        out["sections_considered"]   = considered;
        out["sections_filtered_out"] = considered - sections.size();
    }
}

// ANTS-1729 — paginate / auto-truncate the section index with the
// same PaginationEngine the bullets path uses. Auto-pick (limit
// omitted → -1) measure-cuts the slice under the soft cap so a
// many-section roadmap stops busting the compact-index budget;
// explicit offset/limit let a caller page. legacy_format_sections
// stays the full-roadmap hint (a small slug list, not per-page).
// ANTS-4467 — `slugs_only:true`: a flat array of slug strings instead
// of the section objects.
//
// Reported by Vestige. On an 84-section roadmap the section_index reply
// exceeded the inline budget and offloaded, and the spill kept whole
// bodies for a prefix of rows and shape-only {index, bytes} stubs for
// the rest — the worst split for an index-shaped reply whose caller
// needs ONE key from EVERY row. They got slugs for 8 of 84 from a
// ~20 KB call, and fell back to grepping the headings, which rule 18
// asks sessions to avoid and which was strictly cheaper here.
//
// It lands squarely on the append path: roadmap_log's `section`
// argument documentation tells callers to get their slugs from this
// mode, so the spill broke the documented prerequisite for exactly the
// projects big enough to need an index. `fields:["sections"]` did not
// help, because the spill is driven by row bodies rather than by
// sibling top-level keys.
//
// 84 slugs is comfortably under 2 KB, so this never spills. It is
// deliberately a projection rather than a new mode: same filter, same
// drop rules, same ordering — only the row shape changes. Their more
// general fix (make the spiller shed FIELDS before it sheds ROWS, as
// workspace_search's `downshifted` path does) is the better answer for
// every index-shaped reply and is left open on the item.
void RemoteControl::RoadmapQueryCall::emitSectionPage(
        const QJsonArray &sections) {
    const bool slugsOnly =
        req.value(QStringLiteral("slugs_only")).toBool(false);
    if (slugsOnly) {
        QJsonArray slugs;
        for (const auto &v : std::as_const(sections))
            slugs.append(v.toObject().value(QStringLiteral("slug")));
        out["slugs"]       = slugs;
        out["slugs_only"]  = true;
        out["total"]       = slugs.size();
        // ANTS-5154 — opt-in, so the default list stays the small one.
        if (req.value(QStringLiteral("with_titles")).toBool()) {
            QJsonArray pairs;
            for (const auto &v : std::as_const(sections)) {
                const QJsonObject o = v.toObject();
                pairs.append(QJsonObject{
                    {QStringLiteral("slug"), o.value(QStringLiteral("slug"))},
                    {QStringLiteral("headline"), o.value(QStringLiteral("headline"))}});
            }
            out["slug_titles"] = pairs;
        }
    } else {
        const auto secPage =
            PaginationEngine::pageBullets(sections, offsetArg, limitArg, {},
                                          PaginationEngine::pageCapBytes(req));
        out["sections"] = secPage.slice;
        if (PaginationEngine::shouldEmitPaginationFields(
                callerPassedOffset, callerPassedLimit, secPage.truncated)) {
            out["offset"]    = secPage.offset;
            out["limit"]     = secPage.limit;
            out["total"]     = secPage.total;
            out["truncated"] = secPage.truncated;
            if (secPage.truncated) out["next_offset"] = secPage.nextOffset;
            // ANTS-7829 — say why a page is shorter than the limit asked for.
            const QString why = callerPassedLimit
                ? PaginationEngine::shortPageReason(secPage) : QString();
            if (!why.isEmpty()) out["page_reason"] = why;
        }
    }   // ANTS-4467 — end of the !slugsOnly branch
}

void RemoteControl::RoadmapQueryCall::emitSectionIndexHints(
        const QJsonArray &legacyFormatSections, bool useRawPredicate,
        int rawActiveTotal, int rawShippedTotal) {
    // ANTS-1622 — top-level legacy-format hint. Only emitted
    // when at least one section's direct bullets all lack
    // [PROJ-NNNN] ids — staying absent on well-tagged roadmaps
    // keeps the response shape unchanged for the common case.
    if (!legacyFormatSections.isEmpty()) {
        out["legacy_format_sections"] = legacyFormatSections;
        out["legacy_format_hint"] = QStringLiteral(
            "%1 section(s) carry bullets that lack [PROJ-NNNN] "
            "ids — the default bullets[] filter will return "
            "count:0 for those. Re-issue any bullets-mode query "
            "against those slugs with include_narrator_bullets:true "
            "to retrieve their content.")
                .arg(legacyFormatSections.size());
    }
    // ANTS-2052 — when the lean id-only predicate would have hidden ALL
    // active/shipped work on an id-less roadmap, we fell back to the raw
    // emoji predicate (rcRawFallback). Flag it at the top level and expose the true
    // raw count so a fresh session_orient bundle no longer reads as an
    // empty queue. raw_*_count is emoji-based; the per-section legacy hint
    // already steers a bullets-mode follow-up to include_narrator_bullets.
    if (useRawPredicate) {
        out["legacy_format"]     = true;
        out["raw_active_count"]  = rawActiveTotal;
        out["raw_shipped_count"] = rawShippedTotal;
    }
    // ANTS-1646 — surface duplicate-ID collisions detected during
    // cache fill. Stays absent on a clean roadmap so the envelope
    // shape is unchanged for the common path.
    if (!rc.m_roadmapCacheDuplicateIds.isEmpty()) {
        out["duplicate_ids"] = rc.m_roadmapCacheDuplicateIds;
    }
}

// ANTS-1922 — bundles branch. Groups the active subset (📋/🚧) into
// thematic work-bundles by headline-token similarity, flagging items
// a shipped sibling may already cover (possibly_resolved_by) or a
// body gate-marker blocks (gate_note). Active-only; a passed `status`
// is ignored (INV-7). Early return like section_index; reads the warm
// cache with no re-parse (INV-8). Lazy-fills via rcBuildBulletCacheArray
// when a prior section-mode call left the bullet cache empty on a hit
// (mirror of the section_index lazy-fill; the helper keeps section_slug
// on the shared cache for a follow-up section_index call within the TTL).
auto RemoteControl::RoadmapQueryCall::bundles() -> QJsonDocument {
    if (auto r = fillBulletsIfCold()) return *r;
    const int cap = (rc.m_bundleSoftCapOverride > 0)
                        ? rc.m_bundleSoftCapOverride
                        : PaginationEngine::softCapBytes();
    QJsonObject env = buildRoadmapBundlesEnvelope(rc.m_roadmapCacheBullets, cap);
    // ANTS-6388 — the bundles envelope is built fresh, so carry the
    // backend witness every other mode stamps onto `out`.
    stampRoadmapSource();
    ants::copyPresentKeys(out, env, {"source", "file_ahead_of_store",
                                     "file_highest_id", "store_high_water"});
    return QJsonDocument(env);
}

// ANTS-6129 — the bullet-list tail the section= and full-file paths
// share. Each path used to carry its own copy, and fixes such as
// ANTS-3560 and ANTS-4423 reached one copy before the other.
//
// pruneAndFilter — ANTS-1398 + ANTS-1425: drop rollup and narrator
// bullets unless the caller opts each class back in, then apply the
// keyword, kind, source and priority filters. The two counts let an empty result
// say which step emptied it (ANTS-1538, ANTS-3560): idBearing is taken
// after the ID-prune and before the keyword filter.
auto RemoteControl::RoadmapQueryCall::pruneAndFilter(QJsonArray &filtered) -> ListCounts {
    ListCounts n;
    n.beforeIdPrune = filtered.size();
    QJsonArray pruned;
    for (const auto &v : std::as_const(filtered)) {
        if (!shouldDropUnnumbered(v)) pruned.append(v);
    }
    filtered = std::move(pruned);
    n.idBearing = filtered.size();
    // ANTS-3391 — before pagination, so count / next_offset reflect the
    // narrowed set.
    applyQueryFilter(filtered);
    applyKindFilter(filtered);   // ANTS-4836
    applySourceFilter(filtered); // ANTS-4985
    applyFromReviewFilter(filtered);
    applyPriorityFilter(filtered);
    return n;
}

// emitBulletPage — projection, body cap, bullet_fields, paging, the
// envelope echoes and the empty-result warning. inSection words the
// warning for one section and skips the whole-file format check.
void RemoteControl::RoadmapQueryCall::emitBulletPage(QJsonArray &filtered, const ListCounts &n,
        bool inSection) {
    // ANTS-3543 — auto-downshift a would-be-truncated fat list to its
    // headline-only projection, so a scanning caller keeps every id and
    // headline rather than losing the tail. Off when the caller asked for
    // lean rows (headline_only) or for bodies (include_body). ANTS-4837 —
    // and under a caller-chosen row shape, which the fixed four-key shape
    // would silently discard.
    const bool wantDownshift =
        (mode != QLatin1String("headline_only")) && !includeBody
        && bulletFields.isEmpty();
    // ANTS-3577 — project the FULL filtered set before pagination, so the
    // soft-cap measure counts the bytes that will be emitted and more rows
    // fit per page (ANTS-1881 INV-6). ANTS-5703 — a plain list (no
    // include_body, no bullet_fields) takes the same lean shape: kind,
    // lanes, source and the duplicate headline are on request only.
    if (mode == QLatin1String("headline_only"))
        rcProjectHeadlineOnly(filtered);
    else if (!includeBody && bulletFields.isEmpty())
        rcProjectListDefault(filtered);
    // ANTS-4630 — cap bodies before pagination too, on the same principle:
    // a body measured larger than it will be emitted drops rows that fit.
    // ANTS-5467 — at the list cap, which max_body_bytes may lower.
    const qsizetype beforeBodyMatch = filtered.size();
    if (includeBody) {
        applyBodyMatch(filtered, true);  // ANTS-5468 — before the cap
        rcCapBodyFields(filtered, listBodyCap);
        announceListCap(out);
    }
    QStringList filteredIds;   // ANTS-7350 — before bullet_fields drops `id`
    filteredIds.reserve(filtered.size());
    for (const auto &v : std::as_const(filtered))
        filteredIds.append(v.toObject().value(QStringLiteral("id")).toString());
    // ANTS-4837 — bullet_fields before pagination as well, after the body
    // cap so a kept `body` is still capped.
    projectAndReportBulletFields(filtered);
    // ANTS-1436-INV-11 — pagination via PaginationEngine.
    PaginationEngine::PageResult page;
    if (rc.m_roadmapQueryWhole) {   // ANTS-5801 — see the member's comment
        page.slice = filtered;
        page.total = static_cast<int>(filtered.size());
    } else {
        page = PaginationEngine::pageBullets(
            filtered, offsetArg, limitArg,
            wantDownshift ? PaginationEngine::RowProjector(&rcProjectHeadlineOnly)
                          : PaginationEngine::RowProjector{},
            PaginationEngine::pageCapBytes(req));
    }
    // ANTS-1517 — strip bodies when include_body is false (a no-op when
    // the headline_only projection already dropped them).
    if (!includeBody) rcStripBodyFields(page.slice);
    for (const QString &id : filteredIds.mid(page.offset, page.slice.size()))
        emittedIds.insert(id);
    out["ok"] = true;
    out["bullets"] = page.slice;
    // ANTS-4362 — say when the bodies were withheld. A status- or
    // section-filtered list strips them unless include_body is passed,
    // since it can match the whole roadmap; an id/ids fetch returns them.
    // Silent, the reply read as though those bullets had no bodies.
    // ANTS-7350 — the why lives in the include_body schema text.
    if (!includeBody && mode != QLatin1String("headline_only")
        && !page.slice.isEmpty())
        out["bodies_omitted"] = true;
    out["path"] = path;
    // ANTS-1247-INV-10: count is post-filter post-pagination size.
    out["count"] = page.slice.size();
    // ANTS-1247-INV-7: filter echo (canonicalised lowercase).
    out["filter"] = filterEcho;
    if (!queryArg.isEmpty()) {  // ANTS-3391
        out["query"] = queryEcho;
        // ANTS-5257 — what the search covered, so a zero-hit reply says
        // where it looked rather than reading as "no such item".
        out["query_fields"] =
            QJsonArray::fromStringList(
                mcp::QueryMatcher::bulletFields(queryHeadlineOnly));
    }
    if (!kindArg.isEmpty())  out["kind"]  = kindArg;   // ANTS-4836
    echoSourceFilters();
    echoPriorityFilter();
    if (PaginationEngine::shouldEmitPaginationFields(
            callerPassedOffset, callerPassedLimit, page.truncated)) {
        out["offset"]    = page.offset;
        out["limit"]     = page.limit;
        out["total"]     = page.total;
        out["truncated"] = page.truncated;
        if (page.truncated) out["next_offset"] = page.nextOffset;
        // ANTS-7829 — say why a page is shorter than the limit asked for.
        const QString why = callerPassedLimit
            ? PaginationEngine::shortPageReason(page) : QString();
        if (!why.isEmpty()) out["page_reason"] = why;
    }
    // ANTS-3543 — emit only when a downshift fired (truthy-only, like
    // truncated). Rows are then headline-shaped and the tail is complete.
    if (page.downshifted) out["downshifted"] = true;
    // Why an empty result is empty: at most one warning, first match wins.
    // Without one, {ok:true, bullets:[], count:0} reads as "no work".
    if (filtered.isEmpty()) {
        const QString where =
            inSection ? QStringLiteral(" in this section") : QString();
        // ANTS-3583 — on the whole-file path, does the FILE have any
        // [PROJ-NNNN]-tagged bullet? That is a property of the file, not
        // of the status filter, which can zero the counts on a prose or
        // milestone roadmap and leave a bare count:0 (perch feedback
        // 2026-07-18). The scan stops at the first id-bearing bullet.
        bool fileHasIdBearingBullet = true;
        if (!inSection) {
            fileHasIdBearingBullet = false;
            for (const auto &v : std::as_const(rc.m_roadmapCacheBullets)) {
                if (!shouldDropUnnumbered(v)) { fileHasIdBearingBullet = true; break; }
            }
        }
        // ANTS-4861 — not on a store-served read: every stored item carries
        // an id, so an empty set there means no items, never an unparsed
        // format.
        if (!fileHasIdBearingBullet &&
            rc.m_roadmapCacheSource != QLatin1String("store") &&
            !includeNarratorBullets && !includeSectionHeaders) {
            out["parseable_bullets"] = 0;
            out["warning"] = QStringLiteral(
                "this roadmap has no [PROJ-NNNN]-tagged bullets that "
                "roadmap_query can parse (it is prose/milestone-style). "
                "count:0 means \"format not recognised\", NOT \"no outstanding "
                "work\" — identical on every status filter. Re-issue with "
                "include_narrator_bullets:true to see the raw bullets.");
        } else if (bodyMatchActive && beforeBodyMatch > 0) {
            // ANTS-7809 — body_match dropped every row the filters kept.
            out["warning"] = QStringLiteral(
                "no bullet%1 holds body_match \"%2\" (%3 bullet(s) searched).")
                    .arg(where, bodyMatchEcho, QString::number(beforeBodyMatch));
        } else if (!queryArg.isEmpty() && n.idBearing > 0) {
            // ANTS-3560 / ANTS-4423 — the keyword query, not the ID filter,
            // emptied a set of id-bearing bullets. A space- or
            // comma-separated multi-id query is the common cause (Rolodex).
            out["warning"] = QStringLiteral(
                "no bullet%1 matched query \"%2\" (%3 id-bearing bullet(s) "
                "searched). If you passed multiple space/comma-separated "
                "ids, use ids:[...] or query one id at a time.")
                    .arg(where, queryEcho, QString::number(n.idBearing));
        } else if (n.idBearing > 0 &&
                   (!kindArg.isEmpty() || !sourceArgs.isEmpty() || fromReviewArg
                    || !priorityArgs.isEmpty())) {
            // ANTS-4971 — one of these filters emptied it; the result is correct, not a malformed roadmap.
            out["warning"] = QStringLiteral(
                "no id-bearing bullet%1 matched the kind/source filter and any priority filter (%2 "
                "id-bearing bullet(s) considered). The result is complete: "
                "no item%3 carries that value.")
                    .arg(where, QString::number(n.idBearing),
                         inSection ? QStringLiteral(" here") : QString());
        } else if (n.beforeIdPrune > 0 && n.idBearing == 0 &&
                   !includeNarratorBullets && !includeSectionHeaders) {
            // ANTS-1538 — the default ID filter dropped every bullet:
            // common on GFM task-list or older roadmaps with no
            // [PROJ-NNNN] tokens. Name the opt-ins.
            out["warning"] = QStringLiteral(
                "default ID-filter dropped all %1 bullet(s)%2 (every entry "
                "was either a rollup-summary or narrator-prose line with "
                "no [PROJ-NNNN] id). Re-issue with "
                "include_narrator_bullets:true and/or "
                "include_section_headers:true to see them.")
                    .arg(QString::number(n.beforeIdPrune), where);
        }
    }
    // ANTS-1398-INV-5, ANTS-1425, ANTS-1517 — echo each opt-in only when
    // the caller set it, so the default envelope stays trim on the wire.
    if (hasIncludeHeadersArg) {
        out["include_section_headers"] = includeSectionHeaders;
    }
    if (hasIncludeNarratorsArg) {
        out["include_narrator_bullets"] = includeNarratorBullets;
    }
    if (hasIncludeBodyArg) {
        out["include_body"] = includeBody;
    }
    // ANTS-1437 — mode echo only when caller set the arg
    // (default-back-compat envelope shape per INV-1).
    if (hasModeArg) out["mode"] = mode;
}

// ANTS-1287 — section branch. ANTS-5315 — `version` arrives here too.
auto RemoteControl::RoadmapQueryCall::sectionOrVersion() -> QJsonDocument {
    auto &text = loadedText();
    // INV-9: ensure we have an index even on a cache HIT taken
    // earlier in section-less mode (and vice versa).
    if (auto r = fillIndexIfCold()) return *r;
    const auto *sec = versionArg.isEmpty()
        ? RoadmapIndex::findBySlug(rc.m_roadmapIndex, section)
        : RoadmapIndex::findByVersion(rc.m_roadmapIndex, versionArg);
    if (!sec && !versionArg.isEmpty()) {
        // ANTS-5315 — say which versions there are, so the next call can
        // name one instead of guessing.
        QJsonArray versions;
        for (const auto &s : std::as_const(rc.m_roadmapIndex)) {
            const QString v = RoadmapIndex::versionOfTitle(s.headingText);
            if (!v.isEmpty()) versions.append(v);
        }
        out["ok"] = false;
        out["error"] = QStringLiteral("no section is titled with version %1")
                           .arg(versionArg.left(32));
        out["code"] = QStringLiteral("bad_version");   // as changelog_query names it
        out["versions"] = versions;
        return QJsonDocument(out);
    }
    if (!sec) {
        // ANTS-1287-INV-10 — bad_section, hygiene parity with INV-11.
        const QString verbatim = rcdetail::sanitiseEcho(section);
        // ANTS-1524 — distinguish off-case slug from genuinely
        // unknown slug. Slugs are canonically lowercase; an
        // LLM caller that passed "Performance" instead of
        // "performance" gets a loud `bad_case` refusal with
        // the canonical form surfaced, instead of the silent
        // "doesn't exist" reading that bad_section conveys.
        const QString sectionCi = section.toLower();
        for (const auto &s : std::as_const(rc.m_roadmapIndex)) {
            if (s.slug.toLower() == sectionCi && s.slug != section) {
                out["ok"]             = false;
                out["error"]          = QStringLiteral(
                    "section slug case mismatch: \"%1\" — did you "
                    "mean \"%2\"?").arg(verbatim, s.slug);
                out["code"]           = QStringLiteral("bad_case");
                out["canonical_slug"] = s.slug;
                return QJsonDocument(out);
            }
        }
        out["ok"] = false;
        out["error"] = QStringLiteral("unknown section: %1").arg(verbatim);
        out["code"] = QStringLiteral("bad_section");
        return QJsonDocument(out);
    }

    QJsonArray sectionBullets;
    QString sectionEtag;   // ANTS-1907 — emitted on the response.
    // ANTS-5094 — the cache holds no bodies (ANTS-1346 § 4's budget), so a
    // call that needs them, to emit or to match `query` against, reads the
    // section afresh. ANTS-7297 — a headline-only query needs none.
    const bool needBodies =
        includeBody || (!queryArg.isEmpty() && !queryHeadlineOnly);
    if (!needBodies && rc.m_roadmapSectionCache.contains(sec->slug)) {
        sectionBullets = rc.m_roadmapSectionCache.value(sec->slug);
        // ANTS-1907 — cache hit path: etag was computed on insert.
        sectionEtag = rc.m_roadmapSectionEtags.value(sec->slug);
        // ANTS-1346 — bump to MRU front.
        rc.m_roadmapSectionLru.removeOne(sec->slug);
        rc.m_roadmapSectionLru.prepend(sec->slug);
    } else {
        // ANTS-4431 — the call's shared provider, NOT a second one. This
        // branch used to construct its own and read ROADMAP.md a second
        // time in the same call, through an object the miss block's could
        // not reach.
        if (text.openFailed())
            return readFailed();
        // ANTS-3863 — full() before the dispatch, deliberately: the section
        // etag below is computed from the slice on BOTH backends, so this
        // branch needs every byte whatever the dispatch decides.
        // ANTS-4431 — but it is no longer a SECOND read: on a cold call the
        // miss block above already memoised the body through this same
        // provider, and on a cache hit this is the call's only read.
        const QString slice = RoadmapIndex::sliceSection(text.full(), *sec);
        // ANTS-1907 — compute the per-section etag from the sliced
        // bytes once, cache by slug. Skips dispatch-layer's whole-
        // file etag; the per-section value is invariant under edits
        // to OTHER sections, which is the whole point.
        sectionEtag = rcComputeSectionEtag(slice);
        rc.m_roadmapSectionEtags.insert(sec->slug, sectionEtag);
        // ANTS-3793 — the ONE site where "swap the call" is not the whole
        // change. The markdown path slices this section's TEXT and parses
        // the slice, which a store cannot do: it holds records, not lines.
        // So the store path takes the project's whole record list and
        // filters by sectionSlug. INV-2 makes the two agree field-for-field
        // on content, and § 2.1.1 fills sectionSlug from the same stateful
        // slugger the index used, so the filter selects the same bullets
        // the slice would have. `fromStore` is what tells them apart — a
        // store-backed project must not be handed a text slice, and an
        // unmigrated one must keep slicing exactly as it does today.
        // roadmapStoreServes() answers the dispatch WITHOUT materialising
        // records, which matters here: INV-9 keeps section mode off the
        // whole-file parse, and asking the question by reading everything
        // would spend exactly what that invariant saves.
        RoadmapSource::ReadError srcWhy = RoadmapSource::ReadError::None;
        QString srcErr;
        QVector<RoadmapParse::BulletRecord> bullets;
        const bool fromStore =
            rc.roadmapStoreServes(callerCanonical, text, &srcWhy, &srcErr);
        if (srcWhy != RoadmapSource::ReadError::None)
            return refuseRoadmapSource(srcWhy, srcErr);
        // ANTS-4819 — the section's own slug AND its descendants'.
        // The markdown arm below parses the SLICE, which spans the
        // nested headings, and mode:"section_index" tallies the
        // same descendants through rollupCounts. Filtering on one
        // slug answered nothing for every parent heading while the
        // index promised its children's bullets.
        //
        // ANTS-4824 — hoisted out of the store arm because the emission
        // loop needs it on both: it is what tells a slug the index
        // actually placed under this heading from a slice-local artifact.
        const QStringList subtreeSlugList =
            RoadmapIndex::descendantSlugs(rc.m_roadmapIndex, *sec);
        const QSet<QString> subtreeSlugs(subtreeSlugList.cbegin(),
                                         subtreeSlugList.cend());
        // ANTS-6641 / ANTS-5923 — the project root's declaration, not the
        // caller's folder's: a subdirectory caller has no .ants/project.json.
        const RoadmapParse::IdFormat sectionDecl =
            ProjectSettings::idFormatFor(rcProjectRootFor(callerCanonical));
        if (fromStore) {
            // ANTS-7349 — the store builds only this subtree's records.
            bullets = rc.roadmapBullets(callerCanonical, text,
                                        /*includeArchive=*/false,
                                        &srcWhy, &srcErr, &subtreeSlugs);
            if (srcWhy != RoadmapSource::ReadError::None)
                return refuseRoadmapSource(srcWhy, srcErr);
            // The markdown fallback inside roadmapBullets() ignores the set.
            bullets.removeIf([&subtreeSlugs](const RoadmapParse::BulletRecord &b) {
                return !subtreeSlugs.contains(b.sectionSlug);
            });
        } else {
            bullets = RoadmapParse::parseBullets(slice, sectionDecl);   // ANTS-3771
        }
        // ANTS-2225 — pass-heading fallback. parseBullets engages its
        // `#### Pass N.M` reader only when it sees >= 2 pass headings AND
        // >= 2 status markers across its INPUT (RoadmapParse::detectRoadmapFormat). A
        // single-section slice may carry just one pass heading, so
        // slice-local detection fails and the synthesised bullet is
        // dropped — the section reads "prose"/empty even though
        // session_orient active_bullets, an id-query, and mode:section_index
        // all surface it from the whole-file parse. When the slice parsed
        // empty, fall back to the authoritative whole-file parse filtered
        // to this slug: the global parse has the pass-heading context, and
        // parseBullets' sectionSlug is the same global slug the index uses
        // (the section_index tally relies on that). INV-9's
        // "section mode doesn't pre-fill the full cache" is preserved for
        // the common (non-empty-slice) path; the whole-file parse runs only
        // on this otherwise-empty branch. A non-pass-heading doc yields no
        // bullet for the slug here, so the section stays empty as before.
        // ANTS-3793 — markdown-path only. The store path already filtered
        // the whole-project record list by slug, so this recovery would
        // re-run it against a text parse the store path never made; and
        // § 5 scopes the store backend to ants-v1, which is not the
        // pass-headings dialect this fallback exists for.
        if (!fromStore && bullets.empty()) {
            const auto whole = RoadmapParse::parseBullets(   // ANTS-3771
                text.full(), sectionDecl);
            QVector<RoadmapParse::BulletRecord> filtered;
            for (const auto &b : whole)
                if (b.sectionSlug == sec->slug) filtered.append(b);
            if (!filtered.empty()) bullets = std::move(filtered);
        }
        // ANTS-1696 — classify the slice ONLY when parseBullets
        // found nothing. The hint exists to disambiguate a
        // "section is a table" empty from a truly empty section;
        // computing it for bullet-rich slices wastes cycles and
        // would just emit shape:"prose" for the inline rationale
        // text most bullets carry above them. Cache by slug so
        // subsequent section= hits don't re-classify. Runs after the
        // ANTS-2225 fallback so a recovered pass-heading bullet
        // suppresses the (now-wrong) prose hint.
        if (bullets.empty()) {
            rc.m_roadmapSectionShape.insert(sec->slug,
                                         rcSectionShape(slice));
        }
        // ANTS-1517 — body (truncated). ANTS-5468 — whole when body_match or
        // `query` reads it, so text past the cap is seen; the list cap is
        // applied after the filters.
        sectionBullets = rcBuildBulletCacheArray(
            bullets, bodyMatchActive || (!queryArg.isEmpty() && !queryHeadlineOnly)
                         ? kRoadmapQueryBodyCacheCap
                         : kRoadmapQueryBodyCap);   // ANTS-4557
        for (qsizetype i = 0; i < sectionBullets.size(); ++i) {
            // ANTS-1287-INV-7, narrowed by ANTS-4824: a slug the index
            // placed in this subtree is that bullet's own and is kept, so
            // a child bullet names its own section and the value can be
            // fed back to op:"append". Anything else is a slice-local
            // slugger artifact and falls back to the requested slug.
            QJsonObject o = sectionBullets.at(i).toObject();
            const QString own = o.value(QStringLiteral("section_slug")).toString();
            o["section_slug"] = subtreeSlugs.contains(own) ? own : sec->slug;
            sectionBullets[i] = o;
        }
        {
            QJsonArray cached = sectionBullets;   // ANTS-5094 — no bodies
            rcStripBodyFields(cached);
            rc.m_roadmapSectionCache.insert(sec->slug, cached);
        }
        // ANTS-1346 — push slug to MRU front and evict tail if
        // the cap is exceeded. removeOne is a no-op on first
        // insert; harmless on duplicate-key re-insert path.
        rc.m_roadmapSectionLru.removeOne(sec->slug);
        rc.m_roadmapSectionLru.prepend(sec->slug);
        while (rc.m_roadmapSectionLru.size() > kRoadmapSectionCacheCap) {
            const QString evicted = rc.m_roadmapSectionLru.takeLast();
            rc.m_roadmapSectionCache.remove(evicted);
            rc.m_roadmapSectionShape.remove(evicted);  // ANTS-1696 — lockstep.
            rc.m_roadmapSectionEtags.remove(evicted);  // ANTS-1907 — lockstep.
        }
    }

    // ANTS-1907 — section_etag_match short-circuit. When the caller
    // hands back the etag we issued on a prior section= response, and
    // it still matches the current per-section hash, return an
    // unchanged envelope that costs ~50 bytes (vs the full bullets[]
    // body that often runs >5 KB on a dense section). Composes with
    // the dispatch-layer file etag (the file etag flips on any edit;
    // the section etag is invariant under edits to OTHER sections,
    // which is the whole point — see ROADMAP entry's "cross-section
    // loops" rationale). Section-only contract: a caller asking
    // section=foo and getting unchanged knows ONLY about foo.
    const QString sectionEtagMatch =
        req.value(QStringLiteral("section_etag_match")).toString();
    if (!sectionEtagMatch.isEmpty() && sectionEtagMatch == sectionEtag) {
        QJsonObject hit;
        hit["ok"]           = true;
        hit["unchanged"]    = true;
        hit["section"]      = sec->slug;
        hit["section_etag"] = sectionEtag;
        hit["path"]         = path;
        return QJsonDocument(hit);
    }

    // ANTS-1287-INV-8: status filter applies post-section.
    QJsonArray filtered;
    if (filter == QLatin1String("all")) {
        filtered = sectionBullets;
    } else {
        for (const auto &v : std::as_const(sectionBullets)) {
            const QString s = v.toObject().value(QStringLiteral("status")).toString();
            const bool keep = keepStatus(s);   // ANTS-5376
            if (keep) filtered.append(v);
        }
    }
    // ANTS-1398-INV-3b — section-mode emission prunes, filters and pages
    // through the shared tail (ANTS-6129).
    const ListCounts counts = pruneAndFilter(filtered);
    emitBulletPage(filtered, counts, /*inSection=*/true);
    out["section"] = sec->slug;
    // ANTS-4758 — name the nested sections this reply also covers
    // (ANTS-4819), so a caller can descend or tell a direct bullet from a
    // nested one by its own section_slug. Absent when there are none.
    {
        QStringList nested = RoadmapIndex::descendantSlugs(rc.m_roadmapIndex, *sec);
        nested.removeAll(sec->slug);
        if (!nested.isEmpty())
            out["subsections"] = QJsonArray::fromStringList(nested);
    }
    // ANTS-1907 — always echo the section's etag on a section=
    // response so the caller can hand it back as section_etag_match
    // on the next call and short-circuit when only OTHER sections
    // have changed (file-level etag would invalidate every read).
    out["section_etag"] = sectionEtag;
    // ANTS-1696 — surface the section_shape hint when parseBullets
    // (NOT the status filter) returned zero entries AND the slice
    // has non-bullet content. Lets a caller distinguish a "table
    // / prose section, use Read" empty from a "genuinely empty"
    // empty. Gated on sectionBullets.isEmpty() per INV-4: a section
    // whose bullets the status filter happened to drop is NOT
    // shape-hinted (the parsed set wasn't actually empty). Cache-
    // hit path: m_roadmapSectionShape was populated alongside
    // m_roadmapSectionCache, so the hint survives a second hit.
    if (sectionBullets.isEmpty() &&
        rc.m_roadmapSectionShape.contains(sec->slug)) {
        const QJsonObject shape =
            rc.m_roadmapSectionShape.value(sec->slug);
        const QString s =
            shape.value(QStringLiteral("shape")).toString();
        if (s != QLatin1String("empty")) {
            out["section_shape"]    = s;
            out["non_bullet_lines"] =
                shape.value(QStringLiteral("non_bullet_lines"))
                    .toInt();
        }
    }
    // ANTS-1646 — section-mode emission picks up the cached
    // duplicate descriptors only when m_roadmapCacheBullets has
    // been populated by a prior full-file / section_index call.
    // Pure section-only first hits stay quiet (cache may be cold).
    // ANTS-1882 — filter to entries whose occurrences[] include
    // a bullet inside THIS section, so the field is section-
    // bound (preserves per-section ETag invariance: an edit to
    // section B that introduces / removes a duplicate not
    // involving foo does NOT shift foo's response payload).
    if (!rc.m_roadmapCacheDuplicateIds.isEmpty()) {
        const QJsonArray scoped = rcFilterDuplicateIdsForSection(
            rc.m_roadmapCacheDuplicateIds, sec->slug);
        if (!scoped.isEmpty()) {
            out["duplicate_ids"] = scoped;
        }
    }
    return QJsonDocument(out);
}

auto RemoteControl::RoadmapQueryCall::refuseUnrecognisedFormat() -> std::optional<QJsonDocument> {
    auto &text = loadedText();
    // ANTS-1429 — unrecognised_format gate. After cache fill /
    // lazy fill, if the parsed bullet count is zero AND the file
    // is larger than the conservative stub threshold, return a
    // typed error envelope rather than the legitimate-but-
    // misleading {ok:true, bullets:[], count:0} shape. Single
    // gate site covers cache-hit, cache-miss, and lazy-fill
    // paths because all three populate m_roadmapCacheBullets
    // from the same parseBullets call.
    //
    // ANTS-1462 — header-inventory fallback: when the bullet
    // parser yielded zero entries but the file still has ##/###
    // headings, return them as a section inventory instead of
    // refusing. Bullets-mode doesn't call buildIndex upstream,
    // so the fallback path does a lazy call (refusal-path only;
    // cost is bounded by the file size).
    //
    // ANTS-1463 — refusal envelope carries shared hint +
    // expected_format[] fields so callers can act on what the
    // parser was expecting without reading the source.
    //
    // ANTS-4861 — never on a store-served read. A migrated project whose store
    // holds no items has no bullets because it has no items; the fallback sent
    // the caller back to Read the markdown the store replaces.
    if (rc.m_roadmapCacheBullets.isEmpty() &&
        rc.m_roadmapCacheSource != QLatin1String("store") &&
        fi.size() > kRoadmapMinParseableSize) {
        // Bullets-mode fallback (ANTS-1462): re-read the file for
        // a lazy buildIndex. This is the refusal path — cost of
        // one extra read is bounded and acceptable. Cache m_roadmapIndex
        // for any subsequent section_index query against the same file.
        if (rc.m_roadmapIndex.isEmpty()) {
            const QString &md = text.full();   // ANTS-4433
            if (!md.isEmpty())
                rc.m_roadmapIndex = RoadmapIndex::buildIndex(md);
        }
        if (!rc.m_roadmapIndex.isEmpty()) {
            return QJsonDocument(buildHeaderInventoryEnvelope(
                rc.m_roadmapIndex, path, fi.size(),
                req.value(QStringLiteral("check_sync")).toBool()));
        }
        QJsonObject env;
        env["ok"]    = false;
        env["code"]  = QStringLiteral("unrecognised_format");
        env["error"] = QStringLiteral(
            "roadmap_query: \"%1\" parsed zero bullets from %2 "
            "bytes — format not recognised")
                .arg(path, QString::number(fi.size()));
        env["path"]            = path;
        env["bytes"]           = fi.size();
        env["hint"]            = kUnrecognisedFormatHint();
        env["expected_format"] = kUnrecognisedFormatExpected();
        return QJsonDocument(env);
    }
    return std::nullopt;
}

// ANTS-4079 § 2.4 — `links` on an id / ids fetch, read from the store's
// relationship rows. A bullet with none omits the key; list and section
// queries never carry it, to keep survey rows lean. A markdown-backed
// project has no rows, so nothing is attached there.
void RemoteControl::RoadmapQueryCall::attachLinks(QJsonArray &arr) {
    auto &text = loadedText();
    if (callerCanonical.isEmpty() || arr.isEmpty())
        return;
    RoadmapSource::ReadError linkWhy = RoadmapSource::ReadError::None;
    RoadmapStore *store = rc.roadmapStoreOrNull(&linkWhy, nullptr);
    if (!store)
        return;
    const auto pid = RoadmapSource::migratedProject(
        *store, rcProjectRootFor(callerCanonical), text, nullptr, &linkWhy);
    if (!pid)
        return;
    for (qsizetype k = 0; k < arr.size(); ++k) {
        QJsonObject b = arr.at(k).toObject();
        const auto pk = store->findItem(*pid, b.value(QStringLiteral("id")).toString());
        if (!pk)
            continue;
        const auto rows = store->linksFor(*pk);
        if (!rows || rows->isEmpty())
            continue;
        b[QStringLiteral("links")] = RoadmapLinks::toJson(*rows);
        arr.replace(k, b);
    }
}

// ANTS-6244 — the targeted (id and ids) paths' shared tail: links, body_match,
// the body strip or cap, the two projections, and their echoes. ANTS-4079,
// 5468, 4904, 4837 and 4981 each had to patch both copies.
void RemoteControl::RoadmapQueryCall::shapeTargetedRows(QJsonArray &matches) {
    attachLinks(matches);     // ANTS-4079
    applyBodyMatch(matches);  // ANTS-5468 — before the cap
    if (hasIncludeBodyArg && !includeBody) rcStripBodyFields(matches);
    // ANTS-4904 — `body_from_end` is honoured on the TARGETED path only. A
    // list query's 2000-char cap is a payload bound across many rows; this
    // flag answers "where does THIS item stand", which is an id fetch.
    else rcCapBodyFields(matches, idBodyCap,
                         req.value(QStringLiteral("body_from_end"))
                             .toBool(false));  // ANTS-3402
    // ANTS-1881 — the targeted projection (second emission surface; INV-5
    // anchors the dual-surface requirement). After the body strip, so the
    // projected object has the same key set whatever include_body says.
    if (mode == QLatin1String("headline_only")) {
        rcProjectHeadlineOnly(matches);
    }
    // ANTS-4837 — after the strip and cap for the same reason.
    projectAndReportBulletFields(matches);
    if (bodyCapClamped && !(hasIncludeBodyArg && !includeBody)) {
        out["body_cap_clamped"]         = true;   // ANTS-4981
        out["max_body_bytes_effective"] = idBodyCap;
    }
    if (hasModeArg) out["mode"] = mode;
    if (hasIncludeBodyArg) out["include_body"] = includeBody;
}

// ANTS-1856 — single-item fetch. Runs on the full bullets cache
// (section= is rejected upstream when id is set, so the cache is
// the whole-file array here), bypassing the status filter and
// pagination: an explicit id request wants THAT item regardless of
// lifecycle, and the result is at most a handful of bullets. Body
// is included by default for an id fetch — the intent is "give me
// the whole item" — and stripped only on an explicit
// include_body:false. A case-only mismatch returns bad_case with
// the canonical id so a wrong-case caller gets the exact spelling
// (mirrors section= ANTS-1524) rather than a bare found:false.
auto RemoteControl::RoadmapQueryCall::byId() -> QJsonDocument {
    QJsonArray matches;
    for (const auto &v : std::as_const(rc.m_roadmapCacheBullets)) {
        if (v.toObject().value(QStringLiteral("id")).toString() == idArg)
            matches.append(v);
    }
    if (matches.isEmpty()) {
        QString canonical;
        for (const auto &v : std::as_const(rc.m_roadmapCacheBullets)) {
            const QString bid =
                v.toObject().value(QStringLiteral("id")).toString();
            if (!bid.isEmpty() &&
                bid.compare(idArg, Qt::CaseInsensitive) == 0) {
                canonical = bid;
                break;
            }
        }
        if (!canonical.isEmpty()) {
            out["ok"] = false;
            out["error"] = QStringLiteral(
                "id case mismatch: \"%1\" — did you mean \"%2\"?")
                    .arg(idArg, canonical);
            out["code"] = QStringLiteral("bad_case");
            out["canonical_id"] = canonical;
            return QJsonDocument(out);
        }
        // ANTS-3387 — an id-token-SHAPED locator that fails the
        // canonical PROJ-NNNN gate (e.g. a digit-leading prefix like
        // "3D_E-0022") is never adopted as a bullet id, so a bare
        // found:false reads as "the item vanished". Name the real
        // cause: bad_id_format + the canonical-form hint. Placed after
        // the case-mismatch check so a conforming wrong-case id still
        // gets the friendlier bad_case.
        if (rcIsNonconformingIdToken(idArg)) {
            out["ok"]    = false;
            out["code"]  = QStringLiteral("bad_id_format");
            out["error"] = QStringLiteral(
                "id \"%1\" is id-shaped but not a canonical "
                "[PROJ-NNNN] token (roadmap-format.md § 3.5.1 requires "
                "a letter-leading prefix); a bullet authored with such "
                "a token is addressable only by its headline.")
                    .arg(idArg);
            out["id"]   = idArg;
            out["hint"] = QStringLiteral(
                "Canonical ids are letter-led "
                "(<LETTER><alnum/_/->*-<N>, e.g. ANTS-1234). A "
                "digit-leading prefix never parses as a project id — "
                "re-target this bullet by `headline`.");
            return QJsonDocument(out);
        }
    }
    noteEmittedIds(matches);   // ANTS-7350
    shapeTargetedRows(matches);
    out["ok"]      = true;
    out["bullets"] = matches;
    out["path"]    = path;
    out["count"]   = matches.size();
    out["id"]      = idArg;
    out["found"]   = !matches.isEmpty();
    // ANTS-1646 — surface duplicate-id descriptors (cache is the
    // full-file array, so they are current) when the same id was
    // seen on more than one bullet — exactly the case an id fetch
    // most needs to flag (matches.size() > 1).
    emitScopedDuplicateIds();
    // ANTS-6918 — last, as on the ids path, so it measures the whole reply.
    shrinkToFit(out);   // ANTS-5477
    return QJsonDocument(out);
}

// ANTS-1726 — multi-item fetch by id-set. Same shape as the
// singular `id` branch: scans m_roadmapCacheBullets ONCE in
// document order, keeping bullets whose id is in the requested
// set. Result preserves the roadmap's document order (NOT the
// input order). Body included by default; explicit
// include_body:false strips. The envelope carries matched_ids[]
// and missing_ids[] so a caller can spot stale/typoed ids
// without diffing the input array against bullets[].id.
auto RemoteControl::RoadmapQueryCall::byIds() -> QJsonDocument {
    // ANTS-3387 — refuse the whole batch if any requested id is
    // id-token SHAPED but non-canonical (see rcIsNonconformingIdToken):
    // such a token can never resolve, so letting it fall silently into
    // missing_ids is exactly the "vanished item" trap this guards
    // against. Name it with bad_id_format instead.
    QJsonArray badFormatIds;
    for (const QString &id : std::as_const(idsArgInputOrder)) {
        if (rcIsNonconformingIdToken(id)) badFormatIds.append(id);
    }
    if (!badFormatIds.isEmpty()) {
        out["ok"]             = false;
        out["code"]           = QStringLiteral("bad_id_format");
        out["error"]          = QStringLiteral(
            "ids[] contains %1 id-shaped token(s) that are not "
            "canonical [PROJ-NNNN] ids (roadmap-format.md § 3.5.1 "
            "requires a letter-leading prefix).")
                .arg(badFormatIds.size());
        out["bad_format_ids"] = badFormatIds;
        out["hint"]           = QStringLiteral(
            "Canonical ids are letter-led (e.g. ANTS-1234); a "
            "digit-leading prefix never parses as a project id. "
            "Re-target those bullets by `headline`.");
        return QJsonDocument(out);
    }
    const QSet<QString> wanted(idsArg.cbegin(), idsArg.cend());
    QSet<QString> seen;
    QJsonArray matches;
    for (const auto &v : std::as_const(rc.m_roadmapCacheBullets)) {
        const QString bid =
            v.toObject().value(QStringLiteral("id")).toString();
        if (wanted.contains(bid)) {
            matches.append(v);
            seen.insert(bid);
        }
    }
    // Deliberately ABOVE the `input_index` block below, so that key survives
    // a projection that does not name it: ANTS-4712 makes it this path's
    // documented exemption precisely because results come back in DOCUMENT
    // order and a caller zipping them against its own array mis-pairs
    // without it. A lean shape is where that bug is most likely, so this is
    // the last place to drop it.
    noteEmittedIds(matches);   // ANTS-7350
    shapeTargetedRows(matches);
    // INV-3 — accounting arrays. Preserve INPUT order so a caller
    // diffing against the request gets a positional read.
    // ANTS-4400 — `input_index` on each bullet, so a caller can restore
    // its OWN ordering. Results are in DOCUMENT order (documented, and
    // correct), but the natural use of `ids` is "compare these two, in
    // the order I care about" — and a caller who zips the result against
    // its input array silently mis-pairs. The cheaper of the two fixes
    // offered: no `order:"input"` mode, just the position each bullet was
    // asked for at.
    QHash<QString, int> inputIndexById;
    for (int k = 0; k < idsArgInputOrder.size(); ++k)
        if (!inputIndexById.contains(idsArgInputOrder.at(k)))
            inputIndexById.insert(idsArgInputOrder.at(k), k);
    for (int k = 0; k < matches.size(); ++k) {
        QJsonObject b = matches.at(k).toObject();
        const auto it2 =
            inputIndexById.constFind(b.value(QStringLiteral("id")).toString());
        if (it2 != inputIndexById.constEnd()) {
            b[QStringLiteral("input_index")] = *it2;
            matches.replace(k, b);
        }
    }
    QJsonArray matchedIds;
    QJsonArray missingIds;
    for (const QString &id : std::as_const(idsArgInputOrder)) {
        if (seen.contains(id)) matchedIds.append(id);
        else                    missingIds.append(id);
    }
    // ANTS-4387 — an id ROTATED into docs/roadmap/*.md came back in
    // `missing_ids` beside a genuinely unknown id with nothing to tell
    // them apart. Reading only the current ROADMAP.md is by design
    // (roadmap-format.md § 3.9), so the scope is unchanged and only the
    // envelope moves: an archived id is reported as archived. The caller
    // most likely to hit this is one checking ids that are by definition
    // OLD — a release pre-flight, a changelog audit — where the only safe
    // reading of "missing" is to STOP, and the fix reached for under
    // release pressure is to weaken the check, discarding its true
    // findings too. Gated on a non-empty missing set, so the ordinary
    // fully-resolving call does no filesystem work at all.
    QJsonArray archivedIdsArr;
    QJsonObject archivedSources;
    if (!missingIds.isEmpty()) {
        QSet<QString> stillMissing;
        for (const auto &v : std::as_const(missingIds))
            stillMissing.insert(v.toString());
        // The project root, so a subdirectory caller reads the project's
        // docs/roadmap/ rather than its own (ANTS-6734).
        const QString rootForArchive =
            callerCanonical.isEmpty()
                ? QFileInfo(path).absolutePath()
                : rcProjectRootFor(callerCanonical);
        const auto found =
            RoadmapFoldIn::archivedIds(rootForArchive, stillMissing);
        if (!found.isEmpty()) {
            QJsonArray trulyMissing;
            for (const auto &v : std::as_const(missingIds)) {
                const QString id = v.toString();
                if (found.contains(id)) {
                    archivedIdsArr.append(id);
                    archivedSources[id] = found.value(id);
                } else {
                    trulyMissing.append(id);
                }
            }
            missingIds = std::move(trulyMissing);
        }
    }
    out["ok"]          = true;
    out["bullets"]     = matches;
    out["path"]        = path;
    out["count"]       = matches.size();
    // ANTS-7350 — the request's `ids` is not echoed: the caller holds it.
    out["matched_ids"] = matchedIds;
    out["missing_ids"] = missingIds;
    if (!archivedIdsArr.isEmpty()) {
        out["archived_ids"]     = archivedIdsArr;
        out["archived_sources"] = archivedSources;
    }
    out["found"]       = !matches.isEmpty();
    // ANTS-4387 secondary (ANTS-4374's invariant again) — `found:true` on
    // a PARTIALLY resolved set reads as success, so a caller checking
    // `found` alone never learns two of its fifty did not resolve. Emitted
    // on the ids path only, where "all of them" is a question that exists.
    if (!idsArgInputOrder.isEmpty()) {
        out["all_ids_resolved"] =
            missingIds.isEmpty() && archivedIdsArr.isEmpty();
    }
    emitScopedDuplicateIds();
    pageToFit();        // ANTS-7822
    shrinkToFit(out);   // ANTS-5477
    return QJsonDocument(out);
}

// ANTS-7901 — the arguments mode:"export" refuses. Refused, never ignored: an
// ignored narrowing argument returns the whole roadmap, which reads as the
// narrowed answer, and an ignored body argument reads as a body it shaped.
auto RemoteControl::RoadmapQueryCall::exportNarrowingArgs() const -> QStringList {
    QStringList out;
    if (!idArg.isEmpty())        out << QStringLiteral("id");
    if (!idsArg.isEmpty())       out << QStringLiteral("ids");
    if (!section.isEmpty())      out << QStringLiteral("section");
    if (!versionArg.isEmpty())   out << QStringLiteral("version");
    if (!queryArg.isEmpty())     out << QStringLiteral("query");
    if (bodyMatchActive)         out << QStringLiteral("body_match");
    if (!kindArg.isEmpty())      out << QStringLiteral("kind");
    if (!sourceArgs.isEmpty())   out << QStringLiteral("source");
    if (fromReviewArg)           out << QStringLiteral("from_review");
    if (!priorityArgs.isEmpty()) out << QStringLiteral("priority");
    if (wantShippedWindow)       out << QStringLiteral("shipped_since/shipped_until");
    if (callerPassedOffset)      out << QStringLiteral("offset");
    if (callerPassedLimit)       out << QStringLiteral("limit");
    if (filter != QLatin1String("all")) out << QStringLiteral("status");
    for (const char *key : {"source_group", "max_body_bytes", "body_from_end"})
        if (req.contains(QLatin1String(key))) out << QString::fromLatin1(key);
    if (req.contains(QStringLiteral("include_body"))
        && !req.value(QStringLiteral("include_body")).toBool())
        out << QStringLiteral("include_body:false");
    return out;
}

// ANTS-7901 — mode:"export": every item with its whole body, and every ## and
// ### heading, in one reply. For a program that shows the roadmap (Hearth),
// not an agent: no page cap and no body cut. An MCP reply still meets the
// dispatcher's offload; `ants-mcpd --call` turns that off.
auto RemoteControl::RoadmapQueryCall::exportAll() -> QJsonDocument {
    if (const QStringList narrowing = exportNarrowingArgs(); !narrowing.isEmpty()) {
        out["ok"]    = false;
        out["error"] = QStringLiteral("mode:\"export\" returns every item and does "
                                      "not combine with %1").arg(narrowing.join(QStringLiteral(", ")));
        out["code"]  = QStringLiteral("bad_mode_combo");
        return QJsonDocument(out);
    }
    if (auto r = fillBulletsIfCold()) return *r;
    if (auto r = fillIndexIfCold()) return *r;
    if (auto r = refuseUnrecognisedFormat()) return *r;

    // The list path's row rule: rollup and narrator bullets are not items
    // unless include_section_headers / include_narrator_bullets asks for them.
    QJsonArray bullets;
    for (const auto &v : std::as_const(rc.m_roadmapCacheBullets))
        if (!shouldDropUnnumbered(v)) bullets.append(v);
    QJsonArray sections;   // section_index's key names
    for (const auto &sec : std::as_const(rc.m_roadmapIndex))
        sections.append(QJsonObject{{QStringLiteral("slug"), sec.slug},
                                    {QStringLiteral("headline"), sec.headingText},
                                    {QStringLiteral("level"), sec.level}});
    out["ok"]       = true;
    out["mode"]     = QStringLiteral("export");
    out["path"]     = path;
    out["count"]    = bullets.size();
    out["bullets"]  = bullets;
    out["sections"] = sections;
    if (!rc.m_roadmapCacheDuplicateIds.isEmpty())
        out["duplicate_ids"] = rc.m_roadmapCacheDuplicateIds;
    return QJsonDocument(out);
}

auto RemoteControl::RoadmapQueryCall::list() -> QJsonDocument {
    auto &text = loadedText();
    // ANTS-1247-INV-2/3: filter the cached array post-cache.
    // "active" → 📋+🚧 (planned + in-progress);
    // "shipped" → ✅ only; "all" → pass-through. Anchor: filter switch.
    QJsonArray filtered;
    if (filter == QLatin1String("all")) {
        filtered = rc.m_roadmapCacheBullets;
    } else {
        for (const auto &v : std::as_const(rc.m_roadmapCacheBullets)) {
            const QString s = v.toObject().value(QStringLiteral("status")).toString();
            // ANTS-3408 — the full-file and section= paths share one
            // predicate (keepStatus), so a granular filter cannot again
            // reach one path only.
            const bool keep = keepStatus(s);   // ANTS-5376
            if (keep) filtered.append(v);
        }
    }
    // ANTS-4715 — narrow to what the STORE says shipped in the window. This is
    // the one filter here that cannot be answered from the parsed bullets: the
    // roadmap file carries no ship date at all.
    if (wantShippedWindow) {
        RoadmapSource::ReadError winWhy = RoadmapSource::ReadError::None;
        std::optional<QStringList> shippedIds;
        int shippedUndated = 0;
        if (RoadmapStore *store = rc.roadmapStoreOrNull(&winWhy, nullptr)) {
            if (const auto pid = RoadmapSource::migratedProject(   // ANTS-4884
                    *store, rcProjectRootFor(callerCanonical), text, nullptr,
                    &winWhy)) {
                QString err;
                shippedIds = store->idsShippedInWindow(pid, shippedSince,
                                                       shippedUntil, &err);
                if (const auto counts = store->reportCounts(pid, &err))
                    shippedUndated = counts->shippedUndated;
            }
        }
        if (!shippedIds) {
            // Refused, never answered unfiltered. An unfiltered list under a
            // window argument reads as "and nothing else shipped", which is a
            // confident wrong answer to a release question.
            out["ok"]    = false;
            out["error"] = QStringLiteral(
                "shipped_since / shipped_until read ship dates from the roadmap "
                "store; this project is not store-backed, or its dates could "
                "not be read");
            out["code"]  = QStringLiteral("project_not_registered");
            return QJsonDocument(out);
        }
        const QSet<QString> wanted(shippedIds->cbegin(), shippedIds->cend());
        QJsonArray inWindow;
        for (const auto &v : std::as_const(filtered)) {
            if (wanted.contains(
                    v.toObject().value(QStringLiteral("id")).toString()))
                inWindow.append(v);
        }
        filtered = inWindow;
        out["shipped_since"] = shippedSince.toString(QStringLiteral("yyyy-MM-dd"));
        out["shipped_until"] = shippedUntil.toString(QStringLiteral("yyyy-MM-dd"));
        // The STORE's count for the window, beside the bullets actually
        // emitted. They differ when an id the store dated is absent from the
        // file, and that gap is the thing a release audit is looking for —
        // reporting only the emitted rows would hide it.
        out["shipped_in_window"] = shippedIds->size();
        // Its own keys rather than `warning`, which the list path below also
        // writes: two owners of one key means the last one silently wins.
        //
        // Undated shipped items CANNOT appear in any window, so a window that
        // looks complete may not be. The store stamps `shipped` going forward
        // only, which makes this the normal state of an older project rather
        // than an edge case.
        if (shippedUndated > 0) {
            out["shipped_undated"]      = shippedUndated;
            out["shipped_undated_hint"] = QStringLiteral(
                "%1 shipped item(s) carry no ship date and cannot appear in "
                "any window. roadmap_log op:\"backfill_dates\" fills them from "
                "git history.").arg(shippedUndated);
        }
    }

    // ANTS-1398-INV-3a — full-file emission prunes, filters and pages
    // through the shared tail (ANTS-6129).
    const ListCounts counts = pruneAndFilter(filtered);

    // ANTS-4119 / ANTS-4993 — the provenance vocabulary with counts, over the
    // same filtered list a bullets query would page through.
    if (mode == QLatin1String("sources")) {
        rcEmitSourcesRollup(out, filtered, sourceGroup, limitArg);
        out["path"]   = path;
        out["filter"] = filterEcho;
        if (!queryArg.isEmpty()) out["query"] = queryEcho;
        if (!kindArg.isEmpty())  out["kind"]  = kindArg;
        echoSourceFilters();
        echoPriorityFilter();
        return QJsonDocument(out);
    }

    emitBulletPage(filtered, counts, /*inSection=*/false);
    // ANTS-1428 — envelope-level format echo. The adapter parses
    // the whole file in one shape; if any bullet was tagged GFM,
    // surface the format so callers know they're in adapter mode
    // and the (kind/lanes/layman) fields are degraded.
    //
    // ANTS-4604 — and count both populations rather than breaking on the
    // first GFM bullet, because ANY-bullet-is-GFM cannot tell a uniform
    // github-task-list roadmap from a MIXED one. Reported by Vestige, whose
    // file is 989 GFM bullets and 45 ants-v1 emoji bullets: `format` said
    // github-task-list, roadmap_log said ants-v1 for a bullet it flipped, and
    // a caller keying on `format != "ants-v1"` had no way to see that neither
    // answer described a uniform file.
    //
    // The counts are named for what was actually counted. `non_gfm_bullets`
    // is NOT claimed to be ants-v1: this loop reads the per-bullet `format`
    // tag, which is emitted only for github-task-list, so the remainder is
    // "everything else" and calling it a dialect would be inventing one.
    int gfmBullets = 0;
    for (const auto &v : std::as_const(rc.m_roadmapCacheBullets)) {
        if (v.toObject().value(QStringLiteral("format")).toString() ==
            QLatin1String("github-task-list")) {
            ++gfmBullets;
        }
    }
    if (gfmBullets > 0) {
        out["format"] = QStringLiteral("github-task-list");
        const int others = int(rc.m_roadmapCacheBullets.size()) - gfmBullets;
        // Emitted only when the file actually carries both, so every uniform
        // roadmap's envelope stays byte-identical to what it was.
        if (others > 0) {
            out["mixed"]           = true;
            out["gfm_bullets"]     = gfmBullets;
            out["non_gfm_bullets"] = others;
        }
    }
    // ANTS-1646 — full-file emission always sees the just-computed
    // duplicate descriptors (cache fill happened above).
    emitScopedDuplicateIds();
    return QJsonDocument(out);
}

// ANTS-7350 — a list or id/ids reply carries only the duplicate descriptors
// for ids it returns; section_index and export keep the roadmap-wide array.
// Absent when none apply, so a clean reply keeps its shape (ANTS-1646 INV-4).
void RemoteControl::RoadmapQueryCall::noteEmittedIds(const QJsonArray &rows) {
    for (const auto &v : rows) {
        const QString id = v.toObject().value(QStringLiteral("id")).toString();
        emittedIds.insert(id);
        emittedOrder.append(id);
    }
}

void RemoteControl::RoadmapQueryCall::emitScopedDuplicateIds() {
    if (rc.m_roadmapCacheDuplicateIds.isEmpty() || emittedIds.isEmpty()) return;
    QJsonArray scoped;
    for (const auto &v : std::as_const(rc.m_roadmapCacheDuplicateIds))
        if (emittedIds.contains(v.toObject().value(QStringLiteral("id")).toString()))
            scoped.append(v);
    if (!scoped.isEmpty()) out["duplicate_ids"] = scoped;
}

namespace {
// ANTS-5735 — a session filing items one call at a time pays for the whole
// reply each time. When a single-item op lands on a project where the same op
// landed within the window, name its batch form. Keyed by caller_cwd and op,
// in memory only: an ants-mcpd restart forgets it, which costs one hint.
constexpr qint64 kBatchHintWindowMs = 5 * 60 * 1000;
constexpr qsizetype kMaxBatchHintKeys = 256;   // ANTS-6496

QString rlBatchHint(const QString &cwd, const QString &op) {
    static const QHash<QString, QString> kBatchOf = {
        {QStringLiteral("append"),   QStringLiteral("append_batch")},
        {QStringLiteral("flip"),     QStringLiteral("flip_batch")},
        {QStringLiteral("annotate"), QStringLiteral("annotate_batch")},
    };
    const auto batch = kBatchOf.constFind(op);
    if (batch == kBatchOf.cend()) return {};
    static QMutex mutex;
    static QHash<QString, qint64> lastWriteMs;
    const QString key = cwd + QChar(u'\n') + op;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QMutexLocker lock(&mutex);
    const qint64 last = lastWriteMs.value(key, -1);
    // ANTS-6496 — an entry past the window can give no hint, so it goes;
    // past kMaxBatchHintKeys live entries the map starts again.
    lastWriteMs.removeIf([now](QHash<QString, qint64>::iterator e) {
        return now - e.value() > kBatchHintWindowMs;
    });
    if (lastWriteMs.size() >= kMaxBatchHintKeys) lastWriteMs.clear();
    lastWriteMs.insert(key, now);
    if (last < 0 || now - last > kBatchHintWindowMs) return {};
    return QStringLiteral("Another `%1` landed here in the last 5 minutes. "
                          "op:\"%2\" files many in one call, which costs less.")
        .arg(op, *batch);
}

// ANTS-5704 — a dry run's request, kept so a second call naming its plan_id
// applies it without the payload being sent again. In memory only and used
// once: an ants-mcpd restart forgets every plan, and the apply then refuses
// plan_not_found, which costs one resend. The apply re-runs every check the
// preview ran, so a write landing in between is caught as it would be anyway.
constexpr qint64 kPlanTtlMs = 15 * 60 * 1000;
constexpr int    kMaxPlans  = 64;

struct RlPlan {
    QJsonObject req;
    qint64 createdMs = 0;
};

QMutex &rlPlanMutex() { static QMutex m; return m; }
QHash<QString, RlPlan> &rlPlans() { static QHash<QString, RlPlan> h; return h; }

// Caller holds rlPlanMutex().
void rlDropExpiredPlans(qint64 now) {
    auto &plans = rlPlans();
    for (auto it = plans.begin(); it != plans.end();) {
        if (now - it->createdMs > kPlanTtlMs) it = plans.erase(it);
        else ++it;
    }
}

QString rlStashPlan(QJsonObject req) {
    req.remove(QStringLiteral("dry_run"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QString id = QStringLiteral("%1").arg(
        QRandomGenerator::global()->generate64(), 16, 16, QChar(u'0'));
    const QMutexLocker lock(&rlPlanMutex());
    auto &plans = rlPlans();
    rlDropExpiredPlans(now);
    if (plans.size() >= kMaxPlans) {
        auto oldest = plans.begin();
        for (auto it = plans.begin(); it != plans.end(); ++it)
            if (it->createdMs < oldest->createdMs) oldest = it;
        plans.erase(oldest);
    }
    plans.insert(id, RlPlan{req, now});
    return id;
}

// Resolves a plan_id call to the stored plan and removes it, so two applies
// cannot both run it; or sets *refusal and leaves the plan in place.
std::optional<RlPlan> rlTakePlan(const QJsonObject &req, QJsonObject *refusal) {
    auto refuse = [refusal](const QString &code, const QString &message) {
        (*refusal)[QStringLiteral("ok")]    = false;
        (*refusal)[QStringLiteral("code")]  = code;
        (*refusal)[QStringLiteral("error")] = message;
        return std::nullopt;
    };
    // The reply-shaping arguments the MCP layer reads are allowed beside it.
    static const QSet<QString> kAllowed = {
        QStringLiteral("caller_cwd"), QStringLiteral("plan_id"),
        QStringLiteral("fields"), QStringLiteral("compact"),
        QStringLiteral("encoding"),
    };
    // ANTS-6431 — `op` is checked against the plan below: repeating the
    // previewed op adds no ambiguity, so only a different one refuses.
    QStringList extra;
    for (auto it = req.begin(); it != req.end(); ++it)
        if (!kAllowed.contains(it.key()) && it.key() != QLatin1String("op"))
            extra << it.key();
    if (!extra.isEmpty()) {
        extra.sort();
        return refuse(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: plan_id applies the previewed request "
                           "as it was sent, so it takes only caller_cwd and the "
                           "previewed op beside it. Drop: %1. To change the request, dry-run it "
                           "again.").arg(extra.join(QStringLiteral(", "))));
    }
    const QString id = req.value(QStringLiteral("plan_id")).toString();
    const QString cwd = QDir::cleanPath(req.value(QStringLiteral("caller_cwd")).toString());
    const QMutexLocker lock(&rlPlanMutex());
    auto &plans = rlPlans();
    rlDropExpiredPlans(QDateTime::currentMSecsSinceEpoch());
    const auto it = plans.find(id);
    if (it == plans.end())
        return refuse(QStringLiteral("plan_not_found"),
            QStringLiteral("roadmap_log: no plan \"%1\". A plan is used once, "
                           "lasts 15 minutes and is forgotten when the server "
                           "restarts; send the request again.").arg(id));
    if (QDir::cleanPath(it->req.value(QStringLiteral("caller_cwd")).toString()) != cwd)
        return refuse(QStringLiteral("bad_args"),
            QStringLiteral("roadmap_log: plan \"%1\" was made for another "
                           "caller_cwd.").arg(id));
    if (req.contains(QStringLiteral("op"))) {
        const QString planOp = it->req.value(QStringLiteral("op"))
                                   .toString(QStringLiteral("append"));
        const QString op = req.value(QStringLiteral("op")).toString();
        if (op != planOp)
            return refuse(QStringLiteral("bad_args"),
                QStringLiteral("roadmap_log: plan \"%1\" previewed op \"%2\", not "
                               "\"%3\". Drop op, or dry-run the new request.")
                    .arg(id, planOp, op));
    }
    RlPlan plan = *it;
    plans.erase(it);
    return plan;
}

// An apply that did not land puts its plan back, so a busy refusal costs a
// retry rather than a resend.
void rlRestorePlan(const QString &id, const RlPlan &plan) {
    const QMutexLocker lock(&rlPlanMutex());
    rlPlans().insert(id, plan);
}
}  // namespace

// ANTS-7928 — op:append and op:append_batch take `section` as a slug, and a
// caller copying a heading from ROADMAP.md sends its text. A slug holds no
// whitespace, so a value with some is heading text, and its slug names the
// one section that heading renders to: an exact answer, not the near-miss
// guess the ANTS-4556 refusal declines to make. Anything else passes as sent,
// so a case-only mismatch still refuses bad_case.
static void rlSectionHeadingsAsSlugs(QJsonObject &req) {
    const QString op = req.value(QStringLiteral("op")).toString();
    if (!op.isEmpty() && op != QLatin1String("append") &&
        op != QLatin1String("add") && op != QLatin1String("append_batch"))
        return;
    static const QRegularExpression kSpace(QStringLiteral("\\s"));
    const auto asSlug = [](QJsonObject &o) {
        const QString given = o.value(QStringLiteral("section")).toString().trimmed();
        if (!given.contains(kSpace)) return;
        const QString slug = RoadmapIndex::slugifyHeading(given);
        if (!slug.isEmpty()) o[QStringLiteral("section")] = slug;
    };
    asSlug(req);
    if (!req.value(QStringLiteral("bullets")).isArray()) return;
    QJsonArray bullets = req.value(QStringLiteral("bullets")).toArray();
    for (auto &&v : bullets) {
        if (!v.isObject()) continue;
        QJsonObject b = v.toObject();
        asSlug(b);
        v = b;
    }
    req[QStringLiteral("bullets")] = bullets;
}

// roadmap_log's entry point (ANTS-1424). Holds the busy guard and the writer
// turn for the whole call, applies a stored dry-run plan, refuses merged
// arguments, hands the request to cmdRoadmapLogDispatch(), then adds the
// plan_id, warnings and batch hint to the reply.
// Spec: docs/specs/ANTS-1424-roadmap-log-mcp-write-verb.md.
QJsonDocument RemoteControl::cmdRoadmapLog(const QJsonObject &req) {
    // ANTS-5086 — the busy guard's shared hold, for the whole call and before
    // any other refusal, so a migration cannot read this project's roadmap
    // while the write is under way (ANTS-2132 § 2.10). Every op writes. A
    // plan's caller_cwd must equal this one, so the hold covers its project.
    const RoadmapWriteHold writeHold(req.value(QStringLiteral("caller_cwd")).toString());
    if (!writeHold.held())
        return QJsonDocument(roadmapBusyRefusal(QStringLiteral("roadmap_log")));
    // ANTS-5420 — and one writer at a time: the shared hold does not order
    // writers, and a markdown write is a read-modify-write of the whole file.
    const RoadmapWriterTurn turn(req.value(QStringLiteral("caller_cwd")).toString());
    if (!turn.held())
        return QJsonDocument(roadmapBusyRefusal(QStringLiteral("roadmap_log")));
    std::optional<RlPlan> plan;
    if (req.contains(QStringLiteral("plan_id"))) {
        QJsonObject refusal;
        plan = rlTakePlan(req, &refusal);
        if (!plan) return QJsonDocument(refusal);
    }
    // ANTS-5315 step 4 — the apply mark is ours alone: stripped from what a
    // caller sends, and set on a plan's re-dispatch.
    QJsonObject opReq = plan ? plan->req : req;
    opReq.remove(QLatin1String(kPlanApplyKey));
    if (plan) opReq[QLatin1String(kPlanApplyKey)] = true;
    // ANTS-5393 — a closing tag named after an argument, mid-field, means two
    // arguments were merged into one. Refused before anything is written.
    if (const QStringList leaked = RoadmapParse::argumentClosingTagFields(opReq);
        !leaked.isEmpty()) {
        QJsonObject env;
        env[QStringLiteral("ok")]   = false;
        env[QStringLiteral("code")] = QStringLiteral("bad_args");
        env[QStringLiteral("error")] = QStringLiteral(
            "roadmap_log: %1 holds a closing tag named after an argument, with "
            "text after it — the next argument was merged into this one. "
            "Resend each field on its own; quote a tag as `code` to keep it.")
            .arg(leaked.join(QStringLiteral(", ")));
        env[QStringLiteral("fields")] = QJsonArray::fromStringList(leaked);
        if (plan) rlRestorePlan(req.value(QStringLiteral("plan_id")).toString(), *plan);
        return QJsonDocument(env);
    }
    rlSectionHeadingsAsSlugs(opReq);
    QJsonDocument doc = cmdRoadmapLogDispatch(opReq);
    // ANTS-6641 — not after write_failed: the store has committed, and a
    // second apply would write again (an append sent with force:true twice).
    if (plan && !doc.object().value(QStringLiteral("ok")).toBool() &&
        doc.object().value(QStringLiteral("code")).toString() !=
            QLatin1String("write_failed"))
        rlRestorePlan(req.value(QStringLiteral("plan_id")).toString(), *plan);
    // ANTS-5704 — a successful preview names the plan that applies it.
    if (opReq.value(QStringLiteral("dry_run")).toBool() &&
        doc.object().value(QStringLiteral("ok")).toBool()) {
        QJsonObject env = doc.object();
        env[QStringLiteral("plan_id")] = rlStashPlan(opReq);
        doc = QJsonDocument(env);
    }
    // ANTS-5359 — a literal backslash-n in a scalar text field is stored as
    // two characters while the write reports ok. Said once here rather than
    // at each op's success envelopes. Advisory only: a quoted regex carries one.
    QJsonObject env = doc.object();
    const QStringList literal = RoadmapParse::literalEscapeFields(opReq);
    if (env.value(QStringLiteral("ok")).toBool() && !literal.isEmpty()) {
        QJsonObject warn;
        warn[QStringLiteral("code")]    = QStringLiteral("literal_escape_sequences");
        warn[QStringLiteral("message")] = QStringLiteral(
            "These fields hold the two characters backslash and n and no real "
            "line break, so they were stored that way. If a line break was "
            "meant, rewrite them with a real newline.");
        warn[QStringLiteral("fields")]  = QJsonArray::fromStringList(literal);
        rlAddWarning(env, warn);
        doc = QJsonDocument(env);
    }
    if (env.value(QStringLiteral("ok")).toBool() &&
        !env.value(QStringLiteral("dry_run")).toBool()) {
        // The reply names the canonical op; an append reply may not, so the
        // request's op stands in, with `add` and the default read as append.
        QString op = env.value(QStringLiteral("op")).toString();
        if (op.isEmpty()) {
            op = opReq.value(QStringLiteral("op")).toString(QStringLiteral("append"));
            if (op == QStringLiteral("add")) op = QStringLiteral("append");
        }
        // ANTS-5805 — flip_batch and annotate_batch have no store route on a
        // pass-headings roadmap (ANTS-5334), so naming them there sends the
        // caller to a refusal. append_batch has one and keeps its hint.
        const bool batchRefuses =
            env.value(QStringLiteral("format")).toString() == QStringLiteral("pass-headings") &&
            env.value(QStringLiteral("write_path")).toString() == QStringLiteral("render") &&
            (op == QStringLiteral("flip") || op == QStringLiteral("annotate"));
        const QString hint = batchRefuses ? QString() : rlBatchHint(
            req.value(QStringLiteral("caller_cwd")).toString(), op);
        if (!hint.isEmpty()) {
            env[QStringLiteral("batch_hint")] = hint;
            doc = QJsonDocument(env);
        }
    }
    return doc;
}

// ANTS-7011 — annotate_batch changes no status, so its reply lists its items
// as annotated: flip_batch's keys renamed, on every path the handler takes.
static QJsonDocument rlNameAnnotateKeys(const QJsonObject &req, const QJsonDocument &doc) {
    if (req.value(QStringLiteral("op")).toString() != QStringLiteral("annotate_batch")) return doc;
    QJsonObject env = doc.object();
    for (const auto &[from, to] : {std::pair{"flipped", "annotated"},
                                   std::pair{"flipped_count", "annotated_count"},
                                   std::pair{"would_flip_count", "would_annotate_count"}}) {
        const QString key = QString::fromLatin1(from);
        if (env.contains(key)) env.insert(QString::fromLatin1(to), env.take(key));
    }
    return QJsonDocument(env);
}

QJsonDocument RemoteControl::cmdRoadmapLogDispatch(const QJsonObject &req) {
    // ANTS-1566 — caller_cwd-related refusals carry an `example`
    // field so IPC-direct callers (the MCP dispatcher's Required
    // gate catches the empty case upstream for tools/call requests)
    // self-correct in one round-trip without round-tripping through
    // the schema description.
    const auto rlErr = rlAppendErr;

    // ANTS-1428 — `op` dispatch. Default "append" preserves
    // ANTS-1424 behaviour byte-for-byte. "flip" routes to the
    // adapter-mode locator + surgery path below. Flip is m_main-
    // independent (operates only on caller_cwd + filesystem) so the
    // `if (!m_roots)` guard only fires on the append path.
    QString op =
        req.value(QStringLiteral("op")).toString(
            QStringLiteral("append"));
    // ANTS-4475 — accept changelog_log's spelling for the same act. The two
    // sibling write verbs both append an entry to a Markdown record and name
    // the op differently (`append` here, `add` there), and each already takes
    // a batch variant under the OTHER convention's stem — append_batch here,
    // add_batch there — which is what makes reaching for the wrong one
    // natural rather than careless. Reported by a LocalWebServerManager
    // session that wrote both calls in one message. Aliasing on the ANTS-3698
    // precedent, where roadmap_query accepts `filter` for `status`; every
    // refusal below still names the canonical form, so the alias is a way in
    // and never a second name to learn.
    if (op == QStringLiteral("add"))        op = QStringLiteral("append");
    else if (op == QStringLiteral("add_batch"))
                                           op = QStringLiteral("append_batch");
    // ANTS-1717 — op:"annotate" shares the flip handler's locator +
    // file-surgery machinery; it appends a body note and leaves the
    // status untouched (the emoji-swap is skipped inside the handler).
    if (op == QStringLiteral("flip") ||
        op == QStringLiteral("annotate")) {
        return cmdRoadmapLogFlip(req);
    }
    // ANTS-3406 — op:"amend_body": patch a bullet's body prose in place
    // (exact old_text→new_text, ANTS-4550 wrap-tolerant). Standalone handler,
    // m_main-independent (caller_cwd + filesystem only).
    if (op == QStringLiteral("amend_body")) {
        return cmdRoadmapLogAmendBody(req);
    }
    // ANTS-4372 — op:"amend_headline": the same op for a bullet's HEADLINE.
    // A headline is not immutable metadata — it carries the delivering phase
    // as a prefix on some roadmaps, and a re-scope changes which phase
    // delivers an item; a typo, a renamed subsystem and a corrected scope
    // word are the same shape. Without it a four-word change forced a native
    // Read of a ~2400-line ROADMAP.md (file_outline / read_region do NOT
    // satisfy the native Edit tool's read-precondition), which is exactly
    // what the roadmap verbs exist to prevent.
    if (op == QStringLiteral("amend_headline")) {
        return cmdRoadmapLogAmendBody(req, /*headlineMode=*/true);
    }
    // ANTS-4808 — op:"set_body": replace a bullet's body outright. amend_body
    // patches a MATCHED span, so a body whose text cannot be expressed as a
    // match had no route back at all — one project has carried a kilobyte of
    // garbled prose in a shipped item for that reason, with a marker
    // paragraph above it explaining why. Three reports ended there.
    if (op == QStringLiteral("set_body")) {
        return cmdRoadmapLogAmendBody(req, /*headlineMode=*/false,
                                      /*setBodyMode=*/true);
    }
    // ANTS-4667 — op:"amend_field": the same idea aimed at a TRAILER COLUMN.
    // Not a mode of amend_body: it replaces a value outright rather than
    // patching a matched substring, so it takes no old_text and the body
    // machinery would be dead weight around it. Store-only — on a markdown
    // project the trailer line is body text and amend_body already reaches it.
    if (op == QStringLiteral("amend_field") ||
        op == QStringLiteral("amend_field_batch")) {   // ANTS-5385
        return cmdRoadmapLogAmendField(req);
    }
    // ANTS-4669 — amend_body's edit on N items in one commit.
    if (op == QStringLiteral("amend_batch"))
        return cmdRoadmapLogAmendBatch(req);
    // ANTS-5760 — the same edit on every item whose body holds the text.
    if (op == QStringLiteral("replace_text"))
        return cmdRoadmapLogReplaceText(req);
    // ANTS-4949 / ANTS-4968 — a section's intro, and the roadmap's preamble.
    // ANTS-5373 — amend_intro patches one match inside a section's intro.
    // ANTS-5523 — amend_preamble patches one match inside the preamble.
    if (op == QStringLiteral("set_intro") || op == QStringLiteral("set_preamble") ||
        op == QStringLiteral("amend_intro") || op == QStringLiteral("amend_preamble"))
        return cmdRoadmapLogSetIntro(req, op == QStringLiteral("set_preamble") ||
                                          op == QStringLiteral("amend_preamble"));
    // ANTS-5615 — the status legend's wording.
    if (op == QStringLiteral("set_legend"))
        return cmdRoadmapLogSetLegend(req);
    // ANTS-4958 — remove an emptied section; move a section with its subsections.
    if (op == QStringLiteral("delete_section"))
        return cmdRoadmapLogDeleteSection(req);
    if (op == QStringLiteral("move_section"))
        return cmdRoadmapLogMoveSection(req);
    // ANTS-4079 § 2.2 — authored relationship rows.
    if (op == QStringLiteral("link") || op == QStringLiteral("unlink"))
        return cmdRoadmapLogLink(req);
    // ANTS-5557 — retitle_section (ANTS-4070 § 2.3).
    if (op == QStringLiteral("retitle_section"))
        return cmdRoadmapLogRetitleSection(req);
    // ANTS-4081 — rotate_minor (ANTS-4070 § 2.2). The op cannot tell a minor
    // bump from a patch; .claude/bump.json's rotation todo owns that, which is
    // what § 2.4 asked for before this was wired.
    if (op == QStringLiteral("rotate_minor"))
        return cmdRoadmapLogRotateMinor(req);
    if (op == QStringLiteral("archive_section"))   // ANTS-6737
        return cmdRoadmapLogArchiveSection(req);
    // ANTS-5379 — a section's narration and table elements.
    if (op == QStringLiteral("list_elements") || op == QStringLiteral("amend_element") ||
        op == QStringLiteral("delete_element") || op == QStringLiteral("promote_element"))
        return cmdRoadmapLogElement(req);
    // ANTS-1690 — batch flip: N bullets, one read + one commit.
    // ANTS-4470 — op:"annotate_batch" shares the handler, mirroring exactly how
    // op:"annotate" shares cmdRoadmapLogFlip above: it is this path with the
    // status write skipped, and the emoji-swap is skipped inside the handler.
    if (op == QStringLiteral("flip_batch") ||
        op == QStringLiteral("annotate_batch")) {
        return rlNameAnnotateKeys(req, cmdRoadmapLogFlipBatch(req));
    }
    // ANTS-1878 — create_section. m_main-independent (no counter
    // touch, no MainWindow needed); dispatch BEFORE the m_roots guard.
    if (op == QStringLiteral("create_section")) {
        return cmdRoadmapLogCreateSection(req);
    }
    // ANTS-1879 — append_batch. m_main-independent like the
    // single-bullet append's *ForTest seam (counter + markdown only).
    if (op == QStringLiteral("append_batch")) {
        return cmdRoadmapLogAppendBatch(req);
    }
    // ANTS-1691 — bundle_row. Appends a row to a Markdown table under a
    // named section (the "## 📊 Bundle progress" cross-session table).
    // m_main-independent (caller_cwd + filesystem only); no counter.
    if (op == QStringLiteral("bundle_row")) {
        return cmdRoadmapLogBundleRow(req);
    }
    // ANTS-4501 § 2.3 — backfill_dates. A WRITE, so it lives here and not as a
    // roadmap_query mode: INV-10 forbids the report from writing at all, and
    // putting a writing operation behind the read verb would contradict the
    // invariant one section along. Store-only and m_main-independent.
    if (op == QStringLiteral("backfill_dates")) {
        return cmdRoadmapLogBackfillDates(req);
    }
    // ANTS-5315 step 4 — place_by_release. A store-only WRITE, beside
    // backfill_dates for the same reason.
    if (op == QStringLiteral("place_by_release"))
        return cmdRoadmapLogPlaceByRelease(req);
    // ANTS-4585 phase 2 — repair_trailers. A WRITE, and store-only, so it sits
    // beside backfill_dates for the same reason: the read verb must not write.
    if (op == QStringLiteral("repair_trailers")) {
        return cmdRoadmapLogRepairTrailers(req);
    }
    // ANTS-4614 — render. A WRITE, and store-only, so it sits beside the two
    // above for the same reason: the read verb must not write. No locator and
    // no semantic change — publishing IS the operation.
    if (op == QStringLiteral("render")) {
        return cmdRoadmapLogRender(req);
    }
    // ANTS-4491 — convert. A WRITE and store-only, beside the three above for
    // the same reason. Unlike every other op here it does NOT go through
    // roadmapSectionOpTarget(): that resolver serves only ants-v1, and a
    // github-task-list roadmap is the one input this op takes.
    if (op == QStringLiteral("convert")) {
        return cmdRoadmapLogConvert(req);
    }
    if (op != QStringLiteral("append")) {
        return rlErr(QStringLiteral("bad_mode"),
            QStringLiteral("roadmap_log: unknown op \"%1\" — expected "
                           "\"append\" (default), \"append_batch\", "
                           "\"flip\", \"flip_batch\", \"annotate\", "
                           "\"annotate_batch\", "
                           "\"amend_body\", \"amend_headline\", "
                           "\"amend_field\", \"amend_field_batch\", "
                           "\"amend_batch\", \"replace_text\", \"set_body\", "
                           "\"set_intro\", \"amend_intro\", \"amend_preamble\", "
                           "\"set_preamble\", \"set_legend\", \"delete_section\", "
                           "\"move_section\", \"retitle_section\", "
                           "\"rotate_minor\", \"archive_section\", "
                           "\"link\", \"unlink\", "
                           "\"list_elements\", "
                           "\"amend_element\", \"delete_element\", "
                           "\"promote_element\", "
                           "\"bundle_row\", \"backfill_dates\", \"place_by_release\", "
                           "\"render\", \"convert\", "
                           "\"repair_trailers\", or "
                           "\"create_section\"").arg(op));
    }

    if (!m_roots) {
        return rlErr(QStringLiteral("no_main"),
                     QStringLiteral("roadmap_log: no main window"));
    }

    return cmdRoadmapLogAppend(req);
}

// ANTS-1433 — test-only failure-injection flag for the two-stage
// QSaveFile commit in cmdRoadmapLogAppend. Default false; flipped only
// via setForceCounterCommitFailForTest() from the
// mcp_roadmap_log_atomicity feature test. No IPC/MCP verb reaches it,
// so production attack surface is nil and the single always-false
// branch it adds to the rare counter-commit path is free. Follows the
// codebase's existing always-compiled *ForTest seam convention
// (setVerifyInFlightForTest / cmdVerifyChangesWithRoot) rather than an
// #ifdef build flag, because remotecontrol.cpp ships inside the shared
// ants_core_lib — a build define would leak into the main binary.
bool rcdetail::g_forceCounterCommitFail = false;

void RemoteControl::setForceCounterCommitFailForTest(bool on) {
    g_forceCounterCommitFail = on;
}

// ANTS-1433 — test-only entry point. Drives the append path against a
// synthetic caller_cwd (req must carry it) without a MainWindow,
// mirroring cmdVerifyChangesWithRoot. See
// tests/features/mcp_roadmap_log_atomicity/spec.md.
QJsonDocument RemoteControl::cmdRoadmapLogAppendForTest(
        const QJsonObject &req) {
    return cmdRoadmapLogAppend(req);
}

// ANTS-4884 — test seam for the read path, which resolves its project from
// caller_cwd and the filesystem alone, as the log seams above do.
QJsonDocument RemoteControl::cmdRoadmapQueryForTest(const QJsonObject &req) {
    return cmdRoadmapQuery(req);
}

// ANTS-1717/1793 — test seam for the flip/annotate path. Flip is
// m_main-independent (caller_cwd + filesystem only), so the test drives
// it directly against a synthetic project root.
QJsonDocument RemoteControl::cmdRoadmapLogFlipForTest(
        const QJsonObject &req) {
    return cmdRoadmapLogFlip(req);
}

// ANTS-3406 — test seam for the amend_body path (m_main-independent:
// caller_cwd + filesystem only). See
// tests/features/roadmap_log_amend_body/spec.md.
QJsonDocument RemoteControl::cmdRoadmapLogAmendBodyForTest(
        const QJsonObject &req) {
    return cmdRoadmapLogAmendBody(req);
}

QJsonDocument RemoteControl::cmdRoadmapLogSetBodyForTest(
    const QJsonObject &req) {
    return cmdRoadmapLogAmendBody(req, /*headlineMode=*/false,
                                  /*setBodyMode=*/true);
}

QJsonDocument RemoteControl::cmdRoadmapLogAmendHeadlineForTest(
        const QJsonObject &req) {
    return cmdRoadmapLogAmendBody(req, /*headlineMode=*/true);
}

// ANTS-1690 — test seam for the batch-flip path (m_main-independent).
QJsonDocument RemoteControl::cmdRoadmapLogFlipBatchForTest(
        const QJsonObject &req) {
    return rlNameAnnotateKeys(req, cmdRoadmapLogFlipBatch(req));
}

// ANTS-1878 — test seam for the create_section path (m_main-independent).
QJsonDocument RemoteControl::cmdRoadmapLogCreateSectionForTest(
        const QJsonObject &req) {
    return cmdRoadmapLogCreateSection(req);
}

// ANTS-1879 — test seam for the append_batch path (m_main-independent;
// reaches counter + markdown only, no MainWindow needed).
QJsonDocument RemoteControl::cmdRoadmapLogAppendBatchForTest(
        const QJsonObject &req) {
    return cmdRoadmapLogAppendBatch(req);
}

// ANTS-2125 / ANTS-3401 — shared malformed-[Unreleased] advisory text.
// Four emission sites (single add: dry_run + write; add_batch: dry_run +
// write) differ only in singular/plural and tense, so build the string
// once. ANTS-3401 (MAME Curator feedback): when the section deliberately
// uses feature-grouped `### ` subsections instead of flat categories, the
// canonical flat-category insert reads inconsistently — name the
// alternative insert paths so the caller can choose before committing.
QString rcdetail::changelogMalformedAdvisory(int line, bool plural,
                                          bool applied) {
    const QString subject = plural ? QStringLiteral("entries")
                                    : QStringLiteral("the entry");
    const QString tense = applied
        ? (plural ? QStringLiteral("were inserted")
                  : QStringLiteral("was inserted"))
        : QStringLiteral("would be inserted");
    return QStringLiteral(
        "changelog_log: `## [Unreleased]` interleaves non-heading prose "
        "between its `### ` category blocks (first at line %1) — %2 %3 in "
        "canonical order, but the section layout is malformed. If this "
        "section deliberately uses feature-grouped `### ` subsections "
        "(not flat Keep-a-Changelog categories), the flat-category insert "
        "may read inconsistently; consider op:add_from_roadmap into a "
        "named subsection or a hand-edit. Otherwise, consider tidying it.")
        .arg(line).arg(subject, tense);
}

