# Review Changes blocks (ANTS-8111)

1. Only complete blocks of tracked text offer Keep and Undo. A commit, a
   conflict, a binary, a link, a submodule, a rename and a mode change have
   no actions. Tests `UnsupportedAndCutHaveNoLinks`, `CommitHasNoLinks`,
   `RealConflictHasNoLinks`, `StagedLinkReplacementHasNoActions` and
   `CompleteBlockBeforeBothCaps`.
2. The keyboard menu reaches the same block as the links. Copy Diff and
   comments keep the original lines. Tests `LinksMenuCopyAndComments`
   and `LinkUndoAndPutBack`.
3. Undo saves the whole file and the patch first. Other blocks and their
   bytes stay in place. Put It Back restores line endings, trailing spaces
   and text outside UTF-8. Tests `UndoOnlyMiddleAndRestoreBytes`,
   `SettingsAndLineEndings`, `StagedAndUnstagedDeletion` and `NoCopyNoUndo`.
4. A block is kept when no change left to stage touches its working lines.
   Keep and removing the mark affect only that block. Undo removes a kept
   block from both places. Tests `KeptUsesWorkingLinesAndDeletionGaps`,
   `NextChangeCanStillOverlap` and `KeepToggleAndUndoKept`.
5. Undo refuses a partly kept block or a block that changed since it was
   shown. Tests `RefusePartlyStaged`, `RepeatedContextCannotHidePartialStage`
   and `RefuseStaleBytes`.
6. Undo All Not Kept asks first, defaults to Cancel, saves a copy per file
   and leaves kept work and new files alone. A changed or incomplete file
   stays as it is and is named. Put It Back names the copy folder if it
   cannot restore. Tests `BulkAsksFirstAndOffersPutBack`,
   `BulkCopiesAndLeavesKeptAndNew`, `BulkLeavesChangedFileAlone` and
   `CutFileCannotDiscardHiddenBlock`.
7. The copy folder and both files are private. Only the newest 200 pairs
   stay. Unrelated files survive. Test `CopiesArePrivateAndOnlyOldPairsExpire`.
8. Keep, Unkeep, Undo and Put It Back affect the selected occurrence of
   repeated text. Its line in the staged copy can differ from its line in
   the working file when earlier edits add or remove lines. The saved patch
   also restores the working file with `git apply`. Tests
   `KeepFifthItemBelowUnstagedLines`, `UnkeepFifthItemBelowUnstagedLines`,
   `UndoKeptFifthItemAndPutBack`, `UndoKeptWithRepeatedReplacement`,
   `UndoLowerDeletion` and `UndoLowerAddedCopy`.
9. Review Changes follows Git's line ending setting. With CRLF in the
   working file and LF in Git, editing one line shows one changed line.
   Undo and Put It Back preserve CRLF. Keep stages LF and leaves no
   unstaged change. Test `SettingsAndLineEndings`.
