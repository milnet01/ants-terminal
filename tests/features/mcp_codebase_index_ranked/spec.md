# Ranked codebase map (ANTS-5176)

INV-1. Follow cross-file identifier uses from changed files, omit their definitions and count them. Unreachable names get no votes.

INV-2. Ignore keywords, short names and names defined in more than five files. Prefer distinctive names and break ties by path then line regardless of input order.

INV-3. Include changed tests only. Ignore binary and oversized files, comments, quoted examples and forward type declarations.

INV-4. Refresh the separate cache when size or modification time changes. Repeats and other queries stay byte stable.

INV-5. Git supplies tracked changes and untracked paths. Explicit focus replaces both. Without Git, report no changes and rank uniformly.

INV-6. Count compact UTF-8 bytes including grouping and punctuation. Stop at the first symbol that would exceed the clamped budget.

INV-7. Reject conflicting selectors, invalid arguments and paths outside the project.

INV-8. Discount names used by many files. A direct import or one through a second module keeps full weight. Discounted votes restart at the focus.

INV-9. Exclude definitions in explicitly marked anonymous namespaces, file-local static functions and unrelated qualified members. A short class name can identify its methods. Prefer free functions over otherwise equal unlinked inline methods.
