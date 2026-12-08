"""joinuse.py [--things "id id ..."] [--seconds N] [--show regex]

The joined player uses things the engine's way ("!usereal": the thing's use event, as the Use button sends it) -
by default the prologue's lever (switch_0003, FA03) and the cabinet metal_locker_0000 (1703) - while the host's
player stands aside. The user's game of 2026-11-28 on 0.4.6: the friend could not open the cabinets, and a use
pulled the other player's character to the thing too.

Checks:
  1  both games ended by themselves
  2  no crash
  3  the joined game fired each use itself (its own body) and told the host
  4  the host's player stayed where it stood (less than 0.5 m)
  5  the host hung no player's body on anything
"""
import os, re, sys
from lab import Copy, wait, wait_hosting, require_memory

a = sys.argv[1:]


def opt(name, default=None):
    if name in a:
        i = a.index(name)
        v = a[i + 1]
        del a[i:i + 2]
        return v
    return default


things = opt("--things", "FA03 1703").split()
seconds = int(opt("--seconds", "150"))
show = opt("--show")

require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
begin = r"0.3: >stop_video | +0.5: disconnect | +0.5: map 2033\l00_intro | ?loader_finish: mapstate_running | +12: !pad 4000 0 0 600"
ph = host.start(seconds, begin + " | ?pid== | +4: !move FFFF 213.5 -13.9 -157.6 | +2: !takes 80" + "".join(" | +1: !net" for _ in range(45)),
                extra="[net]\nmode = host")
late = wait_hosting(host, ph)
uses = "".join(" | +7: !usereal %s" % t for t in things)
pc = client.start(max(60, int(round(seconds - late))), "0.3: >stop_video | 8: !finish | ?pid== | +2: !pad 4000 0 0 600 | +4: !net" + uses
                  + "".join(" | +2: !net" for _ in range(8)), bind_port=1001, autostart=False, extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], seconds + 240)

STATE = re.compile(r"net \[lab\]: network game \d+, host \w+, local slot (-?\d+), players (\d+), level \w+, body ([0-9A-F]+) at \(([-\d.]+),([-\d.]+),([-\d.]+)\)")
places = []
moved = False
for l in host.log_lines():
    if "!move FFFF 213.5" in l or "lab: attaching and taking are logged" in l:
        places = []
    m = STATE.search(l)
    if m and m.group(1) == "0":
        places.append(tuple(float(x) for x in m.group(4, 5, 6)))
far = max((((p[0] - places[0][0]) ** 2 + (p[2] - places[0][2]) ** 2) ** 0.5 for p in places), default=-1.0)
has = lambda c, t: sum(t in l for l in c.log_lines())
hung = [l for l in host.log_lines() if re.search(r"lab: attach [0-9A-F]+ '(players_hands|players_knife|player_timer)", l)
        and not re.search(r" to [0-9A-F]+ '(player|players_hands_\d+)' ", l)]  # (back on a body, the timer on the hands: their places)
checks = [
    ("both games ended by themselves", codes == [0, 0], str(codes)),
    ("no crash", not any(has(c, "CRASH ") for c in (host, client)), ""),
    ("the joined game fired each use itself and told the host", has(client, "a thing was used here") >= len(things),
     "%d of %d" % (has(client, "a thing was used here"), len(things))),
    ("the host's player stayed where it stood", len(places) >= 10 and 0 <= far < 0.5, "%d places, farthest %.2f m" % (len(places), far)),
    ("the host hung no player's body on anything", not hung, "; ".join(h[1:13] + h[19:160] for h in hung[:3])),
]
failed = 0
for n, (what, ok, detail) in enumerate(checks, 1):
    print("%2d  %-4s %s%s" % (n, "ok" if ok else "FAIL", what, ("   [" + detail + "]") if detail else ""))
    failed += not ok
rx = re.compile(show or r"drive:|used a thing|thing was used|fired here for body|engine's way|civil|CRASH|scene block|hang a player|story goes on|motions?:")
for c in (host, client):
    print("---- %s" % c.name)
    for l in [l for l in c.log_lines() if rx.search(l)][-40:]:
        print(l[1:13] + l[19:300])
print("RESULT: %s" % ("PASS (%d checks)" % len(checks) if not failed else "FAIL (%d of %d)" % (failed, len(checks))))
sys.exit(1 if failed else 0)
