// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

#include "reviewdialogbase.h"

#include "config.h"
#include "dialogchrome.h"
#include "roadmapfoldin.h"
#include "workerthread.h"

#include <QDate>
#include <QEvent>
#include <QGroupBox>
#include <QLabel>
#include <QLayout>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTextEdit>
#include <QThread>
#include <QVBoxLayout>
#include <QWidget>

#include <memory>
#include <utility>

ReviewDialogBase::ReviewDialogBase(QString projectCwd, QWidget *parent,
                                   Config *config)
    : QDialog(parent), m_projectCwd(std::move(projectCwd)), m_config(config) {
    setMinimumSize(640, 480);
    resize(900, 880);

    // ANTS-1842 — the review-dialog family (cold-eyes / test-audit /
    // independent-review) shares one size key: they share a layout, so a
    // size the user likes for one is sensible for the others.
    auto chrome = DialogChrome::install(this, QString(),
                                        /*resizable=*/true,
                                        QStringLiteral("ReviewDialog"));
    QWidget *content = chrome.contentArea;

    // The content column stacks several tall/stretchy widgets (lane tabs,
    // the subclass results host, the fold-in panel). On a short window their
    // combined minimum heights overflow and the bottom widgets clip. Host the
    // whole column in a resizable scroll area: when the window is tall the
    // stretch fills it; when it's short a scrollbar appears instead of
    // clipping. Keeps every subclass (cold-eyes / test-audit /
    // indie-review) safe without per-subclass tuning.
    auto *outer = new QVBoxLayout(content);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea(content);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);

    auto *inner = new QWidget;
    scroll->setWidget(inner);
    m_contentLayout = new QVBoxLayout(inner);
    m_contentLayout->setContentsMargins(8, 8, 8, 8);
    m_contentLayout->setSpacing(6);

    m_statusLabel = new QLabel(this);
    // ANTS-2011 — D1: no hard-coded colour. A literal "gray" ignores the active
    // theme and doesn't update on a theme change; use the muted PlaceholderText
    // palette role (theme-derived, auto-updates) and keep only the size in the
    // stylesheet.
    m_statusLabel->setForegroundRole(QPalette::PlaceholderText);
    m_statusLabel->setStyleSheet(QStringLiteral("font-size: 11px;"));
    m_statusLabel->setWordWrap(true);
    m_contentLayout->addWidget(m_statusLabel);

    m_laneTabs = new QTabWidget(this);
    m_contentLayout->addWidget(m_laneTabs, 1);

    m_dispatchBtn = new QPushButton(tr("Dispatch to AI"), this);
    connect(m_dispatchBtn, &QPushButton::clicked, this,
            &ReviewDialogBase::startDispatch);
    m_contentLayout->addWidget(m_dispatchBtn);
    m_stopBtn = new QPushButton(tr("Stop"), this);
    m_stopBtn->setToolTip(tr("Send nothing more. The answers that have come are kept."));
    connect(m_stopBtn, &QPushButton::clicked, this, &ReviewDialogBase::stopRequests);
    m_contentLayout->addWidget(m_stopBtn);

    m_resultsHost = new QWidget(this);
    (void)new QVBoxLayout(m_resultsHost);
    m_contentLayout->addWidget(m_resultsHost, 1);

    m_foldInBtn = new QPushButton(tr("Fold into ROADMAP"), this);
    connect(m_foldInBtn, &QPushButton::clicked, this,
            [this]() {
                // ANTS-7320 — the round's results are not all applied yet;
                // ANTS-7340 — or the last fold-in is still writing.
                if (m_backgroundWork > 0) {
                    if (m_statusLabel)
                        m_statusLabel->setText(tr("Still working on the last step. Try again in a moment."));
                    return;
                }
                performFoldIn();
            });
    m_contentLayout->addWidget(m_foldInBtn);

    const int concurrency = m_config ? m_config->aiReviewConcurrency() : 2;
    m_dispatcher = new LlmDispatcher(concurrency, this);
    connect(m_dispatcher, &LlmDispatcher::jobFinished, this,
            &ReviewDialogBase::onJobFinished);
    connect(m_dispatcher, &LlmDispatcher::allFinished, this,
            &ReviewDialogBase::onAllFinished);

    // Default runner: one LlmClient per job, shared by batch dispatch and
    // dispatchOne so a test can swap both with one setJobRunner call.
    m_runner = [this](const LlmJob &job,
                      std::function<void(const LlmResult &)> done) {
        auto *client = new LlmClient(this);
        m_activeClients.append(client);   // ANTS-2111 — track for dtor abort
        connect(client, &LlmClient::finished, this,
                [this, client, done = std::move(done)](const LlmResult &r) {
                    m_activeClients.removeAll(client);
                    done(r);
                    client->deleteLater();
                });
        client->send(job.request);
    };
    // ANTS-5082 — the dispatcher is handed lane ids; each lane's brief is
    // composed here, when its job starts, so no more briefs are held than jobs
    // in flight (the 2 x 200 KiB budget of ANTS-1722 and ANTS-1258). m_lanes
    // cannot change mid-round (setLanes returns while m_roundInFlight).
    // setJobRunner swaps m_runner only, so this step stays in place.
    m_dispatcher->setRunner([this](const LlmJob &job,
                                   std::function<void(const LlmResult &)> done) {
        const ReviewLane *lane = nullptr;
        for (const ReviewLane &l : std::as_const(m_lanes)) {
            if (l.id == job.id) {
                lane = &l;
                break;
            }
        }
        if (!lane) {
            sendRequest(job, std::move(done));
            return;
        }
        // ANTS-5624 — a brief reads and hashes the lane's files, over a
        // second on a large lane, so it is built on a worker. A dialog closed
        // first discards the brief, and its job is never sent.
        runOffGuiThread([this, work = briefWork(*lane), job,
                         done = std::move(done)]() -> std::function<void()> {
            auto brief = std::make_shared<ComposedBrief>(work());
            return [this, job, brief, done]() {
                if (m_stopped) {
                    done(LlmResult{});
                    return;
                }
                if (brief->apply) brief->apply();
                if (!brief->failure.isEmpty()) {
                    LlmResult failed;
                    failed.error = brief->failure;
                    done(failed);
                    return;
                }
                LlmJob composed = job;
                composed.request = std::move(brief->request);
                sendRequest(composed, done);
            };
        });
    });

    updateDispatchEnabled();
}

ReviewDialogBase::~ReviewDialogBase() {
    // ANTS-2111 — abort our own in-flight clients FIRST. They are parented to
    // this dialog and the dispatcher holds none (ANTS-5009), so cancelAll()
    // below can't reach them; left alone, ~QDialog's child teardown calls
    // ~LlmClient → m_reply->abort(), which can emit finished() synchronously
    // and re-enter onJobFinished / a dispatchOne callback on a half-destroyed
    // dialog. Disconnect each from this before abort() (which itself nulls
    // m_reply to suppress finished — see LlmClient::abort) so no late
    // completion lambda fires, then drop the handles.
    abortClients();

    // Detach the dispatcher: cancelAll may emit allFinished, and by the time
    // the base dtor runs the derived vtable is gone — routing it to the
    // pure-virtual onAllReportsCollected would abort.
    if (m_dispatcher) {
        disconnect(m_dispatcher, nullptr, this, nullptr);
        m_dispatcher->cancelAll();
    }
}

void ReviewDialogBase::abortClients() {
    const auto clients = std::exchange(m_activeClients, {});
    for (const QPointer<LlmClient> &c : clients) {
        if (c) {
            disconnect(c, nullptr, this, nullptr);
            c->abort();
            c->deleteLater();
        }
    }
}

void ReviewDialogBase::sendRequest(const LlmJob &job, std::function<void(const LlmResult &)> done) {
    const quint64 number = ++m_lastRequest;
    m_requests.insert(number, std::move(done));
    refreshDispatchButton();
    m_runner(job, [this, number](const LlmResult &r) { finishRequest(number, r); });
}

void ReviewDialogBase::finishRequest(quint64 number, const LlmResult &result) {
    const auto done = m_requests.take(number);
    if (!done) return;   // stopped, and answered after all
    refreshDispatchButton();
    done(result);
}

void ReviewDialogBase::stopRequests() {
    if (!canStop()) return;
    m_stopped = true;
    refreshDispatchButton();
    if (m_roundInFlight || m_preparing) {
        sayStopped(tr("Stopping the review…"));
    } else {
        QString said = tr("Stopped before a new summary was written.");
        if (!m_failedLanes.isEmpty()) said += QLatin1Char('\n') + m_failureStatus;
        sayStopped(said);
    }
    abortClients();
    m_dispatcher->cancelAll();
    // The dispatcher waits for these. A brief still being built answers for
    // its own lane when it is ready.
    const QList<quint64> out = m_requests.keys();
    for (const quint64 number : out) finishRequest(number, LlmResult{});
}

void ReviewDialogBase::sayStopped(const QString &status) {
    m_stopStatus = status;
    if (m_statusLabel) m_statusLabel->setText(status);
}

void ReviewDialogBase::clearStop() {
    m_stopped = false;
    if (m_statusLabel && !m_stopStatus.isEmpty() && m_statusLabel->text() == m_stopStatus) m_statusLabel->clear();
    m_stopStatus.clear();
}

bool ReviewDialogBase::endpointDispatchable(const QString &endpoint) {
    return !endpoint.isEmpty() && LlmClient::isEndpointAllowed(endpoint);
}

LlmRequest ReviewDialogBase::aiRequest() const {
    LlmRequest req;
    if (m_config) {
        req.endpoint = m_config->aiEndpoint();
        req.apiKey   = m_config->aiApiKey();
        req.model    = m_config->aiModel();
    }
    req.maxTokens = 2048;
    return req;
}

LlmRequest ReviewDialogBase::composeBrief(const ReviewLane &lane) {
    ComposedBrief brief = briefWork(lane)();
    if (brief.apply) brief.apply();
    return brief.request;
}

void ReviewDialogBase::runOffGuiThread(
    std::function<std::function<void()>()> work) {
    // The thread deletes itself. The step's connection is bound to this
    // dialog, so a dialog closed first drops it.
    auto step = std::make_shared<std::function<void()>>();
    QThread *worker = QThread::create(
        [work = std::move(work), step]() { *step = work(); });
    ++m_backgroundWork;
    refreshDispatchButton();
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &QThread::finished, this, [this, step]() {
        --m_backgroundWork;
        if (*step) (*step)();
        if (m_backgroundWork == 0) m_collecting = false;
        refreshDispatchButton();
    }, Qt::QueuedConnection);
    startWaitedForAtQuit(worker);
}

void ReviewDialogBase::setJobRunner(LlmDispatcher::JobRunner runner) {
    m_runner = std::move(runner);
}

void ReviewDialogBase::refreshDispatchButton() {
    const bool ok = m_config && endpointDispatchable(m_config->aiEndpoint());
    // ANTS-5004 — a second click mid-round wiped the reports and paid again.
    if (m_dispatchBtn) m_dispatchBtn->setEnabled(ok && !roundBusy());
    if (m_stopBtn) m_stopBtn->setEnabled(canStop());
}

void ReviewDialogBase::updateDispatchEnabled() {
    const bool ok = m_config && endpointDispatchable(m_config->aiEndpoint());
    refreshDispatchButton();
    if (m_statusLabel) {
        const QString disabledMsg =
            tr("Dispatch disabled — set ai_endpoint (http/https) in "
               "config.json to enable AI review.");
        if (!ok) {
            m_statusLabel->setText(disabledMsg);
        } else if (m_statusLabel->text() == disabledMsg) {
            // ANTS-1843 — endpoint fixed since we last disabled; drop the
            // stale hint (but leave any other status message alone).
            m_statusLabel->setText(m_stopStatus);
        }
    }
}

void ReviewDialogBase::changeEvent(QEvent *e) {
    QDialog::changeEvent(e);
    // ANTS-1843 — the dialog is modeless; the user can edit ai_endpoint in
    // config.json while it's open. MainWindow reloads Config in place, so
    // re-reading on re-activation surfaces the new value and re-enables
    // Dispatch without a reopen.
    if (e->type() == QEvent::ActivationChange && isActiveWindow())
        updateDispatchEnabled();
}

void ReviewDialogBase::setResultsWidget(QWidget *w) {
    if (!m_resultsHost) return;
    auto *lay = m_resultsHost->layout();
    if (!lay) return;
    while (QLayoutItem *it = lay->takeAt(0)) {
        if (QWidget *old = it->widget()) old->deleteLater();
        delete it;
    }
    if (w) {
        w->setParent(m_resultsHost);
        lay->addWidget(w);
    }
}

void ReviewDialogBase::runPartition() {
    setLanes(derivePartition());
}

void ReviewDialogBase::setLanes(const QList<ReviewLane> &lanes) {
    // ANTS-5082 — a round in flight owns m_lanes and m_reports; replacing
    // them mid-round loses what the round is about to report.
    if (m_roundInFlight) {
        if (m_statusLabel) m_statusLabel->setText(tr("A review round is still running."));
        return;
    }
    // ANTS-1843 — preserve already-collected reports for lanes that survive
    // a re-partition or lane-checkbox toggle; only drop reports whose lane
    // is gone. Previously this cleared EVERY report on any toggle, throwing
    // away AI output for lanes the user kept selected.
    QHash<QString, QString> preserved;
    for (const ReviewLane &lane : lanes) {
        const auto it = m_reports.constFind(lane.id);
        if (it != m_reports.constEnd()) preserved.insert(lane.id, it.value());
    }
    m_lanes = lanes;
    m_reports = preserved;
    if (m_laneTabs) {
        // ANTS-2011 — QTabWidget::clear() detaches the pages from the tab bar
        // but leaves them parented to the widget, so every re-partition leaked
        // the old QTextEdit pages. Delete them explicitly.
        while (m_laneTabs->count() > 0) {
            QWidget *page = m_laneTabs->widget(0);
            m_laneTabs->removeTab(0);
            delete page;
        }
        for (const ReviewLane &lane : std::as_const(m_lanes)) {
            auto *view = new QTextEdit(m_laneTabs);
            view->setReadOnly(true);
            // Show the surviving report if we kept one; else the lane summary.
            const auto rep = m_reports.constFind(lane.id);
            view->setPlainText(rep != m_reports.constEnd() ? rep.value()
                                                           : lane.summary);
            m_laneTabs->addTab(view, lane.title.isEmpty() ? lane.id : lane.title);
        }
    }
    // ANTS-2011 — a fresh partition is a new set of findings to fold in, so
    // re-enable the button that insertFoldInBlock disables after a fold-in.
    if (m_foldInBtn) m_foldInBtn->setEnabled(true);
}

void ReviewDialogBase::startDispatch() {
    if (!m_config || !endpointDispatchable(m_config->aiEndpoint())) {
        updateDispatchEnabled();
        return;
    }
    // ANTS-1843 — refresh the partition ONCE here, so each lane's brief,
    // composed when its job starts, reads one consistent snapshot. A lazy
    // re-partition after a job is enqueued would diverge the token and
    // lanes from it.
    // ANTS-7320 — the button stays off until the preparation finishes.
    m_preparing = true;
    clearStop();
    updateDispatchEnabled();
    prepareDispatch([this]() {
        m_preparing = false;
        updateDispatchEnabled();
        if (m_stopped) {
            sayStopped(tr("Stopped before anything was sent."));
            return;
        }
        // ANTS-5006 — no lanes, no round. An empty batch used to "finish" at
        // once and report an empty review.
        if (m_lanes.isEmpty()) {
            if (m_statusLabel) m_statusLabel->setText(tr("No lanes to dispatch."));
            return;
        }
        m_reports.clear();
        QList<LlmJob> jobs;
        jobs.reserve(m_lanes.size());
        for (const ReviewLane &lane : std::as_const(m_lanes))
            jobs << LlmJob{ lane.id, LlmRequest{} };   // composed when the job starts
        beginRound(jobs);
        m_dispatcher->enqueue(jobs);
    });
}

void ReviewDialogBase::redispatch(const QStringList &laneIds) {
    // ANTS-5082 — beginRound() clears the round's failures, so a Re-review
    // click mid-round made its failed lanes read as clean (ANTS-5003).
    if (roundBusy()) {
        if (m_statusLabel) m_statusLabel->setText(tr("A review round is still running."));
        return;
    }
    QList<LlmJob> jobs;
    for (const ReviewLane &lane : std::as_const(m_lanes)) {
        if (laneIds.contains(lane.id))
            jobs << LlmJob{ lane.id, LlmRequest{} };   // composed when the job starts
    }
    if (jobs.isEmpty()) return;
    clearStop();
    beginRound(jobs);
    m_dispatcher->enqueue(jobs);
}

void ReviewDialogBase::beginRound(const QList<LlmJob> &jobs) {
    m_failedLanes.clear();
    m_answeredLanes.clear();
    m_roundLanes.clear();
    for (const LlmJob &job : jobs) m_roundLanes << job.id;
    m_roundInFlight = true;
    updateDispatchEnabled();
    // ANTS-5010 — warn that a keyless plain-http round goes out unencrypted.
    // Config is reloaded in place while the dialog is open, so an earlier
    // round's warning is cleared once it no longer applies.
    if (m_statusLabel && m_config) {
        const QString warning = LlmClient::plaintextPromptWarning(
            m_config->aiEndpoint(), m_config->aiApiKey());
        if (!warning.isEmpty())
            m_statusLabel->setText(warning);
        else if (!m_plaintextStatus.isEmpty()
                 && m_statusLabel->text() == m_plaintextStatus)
            m_statusLabel->clear();
        m_plaintextStatus = warning;
    }
}

void ReviewDialogBase::dispatchOne(const LlmJob &job,
                                   std::function<void(const LlmResult &)> cb) {
    // Bypasses the dispatcher so it does NOT re-enter onAllReportsCollected
    // (e.g. test-audit's single synthesis follow-up).
    if (m_stopped)
        cb(LlmResult{});
    else
        sendRequest(job, std::move(cb));
}

void ReviewDialogBase::onJobFinished(const QString &id, const LlmResult &result) {
    // ANTS-5003 — a failed request is not an empty report, which every
    // subclass reads as a clean lane. Keep it out of m_reports, drop any
    // earlier report for the lane, and show the error in its tab.
    m_answeredLanes.insert(id);
    QString shown = result.text;
    if (result.ok) {
        m_reports.insert(id, result.text);
    } else {
        const QString err = result.error.isEmpty() ? tr("no error message")
                                                   : result.error;
        m_reports.remove(id);
        m_failedLanes.insert(id, err);
        shown = tr("[AI request failed] %1").arg(err);
    }
    showInLaneTab(id, shown);
}

void ReviewDialogBase::showInLaneTab(const QString &laneId, const QString &text) {
    if (!m_laneTabs) return;
    for (int i = 0; i < m_lanes.size(); ++i) {
        if (m_lanes[i].id != laneId) continue;
        if (auto *view = qobject_cast<QTextEdit *>(m_laneTabs->widget(i))) view->setPlainText(text);
        break;
    }
}

void ReviewDialogBase::onAllFinished() {
    m_roundInFlight = false;   // ANTS-5004
    updateDispatchEnabled();
    // ANTS-5003 — name this round's failed lanes, or their missing reports
    // read as a clean review. Clear an earlier failure message on success.
    if (m_statusLabel) {
        if (!m_failedLanes.isEmpty()) {
            QStringList parts;
            for (auto it = m_failedLanes.constBegin(); it != m_failedLanes.constEnd(); ++it)
                parts << QStringLiteral("%1 (%2)").arg(it.key(), it.value());
            parts.sort();
            m_failureStatus =
                tr("AI request failed for %1 — those lanes are missing from the "
                   "results.").arg(parts.join(QStringLiteral(", ")));
            m_statusLabel->setText(m_failureStatus);
        } else if (!m_failureStatus.isEmpty()
                   && m_statusLabel->text() == m_failureStatus) {
            m_statusLabel->clear();
            m_failureStatus.clear();
        }
    }
    if (m_stopped) {
        // ANTS-7014 — a lane without an answer must not read as a clean one.
        // A re-review leaves the earlier answers.
        bool leftOut = false;
        for (const QString &id : std::as_const(m_roundLanes)) {
            if (m_answeredLanes.contains(id) || laneHasReport(id)) continue;
            leftOut = true;
            showInLaneTab(id, tr("[Stopped before this lane was reviewed]"));
        }
        QString said = tr("Stopped with %1 of %2 lanes answered.")
                           .arg(m_answeredLanes.size() - m_failedLanes.size())
                           .arg(m_roundLanes.size());
        said += QLatin1Char(' ')
                + (leftOut ? tr("The results leave out the rest.") : tr("The rest keep their earlier answers."));
        if (!m_failedLanes.isEmpty()) said += QLatin1Char('\n') + m_failureStatus;
        sayStopped(said);
    }
    m_collecting = true;
    onAllReportsCollected(m_reports);
    if (m_backgroundWork == 0) m_collecting = false;
    refreshDispatchButton();
}

QList<int> ReviewDialogBase::allocateFoldInIds(const QString &cwd, int n,
                                               QString *reason) {
    // ANTS-5102 — ~1 s lock wait, then say so.
    bool busy = false;
    QList<int> ids = RoadmapFoldIn::allocateIds(
        cwd, n, RoadmapFoldIn::LockWait::Interactive, &busy);
    if (!ids.isEmpty()) return ids;
    if (busy) {
        *reason = tr("Roadmap busy — another fold-in is writing "
                     "it. Try again.");
        return {};
    }

    // Surface a state-specific reason; write nothing.
    const auto insp = RoadmapFoldIn::inspectCounter(cwd, n);
    switch (insp.state) {
        case RoadmapFoldIn::CounterState::IdsExhausted:
            *reason = tr("No ids left: the next would pass 2147483647, the "
                         "largest id a fold-in can write.");
            break;
        case RoadmapFoldIn::CounterState::StoreUnreadable:
            *reason = tr("The roadmap store could not be read — could not "
                         "allocate IDs.");
            break;
        case RoadmapFoldIn::CounterState::Corrupt:
            *reason = tr("ROADMAP counter is corrupt (\"%1…\") — fix "
                         ".roadmap-counter before folding in.")
                          .arg(insp.preview);
            break;
        case RoadmapFoldIn::CounterState::PermissionDenied:
            *reason = tr("ROADMAP counter unreadable (permission denied).");
            break;
        case RoadmapFoldIn::CounterState::PathRefused:
            *reason = tr("ROADMAP counter path refused (outside project root).");
            break;
        case RoadmapFoldIn::CounterState::EmptyOrAbsent:
            *reason = tr("ROADMAP counter missing — could not allocate IDs.");
            break;
        case RoadmapFoldIn::CounterState::Ok:
            // Not busy (handled above), so the counter could not be locked
            // or rewritten: an unwritable folder, a full disk.
            *reason = tr("ROADMAP counter could not be locked or written — "
                         "could not allocate IDs.");
            break;
    }
    return {};
}

ReviewDialogBase::FoldInOutcome ReviewDialogBase::insertFoldInBlock(
        const QString &cwd, const QString &heading, const QString &block) {
    bool busy = false;
    if (RoadmapFoldIn::insertBlock(cwd, heading, block,
                                   RoadmapFoldIn::LockWait::Interactive, &busy))
        return {true, {}, {}};
    // ANTS-1990 — a failed write (heading not found verbatim, disk full, lock
    // contention) must not silently look like success.
    return {false, {},
            busy ? tr("Roadmap busy — another fold-in is writing it. "
                      "Try again.")
                 : tr("Could not write the fold-in block to ROADMAP.md.\n"
                      "Check that the release heading exists verbatim:\n  %1")
                       .arg(heading)};
}

void ReviewDialogBase::runFoldIn(std::function<FoldInOutcome()> work,
                                 bool disableAfterSuccess) {
    runOffGuiThread([work = std::move(work), this, disableAfterSuccess]()
                        -> std::function<void()> {
        const FoldInOutcome outcome = work();
        return [this, outcome, disableAfterSuccess]() {
            m_lastFoldInError = outcome.status;
            if (!outcome.status.isEmpty() && m_statusLabel)
                m_statusLabel->setText(outcome.status);
            if (!outcome.warning.isEmpty())
                QMessageBox::warning(this, tr("Fold into ROADMAP"), outcome.warning);
            // ANTS-2011 — disable after a successful fold-in so a double-click
            // can't insert the same block twice (wasting roadmap IDs). Re-enabled
            // when a fresh partition renders (see the lane-tab rebuild).
            if (outcome.ok && disableAfterSuccess && m_foldInBtn)
                m_foldInBtn->setEnabled(false);
            emit foldInFinished(outcome.ok);
        };
    });
}

void ReviewDialogBase::addFoldInModeBox(QVBoxLayout *lay, QWidget *panel,
                                        FoldInMode defaultMode,
                                        const QString &narrativeLabel) {
    auto *foldBox = new QGroupBox(tr("Fold-in mode"), panel);
    auto *foldLay = new QVBoxLayout(foldBox);
    // Created in display order, so the focus chain follows it.
    const bool narrativeFirst = defaultMode == FoldInMode::Narrative;
    QRadioButton *narrativeRadio =
        narrativeFirst ? new QRadioButton(narrativeLabel, foldBox) : nullptr;
    auto *perFindingRadio =
        new QRadioButton(tr("Per-finding (allocate ROADMAP IDs)"), foldBox);
    if (!narrativeRadio) narrativeRadio = new QRadioButton(narrativeLabel, foldBox);
    (narrativeFirst ? narrativeRadio : perFindingRadio)->setChecked(true);
    m_foldInMode = defaultMode;
    connect(perFindingRadio, &QRadioButton::toggled, this, [this](bool on) {
        setFoldInMode(on ? FoldInMode::PerFinding : FoldInMode::Narrative);
    });
    foldLay->addWidget(narrativeFirst ? narrativeRadio : perFindingRadio);
    foldLay->addWidget(narrativeFirst ? perFindingRadio : narrativeRadio);
    auto *narrativeEdit = new QPlainTextEdit(foldBox);
    narrativeEdit->setPlaceholderText(
        tr("Narrative fold-in text (Closed-inline / Deferred / "
           "False-positives)…"));
    connect(narrativeEdit, &QPlainTextEdit::textChanged, this,
            [this, narrativeEdit]() {
                setNarrativeText(narrativeEdit->toPlainText());
            });
    // Shown only in Narrative mode, so the box reserves no dead space.
    narrativeEdit->setVisible(narrativeRadio->isChecked());
    connect(narrativeRadio, &QRadioButton::toggled, narrativeEdit,
            &QWidget::setVisible);
    foldLay->addWidget(narrativeEdit);
    lay->addWidget(foldBox);
}

void ReviewDialogBase::addReReviewButton(QVBoxLayout *lay, QWidget *panel) {
    auto *btn = new QPushButton(tr("Re-review lanes with findings"), panel);
    connect(btn, &QPushButton::clicked, this, [this]() {
        const QStringList lanes = lanesToReReview();
        if (lanes.isEmpty()) {
            if (m_statusLabel)
                m_statusLabel->setText(tr("No findings to re-review."));
            return;
        }
        prepareReReview(lanes);
        redispatch(lanes);
    });
    lay->addWidget(btn);
}

void ReviewDialogBase::foldInNarrative(QString blockHeading) {
    const QString body = m_narrative.trimmed();
    blockHeading += body.isEmpty() ? QStringLiteral("- (no narrative provided)") : body;
    if (!blockHeading.endsWith(QChar('\n'))) blockHeading += QChar('\n');
    runFoldIn([cwd = m_projectCwd, blockHeading]() {
        return insertFoldInBlock(cwd, RoadmapFoldIn::findActiveReleaseHeading(cwd),
                                 blockHeading);
    });
}

QPlainTextEdit *ReviewDialogBase::addResultsView(QVBoxLayout *lay, QWidget *panel) {
    auto *view = new QPlainTextEdit(panel);
    view->setReadOnly(true);
    view->setPlaceholderText(tr("Corroborated findings appear here after dispatch."));
    lay->addWidget(view, 1);
    return view;
}

void ReviewDialogBase::foldInFindings(
        int count, const std::function<QString(const QString &)> &narrativeHeading,
        const std::function<QString(const QList<int> &, const QString &)> &block) {
    const QString date = QDate::currentDate().toString(Qt::ISODate);
    if (foldInMode() == FoldInMode::Narrative) {
        foldInNarrative(narrativeHeading(date));
        return;
    }
    if (count == 0) {
        if (statusLabel()) statusLabel()->setText(tr("No corroborated findings to fold in."));
        return;
    }
    runFoldIn([cwd = m_projectCwd, count, date, block]() -> FoldInOutcome {
        const QString heading = RoadmapFoldIn::findActiveReleaseHeading(cwd);
        QString reason;
        const QList<int> ids = allocateFoldInIds(cwd, count, &reason);
        if (ids.isEmpty()) return {false, reason, {}};
        return insertFoldInBlock(cwd, heading, block(ids, date));
    });
}

void ReviewDialogBase::addLaneChecklist(QVBoxLayout *lay, QWidget *panel) {
    lay->addWidget(new QLabel(tr("Lanes to review (uncheck to skip):"), panel));
    m_laneList = new QListWidget(panel);
    connect(m_laneList, &QListWidget::itemChanged, this,
            [this](QListWidgetItem *item) {
                if (!item) return;
                setLaneSelected(item->data(Qt::UserRole).toString(),
                                item->checkState() == Qt::Checked);
            });
    lay->addWidget(m_laneList, 1);
}

void ReviewDialogBase::setLaneCatalogue(QList<ReviewLane> lanes) {
    m_laneCatalogue = std::move(lanes);
    if (!m_laneList) return;
    QSignalBlocker block(m_laneList);   // don't fire itemChanged during rebuild
    m_laneList->clear();
    for (const ReviewLane &lane : std::as_const(m_laneCatalogue)) {
        auto *item = new QListWidgetItem(lane.title, m_laneList);
        item->setData(Qt::UserRole, lane.id);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(m_deselected.contains(lane.id) ? Qt::Unchecked
                                                           : Qt::Checked);
    }
}

QList<ReviewLane> ReviewDialogBase::selectedReviewLanes() const {
    QList<ReviewLane> out;
    for (const ReviewLane &lane : m_laneCatalogue)
        if (!m_deselected.contains(lane.id)) out << lane;
    return out;
}

void ReviewDialogBase::setLaneSelected(const QString &laneId, bool on) {
    if (on) m_deselected.remove(laneId);
    else    m_deselected.insert(laneId);
    setLanes(selectedReviewLanes());   // refresh base lane tabs
}

bool ReviewDialogBase::isLaneSelected(const QString &laneId) const {
    return !m_deselected.contains(laneId);
}
