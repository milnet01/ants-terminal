# Colour themes of your own

A theme is one small JSON file of colours.

## Make a theme

Start with a theme you like. Choose **View → Themes → Save Current Theme As…**
and give the copy a new file name. That name becomes its entry in the Themes
menu. Open the `.json` file in a text editor and change the colours you want.
Write each colour as `#` followed by six characters from 0–9 or A–F.

You can also copy this example into a `.json` file.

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

## Try and import it

Choose **View → Themes → Import Theme…** and pick the file. Ants checks that it
can read the file and that it is valid JSON and at most 1 MB. A name must fit
the menu, with at most 50 characters and no extra spaces or line breaks.
Ants reports missing or invalid colours, see-through text or other main
colours it makes solid, parts it ignores, and text that is hard to read.
It tells you how many terminal colours it can use and if the theme would
replace one you already have.

Turn on **Try It** to see the colours in this window. Turn it off or close the
report to end the preview. Choose **Add** or **Replace** to keep the theme. Leave
**Use it now** ticked to switch to it at once.

## Make text easy to read

Aim for a contrast ratio of at least 4.5:1 between text and its background.
Check the terminal's text, the text in bars and menus, and the colours that
programs print in the terminal. Ants warns when the main terminal text falls
below 3:1. It keeps the terminal colours you chose and adjusts some text in the
interface, such as muted text and text on highlights, to make it easier to read.

## Share or change it

Send someone the `.json` file. They can open it with **Import Theme…** and try
it before adding it.

Your themes are kept in `~/.config/ants-terminal/themes/`. After changing a file
there, choose **View → Reload User Themes**. To remove a theme, delete its file and
reload. Saving a copy directly in that folder reloads the menus for you.
