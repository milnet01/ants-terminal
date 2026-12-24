#!/usr/bin/env python3
"""check-doc -- a document checker, run by hand.

No hook calls it; `write-doc` and `skills/_shared/small-edit.md` name it for
a session to run. Measured on three projects on 2026-09-27, it is
worth one run after a burst of documentation work, and too noisy for a gate
(ROADMAP CFG-0493).

Governing rule, and the reason this script is short:

    A script asserts the absence of a required token, never the absence of
    the work.

Every check below looks for a token the document itself promises is there:
a link target, a path, a symbol, a line, a quoted fragment, a count, a
pinned version, a heading, an id. Nothing here judges meaning.

Usage:
    check-doc.py [--json] [--report FILE] FILE [FILE ...]
    check-doc.py [--json] [--report FILE] --staged
    check-doc.py [--json] [--report FILE] --all

--all checks every markdown file git tracks in the repository.

A report longer than REPORT_LINES lines of findings and notes, or any run given
--report, is written whole to a file: --report's, else
<git-common-dir>/check-doc/report.txt. Stdout then carries a summary --
the counts by class, the files with the most findings, and the file's
path -- so a whole-project run stays readable. --json is never cut.

Output: one finding per line, `path:line: class: message`, with the notes on
stderr. `--json` prints one object on stdout instead --
`{"exit", "degraded", "findings": [{"file", "line", "class", "message"}],
"notes": [...]}` -- so a model reading the run gets the skips as a field
rather than as prose it must parse. The exit codes are the same either way.

Exit 0 clean, 1 on any finding, 2 on a usage error, and **3 when some
checks did not run**. A check that could not run is not a defect, but a
run where seven of ten checks were skipped exited 0 and read as a clean
bill of health. The caller decides what a degraded run is worth; it must
be able to tell.

--------------------------------------------------------------------------
What this script deliberately does NOT check. Each looks mechanical and
would return a confident wrong answer:

  * Contradiction between two passages. The pairs that matter share no
    searchable token, so overlap scoring misses them and flags paraphrases
    that agree -- wrong in both directions. A lane decides this.
  * Whether a status claim is true. "No commit names CL-0064" is
    checkable; "CL-0064 did not ship" is not. Work lands bundled, under a
    sibling id, or predates the id scheme.
  * Whether a historical quote or count is stale. "This read X until
    2026-08-17", "six projects as of 2026-08-14" -- disagreeing with today
    is the point of the sentence.
--------------------------------------------------------------------------

BEFORE YOU ADD A CHECK
----------------------
Arrived at on this machine by measurement, mislaid, and recovered from
the roadmap's own declines. A check ships only for a defect that is:

  SILENT   -- it does not announce itself to a reader. A visible defect
              needs no check; a wrong section pointer renders perfectly
              and fails only for whoever follows it. Silence decides,
              never frequency: one check shipped on zero occurrences
              because its defect was silent, and another was declined on
              the same zero because its defect was visible.

  MEASURED -- run over the real corpus before it ships, not reasoned
              about. Every check written here in one day reported
              defects that were not there until it was narrowed, and one
              made authors reword correct text to satisfy it.

  SCOPED   -- it states what it fires on and what it must not. If
              telling a true hit from a false one needs a reader, it is
              not mechanical and does not ship.

  CHANNELLED -- a warning never shares a channel with a refusal. A
              warning beside a block teaches its reader to skip the
              block.

Where the corpus is too loose for a check to be precise, the remedy is
the DOCUMENT convention, not a cleverer pattern. Then the check measures
whether the convention took.

Record every decline with its measurement and the condition that would
reopen it. One decline here was correctly reversed two weeks later by a
new measurement, and that reversal is the rule working rather than
failing.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path

# ---------------------------------------------------------------- genres

ALL = {"structure", "ids", "link", "path", "symbol", "lineref",
       "quote", "version", "sections", "gate", "milestone", "count",
       "deadnames", "uncited", "history", "sentence",
       "purpose"}

# A check's channel matches its certainty. These four decide something a
# reader would otherwise judge, and none has yet been measured on a corpus
# held out from the one it was written against -- so they report and never
# refuse. Everything else is exact by construction: a link resolves or it
# does not, a token is present or absent.
#
# The split is not a hedge. Measured out of sample, one of these was right
# about one time in twelve and another fired about eleven times per
# document; on a shared channel that noise buys its way past the exact
# checks, and a reader learns to ignore all of them. A check leaves this
# set by being measured, never by being argued for.
# `purpose` joined them after measurement. It is exact -- the line is
# there or it is not -- but it is not SCOPED: on the day a project
# declares its genres it fires on every document at once, and every
# finding says "you have not declared the next thing yet". Measured
# at 27 of 27 on one project, none of them a defect in any document.
# That is a migration list, not a gate.
ADVISORY = {"uncited", "history", "sentence", "purpose", "path-advice"}
# A report longer than this many lines goes to a file, with a summary on
# stdout: a whole-project run printed more than a reader could take in.
REPORT_LINES = 40
SUMMARY_FILES = 10   # the files with the most findings, named in the summary
SUMMARY_NOTES = 5    # more notes than this go only to the report

GENRE_CHECKS = {
    # `path` and `symbol` on a spec or a plan are decided per document, not
    # per genre -- see `unbuilt_work`. Genre was the first axis tried and it
    # was wrong: it cut those two and left `lineref` on, which is exactly as
    # forward-looking, and a corpus showed the kept twin producing true
    # findings where the cut pair would have produced seven more.
    "spec": ALL,
    "plan": ALL,
    "adr": ALL,
    "standard": ALL,
    # Prose describes other people's software. A path in a foreign tree is
    # the genre's normal content, not a defect -- measured at 21 of 43
    # documents in one project.
    # `sentence` is here and is NOT called `prose`. The genre and the check
    # shared a name, and a document declaring `Genre: prose` did not run the
    # check named `prose` -- a reader found that only because a canary they
    # planted came back silent. The check reads sentence length; the genre
    # is published text. Prose published to a reader is where length hurts
    # most, so it runs there too.
    "prose": {"structure", "link", "count", "deadnames", "purpose",
              "sentence"},
    # An instruction document's steps are executed by `verify --follow`.
    # What a script can decide about it is whether its links and its cited
    # paths resolve -- a broken path in a command is a broken step.
    "instructions": {"structure", "link", "path", "lineref", "purpose"},
    # A record is frozen, so `quote` is off: its quotations describe the
    # state of a source at the date in its header, and a source corrected
    # afterwards makes a correct record report as wrong. `link` is on --
    # a record cites documents, that is most of what it does, and a
    # relative link a file move broke is the one correction to a landed
    # record that is permitted. Leaving it off meant declaring the genre
    # REMOVED a check, which is the wrong direction for the one line a
    # project is being asked to add.
    "record": {"structure", "ids", "milestone", "deadnames", "link"},
}
NO_GENRE = {"structure", "link", "quote", "deadnames"}

# The line is `Genre: <word>`: one word, nothing after it.
GENRE_RE = re.compile(
    r"^[ 	]*(?:[-*][ 	]+)?\**Genre:?\**[ 	]*`?([A-Za-z]+)`?[ 	]*$", re.MULTILINE)

WORD_NUM = {w: i for i, w in enumerate(
    ["zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten",
     "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen",
     "nineteen", "twenty"])}

EXT = (r"\.(?:py|js|ts|sh|md|json|ya?ml|toml|cfg|ini|txt|html|css|sql|"
       r"c|h|cpp|hpp|rs|go|rb|lua|svg|png|ico|xml|desktop)")
SYMBOL_RE = re.compile(r"^([\w./-]+" + EXT + r")::?([A-Za-z_]\w*)\(?\)?$")
# Three citation shapes, because a document uses all three and matching one
# absorbed nothing. `file.py:42`, `file.py:42-65` (the range: the first
# line must exist and the last must not run past the end), and
# `file.py:42,58,91`. A bare module name with no line is check_path's.
LINEREF_RE = re.compile(
    r"^([\w./-]+?):(\d+)(?:-(\d+))?((?:,\d+)*)(?::(\S+))?$")
# A project id, not a line range (L762-784), a part number (RX-6600) or a
# constant (ORIGHEIGHT-32). The prefix must be letters and the number must
# be zero-padded, which is what a roadmap allocator produces.
def id_patterns(prefix, width=2):
    """Match only this project's own ids.

    Without a declared prefix there is no honest pattern: `SHA-256`,
    `CWE-1236`, `RX-6600` and `L762-784` all satisfy a generic one.

    The digit floor matters too. A single-digit form matched `DOOM-1` in
    the sentence "the DOOM-1 episode", which is prose and not an id.

    The DEFINITION form is strict: an item's head, at the start of a line,
    with the id in brackets. A loose form read every body bullet that
    cited another item as a second definition -- 39 false findings in one
    roadmap, against zero real duplicates.
    """
    p = re.escape(prefix)
    d = r"-\d{" + str(width) + ",6}"
    return (re.compile(r"\b(" + p + d + r")\b"),
            re.compile(r"^[-*]\s+\S*\s*\[(" + p + d + r")\]"))
CHANGELOG_CATS = ["Added", "Changed", "Deprecated", "Removed",
                  "Fixed", "Security"]


class Unrun(str):
    """A note saying something was not checked, so the run is degraded."""


def norm(s: str) -> str:
    """Whitespace-normalise. Prose hard-wraps; a quotation must survive it."""
    s = re.sub(r"^\s*>+\s?", "", s, flags=re.MULTILINE)      # blockquote markers
    return re.sub(r"\s+", " ", s).strip()


SETEXT_RE = re.compile(r"^(=+|-+)\s*$")
NOT_UNDERLINABLE = re.compile(r"^\s*(?:[-*+]\s|\d+\.\s|\||>|#)")


def heading_texts(numbered_lines):
    """Headings, both hash-prefixed and setext-underlined.

    A run of dashes is an underline only when the line above it can carry
    one. After a list item, a table row, a block quote or another heading
    it is a thematic break, and treating it as an underline invents an
    anchor that does not exist -- which would make a bad anchor pass.
    """
    lines = [text for _, text in numbered_lines]
    out = []
    for i, line in enumerate(lines):
        if line.startswith("#"):
            out.append(line.lstrip("#").strip())
            continue
        if not SETEXT_RE.match(line) or i == 0:
            continue
        above = lines[i - 1]
        if not above.strip() or NOT_UNDERLINABLE.match(above):
            continue
        out.append(above.strip())
    return out


def slug(heading: str) -> str:
    s = re.sub(r"[`*_]", "", heading).strip().lower()
    s = re.sub(r"[^\w\s-]", "", s)
    # GitHub replaces each space; it does not collapse runs. Removing `&`
    # from "Storage & data" leaves two spaces and therefore two hyphens.
    return s.replace(" ", "-").strip("-")


# ---------------------------------------------------------------- document

# A sentence ends at a terminator, through any run of closing markup, and
# the next one may open with a bracket, a section sign or emphasis. Measured
# on two held-out corpora: a bare terminator followed by a capital missed
# boundaries in both, because `.**` and `."` never split. A reported length
# that spans two sentences is not a length.
BREAK_RE = re.compile(r"[.!?][*_)\]\"'’”]*(\s+)(?=[A-Z`*(\[§])")
# An abbreviation is not a terminator, and admitting `(` and `[` as openers
# is what made these bite: a claim was cut from the query that proves it,
# which is the failure reading sentences instead of lines exists to avoid.
ABBREV = re.compile(r"(?:^|[\s(])(?:[A-Za-z]\.[A-Za-z]|e\.g|i\.e|cf|vs|etc"
                    r"|approx|Fig|No|Mr|Mrs|Dr|St|vol|ch|§)\.$", re.IGNORECASE)


def sentence_break(text):
    """Where `text`'s first sentence ends, or None if it does not end here."""
    pos = 0
    while True:
        m = BREAK_RE.search(text, pos)
        if not m:
            return None
        if not ABBREV.search(text[:m.start(1)]):
            return m.start(1)
        pos = m.end(1)


class Doc:
    def __init__(self, path: Path, text: str, display: str):
        self.path = path
        self.display = display
        self.text = text
        self.lines = text.splitlines()
        self.genre = self._genre()
        self.fenced, self.ended_inside_fence = self._fenced()

    def _genre(self):
        head = "\n".join(self.lines[:25])
        m = GENRE_RE.search(head)
        return m.group(1).lower() if m else None

    def _fenced(self):
        """Line numbers inside fenced blocks, and whether the file ended
        inside one.

        Parity cannot be derived by counting backticks across the raw
        text: a triple backtick inside an inline code span makes the count
        odd and the file looks unclosed. Only this scan, which anchors a
        fence at the start of a line, knows.
        """
        inside, out, opener = False, set(), None
        for n, line in enumerate(self.lines, 1):
            m = re.match(r"\s*(`{3,}|~{3,})", line)
            # A backtick opener's info string holds no backtick
            # (CommonMark 4.5): ```cpp``` at a line start is a span.
            if (m and not inside and m.group(1)[0] == "`"
                    and "`" in line[m.end():]):
                m = None
            if m and (not inside or m.group(1)[0] == opener):
                inside, opener = not inside, m.group(1)[0]
                out.add(n)
                continue
            if inside:
                out.add(n)
        return out, inside

    def prose_lines(self):
        for n, line in enumerate(self.lines, 1):
            if n not in self.fenced:
                yield n, line

    def headings(self):
        return heading_texts(list(self.prose_lines()))

    def sentences(self):
        """(first line, sentence) over prose, across the hard wrap.

        A claim and its evidence are written as one sentence and wrapped
        into several lines. Anything that reads a line at a time sees
        half a claim.
        """
        out, buf, start, prev = [], [], None, None
        for n, line in self.prose_lines():
            # A gap in the line numbers means something was skipped -- a
            # fenced block, and nothing else today. Joining across it welds
            # the sentence before a code sample to the one after it.
            # Measured on a held-out corpus: it absorbed a whole label.
            if prev is not None and n != prev + 1 and buf:
                out.append((start, " ".join(buf)))
                buf, start = [], None
            prev = n
            s = line.strip()
            # A list item is its own unit. Joining consecutive lines glued
            # six bullets into one 49-word "sentence" -- a check that
            # reports prose as too long when the prose is a list.
            bullet = re.match(r"[-*+]\s|\d+[.)]\s", s)
            if not s or s.startswith(("#", "|", ">", "```")) or bullet:
                if buf:
                    out.append((start, " ".join(buf)))
                    buf, start = [], None
                if bullet:
                    # One unit for JOINING -- consecutive bullets are not
                    # one sentence. But a bullet holding two sentences
                    # still holds two, and an unwrapped one-line bullet was
                    # every remaining segmentation residual on a held-out
                    # corpus.
                    rest = s
                    while True:
                        cut = sentence_break(rest)
                        if cut is None:
                            break
                        out.append((n, rest[:cut].rstrip()))
                        rest = rest[cut:].lstrip()
                    out.append((n, rest))
                continue
            if start is None:
                start = n
            buf.append(s)
            while True:
                joined = " ".join(buf)
                # The terminator may be followed by a closing quote or
                # bracket, and the next sentence may open with one. Measured
                # out of sample: without both, 11% of this check's hits
                # carried a boundary it had not split, and 5% did not exceed
                # the threshold at all once split -- so it reported a length
                # that was not a sentence's.
                cut = sentence_break(joined)
                if cut is None:
                    break
                out.append((start, joined[:cut].rstrip()))
                buf, start = [joined[cut:].lstrip()], n
                if not buf[0]:
                    buf, start = [], None
                    break
        if buf:
            out.append((start, " ".join(buf)))
        return [(s, x) for s, x in out if x.strip()]

    def sections(self):
        """(heading, first line, last line) per heading, outside fences.

        The unit a reader works in. A claim and the path that locates it
        belong to the same section; a path three sections away does not
        help whoever is reading this one.
        """
        marks = [(n, line.lstrip("#").strip())
                 for n, line in self.prose_lines()
                 if line.lstrip().startswith("#")]
        out = []
        for i, (n, title) in enumerate(marks):
            end = marks[i + 1][0] - 1 if i + 1 < len(marks) else len(self.lines)
            out.append((title, n, end))
        return out


# ---------------------------------------------------------------- checks

def check_structure(doc, ctx, add):
    if doc.ended_inside_fence:
        add(len(doc.lines), "structure", "unclosed code fence")
    if (doc.lines and doc.lines[0].strip() == "---"
            and "---" not in [ln.strip() for ln in doc.lines[1:40]]):
        add(1, "structure", "frontmatter opened and never closed")
    width, said = None, False
    for n, line in doc.prose_lines():
        if line.lstrip().startswith("|"):
            cols = _pipes(line)
            if width is None:
                width, said = cols, False
            elif cols > width and not said:
                # One finding per table. Reported per row, a single ragged
                # table read as dozens of defects and buried the rest of
                # the run beneath itself.
                add(n, "structure",
                    "this table row has more cells than its header, so the "
                    "extra ones are dropped from the render and appear "
                    "nowhere a reader looks")
                said = True
        else:
            width = None
    # The project's actual changelog, not a document ABOUT changelogs. A
    # prefix match claimed `changelog-format.md`, whose numbered headings
    # were then read as Keep-a-Changelog categories -- the same mistake
    # `is_the_roadmap` exists to prevent one genre over.
    if doc.path.stem.upper() == "CHANGELOG":
        _changelog(doc, add)


def _changelog(doc, add):
    seen, version = set(), None
    for n, line in doc.prose_lines():
        m = re.match(r"##\s+\[?([^\]\s]+)\]?", line)
        if m:
            version = m.group(1)
            if version in seen:
                add(n, "structure", f"version heading {version} appears twice")
            seen.add(version)
            continue
        if re.match(r"###\s+\d{4}-\d{2}-\d{2}", line):
            continue          # a dated topic heading; the category is not first
        if re.match(r"###\s+(\w+)", line):
            cat = re.match(r"###\s+(\w+)", line).group(1)
            if version is None:
                add(n, "structure", f"category {cat!r} before any version")
            elif cat not in CHANGELOG_CATS:
                add(n, "structure", f"{cat!r} is not a Keep-a-Changelog category")


VERSION_HEADING_RE = re.compile(
    # A release, `## 0.2.0 — Theme`. Also a patch STREAM, `## 0.4.x`, where
    # an `x` in the patch field says items are cut when ready rather than
    # held for one date.
    r"^#{2,3}\s+v?(\d+\.\d+\.(?:\d+|x))\b")
# Work that is deliberately under no release, and says so. A heading here
# PLACES its items: they are scheduled for nothing on purpose, which is a
# decision, where an item under an ordinary heading is an oversight. Without
# this the check could not tell the two apart, so a project with a hundred
# genuinely unscheduled items could never satisfy it -- and one could not
# commit its roadmap at all.
UNSCHEDULED_HEADING_RE = re.compile(
    r"^#{2,3}\s+(?:Unscheduled|No release|Standing|Backlog)\b", re.IGNORECASE)


def check_milestones(doc, ctx, add):
    """Every actionable roadmap item sits under a version heading.

    An item under none has no answer to when it happens, which is the
    commonest real defect in a roadmap and the one nobody notices: the
    item reads as planned and is scheduled for nothing.
    """
    if not is_the_roadmap(doc, ctx):
        return
    prefix = ctx["cfg"].get("id_prefix")
    if not prefix:
        # Name THIS check. The ids note says id checks were skipped and
        # never mentions this one, so a project with no declaration -- which
        # is every unadopted project -- got no milestone line at all and a
        # roadmap that read as checked. Two sessions found the same silence
        # on this path, on the same afternoon it was fixed on another.
        ctx["note"](Unrun("milestone: did not run -- no `check_doc.id_prefix` is "
                    "declared, so no roadmap item can be recognised. "
                    "Nothing was checked about where this work is scheduled"))
        return
    # `version_files` decides which shape this roadmap takes, and the same
    # declaration decides it for the releases standard -- one fact, two
    # standards, no second judgement. Absent means the project has no
    # release, so it groups by theme and carries no version headings.
    #
    # Demanding them anyway refused a project FOR CONFORMING, and its only
    # escape was to hide the work under a group word, which would have said
    # "unscheduled" about work that is simply not versioned. Two different
    # statements, and the wrong one.
    releases, _ = _cuts_releases(ctx)
    if not releases:
        for n, line in doc.prose_lines():
            if VERSION_HEADING_RE.match(line):
                add(n, "milestone",
                    "a version heading, in a project with no sign of a "
                    "release -- no `version_files` declared, no "
                    "`.claude/bump.json`, and no version tag. Either it "
                    "does release and one of those should say so, or it "
                    "groups by theme with no version and no date")
        ctx["note"]("milestone: ran -- nothing says this project cuts a "
                    "release, so its roadmap is checked for the ABSENCE of "
                    "version headings")
        return
    _, definition = id_patterns(prefix, ctx["cfg"].get("id_digits", 2))
    unplaced, any_version, actionable = _placement(doc, definition)
    # A check that passes silently and a check that did not run produce the
    # same output, and a reader cannot tell them apart -- which is the
    # defect this whole checker exists against, arriving in the checker
    # itself. Reported by the first project to run it for real. Only this
    # check says so: it decides the shape of a whole document, so its
    # silence carries the most weight.
    if not actionable:
        # ZERO matched is not a pass, and saying "0 items, all placed" is the
        # silent false clean the paragraph above swears off -- it survived in
        # the one branch where the count is zero. The usual cause is a roadmap
        # dialect this checker's id pattern cannot match, so nothing was
        # examined at all. Reported 2026-09-26 by a project whose ids are
        # pass-headings ("Pass 59.64"), where the check reported clean over
        # nothing.
        ctx["note"](Unrun("milestone: DEGRADED -- 0 items matched, so nothing was "
                    "checked. Either this roadmap has no actionable items, or "
                    "its id dialect is one this check cannot read"))
        return
    if not unplaced:
        plural = "" if actionable == 1 else "s"
        ctx["note"](f"milestone: ran -- {actionable} actionable item{plural}, "
                    "all placed under a version heading")
        return
    # Bind forward. A roadmap that already carries unplaced items is not
    # made worse by an edit that adds none, and refusing that edit refuses
    # every commit the project makes -- which in a store-rendered roadmap
    # is every roadmap write it performs. Measured on one project: adding
    # a blank line was refused over thirteen items the edit did not touch.
    #
    # What still fails is adding an unplaced item, and removing a version
    # heading -- which unplaces the items beneath it, so the same
    # comparison catches it without a second rule.
    try:
        rel = str(doc.path.resolve().relative_to(ctx["root"]))
    except ValueError:
        rel = None
    prior = git("show", "HEAD:" + rel, cwd=ctx["root"]) if rel else None
    if prior is not None:
        before, _, _ = _placement(Doc(doc.path, prior, str(doc.path)),
                                  definition)
        known = {ident for _, ident in before}
        carried = len(unplaced)
        unplaced = [(n, i) for n, i in unplaced if i not in known]
        if not unplaced:
            # Not "all placed" -- that would be false. Say what is true:
            # the check ran, some items are unplaced, and this edit added
            # none of them.
            ctx["note"](f"milestone: ran -- {carried} of {actionable} actionable "
                        "items are under no version heading, and this edit "
                        "added none of them")
            return
    if not any_version:
        # The roadmap is not organised by release at all. That is one
        # finding about the roadmap. Reporting it per item buries it.
        plural = "" if len(unplaced) == 1 else "s"
        add(1, "milestone",
            "this roadmap carries no version headings at all, so nothing "
            f"says when any of its work happens -- {len(unplaced)} actionable "
            f"item{plural} unplaced. Group them under `## 0.1.0 — <theme>` "
            "headings, or under `## Unscheduled` where that is the honest "
            "answer")
        return
    for n, ident in unplaced[:20]:
        add(n, "milestone", f"{ident} is under no version heading, so "
                            "nothing says which release it is for. "
                            "`## Unscheduled` places it deliberately")
    if len(unplaced) > 20:
        ctx["note"](f"milestone: {len(unplaced) - 20} further unplaced "
                    "items not listed")


CLOSED_MARKERS = ("\u2705", "\U0001f6ab", "\U0001f4ad")


def _closed(line):
    """A roadmap item that is shipped, dropped, or only being considered.

    Only work still to happen owes a release. Asked of the whole history,
    this reported every shipped item in an adopting project as unplaced --
    157 of them in one -- which files a breach against a project for its
    past rather than its next edit.

    An unrecognised marker counts as actionable. A check that quietly
    stops checking is worse than one that asks too much.
    """
    return any(mark in line.split("[", 1)[0] for mark in CLOSED_MARKERS)


def _placement(doc, definition):
    """(unplaced actionable items, whether any version heading exists).

    A version heading owns everything down to the next heading at its own
    level or above. Anything deeper is a grouping INSIDE the release -- a
    release split by theme is an ordinary shape, and reading a deeper
    heading as the end of the release placed none of its items. Measured
    on a roadmap grouped by topic: 178 items under a correct version
    heading, every one of them reported unplaced.
    """
    version, level = None, 0
    unplaced, any_version, actionable = [], False, 0
    for n, line in doc.prose_lines():
        if line.startswith("#"):
            depth = len(line) - len(line.lstrip("#"))
            m = VERSION_HEADING_RE.match(line)
            if m:
                any_version = True
            if m or UNSCHEDULED_HEADING_RE.match(line):
                version = m.group(1) if m else "unscheduled"
                level = depth
            elif depth <= level:
                version, level = None, 0
            continue
        m = definition.match(line)
        if m and not _closed(line):
            actionable += 1
            if version is None:
                unplaced.append((n, m.group(1)))
    return unplaced, any_version, actionable


def _cuts_releases(ctx):
    """Does this project cut releases, and what says so?

    Three sources, because a project records this where its OWN tooling
    reads it. Reading only `version_files` was wrong on every project
    measured: two independent sessions, on two projects, both cutting real
    releases -- eleven tags and twenty-four -- and neither declaring the
    key, because each records its release recipe in `.claude/bump.json`.

    Getting it wrong is not a missed finding. A project that declares an
    id prefix and no `version_files` had every one of its correct version
    headings reported as a defect -- refused for conforming, on exactly
    the projects being asked to add those headings. The fourth instance of
    that shape in one day.

    A tag counts because cutting one is the act itself. The pattern is
    deliberately narrow: `v1.2` or `1.2`, optionally with more. A tag
    named for anything else does not answer this question.
    """
    if ctx["cfg"].get("version_files"):
        return True, "`version_files` is declared"
    if (ctx["root"] / ".claude" / "bump.json").is_file():
        return True, "`.claude/bump.json` names a release recipe"
    tags = git("tag", "-l", cwd=ctx["root"]) or ""
    for tag in tags.split():
        if re.match(r"^v?\d+\.\d+(\.\d+)?", tag):
            return True, f"the repository carries version tags ({tag})"
    return False, ""


def is_the_roadmap(doc, ctx):
    """The project's actual roadmap, not a document about roadmaps.

    A prefix match on the filename claimed `roadmap-format.md`, so a
    standard took the roadmap branch: its examples do not use the item-head
    form, which fired the dialect note against a roadmap that had parsed
    correctly, and its own id citations went unchecked because of its name.
    """
    return doc.path.resolve() == ctx["roadmap_path"]


def check_ids(doc, ctx, add):
    prefix = ctx["cfg"].get("id_prefix")
    if not prefix:
        ctx["note"](Unrun("ids: no check_doc.id_prefix declared; id checks "
                    "skipped -- without it a generic pattern matches "
                    "version numbers and part numbers"))
        return
    ID_RE, DEFINITION_RE = id_patterns(prefix, ctx["cfg"].get("id_digits", 2))
    universe = ctx.get("ids")
    if universe is None:
        ctx["note"](Unrun("ids: no ROADMAP.md found; id resolution skipped"))
        return
    if is_the_roadmap(doc, ctx):
        counts = {}
        for n, line in doc.prose_lines():
            # The definition is the id at the HEAD of an item, in brackets.
            # An id in a body bullet is a citation and is expected: on one
            # measured corpus every duplicate reported was a citation.
            m = DEFINITION_RE.match(line)
            if m:
                counts.setdefault(m.group(1), []).append(n)
        if not counts:
            # The strict definition form matched nothing, so this roadmap
            # uses another dialect. Saying nothing here would leave every
            # id citation in every other document reporting "appears in no
            # roadmap item" against an empty universe.
            ctx["note"](Unrun("ids: no item heads matched the bracketed "
                        "definition form; duplicate detection skipped for "
                        "this roadmap's dialect"))
            return
        for ident, at in counts.items():
            if len(at) > 1:
                add(at[1], "ids", f"{ident} is defined more than once")
        return
    for n, line in doc.prose_lines():
        for m in ID_RE.finditer(line):
            if m.group(0) not in universe:
                add(n, "ids", f"{m.group(0)} appears in no roadmap item")


def _within(path, root):
    """Containment, for an absolute target."""
    try:
        return path.resolve().is_relative_to(Path(root).resolve())
    except (OSError, ValueError):
        return False


def _uncoded(line):
    """`line` with its inline code spans blanked.

    What is inside backticks is being SHOWN, not used. A document
    explaining Markdown writes `[text](url)` as an example, and a reader
    that scans the raw line reports the example as a dead link -- which
    every document that explains the syntax will trip, so the class is
    noisiest exactly where it is most confidently wrong. Blanked rather
    than deleted so column positions survive.
    """
    return re.sub(r"`[^`\n]*`", lambda m: " " * len(m.group(0)), line)


def check_link(doc, ctx, add):
    for n, raw in doc.prose_lines():
        line = _uncoded(raw)
        for _text, target in re.findall(r"\[([^\]]*)\]\(([^)\s]+)\)", line):
            if re.match(r"(https?|mailto|ftp):", target):
                continue
            if "<" in target or ">" in target:
                continue      # `../specs/<ID>-<topic>.md` in a template is
                              # a placeholder, not a path
            file_part, _, anchor = target.partition("#")
            base = doc.path.parent
            if file_part:
                cand = Path(file_part).expanduser()
                if cand.is_absolute():
                    # Containment, the rule check_path already applies: a
                    # target outside the tree being checked is not this
                    # tree's claim to make.
                    #
                    # Unexpanded, `~/x` read as a relative directory named
                    # `~`, so every such link reported missing. A rule that
                    # fails all of them tells none of them apart -- on one
                    # corpus it landed on two genuinely dead targets and
                    # would have reported two live ones identically.
                    if not _within(cand, ctx["root"]):
                        continue
                    tgt = cand.resolve()
                    if not tgt.exists():
                        add(n, "link", f"{target} -> no such file")
                        continue
                else:
                    tgt = (base / file_part).resolve()
                    if not tgt.exists():
                        tgt2 = (ctx["root"] / file_part).resolve()
                        if not tgt2.exists():
                            add(n, "link", f"{target} -> no such file")
                            continue
                        tgt = tgt2
            else:
                tgt = doc.path
            if anchor:
                slugs = ctx["slugs"](tgt)
                if slugs is not None and slug(anchor) not in slugs:
                    add(n, "link", f"{target} -> no heading with that anchor")


def _pipes(line):
    """A pipe inside a code span or escaped is text, not a column break."""
    return re.sub(r"`[^`\n]*`", "", line).replace(r"\|", "").count("|")


def _spans(line):
    return re.findall(r"`([^`\n]+)`", line)


def _pathish(tok):
    if " " in tok or any(c in tok for c in "<>{}$*|\\"):
        return False
    if "://" in tok or tok.startswith(("-", "/", "~")):
        return False          # a flag, a web route, a home path -- not this tree
    if tok in (".", "..") or tok.rstrip("/") in (".", ".."):
        return False
    if re.fullmatch(EXT, tok):
        return False          # a bare extension names no file
    return "/" in tok or re.search(EXT + r"$", tok) is not None


def check_path(doc, ctx, add):
    ignore = ctx["cfg"].get("ignore_paths", [])
    for n, line in doc.prose_lines():
        for tok in _spans(line):
            tok = tok.rstrip(".,;:")
            if not _pathish(tok) or tok in ignore:
                continue
            if "::" in tok or re.search(r":\d+", tok):
                continue          # a symbol or line citation, checked below
            # `engine/renderer/renderer.h/cpp` names two files in one
            # token. Both exist; the joined form does not.
            joined = re.match(r"^(.*)\.(\w+)/\.?(\w+)$", tok)
            if joined:
                stem, a, b = joined.groups()
                if all(any((base / f"{stem}.{e}").exists()
                           for base in (doc.path.parent, ctx["root"]))
                       for e in (a, b)):
                    continue
            base = tok.rsplit("/", 1)[-1]
            if "." in base and not re.search(EXT + r"$", tok):
                continue          # `routes/sync._auth_command` is a symbol
            bases = (doc.path.parent, ctx["root"])
            if any((b / tok).exists() for b in bases):
                continue
            if "/" in tok:
                # Containment. A script may only judge a token it can first
                # prove this tree is the right place to look for.
                #
                # A leading `./` defeated this entirely: the first segment
                # is `.`, which is always a directory, so the guard never
                # fired on the one prefix that most often names another
                # project's file.
                lead = tok.split("/")[0]
                if lead in (".", ".."):
                    continue
                # A bare word after a slash is vocabulary, not a file:
                # `tools/list` and `tools/call` are JSON-RPC method names.
                # This check GATES, and out of sample they were most of its
                # findings -- so no document about an MCP server could
                # commit. A filename carries a dot, a hyphen or an
                # underscore. The cost is missing an extensionless
                # `scripts/build`, and a miss is cheaper than a refusal.
                if not re.search(r"[.\-_]", tok.rsplit("/", 1)[-1]):
                    continue
                if any((b / lead).is_dir() for b in bases):
                    add(n, "path", f"{tok} does not exist. If it names "
                        "something other than a file, declare it in "
                        "check_doc.ignore_paths")


# ---- a mention is not a use -------------------------------------------
# A citation was held green by a *comment* carrying the cited name -- a
# comment that the same rename had made stale. The tool's best class was
# defeated by the artefact it exists to find (found on the LocalWebServer
# corpus: 9 stale citations available, 3 reported, the 6 missed all held
# up by prose inside the source).
#
# So strip what cannot possibly be a definition before looking. Stripping
# is the conservative half of the rule: removing a comment can only ever
# turn a pass into a finding, never the reverse, so it adds no false
# positive. The definition test below is the sharp half and can, which is
# why it reports a weaker claim in its own words rather than "not found".

_LINE_COMMENT = {
    ".sh": "#", ".bash": "#", ".zsh": "#", ".rb": "#", ".pl": "#",
    ".yml": "#", ".yaml": "#", ".toml": "#", ".r": "#",
    ".lua": "--", ".sql": "--", ".hs": "--",
}
_C_FAMILY = {".c", ".h", ".cpp", ".hpp", ".cc", ".hh", ".cxx", ".m", ".mm",
             ".js", ".mjs", ".cjs", ".ts", ".tsx", ".jsx", ".java", ".go",
             ".rs", ".cs", ".swift", ".kt", ".kts", ".php", ".glsl",
             ".vert", ".frag", ".comp", ".hlsl", ".scala", ".dart"}


def _strip_python(text):
    """Blank comments in place. Lines are preserved, strings are kept.

    In place, because the definition test below matches line-anchored
    forms -- an earlier version joined the surviving tokens and every
    binding in the corpus stopped matching, turning two real definitions
    into findings.

    Strings are kept deliberately. A registration table defines a name as
    a string literal (`"MathDiv"` in a node table, measured on one
    project's corpus), and stripping those reported a symbol that is genuinely
    there. Comments are the class that held a stale citation green, and
    comments are what this removes.
    """
    import io
    import tokenize
    lines = text.splitlines()
    try:
        toks = list(tokenize.generate_tokens(io.StringIO(text).readline))
    except (tokenize.TokenError, IndentationError, SyntaxError):
        return None                     # Unparseable -- say so, do not guess.
    for tok in toks:
        if tok.type != tokenize.COMMENT:
            continue
        (r1, c1), (r2, c2) = tok.start, tok.end
        for r in range(r1, min(r2, len(lines)) + 1):
            if r - 1 >= len(lines):
                break
            line = lines[r - 1]
            a = c1 if r == r1 else 0
            b = c2 if r == r2 else len(line)
            lines[r - 1] = line[:a] + " " * (b - a) + line[b:]
    return "\n".join(lines)


def _blank_comments(text, opens):
    """Blank // and /* */ (or a line marker) without disturbing offsets.

    String literals are skipped over rather than blanked, so a name a
    registration table defines as a literal still counts as present.
    """
    out, i, n = list(text), 0, len(text)
    line_mark, block = opens
    while i < n:
        c = text[i]
        if line_mark and text.startswith(line_mark, i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            for k in range(i, j):
                out[k] = " "
            i = j
        elif block and text.startswith(block[0], i):
            j = text.find(block[1], i + len(block[0]))
            j = n if j < 0 else j + len(block[1])
            for k in range(i, j):
                if text[k] != "\n":
                    out[k] = " "
            i = j
        elif c in "\"'":
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            i = j + 1
        else:
            i += 1
    return "".join(out)


def code_only(path, text):
    """Source with prose removed, or None where the language is unknown.

    None is not a failure -- it routes the caller to the presence test,
    which is what ran everywhere before this and is still right for a
    language nothing here can parse.
    """
    suffix = path.suffix.lower()
    if suffix == ".py":
        return _strip_python(text)
    if suffix in _C_FAMILY:
        return _blank_comments(text, ("//", ("/*", "*/")))
    if suffix in _LINE_COMMENT:
        return _blank_comments(text, (_LINE_COMMENT[suffix], None))
    return None


def _defines_python(code, name):
    """A binding, not a mention. Covers the module constant deliberately.

    Without the assignment form this trades six missed citations for a new
    false positive on every module-level constant -- named as a caveat by
    the session that found the defect, and true of their tree.
    """
    n = re.escape(name)
    forms = (
        rf"^\s*(?:async\s+)?def\s+{n}\b",        # function or method
        rf"^\s*class\s+{n}\b",                   # class
        rf"^\s*{n}\s*(?::[^=\n]+)?=(?!=)",        # constant or attribute
        rf"^\s*(?:from|import)\s+.*\b{n}\b",     # re-export
        rf"^\s*{n}\s*=\s*$",                      # assignment, wrapped
    )
    return any(re.search(f, code, re.MULTILINE) for f in forms)


def check_symbol(doc, ctx, add):
    """Only the explicit `file.ext:symbol` / `file.ext::symbol` form."""
    pat = SYMBOL_RE
    for n, line in doc.prose_lines():
        for tok in _spans(line):
            m = pat.match(tok.rstrip(".,;:"))
            if not m:
                continue
            f = _resolve(m.group(1), doc, ctx)
            if f is None:
                continue                        # check_path reports the file
            name, where = m.group(2), m.group(1)
            raw = f.read_text(errors="replace")
            code = code_only(f, raw)
            body = raw if code is None else code
            if not re.search(r"\b" + re.escape(name) + r"\b", body):
                add(n, "symbol", f"{name} not found in {where}"
                    + ("" if code is None else " (a comment does not count)"))
            elif f.suffix.lower() == ".py" and code is None:
                ctx["note"](Unrun(f"symbol: {where} could not be tokenized; "
                                  f"whether it defines {name} was not checked"))
            elif f.suffix.lower() == ".py" and not _defines_python(code, name):
                # Weaker claim, weaker words. The name is really there; what
                # is missing is a binding. Say only that, so a false positive
                # from an unusual definition reads as what it is.
                add(n, "symbol",
                    f"{name} appears in {where} but not as a definition, "
                    "an assignment or an import -- citation may be stale")


def check_lineref(doc, ctx, add):
    """`file.ext:12:token` -- the line must exist AND hold the token.

    `file.ext:12` alone can only be tested for the file being that long,
    which passes on a citation that has drifted by three lines -- measured
    on a real corpus, where none of 297 citations used the token form and a
    stale one passed. A check that reports clean on the rot it exists to
    find is the failure this workflow is built against, so a bare citation
    is reported as untested rather than passed.
    """
    pat = LINEREF_RE
    unverifiable = []
    for n, line in doc.prose_lines():
        for tok in _spans(line):
            m = pat.match(tok.rstrip(".,;:"))
            if not m:
                continue
            f = _resolve(m.group(1), doc, ctx)
            if f is None:
                continue
            body = f.read_text(errors="replace").splitlines()
            wanted_lines = [int(m.group(2))]
            if m.group(3):
                wanted_lines.append(int(m.group(3)))
            wanted_lines += [int(x) for x in m.group(4).split(",") if x]
            over = [w for w in wanted_lines if w > len(body)]
            if over:
                add(n, "lineref",
                    f"{tok} -- {m.group(1)} has {len(body)} lines, and this "
                    f"names line {over[0]}")
            elif m.group(5):
                if m.group(5) not in body[wanted_lines[0] - 1]:
                    add(n, "lineref",
                        f"{tok} -- line no longer holds that token")
            else:
                unverifiable.append(tok)
    _lineref_note(doc, ctx, unverifiable)


SERVES_RE = re.compile(r"^\s*Serves:\s*([A-Z]{2,9}-\d{1,6})\s*$", re.MULTILINE)
# spec-format.md § 3.2 writes its header lines in bold, so each of these
# takes `**Key:**` as well as `Key:`.
DESCRIBES_RE = re.compile(r"^\s*\**Describes:\**\s*(planned|current)\.?\s*$",
                          re.MULTILINE | re.IGNORECASE)
# The standard's own roadmap id: the first id on its Source line.
SOURCE_RE = re.compile(r"^\s*\**Source:\**[^\n]*?\b([A-Z]{2,9}-\d{1,6})\b",
                       re.MULTILINE)
# The standard's last Status, `shipped X.Y.Z (DATE)`: the work exists.
STATUS_SHIPPED_RE = re.compile(r"^\s*\**Status:\**\s*shipped\b",
                               re.MULTILINE | re.IGNORECASE)
# The id may be the whole stem -- `FIBR-0001.md` as well as
# `FIBR-0085-batch-import.md`. Requiring the hyphen read fourteen of
# fifteen specs in one project as naming no roadmap item at all, and
# told each of them to add a line it already had in its filename.
FILENAME_ID_RE = re.compile(r"^([A-Z]{2,9}-\d{1,6})(?=[-.])")
SHIPPED_RE = None       # built per project from the declared prefix


def unbuilt_work(doc, ctx):
    """True where this document describes work that does not exist yet.

    A spec for unbuilt work cannot be checked for paths or symbols: every
    finding would be correct that the thing is missing, and meaningless.
    That is the script asserting the absence of the WORK.

    A spec describing code that exists is the opposite: a stale citation in
    one is a real defect.

    **The document says which it is**, with a `Describes:` line. `planned`
    means work to come; `current` means the tree as it stands. A
    per-subsystem spec lives for years and always describes the tree, so it
    is `current` and its citations are checked always -- that shape is
    where a stale citation actually hides, and inferring it from a roadmap
    item got it backwards.

    Absent, a `Status: shipped` line means current. Otherwise the roadmap
    item decides: unresolvable means unbuilt, which is the safe side. A
    missed finding costs less than a document full of false ones.
    """
    if doc.genre not in ("spec", "plan"):
        return False
    declared = DESCRIBES_RE.search(doc.text)
    if declared:
        return False if declared.group(1).lower() == "current" else \
            "declares `Describes: planned`"
    if STATUS_SHIPPED_RE.search(doc.text):
        return False
    m = (SERVES_RE.search(doc.text) or SOURCE_RE.search(doc.text)
         or FILENAME_ID_RE.match(doc.path.name))
    if not m:
        return "names no roadmap item, so whether its work has shipped " \
               "cannot be read"
    shipped = ctx.get("shipped_ids", set())
    if not shipped:
        # Nothing was read, so nothing can be concluded. Saying "the
        # roadmap does not show it as shipped" here is a false reason for
        # a true skip, and a reader who trusts it goes and edits a correct
        # roadmap. An empty set has one cause: no `check_doc.id_prefix`,
        # without which no id can be recognised anywhere.
        return "no roadmap statuses could be read (no " \
               "`check_doc.id_prefix` is declared), so whether this work " \
               "has shipped is unknown -- treated as unbuilt"
    if m.group(1) not in shipped:
        return f"serves {m.group(1)}, which the roadmap does not show as " \
               "shipped"
    return False


# A vendored tree is somebody else's code. A finding there is unfixable
# by construction where the project's rule is to patch upstream and
# re-vendor -- measured at nearly every finding in one such project. The
# default is a convenience, not a rule; a project declares its own.
VENDORED_DEFAULT = ("deps/", "vendor/", "vendored/", "third_party/",
                    "thirdparty/", "external/", "node_modules/")


def is_vendored(rel, cfg):
    prefixes = cfg.get("vendored")
    if prefixes is None:
        prefixes = VENDORED_DEFAULT
    rel = str(rel).replace("\\", "/")
    return any(rel.startswith(p) or ("/" + p) in rel for p in prefixes)


def excluded_by(rel, entries):
    """Does `rel` match a `not_documents` entry?

    An entry is a path, or a directory glob ending `/**`. Both consumers
    match by exactly this rule; a ruling that allowed the glob without
    teaching either of them to read one left the exclusions inert, which
    is worse than the ban it replaced -- a project believes machinery is
    excluded and every commit touching it is still refused.
    """
    rel = str(rel).replace("\\", "/")
    for entry in entries or []:
        entry = str(entry).replace("\\", "/")
        if entry.endswith("/**"):
            if rel.startswith(entry[:-2]):
                return True
        elif rel == entry:
            return True
    return False


def project_root_for(path, fallback):
    """The tree this document makes claims about.

    A standard vendored inside another repository still describes its own
    project. Walk up for the declaration file, then for a repository, and
    only then fall back. Without this a document is judged against a tree it
    never mentions, which is the containment failure in another form.
    """
    for parent in [path.parent, *path.parents]:
        if (parent / ".claude" / "workflow.json").is_file():
            return parent
        if (parent / ".git").exists():
            return parent
    return fallback


def _lineref_note(doc, ctx, unverifiable):
    if unverifiable:
        ctx["note"](f"{doc.display}: {len(unverifiable)} line citation(s) "
                    "name no token, so drift could not be tested -- write "
                    "them as `file:N:token`")


def _resolve(rel, doc, ctx):
    for base in (doc.path.parent, ctx["root"]):
        p = base / rel
        if p.is_file():
            return p
    # A citation naming only a basename resolves when exactly one tracked
    # file carries that name. Ambiguity is not guessed at: two matches
    # resolve to nothing, and the citation goes unchecked rather than
    # judged against the wrong file.
    # git still lists a file removed with a plain rm.
    hits = [h for h in ctx["by_name"].get(Path(rel).name, []) if h.is_file()]
    if hits and len(hits) == 1 and Path(rel).name == rel:
        return hits[0]
    return None


def check_quote(doc, ctx, add):
    """Two attributed forms, both whitespace-normalised before matching:
       a blockquote run followed by an attribution naming a `path`, and
       inline  "text" -- `path`."""
    for n, line in doc.prose_lines():
        for quote, rel in re.findall(
                r'"([^"\n]{12,})"\s*(?:[-–—]{1,2}|\()\s*`([^`]+)`',
                line):
            _quote_in(doc, ctx, add, n, quote, rel)
    block, start = [], None
    for n, line in list(doc.prose_lines()) + [(len(doc.lines) + 1, "")]:
        if line.lstrip().startswith(">"):
            block.append(line)
            start = start or n
            continue
        if block:
            m = re.match(r"\s*(?:[-–—]{1,2}|Source:)\s*.*?`([^`]+)`",
                         line)
            if m and len(norm("\n".join(block))) >= 12:
                _quote_in(doc, ctx, add, start, norm("\n".join(block)),
                          m.group(1))
            block, start = [], None


CODE_SHAPED = re.compile(r"::|\(|_|/|\s")


def _quote_in(doc, ctx, add, n, quote, rel):
    if not CODE_SHAPED.search(quote):
        return          # prose shorthand, not a fragment of the named file
    f = _resolve(rel, doc, ctx)
    if f is None:
        return                                   # check_path reports the file
    if norm(quote) not in norm(f.read_text(errors="replace")):
        add(n, "quote", f"quoted fragment not present in {rel}")


# `count` is OFF unless a project asks for it, and the two projects that
# measured it reached opposite conclusions, which is what the switch is
# for.
#
# Against: one fixed both implementation bugs and still got only false
# positives, reporting the residue as the rule rather than the code --
# "two existing functions modified (save_photo, delete_photo):" over a
# four-item list is correct prose and an unanswerable count, because the
# number attaches to a noun in the sentence.
#
# For: the class was never wrong about lists, only about wrapped items,
# which collapsed every real list to one. With that fixed its remaining
# findings on one corpus became correct passes, and a cardinal written
# over a real list is a defect it does catch.
#
# What neither side disputes: a cardinal over a COMMA RUN is outside the
# boundary. Measured on the sentence that motivated the class -- fifteen
# things after a colon -- a comma split returns thirteen, because two
# elements each enumerate two things joined by "or". Telling which is
# reading, and reporting thirteen confidently is the worst failure this
# script has.
#
# Enable with `check_doc.count: true`.


NOT_A_COUNT_RE = re.compile(r"\d{4}-\d{2}-\d{2}|\bv?\d+\.\d+")
COUNT_WORDS = {w: i for i, w in enumerate(
    ["zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten",
     "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen",
     "nineteen", "twenty"]) if i > 1}


def check_count(doc, ctx, add):
    """A cardinal in a lead-in line against the list directly beneath it.

    Fires only when the next non-blank line starts a list. A number in
    running prose, or over a comma run, claims nothing this script can
    count.
    """
    if not ctx["cfg"].get("count"):
        return
    lines = list(doc.prose_lines())
    for i, (n, line) in enumerate(lines):
        if not line.rstrip().endswith(":"):
            continue
        lead = NOT_A_COUNT_RE.sub(" ", line)      # dates and versions out
        m = re.search(r"\b(\d{1,2}|" + "|".join(COUNT_WORDS) + r")\b",
                      lead, re.IGNORECASE)
        if not m:
            continue
        claimed = COUNT_WORDS.get(m.group(1).lower())
        if claimed is None:
            claimed = int(m.group(1))
        if not 2 <= claimed <= 30:
            continue
        j, items, indent = i + 1, 0, None
        while j < len(lines):
            ln = lines[j][1]
            if not ln.strip():
                j += 1
                if items:
                    break
                continue
            bullet = re.match(r"(\s*)(?:[-*+]|\d+\.)\s", ln)
            if not bullet:
                # A wrapped continuation, not the end of the list. Breaking
                # here counted every wrapping list as one item, which was
                # the whole of this class's false-positive rate.
                if items and ln[:1].isspace():
                    j += 1
                    continue
                break
            width = len(bullet.group(1))
            indent = width if indent is None else indent
            if width == indent:
                items += 1
            j += 1
        if items and items != claimed:
            add(n, "count",
                f"prose says {claimed}, the list beneath has {items}")


def check_version(doc, ctx, add):
    pins = ctx.get("pins")
    written = []
    for n, line in doc.prose_lines():
        for tok in _spans(line):
            m = re.match(r"^([A-Za-z][\w.-]+)\s*(==|>=)\s*([\w.]+)$", tok)
            if m:
                written.append((n, m))
    # Skipped only when the document pins something to compare; a project
    # with no requirements*.txt (npm, cargo) otherwise degraded every run.
    if written and not pins:
        ctx["note"](Unrun("version: no pinned manifest this check understands; "
                    "pin comparison skipped"))
        return
    for n, m in written:
        name, want = m.group(1).lower(), m.group(3)
        if name in pins and pins[name] != want:
            add(n, "version",
                f"{m.group(1)} written as {want}, manifest pins "
                f"{pins[name]}")


GATE_RUN_RE = re.compile(r"^\s*Gate-run:\s*(\S+)\s*$", re.MULTILINE)


def check_gate(doc, ctx, add):
    """A gated document's `Gate-run:` field names a run the index carries.

    The field is written by the run and read by nothing else. Without this
    a stale or invented id sits in a document's header indefinitely, and
    the one place a reader looks to see whether a document was ever gated
    is the one place nothing checks.
    """
    m = GATE_RUN_RE.search(doc.text)
    if not m:
        return                      # not yet gated; the commit hook decides that
    index = ctx["root"] / ctx["cfg"].get("gate_log", "docs/reviews/gate-log.md")
    if not index.is_file():
        ctx["note"](Unrun(f"gate: no trace index at {index}; Gate-run not resolved"))
        return
    run = m.group(1)
    row = re.compile(r"^\|?\s*`?" + re.escape(run) + r"`?\s*\|", re.MULTILINE)
    if not row.search(index.read_text(errors="replace")):
        add(1, "gate", f"Gate-run: {run} names no row in the trace index")


def check_deadnames(doc, ctx, add):
    """A retired name still cited in a document.

    Commit-time cannot reach this. A commit hook tests a name as it is
    written; these were written before the rename and are at rest in files
    nobody will touch again on their own. The defect is not names
    arriving, it is names sitting, and only a whole-tree sweep finds them.
    Measured on one project: nineteen citations across six documents, of
    which every checked class between them found two, and those by
    accident.

    The document that DOCUMENTS the rename must not fire. A line naming
    the successor beside the dead name is declaring the mapping, not using
    it -- which falls out of the same map rather than needing a second
    declaration.
    """
    own = ctx["cfg"].get("dead_names")
    if own is None:
        # Say so. A project carrying retired names and no map would
        # otherwise get a clean run and no note -- a check that reports
        # nothing having looked at nothing, which is the failure this
        # script exists to avoid. An EMPTY map is an answer ("this project
        # has retired nothing") and stays silent: a note printed on every
        # commit forever teaches a reader to skip the whole channel.
        ctx["note"](Unrun("deadnames: no dead_names map declared, so this "
                    "project's own retired names are unchecked (the global "
                    "skill renames still are). Declare the map, or declare "
                    'it empty -- `"dead_names": {}` says this project has '
                    "retired nothing, and stops this note"))
    # The global skill renames apply to what an agent reads as its
    # instructions; a project's map wins on a clash (CFG-0931). Not to
    # roadmaps, changelogs or specs: measured 2026-12-03 over four
    # projects, nearly every hit there was history ("passed /cold-eyes"),
    # and a check must not breach a project for its past.
    dead = dict(own or {})
    if _instructs_agent(doc, ctx):
        dead = {**global_dead_names(ctx["note"]), **dead}
    for n, line in doc.prose_lines():
        for old, new in dead.items():
            if not re.search(r"(?<![\w/-])" + re.escape(old) + r"(?![\w-])", line):
                continue
            if (new and new in line) or "retired" in line:
                continue          # this line declares the mapping
            live = f"the live name is {new}" if new else "retired outright"
            add(n, "deadnames", f"{old} was retired; {live}")


def _instructs_agent(doc, ctx):
    """CLAUDE.md, CLAUDE.local.md, or a file under the project's .claude/."""
    if doc.path.name in ("CLAUDE.md", "CLAUDE.local.md"):
        return True
    try:
        rel = doc.path.resolve().relative_to(ctx["root"])
    except ValueError:
        return False
    return rel.parts[0] == ".claude"


GLOBAL_TABLE = Path(__file__).resolve().parents[1] / "docs" / "claude-md-detail.md"
_global_dead = None


def global_dead_names(note):
    """The "Dead name | Successor" table: {old: successor, or "" if none}.

    A successor cell with no backticked name ("retired outright") maps to
    "". A missing table is noted, not fatal: the project's map still runs.
    """
    global _global_dead
    if _global_dead is not None:
        return _global_dead
    _global_dead = {}
    try:
        text = GLOBAL_TABLE.read_text(errors="replace")
    except OSError:
        note(Unrun(f"deadnames: {GLOBAL_TABLE} unreadable; global renames unchecked"))
        return _global_dead
    rows = re.search(r"^\| Dead name \| Successor \|\n\|[-| ]+\|\n((?:\|.*\n?)*)",
                     text, re.MULTILINE)
    if not rows:
        note(Unrun(f"deadnames: no 'Dead name | Successor' table in {GLOBAL_TABLE}; "
             "global renames unchecked"))
        return _global_dead
    for line in rows.group(1).splitlines():
        cells = line.strip().strip("|").split("|")
        if len(cells) < 2:
            continue
        succ = re.search(r"`([^`]+)`", cells[1])
        if "retired outright" in cells[1]:
            succ = None       # a name in its prose is not a successor
        for old in re.findall(r"`(/[^`]+)`", cells[0]):
            _global_dead[old] = succ.group(1) if succ else ""
    return _global_dead


# A code identifier looks like one: snake_case with an underscore, a call,
# or a qualified name. A bare lowercase word is a word.
CODEISH = re.compile(r"`([A-Za-z_][A-Za-z0-9_]*(?:\(\)|::[A-Za-z_][A-Za-z0-9_]*|_[A-Za-z0-9_]+))`")
# A path is what tells a reader where to look: a slash and an extension.
# A path locates code. Most carry an extension; a hook or a script does
# not, and requiring one reported a section citing three hook paths as
# citing none.
# The brace form is one path written for two files -- `src/query.{h,cpp}`.
# Measured out of sample: a section whose heading carried exactly that was
# reported as naming code with no path.
PATHISH = re.compile(
    r"`?[\w./-]+/[\w.-]+\.(?:[A-Za-z0-9]{1,5}|\{[\w.,]+\})`?"
    r"|`[\w./-]*(?:hooks|tools|scripts|bin)/[\w.-]+`"
    # A slashless name locates code too -- `models.py`, `models.py::Account`,
    # `d_main.c:1297`. Backticks separate it from a sentence ending in an
    # abbreviation. Measured on two held-out corpora: one cites code as bare
    # basenames throughout, and seven of twelve sampled hits there were
    # sections that named exactly where to look.
    r"|`[\w-]+\.[A-Za-z0-9]{1,5}(?:::\w+|:\d+(?:[-,]\d+)*)?`"
    # Inside a fenced block there are no backticks to mark a path, and a
    # comment naming the file is how a code sample says where it belongs.
    r"|(?m:^[ \t]*(?:#|//|--|;)[ \t]*[\w-]+\.[A-Za-z0-9]{1,5}[ \t]*$)"
    # Unbackticked, but only for an extension that is code. Measured on a
    # held-out corpus that cites this way throughout: seven hits went, five
    # of them rightly, and no prose word was ever read as a file. The two
    # true findings lost are lost identically to a BACKTICKED citation in
    # the same section, so this spreads an existing limit rather than
    # adding a new kind of miss.
    r"|(?<![\w/])[\w-]+\.(?:c|h|cpp|hpp|py|sh|rs|go|lua|js|ts"
    r"|comp|frag|vert|glsl|rgen|rchit|rmiss)(?![\w])")

# A loop log, a review record or a changelog inside a spec is a record. It
# makes no claim a reader would go to the code to check, and both held-out
# corpora reported one. The genre gate cannot see it: the section is a
# record living inside a document that is not.
RECORD_HEADING = re.compile(
    r"\b(cold[- ]eyes|loop log|review log|changelog|revision|history"
    r"|amendments?|provenance)\b", re.IGNORECASE)


def record_span(doc):
    """Line numbers inside a section that is a record.

    A cold-eyes log, a changelog or a revision history living inside a spec
    makes no claim a reader would check and is not edited for its prose.
    The genre gate cannot see it: the section is a record, the document is
    not. Reported on two held-out corpora, against two different checks.
    """
    out = set()
    for heading, start, end in doc.sections():
        if RECORD_HEADING.search(heading):
            out.update(range(start, end + 1))
    return out


def check_uncited(doc, ctx, add):
    """A section naming code and no place to find it.

    Measured over two real specs: four fifths of false-claim defects need
    a reader, and the reader's expensive half is LOCATING the claims
    rather than checking them. This does not decide whether a claim is
    true. It hands the reader the sections where a claim was made and
    nothing says where to look, which is the half a script can do.

    Conservative on purpose. It fires only on an identifier shaped like
    code -- a call, a qualified name, or snake_case -- and only where the
    whole section carries no path at all. A free wrong signal costs more
    than an absent check, and a noisy prototype of a neighbouring idea
    flagged eight false for four true.

    `uncited_exempt` in .claude/workflow.json names sections that are
    about the workflow's own vocabulary rather than a project's code.
    """
    exempt = {slug(s) for s in ctx["cfg"].get("uncited_exempt", [])}
    # Scoped to the section, and a document-wide test was tried and
    # withdrawn: on a held-out corpus every document carried a path
    # somewhere, so the check went silent and took its true findings with
    # it. A reader is in a section, and that is the unit.
    for heading, start, end in doc.sections():
        if slug(heading) in exempt or RECORD_HEADING.search(heading):
            continue
        body = "\n".join(doc.lines[start - 1:end])
        if PATHISH.search(body):
            continue
        named = sorted({m.group(1) for m in CODEISH.finditer(body)})
        if named:
            add(start, "uncited",
                "section {!r} names {} and no path; a reader must find the "
                "code before checking the claim".format(heading, ", ".join(f"`{n}`" for n in named[:4])
                   + (", ..." if len(named) > 4 else "")))


# Provenance OPENS a sentence: "Corrected 2026-08-14: ...". Prose that
# merely contains a date does not -- "the project measured on 2026-09-21"
# is a fact that makes a claim checkable, which is the opposite of the
# thing being removed. Measured: unanchored, this fired on exactly that
# sentence and on nothing true.
PROVENANCE = re.compile(
    r"(?:^\s*|(?<=\. )|(?<=\*\*)|(?<=\*)|(?<=\()|(?<=> )|(?<=- )|(?<=\u26a0 )"
    r"|(?<=#{2} )|(?<=#{3} )|(?<=\| )|(?<=— ))"
    r"(?:"
    r"(?i:Corrected|Added|Stated|Reported|Widened|Narrowed|Retired"
    r"|Ruled|Decided|Clarified|Rewritten|Removed|Renamed|Moved|Replaced"
    r"|Amended|Re-amended|Amendment|Superseded|Revised|Fixed|Extracted"
    r"|Currency note)\b"
    r"[^.]{0,40}?\b(\d{4}-\d{2}-\d{2})"
    r"|(\d{4}-\d{2}-\d{2})\b[^.]{0,12}?\b(?i:amendments?|revision|correction)\b"
    r")")


def check_history(doc, ctx, add):
    """A document carrying its own change history.

    A rule and the story of how it got that way have different readers.
    The story is paid for by everyone who loads the rule, on every turn,
    forever. Measured on this machine: across its reviewed documents,
    qualification and provenance rose with review count, and on the file
    every session loads it reached roughly a fifth of the bytes.

    So history goes to a reference beside the document, and the document
    keeps the rule. This fires on a gated genre only; a `record` IS
    history, and a file under references/ or history/ is where it belongs.
    """
    rel = str(ctx.get("rel") or doc.path)
    if "/references/" in rel or "/history/" in rel:
        return
    for n, line in doc.prose_lines():
        m = PROVENANCE.search(line)
        if m:
            add(n, "history",
                f"provenance in the document: {m.group(0)[:60]!r}. A rule and the story of how "
                "it got that way have different readers, and the story is "
                "re-read by everyone who loads the rule. Move it to this "
                "document's reference.")


# `universal` was retired after three held-out corpora. It asked what query
# would prove a claim like "every call site clamps this", and was wrong far
# more often than right on every corpus but the one it was written against.
#
# Not a pattern problem, which is why narrowing it made it worse: a spec
# describing code that exists is still mostly normative, and a requirement
# has no counterexample to search for. The remedy for a corpus this loose is
# the document convention. Do not rebuild this without one.
#
# Numbers: docs/reviews/v2-corpus-<project>-2026-09-24.md and
# v2-corpus-doom-2026-09-24.md.

# Measured across this machine's documents: the ones written to the
# short-prose rule sit at about 2% of sentences over forty words; the
# ones that were not are at ten to fourteen, with a ninety-eight word
# sentence among them. So forty is a bar the good documents already pass,
# not a style opinion.
# Measured on one project's documents, every finding above 40 read by hand:
# above 70 words, all five findings were worth acting on; between 55 and 69,
# at most one of six; from 41 to 54, none of sixty-one. At 40 the class was
# accurate and badly calibrated -- it identified the sentences correctly and
# almost none of them were worth a reader's time, which is how an advisory
# channel trains people to skip it.
LONG_SENTENCE = 70


def check_sentence(doc, ctx, add):
    """A sentence long enough to hide a defect.

    Saying the same thing in fewer words is the one repair that makes a
    document shorter, and length is the only part of it a script can see.
    A long sentence is more surface: more clauses to be wrong
    independently, and more room for two of them to disagree.

    It suggests. Nothing here refuses prose.
    """
    skip = record_span(doc)
    for n, sentence in doc.sentences():
        if n in skip:
            continue
        # A token with no word character is punctuation doing duty as a
        # word -- an em dash, a slash, an empty checkbox. Counting them
        # flagged a checklist item that was under the threshold.
        # Backticked spans do not count. A sentence is long only because
        # of a library list, a file list or a command as often as because
        # of its clauses, and those read fine -- the length is the content,
        # not the structure. Measured: several 47-54 word sentences in one
        # project were entirely this.
        words = sum(1 for w in _uncoded(sentence).split()
                    if re.search(r"\w", w))
        if words > LONG_SENTENCE:
            add(n, "sentence",
                f"{words} words in one sentence. Usually this is a LIST written "
                "as a sentence -- legs joined by semicolons, or an aside "
                "inside an aside. Split it into its parts rather than "
                "hunting for shorter words: each part can be wrong on its "
                "own, and only separately can each be checked.")


def check_purpose(doc, ctx, add):
    """The document says what it is for, in its header.

    The first question asked of any document is what it is for, and every
    other question reduces to whether the thing in front of you serves
    it. Undeclared, that question is answered from the reader's
    impression, and two readers form two different ones.

    Measured: six cold reads stopped at their first step on documents
    that declare no purpose. Four invented one and said so; the rest is
    what a reader does silently.
    """
    if doc.genre == "record":
        return          # a log's purpose is its own name
    head = "\n".join(doc.lines[:25])
    # Three forms: `Purpose: ...`, the skeleton's blockquote
    # `> **Purpose — so ...**` (CFG-0795), and a `## Purpose` or
    # spec-format's `## 1. Goal` heading (CFG-0888).
    if not re.search(r"^Purpose:\s*\S|^>[ \t]*\*\*Purpose\b\W*\w"
                     r"|^##[ \t]+(?:\d+\.[ \t]*)?(?:Purpose|Goal)\b",
                     head, re.MULTILINE):
        add(1, "purpose",
            "no Purpose: line (or `> **Purpose — ...**` blockquote). "
            "Every other question about this document "
            "reduces to whether it serves one, and undeclared it is "
            "answered from impression.")


def check_sections(doc, ctx, add):
    req = ctx["cfg"].get("required_sections", {}).get(doc.genre)
    # An empty list is an answer, "this genre requires none"; only an
    # absent key is a skip.
    if req is None:
        ctx["note"](Unrun(f"sections: no required_sections for genre "
                    f"{doc.genre!r} in .claude/workflow.json; skipped"))
        return
    have = {slug(h) for h in doc.headings()}
    for want in req:
        if slug(want) not in have:
            add(1, "sections", f"required section {want!r} absent")


CHECKS = {
    "structure": check_structure, "ids": check_ids, "link": check_link,
    "path": check_path, "symbol": check_symbol, "lineref": check_lineref,
    "quote": check_quote, "version": check_version, "gate": check_gate,
    "milestone": check_milestones, "sections": check_sections,
    "deadnames": check_deadnames,
    "count": check_count, "uncited": check_uncited,
    "history": check_history,
    "sentence": check_sentence, "purpose": check_purpose,
}


# ---------------------------------------------------------------- context

def git(*args, cwd=None):
    try:
        out = subprocess.run(("git",) + args, cwd=cwd, text=True,
                             capture_output=True, check=False)
    except FileNotFoundError:
        return None
    return out.stdout if out.returncode == 0 else None


def build_context(root, note):
    cfg = {}
    dev = root / ".claude" / "workflow.json"
    if dev.is_file():
        try:
            whole = json.loads(dev.read_text())
            cfg = dict(whole.get("check_doc", {}))
            cfg["gate_log"] = whole.get("gate_log", "docs/reviews/gate-log.md")
            cfg["not_documents"] = whole.get("not_documents", [])
            # No default. An ABSENT map and one declared empty mean
            # different things -- "nobody has answered this" against "this
            # project has retired nothing" -- and defaulting to {} made
            # them the same value, so the distinction added one commit
            # earlier silenced both. A project carrying retired names and
            # no map then got no warning at all, which is the silent skip
            # this whole checker exists against.
            cfg["dead_names"] = whole.get("dead_names")
            # Top level, not under check_doc: `version_files` is the
            # releases standard's key, and the roadmap standard defers to
            # it rather than deciding the same fact twice.
            cfg["version_files"] = whole.get("version_files", [])
        except json.JSONDecodeError:
            note(Unrun(f"config: {dev} is not valid JSON; project checks skipped"))
    else:
        note(Unrun("config: no .claude/workflow.json; "
             "required-section and ignore-path checks skipped"))

    ids, shipped = None, set()
    roadmap = root / (cfg.get("roadmap") or "ROADMAP.md")
    prefix = cfg.get("id_prefix")
    if roadmap.is_file() and prefix:
        pat, _ = id_patterns(prefix)
        # Closed phases move to docs/roadmap/, and their ids stay citable.
        body = "\n".join(
            p.read_text(errors="replace") for p in
            [roadmap, *sorted((root / "docs" / "roadmap").glob("*.md"))])
        ids = {m.group(1) for m in pat.finditer(body)}
        # An item is shipped when the line DEFINING it says so. A body
        # sentence mentioning an id is not that line: one roadmap's
        # "the other half is AIPR-0049" marked AIPR-0049 shipped, from a
        # sentence whose plain meaning was the opposite.
        done = re.compile(r"(\u2705|\[x\]|\bshipped\b)", re.IGNORECASE)
        _, definition = id_patterns(prefix, cfg.get("id_digits", 2))
        for line in body.splitlines():
            m = definition.match(line)
            if m and done.search(line):
                shipped.add(m.group(1))

    pins, saw_manifest = {}, False
    for req in sorted(root.glob("requirements*.txt")):
        saw_manifest = True
        for line in req.read_text().splitlines():
            m = re.match(r"^([A-Za-z][\w.-]+)\s*(?:==|>=|~=)\s*([\w.]+)",
                         line.strip())
            if m:
                pins[m.group(1).lower()] = m.group(2)

    cache = {}

    def slugs(path):
        if path not in cache:
            if path.suffix != ".md" or not path.is_file():
                cache[path] = None
            else:
                # Through the document's own reader, so a fenced
                # `#define` cannot enter the anchor set as a heading.
                other = Doc(path, path.read_text(errors="replace"), str(path))
                cache[path] = {slug(h) for h in other.headings()}
        return cache[path]

    by_name = {}
    listing = git("ls-files", cwd=root)
    for rel in (listing or "").split():
        by_name.setdefault(Path(rel).name, []).append(root / rel)

    if saw_manifest and not pins:
        note(Unrun("version: a manifest was read and pinned nothing this check "
             "understands; pin comparison skipped (the file is present)"))
    return {"root": root, "cfg": cfg, "ids": ids, "pins": pins,
            "shipped_ids": shipped, "slugs": slugs, "by_name": by_name,
            "roadmap_path": roadmap.resolve(), "note": note}


def staged_docs(root):
    # --no-renames: a moved document is an addition, so its links are checked.
    listing = git("diff", "--cached", "--name-only", "--no-renames",
                  "--diff-filter=ACM", cwd=root)
    if listing is None:
        print("check-doc: --staged needs git", file=sys.stderr)
        sys.exit(2)
    out = []
    for rel in listing.split():
        if not rel.endswith(".md"):
            continue
        blob = git("show", f":{rel}", cwd=root)     # the staged text, not the
        if blob is not None:                        # worktree text
            out.append((root / rel, blob, rel))
    return out


# ---------------------------------------------------------------- main

def tracked_docs(root):
    """Every markdown file git tracks under root, as staged_docs() returns."""
    out = git("ls-files", "-z", "--", "*.md", cwd=root)
    if out is None:
        print("check-doc: --all needs git", file=sys.stderr)
        sys.exit(2)
    targets = []
    for rel in filter(None, (out or "").split("\0")):
        p = root / rel
        if p.is_file():
            targets.append((p, p.read_text(errors="replace"), rel))
    return targets


def main(argv=None):
    ap = argparse.ArgumentParser(description="Check documents for absent tokens.")
    ap.add_argument("files", nargs="*", type=Path)
    ap.add_argument("--staged", action="store_true",
                    help="check the markdown files git has staged")
    ap.add_argument("--json", action="store_true",
                    help="print one JSON object on stdout instead of lines")
    ap.add_argument("--all", action="store_true",
                    help="check every markdown file git tracks")
    ap.add_argument("--report", type=Path,
                    help="write the whole report to this file; print a summary")
    args = ap.parse_args(argv)
    if bool(args.files) + args.staged + args.all != 1:
        ap.error("give file paths, --staged or --all, one of them")

    top = git("rev-parse", "--show-toplevel")
    root = Path(top.strip()) if top else Path.cwd()

    notes = []
    # Built on first use. Building one for the enclosing repository
    # up front emitted its notes even where every document resolved
    # to a nearer root, which read as a project that had declared
    # nothing when it had.
    contexts = {}

    if args.staged:
        targets = staged_docs(root)
    elif args.all:
        targets = tracked_docs(root)
    else:
        targets = []
        for p in args.files:
            if not p.is_file():
                print(f"check-doc: {p}: no such file", file=sys.stderr)
                sys.exit(2)
            targets.append((p, p.read_text(errors="replace"), str(p)))

    findings, vendored_skipped, excluded_skipped = [], [], []
    for path, text, display in targets:
        doc_root = project_root_for(path.resolve(), root)
        if doc_root not in contexts:
            # Built on first use. Building one for the enclosing
            # repository up front emitted its notes even when every
            # document resolved to a nearer root, which read as a project
            # that had declared nothing.
            contexts[doc_root] = build_context(doc_root, notes.append)
        ctx = contexts[doc_root]
        rel = str(path.resolve().relative_to(doc_root)) \
            if path.resolve().is_relative_to(doc_root) else display
        if excluded_by(rel, ctx["cfg"].get("not_documents")):
            # Say so. A clean report over an excluded file is a clean
            # report over nothing, and the two read alike -- which is the
            # defect this checker exists to prevent, arriving by its own
            # configuration. Measured: a run over three skill files
            # returned no findings, no notes and exit 0, having checked
            # none of them.
            excluded_skipped.append(rel)
            continue
        if is_vendored(rel, ctx["cfg"]):
            vendored_skipped.append(rel)
            continue

        doc = Doc(path, text, display)
        # The roadmap's genre is knowable without being declared, and on a
        # store-rendered roadmap it cannot be declared: a hand edit is
        # discarded by the next write. Left undeclared it drew the
        # no-genre set, which runs `quote` -- and a roadmap's body notes
        # are dated progress entries quoting a source as it was, so a
        # source corrected afterwards made a correct note report as wrong.
        # That is the frozen-record case `record` exists to exclude.
        if not doc.genre and is_the_roadmap(doc, ctx):
            doc.genre = "record"
        # A skills/_shared/ file states rules several skills follow, and
        # has nowhere conventional to declare a genre. Read it as a
        # standard so it gets the full pass (CFG-0691).
        if not doc.genre and "_shared" in doc.path.resolve().parts:
            doc.genre = "standard"
        # A file in docs/specs/ or docs/plans/ is a spec by where it lives.
        # Undeclared, it ran four checks only (CFG-0888). Inferred specs
        # skip purpose and uncited: on 39 such specs in two projects they
        # gave 127 warnings and about 3 true ones. A spec that declares
        # its genre still gets both.
        inferred_spec = False
        parts = doc.path.resolve().parts
        if not doc.genre and any(
                parts[i] == "docs" and parts[i + 1] in ("specs", "plans")
                for i in range(len(parts) - 2)):
            doc.genre = "spec"
            inferred_spec = True
        # A README is published prose by its name (CFG-0978). Undeclared,
        # it ran four checks only. Inferred READMEs keep quote and skip
        # purpose: on 28 project READMEs (2026-12-08) purpose fired on
        # every one; sentence found long sentences in four.
        inferred_readme = not doc.genre and \
            doc.path.name.lower() == "readme.md"
        if inferred_readme:
            doc.genre = "prose"
        wanted = GENRE_CHECKS.get(doc.genre) if doc.genre else NO_GENRE
        if inferred_readme:
            wanted = (wanted | {"quote"}) - {"purpose"}
            notes.append(f"{display}: read as prose by its name, "
                         "without purpose -- declare `Genre: prose` "
                         "to run it too")
        # An agent's instruction file (CLAUDE.md, .claude/rules/,
        # .claude/agents/, agent-notes.md) has
        # nowhere to declare a genre, and a stale path there sends every
        # session to the wrong file (CFG-0925; a project found one by hand).
        # Path runs there as advice only: on 90 such files (2026-11-26) one
        # hit in eight was stale; the rest named a file on purpose -- a
        # retired one, a "not at" one, a runtime marker, another tree's.
        # A project's agent-notes.md and an agent file are the same kind
        # (CFG-1005; a project found the gap).
        instructions = not doc.genre and (
            re.fullmatch(r"CLAUDE(\.local)?\.md", doc.path.name)
            or doc.path.name == "agent-notes.md"
            or any(parts[i] == ".claude" and parts[i + 1] in ("rules", "agents")
                   for i in range(len(parts) - 2)))
        if instructions:
            wanted = wanted | {"path"}
        # A CLAUDE.md is for its project's sessions, by its name, as a
        # log is a record by its name. The skeleton's has no Purpose line.
        if wanted is not None and re.fullmatch(r"CLAUDE(\.local)?\.md",
                                               doc.path.name):
            wanted = wanted - {"purpose"}
        if inferred_spec:
            wanted = wanted - {"purpose", "uncited"}
            notes.append(f"{display}: read as a spec by its folder, "
                         "without purpose and uncited -- declare "
                         "`Genre: spec` to run those too")
        if doc.genre and wanted is None:
            notes.append(Unrun(f"{display}: unknown genre {doc.genre!r}; "
                         "ran genre-agnostic checks only"))
            wanted = NO_GENRE
        if not doc.genre:
            missing = ", ".join(sorted(ALL - wanted))
            notes.append(Unrun(f"{display}: no Genre: line, so these did not "
                         f"run: {missing}"))

        def add(line, cls, msg, _d=display, _advise=instructions):
            if _advise and cls == "path":
                cls = "path-advice"
            findings.append((_d, line, cls, msg))

        why = unbuilt_work(doc, ctx)
        if why:
            wanted = wanted - {"path", "symbol"}
            fix = "" if "planned" in why else \
                "; if it describes the tree as built, add `Describes: current`"
            notes.append(Unrun(f"{display}: {why}, so path and symbol did not "
                         f"run -- they would assert the absence of the work{fix}"))

        for name in sorted(wanted):
            CHECKS[name](doc, ctx, add)

    # One line per file saying the same thing buries the findings beneath
    # it. When the reason is uniform, say it once.
    no_genre = [n for n in notes if "no Genre: line" in n]
    if len(no_genre) > 1:
        rest = [n for n in notes if n not in no_genre]
        missing = no_genre[0].split("did not run: ")[-1]
        notes = rest + [Unrun(f"{len(no_genre)} files carry no Genre: line, so "
                              f"these did not run on them: {missing}")]
    if excluded_skipped:
        shown = ", ".join(excluded_skipped[:3])
        more = ", ..." if len(excluded_skipped) > 3 else ""
        notes.append(Unrun(f"{len(excluded_skipped)} file(s) not checked: not_documents "
                     f"excludes them ({shown}{more}). Nothing was read, so a "
                     "clean report here is a report about nothing."))
    if vendored_skipped:
        notes.append(Unrun(f"{len(vendored_skipped)} vendored file(s) skipped "
                     "entirely; declare check_doc.vendored to change that"))

    # Read after the last note: the excluded and vendored ones count too.
    degraded = any(isinstance(n, Unrun) for n in notes)

    ordered = sorted(set(findings), key=lambda f: (f[0], f[1], f[2]))
    gating = [f for f in ordered if f[2] not in ADVISORY]
    advice = [f for f in ordered if f[2] in ADVISORY]
    code = 1 if gating else (3 if degraded else 0)

    def rows(fs):
        return [{"file": d, "line": ln, "class": c, "message": m}
                for d, ln, c, m in fs]

    if args.json:
        print(json.dumps({
            "exit": code,
            "degraded": degraded,
            "findings": rows(gating),
            "advisory": rows(advice),
            "notes": list(dict.fromkeys(notes)),
        }, indent=1))
        return code

    # The degraded signal goes to STDOUT, where the findings go. It used
    # to live only in the exit code, which findings then won -- so a run
    # with most checks skipped was indistinguishable from a full one.
    lines = ([f"{d}:{ln}: {c}: {m}" for d, ln, c, m in gating]
             + [f"{d}:{ln}: advisory: {c}: {m}" for d, ln, c, m in advice])
    notes = list(dict.fromkeys(notes))
    report = args.report
    if report is None and len(lines) + len(notes) > REPORT_LINES:
        common = git("rev-parse", "--path-format=absolute", "--git-common-dir", cwd=root)
        if common:
            report = Path(common.strip()) / "check-doc" / "report.txt"
    if degraded:
        print("degraded: some checks did not run; see the notes "
              + ("in the report" if report and len(notes) > SUMMARY_NOTES else "on stderr"))
    if report is None or len(notes) <= SUMMARY_NOTES:
        for n in notes:
            print(f"check-doc: {n}", file=sys.stderr)
    else:
        print(f"check-doc: {len(notes)} notes on what did not run; see the report", file=sys.stderr)
    if report is None:
        for ln in lines:
            print(ln)
        return code
    report.parent.mkdir(parents=True, exist_ok=True)
    head = ["degraded: some checks did not run"] if degraded else []
    head += [f"note: {n}" for n in notes]
    report.write_text("\n".join(head + lines) + "\n")
    print(summary(gating, advice, len(targets), report))
    return code


def summary(gating, advice, checked, report):
    """A few lines a reader can take in, in place of a long report."""
    files = len({f[0] for f in gating + advice})
    out = [f"{len(gating)} finding(s) and {len(advice)} advisory in {files} of {checked} file(s)"]
    for label, fs in (("findings", gating), ("advisory", advice)):
        by_class = Counter(f[2] for f in fs)
        if by_class:
            out.append(f"{label} by class: " + ", ".join(
                f"{c} {n}" for c, n in by_class.most_common()))
    by_file = Counter(f[0] for f in gating + advice)
    if by_file:
        out.append("most: " + ", ".join(f"{d} {n}" for d, n in by_file.most_common(SUMMARY_FILES)))
    out.append(f"full report: {report}")
    return "\n".join(out)


if __name__ == "__main__":
    sys.exit(main())
