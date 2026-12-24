<!-- ants-language-python: 1 -->
# Python — language notes

**Rule history: [`docs/history/python.md`](../../docs/history/python.md).**

Read alongside `../coding.md`, which holds the language-agnostic rules.
This file covers only what is specific to Python.

## Scope — Python as the project, Python as its tooling

**Every rule about the code itself binds wherever Python is written.** Casing,
idioms, the traps, what a test must prove.

**The packaging and `pytest` rules bind a project that IS a Python package.**
`pyproject.toml`, `requires-python`, the marker registry and
`@pytest.mark.skip` presuppose a package with a Python test runner of its own.
A repository whose Python is a few tool scripts driven by another language's
harness has nowhere to put them, and adding a `pyproject.toml` nothing reads is
not conformance. There, `ruff`'s config goes wherever that project keeps it —
`ruff.toml` is the standard alternative — and the harness running the script
owns its skip protocol, which is what `testing.md` § 7 is asking for.

Reported 2026-09-26 by a project in exactly that state: Python tool scripts, no
`pyproject.toml`, `ruff.toml` for config, one test run by `ctest` through exit
code 77.

## Version floor

Python 3.10 minimum unless the project pins higher — that is the floor
for structural pattern matching and `X | Y` union syntax, both of which
the idioms below assume.

## Casing

PEP 8, which the whole ecosystem follows:

- `snake_case` — functions, methods, variables, modules
- `PascalCase` — classes and type aliases
- `SCREAMING_SNAKE` — module-level constants
- `_leading_underscore` — internal by convention, not enforced

## Idioms

- Type hints on every public function signature. **Public means importable by
  another module, not un-underscored.** A module nothing imports — a script that
  is only executed — exposes its command line and its exit codes, so the rule
  fires on nothing inside it. `_leading_underscore` marks intent within a
  module and does not decide this.
- `list[int]` and `X | Y`, not `List[int]` and `Union[X, Y]`.
- `match` / `case` where a chain of `isinstance` checks would otherwise
  pile up.
- `pathlib.Path` over `os.path`.
- `pyproject.toml` for configuration; no `setup.py`.
- `subprocess.run([cmd, arg])` — **never `shell=True`, whatever the command
string is built from**, a constant included. `security.md` § 3's first
bullet is absolute, and `S602` fires on a literal too — so a build-shape
qualifier here would have this document's own cited check flag what its
rule permitted.
- `dataclasses` (or `attrs` where the project already uses it) over
  hand-written `__init__` boilerplate.

## Spellings of the general rules

`coding.md` states these as concepts; here is how they are written in
Python.

- **Catch what you can name** (§2) — `except FileNotFoundError:`, not
  `except Exception:`. A bare `except:` also catches `KeyboardInterrupt`
  and `SystemExit`, so it breaks Ctrl-C.
- **Surface what you did not expect** (§2) — never `except: pass`. If
  something genuinely may be ignored, catch the specific error and say
  in a comment why ignoring it is correct.
- **Wildcard imports** (§8) — never `from foo import *`. It hides where
  a name came from and shadows silently.
- **Comments** (§3) — a one-line docstring on a public function is
  fine; a paragraph explaining what the code does is the anti-pattern,
  not the docstring itself.
- **Do not pessimise** (§6) — a comprehension over an append loop;
  `join()` over repeated string concatenation; generators where the
  whole list is never needed at once.
- **Share the machine** (§6) — each spelled the capped way:
  - `pytest -n 4`, or `-n auto --maxprocesses 4`. A bare `-n auto`
    starts one worker per core, and each worker imports the whole
    test tree.
  - `ProcessPoolExecutor(max_workers=min(4, os.cpu_count() or 1))`.
    Left empty, `max_workers` means one process per core.
    `ThreadPoolExecutor` and `multiprocessing.Pool` take the same cap.
  - `for line in f` or `f.read(1 << 20)` in a loop, not `f.read()`
    on a file that can be large.
  - Set `tmp_path_retention_count = 1` under `[tool.pytest.ini_options]`.
    pytest otherwise keeps the `tmp_path` folders of several runs under the
    system temp directory, which can be RAM. Do not set
    `tmp_path_retention_policy = "failed"`: it deletes a passing test's folder
    at that test's teardown, while a `monkeypatch` of `os` may still be
    active. Nothing checks either setting.
  - In a helper with several commands, import a heavy library such as
    `numpy`, `torch` or `PIL` inside the function that needs it.
  - A script you may not edit: on Python 3.13 or later,
    `PYTHON_CPU_COUNT=4` in its environment makes `os.cpu_count()`
    return 4. Earlier versions ignore it. Ubuntu 24.04 ships 3.12, so its
    CI and `act` runners need a newer Python set up first.

## Tests

`testing.md` states the concepts; these are the pytest spellings.

- **Prove the test can fail** (`testing.md` §2) — run `pytest -k <test>`
  with the fix removed and watch it fail, then restore and run it again.
  **How you remove the fix depends on whether it is committed, and
  `cpp.md` § Tests owns that recipe** — including the rebuild step, whose
  Python spelling is that a non-editable install imports the copy in
  `site-packages`, so removing the fix from the tree changes nothing and the
  must-fail run passes. `pip install -e .` before both runs. Read it there
  rather than reaching for `git stash` against a COMMITTED fix — for an
  uncommitted one that recipe prescribes `git stash push` and forbids the
  checkout substitute, so the prohibition is on the wrong case, not the
  tool. Read it there rather than
  reaching for `git stash`. Corrected 2026-08-14 (ROADMAP CFG-0108):
  this said `git stash`, which against a *committed* fix prints
  `No local changes to save` and **exits 0**, leaving the fix in place —
  so the must-fail run passes, the author concludes the test is broken,
  and the `git stash pop` then pops an unrelated entry into the tree.
  `cpp.md` reproduced that on 2026-08-12 and this file kept the broken
  spelling.
- **A failing test explains itself** (`testing.md` §6) — pytest rewrites
  a bare `assert x == y` to show both sides, so a bare assert is usually
  enough. Add a message where the values alone do not say which case
  failed: `assert x == y, f"row {i}: got {x}, want {y}"`.
- **Labels** (`testing.md` §5) — `@pytest.mark.<label>`, declared in
  `pyproject.toml` **with `--strict-markers` in `addopts`**, so an
  unregistered mark is an error rather than a silent typo. Select with
  `-m fast`. **The flag is the whole mechanism**: declaring `markers`
  alone only silences the warning for the names you listed, and a typo
  like `@pytest.mark.fastt` still warns, still exits 0, and drops the
  test out of `-m fast` unnoticed. **`fast` is one project's spelling,
  not the rule**: the rule is that the quick set is runnable by one
  label, whatever the project named it, and `cpp.md` § Tests owns that
  reasoning. Read the project's labels before adding one — a guessed
  label registers, passes `--strict-markers`, and silently drops the
  test out of the selection. Reproduced 2026-08-14 (ROADMAP
  CFG-0108) — `1 passed, 1 warning`, exit 0 without the flag; a
  collection error with it.
- **Determinism** (`testing.md` §7) — seed any randomness explicitly;
  freeze time rather than reading the clock. `-p no:randomly` is a
  smell, not a fix.
- **A disabled test needs a tracked cause** (`testing.md` §7) — put the
  id in the marker: `@pytest.mark.skip(reason="PROJ-1234: ...")`. A bare
  `skip` records nothing. **Only a skip a defect in the code under test
  can trigger owes the id**, per that section's shape test; a `skipif`
  keyed on the host — a missing tool, a platform, an optional dependency
  — owes nothing, and filing one for it is the breach's opposite.
- **A skip ends the test** (`testing.md` §7) — `pytest.skip()` and
  unittest's `self.skipTest()` both end it, even from a helper. A catch
  around the skip stops that, and the test runs on: a bare `except:` or
  `except BaseException:` swallows either, and `except Exception:`
  swallows `self.skipTest()` too. Inside `with self.subTest()`, only that
  subtest skips and the loop continues. Measured 2026-09-27 by a project
  on pytest 9.1.1 and Python 3.13.15. Refute: skip in a helper, inside
  each catch, and inside a subTest, then `assert False`, under
  `pytest -rA` and `python3 -m unittest -v`.

## Traps

What projects here learned the hard way. Each names the breach it produces,
and carries a way to observe it where one is cheap enough to state.

**A file that is both a program and a module guards its entry point.**
Top-level code runs on import, so everything but definitions goes behind
`if __name__ == "__main__":`. Breach: importing the file starts the
program, or a gate cannot reuse a constant without copying it, and the
copy drifts. Observe: `a project` is one executable file run through its
shebang; loading it by path prints nothing and starts nothing, and
`ci.sh` loads it with `importlib.machinery.SourceFileLoader` to reuse
`BLANK_THRESHOLD` rather than restating it.

**A subprocess inherits your stdout unless you say otherwise.**
`subprocess.Popen` with no `stdout=` hands the child your stdout, so
where your stdout is a contract the child's chatter lands in the
caller's variable. Reintroducing it means dropping an argument, not
adding one, so it does not look like a change. Breach: `out=$(tool ...)`
returns something the tool never printed.

**The process name is the interpreter, not the script.** A script run
through its shebang is named for the interpreter, so `pgrep -x <tool>`
matches nothing and reports success whatever is running. Breach: a leak
check that is true by construction, reporting clean on a real leak.
Observe: with a run live, `pgrep -x a project` returns nothing and
`pgrep -f a project` finds it.

**A guard that raises permits the call it exists to stop.** A tool-call
hook exiting non-zero with anything but 2 is reported as a hook error,
and the call proceeds — so an unhandled traceback blocks nothing. A
guard that refuses must catch its own errors and refuse deliberately;
one that only observes should return quietly. Refusing is exit 2, or
exit 0 carrying `hookSpecificOutput.permissionDecision: "deny"`, which
is the form `git-discard-guard` uses. Breach: a guard whose refusal path
can raise.

**`shlex.split` raises on unbalanced quotes.** Anything parsing a
command line catches `ValueError`, because the commands are not its own.
Breach: a lone quote takes down the guard that was protecting the tree.
Observe: `python3 -c "import shlex; shlex.split('echo \"')"`.

**Pin the linter's ruleset in the repository.** A default ruleset moves
between releases, so the same commit lints clean on one machine and red
on another, and neither result is wrong. Pin the ruleset in a config
file; pin the linter version where the gate installs it. Breach: one
commit, two different lint results.

**And know what the pin costs, because `select` REPLACES ruff's defaults
rather than adding to them.** Measured 2026-09-26 on 0.16.8: unconfigured,
413 rules are enabled across more than twenty families; with
`select = ["E", "F"]`, a file breaching `S110` and `BLE001` reports
*All checks passed*. So the act of pinning switches off most of what the
table below credits. **The two ways out are not equivalent, and the trap above is the test.**
`extend-select` keeps the coverage and does NOT pin: the moving default set
stays the base, so the same commit still lints differently on two ruff
releases unless the version is pinned as well. An exhaustive `select`
naming every code you rely on pins both. **And on this machine the gate's
own selector replaces the defaults too**: `check-code` supplies
`--select E,F,B,S` where the project has NO ruff config, so its run there is
NARROWER than an unconfigured one. **Where a config exists but selects
nothing it runs BOTH** — the default set and the supplied selector — so
coverage is wider, and rewriting that config as an exhaustive `select`
loses the default half — measured 2026-09-26, it adds
`S` and drops `I`, `UP` and the rest. Only an explicit `select` gives the
same set inside and outside that gate. **Breach: your `select` omits a code the
table below calls default, so that row is checked by nothing here while still
reading as covered.** Reported 2026-09-26 by a project whose
`select` names neither `E722`, `S110` nor `BLE001`: a probe with `except: pass`
fired only `F401` and `F403`, against eight findings under `--isolated`.

**Removing an environment variable is not neutral.** Copy the
environment, delete a key, pass it to a child, and the library defaults
for you. An absent name and a name that cannot resolve are different
inputs, and the default is often the one you were avoiding. Breach:
`env.pop("X")` and the child connects to something you did not mean,
successfully, with every signal green.

**No dependency manifest is a position, not an omission.** A project
using only the standard library ships no requirements file. Record that
in the project's `CLAUDE.md`, which is where a later session looks. **No
tool reads it** — `check-dependencies` says of a project with no manifest
*say so and stop*, and never opens `CLAUDE.md`. Without the note, the
absence is a gap a later session closes by inventing a manifest. Breach: a manifest appears where there was none, with
nothing saying the constraint was dropped.

## Tooling

`ruff` for lint and format. Its config lives in `pyproject.toml`, so
there is one place to look.

## What checks this

**Most rules here have a `ruff` code, and that is the point of the table.
Several rows name none, and say so** — a clean `ruff` report leaves those
unchecked. Which of them are on by default is a moving target: `ruff`'s
default set now spans most of its families. Re-measured unconfigured on
`ruff` 0.16.8, 2026-09-26: `ruff check --show-settings` resolves 413
enabled rules spanning more than twenty families, so `F401`, `I001`,
`E722`, `S110`, `BLE001`, `UP006` and `UP007` all fire with no
configuration at all, while `F403` does not despite most of `F` being on.
**Do not correct this paragraph from ruff's published default selector,
which is narrower than what the binary resolves** — two independent
reviewers did exactly that, each concluding these rows were inverted, and
measurement showed the rows right and the inference wrong. **So a clean report from an unconfigured project proves
neither that nothing is enforced nor that much is.** Each row says
which. **Re-measure rather than trusting this paragraph** — an isolated
`ruff check` over a file that breaks the rule answers it in one command,
and the split moves between releases.

**Scope of the word *default* in every row below: an UNCONFIGURED project.** A
project with any `select` has replaced that set, so read each *default* row as
checked by nothing there unless its code is in the list. This is the trap above,
and it is where the table misleads rather than where it is wrong.

| Rule | What catches a breach |
|------|----------------------|
| Version floor — Python 3.10 minimum | **`Partial:`** `requires-python` in `pyproject.toml`, which installers honour. **Nothing** stops a lower floor being declared, and declaring one costs more than it looks: `ruff` infers its `target-version` from that key, so a floor below 3.10 silently switches `UP006` and `UP007` off — measured 2026-09-26, `requires-python = ">=3.8"` reports nothing for `List[int]` and `Union[X, Y]` even when the two codes are named in `--select`. The rule then rests on nothing at all. `match`/`case` is the exception that announces itself: under 3.10 it is a parse error, not a runtime one |
| Casing — PEP 8 | `ruff`'s `N` family: `N801` for a class, `N802` for a function. **Selected, not default** |
| Idioms — `list[int]` and `X \| Y` over `List`/`Union` | `ruff` `UP006`, `UP007`. **Both default** — verified unconfigured on `ruff` 0.16.8 |
| Idioms — `pathlib` over `os.path` | `ruff`'s `PTH` family (`PTH100` and its siblings). **Selected, not default** |
| Idioms — never `shell=True` with an f-string | `ruff` `S602`, with `S603` on the other side. **Selected, not default**, and `bandit` covers the same ground where it runs |
| Idioms — type hints on every public signature | **`Partial:`** `ruff`'s `ANN` family — **selected, not default** — plus `mypy` or `pyright` where configured. **Nothing** enforces *public* as this rule means it — the checks fire on scope, not on what the project treats as its surface |
| Idioms — `match`/`case`, `dataclasses`, no `setup.py` | **nothing.** Each is a design choice; a chain of `isinstance` checks and a hand-written `__init__` are both valid Python |
| Catch what you can name — no bare `except:` | `ruff` `E722`, and `BLE001` for `except Exception:`. **Both default** — verified unconfigured on `ruff` 0.16.8 |
| Surface what you did not expect — never `except: pass` | **`Partial:`** `ruff` `S110` catches it and is **default**; `SIM105` reaches the suppressible case when selected. **Nothing** checks the rule's actual requirement, that a comment says why ignoring it is correct |
| Wildcard imports | `ruff` `F403`. **Selected, not default** — verified unconfigured on `ruff` 0.16.8, where `F401` fires and `F403` does not, though both are the `F` family |
| Comments — a docstring, not a paragraph restating the code | **nothing.** `D103` catches a *missing* docstring, which is the opposite failure; no check reads one and judges it |
| Do not pessimise — comprehensions, `join()`, generators | **nothing that decides it.** `C4` and `PERF` flag some shapes; whether the whole list was needed at once is not something a check can call a breach |
| Tests — labels registered with `--strict-markers` | **`Partial:`** the flag itself, which the section calls the whole mechanism — an unregistered mark becomes a collection error. **Nothing** catches its absence from `addopts`, which is the state the section reproduced |
| Tests — determinism, and a tracked cause on a skip | **`Partial:`** `pytest-randomly`, which auto-loads where it is installed — it shuffles collection order and reseeds per test with no configuration, printing the seed so a failure can be reproduced. This section already assumes it, calling `-p no:randomly` a smell. **Nothing** catches a `@pytest.mark.skip` carrying no id, and nothing installs the plugin for a project that lacks it, where its absence is silent |

## Cold-eyes loop log

Rows live in [`docs/reviews/languages-python-loop-log.md`](../../docs/reviews/languages-python-loop-log.md).
`documentation.md` § 9.1 owns the form.
