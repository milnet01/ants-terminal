// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

#include "coldeyesdialog.h"

#include "briefdispatch.h"
#include "config.h"
#include "falseposledger.h"

#include <QComboBox>
#include <QLabel>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QVBoxLayout>
#include <QWidget>

namespace {

QString coldEyesSystemPrompt() {
    return QStringLiteral(
        "You are a cold-eyes documentation reviewer. You receive a set of "
        "project docs (inlined verbatim — you have no Read tool) plus "
        "relevant excerpts of the project's contract docs. Review for: "
        "(1) internal consistency, (2) factual accuracy against cited "
        "code, (3) drift between a doc's claims and the cross-reference "
        "excerpts. Report each issue on its own line as "
        "`- [SEV] file:line — description` where SEV is one of "
        "CRITICAL/HIGH/MED/LOW. Cite the doc whose claim is wrong. Do not "
        "invent file:line citations. If a section is clean, say nothing "
        "about it.");
}

}  // namespace

ColdEyesDialog::ColdEyesDialog(QString projectCwd, QWidget *parent,
                              Config *config)
    : ReviewDialogBase(std::move(projectCwd), parent, config) {
    setWindowTitle(tr("Cold-eyes Documentation Review"));
    buildControls();
    runPartition();   // derivePartition() → setLaneCatalogue() + setLanes()
}

void ColdEyesDialog::buildControls() {
    auto *panel = new QWidget(this);
    auto *lay = new QVBoxLayout(panel);
    lay->setContentsMargins(0, 0, 0, 0);

    // Scope selector.
    auto *scopeRow = new QWidget(panel);
    auto *scopeLay = new QVBoxLayout(scopeRow);
    scopeLay->setContentsMargins(0, 0, 0, 0);
    scopeLay->addWidget(new QLabel(tr("Scope:"), scopeRow));
    m_scopeCombo = new QComboBox(scopeRow);
    m_scopeCombo->addItem(tr("Default (contracts + standards + decisions + specs)"));
    m_scopeCombo->addItem(tr("Docs only"));
    m_scopeCombo->addItem(tr("Contracts only"));
    connect(m_scopeCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
        switch (i) {
            case 1:  setScope(ColdEyesEngine::Scope::DocsOnly); break;
            case 2:  setScope(ColdEyesEngine::Scope::ContractsOnly); break;
            default: setScope(ColdEyesEngine::Scope::Default); break;
        }
    });
    scopeLay->addWidget(m_scopeCombo);
    lay->addWidget(scopeRow);

    addLaneChecklist(lay, panel);   // deselect before dispatch

    addReReviewButton(lay, panel);

    m_resultsView = addResultsView(lay, panel);

    addFoldInModeBox(lay, panel, FoldInMode::PerFinding,
                     tr("Narrative (free-text prose, no IDs)"));

    setResultsWidget(panel);
}

void ColdEyesDialog::setScope(ColdEyesEngine::Scope s) {
    m_scope = s;
    runPartition();
}

QList<ReviewLane> ColdEyesDialog::derivePartition() {
    const auto pr = ColdEyesEngine::derivePartition(projectCwd(), m_scope);
    m_allLanes = pr.lanes;
    // ANTS-5101 — stale citations belong to the partition they were found
    // in; the next round's briefs recompute them for the lanes they run.
    m_staleByLane.clear();

    QStringList notes;
    if (pr.truncated)
        notes << tr("Spec-lane cap (%1) reached — some specs omitted.")
                     .arg(ColdEyesEngine::kMaxSpecLanes);
    if (!pr.overrideWarning.isEmpty())
        notes << pr.overrideWarning;
    if (!notes.isEmpty() && statusLabel())
        statusLabel()->setText(notes.join(QStringLiteral("  ")));

    QList<ReviewLane> catalogue;
    for (const ColdEyesEngine::Lane &lane : std::as_const(m_allLanes))
        catalogue << ReviewLane{ lane.name,
                                 QStringLiteral("%1 (%2 docs)")
                                     .arg(lane.name)
                                     .arg(lane.docPaths.size()),
                                 lane.summary };
    setLaneCatalogue(std::move(catalogue));
    return selectedReviewLanes();
}

// ANTS-1721 §2.2 — tokens from the lane name, each spec ID as one keyword, and
// the manifest summary (a spec lane's H1). ANTS-6646 — the generic words every
// spec lane shares would pull in any ROADMAP section that says "spec".
// ANTS-7282 — every spec ID stays whole, since inlineRelevantSections matches
// an ID whole-word (ANTS-7009); split, its number substring-matches a longer
// ID. Four digits is the shortest ID renderId writes.
QStringList ColdEyesDialog::laneKeywords(const ColdEyesEngine::Lane &lane,
                                         const QString &summary) {
    static const QRegularExpression splitter(QStringLiteral("[^A-Za-z0-9]+"));
    static const QRegularExpression specIdRe(QStringLiteral("\\b[A-Z][A-Z0-9]*-\\d{4,}\\b"));
    static const QSet<QString> kGeneric{
        QStringLiteral("spec"), QStringLiteral("lane"), QStringLiteral("single"),
        QStringLiteral("ants"), QStringLiteral("docs")};
    QStringList kw;
    const auto add = [&](const QString &raw) {
        for (const QString &t : raw.split(splitter, Qt::SkipEmptyParts))
            if (t.size() >= 4 && !kGeneric.contains(t.toLower())) kw << t.toLower();
    };
    QString name = lane.name;
    QString words = summary;
    for (QString *text : {&name, &words}) {
        for (auto it = specIdRe.globalMatch(*text); it.hasNext();)
            kw << it.next().captured(0).toLower();
        text->remove(specIdRe);
    }
    add(name);
    add(words);
    kw.removeDuplicates();
    return kw;
}

QString ColdEyesDialog::staleFindingLine(const QString &cite,
                                        const QString &lane) {
    return QStringLiteral(
               "- [ACCURACY] %1 — cited in lane \"%2\" docs but not found "
               "on disk")
        .arg(cite, lane);
}

QString ColdEyesDialog::assembleCappedPrompt(const ColdEyesEngine::Lane &lane,
                                            const QString &summary,
                                            const QStringList &staleFindings,
                                            const QString &fpBlock,
                                            const QString &laneBodies,
                                            const QString &xrefBodies) {
    QString head;
    head += QStringLiteral("# Cold-eyes review — lane: ") + lane.name
            + QStringLiteral("\n\n");
    if (!summary.isEmpty())
        head += QStringLiteral("## Summary\n\n") + summary
                + QStringLiteral("\n\n");
    head += QStringLiteral(
        "Review the inlined doc bodies below for internal consistency, "
        "accuracy against cited code, and drift versus the cross-reference "
        "excerpts. The bodies ARE inlined — you have no Read tool. Emit "
        "findings as `- [SEV] file:line — description`.\n");
    if (!staleFindings.isEmpty()) {
        head += QStringLiteral(
            "\n## Pre-found accuracy findings (cited code missing on "
            "disk)\n\n");
        for (const QString &s : staleFindings) head += s + QChar('\n');
    }
    if (!fpBlock.isEmpty()) head += QChar('\n') + fpBlock + QChar('\n');

    const QString fixed = head + QStringLiteral("\n## Lane docs (verbatim)\n\n")
                          + laneBodies;
    QString xref;
    if (!xrefBodies.trimmed().isEmpty())
        xref = QStringLiteral(
                   "\n## Cross-reference excerpts (relevant sections)\n\n")
               + xrefBodies;

    const qint64 fixedBytes = fixed.toUtf8().size();
    if (fixedBytes + static_cast<qint64>(xref.toUtf8().size()) <= kPromptCapBytes)
        return fixed + xref;

    // Over budget: cross-reference excerpts are context — drop them first.
    const QString dropMarker = QStringLiteral(
        "\n[brief truncated — cross-reference excerpts omitted to fit the "
        "%1 KiB budget]\n").arg(kPromptCapBytes / 1024);
    if (fixedBytes + static_cast<qint64>(dropMarker.toUtf8().size())
        <= kPromptCapBytes)
        return fixed + dropMarker;

    // Still over: the lane bodies alone exceed the cap — clip them.
    const QString hardMarker = QStringLiteral(
        "\n[brief truncated — lane bodies clipped to fit the %1 KiB "
        "budget]\n").arg(kPromptCapBytes / 1024);
    // ANTS-2205 — shared clip-to-cap + fence-close tail (was ANTS-1991 inline).
    return BriefDispatch::clipToCapClosingFence(
        fixed.toUtf8(), hardMarker, kPromptCapBytes);
}

ReviewDialogBase::BriefWork ColdEyesDialog::briefWork(const ReviewLane &laneRef) {
    LlmRequest req = aiRequest();
    req.systemPrompt = coldEyesSystemPrompt();

    const ColdEyesEngine::Lane *found = laneNamed(m_allLanes, laneRef.id);
    if (!found) {
        req.userPrompt = QStringLiteral("[cold-eyes: lane \"%1\" not found]")
                             .arg(laneRef.id);
        return [req]() { return ComposedBrief{ req, {} }; };
    }

    return [this, req, root = projectCwd(), lane = *found]() mutable {
        // The manifest already embeds an FP block, the prior-fix block, and
        // Read-tool instructions — all of which are wrong for a raw inlined-
        // bodies endpoint. Use it only for its structured fields and compose
        // our own prompt; pass no prior fixes — a re-review runs cold
        // (ANTS-2011).
        const auto m = ColdEyesEngine::assembleBriefManifest(
            root, lane, {},
            {.docIntegrity = false, .sectionIndex = false, .briefAndHash = false});
        const QStringList kw = laneKeywords(lane, m.summary);

        QStringList stale;
        for (const QString &c : m.staleCitations)
            stale << staleFindingLine(c, lane.name);

        const QString laneBodies =
            BriefDispatch::inlineBodies(root, lane.docPaths, kPerFileCapBytes);
        const QString xrefBodies =
            BriefDispatch::inlineRelevantSections(root, m.crossReferenceDocs,
                                                  kw, kPerDocCapBytes);
        const QString fpBlock = ants::falsepos::formatForBrief(
            ants::falsepos::filter(ants::falsepos::loadEntries(root),
                                   QStringLiteral("cold-eyes"), lane.name));

        req.userPrompt = assembleCappedPrompt(lane, m.summary, stale, fpBlock,
                                              laneBodies, xrefBodies);
        // Stash stale citations so onAllReportsCollected can surface them
        // even when the model returns nothing (INV-3).
        return ComposedBrief{ req, [this, name = lane.name, stale]() {
                                  m_staleByLane.insert(name, stale);
                              } };
    };
}

void ColdEyesDialog::onAllReportsCollected(
    const QHash<QString, QString> &reportsById) {
    QStringList stale;
    for (auto it = m_staleByLane.constBegin(); it != m_staleByLane.constEnd();
         ++it)
        stale << it.value();
    // ANTS-2011 — the round's lanes are taken now, while they are still
    // this round's.
    // ANTS-7014 — those a stopped round did not reach are not in it.
    QStringList roundLanes = std::exchange(m_lanesToLog, {});
    roundLanes.removeIf([this](const QString &id) { return !answeredLanes().contains(id); });

    // ANTS-5125 — one walk, split by lane count. ANTS-7320 — the walk takes
    // 0.1-0.2 s on a large project, so it runs on a worker.
    runOffGuiThread([this, root = projectCwd(), reportsById, stale,
                     roundLanes]() -> std::function<void()> {
        auto split = IndieReviewEngine::splitByLaneCount(
            ColdEyesEngine::crossDocDiffFromReports(root, reportsById, 1));
        return [this, split = std::move(split), stale, roundLanes]() mutable {
            m_results = Results{};
            m_results.corroborated = std::move(split.corroborated);
            m_results.uncorroborated = std::move(split.singleLane);
            m_results.staleFindings = stale;
            // ANTS-2011 — one entry per dispatched round. A call with no
            // round pending logs nothing.
            if (!roundLanes.isEmpty()) {
                LoopEntry entry;
                entry.loop = static_cast<int>(m_loopLog.size()) + 1;
                entry.lanes = roundLanes;
                entry.lanes.sort();
                entry.corroborated = static_cast<int>(m_results.corroborated.size());
                entry.uncorroborated = static_cast<int>(m_results.uncorroborated.size());
                m_loopLog << entry;
            }
            renderResultsWidget();
        };
    });
}

QStringList ColdEyesDialog::lanesToReReview() const {
    return lanesCiting(m_results.corroborated, m_results.uncorroborated);
}

void ColdEyesDialog::prepareDispatch(const std::function<void()> &proceed) {
    // A full dispatch sends every selected lane (ANTS-2011 loop log).
    // ANTS-6646 — and starts its reports afresh (startDispatch clears them),
    // so a lane deselected since the last round keeps no stale citations.
    // A re-review merges into the last round instead; each re-briefed lane
    // replaces its own entry.
    m_staleByLane.clear();
    m_lanesToLog.clear();
    for (const ReviewLane &lane : selectedReviewLanes()) m_lanesToLog << lane.id;
    proceed();
}

void ColdEyesDialog::prepareReReview(const QStringList &lanes) {
    m_lanesToLog = lanes;
}

void ColdEyesDialog::performFoldIn() {
    // ANTS-7340 — a copy: the block is built on the fold-in's worker.
    const auto actionable = m_results.corroborated;
    foldInFindings(
        int(actionable.size()),
        // Narrative: free-text prose, no ID allocation (INV-7), under the
        // cold-eyes heading.
        [](const QString &date) { return QStringLiteral("### 📝 Cold-eyes %1\n\n").arg(date); },
        [actionable](const QList<int> &ids, const QString &date) {
            return ColdEyesEngine::templateColdEyesFoldInBlock(actionable, ids, date);
        });
}

void ColdEyesDialog::renderResultsWidget() {
    if (!m_resultsView) return;
    // ANTS-6646 — each row shows the per-lane context (ANTS-1721 §2.3).
    QString s = findingRows(m_results.corroborated, m_results.uncorroborated);
    if (!m_results.staleFindings.isEmpty()) {
        s += tr("\nStale citations (accuracy): %1\n")
                 .arg(m_results.staleFindings.size());
        for (const QString &line : std::as_const(m_results.staleFindings))
            s += QStringLiteral("  %1\n").arg(line);
    }
    if (!m_loopLog.isEmpty()) {
        s += tr("\nLoop log:\n");
        for (const LoopEntry &e : std::as_const(m_loopLog))
            s += tr("  Round %1 — %2 — %3 corroborated, %4 uncorroborated\n")
                     .arg(QString::number(e.loop),
                          e.lanes.join(QStringLiteral(", ")),
                          QString::number(e.corroborated),
                          QString::number(e.uncorroborated));
    }
    m_resultsView->setPlainText(s);
}
