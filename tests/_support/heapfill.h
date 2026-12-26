#pragma once

// ANTS-6915 — openSUSE's build machines set MALLOC_PERTURB_ (package
// aaa_base-malloccheck), so glibc overwrites every block it allocates or
// frees. A string grown one character at a time, as Qt's HTML reader does,
// then costs the whole block per character, and a test of a large input runs
// past ctest's time limit.

#include <cstdlib>
#ifdef __GLIBC__
#include <malloc.h>
#endif

namespace ants_test {

// Turn the fill off for the rest of this process. Only for a test that is too
// slow with it: everywhere else it finds real memory bugs.
inline void stopHeapFill() {
#ifdef __GLIBC__
    mallopt(M_PERTURB, 0);
#endif
}

}  // namespace ants_test
