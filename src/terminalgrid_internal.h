#pragma once

// Private to terminalgrid.cpp and terminalgrid_images.cpp, the two halves
// of TerminalGrid's implementation. Not for any other file.

#include <cstddef>
#include <cstdio>

// ANTS-1792 — C++20 __VA_OPT__ instead of the GNU `, ##__VA_ARGS__`
// comma-elision extension (clang -Wgnu-zero-variadic-macro-arguments).
// ANTS-5076 — the opt-in SGR log is buffered (no flush per line, it ran once
// per underlined character) and stops growing past kDebugSgrLogCapBytes.
static constexpr long kDebugSgrLogCapBytes = 32L * 1024 * 1024;
// ANTS-7177 — a size_t MiB, so byte arithmetic with it never widens an int
// product.
constexpr size_t kMiB = size_t{1024} * 1024;
#define DBGLOG(fmt, ...) do { if (m_debugLog && m_debugFile && ftell(m_debugFile.get()) < kDebugSgrLogCapBytes) { fprintf(m_debugFile.get(), fmt "\n" __VA_OPT__(,) __VA_ARGS__); } } while(0)
