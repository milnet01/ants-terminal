# Worth a closer look (ANTS-5179)

INV-1. Deleted tests come first. Count only net lost test declarations in surviving tests.
INV-2. One warning covers code changes without tests. Use both names of a rename and all status entries, including untracked tests. Ignore non-code.
INV-3. Report net losses of at least 100 lines. Never infer counts from an incomplete patch.
INV-4. Use only full path mentions in the same documents as invariant_check. Show two names and count the rest. A specification is called by its id where its file name starts with one. A file that more than five documents name gets no such mark.
INV-5. Show up to twelve linked rows before Status, then the remaining count. Repeat each file's marks below its header. A note cannot receive a comment or change which lines a comment, Keep or Undo acts on.
