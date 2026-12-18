# write-test — the Route 1 stand-in

Read at `SKILL.md` Step 3, Route 1, where the code under test does not exist yet.

**Landing that interface is `write-code`'s job, not this skill's.**
Until it lands, build a stand-in in a copy of whatever the build reads, never
the live one; where the build reads source through install symlinks, that is
more than the tree:
declare the interface with a body returning a value the contract forbids. The
test then builds and fails on its assertion. Name the stand-in in Step 5.
**A stand-in imports every name the test patches on it.** A test patching
`mod.shutil.which` fails on a missing `shutil` attribute otherwise, and that
failure is not red. **A test guarding a property the old code already had
cannot go red on a stand-in** that reproduces the old behaviour. Prove it
with Step 4's mutation on the new code instead, and say so in Step 5.
**Where a stand-in is unsafe — the test drives a live tool, say — the red run
proves only that the code is absent.** It says nothing about whether the
assertion would catch wrong behaviour; Step 5 says so. **Where the code sits behind a validator that knows its vocabulary** —
a name list, a schema enum — register the new name first, as a stub, or the
red run proves the validator refused it, not that the feature is missing.
