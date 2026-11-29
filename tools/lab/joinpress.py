"""joinpress.py [--seconds N]

The joined player's Use BUTTON (pad X, the game's own way: the search for the thing in front, then its use), in
front of the cabinet by the gate of l00_intro - the user's game of 2026-11-28: the host's E opened cabinets and took
the rounds, the friend's did nothing. loot.py had to let its joined copy send its takes itself ("Use finds no
target there"); the host's copy, as far from the front as the joiner's, takes with the pad.

The host gets through the level's opening alone, a second copy joins ~55 s later. The host stands at the cabinet,
opens it, aims at what lies inside and presses X (the control) and steps aside; then the joined player does the
same on that very spot (0.9 m further back the cabinet is out of reach: loot.py's joiner stood there).

Prints both PCs' lines about the presses ("drive: this player pressed Use ...": the search for the thing in front
on / OFF, the thing in front, which body the game's input acts for) and the "no search" byte (+4945) of each body.
Checks: both ended, no crash; the host's press found a thing; the joined player's press found a thing.
--watch: both PCs log who sets the cabinet's "useful" mark (+268 bit 0x100).
--off: the joined game with [net] use_look = 0 (as 0.4.7: its press finds nothing - the check is turned round).

A probe (the lab's !usename opens the cabinet, skipping the look that switches its use on): the real way is
cabinets.py. What was found (2026-11-29): the joined PC's cabinet is never "useful" (+268 0x100) - its use blocks stay
off, because the "looked at" trigger that switches them on never sat on the joined player's body (see drive.cpp,
use_look). (A first guess, the "+4008 waits for a call that never comes", was wrong: the mark stood at 0.)
"""
import re, sys, time
from lab import Copy, wait, require_memory

a = sys.argv[1:]
seconds = int(a[a.index("--seconds") + 1]) if "--seconds" in a else 190
off = "--off" in a
watch = " | +0.5: !watch 1703 10C b100" if "--watch" in a else ""  # who sets the cabinet's "useful" mark

require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")


def take(z, away=""):
    return (" | +0.5: !move FFFF 223.3 -13.9 %s | +3: !usename metal_locker_0000 1 | +1: !usename metal_locker_0000 0"
            " | +3.5: !aim 2BD 2500 0 0 | +0.4: !mark press | +0.05: !usable 1703 | +0.05: !pad 4000 0 0 600"
            " | +3.5: !aim 175 2000 0 0 | +0.2: !mark press | +0.2: !pad 4000 0 0 600 | +3: !mark pressed"
            " | +0.2: !inv FFFF | +0.2: !look FFFF 1350 1%s" % (z, away))


h = ("0.3: >stop_video | +0.5: disconnect | +0.5: map 2033\\l00_intro | ?loader_finish: mapstate_running | +1: !takes 300" + watch +
     " | +12: !pad 4000 0 0 600 | ?pid== | +3: !mark joined | +2: !mark first"
     + take("-161.7", " | +0.3: !move FFFF 219.5 -13.9 -158.0"))
c = ("0.3: >stop_video | 20: !finish | ?pid== | +1: !takes 300" + watch + " | +2: !pad 4000 0 0 600 | +3: !mark joined"
     " | +2: !mark wait | +22: !mark second" + take("-161.7"))
ph = host.start(seconds, h, extra="[net]\nmode = host")
time.sleep(55)  # the host gets through the level's opening alone
pc = client.start(seconds - 55, c, bind_port=1001, autostart=False,
                  extra="[net]\nmode = join\naddress = 127.0.0.1" + ("\nuse_look = 0" if off else ""))
codes = wait([ph, pc], seconds + 240)

RX = re.compile(r"lab: watch|lab: usable|drive: this player|drive: the game's call|lab: player use|lab: mark (press|pressed|first|second)|"
                r"CRASH|the game read the script's pad")
found = {}
for x in (host, client):
    print("---- %s" % x.name)
    lines = x.log_lines()
    for l in lines:
        if RX.search(l):
            print(l[1:13] + l[19:250])
    found[x.name] = [l for l in lines if "pressed Use" in l and "the thing in front none" not in l]

checks = [("both games ended by themselves", codes == [0, 0], str(codes)),
          ("no crash", not any("CRASH " in l for x in (host, client) for l in x.log_lines()), ""),
          ("the host's press found a thing in front (the control)", bool(found[host.name]), ""),
          (("the joined player's press found nothing (use_look = 0, as 0.4.7)" if off else
            "the joined player's press found a thing in front"), bool(found[client.name]) != off, "")]
failed = 0
for n, (what, ok, detail) in enumerate(checks, 1):
    print("%2d  %-4s %s%s" % (n, "ok" if ok else "FAIL", what, ("   [" + detail + "]") if detail else ""))
    failed += not ok
print("RESULT: %s" % ("PASS (%d checks)" % len(checks) if not failed else "FAIL (%d of %d)" % (failed, len(checks))))
sys.exit(1 if failed else 0)
