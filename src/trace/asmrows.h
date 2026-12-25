// ANTS-6779 — trace's rows for a NASM source file. NASM is one statement per
// line, so a line reader finds what a grammar would: no query file, no parse
// errors, no timeout.

#pragma once

#include "trace/extract.h"

#include <QByteArray>

#include <memory>

namespace trace {

// Part of the row cache's key. Change it when readAsmRows() reads a file
// differently.
constexpr const char *kAsmReaderVersion = "asm-reader-1";

// Definitions: a label outside a macro (function in a code section, variable
// in a data one or before a data directive), `equ` and `%assign` (constant),
// `%macro` and the `%define` family (macro), `struc` (type), and `extern` as
// a declaration. Calls: the target of `call`, a jump or `loop`, and the first
// word of any other instruction line, which is how a macro is used. A local
// label (`.name`) is neither.
std::shared_ptr<const FileRows> readAsmRows(const QByteArray &text);

}  // namespace trace
