"""cabinets.py [--seconds N] [--off]

The user's game of 2026-11-28 the real way, without the lab's shortcuts: on l00_intro the host gets through the
opening alone, a second copy joins ~55 s later; the host pulls the lever and turns the gate wheel the engine's way
(!usereal + the held input). Then the JOINED player walks up to the closed cabinet by the gate (metal_locker_0000),
looks at it for a while, presses X on the pad - the game's own search for the thing in front and its use, as the
friend's E - and then takes what lies inside with X; then the host does the same at that cabinet (the control).

What was wrong (0.4.7): a cabinet's use comes on when the player has looked at it for a while - a "looked at"
trigger the story switches on, put on the player's body; a joined game's story never switched them on, its player's
body had none, so its cabinets never came on and its Use found nothing. --off: the joined game with [net] use_look = 0
(as 0.4.7: its press must find nothing).

Checks: both ended, no crash; the joined PC put the host's "looked at" triggers on its player (--off: none); the joined
player's X found the cabinet (--off: nothing); the joined player took the cabinet's things with X (not with --off);
the host's X found the cabinet; the host took its things.
"""
import re, sys, time
from lab import Copy, wait, require_memory

a = sys.argv[1:]
seconds = int(a[a.index("--seconds") + 1]) if "--seconds" in a else 225
off = "--off" in a

require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
SPOT, ASIDE = "223.3 -13.9 -161.7", "219.5 -13.9 -158.0"
LOOT = r"ammo_5_45|medkit"


def press(tag):
    # (a quarter turn first: standing just with its back to the cabinet, the lab's aim at +-pi did not turn the body)
    return (" | +0.5: !move FFFF %s | +0.5: !pad 0 0 0 500 20000 0 | +1: !aim 1703 2500 0 100 | +9: !mark press %s | +0.05: !usable 1703 | +0.05: !pad 4000 0 0 600"
            " | +4: !aim 2BD 4000 0 0 | +0.4: !mark take %s | +0.05: !pad 4000 0 0 600 | +3: !aim 175 3000 0 0 | +0.2: !pad 4000 0 0 600"
            " | +3: !mark taken %s | +0.2: !inv FFFF | +0.3: !move FFFF %s" % (SPOT, tag, tag, tag, ASIDE))


# (the wheel held 20 s and the aims at the things 4 s / 3 s: as in shared_open.py - a slow copy needs them, 2026-12-01)
gate = " | +1: !usereal FA03 | +7: !usereal 6E00 | +0.3: !holdact 35 20000 | +22: !mark gate"
h = ("0.3: >stop_video | +0.5: disconnect | +0.5: map 2033\\l00_intro | ?loader_finish: mapstate_running | +1: !takes 300"
     " | +12: !pad 4000 0 0 600 | ?pid== | +3: !mark joined" + gate + " | +1: !move FFFF %s" % ASIDE + " | +36: !mark wait" + press("host"))
c = ("0.3: >stop_video | 20: !finish | ?pid== | +1: !takes 300 | +2: !pad 4000 0 0 600 | +3: !mark joined | +27: !mark gate"
     + press("joined"))
ph = host.start(seconds, h, extra="[net]\nmode = host")
time.sleep(55)  # the host gets through the level's opening alone
pc = client.start(seconds - 55, c, bind_port=1001, autostart=False,
                  extra="[net]\nmode = join\naddress = 127.0.0.1" + ("\nuse_look = 0" if off else ""))
codes = wait([ph, pc], seconds + 240)


def between(copy, first, last):
    lines, on = [], False
    for l in copy.log_lines():
        if first in l:
            on = True
        if on:
            lines.append(l)
        if on and last in l:
            break
    return lines


RX = re.compile(r"pressed Use|lab: usable metal_locker_0000|'player' takes|looked at|CRASH")
for x, tag in ((client, "joined"), (host, "host")):
    print("---- %s" % tag)
    for l in between(x, "mark press %s" % tag, "mark taken %s" % tag):
        if RX.search(l):
            print(l[1:13] + l[19:230])

found = lambda x, tag: any("pressed Use" in l and "the thing in front metal_locker_0000" in l
                           for l in between(x, "mark press %s" % tag, "mark take %s" % tag))
took = lambda x, tag: sum(bool(re.search(r"'player' takes .*'(%s)" % LOOT, l)) for l in between(x, "mark press %s" % tag, "mark taken %s" % tag))  # (0.4.9: at a cabinet another opened, the first X takes)
put = sum("put onto this player" in l for l in client.log_lines())
checks = [("both games ended by themselves", codes == [0, 0], str(codes)),
          ("no crash", not any("CRASH " in l for x in (host, client) for l in x.log_lines()), ""),
          (("the joined PC put no 'looked at' triggers on its player (use_look = 0)" if off else
            "the joined PC put the host's 'looked at' triggers on its player"), (put > 0) != off, "%d lines" % put),
          (("the joined player's X found nothing (use_look = 0, as 0.4.7)" if off else "the joined player's X found the cabinet"),
           found(client, "joined") != off, ""),
          ("the host's X found the cabinet", found(host, "host"), ""),
          ("the host took the cabinet's things with X", took(host, "host") > 0, "%d" % took(host, "host"))]
if not off:
    checks.insert(4, ("the joined player took the cabinet's things with X", took(client, "joined") > 0, "%d" % took(client, "joined")))
failed = 0
for n, (what, ok, detail) in enumerate(checks, 1):
    print("%2d  %-4s %s%s" % (n, "ok" if ok else "FAIL", what, ("   [" + detail + "]") if detail else ""))
    failed += not ok
print("RESULT: %s" % ("PASS (%d checks)" % len(checks) if not failed else "FAIL (%d of %d)" % (failed, len(checks))))
sys.exit(1 if failed else 0)
