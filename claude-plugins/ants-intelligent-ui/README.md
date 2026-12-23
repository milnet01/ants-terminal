# Ants Intelligent UI

Draws Claude's answers as formatted pages in the terminal: headings, tables,
code, maths and live Typst drawings.

This is Ants Terminal's copy of
[Intelligent UI](https://github.com/razorback16/cc-intelligent-ui) by
razorback16. All the drawing is their work, under the MIT licence
(`LICENSE`). Ants adds one thing: in Ants Terminal, a resume prompt's block
gets a **Resume in new session** button. It opens a new Ants tab in the same
folder and starts Claude there with the block as its first message.

## Install

In Ants Terminal: **Settings → General → Draw Claude's answers as pages**.
That installs this copy and turns the original add-on off while it is on.
Turning it off reverses both.

From any terminal:

```
claude plugin marketplace add milnet01/ants-terminal --sparse .claude-plugin claude-plugins
claude plugin install ants-intelligent-ui@ants-terminal
```

Outside Ants Terminal the button does not show.

## More

- What changed from the original: [`UPSTREAM.md`](UPSTREAM.md).
- Licences of the bundled packages: [`THIRD-PARTY-NOTICES.md`](THIRD-PARTY-NOTICES.md).
- Using it (the `/iui` command and its settings): [`docs/usage.md`](docs/usage.md).
