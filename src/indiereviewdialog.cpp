// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

#include "indiereviewdialog.h"

#include "briefdispatch.h"
#include "config.h"

#include <QLabel>
#include <QPlainTextEdit>
#include <QVBoxLayout>
#include <QWidget>

namespace {

QString indieReviewSystemPrompt() {
    return QStringLiteral(
        "You are an independent code reviewer. You receive one subsystem's "
        "source files (inlined verbatim and fenced — you have no Read tool) "
        "plus the project's coding / testing / documentation standards. "
        "Review for correctness, security, and conformance to those "
        "standards. Report each issue on its own line as "
        "`- [SEV] file:line — description` where SEV is one of "
        "CRITICAL/HIGH/MED/LOW. Do not invent file:line citations. If a file "
        "is clean, say nothing about it.");
}

QString synthSystemPrompt() {
    return QStringLiteral(
        "You are a code-review synthesiser. From the per-subsystem reports "
        "below, write a concise cross-cutting summary of themes that span "
        "more than one subsystem, grouped by severity. Do not repeat "
        "single-subsystem findings verbatim.");
}

}  // namespace

IndieReviewDialog::IndieReviewDialog(QString projectCwd, QWidget *parent,
                                     Config *config)
    : ReviewDialogBase(std::move(projectCwd), parent, config) {
    setWindowTitle(tr("Independent Code Review"));
    buildControls();
    runPartition();   // derivePartition() → setLaneCatalogue() + setLanes()
}

void IndieReviewDialog::buildControls() {
    auto *panel = new QWidget(this);
    auto *lay = new QVBoxLayout(panel);
    lay->setContentsMargins(0, 0, 0, 0);

    addLaneChecklist(lay, panel);   // deselect before dispatch

    addReReviewButton(lay, panel);

    m_resultsView = addResultsView(lay, panel);

    addFoldInModeBox(lay, panel, FoldInMode::PerFinding,
                     tr("Narrative (free-text prose, no IDs)"));

    setResultsWidget(panel);
}

QList<ReviewLane> IndieReviewDialog::derivePartition() {
    m_allLanes = IndieReviewEngine::derivePartition(projectCwd());
    QList<ReviewLane> catalogue;
    for (const IndieReviewEngine::Lane &lane : std::as_const(m_allLanes))
        catalogue << ReviewLane{ lane.name,
                                 QStringLiteral("%1 (%2 files)")
                                     .arg(lane.name)
                                     .arg(lane.sourcePaths.size()),
                                 lane.summary };
    setLaneCatalogue(std::move(catalogue));
    return selectedReviewLanes();
}

QString IndieReviewDialog::assembleCappedPrompt(const QString &brief) {
    const QByteArray utf = brief.toUtf8();
    if (utf.size() <= kPromptCapBytes) return brief;
    // assembleBriefForDispatch caps each inlined body (kMaxSourceBodyBytes)
    // but not their total (source + standards bodies). Backstop a runaway
    // lane at the budget; the fence preamble
    // already frames the bodies as data, so a clipped tail stays safe.
    const QString marker = QStringLiteral(
        "\n[brief truncated — lane exceeds %1 KiB budget]\n")
        .arg(kPromptCapBytes / 1024);
    // ANTS-2205 — shared clip-to-cap + fence-close tail (was ANTS-1991 inline).
    return BriefDispatch::clipToCapClosingFence(utf, marker, kPromptCapBytes);
}

ReviewDialogBase::BriefWork IndieReviewDialog::briefWork(const ReviewLane &laneRef) {
    LlmRequest req = aiRequest();
    req.systemPrompt = indieReviewSystemPrompt();

    const IndieReviewEngine::Lane *found = laneNamed(m_allLanes, laneRef.id);
    if (!found) {
        req.userPrompt = QStringLiteral("[indie-review: lane \"%1\" not found]")
                             .arg(laneRef.id);
        return [req]() { return ComposedBrief{ req, {} }; };
    }
    return [req, root = projectCwd(), lane = *found]() mutable {
        // Reuse the engine's purpose-built dispatch brief: it already fences
        // source bodies, inlines the standards docs, injects the
        // ants::falsepos prior-FP block for ("indie-review", lane.name), and
        // appends the ROADMAP slice. Do NOT re-add any of that — just sum-cap
        // (INV-2/INV-3).
        req.userPrompt = assembleCappedPrompt(
            IndieReviewEngine::assembleBriefForDispatch(root, lane));
        return ComposedBrief{ req, {} };
    };
}

void IndieReviewDialog::onAllReportsCollected(
    const QHash<QString, QString> &reportsById) {
    m_lastReports = reportsById;
    // ANTS-5125 — one walk, split by lane count. ANTS-7320 — the walk takes
    // 0.1-0.2 s on a large project, so it runs on a worker.
    runOffGuiThread([this, root = projectCwd(),
                     reportsById]() -> std::function<void()> {
        auto split = IndieReviewEngine::splitByLaneCount(
            IndieReviewEngine::corroboratedFindings(root, reportsById, 1));
        return [this, split = std::move(split)]() mutable {
            m_results = Results{};
            m_results.corroborated = std::move(split.corroborated);
            m_results.uncorroborated = std::move(split.singleLane);
            if (m_lastReports.isEmpty()) m_synthText.clear();
            renderResultsWidget();
            maybeDispatchSynthesis();
        };
    });
}

void IndieReviewDialog::maybeDispatchSynthesis() {
    if (m_lastReports.isEmpty() || stoppedUnanswered()) return;
    if (!config() || !endpointDispatchable(config()->aiEndpoint())) return;
    dispatchSynthesis();
}

void IndieReviewDialog::dispatchSynthesis() {
    const QString extras =
        IndieReviewEngine::assembleThreatModelExtras(projectCwd());
    LlmJob job;
    job.id = QStringLiteral("synthesis");
    job.request = aiRequest();
    job.request.systemPrompt = synthSystemPrompt();
    job.request.userPrompt   =
        IndieReviewEngine::synthesisPrompt(m_lastReports, extras);
    dispatchOne(job, [this](const LlmResult &r) {
        m_synthText = r.text;
        renderResultsWidget();
    });
}

QStringList IndieReviewDialog::lanesToReReview() const {
    return lanesCiting(m_results.corroborated, m_results.uncorroborated);
}

void IndieReviewDialog::performFoldIn() {
    // ANTS-7340 — a copy: the block is built on the fold-in's worker.
    const auto actionable = m_results.corroborated;
    foldInFindings(
        int(actionable.size()), &IndieReviewEngine::foldInHeading,
        [actionable](const QList<int> &ids, const QString &date) {
            return IndieReviewEngine::templateIndieReviewFoldInBlock(actionable, ids, date);
        });
}

void IndieReviewDialog::renderResultsWidget() {
    if (!m_resultsView) return;
    // ANTS-6646 — each row shows the per-lane context (ANTS-1258 §2.3).
    QString s = findingRows(m_results.corroborated, m_results.uncorroborated);
    if (!m_synthText.isEmpty())
        s += QStringLiteral("\n=== Cross-cutting synthesis ===\n\n")
             + m_synthText;
    m_resultsView->setPlainText(s);
}
