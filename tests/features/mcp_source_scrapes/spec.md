# `source_scrapes` — ANTS-5602

The tests that read a given source file as text, and the strings each one
looks for in it. A refactor that renames or moves one of those strings
breaks the test without touching any code the test calls. The shape was
agreed with claude-config (CFG-0830, 2026-10-19). The seam is
`src/sourcescrapes.{h,cpp}`; the CMake half is
`BuildTargets::pathDefinitions` in `src/buildtargets.{h,cpp}`.

## How a test reaches a file

- **A path definition.** A `NAME="${CMAKE_SOURCE_DIR}/rel"` definition in
  the root `CMakeLists.txt` makes the token `NAME` read `rel`. A definition
  naming a variable reads every path of the list that variable was built
  from, through `set`, `list(APPEND)`, `list(TRANSFORM … OUTPUT_VARIABLE)`,
  `list(JOIN)` and `file(TO_CMAKE_PATH)` or `file(TO_NATIVE_PATH)`.
- **A checker script** (ANTS-7837). The Python and shell files under
  `scripts/` and `tools/`, and the `*.sh` files at the root (ANTS-7859), are
  read as the test files are.
- **A directory definition.** A definition naming a directory makes a
  source-shaped string literal, in a test file that names the token, read
  the file it names under that directory, where that file exists. A
  `QDirIterator` or `directory_iterator` statement naming the token reads
  every file under it that the statement's `*.ext` filters match (ANTS-7837).
- **A helper.** A function whose `return` reads a path reads it at every
  call. Functions in headers under the test roots are helpers in every test
  file; the others only in their own file.
- **A variable.** A variable assigned from a statement that reads a path
  reads it too, until the end of the enclosing test or function. So do a
  range-`for` name over a list that reads one, and a variable a call fills
  through `&name` beside an argument that reads one (ANTS-7013).
- **A Python test** (ANTS-6180). `getsource(x)` or `Path(x.__file__).read_text`
  reads the module `x` was imported from, under `source_roots` or the root. A
  join from `Path(__file__)`, or from a variable holding a repository path,
  reads the existing file it names. So a test that runs a script shows too.
  `Path("src/a.py").read_text()`, `open("src/a.py")` and a join from
  `Path("src")` read from the root, where the test runner starts, unless
  `open` is given a mode that writes (ANTS-8131). `with open(P) as f:` and
  `with P.open() as f:` give `f` the file `P` names, so `f.read()` reads it
  (ANTS-8133).
  Beside a name holding a directory other than the root, a string literal that
  names an existing file under it reads that file (ANTS-7837), unless it follows
  `/` or `,` as a piece of a join.
- **A shell test** (ANTS-6180). `$VAR/<path>` reads the existing file it names,
  where `VAR` holds the script's own directory, the git top level, the script's
  `$1` at the top level, or a known variable joined to a path. Any other
  variable, such as a `mktemp` directory, reads nothing. After a top-level
  `cd` to such a directory, a bare file name on a `grep`, `sed` or `awk`
  command, or in `Path("…").read…` or `open("…")` of Python the script
  carries, reads that file (ANTS-7859).
- **A JavaScript or TypeScript test** (ANTS-8010). `readFileSync` or `readFile`
  reads the existing file its first argument names. That argument is a string
  from the root, where the test runner starts, or `new URL(string,
  import.meta.url)` beside the test file. It may also be `path.join` or
  `path.resolve` from `__dirname`, `import.meta.dirname`, `process.cwd()` or a
  name holding a path, or that name itself. A name declared with `const`, `let`
  or `var` holds a path or a read file's text until the block it stands in
  closes; `let name;` declares it empty.

## Invariants

| # | Invariant | Test |
|---|---|---|
| 1 | A path definition, or a definition built from a list, makes its token read each path; a list item naming the root itself is kept as `""` (ANTS-6655). A row is `{path, test, file, line, anchor, kind}`: `test` is `Suite.Name` from the enclosing `TEST`, `TEST_F` or `TEST_P`, `file` the test file, `line` the anchor's line, `anchor` the literal's text as written between its quotes. | `SourceScrapes.Inv1DefinitionsReadTheirPaths` |
| 2 | A directory definition makes a source-shaped literal read the existing file it names; a literal naming no existing file reads nothing. | `SourceScrapes.Inv2DirectoryDefinitionAndLiteral` |
| 3 | A header helper under the test roots reads its paths in every test file that calls it. | `SourceScrapes.Inv3HeaderHelperReads` |
| 4 | A binding ends with its test: a variable of the same name in the next test reads only what it was assigned there. A variable assigned from a bound variable is bound to the same paths. | `SourceScrapes.Inv4BindingsAreScopedAndFollowed` |
| 5 | A literal argument of `find`, `rfind`, `contains`, `indexOf`, `lastIndexOf` `count` or `replace` on a reading receiver, or of a call whose first argument is a bound variable, is an anchor of kind `literal`. A literal given to `std::regex` or `QRegularExpression` and used on a bound variable is of kind `regex`. | `SourceScrapes.Inv5LiteralAndRegexAnchors` |
| 6 | Comments and string contents never read a path. A variable holding only a literal is that literal, reported at the literal's line. Any other variable anchor is counted in `scanned.unresolved_anchors`, not reported. | `SourceScrapes.Inv6CommentsStringsAndVariables` |
| 7 | Only rows reading a requested path are returned, ordered by path, file and line. `readers` lists each test file and test that reads a requested path directly, so a test with no captured anchor is still named. `limit` caps each list (default 500); `scanned` holds the totals, and `scanned.rows_truncated` is true when the cap cut either list (`scanned.truncated` is the file walk's own cap). Then the reply also carries `truncated: true` and a `warning` naming the returned and total counts (ANTS-8004). `offset` starts both lists that many rows in, and `next_offset` is given while either has more (ANTS-6428). | `SourceScrapes.Inv7FilteredAndOrdered`, `SourceScrapes.Ants7850NoPathSweepsAndOffsetPages` |
| 8 | Neither `path` nor `paths` reads the whole project (ANTS-7850). A non-string entry, a negative `offset`, or `limit` outside 1 to 5000 refuses `bad_args`. A path outside the root or missing refuses `bad_path`. | `SourceScrapes.Inv8Refusals` |
| 9 | The verb is registered in `registerProjectScopedVerbs` with `CallerCwdContract::Required`, matches `callerCwdContractFor`, and its schema is a closed object. | `SourceScrapes.Inv9Wiring` |
| 10 | In a Python test, `getsource` or a `__file__` read of an imported name gives a reader row: `test` is the enclosing `test*` function, `via` the call. A name that is no module, or an attribute of one, reads the nearest module above it. | `SourceScrapes.Inv10PythonGetsourceReadsItsModule` |
| 11 | A Python join from `Path(__file__)` or a variable holding a repository path gives a reader row. A join from any other name, a comment and a triple-quoted string give none. | `SourceScrapes.Inv11PythonJoinsFromTheTestFile` |
| 12 | A shell `$VAR/<path>` gives a reader row only where `VAR` holds a repository path as "A shell test" says. A comment, a `mktemp` variable, a function's `$1` and a variable rebound to anything else give none. | `SourceScrapes.Inv12ShellJoinsFromAKnownRoot` |
| 13 | `scanned.test_files` counts the C++, Python, shell, JavaScript and TypeScript files under the test roots, and `scanned.script_files` the checker scripts. At zero, `notices` says empty rows do not mean nothing reads the path, and names the test roots. Otherwise `notices` is absent unless invariant 21 adds one. | `SourceScrapes.Inv13NoticeWhenNoTestFileWasRead` |
| 14 | A Python walk's root may be `Path(module.__file__)` for an imported module, may climb with `.parent`, may name a sub-directory in its pattern, and may be a `for` name over a module-level tuple or list of roots. A root it cannot place, such as `tmp_path`, reads nothing. | `SourceScrapes.Ants6343WalksThroughModuleRootsAndTuples` |
| 15 | In a Python test, a name assigned from a read (`.read_text()`, `.read_bytes()`, `.read()`, `getsource`) holds that file's text until its test or function ends; `b = a` copies it. `"x" in S`, `"x" not in S` and `S.count/find/rfind/index/rindex/replace("x")` are `literal` anchors, and `re.search/match/fullmatch/findall/finditer(r"x", S)` is a `regex` anchor, where S is such a name or a read written on the same line. `P.read_text()` is such a read where `P` holds a file, and a `replace(` ending its line takes its literal from the next (ANTS-7834). In a shell test, a quoted `grep` pattern on a line reading a file is an anchor of that file: `literal` under `-F`, `regex` otherwise. A pattern holding `$` reads nothing. | `SourceScrapes.Inv15PythonAndShellAnchors` |
| 16 | `skip_walks: true` leaves out the reader rows of a `glob`, `rglob` or `os.walk` listing, which pins no text. A non-boolean `skip_walks` refuses `bad_args`. | `SourceScrapes.Inv16SkipWalksDropsListingReaders` |
| 17 | (ANTS-6628) `scanned.listings_capped` counts the `glob`, `rglob` or `os.walk` listings cut at 2,000 files, and `scanned.files_cut_short` the C++ test files read only up to a raw string that never closes. | `SourceScrapes.Inv17CutListingsAndFilesAreCounted` |
| 18 | (ANTS-6005) Declared `test_roots` none of which is a folder (a file, say) fall back to `tests`, through `ProjectSettings::resolveRoots`, as every other walk does. | `SourceScrapes.Ants6005TestRootsThatAreNotFoldersFallBackToTests` |
| 19 | (ANTS-7443) `trace` and `source_scrapes` keep no test-root or test-file rule of their own: both call `ProjectSettings::resolveRoots`, and `trace` calls `CodeWalk::isTestPath`. A source scrape. | `SourceScrapes.Ants7443OneTestRootRule` |
| 20 | (ANTS-8010) In a JavaScript or TypeScript test, a read as "A JavaScript or TypeScript test" says gives a reader row. Its `test` is the titles of the enclosing `describe`, `it` and `test` calls, joined by ` > `. `b = a` copies a's text, and `a = <read>` rebinds a. `S.includes/indexOf/lastIndexOf/startsWith/endsWith/replace/replaceAll("x")`, `expect(S).toContain("x")` and `expect(S).toMatch("x")` are `literal` anchors. `S.match/matchAll/search/replace/replaceAll(/x/)`, `/x/.test(S)`, `/x/.exec(S)` and `expect(S).toMatch(/x/)` are `regex` anchors. S is a name holding a read file's text, or, inside `expect()`, a read on the same line. A comment, a string, a name out of its block and a template holding `${` read nothing. | `SourceScrapes.Ants8010JavaScriptTestsAreRead` |
| 21 | (ANTS-8010) `scanned.unread_test_files` counts the files the code walk admits under the test roots (as `codebase_index` admits them) that no scanner reads, CMake files left out. Where it exceeds a non-zero `test_files`, `notices` names each suffix with its count. | `SourceScrapes.Ants8010NoticeWhenMostTestFilesAreUnread` |
| 22 | (ANTS-7834) A Python `replace` literal on a read file's text is an anchor, the read made through a name holding the file, the literal on the same line or opening the next. | `SourceScrapes.Ants7834ReplacedTextIsAnAnchor` |
| 23 | (ANTS-7837) A checker under `scripts/` is read, a literal beside a directory name reads its file, and a C++ directory scan over a definition copied by `file(TO_CMAKE_PATH)` reads the files its filter matches and anchors on their text. | `SourceScrapes.Ants7837CheckerScriptsAndDirectoryScans` |
| 24 | (ANTS-7013, ANTS-6938) An argument filled through `&name` and a range-`for` name read as § How a test reaches a file says. A `../` literal naming a file, in a test using `__FILE__`, reads that file from the test's own folder. The literals after the first argument holding a read are anchors, that argument being a bare name where it is not the first. | `SourceScrapes.Ants7013CppReadsThroughHelpersLoopsAndFile` |
| 25 | (ANTS-6777) `scanned.unresolved_reads` counts the reads that may be of a requested path and could not be placed. In C++: a literal naming several files, or, in a test, a directory definition joined to a variable. In Python: a path invariant 30 covers that the root does not have, where a file elsewhere ends with it. `unresolved_read_example` names the first. | `SourceScrapes.Ants6777AmbiguousLiteralIsCounted`, `SourceScrapes.Ants7013CppReadsThroughHelpersLoopsAndFile` |
| 26 | (ANTS-7818, ANTS-7872) A reader row carries `walk: true` where the read lists files, and `scrapes`, the anchors its test has in that path. In Python, `b = f(a, …)` and `"x" in f(a, …)` read `a`'s text where `a` holds one. | `SourceScrapes.Ants7872ReadersSayWalkAndAnchorsAndPythonHelpersCarryText` |
| 27 | (ANTS-7859) A root `*.sh` file is read, bare names included as "A shell test" says. | `SourceScrapes.Ants7859RootGateScriptIsRead` |
| 28 | (ANTS-6280) An anchor whose test reads several files is a row only for those holding it, matched as written or with its C escapes decoded; `scanned.held_elsewhere` counts the requested files passed over. Held by none, it is a row for each. A reader's `scrapes` still counts every anchor its test searches that path for. | `SourceScrapes.Ants6280ListAnchorIsChargedToItsHolder` |
| 29 | (ANTS-6280) `lost_since: <revision>` returns a row only for an anchor a tracked file held at that revision, where the file has changed or gone and no longer holds it. Where another file its test reads holds it now, the row is given only if that file held it then too, and names it as `still_in`: a test that looks in each file fails, one that looks in them together does not. `readers` is left out, the reply's `lost_since` is the commit's full id, and `scanned` gives `changed_files` and `undecided_anchors` (a regex that does not compile here, or a file not read whole). A malformed or unknown revision refuses `bad_args`, a root outside a repository `not_a_git_repo`, and a failed git `git_failed`. | `SourceScrapes.Ants6280LostSinceNamesRemovedAnchors` |
| 30 | (ANTS-8131) In a Python test, `Path("…")` read, opened, joined to or given to a name, and `open("…")`, read the file from the root as "A Python test" says. A Path joined after `/` and a mode that writes read nothing. | `SourceScrapes.Ants8131PythonReadsFromTheRoot` |
| 31 | (ANTS-8133) In a Python test, `f.read()` reads the file a `with open(P) as f` or `with P.open() as f` opened, `P` being any path the rows above follow. A name read inside a top-level `with` holds its text for the whole module. A mode that writes, and any other call after `with`, leave `f` unknown, and so does a parameter or a `for` name `f`. | `SourceScrapes.Ants8133PythonWithOpenHoldsTheFile` |

## Not covered

A path built at run time (`ANTS_SOURCE_DIR "/" + rel`), a definition in a
`CMakeLists.txt` other than the root one and the test roots' own, and a file
reached through an environment variable. In Python, a module passed through a
variable. A Python `glob`, `rglob` or `os.walk` over a repository directory
counts as reading every file it lists, leaving out build and cache directories,
since a filter inside the loop is not read. A `for` name over anything but a
module-level tuple or list named on that line. In a Python or
shell test, an anchor whose expression spans lines, or that searches anything
but a read file's text, such as one line of it in a loop. Python code inside a
string literal, such as a child script the test runs with `python -c`. In a JavaScript
or TypeScript test, a read other than `readFileSync` or `readFile`, such as an
import, and a read, test title or anchor whose call spans lines. Test files in any other language.
`not_covered` in every reply says so.
