// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

#include "indiereviewdialog.h"

#include "briefdispatch.h"
#include "config.h"

#include <QDate>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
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

    // Re-review (loop) button.
    auto *reReview = new QPushButton(tr("Re-review lanes with findings"), panel);
    connect(reReview, &QPushButton::clicked, this,
            &IndieReviewDialog::onReReviewClicked);
    lay->addWidget(reReview);

    // Results view.
    m_resultsView = new QPlainTextEdit(panel);
    m_resultsView->setReadOnly(true);
    m_resultsView->setPlaceholderText(
        tr("Corroborated findings appear here after dispatch."));
    lay->addWidget(m_resultsView, 1);

    addFoldInModeBox(lay, panel, FoldInMode::PerFinding,
                     tr("Narrative (free-text prose, no IDs)"));

    setResultsWidget(panel);
}

QList<ReviewLane> IndieReviewDialog::derivePartition() {
    m_allLanes = IndieReviewEngine::derivePartition(projectCwd());
    QList<ReviewLane> catalogue;
    for (const IndieReviewEngine::Lane &lane : m_allLanes)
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
    m_results = Results{};
    // ANTS-5125 — one walk, split by lane count.
    auto split = IndieReviewEngine::splitByLaneCount(
        IndieReviewEngine::corroboratedFindings(projectCwd(), reportsById, 1));
    m_results.corroborated = std::move(split.corroborated);
    m_results.uncorroborated = std::move(split.singleLane);

    renderResultsWidget();
    maybeDispatchSynthesis();
}

void IndieReviewDialog::maybeDispatchSynthesis() {
    if (m_lastReports.isEmpty()) return;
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
    QSet<QString> s;
    const auto collect =
        [&](const QList<IndieReviewEngine::CorroboratedFinding> &fs) {
            for (const auto &f : fs)
                for (const QString &l : f.citingLanes) s.insert(l);
        };
    collect(m_results.corroborated);
    collect(m_results.uncorroborated);
    QStringList out(s.begin(), s.end());
    out.sort();
    return out;
}

void IndieReviewDialog::onReReviewClicked() {
    const QStringList lanes = lanesToReReview();
    if (lanes.isEmpty()) {
        if (statusLabel())
            statusLabel()->setText(tr("No findings to re-review."));
        return;
    }
    redispatch(lanes);
}

void IndieReviewDialog::performFoldIn() {
    const QString heading = activeReleaseHeading();
    const QString dateIso = QDate::currentDate().toString(Qt::ISODate);

    if (foldInMode() == FoldInMode::Narrative) {
        QString block = QStringLiteral("### 🔍 Indie-review %1\n\n").arg(dateIso);
        const QString body = narrativeText().trimmed();
        block += body.isEmpty() ? QStringLiteral("- (no narrative provided)")
                                : body;
        if (!block.endsWith(QChar('\n'))) block += QChar('\n');
        insertFoldInBlock(heading, block);
        return;
    }

    const auto &actionable = m_results.corroborated;
    if (actionable.isEmpty()) {
        if (statusLabel())
            statusLabel()->setText(
                tr("No corroborated findings to fold in."));
        return;
    }
    const QList<int> ids = allocateFoldInIds(actionable.size());
    if (ids.isEmpty()) return;   // base surfaced the reason
    const QString block = IndieReviewEngine::templateIndieReviewFoldInBlock(
        actionable, ids, dateIso);
    insertFoldInBlock(heading, block);
}

void IndieReviewDialog::renderResultsWidget() {
    if (!m_resultsView) return;
    QString s;
    // ANTS-6646 — each row shows the per-lane context (ANTS-1258 §2.3).
    const auto row = [&s](const IndieReviewEngine::CorroboratedFinding &f) {
        s += QStringLiteral("  • %1:%2  [%3]\n")
                 .arg(f.file)
                 .arg(f.line)
                 .arg(f.citingLanes.join(QStringLiteral(", ")));
        for (qsizetype i = 0; i < f.contexts.size(); ++i)
            s += QStringLiteral("      %1: %2\n")
                     .arg(f.citingLanes.value(i), f.contexts.at(i));
    };
    s += tr("Corroborated findings (≥2 lanes): %1\n")
             .arg(m_results.corroborated.size());
    for (const auto &f : m_results.corroborated) row(f);
    s += tr("\nUncorroborated (single-lane): %1\n")
             .arg(m_results.uncorroborated.size());
    for (const auto &f : m_results.uncorroborated) row(f);
    if (!m_synthText.isEmpty())
        s += QStringLiteral("\n=== Cross-cutting synthesis ===\n\n")
             + m_synthText;
    m_resultsView->setPlainText(s);
}
