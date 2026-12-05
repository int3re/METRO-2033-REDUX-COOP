"""vehicle.py [--level l28_driving] [--old] [--times "40,60,80,100"] [--seconds N]

The joined player's seat on a vehicle other than l03's handcar (0.5.4: the joiner's body hangs on the very bone of
the vehicle the host's body hangs on; checked on l03 only). The host starts --level from its start, a second copy
joins; at --times (seconds after the joiner's body arrived) both dump the world, the network state and the seats
and take a picture (re/shots/vehicle-<level>[-old]). --old: [net] ride_hang = 0 (the body put at its seat every
frame, as up to 0.5.3).

Prints what the log says of the seat and, for every time, where the joiner's and the host's bodies are and what
they hang on, on both PCs. Checks: both ended, no crash; when the host rode something: the joiner rode beside it
(within 3 m on both PCs, not inside the host), hung by the host's bone and never back to being put there every frame.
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
level = opt("--level", "l28_driving")
times = [float(x) for x in opt("--times", "40,60,80,100").split(",")]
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
ph = host.start(seconds, r"0.3: >stop_video | +0.5: disconnect | +0.5: map 2033\%s | ?pid== " % level + steps("h"),
                extra="[net]\nmode = host")
pc = client.start(seconds, "0.3: >stop_video | 20: !finish | ?pid== " + steps("c"), bind_port=1001, autostart=False,
                  after=(host, ph), extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], seconds + 240)

out_dir = os.path.join(REPO, "re", "shots", "vehicle-" + level + ("-old" if old else ""))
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
            out[int(f[0], 16)] = dict(pos=(float(f[4]), float(f[5]), float(f[6])), parent=int(f[9], 16), name=f[10])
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
                r"lab: seat|sits on|by its bone|seated this player|no bone known|hung again|off the vehicle")
for x in (host, client):
    print("---- %s" % x.name)
    seen = set()
    for l in x.log_lines():
        if RX.search(l) and "[trace]" not in l and l[19:] not in seen:
            seen.add(l[19:])
            print(l[1:13] + l[19:230])
cl = client.log_lines()
near, far, rode = [], [], []
hb, jb = bodies(client)
for i in range(len(times)):
    w, v = read(client, i), read(host, i)
    for tag, d, lst in (("joiner's PC", w, near), ("host's PC", v, far)):
        if d and hb in d and jb in d:
            h, j = d[hb], d[jb]
            dist = sum((p - q) ** 2 for p, q in zip(h["pos"], j["pos"])) ** 0.5
            lst.append(dist)
            hp = d.get(h["parent"], {}).get("name", "") if h["parent"] != 0xFFFF else ""
            print("  %g s, %s: host's body parent %X %s, joiner's %X; %.2f m apart" % (times[i], tag, h["parent"], hp, j["parent"], dist))
            if tag == "joiner's PC" and h["parent"] != 0xFFFF:
                rode.append(i)
print("joiner to host on the joiner's PC:", " ".join("%.2f" % d for d in near) or "-")
print("joiner to host on the host's PC:  ", " ".join("%.2f" % d for d in far) or "-")
checks = [("both games ended by themselves", codes == [0, 0], str(codes)),
          ("no crash", not any("CRASH " in l for x in (host, client) for l in x.log_lines()), ""),
          ("the host rode something at some time", bool(rode), "times %s" % ",".join("%g" % times[i] for i in rode))]
if rode:
    rnear = [near[k] for k in range(len(near)) if k in rode]
    rfar = [far[k] for k in range(len(far)) if k in rode]
    checks.append(("riding, the joiner stayed beside the host on its own PC", bool(rnear) and max(rnear) <= 3.0 and min(rnear) > 0.3,
                   " ".join("%.2f" % d for d in rnear)))
    checks.append(("riding, the joiner was beside the host on the host's PC", bool(rfar) and max(rfar) <= 3.0 and min(rfar) > 0.3,
                   " ".join("%.2f" % d for d in rfar)))
    if not old:
        checks += [("the joined body hung on the vehicle by the host's bone", any("hangs on" in l and "host's bone" in l for l in cl), ""),
                   ("it never went back to being put there every frame", not any("put there every frame instead" in l for l in cl), "")]
ok = True
for i, (name, good, info) in enumerate(checks, 1):
    ok &= good
    print("%2d %-4s %s %s" % (i, "ok" if good else "FAIL", name, info))
print("RESULT: %s (%d checks)" % ("PASS" if ok else "FAIL", len(checks)))
