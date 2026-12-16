// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

// LlmDispatcher — bounded-concurrency pool over LlmClient (ANTS-1727).
// Qt6::Core + Qt6::Network only; no Qt Widgets (INV-16). The review-dialog
// family enqueues per-lane / per-chunk jobs; the dispatcher runs at most
// `maxConcurrent()` at once, emits jobFinished per job, and allFinished when
// the last completes. It retains no result text after emitting jobFinished
// (INV-8) — only in-flight LlmClient stream buffers consume memory.
// It holds no LlmClient: the owner's runner creates them, and the owner
// aborts them (ANTS-5009).

#pragma once

#include "llmclient.h"

#include <QList>
#include <QObject>
#include <QString>

#include <functional>

struct LlmJob {
    QString    id;        // caller's lane / chunk key
    LlmRequest request;
};

class LlmDispatcher : public QObject {
    Q_OBJECT
public:
    // A runner drives one job and reports completion via the supplied
    // callback. There is no default: the owner sets one before the first
    // enqueue (ReviewDialogBase in production; tests inject a fake).
    using JobRunner =
        std::function<void(const LlmJob &, std::function<void(const LlmResult &)>)>;

    // maxConcurrent is clamped to [1, 4] (ANTS-1727 INV-14): asking for 8
    // runs 4 at once. maxConcurrent() reports the clamped value.
    explicit LlmDispatcher(int maxConcurrent = 2, QObject *parent = nullptr);

    void setRunner(JobRunner runner);   // required before enqueue
    void enqueue(const QList<LlmJob> &jobs);
    void cancelAll();
    int  inFlight() const { return m_inFlight; }
    int  pending() const { return static_cast<int>(m_queue.size()); }
    int  maxConcurrent() const { return m_max; }

signals:
    void jobFinished(const QString &id, const LlmResult &result);
    void allFinished();

private:
    void pump();
    // ANTS-7395 — reports every queued job of batch `gen` as not sent.
    void refuseQueued(quint64 gen);

    int            m_max = 2;
    int            m_inFlight = 0;
    bool           m_cancelled = false;
    bool           m_batchOpen = false;   // enqueued, allFinished not yet sent
    bool           m_pumping = false;     // ANTS-5105 — pump() is on the stack
    // ANTS-5105 — bumped by cancelAll(); a completion from an older
    // generation still drains but is never forwarded.
    quint64        m_generation = 0;
    QList<LlmJob>  m_queue;
    JobRunner      m_runner;
};
