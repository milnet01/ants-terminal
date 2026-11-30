// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

// IndieReviewDialog — native in-app independent source-code review
// (ANTS-1258). A ReviewDialogBase (ANTS-1727) subclass that wraps the
// pure-function IndieReviewEngine: it partitions src/ into per-subsystem
// lanes (CLAUDE.md module map), composes a self-contained per-lane brief
// by reusing the engine's dispatch-shaped assembleBriefForDispatch (source
// bodies fenced, standards inlined, prior false-positives folded in),
// dispatches each lane to the configured LLM endpoint in parallel,
// corroborates the returned reports, optionally runs a cross-cutting
// synthesis pass, and folds findings into ROADMAP.md — all without
// spending Claude orchestration tokens. The source-code twin of
// ColdEyesDialog (ANTS-1721), which does the same for documentation.

#pragma once

#include "indiereviewengine.h"  // Lane, CorroboratedFinding
#include "reviewdialogbase.h"

#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

class QPlainTextEdit;

class IndieReviewDialog : public ReviewDialogBase {
    Q_OBJECT
public:
    IndieReviewDialog(QString projectCwd, QWidget *parent, Config *config);

    // Corroboration results, built in onAllReportsCollected.
    struct Results {
        QList<IndieReviewEngine::CorroboratedFinding> corroborated;
        QList<IndieReviewEngine::CorroboratedFinding> uncorroborated;
    };

    // INV-3 — sum-gate backstop over the composed user prompt is the
    // inherited ReviewDialogBase::kPromptCapBytes (ANTS-2205).

    // ---- control / accessor surface (also used by the feature test) ----
    const QList<IndieReviewEngine::Lane> &engineLanes() const { return m_allLanes; }
    using ReviewDialogBase::setLaneSelected;
    using ReviewDialogBase::isLaneSelected;
    const Results &results() const { return m_results; }
    QStringList lanesToReReview() const;
    QString synthesisText() const { return m_synthText; }

protected:
    QList<ReviewLane> derivePartition() override;
    BriefWork         briefWork(const ReviewLane &lane) override;
    void onAllReportsCollected(const QHash<QString, QString> &reportsById) override;
    void performFoldIn() override;

    // Builds the synthesis job from the last reports and runs it through the
    // base dispatchOne (does NOT re-enter onAllReportsCollected — INV-5).
    // Public-via-test seam; in normal use it is reached only through the
    // endpoint-gated maybeDispatchSynthesis.
    void dispatchSynthesis();

private:
    // Static: the brief work calls it on a worker thread (ANTS-5624).
    static QString assembleCappedPrompt(const QString &dispatchBrief);
    void buildControls();
    void onReReviewClicked();
    void maybeDispatchSynthesis();
    void renderResultsWidget();

    QList<IndieReviewEngine::Lane> m_allLanes;
    QHash<QString, QString>        m_lastReports;   // for synthesis
    Results                        m_results;
    QString                        m_synthText;

    // GUI (populated lazily; tests drive the logic via the public surface).
    QPlainTextEdit *m_resultsView = nullptr;
};
