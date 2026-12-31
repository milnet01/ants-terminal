# Feature: answer a permission question from the desktop notice

ANTS-8109. When Claude asks a permission in a tab the user is not looking at,
the notice of ANTS-5181 (`../claude_wait_alerts/spec.md`) shows what is asked,
with Allow, Deny and Open Tab.

The add-on hears the question while Claude Code shows it, and sends it to Ants
over Ants's private socket with a token made for it. Ants answers by adding a line
to the file the add-ons listen to: `answer <token> allow`, `deny` or `none`.
Nothing is typed into the terminal. It needs Ants's Claude Code hooks, and does
not work in a Flatpak Ants.

## Invariants

**INV-1 — an answer reaches only the question its button was shown for.** It
names that question's token, and so does the button. The first answer counts: a
press after the question was answered elsewhere does nothing. Once the tool has
run, the notice is withdrawn.
*Tests:* `AButtonAnswersItsOwnQuestion`, `AQuestionAnsweredOnTheScreenGoes`,
`test_permission.mjs`.

**INV-2 — Allow is offered only where the notice shows all that would run**: a
Bash command of one line and at most 160 characters, and its folder, both in
plain printable ASCII without repeated spaces, with nothing hidden as a secret,
and no other request, such as to leave the sandbox. Any other question offers
Deny and Open Tab. The add-on hides the project's secrets and cuts long values
before it sends a question.
*Tests:* `AllowOnlyWhereAllIsShown`, `test_permission.mjs`.

**INV-3 — every question Ants is sent gets an answer**, `none` when the tab
stops waiting, closes, or was not marked as waiting. Without one the add-on's
listener would run until the session ends. A question that did not reach Ants
starts no listener. An answer Ants cannot write is not taken as given: the
question stays open.
*Tests:* `AFailureIsNotTakenForAnAnswer`, `test_permission.mjs`, `AWaitThatEndsWithdrawsItsNotice`, `TheWindowEndsAQuestionNobodyWaitsOn`.

**INV-4 — the user's own hooks decide first, and a failure leaves the question
on the screen.** A question or a plan, whose answer is more than yes or no, is
not sent. *Test:* `test_permission.mjs`.

**INV-5 — Deny does what "No" on the screen does**: Claude stops and waits.
After Allow, the tab's next waiting question is shown a second later, so a
double click cannot answer it. After Deny it is not shown; the tab's own mark
says it waits.
*Tests:* `AButtonAnswersItsOwnQuestion`, `TheNextQuestionFollows`, `test_permission.mjs`.

**INV-6 — where the desktop shows no buttons or no text, the plain notice is
shown.** Text is escaped where the desktop reads markup. Where the desktop's
notice service starts again, its old notices are forgotten. The status bar says
so when a notice could not be shown.
*Tests:* `TheDesktopShowsTheButtons`, `WithoutButtonsNothingIsShown`.

## Not tested

That a click on Open Tab brings the window to the front, which the desktop decides.
