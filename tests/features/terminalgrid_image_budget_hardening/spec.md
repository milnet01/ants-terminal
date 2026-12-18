# Inline-image budget + iTerm2 base64 hardening (ANTS-1828 / ANTS-1829 / ANTS-2119)

Indie-review findings in the TerminalGrid inline-image paths (#6: budget +
iTerm2 base64; 2026-06-11 terminalgrid M2: the Kitty graphics path).

## Invariants

- **INV-1** (ANTS-1828) `recomputeImageBudget` sums `m_savedMainInlineImages` (the
  saved other-buffer images held across a 1049 alt-screen swap) in addition to
  `m_inlineImages` + `m_kittyImages`. Omitting them let a program breach the
  256 MB per-terminal cap ~2× by filling both the main and alt buffers.
- **INV-2** (ANTS-1829) `handleOscImage` bounds the iTerm2 base64 input BEFORE
  decoding and uses the strict decoder
  (`fromBase64Encoding` + `AbortOnBase64DecodingErrors`), matching the OSC 52 /
  SetUserVar discipline — not the permissive, uncapped `fromBase64`.
- **INV-3** (ANTS-2119 M2) the Kitty graphics path (`handleApc`) strict-decodes
  its base64 too (`fromBase64Encoding` + `AbortOnBase64DecodingErrors`), not the
  non-strict `fromBase64(base64Data)` it used before, which silently skipped
  invalid bytes and fed a garbage-prefixed stream to the image loader /
  raw-pixel `.copy()`. A failed decode leaves the image null → the existing
  ENODATA Kitty-protocol response fires.
- **INV-4** (ANTS-1061) both handlers strict-decode through
  `inlineimage::decodeBase64Strict` in `src/inlineimagedecode.cpp`, which uses
  `fromBase64Encoding` + `AbortOnBase64DecodingErrors`. `VtStream`'s parse
  worker decodes the same payloads ahead of the grid, through the same helper
  and, for iTerm2, behind the same `kMaxInlineImageB64Bytes` bound.

## Test

Source-grep conformance against `src/terminalgrid.cpp` (the budget),
`src/terminalgrid_images.cpp` (the iTerm2 and Kitty decoders) and
`src/inlineimagedecode.cpp` (mirrors
`image_bomb_png_header_peek` — a live image test would either pass silently or
hang CI; the regression class is "a future edit drops the guard").
