"""ridegun.py [--old] [--times "75,90,105,120"]

The joined player's first-person weapon on the handcar of l03_chase after the talk (0.5.3's known flaw: it hung low
and blurred, as in a run, where the host's is still). l03 from its start, a second copy joins during the talk; at
--times (seconds after the joiner's body arrived) both take a picture (re/shots/ridegun). --old: [net] ride_hang = 0
(the body put at its seat every frame, as up to 0.5.3).

Checks: both ended, no crash; the joined body hung on the handcar by the host's bone and rode so (log lines), it
never went back to being put there every frame; on its own PC the joiner stayed beside the host (!world: within 1.6 m);
on the host's PC too (within 3 m, not inside it). "!seat" on both: how each player's body hangs there.
"""
import os, re, shutil, sys
from lab import Copy, wait, require_memory, shots, sheet, REPO

a = sys.argv[1:]


def opt(name, default=None):
    if name in a:
        i = a.index(name)
        v = a[i + 1]
        del a[i:i + 2]
        return v
    return default


old = "--old" in a
# --watch: the host's PC logs who writes the place of the joiner's body copy (lab "!watch", 10 s into the ride)
watch = "--watch" in a
times = [float(x) for x in opt("--times", "75,90,105,120").split(",")]
seconds = int(opt("--seconds", str(int(max(times)) + 85)))
os.environ["METRONET_NET"] = (os.environ.get("METRONET_NET", "") + ";ride = 1" + (";ride_hang = 0" if old else "")).strip(";")

require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
for c in (host, client):
    for f in os.listdir(c.dir) if os.path.isdir(c.dir) else []:
        if re.match(r"world-\d+\.txt$", f):
            os.remove(os.path.join(c.dir, f))
gaps = [times[0]] + [b - a - 0.2 for a, b in zip(times, times[1:])]
steps = lambda side: "".join(" | +%g: !world %d | +0.1: !net | +0.1: !seat | +0.1: !hud 0 | +0.1: !shot %s%03d" % (g - 0.1 if i else g, i, side, t)
                             for i, (g, t) in enumerate(zip(gaps, times)))
ph = host.start(seconds, r"0.3: >stop_video | +0.5: disconnect | +0.5: map 2033\l03_chase | ?pid== " +
                (" | +10: !watch 1105 F0" if watch else "") + steps("h"),
                extra="[net]\nmode = host")
pc = client.start(seconds, "0.3: >stop_video | 20: !finish | ?pid== " + steps("c"), bind_port=1001, autostart=False,
                  after=(host, ph), extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], seconds + 240)

out_dir = os.path.join(REPO, "re", "shots", "ridegun" + ("-old" if old else ""))
if os.path.isdir(out_dir):
    shutil.rmtree(out_dir)
for c, side in ((host, "host"), (client, "client")):
    files = shots(c, out_dir, 1.0, 0.6)
    if files:
        print("%s: %s" % (side, sheet(files, os.path.join(out_dir, "sheet_%s.png" % side), columns=4, width=480)))


def read(copy, n):
    out = {}
    p = os.path.join(copy.dir, "world-%d.txt" % n)
    if not os.path.exists(p):
        return None
    for l in open(p, encoding="latin1"):
        f = l.rstrip("\n").split("\t")
        if len(f) >= 11:
            out[int(f[0], 16)] = dict(pos=(float(f[4]), float(f[5]), float(f[6])), parent=int(f[9], 16))
    return out


STATE = re.compile(r"net \[lab\]: network game \d+, host \w+, local slot (-?\d+), players \d+, level \w+, body ([0-9A-F]+)")
SLOT = re.compile(r" s(\d+)=([0-9A-F]+)/")


def bodies(copy):
    for l in reversed(copy.log_lines()):
        if STATE.search(l):
            s = dict((int(k), int(v, 16)) for k, v in SLOT.findall(l))
            return s.get(0), s.get(1)
    return None, None


RX = re.compile(r"body hangs on|rides hung|away from its seat|put there every frame|rides '|free again|CRASH|"
                r"this player is in civil|put away|lab: seat|sits on|by its bone|seated this player")
for x in (host, client):
    print("---- %s" % x.name)
    seen = set()
    for l in x.log_lines():
        if RX.search(l) and "[trace]" not in l and l[19:] not in seen:
            seen.add(l[19:])
            print(l[1:13] + l[19:230])
cl = client.log_lines()
near, seen = [], []
hb, jb = bodies(client)
for i in range(len(times)):
    w, v = read(client, i), read(host, i)
    if w and hb in w and jb in w:
        h, j = w[hb], w[jb]
        near.append(sum((p - q) ** 2 for p, q in zip(h["pos"], j["pos"])) ** 0.5)
        print("  %g s: joiner's body parent %X, host's %X" % (times[i], j["parent"], h["parent"]))
    if v and hb in v and jb in v:
        seen.append(sum((p - q) ** 2 for p, q in zip(v[hb]["pos"], v[jb]["pos"])) ** 0.5)
print("joiner to host on the joiner's PC:", " ".join("%.2f" % d for d in near) or "-")
checks = [("both games ended by themselves", codes == [0, 0], str(codes)),
          ("no crash", not any("CRASH " in l for x in (host, client) for l in x.log_lines()), "")]
if not old:
    checks += [("the joined body hung on the handcar by the host's bone", any("hangs on" in l for l in cl), ""),
               ("it rode hung", any("rides hung" in l for l in cl), ""),
               ("it never went back to being put there every frame", not any("put there every frame instead" in l for l in cl), "")]
checks.append(("the joiner stayed beside the host on its own PC", bool(near) and max(near) <= 1.6, " ".join("%.2f" % d for d in near)))
# (the host's PC: as ride.py - the joiner's seat comes over the network, but its copy hangs on the handcar there)
checks.append(("on the host's PC the joiner rode beside the host, not inside it", bool(seen) and max(seen) <= 3.0 and min(seen) > 0.3,
               " ".join("%.2f" % d for d in seen)))
ok = True
for i, (name, good, info) in enumerate(checks, 1):
    ok &= good
    print("%2d %-4s %s %s" % (i, "ok" if good else "FAIL", name, info))
print("RESULT: %s (%d checks)" % ("PASS" if ok else "FAIL", len(checks)))
