# Feature contract — smaller terminal-grid fixes from the 2026-11-06 reviews

ANTS-6653. Each invariant is one row of
`docs/reviews/close-findings-2026-11-06.md` (§ Other bugs); the row number
follows the invariant.

## Invariants

- **INV-1** (row 10). A CSI carrying a private marker or intermediate acts
  only where the grid handles that marker: `CSI ? Pi;Pa;Pv S` does not
  scroll and `CSI ? Pm r` does not set the scroll region. `CSI ? J` and
  `CSI ? K` still erase, as ED and EL do.
- **INV-2** (row 11). A DCS is Sixel only when it opens `[0-9;]*q`;
  XTGETTCAP (`DCS + q … ST`) places no image.
- **INV-3** (row 12). A Kitty graphics command gets a reply only when it
  carries `i=` or `I=`. `q=1` suppresses the OK reply; `q=2` suppresses
  the error reply too.
- **INV-4** (row 15). Entering the alternate screen leaves no cell marked
  wide or wide-continuation, and no row marked soft-wrapped.
- **INV-5** (row 16). On a width-change reflow, blank rows at the bottom
  are dropped before any content row is pushed into scrollback.
- **INV-6** (row 20). DCH and ICH move OSC 8 links with their text and drop
  the link the edit splits. DCH breaks a wide pair one of whose halves it
  deletes.
- **INV-7** (row 22). A truncated OSC 1337 payload is refused, as OSC 8
  and OSC 52 are.
- **INV-8** (row 23). A prompt region whose output starts on line 0 reports
  its output from line 0.
- **INV-9** (row 24). Kitty `a=d`: `d=a` and `d=i` remove placements and
  keep the image data; `d=A` and `d=I` also free it.
- **INV-10** (row 25). The main and alternate screens each have their own
  Kitty keyboard flag stack; the alternate one starts empty.
- **INV-11** (row 26). OSC 9 with a ConEmu subcommand (1 to 12, then `;` or
  the end) raises no desktop notification. `OSC 9;42` still does.
- **INV-12** (row 27). An iTerm2 `width=` or `height=` that is not a bare
  number of cells (`100px`, `50%`, `auto`) leaves the default size.
- **INV-13** (row 28). Under DECOM, CPR reports the row relative to the
  scroll region's top.
- **INV-14** (rows 29, 1296). RIS keeps the SGR debug log on, with its file
  handle, and keeps the scrollback-insert pause the widget set.
- **INV-15** (row 19). An inline image with no named format decodes only
  from a PNG, JPEG or GIF signature; other bytes never reach Qt's format
  detection.
- **INV-16** (ANTS-7034). Kitty `a=d` also takes `d=c` (the cursor's
  cell), `d=p` (cell `x`,`y`), `d=q` (that cell at z-index `z`), `d=x`
  (column `x`), `d=y` (row `y`), `d=z` (z-index `z`) and `d=r` (image
  ids `x` to `y`), each counting a placement's cells from the cell size the
  widget reports. The uppercase form also frees the data of each image left
  with no placement. `d=f` is not handled.
- **INV-17** (ANTS-7035). A Kitty transmission naming its image by number
  (`I=`) alone stores it under an id no image or placement holds, and the
  reply carries both: `i=<id>,I=<number>`. Any other command naming only
  `I=` acts on the newest image with that number; `d=n` and `d=N` delete
  it. `i=` and `I=` together get `EINVAL`.
- **INV-18** (ANTS-7232). A Kitty placement given only `c=` or only `r=`
  takes the other side from the image's aspect ratio, in whole cells
  rounded up, using the cell size the widget reports. Until the widget has
  reported one, such an image keeps its pixel size.
- **INV-19** (ANTS-7234). A Kitty reply to a command that gives a non-zero
  `p=` carries it after `i=` and `I=`: `i=<id>,p=<placement>;OK`.
- **INV-20** (ANTS-7257). A reset (`ESC c`) keeps the cell size the widget
  reported, so INV-18's sizing still works after it.
- **INV-21** (ANTS-7257). An erase (ECH, EL) that takes one half of a wide
  character clears the other half, at either edge.
- **INV-22** (ANTS-8047). A wrap left pending by a character in the last
  column ends only when the cursor moves or text is erased or edited. Colour,
  a charset, a mode, a report, BEL and the end of a string (`ESC \`) keep it,
  and saving and restoring the cursor carries it. Switching the screen or
  DECAWM ends it.
- **INV-23** (ANTS-8043). An inline image moves with the text it was placed on:
  through a scroll, a line insert or delete, the scrollback and a resize. It
  goes when that text is erased, leaves a scroll region or the alternate
  screen, or drops out of the scrollback.
- **INV-24** (ANTS-8044). After an image the cursor is past it, and the screen
  scrolls when it has to. Sixel: same column, on the row of its last line of
  pixels, or one lower when the data ends with `-`. Kitty: the cell after its
  last row, or unmoved with `C=1`. iTerm2: the start of the line below.
- **INV-25** (ANTS-8045). A Kitty query (`a=q`) gets the reply its transmission
  would, and stores nothing. A medium other than `d`, `f` or `t` gets `EINVAL`.
- **INV-26** (ANTS-8049). `ESC ( 0` and `ESC ) 0` select DEC line drawing for
  G0 and G1, SO and SI choose between them, and `_` to `~` then print as
  xterm's box characters. DECSC and DECRC carry it; DECSTR and RIS end it.
- **INV-27** (ANTS-8067). Prompt regions stay in line order. An erase drops the
  finished prompts on the rows it clears, and a new prompt drops any left below
  it. The start of the last command's output follows its text through eviction
  and a re-wrap.
- **INV-28** (ANTS-8067). The column a wide character leaves empty when it wraps
  is not text: a re-wrap drops it. A printed space there is kept.
- **INV-29** (ANTS-8067). A link covers its last character at the right edge,
  ends when the screen is switched, and is stored once however often its
  trigger matches.
- **INV-30** (ANTS-8067). DA1 lists Sixel, and `CSI ? 996 n` answers `997;1`
  for a dark background or `997;2` for a light one.
- **INV-31** (ANTS-8067). `CSI 3 J` clears the scrollback and keeps the screen.
- **INV-32** (ANTS-8067). A prompt id over 256 bytes is not kept.
- **INV-33** (ANTS-8068). A Kitty command answers for what it did: `a=p` with no
  such image gets `ENOENT`; animation (`a=f`, `a`, `c`) and compression (`o=`)
  get `EINVAL` and change nothing. No `a=` means store only. A placement sent
  again under its id replaces the old one, and `d=i` with `p=` takes one.
  `t=f` reads PNG only, and a file that gives no picture answers as a missing
  one.

INV-34 to INV-43 are ANTS-8077.

- **INV-34**. A colour sequence that is cut short or out of range leaves the
  colour as it was.
- **INV-35**. `CSI n b` after a wide character repeats that character.
- **INV-36**. A push onto a full Kitty keyboard stack drops the oldest entry.
- **INV-37**. RIS never lowers `contentRevision` or the forgery count, and
  reports the end of a progress it clears.
- **INV-38**. A resize keeps the tab stops, and new columns get the usual ones.
- **INV-39**. The main and the alternate screen each have their own saved
  cursor.
- **INV-40**. The DECRQSS reply for `m` lists the colours that are not the
  defaults.
- **INV-41**. The SGR debug log is readable by its owner only.
- **INV-42**. Sending a stored Kitty image again pushes no other out. An id
  range takes all 32-bit ids. `c=0` and `r=0` mean "not given".
- **INV-43**. A Sixel colour given as hue, lightness and saturation is drawn,
  and a repeat count cannot overflow the size.

## Test

`test_terminalgrid_review_fixes.cpp`, in the `test_vt` bundle. Each
invariant drives `TerminalGrid` through `VtParser`, or `processAction` where
the parser cannot produce the action (a truncated OSC).
