#pragma once

// ANTS-7890 — a throwaway --e2e instance stops when the process that launched
// it dies. tools/e2e/run.sh reaps its instances in an EXIT trap, which a
// SIGKILL of the run skips; without this the instance runs on, holding a PTY.

#include <csignal>

#include <sys/prctl.h>
#include <unistd.h>

namespace ants {

// Ask the kernel to send this process SIGTERM when its parent exits. Returns
// false when the parent was already gone by the time the request took effect,
// so the caller should exit at once.
inline bool dieWithParent() {
    const pid_t parent = ::getppid();
    if (::prctl(PR_SET_PDEATHSIG, SIGTERM) != 0)
        return true;   // not supported here: keep running, as before
    // A parent that died before the request is no longer our parent.
    return ::getppid() == parent;
}

}  // namespace ants
