# write-code Phase 1 row: version-pin

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

wrote a version pin, tag or release-download URL

## Check

that exact tag/URL **exists**, and is the **current** one

## Verb → fallback

`gh api repos/<o>/<r>/releases/latest --jq .tag_name` (**not** `/releases --jq '.[0]…'` — that is the newest by date, prereleases included) → `curl -fsS https://api.github.com/repos/<o>/<r>/releases/latest \| jq -r .tag_name` under `set -o pipefail` (without it a failed fetch prints an empty tag and exits 0), or `curl -fsI <url>`. **Three shapes, and the third is the one that looks fine**: a tag that never existed, a tag that is stale, and a project whose tagging scheme is not what you remember. `appimagetool` publishes a rolling `continuous`, so a recalled `1.9.0` is the wrong *kind* of identifier. **Naming the three shapes is calibration, not a check** — the command above settles all three, and the enumeration selects no extra step. `references/triggers.md` § Version pins

## Before the first edit

Read at Phase 0 when the task will write a pin, tag or release-download URL.

**Resolve every version pin, tag and release-download URL this edit will
write.** The cheapest check in the skill: `gh api
repos/<owner>/<repo>/releases/latest --jq .tag_name` answers it in one call,
`curl -sI` settles a URL. **Not `/releases --jq '.[0].tag_name'`,.** That list is ordered by publication date
and carries prereleases and drafts, so `.[0]` is whichever came out most
recently rather than the current release.  A wrong
pin does not fail at review, it fails in somebody else's CI, and a URL to the
wrong repo can succeed while fetching the wrong software. **Pins already in the
file are `check-dependencies`'s** — see § Scope, which owns the routing: an
ordinary `check-code` run does not answer the pin question at all.

## Red flag

| Thought | Reality |
|---|---|
| "I know that tag / version number" | The purest recall failure there is, and the cheapest to check. A tag that never existed and a tag that is merely stale feel identical from memory — and so does a repo whose scheme is not semver at all. |
