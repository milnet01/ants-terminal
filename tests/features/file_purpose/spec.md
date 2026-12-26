# Feature: one line saying what each file is for

ANTS-4914. The line is the first sentence of the comment a file opens with, so
it is written once, in the file, and cannot drift from a second copy.
`codebase_index` and the File Map window show it; `src/filepurpose.{h,cpp}`
makes it.

## Invariants

**INV-1 — the line is words, not marks.** Comment marks, rules such as
`=====`, the file's own name and a leading item id are left out. Only the first
sentence is kept, with a capital, and a long one is cut at a word.

**INV-2 — a licence or an editor line is not a purpose.** The next paragraph of
the opening comment is used instead. A Doxygen `@brief` is the purpose.

**INV-3 — code ends the search.** A comment after the first line of code
describes that code, not the file. A header guard, `#pragma once`, GLSL's
`#version` and YAML's `---` are not code here.

**INV-4 — a source with no line of its own takes its header's.** So does one
that only says "implementation" or "see a.h".

**INV-5 — every file in this project's `src/` has a line.** A new file without
an opening comment fails here.

## Not tested

Which files `codebase_index` and the File Map cover: their own specs say.
