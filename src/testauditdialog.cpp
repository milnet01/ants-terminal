// Copyright (c) 2026 Anthony Schemel
// SPDX-License-Identifier: GPL-3.0-or-later

#include "testauditdialog.h"

#include "auditcachedir.h"
#include "briefdispatch.h"
#include "config.h"
#include "secureio.h"
#include "sessionmemoryengine.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>

namespace {

// One review lane per chunk: the chunk id names it, its paths are the brief.
ReviewLane laneFor(const TestAuditEngine::Chunk &c) {
    return ReviewLane{ c.id, c.id, c.paths.join(QChar('\n')) };
}

QString testAuditSystemPrompt(const QStringList &dims) {
    return QStringLiteral(
               "You are a test-suite auditor. Review the inlined test files "
               "(verbatim — you have no Read tool) across these dimensions: "
               "%1. Report each issue on its own line as "
               "`- [SEV] file:line — description` (SEV ∈ "
               "CRITICAL/HIGH/MED/LOW), grouped under `## <Dimension>` "
               "section headers so a histogram parser can read them. Do not "
               "invent file:line citations.")
        .arg(dims.join(QStringLiteral(", ")));
}

QString jsonArrayBlock(const QString &title, const QJsonArray &arr) {
    if (arr.isEmpty()) return {};
    QString s = QStringLiteral("\n## ") + title + QStringLiteral("\n\n");
    for (const QJsonValue &v : arr) {
        s += QStringLiteral("- ")
             + QString::fromUtf8(QJsonDocument(v.toObject()).toJson(
                   QJsonDocument::Compact))
             + QChar('\n');
    }
    return s;
}

// ANTS-1836 — atomic, owner-only report write. The verbatim model reports may
// quote source the user keeps private, so the temp file is 0600 before a byte
// lands, and one that cannot be made so writes nothing (ANTS-5151). Returns
// false on any failure so the caller can tell.
bool writeReport(const QString &path, const QString &body) {
    return writeFileAtomicOwnerOnly(path, path + QLatin1String(".tmp"),
                                    body.toUtf8(), "test audit report",
                                    TempPerms::Refuse);
}

}  // namespace

TestAuditDialog::TestAuditDialog(QString projectCwd, QWidget *parent,
                                Config *config)
    : ReviewDialogBase(std::move(projectCwd), parent, config) {
    setWindowTitle(tr("Test-suite Audit"));
    buildControls();
    runPartition();   // derivePartition() → setLanes()
}

void TestAuditDialog::buildControls() {
    auto *panel = new QWidget(this);
    auto *lay = new QVBoxLayout(panel);
    lay->setContentsMargins(0, 0, 0, 0);

    lay->addWidget(new QLabel(tr("Dimensions (CSV; empty = auto):"), panel));
    m_dimsEdit = new QLineEdit(panel);
    m_dimsEdit->setPlaceholderText(tr("flakiness,determinism,isolation,…"));
    connect(m_dimsEdit, &QLineEdit::editingFinished, this, [this]() {
        if (m_dimsEdit) setDimensionsCsv(m_dimsEdit->text().trimmed());
    });
    lay->addWidget(m_dimsEdit);

    m_resultsView = new QPlainTextEdit(panel);
    m_resultsView->setReadOnly(true);
    m_resultsView->setPlaceholderText(
        tr("Synthesis summary appears here after dispatch."));
    lay->addWidget(m_resultsView, 1);

    addFoldInModeBox(lay, panel, FoldInMode::Narrative,
                     tr("Narrative (prose, no IDs)"));

    setResultsWidget(panel);
}

QString TestAuditDialog::reportsRelDir() const {
    return QLatin1String(AuditCacheDir::kName) + QStringLiteral("/test_audit_")
         + m_token;
}

void TestAuditDialog::setDimensionsCsv(const QString &csv) {
    m_dimensionsCsv = csv.isEmpty() ? QString()
                                    : QStringLiteral("csv:") + csv;
    runPartition();
}

TestAuditEngine::PartitionRequest
TestAuditDialog::partitionRequest(bool withPrePass) const {
    TestAuditEngine::PartitionRequest preq;
    preq.prePass = withPrePass;
    preq.callerCwd  = projectCwd();
    preq.scope      = QStringLiteral("auto");
    preq.dimensions = m_dimensionsCsv.isEmpty() ? QStringLiteral("auto")
                                                : m_dimensionsCsv;
    return preq;
}

void TestAuditDialog::applyPartition(const TestAuditEngine::PartitionResult &pr) {
    if (!pr.ok) {
        if (statusLabel())
            statusLabel()->setText(tr("Partition failed: %1").arg(pr.error));
        m_chunks.clear();
        m_token.clear();
        m_dimensionsActive.clear();
        m_framework.clear();
        rebuildPanel();
        return;
    }
    m_token            = pr.partitionToken;
    m_chunks           = pr.chunks;
    m_dimensionsActive = pr.dimensionsActive;
    m_framework        = pr.framework;
    dropReportsForChangedChunks();
    if (statusLabel())
        statusLabel()->setText(tr("Framework: %1 · %2 chunks · %3 dimensions")
                                   .arg(m_framework)
                                   .arg(m_chunks.size())
                                   .arg(m_dimensionsActive.size()));
    rebuildPanel();
}

void TestAuditDialog::dropReportsForChangedChunks() {
    // ANTS-5102 — a token change alone cannot tell a same-tree cache expiry
    // (INV-6: keep the reports) from a changed tree, where a positional chunk
    // id now names other files and folding its report in would file findings
    // about files the chunk no longer covers (ANTS-1722 § 4). Compare the
    // files each report was written against with the chunk's files now.
    QHash<QString, QStringList> current;
    for (const TestAuditEngine::Chunk &c : std::as_const(m_chunks))
        current.insert(c.id, c.paths);
    for (auto it = m_collectedReports.begin(); it != m_collectedReports.end();) {
        const auto now = current.constFind(it.key());
        if (now == current.cend()
            || *now != m_collectedChunkPaths.value(it.key())) {
            m_collectedChunkPaths.remove(it.key());
            it = m_collectedReports.erase(it);
        } else {
            ++it;
        }
    }
}

QList<ReviewLane> TestAuditDialog::derivePartition() {
    // ANTS-5126 — the panel refresh runs on the GUI thread, on dialog open
    // and on every editingFinished. It needs the chunk set and the token,
    // not the pre-pass findings, which is where partition's cost is.
    applyPartition(TestAuditEngine::partition(partitionRequest(/*withPrePass=*/false)));
    QList<ReviewLane> out;
    out.reserve(m_chunks.size());
    for (const TestAuditEngine::Chunk &c : std::as_const(m_chunks))
        out << laneFor(c);
    return out;
}

void TestAuditDialog::prepareDispatch(const std::function<void()> &proceed) {
    // ANTS-1843 — reload the resume state and refresh the partition once, so
    // m_token and m_chunks are one snapshot before the dispatch loop enqueues.
    // briefFor() keeps its own stale_partition recovery for direct callers
    // (INV-6). ANTS-2114 — the resume read waits until dispatch time, because
    // the session-mem dir is set after construction.
    loadResume();
    // ANTS-7320 — with its grep pre-pass the partition takes most of a second
    // on a large project, so it runs on a worker.
    runOffGuiThread([this, preq = partitionRequest(true),
                     proceed]() -> std::function<void()> {
        auto pr = TestAuditEngine::partition(preq);
        return [this, pr = std::move(pr), dims = preq.dimensions, proceed]() {
            // The dimensions were edited while this partition ran: it is for
            // the old ones, so partition again.
            if (dims != partitionRequest(true).dimensions) {
                prepareDispatch(proceed);
                return;
            }
            applyPartition(pr);   // refresh m_token + m_chunks
            setChunkLanes();
            proceed();
        };
    });
}

void TestAuditDialog::setChunkLanes() {
    // When the persisted collection belongs to THIS partition (token match),
    // enqueue only the chunks not yet reviewed, so a reopened mid-audit
    // dialog doesn't re-spend AI tokens on chunks whose verbatim reports
    // already sit on disk under the same token dir. The engine synthesis still reads every report file in
    // reportsRelDir() (old + new), so the summary stays complete. A changed
    // test tree re-hashes to a new token → the stale collection is ignored.
    const bool resuming =
        m_persistedToken == m_token && !m_persistedCollected.isEmpty();
    const QStringList wanted = resuming ? unreviewedChunkIds() : QStringList();
    QList<ReviewLane> lanes;
    lanes.reserve(m_chunks.size());
    for (const TestAuditEngine::Chunk &c : std::as_const(m_chunks))
        if (!resuming || wanted.contains(c.id))
            lanes << laneFor(c);
    // A resume that would skip EVERY chunk (the prior run finished) leaves
    // nothing to dispatch — fall back to a full re-audit rather than stranding
    // the dialog with an empty job set.
    const bool startOver = lanes.isEmpty();
    if (startOver)
        for (const TestAuditEngine::Chunk &c : std::as_const(m_chunks))
            lanes << laneFor(c);
    setLanes(lanes);

    if (resuming && statusLabel())
        statusLabel()->setText(
            statusLabel()->text()
            + tr(" · resuming: %1 of %2 chunk(s) already reviewed")
                  .arg(m_persistedCollected.size())
                  .arg(m_chunks.size()));
    if (resuming && startOver) {
        // A new collection, so a stop halfway can be resumed (ANTS-7014). The
        // reports themselves stay on disk.
        m_collectedReports.clear();
        m_persistedCollected.clear();
    }
}

TestAuditDialog::RecoveredBrief TestAuditDialog::briefWithRecovery(
    TestAuditEngine::BriefRequest br,
    const TestAuditEngine::PartitionRequest &preq,
    SharedRepartition *shared) {
    // Spec ANTS-1722 calls this code "stale_token"; the engine returns
    // "stale_partition", an in-process cache miss.
    const auto stale = [](const TestAuditEngine::BriefResult &b) {
        return !b.ok && b.code == QStringLiteral("stale_partition");
    };
    RecoveredBrief out;
    out.brief = TestAuditEngine::brief(br);
    if (!stale(out.brief)) return out;

    QMutexLocker lock(shared ? &shared->mutex : nullptr);
    if (shared && !shared->token.isEmpty()
        && shared->token != br.partitionToken) {
        br.partitionToken = shared->token;
        out.brief = TestAuditEngine::brief(br);
        if (!stale(out.brief)) return out;
    }
    // Re-run partition for a fresh token (deterministic qHash → same token
    // for the same file set), then retry once. A failed partition leaves no
    // token, as applyPartition does.
    out.repartition = TestAuditEngine::partition(preq);
    br.partitionToken = out.repartition->ok
                            ? out.repartition->partitionToken : QString();
    if (shared) shared->token = br.partitionToken;
    out.brief = TestAuditEngine::brief(br);
    return out;
}

TestAuditEngine::BriefResult TestAuditDialog::briefFor(const QString &chunkId) {
    TestAuditEngine::BriefRequest br;
    br.callerCwd      = projectCwd();
    br.chunkId        = chunkId;
    br.partitionToken = m_token;
    RecoveredBrief r = briefWithRecovery(br, partitionRequest(true));
    if (r.repartition) applyPartition(*r.repartition);
    return r.brief;
}

QString TestAuditDialog::assembleCappedPrompt(
    const QString &root, const QStringList &dimensionsActive,
    const TestAuditEngine::BriefResult &b) {
    QString fixed;
    fixed += QStringLiteral("# Test-audit chunk review — ") + b.chunkId
             + QStringLiteral("\n\n## Dimensions to audit (all active)\n\n");
    for (const QString &d : dimensionsActive)
        fixed += QStringLiteral("- ") + d + QChar('\n');
    fixed += QStringLiteral("\n## Framework context\n\n")
             + QString::fromUtf8(
                   QJsonDocument(b.frameworkContext).toJson(QJsonDocument::Compact))
             + QChar('\n');
    fixed += jsonArrayBlock(tr("Prior false positives (do not re-raise)"),
                            b.priorFalsePositives);

    const QString prePass =
        jsonArrayBlock(tr("Pre-pass grep hits (prioritisation only)"),
                       b.prePassFindings);
    // TestAuditEngine returns absolute chunk paths; BriefDispatch.inlineBodies
    // tolerates absolute-under-root paths directly and relativises the fence
    // header itself (ANTS-1731), so no prefix-stripping is needed here.
    const QString bulk =
        QStringLiteral("\n## Test files (verbatim)\n\n")
        + BriefDispatch::inlineBodies(root, b.sourcePaths, kPerFileCapBytes);

    const qint64 fixedBytes = fixed.toUtf8().size();
    const qint64 bulkBytes  = bulk.toUtf8().size();
    if (fixedBytes + static_cast<qint64>(prePass.toUtf8().size()) + bulkBytes
        <= kPromptCapBytes)
        return fixed + prePass + bulk;

    // Over budget: pre-pass context is the lowest priority — drop it first.
    const QString dropMarker = QStringLiteral(
        "\n[brief truncated — pre-pass context omitted to fit the %1 KiB "
        "budget]\n").arg(kPromptCapBytes / 1024);
    if (fixedBytes + static_cast<qint64>(dropMarker.toUtf8().size()) + bulkBytes
        <= kPromptCapBytes)
        return fixed + dropMarker + bulk;

    // Still over: the test bodies alone exceed the cap — clip them.
    const QString hardMarker = QStringLiteral(
        "\n[brief truncated — test bodies clipped to fit the %1 KiB "
        "budget]\n").arg(kPromptCapBytes / 1024);
    // ANTS-2205 — shared clip-to-cap + fence-close tail (was ANTS-1991 inline).
    return BriefDispatch::clipToCapClosingFence(
        (fixed + dropMarker + bulk).toUtf8(), hardMarker, kPromptCapBytes);
}

ReviewDialogBase::BriefWork TestAuditDialog::briefWork(const ReviewLane &laneRef) {
    LlmRequest req = aiRequest();
    req.systemPrompt = testAuditSystemPrompt(m_dimensionsActive);

    TestAuditEngine::BriefRequest br;
    br.callerCwd      = projectCwd();
    br.chunkId        = laneRef.id;
    br.partitionToken = m_token;
    return [this, req, br, preq = partitionRequest(true),
            dims = m_dimensionsActive, shared = m_sharedRepartition]() mutable {
        RecoveredBrief r = briefWithRecovery(br, preq, shared.get());
        // m_token and m_chunks are GUI-thread state, so a re-partition is
        // applied there, before the request goes out.
        std::function<void()> apply;
        if (r.repartition) {
            if (r.repartition->ok) dims = r.repartition->dimensionsActive;
            else dims.clear();
            apply = [this, pr = *r.repartition]() { applyPartition(pr); };
        }
        // ANTS-6655 — a failed brief fails its lane. Sent as a prompt, the
        // model's reply to it was kept as the chunk's report.
        if (!r.brief.ok)
            return ComposedBrief{ req, apply,
                                  QStringLiteral("test-audit brief failed (%1)")
                                      .arg(r.brief.code) };
        req.userPrompt = assembleCappedPrompt(br.callerCwd, dims, r.brief);
        return ComposedBrief{ req, apply };
    };
}

void TestAuditDialog::onAllReportsCollected(
    const QHash<QString, QString> &reportsById) {
    for (auto it = reportsById.constBegin(); it != reportsById.constEnd(); ++it) {
        m_collectedReports.insert(it.key(), it.value());
        // ANTS-5102 — remember which files this report was written against.
        for (const TestAuditEngine::Chunk &c : std::as_const(m_chunks)) {
            if (c.id == it.key()) {
                m_collectedChunkPaths.insert(c.id, c.paths);
                break;
            }
        }
    }

    TestAuditEngine::SynthRequest sreq;
    sreq.callerCwd      = projectCwd();
    sreq.partitionToken = m_token;
    sreq.reportsDir     = reportsRelDir();   // project-relative, inside root
    sreq.mode           = QStringLiteral("summary");
    // ANTS-7320 — each report write is flushed to disk, about 60 ms apiece,
    // so a round's writes, prune and synthesis run on a worker.
    runOffGuiThread([this, sreq, reportsById]() -> std::function<void()> {
        RoundEnd end = writeReportsAndSynthesize(sreq, reportsById);
        return [this, sreq, total = reportsById.size(), end = std::move(end)]() {
            if (!end.failedReports.isEmpty()) {
                QMessageBox::warning(
                    this, tr("Test Audit"),
                    tr("Could not write %1 of %2 report file(s) to %3:\n  %4\n"
                       "The synthesis below may be incomplete.")
                        .arg(end.failedReports.size())
                        .arg(total)
                        .arg(sreq.reportsDir,
                             end.failedReports.join(QStringLiteral(", "))));
            }
            m_lastSynth = end.synth;
            if (!m_lastSynth.ok) m_synthText.clear();
            // Stopped with no report yet: there was nothing to read, which is
            // no failure to show.
            if (!m_lastSynth.ok && stoppedUnanswered()) m_lastSynth.code.clear();
            renderResults();
            persistResumeState(sreq.partitionToken);
            maybeDispatchSynthesis();
        };
    });
}

TestAuditDialog::RoundEnd TestAuditDialog::writeReportsAndSynthesize(
    const TestAuditEngine::SynthRequest &sreq,
    const QHash<QString, QString> &reportsById) {
    // Write each verbatim report under .audit_cache/test_audit_<token>/.
    const QString absDir = sreq.callerCwd + QChar('/') + sreq.reportsDir;
    QDir().mkpath(absDir);
    // ANTS-5102 — keep the newest rounds' folders; this round's always stays.
    TestAuditEngine::pruneReportDirs(sreq.callerCwd, QFileInfo(absDir).fileName());
    // ANTS-1990 — a failed report write (disk full, permission) must not be
    // discarded silently: the synthesis reads these files back, so a lost
    // write would corrupt the summary with no warning.
    RoundEnd end;
    for (auto it = reportsById.constBegin(); it != reportsById.constEnd(); ++it) {
        if (!writeReport(absDir + QChar('/') + it.key() + QStringLiteral(".md"),
                         it.value()))
            end.failedReports << it.key();
    }
    end.synth = TestAuditEngine::synthesize(sreq);
    return end;
}

void TestAuditDialog::maybeDispatchSynthesis() {
    // Single synthesis follow-up to the model (does NOT re-enter this hook).
    if (m_lastSynth.ok && !stoppedUnanswered() && config()
        && endpointDispatchable(config()->aiEndpoint())) {
        LlmJob job;
        job.id = QStringLiteral("synthesis");
        job.request = aiRequest();
        job.request.systemPrompt = QStringLiteral(
            "You are a test-audit synthesiser. Write a concise cross-chunk "
            "summary grouped by dimension and severity from the per-chunk "
            "reports below.");
        job.request.userPrompt   = m_lastSynth.prompt;
        dispatchOne(job, [this](const LlmResult &r) {
            m_synthText = r.text;
            renderResults();
        });
    }
}

bool TestAuditDialog::laneHasReport(const QString &id) const {
    return ReviewDialogBase::laneHasReport(id)
        || (!m_token.isEmpty()
            && QFile::exists(projectCwd() + QChar('/') + reportsRelDir() + QChar('/') + id
                             + QStringLiteral(".md")));
}

void TestAuditDialog::performFoldIn() {
    TestAuditEngine::FoldInRequest fr;
    fr.callerCwd  = projectCwd();
    fr.framework  = m_framework;
    fr.dimensions = m_dimensionsActive;
    int files = 0;
    for (const auto &c : std::as_const(m_chunks)) files += c.paths.size();
    fr.filesScanned = files;

    if (foldInMode() == FoldInMode::Narrative) {
        fr.narrativeMode = true;
        fr.narrativeMd   = narrativeText();
    } else {
        // ANTS-4445 — m_actionable had no production writer: its only setter's
        // only caller is a test, so this arm always sent an empty array and
        // the engine refused every attempt. Parse the collected chunk reports
        // instead, and keep an explicitly-set array winning so the test seam
        // still works.
        QJsonArray actionable = m_actionable;
        if (actionable.isEmpty()) {
            // ANTS-6655 — a resumed round dispatches only the unreviewed
            // chunks, so this session holds only their reports. The rest sit
            // on disk under this partition's folder, as the synthesis reads.
            QStringList reports;
            for (auto it = m_collectedReports.cbegin();
                 it != m_collectedReports.cend(); ++it)
                reports << it.value();
            const QString absDir = projectCwd() + QChar('/') + reportsRelDir();
            for (const TestAuditEngine::Chunk &c : std::as_const(m_chunks)) {
                if (m_token.isEmpty() || m_collectedReports.contains(c.id))
                    continue;
                QFile f(absDir + QChar('/') + c.id + QStringLiteral(".md"));
                if (f.open(QIODevice::ReadOnly))
                    reports << QString::fromUtf8(f.read(64 * 1024));
            }
            actionable = TestAuditEngine::parseActionableFindings(reports);
        }
        if (actionable.isEmpty()) {
            // Say WHY rather than letting the engine's generic refusal stand
            // in for it — the reader needs to know the reports carried no
            // finding in the shape the review was asked to produce.
            if (statusLabel())
                statusLabel()->setText(tr(
                    "No per-finding results in the collected reports — "
                    "expected `- [SEV] file:line — description` lines. "
                    "Switch to Narrative, or re-run the review."));
            return;
        }
        fr.actionable   = actionable;
        fr.rawFindings  = actionable.size();
    }
    // The engine owns ID allocation + insert (INV-3 in testauditengine.h) — do
    // NOT call the base allocateFoldInIds / insertFoldInBlock helpers here
    // or the IDs would be double-allocated.
    fr.interactive = true;   // ANTS-5102 — ~1 s lock wait
    // ANTS-7340 — on a worker; this dialog never disabled its button after a
    // fold-in, and still does not.
    runFoldIn([fr]() -> FoldInOutcome {
        const auto res = TestAuditEngine::foldIn(fr);
        if (res.ok) return {true, {}, {}};
        return {false,
                res.busy ? tr("Roadmap busy — another fold-in is writing it. Try again.")
                         : tr("Fold-in failed (%1): %2").arg(res.code, res.error),
                {}};
    }, /*disableAfterSuccess=*/false);
}

void TestAuditDialog::persistResumeState(const QString &token) {
    if (token.isEmpty()) return;
    // ANTS-2114 — the collected set is the union of chunks reviewed this run
    // (m_collectedReports) with any carried over from a resumed session of the
    // SAME partition (m_persistedCollected, token-gated). Without the union a
    // resumed run would persist only its own (unreviewed-half) chunk ids, so a
    // second resume would re-audit the first batch. The token gate keeps a
    // changed tree (new token) from inheriting a stale superset.
    QSet<QString> collected(m_collectedReports.keyBegin(),
                            m_collectedReports.keyEnd());
    if (m_persistedToken == token)
        collected.unite(m_persistedCollected);

    QJsonObject o;
    o[QStringLiteral("partition_token")] = token;
    o[QStringLiteral("dimensions")] =
        QJsonArray::fromStringList(m_dimensionsActive);
    o[QStringLiteral("collected_chunk_ids")] = QJsonArray::fromStringList(
        QStringList(collected.cbegin(), collected.cend()));
    SessionMemoryEngine::execute(projectCwd(), SessionMemoryEngine::Op::Set,
                                 QStringLiteral("test_audit_resume"), o,
                                 m_sessionMemBaseDir);
}

bool TestAuditDialog::loadResume() {
    const auto r = SessionMemoryEngine::execute(
        projectCwd(), SessionMemoryEngine::Op::Get,
        QStringLiteral("test_audit_resume"), QJsonValue(), m_sessionMemBaseDir);
    if (!r.ok || !r.found) return false;
    const QJsonObject o = r.value.toObject();
    m_persistedToken = o.value(QStringLiteral("partition_token")).toString();
    m_persistedCollected.clear();
    const QJsonArray ids =
        o.value(QStringLiteral("collected_chunk_ids")).toArray();
    for (const QJsonValue &v : ids) m_persistedCollected.insert(v.toString());
    return true;
}

QStringList TestAuditDialog::unreviewedChunkIds() const {
    QStringList out;
    for (const TestAuditEngine::Chunk &c : m_chunks)
        if (!m_persistedCollected.contains(c.id)) out << c.id;
    return out;
}

void TestAuditDialog::rebuildPanel() {
    if (m_dimsEdit && m_dimsEdit->text().trimmed().isEmpty()
        && !m_dimensionsActive.isEmpty()) {
        // Show the resolved auto dimension set as a hint (non-destructive:
        // an empty field still means "auto" on the next partition).
        m_dimsEdit->setToolTip(tr("Active: %1")
                                   .arg(m_dimensionsActive.join(
                                       QStringLiteral(", "))));
    }
}

void TestAuditDialog::renderResults() {
    if (!m_resultsView) return;
    QString s;
    if (m_lastSynth.ok) {
        s += tr("Synthesis — %1 reports read.\n\n")
                 .arg(m_lastSynth.reportsCovered);
        s += m_lastSynth.prompt;
    } else if (!m_lastSynth.code.isEmpty()) {
        s += tr("Synthesis failed (%1): %2")
                 .arg(m_lastSynth.code, m_lastSynth.error);
    }
    if (!m_synthText.isEmpty())
        s += QStringLiteral("\n\n=== Model summary ===\n\n") + m_synthText;
    m_resultsView->setPlainText(s);
}
