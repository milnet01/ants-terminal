// Feature-conformance test for spec.md — ANTS-2132.
//
// Source-grep lock over the async-dispatch structure. The runtime
// observations (a GUI tick during a verb, arrival order, the queue cap)
// belong to tests/features/mcp_async_dispatch/, which drives a real
// ClaudeIntegration; this file holds the four invariants only a scrape can
// hold, because each is a claim about where code IS rather than what it does.

#include "../../_support/expect.h"
#include "../../_support/srcgrep.h"
#include "../../_support/srcregex.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <vector>
#include <gtest/gtest.h>

#ifndef ANTS_MAINWINDOW_SOURCES
#  error "ANTS_MAINWINDOW_SOURCES compile definition required"
#endif
#ifndef ANTS_CLAUDEINTEGRATION_SOURCES
#  error "ANTS_CLAUDEINTEGRATION_SOURCES compile definition required"
#endif
#ifndef ANTS_RC_SOURCES
#  error "ANTS_RC_SOURCES compile definition required"
#endif

ANTS_TEST_SCOPE();

namespace {

// Body of the function whose signature starts at `defMarker`: from that
// marker to the first line that is exactly "}" at column 0. Empty when the
// marker is absent, so a caller's expect() reports the miss rather than
// silently asserting over nothing.
std::string bodyAfter(const std::string &hay, const std::string &defMarker) {
    const size_t at = hay.find(defMarker);
    if (at == std::string::npos) return {};
    const size_t end = hay.find("\n}\n", at);
    return hay.substr(at, end == std::string::npos ? std::string::npos
                                                   : end + 3 - at);
}

// End offset of the call whose opening paren follows `open`, counting nested
// parens and skipping string / char literals so a "(" inside a literal cannot
// unbalance the scan.
size_t callEnd(const std::string &s, size_t open) {
    int depth = 0;
    for (size_t i = open; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '"' || c == '\'') {
            const char q = c;
            for (++i; i < s.size(); ++i) {
                if (s[i] == '\\') { ++i; continue; }
                if (s[i] == q) break;
            }
            continue;
        }
        if (c == '(') ++depth;
        else if (c == ')' && --depth == 0) return i;
    }
    return s.size();
}

struct Def {
    size_t offset;
    std::string cmd;  // "" when the definition is not a RemoteControl:: member
};

// Every definition line at column 0, in file order. Body lines are indented,
// so the nearest preceding entry is the body a given offset sits in.
std::vector<Def> definitions(const std::string &s) {
    std::vector<Def> out;
    size_t line = 0;
    while (line < s.size()) {
        const size_t eol = s.find('\n', line);
        const size_t len = (eol == std::string::npos ? s.size() : eol) - line;
        if (len > 0 && !std::isspace(static_cast<unsigned char>(s[line])) &&
            s.compare(line, 2, "//") != 0 && s[line] != '#' &&
            s.find('(', line) < line + len) {
            std::string cmd;
            const size_t rc = s.find("RemoteControl::", line);
            if (rc != std::string::npos && rc < line + len) {
                size_t p = rc + std::string("RemoteControl::").size();
                while (p < s.size() &&
                       (std::isalnum(static_cast<unsigned char>(s[p])) ||
                        s[p] == '_'))
                    cmd += s[p++];
            }
            out.push_back({line, cmd});
        }
        if (eol == std::string::npos) break;
        line = eol + 1;
    }
    return out;
}

std::vector<std::string> rcSourcePaths() {
    const std::string list = ANTS_RC_SOURCES;
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= list.size()) {
        const size_t sep = list.find(';', start);
        const size_t end = (sep == std::string::npos) ? list.size() : sep;
        if (end > start) out.push_back(list.substr(start, end - start));
        if (sep == std::string::npos) break;
        start = sep + 1;
    }
    return out;
}

// ANTS-4932 § 2.3 — the registration statements of both hosts: the
// terminal-scoped ones in mainwindow.cpp and the project-scoped ones in
// mcptoolregistry.cpp. One string per statement, in file order, each running
// to the next statement or to the closing brace of the function it is in,
// whichever comes first. A statement is indented, so the first `}` at column
// 0 after it is that brace (ANTS-5633).
std::vector<std::string> registrationSegments(const std::string &mw) {
    std::vector<size_t> bounds;
    for (const char *stmt : {"\n    m_claudeIntegration->", "\n    sink."})
        for (size_t b = mw.find(stmt); b != std::string::npos;
             b = mw.find(stmt, b + 1))
            bounds.push_back(b);
    std::sort(bounds.begin(), bounds.end());
    bounds.push_back(mw.size());
    std::vector<std::string> out;
    for (size_t i = 0; i + 1 < bounds.size(); ++i)
        out.push_back(mw.substr(
            bounds[i],
            std::min(bounds[i + 1], mw.find("\n}", bounds[i])) - bounds[i]));
    return out;
}

std::string baseName(const std::string &path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

}  // namespace

TEST(McpVerbOffthreadGuard, Main) {
    expect_reset();

    const std::string mw = ants_test::slurpMainWindow();
    const std::string ci =
        ants_test::slurpClaudeIntegration();
    expect(!mw.empty(), "load/mainwindow.cpp");
    expect(!ci.empty(), "load/claudeintegration.cpp");

    // ANTS-4932 § 2.3 — the request body moved out of onMcpConnection() into
    // handleMcpRequest(), which both hosts run.
    // ANTS-4919 — its tools/list branch calls the appendToolSchemas pieces,
    // which are part of the path this scans.
    // ANTS-6223 — each method's body is its own member, so the path is
    // handleMcpRequest plus all four.
    const std::string handler =
        bodyAfter(ci, "void ClaudeIntegration::handleMcpRequest(");
    const std::string methods[] = {
        bodyAfter(ci, "QJsonObject ClaudeIntegration::mcpInitialize("),
        ants_test::toolsListDescriptorText(ci),
        bodyAfter(ci, "void ClaudeIntegration::mcpToolsCall("),
        bodyAfter(ci, "void ClaudeIntegration::mcpVerifyTrustPrompt("),
    };
    std::string dispatcher = handler;
    for (const std::string &m : methods) {
        if (m.empty()) { dispatcher.clear(); break; }
        if (!dispatcher.empty()) dispatcher += "\n" + m;
    }
    const std::string finish =
        bodyAfter(ci, "void ClaudeIntegration::finishToolDispatch(");
    const std::string post =
        bodyAfter(ci, "bool ClaudeIntegration::postToolDispatch(");
    // ANTS-5072 — the pipeline's transforms, split out of finishToolDispatch.
    const std::string transformMarker =
        "ClaudeIntegration::ReplyTransform ClaudeIntegration::transformReply(";
    const std::string transform = bodyAfter(ci, transformMarker);
    const std::string teardown =
        bodyAfter(ci, "void ClaudeIntegration::shutdownDispatchWorker() {");
    // ANTS-4932 § 2.3 — the factory is the free function mcp::rcDelegate() in
    // src/mcptoolregistry.cpp (part of the reading set), so its body ends at
    // the column-0 brace closing that definition.
    const std::string factory = [&mw]() -> std::string {
        const size_t at = mw.find("OffThreadHandler rcDelegate(RemoteControlGetter rc,");
        if (at == std::string::npos) return {};
        const size_t end = mw.find("\n}\n", at);
        return mw.substr(at, end == std::string::npos ? std::string::npos
                                                      : end - at);
    }();

    // INV-3 — the dispatch path spins no nested QEventLoop on the GUI thread
    // (ANTS-2131 preserved). audit_run and indie_review_dispatch stay inline
    // and are locked by tests/features/socket_readyread_uaf_guard/, not here.
    expect(!dispatcher.empty(), "INV-3/onMcpConnection-found");
    expect(dispatcher.find("QEventLoop") == std::string::npos,
           "INV-3/dispatcher-has-no-nested-loop");
    expect(!factory.empty(), "INV-3/rcDelegate-factory-found");
    expect(factory.find("QEventLoop") == std::string::npos &&
               factory.find("wait()") == std::string::npos,
           "INV-3/rcDelegate-neither-pumps-nor-joins");
    // The deleted ANTS-2131 factory must not come back: under this design it
    // would be byte-for-byte rcDelegate (spec § 2.4).
    expect(mw.find("auto rcDelegateWorker =") == std::string::npos,
           "INV-3/worker-factory-stays-deleted");

    // INV-7 — the GUI thread never blocks on the dispatch worker while
    // serving a request. The teardown join is the sole exception, and it is
    // reached only from the destructor.
    // ANTS-5113 — the join goes through ants::joinRefusingMarshals, which
    // serves marshals the refused flag arrived too late to stop.
    // ANTS-5086, ANTS-7344 — every lane's worker is joined there, by one loop
    // over m_workers, and every worker is refused before any is joined (§ 2.6).
    const std::string join = "joinRefusingMarshals(w.thread)";
    expect(!teardown.empty(), "INV-7/shutdownDispatchWorker-found");
    expect(teardown.find(join) != std::string::npos, "INV-7/teardown-joins");
    {
        size_t joins = 0;
        for (size_t at = ci.find("joinRefusingMarshals("); at != std::string::npos;
             at = ci.find("joinRefusingMarshals(", at + 1))
            ++joins;
        expect(joins == 1, "INV-7/exactly-one-join-in-the-file");
        const size_t refuse    = teardown.find("setGuiMarshalRefused(w.thread, true)");
        const size_t firstJoin = teardown.find("joinRefusingMarshals(");
        const size_t refuseLoop = teardown.rfind("for (DispatchWorker &w : m_workers)", refuse);
        const size_t joinLoop   = teardown.rfind("for (DispatchWorker &w : m_workers)", firstJoin);
        expect(refuse != std::string::npos && firstJoin != std::string::npos &&
                   refuseLoop != std::string::npos && joinLoop != std::string::npos &&
                   refuse < joinLoop,
               "INV-7/every-worker-refused-before-any-join");
    }
    expect(ci.find("w.thread->wait(") == std::string::npos,
           "INV-7/no-bare-join-that-cannot-serve-marshals");
    expect(!post.empty() && post.find("->wait()") == std::string::npos &&
               post.find("joinRefusingMarshals(") == std::string::npos,
           "INV-7/postToolDispatch-does-not-join");
    expect(!finish.empty() && finish.find("->wait()") == std::string::npos &&
               finish.find("joinRefusingMarshals(") == std::string::npos,
           "INV-7/finishToolDispatch-does-not-join");
    expect(!transform.empty() && transform.find("->wait()") == std::string::npos &&
               transform.find("joinRefusingMarshals(") == std::string::npos,
           "INV-7/transformReply-does-not-join");
    expect(bodyAfter(ci, "ClaudeIntegration::~ClaudeIntegration() {")
                   .find("shutdownDispatchWorker()") != std::string::npos,
           "INV-7/destructor-runs-the-teardown");
    // ANTS-5090 — the worker is joined from ~ClaudeIntegration, and
    // RemoteControl must outlive the join. ~MainWindow deletes
    // ClaudeIntegration, then RemoteControl (ANTS-6636); creation order,
    // checked below, is the backstop if those deletes ever go.
    // rcDelegate calls m_remoteControl from the worker.
    {
        const size_t chrome = mw.find("    setupClaudeServices();");
        const size_t rc = mw.find("m_remoteControl = new RemoteControl(");
        expect(mw.find("m_claudeIntegration = new ClaudeIntegration(this)") !=
                       std::string::npos &&
                   bodyAfter(mw, "void MainWindow::setupClaudeServices() {")
                           .find("m_claudeIntegration = new ClaudeIntegration(") !=
                       std::string::npos,
               "INV-7/ClaudeIntegration-created-in-claude-services");
        expect(chrome != std::string::npos && rc != std::string::npos && chrome < rc,
               "INV-7/ClaudeIntegration-is-the-earlier-child-than-RemoteControl");
        // ANTS-6636 — m_rootProvider, which the worker's verbs read through
        // RemoteControl, is a member and dies before ~QWidget deletes the
        // children. So ~MainWindow's body deletes both, ClaudeIntegration
        // first, while the provider still lives.
        const std::string dtor = bodyAfter(mw, "MainWindow::~MainWindow() {");
        const size_t delCi = dtor.find("delete m_claudeIntegration;");
        const size_t delRc = dtor.find("delete m_remoteControl;");
        expect(delCi != std::string::npos && delRc != std::string::npos && delCi < delRc,
               "INV-7/~MainWindow-joins-the-worker-before-its-members-die");
    }

    // INV-9 — one response pipeline, shared by every path: one transformReply
    // and one finishToolDispatch (ANTS-5072). A second copy of the transforms,
    // in the dispatcher or in the worker job postToolDispatch builds, would let
    // the replies drift apart.
    {
        const auto definitions = [&ci](const std::string &marker) {
            size_t defs = 0;
            for (size_t at = ci.find(marker); at != std::string::npos;
                 at = ci.find(marker, at + 1))
                ++defs;
            return defs;
        };
        expect(definitions("void ClaudeIntegration::finishToolDispatch(") == 1,
               "INV-9/one-finishToolDispatch-definition");
        expect(definitions(transformMarker) == 1,
               "INV-9/one-transformReply-definition");
    }
    expect(transform.find("wrapMcpData(") != std::string::npos,
           "INV-9/the-wrap-lives-in-transformReply");
    expect(finish.find("wrapMcpData(") == std::string::npos,
           "INV-9/finishToolDispatch-keeps-no-wrap");
    expect(post.find("wrapMcpData(") == std::string::npos,
           "INV-9/postToolDispatch-keeps-no-wrap");
    expect(post.find("transformReply(") != std::string::npos,
           "INV-9/postToolDispatch-transforms-on-the-worker");
    expect(dispatcher.find("wrapMcpData(") == std::string::npos,
           "INV-9/dispatcher-keeps-no-second-wrap");
    expect(dispatcher.find("finishToolDispatch(ctx,") != std::string::npos,
           "INV-9/dispatcher-hands-off-to-the-pipeline");

    // INV-6 — outside a body that always runs on the GUI thread, no verb
    // reaches MainWindow except through ants::onGuiThread. The exempt set is
    // DERIVED from the registration table, never hard-coded: a verb is exempt
    // only while it is not registered off-thread (TabSpecific, registered
    // through an inline lambda, or a --remote CLI verb that is not registered
    // at all). Move one to rcDelegate and its unwrapped reads fail here.
    std::set<std::string> offThreadCmds;
    {
        for (const auto &m : ants_test::srcMatches(mw,
                 R"RX(registerToolProvider\("[^"]+",\s*ClaudeIntegration::CallerCwdContract::(\w+),\s*rcDelegate\(rc, &RemoteControl::(\w+)(?:,\s*ClaudeIntegration::DispatchLane::\w+)?\))RX")) {
            if (m.groups[1] != "TabSpecific")
                offThreadCmds.insert(m.groups[2]);
        }
        expect(!offThreadCmds.empty(), "INV-6/registration-table-parsed");
        // ANTS-5086 — a lane argument must not drop a verb out of the set.
        expect(offThreadCmds.count("cmdRoadmapMigrate") == 1,
               "INV-6/lane-argument-still-parsed");
    }

    // INV-20 (ANTS-5086, widened by ANTS-5464, ANTS-5096, ANTS-6399 and
    // ANTS-7344) — among the registration table's lane-naming registrations,
    // each lane holds exactly these verbs. `trace`, on Bulk, is registered
    // elsewhere (registerMcpdOnlyVerbs). The read lane's list is INV-24's too.
    const std::map<std::string, std::set<std::string>> laneVerbs = {
        {"Bulk", {"roadmap_migrate", "focused_test", "mutation_probe", "ci_report",
                  "indie_review_partition", "github_file"}},
        {"Verify", {"verify_changes"}},
        {"Read", {"workspace_search", "cited_by", "file_outline", "read_log", "command_history",
                  "read_region", "read_regions", "session_load"}},
    };
    for (const auto &[lane, verbs] : laneVerbs) {
        std::set<std::string> found;
        for (const auto &m : ants_test::srcMatches(mw,
                 R"RX(registerToolProvider\("([^"]+)",[^;]*?DispatchLane::(\w+)\)\);)RX"))
            if (m.groups[2] == lane) found.insert(m.groups[1]);
        expect(found == verbs, "INV-20/each-lane-holds-exactly-its-verbs", lane);
    }

    // INV-24 (ANTS-7344) — a read-lane verb runs beside others of its kind, so
    // its body reads no RemoteControl member but m_roots and the test-only
    // overrides (§ 2.11). The scrape sees the body, not the helpers it calls.
    {
        const std::string rcAll = ants_test::slurpSourceList(ANTS_RC_SOURCES);
        const std::set<std::string> allowed = {"m_roots", "m_rgStdoutCapOverride",
                                               "m_searchTimeoutForced"};
        const std::map<std::string, std::string> readCmds = {
            {"workspace_search", "cmdWorkspaceSearch"}, {"cited_by", "cmdCitedBy"},
            {"file_outline", "cmdFileOutline"}, {"read_log", "cmdReadLog"},
            {"command_history", "cmdCommandHistory"},
            {"session_load", "cmdSessionLoad"},
            {"read_region", "cmdReadRegion"}, {"read_regions", "cmdReadRegions"}};
        std::set<std::string> scanned;
        for (const auto &entry : readCmds) scanned.insert(entry.first);
        expect(scanned == laneVerbs.at("Read"), "INV-24/every-read-verb-has-a-body-to-scan");
        for (const auto &[verb, cmd] : readCmds) {
            const std::string body =
                bodyAfter(rcAll, "QJsonDocument RemoteControl::" + cmd + "(");
            expect(!body.empty(), "INV-24/read-verb-body-found", cmd);
            for (const auto &m : ants_test::srcMatches(body, R"RX(\b(m_\w+))RX"))
                expect(allowed.count(m.groups[1]) == 1,
                       "INV-24/read-verb-reads-only-allowed-members",
                       cmd + " reads " + m.groups[1]);
        }
    }

    // INV-21 (ANTS-5086) — each writer takes its shared hold before its first
    // return, so before any refusal and any write (§ 2.10).
    {
        const std::string rcAll = ants_test::slurpSourceList(ANTS_RC_SOURCES);
        const auto holdsFirst = [&](const std::string &hay, const std::string &marker,
                                    const std::string &firstWrite) {
            const std::string body = bodyAfter(hay, marker);
            const size_t hold = body.find("RoadmapWriteHold");
            const size_t write = body.find(firstWrite);
            return !body.empty() && hold != std::string::npos &&
                   (write == std::string::npos || hold < write);
        };
        expect(holdsFirst(rcAll, "QJsonDocument RemoteControl::cmdRoadmapLog(const QJsonObject &req) {",
                          "return "),
               "INV-21/roadmap_log-holds");
    }

    // INV-25 (ANTS-7425) — the terminal's root provider reads MainWindow only
    // inside ants::onGuiThread. rootprovider.h requires a provider callable
    // from any thread, and the off-thread verbs that resolve caller_cwd
    // through it, caller_cwd_info among them, rely on that.
    {
        const size_t at = mw.find("class MainWindowRootProvider final");
        const size_t end = at == std::string::npos ? at : mw.find("\n};\n", at);
        expect(end != std::string::npos, "INV-25/MainWindowRootProvider-found");
        if (end != std::string::npos) {
            const std::string cls = mw.substr(at, end - at);
            std::vector<std::pair<size_t, size_t>> marshalled;
            for (size_t g = cls.find("onGuiThread("); g != std::string::npos;
                 g = cls.find("onGuiThread(", g + 1)) {
                const size_t o = cls.find('(', g);
                marshalled.emplace_back(o, callEnd(cls, o));
            }
            size_t reads = 0;
            for (const auto &m : ants_test::srcMatches(cls, R"RX(\b(?:m_)?w->\w+)RX")) {
                bool wrapped = false;
                for (const auto &sp : marshalled)
                    if (m.pos > sp.first && m.pos < sp.second) { wrapped = true; break; }
                expect(wrapped, "INV-25/root-provider-read-must-be-marshalled",
                       m.groups[0].c_str());
                ++reads;
            }
            expect(reads > 0, "INV-25/root-provider-reads-found");
        }
    }

    // Matches the arrow, not a list of accessor names, so a NEW MainWindow
    // accessor cannot be added without this test noticing.
    for (const std::string &path : rcSourcePaths()) {
        const std::string src = ants_test::slurpFile(path);
        expect(!src.empty(), "INV-6/load", baseName(path).c_str());
        if (src.empty()) continue;

        std::vector<std::pair<size_t, size_t>> marshalled;
        for (size_t at = src.find("onGuiThread("); at != std::string::npos;
             at = src.find("onGuiThread(", at + 1)) {
            const size_t open = src.find('(', at);
            marshalled.emplace_back(open, callEnd(src, open));
        }
        const std::vector<Def> defs = definitions(src);

        for (const auto &m : ants_test::srcMatches(
                 src, R"RX(\b(m_main|main)->[A-Za-z_]+)RX")) {
            const size_t at = m.pos;
            bool wrapped = false;
            for (const auto &span : marshalled)
                if (at > span.first && at < span.second) { wrapped = true; break; }
            if (wrapped) continue;

            std::string owner;
            for (const auto &d : defs) {
                if (d.offset > at) break;
                owner = d.cmd;
            }
            const bool exempt = !owner.empty() && !offThreadCmds.count(owner);
            const std::string where =
                baseName(path) + ":" + (owner.empty() ? "<free function>" : owner);
            expect(exempt, "INV-6/MainWindow-read-must-be-marshalled",
                   where.c_str());
        }
    }


    // INV-11 — ANTS-4682. INV-6's scrape covers remotecontrol*.cpp and matches
    // `m_main->`. An INLINE handler lives in mainwindow.cpp and reaches
    // MainWindow through its OWN members, which that scrape cannot see — so
    // the moment an inline verb is registered off-thread (ANTS-4682 moved
    // six), an unmarshalled member read there is INV-6's defect with no guard
    // on it. Derived, not listed: the subject is every OffThreadHandler{ registration
    // in this file, so moving one more inline verb off-thread enrols it here.
    // Passing a bare `this` to an already-marshalled free function
    // (ants::resolveCallerCwdRoot) is not a member read and is not matched.
    {
        // Segment the file by the registration statements themselves rather
        // than paren-matching a call: callEnd() skips ' as a char literal, so
        // an apostrophe in a comment inside a handler body ("the caller's
        // cwd") opens a literal that never closes and the span runs off into
        // unrelated code. A segment also ends with its function, so the
        // LAST registration, which has no following one to stop at, never
        // reaches the rcDelegate factory's own OffThreadHandler{ — that is a factory
        // definition, not a registration, and carries no verb name.
        size_t seen = 0;
        for (const std::string &seg : registrationSegments(mw)) {
            const size_t rc = seg.find("OffThreadHandler{");
            if (rc == std::string::npos) continue;
            ants_test::SrcMatch nm;
            if (!ants_test::srcFirst(seg, R"RX(registerToolProvider\("([^"]+)")RX", &nm))
                continue;  // not a registration
            const std::string verb = nm.groups[1];

            std::vector<std::pair<size_t, size_t>> marshalled;
            for (size_t g = seg.find("onGuiThread("); g != std::string::npos;
                 g = seg.find("onGuiThread(", g + 1)) {
                const size_t o = seg.find('(', g);
                marshalled.emplace_back(o, callEnd(seg, o));
            }

            // Scan only the HANDLER, so the registration's own
            // `m_claudeIntegration->` receiver is not itself a finding.
            for (const auto &m : ants_test::srcMatches(seg.substr(rc),
                                                       R"RX(\bm_[A-Za-z_]+)RX")) {
                const size_t off = rc + m.pos;
                bool wrapped = false;
                for (const auto &sp : marshalled)
                    if (off > sp.first && off < sp.second) { wrapped = true; break; }
                expect(wrapped,
                       "INV-11/off-thread-inline-member-read-must-be-marshalled",
                       (verb + ":" + m.groups[0]).c_str());
            }
            ++seen;
        }
        expect(seen > 0, "INV-11/off-thread-inline-registrations-found");
    }

    // INV-13 — ANTS-2132 § 2.7. RemoteControl::routeRunsOnDispatchWorker is
    // true exactly for the dispatch() routes whose cmd* an off-thread MCP twin
    // calls: a handler registered through the OffThreadHandler overload, by
    // rcDelegate or a OffThreadHandler{ lambda, with a contract other than
    // TabSpecific. Both sides are derived, so a route or a registration that
    // changes on one side only fails here.
    {
        // The rcDelegate half is INV-6's offThreadCmds. Add the OffThreadHandler{
        // lambdas, segmented by registration statement as INV-11 does.
        std::set<std::string> twinCmds = offThreadCmds;
        for (const std::string &seg : registrationSegments(mw)) {
            if (seg.find("registerToolProvider(") == std::string::npos ||
                seg.find("OffThreadHandler{") == std::string::npos)
                continue;
            ants_test::SrcMatch contract;
            if (!ants_test::srcFirst(seg, R"RX(CallerCwdContract::(\w+))RX", &contract) ||
                contract.groups[1] == "TabSpecific")
                continue;
            for (const auto &m : ants_test::srcMatches(
                     seg, R"RX((?:m_remoteControl|rc\(\))->(cmd\w+)\()RX"))
                twinCmds.insert(m.groups[1]);
        }

        std::string rc;
        for (const std::string &path : rcSourcePaths())
            rc += ants_test::slurpFile(path);
        const std::string routes = bodyAfter(
            rc, "QJsonDocument RemoteControl::dispatch(const QJsonObject &req) {");
        const std::string routeSet = bodyAfter(
            rc, "bool RemoteControl::routeRunsOnDispatchWorker(const QString &cmd) {");
        expect(!routes.empty(), "INV-13/dispatch-found");
        expect(!routeSet.empty(), "INV-13/routeRunsOnDispatchWorker-found");

        // A route maps to the cmd* its branch returns first. A branch whose
        // first return is not a cmd* call, like the e2e gate's refusal, maps to
        // none.
        std::set<std::string> eligible;
        for (const auto &m : ants_test::srcMatches(
                 routes, R"RX(cmd == QLatin1String\("([^"]+)"\))RX")) {
            const size_t ret = routes.find("return ", m.pos + m.len);
            if (ret == std::string::npos) continue;
            const std::string tail = routes.substr(ret, 80);
            ants_test::SrcMatch called;
            if (ants_test::srcFirst(tail, R"RX(^return (cmd\w+)\()RX", &called) &&
                twinCmds.count(called.groups[1]))
                eligible.insert(m.groups[1]);
        }
        std::set<std::string> listed;
        for (const auto &m : ants_test::srcMatches(
                 routeSet, R"RX(QStringLiteral\("([^"]+)"\))RX"))
            listed.insert(m.groups[1]);

        expect(!eligible.empty(), "INV-13/eligible-routes-found");
        for (const std::string &r : eligible)
            expect(listed.count(r) == 1, "INV-13/eligible-route-missing-from-set",
                   r.c_str());
        for (const std::string &r : listed)
            expect(eligible.count(r) == 1, "INV-13/set-names-an-ineligible-route",
                   r.c_str());
    }

    EXPECT_EQ(0, expect_failures());
}

// INV-11 (ANTS-5633) — a registration's segment ends with the function it is
// in. Why this exists: the last registration of a function ran on into
// whatever followed, so the scan read the next definition's OffThreadHandler{ as that
// verb's handler.
TEST(McpVerbOffthreadGuard, Inv11LastRegistrationStopsAtItsFunctionEnd) {
    const std::string text =
        "void Host::registerVerbs() {\n"
        "    m_claudeIntegration->registerToolProvider(\"first\",\n"
        "        OffThreadHandler{[this](const QJsonObject &) { return m_one; }});\n"
        "    m_claudeIntegration->registerToolProvider(\"last\",\n"
        "        delegateFor(&Rc::cmdLast));\n"
        "}\n"
        "\n"
        "OffThreadHandler makeDelegate(Getter rc) {\n"
        "    return OffThreadHandler{[rc] { return m_notAVerbsRead; }};\n"
        "}\n";
    const std::vector<std::string> segs = registrationSegments(text);
    ASSERT_EQ(segs.size(), 2u);
    EXPECT_NE(segs[0].find("m_one"), std::string::npos) << segs[0];
    EXPECT_NE(segs[1].find("cmdLast"), std::string::npos) << segs[1];
    EXPECT_EQ(segs[1].find("OffThreadHandler{"), std::string::npos)
        << "the segment of \"last\" must end at registerVerbs()'s closing "
           "brace; it holds the next definition's OffThreadHandler{:\n" << segs[1];
    EXPECT_EQ(segs[1].find("m_notAVerbsRead"), std::string::npos) << segs[1];
}
