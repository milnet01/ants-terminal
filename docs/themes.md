# Colour themes of your own

A theme is one small JSON file of colours. To add one someone gave you, choose
**View → Themes → Import Theme…**. Ants checks the file, says what it found, and
asks before adding it.

To write one, start from this example. Save it as a `.json` file and import it.

```json
{
  "name": "Harbour",
  "bg_primary": "#10202c",
  "bg_secondary": "#0c1922",
  "text_primary": "#e4eef4",
  "text_secondary": "#a3b7c4",
  "accent": "#4fb3d9",
  "border": "#24404f",
  "cursor": "#ffd166",
  "ansi": [
    "#1b2f3c", "#ff6b6b", "#7bd88f", "#ffd166",
    "#6cb6ff", "#d2a8ff", "#56d4dd", "#d5e3ea",
    "#6f8896", "#ff8f8f", "#a0e8af", "#ffe08a",
    "#96ccff", "#e2c5ff", "#8be4ea", "#ffffff"
  ]
}
```

| Part | What it colours |
|---|---|
| `name` | The entry in the Themes menu |
| `bg_primary`, `text_primary` | The terminal's background and text |
| `bg_secondary`, `text_secondary` | Bars and menus, and quieter text |
| `accent`, `border`, `cursor` | Highlights, lines, and the cursor |
| `ansi` | The 16 colours programs use in the terminal: black, red, green, yellow, blue, magenta, cyan, white, then the bright version of each |

You can leave a colour out. Ants then uses one of its own, or one made from the
others.

Your themes are kept in `~/.config/ants-terminal/themes/`. After changing a file
there, choose **View → Reload User Themes**. To remove a theme, delete its file and
reload.
