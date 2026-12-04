"""scenehands.py [--seconds N]

The host's scene and the joined player's hands (README's known flaw: "in the host's scenes - the talk on the handcar -
the second player holds the weapon"). l03_chase from its start: the talk on the handcar keeps the host's hands away;
a second copy joins while it goes on. Pictures of both views at 6, 16 and 30 s after the joiner's body arrived
(re/shots/scenehands); both PCs list the first-person hands they have ("!hands 4": id, on whom, the eyes' link).

Checks: both ended, no crash; the host's own hands were away in the scene (its eyes' link EMPTY); the joined PC put
its own player's hands away for the host's scene ("the own hands are put away for the host's scene").
"""
import os, re, sys
from lab import Copy, wait, require_memory, shots, sheet, REPO

a = sys.argv[1:]
seconds = int(a[a.index("--seconds") + 1]) if "--seconds" in a else 125
# --long: the ride goes on to the vision and the fight (the hands come back): pictures and the hands' state every
# 30 s, the joined player looking at the host's figure each time
longer = "--long" in a
# --hud: in the talk and the vision (the 1st and the 5th long picture) the own body's first-person models are
# released, with a picture after it
hud = "--hud" in a
if longer and "--seconds" not in a:
    seconds = 330
os.environ["METRONET_NET"] = (os.environ.get("METRONET_NET", "") + ";ride = 1").strip(";")

require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
# (the joined side also turns its view between two pictures: what stays in its place on the screen is its own
# first-person weapon, what moves is a thing of the world)
steps = lambda s: (  # (F107 / 1105: the host's and the joiner's bodies in this level)
    " | +2: !hands 4 | +4: !shot %s06 | +10: !shot %s16 | +0.1: !hud 0 | +0.2: !hands 4 | +0.2: !inv FFFF | +0.5: !pad 0 0 0 700 22000 0"
                   " | +1.2: !shot %s18turned | +1: !hidekids F107 | +1.5: !shot %s21nohost | +0.5: !hidekids 1105 | +1.5: !shot %s23noown | +6: !shot %s30"
                   " | +0.2: !hands 4" % (s, s, s, s, s, s)) + (
    "".join(" | +%d: !hands 4 | +0.2: !wwhere | +0.1: !hud 0 | +0.3: !shot %sL%d%s%s" % (28, s, i, "" if s == "h" else " | +0.2: !aim F107 1500 | +1.8: !shot cH%d%s" % (
                i, " | +0.2: !snap F107" if i == 3 else " | +0.2: !diff F107" if i in (4, 5) else ""),
                " | +0.2: !hud 4 | +1: !shot %sF%d | +0.2: !hud 0" % (s, i)
                if hud and i in (1, 5) else "")
            for i in range(1, 9)) if longer else "")
ph = host.start(seconds, r"0.3: >stop_video | +0.5: disconnect | +0.5: map 2033\l03_chase | ?pid== " + steps("h"), extra="[net]\nmode = host")
pc = client.start(seconds, "0.3: >stop_video | 20: !finish | ?pid== " + steps("c"), bind_port=1001, autostart=False, after=(host, ph),
                  extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], seconds + 240)
out_dir = os.path.join(REPO, "re", "shots", "scenehands")
for c, side in ((host, "host"), (client, "client")):
    files = shots(c, out_dir, 1.0, 0.6)
    if files:
        print("%s: %s" % (side, sheet(files, os.path.join(out_dir, "sheet_%s.png" % side), columns=3, width=440)))
RX = re.compile(r"lab: hands |the own hands|the host's hands|hands of another|scene hands|CRASH")
for x in (host, client):
    print("---- %s" % x.name)
    seen = set()
    for l in x.log_lines():
        if RX.search(l) and l[19:] not in seen:
            seen.add(l[19:])
            print(l[1:13] + l[19:210])
has = lambda c, t: any(t in l for l in c.log_lines())
checks = [("both games ended by themselves", codes == [0, 0], str(codes)),
          ("no crash", not any("CRASH " in l for x in (host, client) for l in x.log_lines()), ""),
          ("the host's own hands were away in the scene", any("(this PC's body), eyes' link EMPTY" in l for l in host.log_lines()), ""),
          ("the joined player's new body was put into the host's civil mode", has(client, "this player's new body is put into it too"), "")]
# no weapon of the joined player's own body stays "in the hands" beside the one its inventory holds (0.5.3: it was
# drawn where no hands held it), and in civil mode none shows a first-person model
dumps = {}  # the time of a "!hud 0" listing: [civil mode, own weapons with a first-person model]
for l in client.log_lines():
    if "lab: hud: player 1 body" not in l:
        continue
    d = dumps.setdefault(l[1:13], [False, 0])
    if "its inventory's item in the hands" in l:
        d[0] = "(civil mode)" in l
    elif "(this PC's)" in l and " chud 0000000000000000" not in l:
        d[1] += 1
bad = ["%s: %d%s" % (t, n, " in civil mode" if civil else "") for t, (civil, n) in sorted(dumps.items()) if n > (0 if civil else 1)]
checks.append(("the joined player's own weapons: a first-person model only on the one in the hands, none in civil mode",
               bool(dumps) and not bad, ("; ".join(bad) if bad else "%d listings" % len(dumps)) if dumps else "no listing"))
if longer:
    # after the vision the host's script ends its civil mode; the joined player's must end too (0.5.3: it stayed on,
    # the joined player fought with its weapon away)
    last = [l for l in client.log_lines() if "mode: lab: civil requests" in l and "in the hands FFFF '-'" not in l]
    checks.append(("the joined player is out of civil mode at the end (the fight after the vision)",
                   bool(last) and "civil requests 0," in last[-1], last[-1][14:80] if last else "no standing lines"))
failed = 0
for n, (what, ok, detail) in enumerate(checks, 1):
    print("%2d  %-4s %s%s" % (n, "ok" if ok else "FAIL", what, ("   [" + detail + "]") if detail else ""))
    failed += not ok
print("RESULT: %s" % ("PASS (%d checks)" % len(checks) if not failed else "FAIL (%d of %d)" % (failed, len(checks))))
sys.exit(1 if failed else 0)
