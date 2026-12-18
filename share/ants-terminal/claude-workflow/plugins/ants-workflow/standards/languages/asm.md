<!-- ants-language-asm: 1 -->
# Assembly — language notes

Read alongside `../coding.md`, which holds the language-agnostic rules.
This file covers only what is specific to assembly.

## Scope

**It covers NASM syntax for x86-64 Linux, with the System V calling
convention.** That is the first assembly project here (a project, 2026-11-15).
Another assembler (GAS, MASM) or another CPU gets its spellings added here
when a project needs them. Until then, ask the same questions of that
target's own convention.

## Version floor

**NASM 3.02.** a project builds with it (2026-11-15). A file can refuse an
older assembler itself:

```nasm
%if __?NASM_VERSION_ID?__ < 0x03020000
%error "NASM 3.02 or later required"
%endif
```

## Casing

The default where a project has not chosen otherwise:

- Instructions, registers and directives in lowercase: `mov rax, rdi`.
- `snake_case` for labels, functions and data.
- A dot for a label local to its function: `.loop`, `.error`.
- `SCREAMING_SNAKE` for a constant (`equ`, `%define`).
- One casing for macros, recorded with the project's other choices.

## Idioms

- **`default rel` at the top of every file.** Without it, `[label]` is an
  absolute address, and a position-independent link fails.
- **Name every number.** A system call number, a flag or a struct offset
  gets an `equ`: `SYS_write equ 1`, not `mov eax, 1`.
- **Lay out a record with `struc` and `endstruc`**, not offsets written by
  hand. A changed field then moves every use with it.
- **Let the assembler count lengths:** `msg_len equ $ - msg`.
- **Export only what another file calls.** `global` for those, `extern`
  for what a file uses from another; every other label stays file-local.
- **Mark the stack non-executable** in every file:
  `section .note.GNU-stack noalloc noexec nowrite progbits`. Without it,
  the linked program carries no `GNU_STACK` header, and the stack's
  permission is left to the kernel's default. With it, the header says
  `RW`. Checked 2026-11-15 with GNU `ld` 2.47 and `readelf -lW`.
- **Read-only data goes in `.rodata`**, not `.data`.

## Spellings of the general rules

`coding.md` states these as concepts; here is how they are written in
assembly.

- **A function's contract is its header comment** (`coding.md` § 3).
  Assembly has no types or signatures, so the comment above each function
  says: what each input register holds, what comes back and where, which
  registers and memory it changes, and what an error looks like.
- **The calling convention** (System V, x86-64). Arguments in `rdi`, `rsi`,
  `rdx`, `rcx`, `r8`, `r9`; the result in `rax`. A function restores
  `rbx`, `rbp` and `r12` to `r15` before it returns. `rsp` is a multiple
  of 16 just before a `call`. The direction flag is clear on entry and on
  return.
- **System calls.** The number goes in `rax`, arguments in `rdi`, `rsi`,
  `rdx`, `r10`, `r8`, `r9`. `syscall` overwrites `rcx` and `r11`. A result
  from -4095 to -1 is an error, `-errno`.
- **Check every result** (`coding.md` § 2). After a system call, test for
  the error range before using the result: `cmp rax, -4095` then
  `jae .error`. A wrapper that returns the kernel's result unchanged
  leaves that check to its caller, and its header comment says so.
- **Bound before you index** (`security.md`). A length or offset read from
  outside, such as a file, the kernel or another program, is compared
  against its buffer before it is used as an address.

## Traps

- **Writing a 32-bit register clears the upper half of its 64-bit
  register; writing an 8- or 16-bit one does not.** `mov eax, 1` sets all
  of `rax`; `mov al, 1` leaves the rest of `rax` as it was.
- **A `call` pushes 8 bytes.** On entry to a function `rsp` is 8 off a
  multiple of 16, so a function that calls another must adjust by an odd
  multiple of 8 first.
- **`r10`, not `rcx`, is a system call's fourth argument.** The function
  convention uses `rcx` there, so code moved between the two breaks.
- **The 128 bytes below `rsp` (the red zone) are free only to a leaf
  function**, one that makes no call. A signal handler does not touch them
  in user space; a `call` does.

## Tests

`testing.md` holds the rules. Two spellings:

- **A function that keeps the System V convention can be called from a C
  or C++ test**, through an `extern` declaration. That tests it alone.
- **A program with no such function is tested through its own interface**:
  its arguments, output and exit code, run by the project's test runner.

## Tooling

- `nasm -w+all -w-reloc-rel-dword -f elf64` turns on every useful warning.
  `check-code` runs it. Under `default rel`, `reloc-rel-dword` fires on every
  correct cross-section data reference (NASM 3.02, 2026-11-16).
- `nasm -g -F dwarf` adds debug information for `gdb`.
- `objdump -d -M intel <file>` shows what was assembled, in Intel syntax.

## What checks this

**Only the stack and version-floor rows were measured** (2026-11-15). The
stack row used GNU `as` and `ld`. Every other row states a
tool's documented purpose, not a run against a case.

| Rule | What catches a breach |
|------|----------------------|
| Version floor — NASM 3.02 | **nothing** unless the file carries the `%if` check above, or the build pins the version. With NASM 3.02 the check passed; raised to 3.03, it stopped the build with its error (2026-11-15) |
| Casing | **nothing.** NASM accepts any casing |
| `default rel`, named numbers, `struc`, `$ - label`, `global` only where called | **nothing.** Each is a choice a working program makes either way; the absolute-address case fails at link time only for a position-independent build |
| Non-executable stack | **nothing** at build time: GNU `ld` 2.47 linked a file without the note silently (2026-11-15). `readelf -lW <program> \| grep GNU_STACK` shows it: no line, or `RWE`, is a breach |
| The header comment states the contract | **nothing.** `review-code`'s brief asks for it |
| The calling convention and system call registers | **nothing** at build time. `review-code`'s brief asks each question; a C test that calls the function catches a register it fails to restore only if the test checks that register |
| Check every result; bound before indexing | **nothing** at build time. `review-code` asks; a test with a failing call or an oversized length catches it |
| 32-bit and 8-bit register writes, `call` alignment, `r10`, the red zone | **nothing.** Each assembles cleanly when wrong |
