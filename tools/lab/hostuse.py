"""hostuse.py [--level level] [--first id] [--target id] [--hold ms] [--seconds N] [--show regex] [--shots name] [--real]

--real: the host uses the things the engine's way ("!usereal": the thing's "used by" world event, which the Use
button makes and the engine carries to every PC - not the lab's "!useid", which fires the use blocks directly and
never showed the bug), and the joined player stands beside the lever, as the friend did.

The host's player uses things with a scene - the prologue's lever (switch_0003, entity FA03) and then the gate wheel
(gate_wheel_0004, 6E00), held for a while - as in the user's game of 2026-11-28 on 0.4.6: the friend's character was
pulled to the lever and the wheel too, got the wheel's animation, the wheel vanished on his PC and he could do
nothing but leave. The joined copy stands where it came in and writes where its body is once a second.

Checks:
  1  both games ended by themselves
  2  no crash
  3  the host used both things (the others told)
  4  the joined player's body stayed where it stood (less than 0.5 m) all the time
  5  the joined game hung no player's body on anything
"""
import os, re, sys
from lab import Copy, wait, wait_hosting, require_memory, REPO, shots, sheet

a = sys.argv[1:]


def opt(name, default=None):
    if name in a:
        i = a.index(name)
        v = a[i + 1]
        del a[i:i + 2]
        return v
    return default


level = opt("--level", r"2033\l00_intro")
first = opt("--first", "FA03")
target = opt("--target", "6E00")
hold = int(opt("--hold", "9000"))
seconds = int(opt("--seconds", "130"))
show = opt("--show")
shot_name = opt("--shots")
real = "--real" in a

require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
begin = r"0.3: >stop_video | +0.5: disconnect | +0.5: map %s" % level
uses = " | +8: !useid %s | +7: !useid %s | +0.3: !holdact 35 %d" % (first, target, hold) if first != "-" else \
    " | +8: !useid %s | +0.3: !holdact 35 %d" % (target, hold)
if real:  # the engine's own use (its world event, as Use sends it); the wheel is then held with the input action
    uses = " | +8: !usereal %s | +7: !usereal %s | +0.3: !holdact 35 %d" % (first, target, hold)
if real:  # (the level's opening waits for the player to pick the gear up: until then the controls are the scene's)
    begin += " | ?loader_finish: mapstate_running | +12: !pad 4000 0 0 600"
ph = host.start(seconds, begin + " | ?pid== | +0.5: !net" + uses + "".join(" | +2: !net" for _ in range(15)), extra="[net]\nmode = host")
late = wait_hosting(host, ph)
look = "".join(" | +1: !net" + ((" | +0.05: !shot j%02d" % i) if shot_name and i % 3 == 0 else "") for i in range(45))
beside = " | +2: !pad 4000 0 0 600 | +3: !move FFFF 213.5 -13.9 -157.6" if real else ""
pc = client.start(max(60, int(round(seconds - late))), "0.3: >stop_video | 8: !finish | ?pid== | +4: !takes 80" + beside + look,
                  bind_port=1001, autostart=False, extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], seconds + 240)
if shot_name:
    files = shots(client, os.path.join(REPO, "re", "shots", shot_name))
    if files:
        print("pictures: %s" % sheet(files, os.path.join(REPO, "re", "shots", shot_name, "sheet.png"), columns=5, width=320))

STATE = re.compile(r"net \[lab\]: network game \d+, host \w+, local slot (-?\d+), players (\d+), level \w+, body ([0-9A-F]+) at \(([-\d.]+),([-\d.]+),([-\d.]+)\)")
places = []  # (all after the lab put the joined body beside the lever: its polls come after that step)
for l in client.log_lines():
    m = STATE.search(l)
    if m and m.group(1) == "1" and m.group(3) not in ("0", "FFFF"):
        places.append((l[1:13], tuple(float(x) for x in m.group(4, 5, 6))))
far = 0.0
for _, p in places:
    d = ((p[0] - places[0][1][0]) ** 2 + (p[2] - places[0][1][2]) ** 2) ** 0.5
    far = max(far, d)
has = lambda c, t: sum(t in l for l in c.log_lines())
in_session_lines = []  # (until the session is over: the main menu's own level, loaded after it, hangs its things too)
for l in client.log_lines():
    if "the session is over" in l:
        break
    in_session_lines.append(l)
# (a player's part hung back on a player's body - its own place - is no hanging; 0.5.6: the engine gives the hands back to
# the body after the guard kept them from another player's lever)
hung = [l for l in in_session_lines if re.search(r"lab: attach [0-9A-F]+ '[^']*' flags [0-9A-F]+ to", l) and ("player" in l.split(" to ")[0] or "'" not in l)
        and not re.search(r" to [0-9A-F]+ 'player' ", l)]
checks = [
    ("both games ended by themselves", codes == [0, 0], str(codes)),
    ("no crash", not any(has(c, "CRASH ") for c in (host, client)), ""),
    ("the host used both things (the others told)", has(host, "a thing was used here") >= (2 if first != "-" else 1), ""),
    ("the joined player's body stayed where it stood", len(places) >= 10 and far < 0.5, "%d places, farthest %.2f m" % (len(places), far)),
    ("the joined game hung no player's body on anything", not hung, "; ".join(h[1:13] + h[19:200] for h in hung[:4])),
]
failed = 0
for n, (what, ok, detail) in enumerate(checks, 1):
    print("%2d  %-4s %s%s" % (n, "ok" if ok else "FAIL", what, ("   [" + detail + "]") if detail else ""))
    failed += not ok
print("joiner places: " + ", ".join("%s (%.1f,%.1f,%.1f)" % (t, p[0], p[1], p[2]) for t, p in places[::3]))
rx = re.compile(show or r"drive:|used a thing|civil|lab: attach|CRASH|stack:|scene block|hang a player|story goes on")
for c in (host, client):
    print("---- %s" % c.name)
    for l in [l for l in c.log_lines() if rx.search(l)][-50:]:
        print(l[1:13] + l[19:300])
print("RESULT: %s" % ("PASS (%d checks)" % len(checks) if not failed else "FAIL (%d of %d)" % (failed, len(checks))))
sys.exit(1 if failed else 0)
