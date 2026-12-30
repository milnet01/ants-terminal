// VerifyEngine implementation — see verifyengine.h + docs/specs/ANTS-1289-verify-changes-mcp-tool.md.

#include "verifyengine.h"
#include "pathvalidation.h"
#include "testrunners.h"    // pytestConfigMarker — the one pytest-config rule
#include "testrescache.h"   // ANTS-4996 — the shared ctest summary matcher
#include "verifytrust.h"
#include "projectsettings.h"   // ANTS-3373 — isNoiseDir for orphan-lint pruning
#include "processgroup.h"      // ANTS-5063 — stop a timed-out gate's whole tree

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>

#include <atomic>

namespace VerifyEngine {

namespace {

// The process group of the gate running now, or 0 (stopRunningGate).
std::atomic<qint64> s_runningGate{0};
std::atomic<bool> s_stopGates{false};

constexpr int kHardByteCap   = 16 * 1024;   // INV-3 byte ceiling
constexpr int kMaxLogLinesHi = 500;
constexpr int kMaxLogLinesLo = 10;
constexpr int kTimeoutHi     = 1800;
// Lower floors live on `VerifyOptions` (minPerGateSec /
// minTotalTimeoutSec, both default 10) so timeout-enforcement tests
// can drop them to 1 without redefining production behaviour.

bool readFile(const QString &absPath, QByteArray *out) {
    QFile f(absPath);
    if (!f.open(QIODevice::ReadOnly)) return false;
    *out = f.readAll();
    return true;
}

// INV-4 guard. Returns true iff `absPath`, after canonicalisation,
// resolves strictly below `rootCanonical` (equality rejected because
// the config file is always one level under the root by construction).
bool pathStrictlyBelow(const QString &absPath, const QString &rootCanonical) {
    if (rootCanonical.isEmpty()) return false;
    const QString canon = QFileInfo(absPath).canonicalFilePath();
    if (canon.isEmpty()) return false;
    return canon.startsWith(rootCanonical + QChar('/'));
}

// Parse `.ants/verify.json` per § 2.4 schema. Returns empty list on
// any parse error so the caller can fall through to auto-detection.
QList<GateConfig> parseVerifyJson(const QByteArray &raw, bool *parseError) {
    *parseError = false;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        *parseError = true;
        return {};
    }
    const QJsonObject root = doc.object();

    QList<GateConfig> gates;
    const auto readGate = [&](const QString &key, GateName g) {
        if (!root.contains(key)) return;
        const QJsonObject o = root.value(key).toObject();
        const QString cmd  = o.value(QStringLiteral("command")).toString();
        QString fmt        = o.value(QStringLiteral("format")).toString();
        if (cmd.isEmpty()) return;
        if (fmt.isEmpty()) {
            static const QRegularExpression runsCtest(
                QStringLiteral(R"((^|[\s;&|(/])ctest($|[\s;&|)]))"));
            fmt = runsCtest.match(cmd).hasMatch() ? QStringLiteral("ctest")
                                                  : QStringLiteral("plain");
        }
        GateConfig gc;
        gc.name    = g;
        gc.command = cmd;
        gc.format  = std::move(fmt);
        gates.append(gc);
    };
    readGate(QStringLiteral("build"), GateName::Build);
    readGate(QStringLiteral("tests"), GateName::Tests);
    readGate(QStringLiteral("lint"),  GateName::Lint);
    return gates;
}

bool packageJsonHasScript(const QString &absPath, const char *scriptKey) {
    QByteArray raw;
    if (!readFile(absPath, &raw)) return false;
    QJsonParseError err{};
    const QJsonDocument d = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || !d.isObject()) return false;
    const QJsonObject scripts =
        d.object().value(QStringLiteral("scripts")).toObject();
    return scripts.contains(QString::fromUtf8(scriptKey));
}

// § 2.5 auto-detection. First-match-wins, top-to-bottom.
QList<GateConfig> autoDetect(const QString &projectPath) {
    QList<GateConfig> gates;
    const QString cml = projectPath + QStringLiteral("/CMakeLists.txt");
    const QString buildDir = projectPath + QStringLiteral("/build");
    const QString presets = projectPath + QStringLiteral("/CMakePresets.json");
    const QString pkg = projectPath + QStringLiteral("/package.json");
    const QString cargo = projectPath + QStringLiteral("/Cargo.toml");

    if (QFileInfo::exists(cml) && QFileInfo(buildDir).isDir()) {
        GateConfig b; b.name = GateName::Build;
        // ANTS-1388: `--quiet` is not accepted by `cmake --build`. Drop
        // it; Ninja (the recommended generator) is already quiet by
        // default. Token-frugality comes from the `tail -20` at the
        // caller, not from a per-tool quiet flag.
        b.command = QStringLiteral("cmake --build build");
        b.format  = QStringLiteral("plain");
        gates.append(b);
        GateConfig t; t.name = GateName::Tests;
        t.command = QStringLiteral("ctest --test-dir build --output-on-failure");
        t.format  = QStringLiteral("ctest");
        t.autoDetected = true;
        gates.append(t);
        return gates;
    }
    if (QFileInfo::exists(presets)) {
        GateConfig b; b.name = GateName::Build;
        b.command = QStringLiteral(
            "sh -c 'cmake --preset=default && cmake --build --preset=default'");
        b.format  = QStringLiteral("plain");
        gates.append(b);
        GateConfig t; t.name = GateName::Tests;
        t.command = QStringLiteral("ctest --preset=default --output-on-failure");
        t.format  = QStringLiteral("ctest");
        t.autoDetected = true;
        gates.append(t);
        return gates;
    }
    bool added = false;
    if (QFileInfo::exists(pkg)) {
        if (packageJsonHasScript(pkg, "build")) {
            GateConfig b; b.name = GateName::Build;
            b.command = QStringLiteral("npm run build");
            b.format  = QStringLiteral("plain");
            gates.append(b);
            added = true;
        }
        if (packageJsonHasScript(pkg, "test")) {
            GateConfig t; t.name = GateName::Tests;
            t.command = QStringLiteral("npm test");
            t.format  = QStringLiteral("plain");
            gates.append(t);
            added = true;
        }
        if (added) return gates;
    }
    if (QFileInfo::exists(cargo)) {
        GateConfig b; b.name = GateName::Build;
        b.command = QStringLiteral("cargo build --quiet");
        b.format  = QStringLiteral("plain");
        gates.append(b);
        GateConfig t; t.name = GateName::Tests;
        t.command = QStringLiteral("cargo test");
        t.format  = QStringLiteral("plain");
        gates.append(t);
        return gates;
    }
    // § 2.5 row 6: any pytest config the test runners recognise (one shared rule).
    if (!TestRunners::pytestConfigMarker(projectPath).isEmpty()) {
        GateConfig t; t.name = GateName::Tests;
        t.command = QStringLiteral("pytest -q");
        t.format  = QStringLiteral("plain");
        gates.append(t);
        return gates;
    }
    return gates;
}

// Trim `lines` down to fit within `maxLines` and `kHardByteCap` bytes
// (the byte cap is a ceiling per INV-3 — when both bind, the byte
// cap wins and we drop more lines than `maxLines` would alone).
// Single lines longer than the byte cap are mid-truncated with a
// `… [N bytes elided] …` marker.
QString assembleLogTail(const QStringList &lines, int maxLines,
                        bool *truncatedOut) {
    *truncatedOut = false;
    const int total = lines.size();
    int start = qMax(0, total - maxLines);
    if (start > 0) *truncatedOut = true;

    QStringList tail;
    tail.reserve(total - start);
    qsizetype byteCount = 0;
    for (int i = start; i < total; ++i) {
        QString l = lines.at(i);
        const qsizetype lineBytes = l.toUtf8().size();
        if (lineBytes > kHardByteCap) {
            const int keep = kHardByteCap / 2 - 64;
            const qsizetype elided = lineBytes - 2 * keep;
            l = l.left(keep)
                + QStringLiteral(" … [%1 bytes elided] … ").arg(elided)
                + l.right(keep);
        }
        tail.append(l);
        byteCount += l.toUtf8().size() + 1;  // +1 for the join '\n'
    }

    // Byte-cap pass: drop from the head until we're under kHardByteCap.
    while (byteCount > kHardByteCap && !tail.isEmpty()) {
        *truncatedOut = true;
        const qsizetype removed = tail.first().toUtf8().size() + 1;
        tail.removeFirst();
        byteCount -= removed;
    }
    return tail.join(QChar('\n'));
}

// INV-5 — apply the ctest summary regex per line, to every line the gate
// prints as it arrives: the kept log tail can be as short as 10 lines, and a
// long FAILED list read from it was cut short.
struct CtestParser {
    bool inFailBlock = false;
    bool noTests = false;   // ctest selected nothing, and still exits 0

    void feed(const QString &line, GateResult *r) {
        static const QRegularExpression kFailLine(
            QStringLiteral(R"(^\s*\d+ - (\S+) )"));
        // ANTS-4996 — both summary shapes, including a green run's.
        if (int failed = 0, total = 0;
            TestResCache::parseCtestSummary(line, &failed, &total)) {
            r->totalCount  = total;
            r->passedCount = total - failed;
        }
        if (line.startsWith(QLatin1String("No tests were found"))) noTests = true;
        if (line.contains(QLatin1String("The following tests FAILED:"))) {
            inFailBlock = true;
            return;
        }
        if (inFailBlock) {
            const auto fm = kFailLine.match(line);
            if (fm.hasMatch()) {
                r->failingTests.append(fm.captured(1));
            } else if (line.trimmed().isEmpty()) {
                inFailBlock = false;
            }
        }
    }
};

// Run one gate. Streams stdout+stderr (merged), keeps a rolling
// last-N-line window per INV-3, enforces a per-gate wall-clock timeout
// per INV-2, parses ctest output per INV-5.
GateResult runOneGate(const QString &projectPath,
                      const GateConfig &gc,
                      int maxLogLines,
                      int perGateTimeoutSec,
                      int timeoutMsForTest) {
    GateResult r;
    r.name = gc.name;
    if (s_stopGates) {
        r.skippedReason = QStringLiteral("stopped");
        return r;
    }

    QProcess p;
    p.setWorkingDirectory(projectPath);
    p.setProcessChannelMode(QProcess::MergedChannels);

    QStringList lines;
    LineSplitter splitter;
    int totalLines = 0;
    constexpr qsizetype kSingleLineCap = kHardByteCap * 2;
    const bool isCtest = gc.format == QStringLiteral("ctest");
    CtestParser ctest;
    // Keep the last maxLogLines lines, counting every line seen; a ctest
    // gate parses each line before the window can drop it.
    auto pushLine = [&](QString line) {
        if (isCtest) ctest.feed(line, &r);
        lines.append(std::move(line));
        ++totalLines;
        if (lines.size() > maxLogLines) lines.removeFirst();
    };

    QObject::connect(&p, &QProcess::readyReadStandardOutput,
                     [&]() {
        const QStringList complete =
            splitter.feed(p.readAllStandardOutput(), kSingleLineCap);
        for (const QString &l : complete) pushLine(l);
    });

    QElapsedTimer wallClock;
    wallClock.start();

    ProcessGroup::startsOwnGroup(p);
    p.start(QStringLiteral("/bin/sh"),
            {QStringLiteral("-c"), gc.command});
    if (!p.waitForStarted(2000)) {
        r.ran = false;
        r.skippedReason = QStringLiteral("command not resolvable");
        return r;
    }

    s_runningGate = p.processId();
    // Asked for while it was starting, when there was no group to signal yet.
    if (s_stopGates) ProcessGroup::signalGroup(p.processId(), SIGTERM);

    // Floor enforcement happens at the caller (`runVerify` clamps via
    // `opts.minPerGateSec`); runOneGate trusts the value passed in so
    // tests can drive a sub-floor budget without a second clamp here.
    const int perGateMs =
        timeoutMsForTest > 0 ? timeoutMsForTest : perGateTimeoutSec * 1000;
    if (!p.waitForFinished(perGateMs)) {
        // ANTS-5063 — stop the gate's whole process group: TERM first, so a
        // build tool can stop cleanly (a SIGKILLed ninja can corrupt
        // .ninja_deps), then KILL whatever is left, then reap.
        constexpr int kTermGraceMs = 2000;
        const qint64 pgid = p.processId();
        ProcessGroup::signalGroup(pgid, SIGTERM);
        p.waitForFinished(kTermGraceMs);
        ProcessGroup::waitGroupGone(pgid, kTermGraceMs);
        ProcessGroup::signalGroup(pgid, SIGKILL);
        p.kill();
        p.waitForFinished(2000);
        r.ran = true;
        r.passed = false;
        r.exitCode = -1;
        r.timedOutAfterSec = perGateTimeoutSec;
        r.skippedReason =
            QStringLiteral("timeout after %1s").arg(perGateTimeoutSec);
    } else {
        r.ran = true;
        const int code = p.exitCode();
        r.exitCode = code;
        if (p.exitStatus() != QProcess::NormalExit) {
            r.passed = false;
        } else {
            r.passed = (code == 0);
        }
    }
    s_runningGate = 0;
    r.durationSec = wallClock.elapsed() / 1000.0;

    // Flush any remaining carry as a final line.
    if (!splitter.rest().isEmpty()) pushLine(splitter.rest());
    r.logTotalLines = totalLines;
    bool truncated = false;
    r.logTail = assembleLogTail(lines, maxLogLines, &truncated);
    r.logTruncated = (totalLines > lines.size()) || truncated;

    if (isCtest) {
        // INV-5: if the parser found a summary, a parsed failure count
        // overrides ctest's exit 0.
        if (r.totalCount >= 0 && r.passedCount >= 0) {
            r.passed = r.passed && (r.passedCount == r.totalCount);
        }
        // Checked beside a summary too: a chain may run ctest twice.
        if (r.ran && r.passed && ctest.noTests) {
            // A guessed gate on a project with no tests did not run; one
            // the user configured was meant to run some.
            r.ran = !gc.autoDetected;
            r.passed = false;
            r.skippedReason = QStringLiteral("no tests were found");
        }
    }
    return r;
}

}  // anonymous

QStringList LineSplitter::feed(const QByteArray &chunk, qsizetype maxPartialBytes) {
    m_carry += m_utf8.decode(chunk);
    QStringList lines;
    // One split per read: removing each line from the front of the carry
    // moved the rest of the read once per line (quadratic in the read).
    if (m_carry.indexOf(QChar('\n')) >= 0) {
        lines = m_carry.split(QChar('\n'));
        m_carry = lines.takeLast();   // partial last line, or empty
    }
    // Hard-cap an unterminated single line so an attacker can't make us
    // buffer multi-MiB of garbage. Force-split. ANTS-5102 — checked AFTER
    // the split: checked first, one large read carrying many complete lines
    // (ctest's FAILED list) became a single line.
    if (m_carry.toUtf8().size() > maxPartialBytes) {
        lines.append(m_carry);
        m_carry.clear();
    }
    return lines;
}

QString gateKey(GateName g) {
    switch (g) {
        case GateName::Build: return QStringLiteral("build");
        case GateName::Tests: return QStringLiteral("tests");
        case GateName::Lint:  return QStringLiteral("lint");
    }
    return {};
}

bool readAnchoredConfig(const QString &projectPath, QByteArray *raw) {
    const QString cfgPath = projectPath + QStringLiteral("/.ants/verify.json");
    if (!QFileInfo::exists(cfgPath)) return false;
    // INV-4: reject configs that resolve outside the project root.
    if (!pathStrictlyBelow(cfgPath, QFileInfo(projectPath).canonicalFilePath()))
        return false;
    return readFile(cfgPath, raw);
}

QList<GateConfig> parseGateConfig(const QByteArray &raw, bool *parseError) {
    return parseVerifyJson(raw, parseError);
}

QList<GateConfig> loadGateConfig(const QString &projectPath,
                                 QString *configSourceOut,
                                 VerifyTrust::Client *trustClient,
                                 bool *verifyUntrustedOut) {
    auto setSource = [&](const QString &v) {
        if (configSourceOut) *configSourceOut = v;
    };
    auto setUntrusted = [&](bool v) {
        if (verifyUntrustedOut) *verifyUntrustedOut = v;
    };

    const QString rootCanon = QFileInfo(projectPath).canonicalFilePath();

    // A config that is absent, outside the root or unreadable falls through
    // to auto-detect, as if there were none.
    QByteArray raw;
    if (readAnchoredConfig(projectPath, &raw)) {
        bool parseErr = false;
        QList<GateConfig> gates = parseVerifyJson(raw, &parseErr);
        if (parseErr) {
            setSource(QStringLiteral("bad_config"));
            return {};
        }
        if (!gates.isEmpty()) {
            // ANTS-1337 — trust gate. When a client is
            // wired, the bespoke config is honoured only if
            // the SHA is trusted. Untrusted falls back to
            // auto-detect AND surfaces verifyUntrusted=true
            // in the report so the caller knows why the
            // bespoke commands were skipped.
            if (trustClient) {
                const auto decision =
                    trustClient->outcomeForConfig(rootCanon, raw);
                if (decision.outcome ==
                    VerifyTrust::Outcome::Trusted) {
                    setSource(QStringLiteral(".ants/verify.json"));
                    return gates;
                }
                // Untrusted / Headless → fall through to
                // auto-detect with the untrusted flag set.
                setUntrusted(true);
                QList<GateConfig> auto_ = autoDetect(projectPath);
                if (auto_.isEmpty()) {
                    setSource(QStringLiteral("auto (untrusted-bespoke)"));
                    return {};
                }
                setSource(QStringLiteral("auto (untrusted-bespoke)"));
                return auto_;
            }
            // No client → honour unconditionally; kept for callers
            // that hold no trust client.
            setSource(QStringLiteral(".ants/verify.json"));
            return gates;
        }
        // Valid JSON but no usable gates — treat as "none"
        // rather than fall through (INV-1: explicit config
        // wins, including the choice to configure nothing).
        setSource(QStringLiteral(".ants/verify.json"));
        return {};
    }

    QList<GateConfig> auto_ = autoDetect(projectPath);
    if (auto_.isEmpty()) {
        setSource(QStringLiteral("none"));
        return {};
    }
    setSource(QStringLiteral("auto-detected"));
    return auto_;
}

VerifyReport runVerify(const QString &projectPath,
                       const VerifyOptions &opts) {
    VerifyReport rep;
    rep.gates.clear();

    QString cfgSource;
    bool verifyUntrusted = false;
    QList<GateConfig> configured = loadGateConfig(
        projectPath, &cfgSource, opts.trustClient, &verifyUntrusted);
    rep.configSource = cfgSource;
    rep.verifyUntrusted = verifyUntrusted;

    // Clamp opts to documented ranges.
    int maxLines = qBound(kMaxLogLinesLo, opts.maxLogLines, kMaxLogLinesHi);
    int timeoutTotal = qBound(opts.minTotalTimeoutSec, opts.timeoutSec, kTimeoutHi);

    // Apply `only` filter — if non-empty, keep only matching gates.
    const QList<GateConfig> allConfigured = configured;
    if (!opts.only.isEmpty()) {
        QList<GateConfig> filtered;
        for (const auto &gc : configured) {
            if (opts.only.contains(gc.name)) filtered.append(gc);
        }
        configured = filtered;
    }

    // ANTS-1492 — per-gate budget is divided by the actual gates that will
    // run, not the configured-set size. Pre-fix bug: a caller passing
    // gates:["build"], timeout_sec:900 with 3 configured gates got
    // perGateSec=300 (900/3) instead of 900, then half the build wall-clock
    // budget silently vanished into "no gate ran" slots.
    int perGateSec =
        qMax(opts.minPerGateSec,
             timeoutTotal / qMax(1, configured.size()));

    // Always emit all three gate entries in the report (per § 4 — the
    // shape stays consistent so callers can branch on per-gate state
    // rather than on object emptiness). Unconfigured gates get
    // ran:false with the documented skipped_reason.
    auto findConfigured = [&](GateName g) -> const GateConfig * {
        for (const auto &gc : configured) {
            if (gc.name == g) return &gc;
        }
        return nullptr;
    };

    const GateName order[3] = {
        GateName::Build, GateName::Tests, GateName::Lint};

    int priorBuildIdx = -1;
    QList<GateResult> resultsByOrder;
    resultsByOrder.reserve(3);

    for (GateName g : order) {
        GateResult r;
        r.name = g;
        const GateConfig *gc = findConfigured(g);
        if (!gc) {
            r.ran = false;
            const bool excluded = std::any_of(
                allConfigured.cbegin(), allConfigured.cend(),
                [g](const GateConfig &c) { return c.name == g; });
            r.skippedReason = excluded
                ? QStringLiteral("excluded by gates filter")
                : QStringLiteral("no command configured");
            resultsByOrder.append(r);
            continue;
        }
        // INV-6: tests skip iff prior build ran and failed. Indexing
        // into resultsByOrder (not a pointer/iterator) — append may
        // reallocate the underlying buffer.
        if (g == GateName::Tests && priorBuildIdx >= 0) {
            const auto &pb = resultsByOrder.at(priorBuildIdx);
            if (pb.ran && !pb.passed) {
                r.ran = false;
                r.skippedReason = QStringLiteral("prior gate failed");
                resultsByOrder.append(r);
                continue;
            }
        }
        r = runOneGate(projectPath, *gc, maxLines, perGateSec,
                       opts.perGateTimeoutMsForTest);
        resultsByOrder.append(r);
        if (g == GateName::Build) priorBuildIdx = resultsByOrder.size() - 1;
    }

    rep.gates = resultsByOrder;
    // ANTS-1289 INV-14 (ANTS-5498) — nothing ran, nothing passed. The AND
    // over the ran gates is vacuously true when none ran, which read as
    // green on a project that verified nothing.
    bool anyFailed = false;
    for (const auto &r : std::as_const(rep.gates)) {
        if (!r.ran) continue;
        ++rep.ranCount;
        if (!r.passed) anyFailed = true;
    }
    rep.allPassed = rep.ranCount > 0 && !anyFailed;
    return rep;
}

// ANTS-3373 — recursively slurp every CMakeLists.txt / *.cmake under
// `dir` into `out`, pruning build/vendor dirs at the directory level
// (never descends an isNoiseDir) so a generated build-tree CMakeLists
// can't mask a real orphan.
// ANTS-5102 — `visited` holds canonical paths, so a directory symlink to an
// ancestor (or to /) is walked once rather than re-walked down the link.
// ANTS-6462 — and a directory or file whose real location is outside `root`
// is not read at all.
static void collectCmakeText(const QString &root, const QString &dir, QString &out,  // NOLINT(misc-no-recursion): directory depth; each canonical directory visited once
                             QSet<QString> &visited) {
    const QString canon = QFileInfo(dir).canonicalFilePath();
    if (canon.isEmpty() || visited.contains(canon) ||
        !PathValidation::isInsideProject(root, canon))
        return;
    visited.insert(canon);
    const QFileInfoList entries = QDir(dir).entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : entries) {
        if (fi.isDir()) {
            if (ProjectSettings::isNoiseDir(fi.fileName())) continue;
            collectCmakeText(root, fi.absoluteFilePath(), out, visited);
        } else if (fi.fileName() == QLatin1String("CMakeLists.txt")
                   || fi.fileName().endsWith(QLatin1String(".cmake"))) {
            QFile f;
            if (PathValidation::openInsideProject(f, root, fi.absoluteFilePath())) {
                f.setTextModeEnabled(true);
                out += QString::fromUtf8(f.readAll());
                out += QLatin1Char('\n');
            }
        }
    }
}

QStringList findUnreferencedSources(const QString &projectPath,
                                    const QStringList &addedSourcePaths) {
    if (addedSourcePaths.isEmpty()) return {};

    QString cmakeText;
    QSet<QString> visited;
    collectCmakeText(projectPath, projectPath, cmakeText, visited);

    QStringList orphaned;
    for (const QString &p : addedSourcePaths) {
        const QString base = QFileInfo(p).fileName();
        // A literal basename grep — matches the roadmap contract. A file
        // whose basename never appears in any CMake text is unreferenced.
        if (!base.isEmpty() && !cmakeText.contains(base))
            orphaned.append(p);
    }
    return orphaned;
}

void stopGates() {
    s_stopGates = true;
    const qint64 pgid = s_runningGate;
    ProcessGroup::signalGroup(pgid, SIGTERM);
    if (!ProcessGroup::waitGroupGone(pgid, 2000)) ProcessGroup::signalGroup(pgid, SIGKILL);
}

}  // namespace VerifyEngine
