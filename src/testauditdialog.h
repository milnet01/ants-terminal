// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

// TestAuditDialog — native in-app test-suite review (ANTS-1722). A
// ReviewDialogBase (ANTS-1727) subclass wrapping the pure-function
// TestAuditEngine: it partitions the test suite into chunks, composes a
// self-contained per-chunk brief (full dimension set + framework context
// + pre-pass findings + prior false-positives + inlined test bodies),
// dispatches each chunk to the configured LLM endpoint in parallel,
// writes the verbatim reports under .audit_cache/test_audit_<token>/,
// runs one synthesis follow-up, and folds findings into ROADMAP.md — all
// without spending Claude orchestration tokens. A partition_token persisted
// via SessionMemoryEngine lets a reopened dialog resume a mid-audit run: on
// the next Dispatch, chunks already reviewed under the same token are skipped
// (their verbatim reports still sit on disk), so only the unreviewed remainder
// is re-sent to the LLM (ANTS-1580, wired ANTS-2114). A changed test tree
// re-hashes to a new token and the stale collection is ignored.

#pragma once

#include "reviewdialogbase.h"
#include "testauditengine.h"

#include <QHash>
#include <QJsonArray>
#include <QList>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>
#include <optional>

class QLineEdit;
class QPlainTextEdit;

class TestAuditDialog : public ReviewDialogBase {
    Q_OBJECT
public:
    TestAuditDialog(QString projectCwd, QWidget *parent, Config *config);

    // INV-4 — sum-gate cap over the whole composed user prompt is the
    // inherited ReviewDialogBase::kPromptCapBytes (ANTS-2205).
    static constexpr qint64 kPerFileCapBytes = 64 * 1024;

    // ---- control / accessor surface (also used by the feature test) ----
    QString partitionToken() const { return m_token; }
    const QVector<TestAuditEngine::Chunk> &chunks() const { return m_chunks; }
    QStringList dimensionsActive() const { return m_dimensionsActive; }
    void setDimensionsCsv(const QString &csv);
    TestAuditEngine::BriefResult briefFor(const QString &chunkId);
    const TestAuditEngine::SynthResult &lastSynth() const { return m_lastSynth; }
    const QHash<QString, QString> &collectedReports() const {
        return m_collectedReports;
    }
    void setActionable(const QJsonArray &a) { m_actionable = a; }

    // Resume (ANTS-1580).
    bool loadResume();
    QStringList unreviewedChunkIds() const;

    // Test seams.
    void setSessionMemBaseDir(const QString &dir) { m_sessionMemBaseDir = dir; }
    void setPartitionTokenForTest(const QString &t) { m_token = t; }

protected:
    QList<ReviewLane> derivePartition() override;
    BriefWork         briefWork(const ReviewLane &lane) override;
    void onAllReportsCollected(const QHash<QString, QString> &reportsById) override;
    void performFoldIn() override;
    // The summary and the fold-in read the report files, so a lane's file from
    // an earlier round counts.
    bool laneHasReport(const QString &id) const override;
    // ANTS-1843 — refresh the partition (token + chunks + lanes) once before
    // the base dispatch loop, so briefFor() never re-partitions mid-loop.
    void prepareDispatch(const std::function<void()> &proceed) override;

private:
    void    buildControls();
    // A partition's two halves: the request, which reads dialog state, and
    // the result's write into it (ANTS-5624). ANTS-5126 — withPrePass=false
    // skips the grep pre-pass and the partition cache. The panel refresh
    // needs only the chunk set and the token; the dispatch path needs the
    // cache, because the briefs that follow read each chunk's pre-pass
    // findings out of it.
    TestAuditEngine::PartitionRequest partitionRequest(bool withPrePass) const;
    void    applyPartition(const TestAuditEngine::PartitionResult &pr);
    // A brief, re-partitioned and retried once on stale_partition. Reads no
    // dialog state, so the brief work runs it on a worker; `repartition` is
    // the partition the caller then applies (ANTS-5624).
    struct RecoveredBrief {
        TestAuditEngine::BriefResult                     brief;
        std::optional<TestAuditEngine::PartitionResult>  repartition;
    };
    // ANTS-7259 — the token of the newest re-partition a brief worker made.
    // Jobs that start together all copy the same stale token; the first to
    // miss re-partitions under the mutex, and the rest retry with its token,
    // so a round re-partitions once rather than once per job.
    struct SharedRepartition {
        QMutex  mutex;
        QString token;
    };
    static RecoveredBrief briefWithRecovery(
        TestAuditEngine::BriefRequest br,
        const TestAuditEngine::PartitionRequest &preq,
        SharedRepartition *shared = nullptr);
    // ANTS-5102 — drop each collected report whose chunk now covers other
    // files. Called after every successful partition.
    void    dropReportsForChangedChunks();
    // prepareDispatch's second half: the lanes for this partition's chunks,
    // only the unreviewed ones on a resume.
    void    setChunkLanes();
    // The single synthesis follow-up to the model, after a round's reports.
    void    maybeDispatchSynthesis();
    void    rebuildPanel();
    void    renderResults();
    // Saves the collected chunks under `token`, the partition they were
    // reviewed against.
    void    persistResumeState(const QString &token);
    // A round's report writes, folder prune and synthesis. Reads no dialog
    // state, so it runs on a worker (ANTS-7320).
    struct RoundEnd {
        QStringList                  failedReports;
        TestAuditEngine::SynthResult synth;
    };
    static RoundEnd writeReportsAndSynthesize(const TestAuditEngine::SynthRequest &sreq,
                                              const QHash<QString, QString> &reportsById);
    QString reportsRelDir() const;
protected:
    // Static: the brief work calls it on a worker thread (ANTS-5624).
    // Protected so the cap test can hand it an over-budget brief.
    static QString assembleCappedPrompt(const QString &root,
                                        const QStringList &dimensionsActive,
                                        const TestAuditEngine::BriefResult &b);

private:

    QString                          m_token;
    // Held by each brief worker too, so it outlives a dialog closed mid-round.
    std::shared_ptr<SharedRepartition> m_sharedRepartition =
        std::make_shared<SharedRepartition>();
    QVector<TestAuditEngine::Chunk>  m_chunks;
    QStringList                      m_dimensionsActive;
    QString                          m_framework;
    QString                          m_dimensionsCsv;   // "" = auto
    TestAuditEngine::SynthResult     m_lastSynth;
    QHash<QString, QString>          m_collectedReports;
    // ANTS-5102 — the files each collected report was written against,
    // keyed by chunk id.
    QHash<QString, QStringList>      m_collectedChunkPaths;
    QString                          m_synthText;

    QJsonArray m_actionable;

    // Resume state loaded from session_memory.
    QString       m_persistedToken;
    QSet<QString> m_persistedCollected;
    QString       m_sessionMemBaseDir;   // empty = default cache dir

    // GUI.
    QLineEdit      *m_dimsEdit = nullptr;
    QPlainTextEdit *m_resultsView = nullptr;
};
