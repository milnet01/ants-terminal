// ANTS-5734 — see traceverb.h.

#include "trace/traceverb.h"

#include "resolvedroot.h"
#include "runtraceverb.h"
#include "secretrequests.h"
#include "sessionprocesses.h"

#include <QJsonDocument>

#include <utility>

namespace mcp {

namespace {

QString compactJson(const QJsonObject &reply) {
    return QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact));
}

// ANTS-7223 — answers later, so the wait for the user holds no thread.
void registerRequestSecret(ToolSink &sink, const RegistryHost &host,
                           std::shared_ptr<SecretRequests> secrets) {
    if (!secrets) secrets = std::make_shared<SecretRequests>();
    DeferredToolHandler handler = [roots = host.roots, secrets = std::move(secrets)](
                                      const QJsonObject &args, std::function<bool(QString)> reply) {
        QJsonObject refused;
        const QString cwd =
            ants::requiredCallerCwd(roots, args, QStringLiteral("request_secret"), &refused);
        if (cwd.isEmpty()) {
            reply(compactJson(refused));
            return;
        }
        secrets->ask(RunTraceVerb::projectRootFor(cwd), args,
                     [reply = std::move(reply)](const QJsonObject &answer) {
                         return reply(compactJson(answer));
                     });
    };
    sink.registerToolProvider("request_secret", CallerCwdContract::Required, std::move(handler));
}

// ANTS-5172 — stopping waits for processes to end, so the Bulk lane.
void registerProcesses(ToolSink &sink, const RegistryHost &host) {
    OffThreadHandler handler;
    handler.lane = DispatchLane::Bulk;
    handler.fn = [roots = host.roots](const QJsonObject &args) -> QString {
        QJsonObject reply;
        const QString cwd = ants::requiredCallerCwd(roots, args, QStringLiteral("processes"), &reply);
        if (!cwd.isEmpty()) {
            sessionprocs::Env env;
            env.sessionId = qEnvironmentVariable("CLAUDE_CODE_SESSION_ID");
            reply = sessionprocs::serve(args, RunTraceVerb::projectRootFor(cwd), env);
        }
        return compactJson(reply);
    };
    sink.registerToolProvider("processes", CallerCwdContract::Required, std::move(handler));
}

}  // namespace

void registerMcpdOnlyVerbs(ToolSink &sink, const RegistryHost &host, trace::Env env,
                           std::shared_ptr<SecretRequests> secrets) {
    // § 2.1 — a cold parse holds its thread for seconds, so the Bulk lane:
    // the shared worker's other verbs do not queue behind it.
    OffThreadHandler handler;
    handler.lane = DispatchLane::Bulk;
    handler.fn = [roots = host.roots, env = std::move(env)](const QJsonObject &args) -> QString {
        // An empty caller_cwd is the dispatcher's refusal (Required).
        QJsonObject reply;
        const QString cwd = ants::requiredCallerCwd(roots, args, QStringLiteral("trace"), &reply);
        if (!cwd.isEmpty())
            reply = trace::serve(args, RunTraceVerb::projectRootFor(cwd), env);
        return compactJson(reply);
    };
    // A plain literal, as mcptoolregistry.cpp writes its names:
    // mcp_provider_registry INV-8b greps for registerToolProvider("trace".
    sink.registerToolProvider("trace", CallerCwdContract::Required, std::move(handler));
    registerRequestSecret(sink, host, std::move(secrets));
    registerProcesses(sink, host);
}

}  // namespace mcp
