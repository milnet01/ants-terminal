// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

// ReviewDialogBase — shared QDialog scaffold for the v2 review-dialog
// family (ANTS-1727): ColdEyesDialog (ANTS-1721), TestAuditDialog
// (ANTS-1722) and IndieReviewDialog. Owns the
// partition panel, the per-lane brief tabs, the Dispatch button (→
// LlmDispatcher), a host slot for the subclass's results pane, and the
// Fold-into-ROADMAP button, plus what a subclass may add: the fold-in
// mode box, the lane checklist and the re-review button. Concrete dialogs fill four hooks
// (derivePartition / briefWork / onAllReportsCollected / performFoldIn)
// and use the base services (setLanes / reports / redispatch / dispatchOne
// + the fold-in helpers).

#pragma once

#include "llmclient.h"
#include "llmdispatcher.h"

#include <QDialog>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>

class Config;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QVBoxLayout;

struct ReviewLane {
    QString id;
    QString title;
    QString summary;
};

class ReviewDialogBase : public QDialog {
    Q_OBJECT
public:
    // Arg order matches AuditDialog (mainwindow.cpp): cwd, parent, config.
    ReviewDialogBase(QString projectCwd, QWidget *parent, Config *config);
    ~ReviewDialogBase() override;

    // Non-GUI predicate, exposed for tests: dispatchable iff the endpoint
    // is non-empty AND http/https.
    static bool endpointDispatchable(const QString &endpoint);

    // ANTS-2205 — sum-gate cap over the whole composed user prompt, promoted
    // here from the three concrete dialogs (was triplicated). Accessible as
    // <Dialog>::kPromptCapBytes via inheritance.
    static constexpr qint64 kPromptCapBytes = qint64{200} * 1024;

    // How performFoldIn writes ROADMAP: one item per finding, each with an
    // allocated ID, or the user's narrative prose with none.
    enum class FoldInMode { PerFinding, Narrative };
    void setFoldInMode(FoldInMode m) { m_foldInMode = m; }
    void setNarrativeText(const QString &md) { m_narrative = md; }

    // The lanes the re-review button sends (addReReviewButton). Called on
    // each click.
    virtual QStringList lanesToReReview() const { return {}; }

signals:
    // ANTS-7340 — a fold-in started by runFoldIn() has written, or failed to.
    void foldInFinished(bool ok);

protected:
    // ANTS-5624 — a lane's brief, built on a worker thread. `apply`, when
    // set, writes what the build found into dialog state; the base runs it on
    // the GUI thread before the request is sent. A non-empty `failure` means
    // no brief could be built: the lane fails with it and nothing is sent
    // (ANTS-6655).
    struct ComposedBrief {
        LlmRequest            request;
        std::function<void()> apply;
        QString               failure{};   // initialiser: {req, apply} stays warning-free
    };
    using BriefWork = std::function<ComposedBrief()>;

    // ---- engine-specific hooks ----
    virtual QList<ReviewLane> derivePartition() = 0;                         // step 1
    // Step 2 (bodies inlined). Runs on the GUI thread and copies what the
    // brief needs; the work it returns runs on a worker, so it reads no member
    // or widget, and uses `this` only inside `apply`.
    virtual BriefWork briefWork(const ReviewLane &lane) = 0;
    virtual void onAllReportsCollected(const QHash<QString, QString> &reportsById) = 0; // step 3
    virtual void performFoldIn() = 0;                                        // step 4 (subclass owns the sequence)
    // ANTS-1843 — called once at the top of startDispatch(), before any job
    // is composed. A subclass whose composeBrief() depends on a partition
    // token (TestAuditDialog) refreshes it here, so the per-lane loop never
    // re-partitions mid-dispatch and the enqueued set stays consistent.
    // ANTS-7320 — startDispatch carries on when `proceed` runs, on the GUI
    // thread, so a subclass may finish preparing on a worker first.
    virtual void prepareDispatch(const std::function<void()> &proceed) { proceed(); }

    // ANTS-1843 — re-evaluate the Dispatch button when the window regains
    // activation (the user may have set ai_endpoint in config.json while
    // this modeless dialog was open; Config is reloaded in place upstream).
    void changeEvent(QEvent *e) override;

    // ---- base services ----
    const QString &projectCwd() const { return m_projectCwd; }
    Config *config() const { return m_config; }
    // A request carrying the configured endpoint, API key and model (empty
    // without a Config) and the family's 2048-token reply budget. Every
    // lane brief and synthesis job starts from it.
    LlmRequest aiRequest() const;
    // briefWork() run to completion on the calling thread, `apply` included.
    LlmRequest composeBrief(const ReviewLane &lane);
    // ANTS-7320 — runs `work` on a worker thread, then the step it returns
    // on the GUI thread. `work` reads no member or widget and uses `this`
    // only inside that step. A dialog closed first drops the step.
    void runOffGuiThread(std::function<std::function<void()>()> work);
    // runOffGuiThread work whose GUI-thread step has not run yet. While any
    // is pending, no round starts and nothing is folded in, so a round's
    // results are applied before the next round or a fold-in reads them.
    int  backgroundWorkPending() const { return m_backgroundWork; }
    void    setResultsWidget(QWidget *w);
    void    runPartition();                                    // derivePartition() → setLanes()
    void    setLanes(const QList<ReviewLane> &lanes);          // (re)partition; keeps reports of surviving lanes, drops the rest
    const QHash<QString, QString> &reports() const { return m_reports; }
    void    startDispatch();                                   // enqueue every lane
    void    redispatch(const QStringList &laneIds);            // re-run a subset; merges into reports()
    // Ends the round, or the follow-up request, now (ANTS-7014). Nothing more
    // is sent. What was answered before is kept and collected as at the end of
    // any round; a request still out is given up.
    void    stopRequests();
    // The lanes the last round got an answer for, or a failure.
    const QSet<QString> &answeredLanes() const { return m_answeredLanes; }
    // The last round was stopped before any answer came, so the results are
    // what they were.
    bool    stoppedUnanswered() const { return m_stopped && m_answeredLanes.isEmpty(); }
    // Whether the results hold a report for this lane, an earlier round's
    // included.
    virtual bool laneHasReport(const QString &id) const { return m_reports.contains(id); }
    // Follow-up single job (e.g. test-audit synthesis) that does NOT
    // re-enter onAllReportsCollected. After a stop it is not sent, and `cb`
    // gets an empty failed result.
    void    dispatchOne(const LlmJob &job, std::function<void(const LlmResult &)> cb);

    // Fold-in helpers the subclass composes inside its performFoldIn():
    // ANTS-7340 — what a fold-in's roadmap write reports back to the dialog.
    // A failure fills one message, as the dialogs always reported it: an id
    // allocation failure goes to the status line, a failed write to a box.
    struct FoldInOutcome {
        bool    ok = false;
        QString status;    // shown in the status label and kept as lastFoldInError()
        QString warning;   // shown in a warning box
    };
    // ANTS-7340 — runs `work`, the fold-in's id allocation and roadmap write,
    // on a worker thread, as runOffGuiThread does. Then, on the GUI thread, it
    // shows the outcome, disables the fold-in button after a success when
    // `disableAfterSuccess`, and emits foldInFinished(). `work` reads no
    // member or widget.
    void runFoldIn(std::function<FoldInOutcome()> work, bool disableAfterSuccess = true);
    // Steps `work` runs; they read no member or widget. allocateFoldInIds
    // returns the ids, or none with the reason in `reason`.
    static QList<int> allocateFoldInIds(const QString &cwd, int n, QString *reason);
    static FoldInOutcome insertFoldInBlock(const QString &cwd, const QString &heading,
                                           const QString &block);
    const QString &lastFoldInError() const { return m_lastFoldInError; }

    // Test seam: replace the runner used by both batch dispatch and
    // dispatchOne. Default = a real LlmClient per job.
    void setJobRunner(LlmDispatcher::JobRunner runner);

    QLabel *statusLabel() const { return m_statusLabel; }

    // ---- fold-in mode box ----
    // Adds the "Fold-in mode" box to `lay`: a radio per mode, `defaultMode`
    // checked and listed first, and a narrative editor shown only in
    // Narrative mode. Sets the mode to `defaultMode`.
    void addFoldInModeBox(QVBoxLayout *lay, QWidget *panel,
                          FoldInMode defaultMode, const QString &narrativeLabel);
    FoldInMode     foldInMode() const { return m_foldInMode; }
    const QString &narrativeText() const { return m_narrative; }

    // ---- re-review and narrative fold-in (cold-eyes and indie-review) ----
    // Adds the "Re-review lanes with findings" button to `lay`. A click
    // re-dispatches lanesToReReview(), or says there is nothing to re-review.
    void addReReviewButton(QVBoxLayout *lay, QWidget *panel);
    // Called with lanesToReReview()'s lanes just before they are re-dispatched.
    virtual void prepareReReview(const QStringList & /*lanes*/) {}
    // Every lane either list's findings cite, sorted.
    template <class Finding>
    static QStringList lanesCiting(const QList<Finding> &a, const QList<Finding> &b) {
        QSet<QString> s;
        for (const QList<Finding> *list : {&a, &b})
            for (const Finding &f : *list)
                for (const QString &lane : f.citingLanes) s.insert(lane);
        QStringList out(s.begin(), s.end());
        out.sort();
        return out;
    }
    // Inserts `blockHeading` (its heading line and the blank line after it)
    // and the narrative under the active release heading, through runFoldIn().
    void foldInNarrative(QString blockHeading);

    // ---- results pane and per-finding fold-in (cold-eyes and indie-review) ----
    // ANTS-7199 — adds the read-only results view to `lay`, stretched, and
    // returns it.
    QPlainTextEdit *addResultsView(QVBoxLayout *lay, QWidget *panel);
    // performFoldIn()'s body. Narrative mode folds the narrative in under
    // narrativeHeading(date). Otherwise `count` corroborated findings get ids
    // and block(ids, date) goes under the active release heading; with none,
    // the status line says so. `date` is today, ISO. ANTS-7340 — `block`
    // runs on runFoldIn()'s worker, so it holds copies, never references to
    // dialog members.
    void foldInFindings(int count,
                        const std::function<QString(const QString &date)> &narrativeHeading,
                        const std::function<QString(const QList<int> &ids,
                                                    const QString &date)> &block);
    // The corroborated and uncorroborated counts, each followed by one row per
    // finding: file:line and the citing lanes, then each lane's context
    // (ANTS-6646).
    template <class Finding>
    static QString findingRows(const QList<Finding> &corroborated,
                               const QList<Finding> &uncorroborated) {
        QString s;
        const auto rows = [&s](const QList<Finding> &list) {
            for (const Finding &f : list) {
                s += QStringLiteral("  • %1:%2  [%3]\n")
                         .arg(f.file)
                         .arg(f.line)
                         .arg(f.citingLanes.join(QStringLiteral(", ")));
                for (qsizetype i = 0; i < f.contexts.size(); ++i)
                    s += QStringLiteral("      %1: %2\n")
                             .arg(f.citingLanes.value(i), f.contexts.at(i));
            }
        };
        s += tr("Corroborated findings (≥2 lanes): %1\n").arg(corroborated.size());
        rows(corroborated);
        s += tr("\nUncorroborated (single-lane): %1\n").arg(uncorroborated.size());
        rows(uncorroborated);
        return s;
    }

    // ---- lane checklist (cold-eyes and indie-review) ----
    // Adds the "Lanes to review" label and checklist to `lay`.
    void addLaneChecklist(QVBoxLayout *lay, QWidget *panel);
    // Every lane the engine found, unchecked ones included; each lane's
    // title is its checklist label. Call from derivePartition().
    void setLaneCatalogue(QList<ReviewLane> lanes);
    QList<ReviewLane> selectedReviewLanes() const;
    void setLaneSelected(const QString &laneId, bool on);  // refreshes the lane tabs
    bool isLaneSelected(const QString &laneId) const;
    template <class Lane>
    static const Lane *laneNamed(const QList<Lane> &lanes, const QString &name) {
        for (const Lane &lane : lanes)
            if (lane.name == name) return &lane;
        return nullptr;
    }

private:
    // A round is running, being prepared, or its results are still being
    // applied (ANTS-5004, ANTS-7320).
    bool roundBusy() const { return m_roundInFlight || m_preparing || m_backgroundWork > 0; }
    void updateDispatchEnabled();
    // The Dispatch and Stop buttons' half of updateDispatchEnabled; the status
    // line is left alone.
    void refreshDispatchButton();
    void beginRound(const QList<LlmJob> &jobs);
    // Hands `job` to m_runner. `done` runs once: with the answer, or when the
    // request is stopped.
    void sendRequest(const LlmJob &job, std::function<void(const LlmResult &)> done);
    void finishRequest(quint64 number, const LlmResult &result);
    void abortClients();
    bool canStop() const {
        return !m_stopped && (m_roundInFlight || m_preparing || m_collecting || !m_requests.isEmpty());
    }
    void sayStopped(const QString &status);   // shown until the next round starts
    void clearStop();
    void showInLaneTab(const QString &laneId, const QString &text);
    void onJobFinished(const QString &id, const LlmResult &result);
    void onAllFinished();

    QString  m_projectCwd;
    Config  *m_config = nullptr;

    LlmDispatcher           *m_dispatcher = nullptr;
    LlmDispatcher::JobRunner m_runner;        // shared by batch + dispatchOne
    // ANTS-2111 — clients spawned by m_runner are parented to this dialog and
    // the dispatcher holds none (ANTS-5009), so cancelAll() can't abort them.
    // Track them here and abort in ~ReviewDialogBase before cancelAll so a
    // synchronous finished() from QNetworkReply::abort() can't re-enter a
    // half-destroyed dialog (the close-mid-review UAF).
    QList<QPointer<LlmClient>> m_activeClients;
    QList<ReviewLane>        m_lanes;
    QHash<QString, QString>  m_reports;       // accumulated, keyed by lane id
    QHash<QString, QString>  m_failedLanes;   // lane id → error, this round (ANTS-5003)
    QString                  m_failureStatus; // failure text last shown (ANTS-5003)
    QString                  m_plaintextStatus; // plain-http warning last shown (ANTS-5010)
    QStringList              m_roundLanes;    // lane ids this round sends, or would have
    QSet<QString>            m_answeredLanes; // of those, the ones answered or failed
    QHash<quint64, std::function<void(const LlmResult &)>> m_requests;   // out, by number
    quint64                  m_lastRequest = 0;
    bool                     m_stopped = false;       // until the next round
    QString                  m_stopStatus;
    bool                     m_roundInFlight = false;  // ANTS-5004
    bool                     m_preparing = false;      // ANTS-7320 — prepareDispatch not done
    bool                     m_collecting = false;     // the round ended, its results are being put together
    int                      m_backgroundWork = 0;
    QString                  m_lastFoldInError;
    FoldInMode               m_foldInMode = FoldInMode::PerFinding;
    QString                  m_narrative;
    QList<ReviewLane>        m_laneCatalogue;
    QSet<QString>            m_deselected;      // lane ids the user unchecked

    QLabel      *m_statusLabel = nullptr;
    QTabWidget  *m_laneTabs = nullptr;
    QPushButton *m_dispatchBtn = nullptr;
    QPushButton *m_stopBtn = nullptr;
    QPushButton *m_foldInBtn = nullptr;
    QVBoxLayout *m_contentLayout = nullptr;
    QWidget     *m_resultsHost = nullptr;
    QListWidget *m_laneList = nullptr;
};
