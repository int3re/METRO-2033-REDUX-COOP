"""deskprobe.py "<x y z yaw pitch roll size line_up hint_down hint_size [lit]>" ...   (a probe, not a test)

The main menu's desk with the label as the game's own 3D text (desktext): one copy (test-m33c), mode auto. After
the desk's words are there a picture is taken (d0: the built-in place), then each argument is given to "!desk3d"
and a picture taken (d1, d2, ...). Pictures: re/shots/deskprobe, the log's "desktext:" lines are printed.
"""
import os, sys
os.environ["METRONET_AUTO"] = "1"
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lab import Copy, require_memory, shots, sheet, REPO  # noqa: E402

places = sys.argv[1:]
require_memory(1)
c = Copy("test-m33c")
script = "4: !finish | 8: !finish | ?loader_finish: mapstate_running | +1: !finish | ?menu_mode 1 | +3: !shot d0"
for n, p in enumerate(places, 1):
    script += " | +0.4: !desk3d %s | +1.6: !shot d%d" % (p, n)
code = c.run(75 + 2 * len(places), script, bind_port=1003, extra="[net]\nmode = auto")
lines = c.log_lines()
for l in lines:
    if "desktext:" in l or "netmenu: the label" in l or "CRASH" in l or "entity has been destroyed" in l:
        print("   " + l[l.find("]") + 2:][:330])
out = os.path.join(REPO, "re", "shots", "deskprobe")
files = shots(c, out)
if files:
    print("pictures: %s" % sheet(files, os.path.join(out, "sheet.png"), columns=3, width=480))
print("exit code %s" % code)
