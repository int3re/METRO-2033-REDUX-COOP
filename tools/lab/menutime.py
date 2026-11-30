"""menutime.py [--seconds N]

The game's start as a player sees it (the user, 2026-11-30: "the label СЕТЕВАЯ ИГРА must come only when the other
buttons - НОВАЯ ИГРА, ПРОДОЛЖИТЬ... - are shown; now it stands there from the start, while the camera flies; and can
the launcher skip the needless intro videos?"). One copy (test-m33c), mode auto, the mod's own skip of the videos
before the menu ([lab] intro = 1; no stop_video of the lab's script); the menu's "press any key" is let in.

Checks: the game ended by itself, no crash; the video before the menu ('2033\\legal') was stopped by the mod at once
(within 3 s); the menu's level ran; the game said "menu_mode 1" (the flight over the desk is over); the label came
only after that (and it came). Pictures: re/shots/menutime (the flight, then the desk with its words and the label).
"""
import os, re, sys
os.environ["METRONET_AUTO"] = "1"
os.environ["METRONET_LAB"] = "intro = 1"  # (a line of [lab]: the mod's own skip of the video runs in the lab too)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from lab import Copy, require_memory, shots, sheet, REPO  # noqa: E402

a = sys.argv[1:]
seconds = int(a[a.index("--seconds") + 1]) if "--seconds" in a else 80
require_memory(1)
c = Copy("test-m33c")
script = ("4: !finish | 8: !finish | ?loader_finish: mapstate_running | +1: !finish | +2: !shot m02 | +6: !shot m08 | +7: !shot m15"
          " | +8: !shot m23 | +8: !shot m31 | +8: !shot m39")
code = c.run(seconds, script, bind_port=1003, extra="[net]\nmode = auto")
lines = c.log_lines()


def t(line):
    m = re.match(r"\[(\d+):(\d+):(\d+)\.(\d+)\]", line)
    return int(m.group(1)) * 3600 + int(m.group(2)) * 60 + int(m.group(3)) + int(m.group(4)) / 1000.0 if m else None


def first(text):
    return next((t(l) for l in lines if text in l), None)


video = first("playing video:")
stopped = first("video: a video before the main menu: stopped")
running = first("loader_finish: mapstate_running")
mode = first("menu_mode 1")
label = first("netmenu: the label is shown")
for name, at in (("video", video), ("stopped", stopped), ("menu level runs", running), ("menu_mode 1", mode), ("label", label)):
    print("  %-16s %s" % (name, "-" if at is None else "+%.1f s" % (at - (video or at))))
files = shots(c, os.path.join(REPO, "re", "shots", "menutime"))
if files:
    print("pictures: %s" % sheet(files, os.path.join(REPO, "re", "shots", "menutime", "sheet.png"), columns=3, width=320))
checks = [("the game ended by itself", code == 0, str(code)),
          ("no crash", not any("CRASH " in l for l in lines), ""),
          ("the video before the menu was stopped by the mod at once", video is not None and stopped is not None and stopped - video < 3, ""),
          ("the menu's level ran", running is not None, ""),
          ("the game said menu_mode 1 (the flight is over)", mode is not None, ""),
          ("the label came, and only after menu_mode 1", label is not None and mode is not None and label >= mode,
           "%.1f s after" % (label - mode) if label and mode else "")]
failed = 0
for n, (what, ok, detail) in enumerate(checks, 1):
    print("%2d  %-4s %s%s" % (n, "ok" if ok else "FAIL", what, ("   [" + detail + "]") if detail else ""))
    failed += not ok
print("RESULT: %s" % ("PASS (%d checks)" % len(checks) if not failed else "FAIL (%d of %d)" % (failed, len(checks))))
sys.exit(1 if failed else 0)
