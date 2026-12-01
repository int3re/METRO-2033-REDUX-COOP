"""shared_open.py [--host-first] [--seconds N]

A cabinet one player opens is open for all, and everybody takes their own things out of it (the user, 2026-11-29:
"there must be a sync of opened boxes and cabinets, but the loot must repeat: the host and my friend both take the
rounds out of the opened cabinet").

On l00_intro the host gets through the opening alone, a second copy joins ~55 s later; the host opens the gate
(!usereal lever + wheel, held input). Then the FIRST player (the joined one; --host-first: the host) walks up to the
closed cabinet by the gate (metal_locker_0000), looks at it (the "looked at" trigger that lets it be used), presses X
(the game's own Use: the door opens) and then X again (takes everything). Later the SECOND player walks up and only
takes: X at what lies inside, no long look and no opening of their own.

Checks: both ended, no crash; the host turned the gate's wheel to its end (the setup: a wheel let go too early keeps
the host in its scene); the first player's X opened the cabinet ('fwd' on its PC, told to the others); the open
came to the second player's PC ("given here too") before they came; the first player took their things; the second
player took their own things too (5 of them, on their own PC).
"""
import re, sys, time
from lab import Copy, wait, require_memory

a = sys.argv[1:]
seconds = int(a[a.index("--seconds") + 1]) if "--seconds" in a else 225
host_first = "--host-first" in a
watch = " | +1: !watch 1A6 4DC bFF00" if "--watch" in a else ""  # who makes an item takeable (+1245)

require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
SPOT, ASIDE = "223.3 -13.9 -161.7", "219.5 -13.9 -158.0"
LOOT = r"ammo_5_45|medkit"


# The aims at the things inside: 4 s / 3 s. The script's pad brings the look down slowly; with 2.5 s a slow copy
# stopped 0.05 rad above the thing, its search found nothing and the X took nothing (2026-12-01, 3 runs of 9).
def opens(tag):  # look at the closed cabinet long enough (200 frames of a slow copy), X (open), X (take everything)
    return (" | +0.5: !move FFFF %s | +0.5: !pad 0 0 0 500 20000 0 | +1: !aim 1703 2500 0 100 | +9: !mark press %s | +0.05: !pad 4000 0 0 600"
            " | +4: !aim 2BD 4000 0 0 | +0.4: !mark take %s | +0.02: !usable 1703 | +0.03: !pad 4000 0 0 600 | +3: !aim 175 3000 0 0 | +0.2: !pad 4000 0 0 600"
            " | +3: !mark taken %s | +0.3: !move FFFF %s" % (SPOT, tag, tag, tag, ASIDE))


def takes(tag):  # only take: aim at what lies inside, X
    return (" | +0.5: !move FFFF %s | +0.5: !pad 0 0 0 500 20000 0 | +1: !aim 2BD 4000 0 0 | +0.4: !mark take %s | +0.02: !usable 1703 | +0.01: !motionof 1703 | +0.02: !pad 4000 0 0 600"
            " | +3: !aim 175 3000 0 0 | +0.2: !pad 4000 0 0 600 | +3: !mark taken %s | +0.3: !move FFFF %s" % (SPOT, tag, tag, ASIDE))


# The gate's wheel is held 20 s: on a lab copy it is done 9.6-14.9 s after the use (it starts 1.8-4.2 s after it and
# turns 7.9-11.9 s, slower when the PC is busy). With 9 s (before 2026-12-01) a slow run let go before the end: the
# wheel's scene stayed on, the host's view with it, and the host took nothing from the cabinet later (6 runs of 9).
gate = " | +1: !usereal FA03 | +7: !usereal 6E00 | +0.3: !holdact 35 20000 | +22: !mark gate"
h = ("0.3: >stop_video | +0.5: disconnect | +0.5: map 2033\\l00_intro | ?loader_finish: mapstate_running | +1: !takes 300" + watch +
     " | +12: !pad 4000 0 0 600 | ?pid== | +3: !mark joined" + gate + " | +1: !move FFFF %s" % ASIDE)
c = "0.3: >stop_video | 20: !finish | ?pid== | +1: !takes 300 | +2: !pad 4000 0 0 600 | +3: !mark joined | +27: !mark gate"
first, second = (host, client) if host_first else (client, host)
ftag, stag = ("host", "joined") if host_first else ("joined", "host")
if host_first:
    h += opens(ftag)
    c += " | +38: !mark wait" + takes(stag)
else:
    c += opens(ftag)
    h += " | +38: !mark wait" + takes(stag)
ph = host.start(seconds, h, extra="[net]\nmode = host")
time.sleep(55)  # the host gets through the level's opening alone
pc = client.start(seconds - 55, c, bind_port=1001, autostart=False, extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], seconds + 240)


def between(copy, first_mark, last_mark):
    lines, on = [], False
    for l in copy.log_lines():
        if first_mark in l:
            on = True
        if on:
            lines.append(l)
        if on and last_mark in l:
            break
    return lines


RX = re.compile(r"pressed Use|'player' takes|this player opens|given here too|'fwd'|CRASH")
for x, tag in ((first, ftag), (second, stag)):
    print("---- %s (%s)" % (tag, "opens" if x is first else "only takes"))
    for l in between(x, "mark press %s" % tag if x is first else "mark wait", "mark taken %s" % tag):
        if RX.search(l):
            print(l[1:13] + l[19:230])

took = lambda x, tag: len({m.group(1) for l in between(x, "mark take %s" % tag, "mark taken %s" % tag)
                           for m in [re.search(r"'player' takes \w+ '(%s)\w*'" % LOOT, l)] if m})
opened = any("this player opens 'metal_locker_0000'" in l for l in first.log_lines())
came = any("given here too" in l and "metal_locker_0000" in l for l in between(second, "mark joined", "mark take %s" % stag))
wheel = any("'fwd_end' of block" in l for l in between(host, "waits on 1: 6E00", "mark gate"))
checks = [("both games ended by themselves", codes == [0, 0], str(codes)),
          ("no crash", not any("CRASH " in l for x in (host, client) for l in x.log_lines()), ""),
          ("the host turned the gate's wheel to its end (the test's way to the cabinet)", wheel, ""),
          ("the %s's X opened the cabinet and the others were told" % ftag, opened, ""),
          ("the opening came to the %s's PC before they came" % stag, came, ""),
          ("the %s took their things" % ftag, took(first, ftag) > 0, "%d kinds" % took(first, ftag)),
          ("the %s took their own things from the opened cabinet" % stag, took(second, stag) > 0, "%d kinds" % took(second, stag))]
failed = 0
for n, (what, ok, detail) in enumerate(checks, 1):
    print("%2d  %-4s %s%s" % (n, "ok" if ok else "FAIL", what, ("   [" + detail + "]") if detail else ""))
    failed += not ok
print("RESULT: %s" % ("PASS (%d checks)" % len(checks) if not failed else "FAIL (%d of %d)" % (failed, len(checks))))
sys.exit(1 if failed else 0)
