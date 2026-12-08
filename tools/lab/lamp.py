"""lamp.py [--who joiner | host] [--thing FA03] [--seconds N]

l00_intro, host and joiner (0.5.6; the real game of 2026-12-06 on 0.5.5: the friend pulled the prologue's switch with
the red and green lamps - on the friend's PC its lamp went green, on the host's the story went on but the lamp
stayed red: the script signals of another player's use were left out on the host).

One player (--who, the joined one by default) uses the thing (the engine's way, !usereal); both PCs dump the world
before and after. Every entity within 12 m of the thing whose state (flags) changed on the user's PC must have
changed the same on the other PC.

Checks: both ended, no crash; the use was fired; what changed near the thing on the user's PC changed on the other.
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


who = opt("--who", "joiner")
thing = opt("--thing", "FA03")
seconds = int(opt("--seconds", "130"))
# --watch "FE79 10C b8000": the user's PC logs who writes that entity field (lab !watch) from just before the use
watch = opt("--watch")
require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
for c in (host, client):
    for f in os.listdir(c.dir) if os.path.isdir(c.dir) else []:
        if re.match(r"world-\d+\.txt$", f):
            os.remove(os.path.join(c.dir, f))
# (the user's use at +28 s after its body: the host's opening scene is over by then)
use = " | +2: !world 0 | +24: !world 1%s | +2: !usereal %s | +6: !world 2 | +10: !world 3" % (
    (" | +0.1: !watch " + watch) if watch else "", thing)
wait_ = " | +2: !world 0 | +24: !world 1%s | +2: !mark - | +6: !world 2 | +10: !world 3" % (" | +0.1: !signals 25" if "--trace" in a else "")
begin = r"0.3: >stop_video | +0.5: disconnect | +0.5: map 2033\l00_intro | ?loader_finish: mapstate_running | +12: !pad 4000 0 0 600"
ph = host.start(seconds, begin + " | ?pid==" + (use if who == "host" else wait_) + "".join(" | +2: !net" for _ in range(10)),
                extra="[net]\nmode = host")
late = wait_hosting(host, ph)
pc = client.start(max(60, int(round(seconds - late))), "0.3: >stop_video | 8: !finish | ?pid== | +2: !pad 4000 0 0 600"
                  + (use if who == "joiner" else wait_) + "".join(" | +2: !net" for _ in range(6)), bind_port=1001,
                  autostart=False, extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], seconds + 240)
user, other = (client, host) if who == "joiner" else (host, client)


def world(c, n):
    p = os.path.join(c.dir, "world-%d.txt" % n)
    out = {}
    if os.path.exists(p):
        for l in open(p, encoding="latin1"):
            f = l.rstrip("\n").split("\t")
            if len(f) >= 11:
                out[f[0]] = (f[2], float(f[4]), float(f[5]), float(f[6]), f[10])
    return out


ub, ua, ob, oa = world(user, 1), world(user, 3), world(other, 1), world(other, 3)
at = ua.get(thing.upper()) or ub.get(thing.upper())
changed, same, differ = [], 0, []
if at:
    for k, v in ua.items():
        if k not in ub or ((v[1] - at[1]) ** 2 + (v[3] - at[3]) ** 2) ** 0.5 > 12:
            continue
        if v[4].startswith("eff"):  # (a particle effect: on and off by itself, at its own time on each PC)
            continue
        if ub[k][0] != v[0]:
            changed.append(k)
            o_before, o_after = ob.get(k, ("?",))[0], oa.get(k, ("?",))[0]
            line = "%s '%s': %s -> %s on the user's PC; %s -> %s on the other" % (k, v[4], ub[k][0], v[0], o_before, o_after)
            print("  " + line)
            # (0x2000 / 0x4000: the entity's side - a joined PC's copy or the host's own - not its state)
            if o_after != "?" and (int(o_after, 16) & ~0x6000) == (int(v[0], 16) & ~0x6000):
                same += 1
            else:
                differ.append(line)
for x in (user, other):
    for l in x.log_lines():
        if re.search(r"script signal|a thing was used|used a thing|CRASH|reaches a player body|lab: watch", l):
            print("  %s %s" % (x.name, l[1:13] + l[19:200]))
checks = [("both games ended by themselves", codes == [0, 0], str(codes)),
          ("no crash", not any("CRASH " in l for x in (host, client) for l in x.log_lines()), ""),
          ("the use was fired", any("a thing was used here" in l for l in user.log_lines()), ""),
          ("something near the thing changed on the user's PC", bool(changed), "%d" % len(changed)),
          ("... and the same on the other PC", bool(changed) and not differ, "%d same, %d differ" % (same, len(differ)))]
ok = True
for i, (name, good, info) in enumerate(checks, 1):
    ok &= good
    print("%2d %-4s %s %s" % (i, "ok" if good else "FAIL", name, info))
print("RESULT: %s (%d checks)" % ("PASS" if ok else "FAIL", len(checks)))
