// ANTS-1005 — libFuzzer target over VtParser and TerminalGrid. Build with
// tools/fuzz-terminal.sh; what it checks is in terminal_input_check.h.

#include "terminal_input_check.h"

#include <clocale>
#include <cstdio>
#include <cstdlib>

extern "C" int LLVMFuzzerInitialize(int *, char ***) {
    TerminalGrid::ensureUtf8CType();
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    const std::string wrong = ants_fuzz::checkInput(data, size);
    if (!wrong.empty()) {
        std::fprintf(stderr, "terminal fuzz: %s\n", wrong.c_str());
        std::abort();
    }
    return 0;
}
