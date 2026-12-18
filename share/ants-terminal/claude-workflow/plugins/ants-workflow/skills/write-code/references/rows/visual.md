# write-code Phase 1 row: visual

Read this when the edit matches the trigger below. `SKILL.md` § Phase 1 indexes every row.

## The edit just…

changed something whose only effect is **visual** — a colour, a threshold, a shader constant, a layout metric, an easing curve

## Check

that it changed the pixels, and by how much. The compiler is not the gate here: a green build proves the constant parsed, not that it did anything

## Verb → fallback

Capture a frame. Capture the same build with the effect disabled, or the constant at its old value. **Report the difference as a number** (changed-pixel count, mean channel delta, a diff image). Two captures and a subtraction. **Capturing and subtracting is mechanical; reading the delta against what you intended is judgement with no determinate output** — a nonzero count proves something moved, not that what moved is what the constant was meant to move. Say what you read and concluded. Without the second there is no baseline, and "it looks right" is the whole evidence. **Capture in-engine; a screen grab is not a fallback.** Under Wayland the X11 tools fail silently or hang against a native client — measured 2026-07-31, `xdotool windowactivate --sync` hung three minutes on a GLFW window. And a full-screen grab captures the **user's desktop** — their private content — not your app. **On the web the in-engine path is the browser's own headless capture**: `google-chrome --headless --screenshot=new.png --window-size=W,H <url>`, then `compare -metric AE old.png new.png null:` prints the changed-pixel count. **No in-engine capture path, or no way to disable the effect? Report that the check did not run and why.** Building either is out of scope (§ Scope)

## Red flag

| Thought | Reality |
|---|---|
| "I tuned it and it built" | For a visual change the build proves the constant parsed. Two captures and a pixel delta, or it is untested. |
