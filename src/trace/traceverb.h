// ANTS-5734 § 2.1, § 2.8 — registers the verbs only ants-mcpd serves:
// `trace`, whose engine (ants_trace_lib) ants-terminal does not link,
// `request_secret` (ANTS-7223), which runs a program of its own, and
// `processes` (ANTS-5172), which finds its session among its own parents. The
// terminal never calls this, so its tools/list has none of them (INV-13).
// Contract: docs/specs/ANTS-5734-trace-verb.md.

#pragma once

#include "mcptoolregistry.h"
#include "trace/trace.h"

#include <memory>

class SecretRequests;

namespace mcp {

// `env` carries what the engine needs from the host beyond the arguments:
// ants-mcpd binds its roadmap read to RemoteControl::roadmapBulletsForTrace.
// `secrets` answers request_secret; ants-mcpd passes its own, so that it can
// close the windows. Without one, the verb gets its own.
void registerMcpdOnlyVerbs(ToolSink &sink, const RegistryHost &host,
                           trace::Env env = {},
                           std::shared_ptr<SecretRequests> secrets = {});

}  // namespace mcp
