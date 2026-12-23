// ANTS-3833 TU 11/31 — the project-root resolvers every verb uses:
// resolveRootCanonical and resolveRootOrGlobal (rcdetail), and
// ants::resolveCallerCwdRoot, requiredCallerCwd, ServerCwdRootProvider and
// expandGlobalConfigSentinel. Cut from remotecontrol_feedback.cpp (ANTS-7431).
#include "remotecontrol.h"
#include "remotecontrol_internal.h"
#include "resolvedroot.h"
#include "rootprovider.h"
#include <QDir>
#include <QFileInfo>
#include <QJsonObject>

namespace rcdetail {

// Project root resolution mirrors cmdWorkspaceSearch / cmdFileOutline:
// the provider's fallbackRoot(); a null provider → the process cwd; an
// empty answer → empty. Empty string
// returned when canonicalisation fails (caller maps to bad_path or
// not_git_repo depending on context).
QString resolveRootCanonical(const ants::RootProvider *roots) {
    QString rootCwd;
    // ANTS-3725 — a null provider falls through to the process cwd rather
    // than refusing, so every verb on this overload stays testable at the
    // handler layer. ANTS-4932 — the provider marshals its own reads, so this
    // is safe on the dispatch worker.
    // ANTS-5098 — a provider that answers empty (a refused marshal at
    // shutdown, or no focused tab) refuses via the caller's anchor-failure
    // code; it never falls back to the process cwd (ANTS-2132 § 2.5).
    if (roots) rootCwd = roots->fallbackRoot();
    else       rootCwd = QDir::currentPath();
    return QFileInfo(rootCwd).canonicalFilePath();
}

// ANTS-1391: read-verb overload. When the request body carries
// `caller_cwd`, anchor the read to that cwd's project instead of the
// focused tab's. Use case: a Claude session in project B asks Ants
// "what's in ROADMAP?" — without this, the focused-tab default would
// reply with project A's ROADMAP whenever the user's attention is on
// a different tab. Empty/absent caller_cwd preserves back-compat (use
// focused tab). Present-but-unresolvable caller_cwd returns "" so
// callers' existing bad_path envelope fires — no new error code needed.
// Mutating verbs continue to enforce strict match via RcGate (ANTS-1372);
// read verbs just route, without refusing on mismatch.
//
// ANTS-1401 — wraps `resolveCallerCwdRoot`, shared with
// `MainWindow::terminalForCaller` and the `caller_cwd_info` MCP verb.
// By its `source`:
//   EmptyFallback / ServerCwd  → resolveRootCanonical(roots)
//   ExplicitMatch / NoMatch    → canonical caller_cwd (no tab walk: this
//                                overload trusts the caller's claim)
//   Unresolvable               → empty string
QString resolveRootCanonical(const ants::RootProvider *roots,
                             const QJsonObject &req) {
    const QString rawCaller =
        req.value(QStringLiteral("caller_cwd")).toString();
    const ants::ResolvedRoot rr =
        ants::resolveCallerCwdRoot(roots, rawCaller);
    switch (rr.source) {
        case ants::ResolvedRoot::Source::EmptyFallback:
        case ants::ResolvedRoot::Source::ServerCwd:
            return resolveRootCanonical(roots);
        case ants::ResolvedRoot::Source::ExplicitMatch:
        case ants::ResolvedRoot::Source::NoMatch:
            return rr.cwd;
        case ants::ResolvedRoot::Source::Unresolvable:
            return QString();
    }
    return QString();  // -Wreturn-type
}

QString resolveRootOrGlobal(const ants::RootProvider *roots,
                            const QJsonObject &req) {
    const QString sentinelRoot = ants::expandGlobalConfigSentinel(
        req.value(QStringLiteral("caller_cwd")).toString());
    return !sentinelRoot.isEmpty() ? sentinelRoot
                                   : resolveRootCanonical(roots, req);
}

}  // namespace rcdetail

// ANTS-1401 — Central `caller_cwd` resolution helper. Single source of
// truth for the four-case decision tree introduced in ANTS-1396 and now
// shared with `MainWindow::terminalForCaller`,
// `resolveRootCanonical(roots, req)`, the `caller_cwd_info` MCP verb
// (ANTS-1400), and the per-tool contract dispatcher (ANTS-1404).
namespace ants {

ResolvedRoot resolveCallerCwdRoot(const RootProvider *roots,
                                  const QString &callerCwd) {
    ResolvedRoot rr;
    // ANTS-3725 — a null provider still resolves an EXPLICIT caller_cwd; what
    // it costs is the fallback and the tab walk, nothing else.
    if (callerCwd.isEmpty()) {
        // Case 1 — empty caller_cwd → the host's fallback (ANTS-4932 § 2.4:
        // the focused tab in the terminal, the process cwd in ants-mcpd).
        rr.source = roots ? roots->fallbackSource()
                          : ResolvedRoot::Source::EmptyFallback;
        if (!roots) return rr;
        const QString fallback = roots->fallbackRoot();
        if (!fallback.isEmpty())
            rr.cwd = QFileInfo(fallback).canonicalFilePath();
        rr.tabIndex = roots->fallbackTab();
        return rr;
    }
    const QString wantCanonical =
        QFileInfo(callerCwd).canonicalFilePath();
    if (wantCanonical.isEmpty()) {
        // Case 4 — present but unresolvable.
        rr.source = ResolvedRoot::Source::Unresolvable;
        return rr;
    }
    // INV-5 — deterministic lowest-index tie-break, owned by the provider.
    if (roots) {
        if (const auto tab = roots->tabForCwd(wantCanonical)) {
            // Case 2 — explicit caller_cwd hits an open tab.
            rr.source   = ResolvedRoot::Source::ExplicitMatch;
            rr.cwd      = wantCanonical;
            rr.tabIndex = tab;
            return rr;
        }
    }
    // Case 3 — explicit caller_cwd, no open tab matches.
    rr.source = ResolvedRoot::Source::NoMatch;
    rr.cwd    = wantCanonical;
    return rr;
}

QString requiredCallerCwd(const RootProvider *roots, const QJsonObject &req,
                          const QString &verb, QJsonObject *refusal) {
    const QString callerRaw = req.value(QStringLiteral("caller_cwd")).toString();
    const ResolvedRoot rr = resolveCallerCwdRoot(roots, callerRaw);
    if (rr.source != ResolvedRoot::Source::Unresolvable && !rr.cwd.isEmpty())
        return rr.cwd;
    *refusal = QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("code"), QStringLiteral("no_project")},
        {QStringLiteral("error"),
         QStringLiteral("%1: caller_cwd \"%2\" does not resolve to a directory")
             .arg(verb, callerRaw)}};
    return QString();
}

// ANTS-4932 § 2.4 — ants-mcpd's fallback is its process cwd, and its roadmap
// is the one a caller_cwd naming that directory would get.
QString ServerCwdRootProvider::fallbackRoot() const {
    return QDir::currentPath();
}

QString ServerCwdRootProvider::fallbackRoadmapPath() const {
    const QString root = QFileInfo(fallbackRoot()).canonicalFilePath();
    return root.isEmpty() ? QString() : rcdetail::findRoadmapUnder(root);
}

// ANTS-1390 — global Claude config sentinel. Path tools
// (workspace_search, file_outline) detect this *before* the normal
// caller_cwd resolution above, so a Claude session editing global
// config under ~/.claude/ can search / outline without owning a
// project root. Returns empty when not a sentinel (caller falls
// through to the regular resolveRootCanonical path).
QString expandGlobalConfigSentinel(const QString &callerCwd) {
    if (callerCwd != QLatin1String("~global") &&
        callerCwd != QLatin1String("~claude-config")) {
        return QString();
    }
    const QString claudeDir =
        QDir::homePath() + QStringLiteral("/.claude");
    const QFileInfo fi(claudeDir);
    if (!fi.exists() || !fi.isDir()) return QString();
    return fi.canonicalFilePath();
}

}  // namespace ants

// Here, not beside the terminal verbs that use it: this file links without a
// window, so its test does too.
std::optional<int> RemoteControl::callerTabIndex(const ants::RootProvider *roots,
                                                 const QJsonObject &req) {
    if (!req.contains(QStringLiteral("caller_cwd"))) return std::nullopt;
    const QString callerCwd = req.value(QStringLiteral("caller_cwd")).toString();
    if (callerCwd.isEmpty()) return -1;   // a script's unset folder variable
    const ants::ResolvedRoot rr = ants::resolveCallerCwdRoot(roots, callerCwd);
    return rr.source == ants::ResolvedRoot::Source::ExplicitMatch
        ? rr.tabIndex.value_or(-1) : -1;
}
