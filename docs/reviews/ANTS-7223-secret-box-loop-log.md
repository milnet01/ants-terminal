# ANTS-7223 — secret box — review loop log

Record for [`../specs/ANTS-7223-secret-box.md`](../specs/ANTS-7223-secret-box.md) § 13.

## Cold-eyes loop log

| Loop | Date | Lanes | Q1 | Q2 | Q3 | Q4 | Outcome |
|------|------|-------|----|----|----|----|---------|
| 1 | 2026-12-27 | 2, each holding all four questions | 2 | 2 | 0 | 1 | 5 verified and fixed, 0 dismissed. Building the packet found one: step 2 would write through a `.gitignore` that is a symbolic link, out of the project (Q2 against INV-3). Both lanes: the git steps were skipped on the root's folder in one place and the file's in another, so a clone below a plain project folder was unprotected (Q2); at end of input `ants-mcpd` waits up to a minute for an open call, so the window outlived its session (Q1). One lane: INV-3's test did not say which test sees which refusal (Q4). One lane's measurement request, run under a private KWin 6.8.4: a window with `Qt::WA_ShowWithoutActivating` is activated anyway and its field gets the focus, so the document's defence did not hold; the field now opens without the focus, a mechanism run in the same probe (Q1). One false clause deleted outside the tally: a temporary file takes an existing file's mode, not always 0600. |
