#!/usr/bin/env python3
"""Compare Ants' screens with xterm's and kitty's for the same bytes.

  compare.py RECORDER OUT [CASE...]

Each case in cases.json runs a program under Ants' screen (screen_recorder),
then gives the bytes it printed to xterm and kitty. A screen fails when Ants
matches neither. Where only one of them agrees with Ants, the two disagree with
each other, so that is printed and passes. known-differences.json holds the
screens that may differ, each with its reason; one that matches again fails, so
the list cannot go stale. Contract: docs/build-and-ci.md, "Screens against other
terminals".
"""
import json
import os
import shlex
import shutil
import subprocess
import sys
import unicodedata

HERE = os.path.dirname(os.path.abspath(__file__))


def load(name):
    with open(os.path.join(HERE, name), encoding="utf-8") as f:
        return json.load(f)


def run_quietly(command, **kwargs):
    """Both terminals warn about sequences they do not know; show it on a failure."""
    done = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False,
                          **kwargs)
    if done.returncode:
        sys.exit(f"{command[0]} failed:\n{done.stdout.decode(errors='replace')}")


def split_screen(text):
    """(rows, cursor) of a dump; the cursor is None where it was not given."""
    lines = unicodedata.normalize("NFC", text).split("\n")
    cursor = None
    for line in lines:
        if line.startswith("cursor "):
            cursor = line
    return [line.rstrip() for line in lines if not line.startswith("cursor ")], cursor


def read_screen(path, rows):
    with open(path, encoding="utf-8", errors="replace") as f:
        lines, cursor = split_screen(f.read())
    return (lines + [""] * rows)[:rows], cursor


def record(recorder, case, folder):
    keys = os.path.join(folder, "keys")
    with open(keys, "w", encoding="utf-8") as f:
        f.write("".join(k + "\n" for k in case.get("keys", [])))
    command = case["run"]
    if "print" in case:   # bytes to print, rather than a program to run
        raw = os.path.join(folder, "bytes")
        with open(raw, "wb") as f:
            f.write(case["print"].encode("utf-8").decode("unicode_escape").encode("latin-1"))
        command = ["sh", "-c", "stty raw -echo; cat " + shlex.quote(raw)]
    env = dict(os.environ, HOME=folder, **case.get("env", {}))
    env.pop("ANTS_OSC133_KEY", None)
    subprocess.run([recorder, folder, str(case["rows"]), str(case["cols"]), keys, *command],
                   check=True, env=env, cwd=folder, stdin=subprocess.DEVNULL)


def kitty_screens(case, folder):
    script = os.path.join(HERE, "kitty_screens.py")
    code = f"exec(compile(open({script!r}).read(), {script!r}, 'exec'), {{}})"
    env = dict(os.environ, SCREENS_DIR=folder, SCREENS_ROWS=str(case["rows"]),
               SCREENS_COLS=str(case["cols"]))
    run_quietly(["kitty", "+runpy", code], env=env, timeout=120)


def xterm_screens(case, folder, cuts):
    """xterm prints its own screen (CSI i) after each part of the stream, whole
    even in origin mode (CSI ? 19 h)."""
    with open(os.path.join(folder, "stream"), "rb") as f:
        stream = f.read()
    script, done = ["stty raw -echo"], 0
    for n, cut in enumerate(cuts):
        part = os.path.join(folder, f"part-{n}")
        with open(part, "wb") as f:
            f.write(stream[done:cut])
        done = cut
        script.append(f"cat {shlex.quote(part)}; printf '\\033[?19h\\033[i'; sleep 0.1")
    script.append("sleep 0.5")
    runner = os.path.join(folder, "xterm.sh")
    with open(runner, "w", encoding="utf-8") as f:
        f.write("\n".join(script) + "\n")
    printed = os.path.join(folder, "xterm-printed")
    if os.path.exists(printed):
        os.remove(printed)
    resources = {"printerCommand": "cat >> " + shlex.quote(printed), "printerFormFeed": "true",
                 "printAttributes": "0", "utf8": "2", "c132": "false", "fallback": "off"}
    args = [a for key, value in resources.items() for a in ("-xrm", f"XTerm*{key}: {value}")]
    # Wide enough for 132 columns: vttest lets xterm switch, and a narrower
    # display would squeeze it instead.
    run_quietly(["xvfb-run", "-a", "-s", "-screen 0 2000x1200x24", "xterm", "-u8", "-geometry",
                 f"{case['cols']}x{case['rows']}", *args, "-e", "sh", runner],
                timeout=120 + len(cuts))
    with open(printed, encoding="utf-8", errors="replace") as f:
        pages = f.read().split("\f")[:-1]
    if len(pages) != len(cuts):
        raise RuntimeError(f"xterm printed {len(pages)} screens of {len(cuts)}")
    for n, page in enumerate(pages):
        with open(os.path.join(folder, f"xterm-{n}.txt"), "w", encoding="utf-8") as f:
            f.write(page)


def differing_rows(ours, theirs):
    return [r for r, (a, b) in enumerate(zip(ours, theirs, strict=True)) if a != b]


def show(ours, others, rows):
    for r in rows[:6]:
        print(f"      row {r + 1:2}  ants   |{ours[r]}|")
        for name, screen in others.items():
            print(f"              {name:6} |{screen[r]}|")
    if len(rows) > 6:
        print(f"      and {len(rows) - 6} more rows")


def compare_case(name, case, folder, known):
    """The number of screens that fail."""
    with open(os.path.join(folder, "cuts"), encoding="ascii") as f:
        cuts = [int(line) for line in f]
    kitty_screens(case, folder)
    xterm_screens(case, folder, cuts)
    wanted = case.get("expect", {})
    failed = 0
    if len(cuts) != len(case.get("keys", [])) + 1:
        print(f"  FAIL {name}: the program ended after screen {len(cuts) - 1}")
        failed += 1
    for n in range(len(cuts)):
        ours, our_cursor = read_screen(os.path.join(folder, f"{n}.txt"), case["rows"])
        others, cursors = {}, {}
        for other in ("xterm", "kitty"):
            others[other], cursors[other] = read_screen(
                os.path.join(folder, f"{other}-{n}.txt"), case["rows"])
        bad = {other: differing_rows(ours, screen) for other, screen in others.items()}
        label, reason = f"{name}/{n}", known.get(f"{name}/{n}")
        missing = [text for text in wanted.get(str(n), []) if text not in "\n".join(ours)]
        if missing:
            print(f"  FAIL {label}: the screen lacks {missing}")
            failed += 1
        if all(bad.values()):
            if reason:
                print(f"  known {label}: {reason}")
                continue
            print(f"  FAIL {label}: matches neither xterm nor kitty")
            show(ours, others, sorted(set(bad["xterm"]) | set(bad["kitty"])))
            failed += 1
        elif reason:
            print(f"  FAIL {label}: matches again; take it out of known-differences.json")
            failed += 1
        elif any(bad.values()):
            odd = "kitty" if bad["kitty"] else "xterm"
            print(f"  note {label}: {odd} alone differs, in {len(bad[odd])} row(s)")
        elif our_cursor != cursors["kitty"]:
            print(f"  note {label}: {our_cursor}, but in kitty {cursors['kitty']}")
    return failed


def main():
    recorder, out, only = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), sys.argv[3:]
    cases, known = load("cases.json"), load("known-differences.json")
    unknown = set(only) - set(cases)
    if unknown:
        sys.exit(f"no such case: {', '.join(sorted(unknown))}")
    failed, skipped = 0, []
    for name, case in cases.items():
        if only and name not in only:
            continue
        case = {"rows": 24, "cols": 80, "run": [], **case}
        if case["run"] and not shutil.which(case["run"][0]):
            skipped.append(case["run"][0])
            continue
        folder = os.path.join(out, name)
        shutil.rmtree(folder, ignore_errors=True)
        os.makedirs(folder)
        record(recorder, case, folder)
        bad = compare_case(name, case, folder, known)
        print(f"{'FAIL' if bad else 'ok  '} {name}")
        failed += bad
    for program in skipped:
        print(f"SKIPPED: {program} is not installed")
    if skipped and os.environ.get("SCREENS_NEED_ALL") == "1":
        failed += len(skipped)
    print(f"{failed} failure(s)")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
