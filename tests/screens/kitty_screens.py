"""kitty's screens for a recorded stream, one per line of `cuts`.

Run inside kitty's own Python (compare.py does): kitty +runpy <this file>, with
the recording's folder, rows and columns in SCREENS_DIR, SCREENS_ROWS and
SCREENS_COLS. Uses kitty's real parser and screen, with no window or display.
Writes kitty-N.txt beside the recording, in screen_recorder's format.
"""
import os

from kitty import fast_data_types
from kitty.fast_data_types import Screen, set_options
from kitty.options.types import defaults


class Callbacks:
    """kitty tells its window about titles, bells and replies. Nobody listens."""

    def __getattr__(self, name):
        return lambda *args, **kwargs: None


def feed(screen, data):
    if hasattr(fast_data_types, "parse_bytes"):   # kitty before 0.33
        fast_data_types.parse_bytes(screen, data)
        return
    view = memoryview(data)
    while view:
        room = screen.test_create_write_buffer()
        taken = screen.test_commit_write_buffer(view, room)
        view = view[taken:]
        screen.test_parse_written_data()


folder = os.environ["SCREENS_DIR"]
rows, cols = int(os.environ["SCREENS_ROWS"]), int(os.environ["SCREENS_COLS"])
set_options(defaults)
screen = Screen(Callbacks(), rows, cols, 0, 10, 20)
with open(os.path.join(folder, "stream"), "rb") as f:
    stream = f.read()
with open(os.path.join(folder, "cuts"), encoding="ascii") as f:
    cuts = [int(line) for line in f]
done = 0
for n, cut in enumerate(cuts):
    feed(screen, stream[done:cut])
    done = cut
    text = "".join(str(screen.line(r)).rstrip() + "\n" for r in range(rows))
    with open(os.path.join(folder, f"kitty-{n}.txt"), "w", encoding="utf-8") as out:
        out.write(f"{text}cursor {screen.cursor.y} {min(screen.cursor.x, cols - 1)}\n")
