"""gate.py [--who joiner | host] [--hold ms]

l00_intro, host and joiner (0.5.5; the real game of 2026-12-05: the friend turned the prologue's gate wheel, the gate
opened on both PCs, but the host saw the wheel stand still, and Miller stayed at the open gate asking to turn it
until a later scene moved him on at once).

One player (--who, the joined one by default) uses the gate wheel (gate_wheel_0004, 6E00) 27 s after the bodies came (a body's motions are its PC's news from 10 s on; the host's opening scene - civil mode, no use - is over by then)
and holds Use (22 s by default: the gate opens fully and the turn comes to its end); both PCs read the wheel's motion
every 1.5 s and dump the world every 10 s.

Checks: both ended, no crash; the turn's end ("done") was told and given on the other PC; the other PC played the
wheel's turns over and over (not one turn and still); Miller (melnik_0000) went through the gate on both PCs.
"""
import os, re, sys
from lab import Copy, wait, require_memory

a = sys.argv[1:]


def opt(name, default=None):
    if name in a:
        i = a.index(name)
        v = a[i + 1]
        del a[i:i + 2]
        return v
    return default


who = opt("--who", "joiner")
hold = int(opt("--hold", "22000"))
require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
for c in (host, client):
    for f in os.listdir(c.dir) if os.path.isdir(c.dir) else []:
        if re.match(r"world-\d+\.txt$", f):
            os.remove(os.path.join(c.dir, f))
polls = "".join(" | +1.5: !motionof 6E00" for _ in range(18))
turn = " | +0.5: !motions 60 | +0.5: !useon 6E00 | +25: !useid 6E00 | +0.2: !holdact 35 %d" % hold
wait_ = " | +0.5: !motions 60 | +0.5: !mark - | +25.2: !mark -"
later = "".join(" | +10: !world %d" % i for i in range(1, 6))
hs = "?pid== | +1: !world 0" + (turn if who == "host" else wait_) + polls + later
cs = "?pid== | +1: !world 0" + (turn if who == "joiner" else wait_) + polls + later
ph = host.start(165, r"0.3: >stop_video | +0.5: disconnect | +0.5: map 2033\l00_intro | " + hs, extra="[net]\nmode = host")
pc = client.start(165, "0.3: >stop_video | 20: !finish | " + cs, bind_port=1001, autostart=False, after=(host, ph),
                  extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], 420)
turner, other = (client, host) if who == "joiner" else (host, client)


def miller(c):
    out = []
    for n in range(8):
        p = os.path.join(c.dir, "world-%d.txt" % n)
        if not os.path.exists(p):
            continue
        for l in open(p, encoding="latin1"):
            f = l.rstrip("\n").split("\t")
            if len(f) >= 11 and f[10] == "melnik_0000":
                out.append((float(f[4]), float(f[6])))
    return out


def clock(l):
    h, m, s = l[1:13].split(":")
    return int(h) * 3600 + int(m) * 60 + float(s)


WHEEL = re.compile(r"lab: motion of 6E00 '[^']*': 'ventel_open' \(#\d+\) for the host, ([\d.]+) s ago")
starts = []
for l in other.log_lines():
    m = WHEEL.search(l)
    if m:
        t = clock(l) - float(m.group(1))
        if not starts or abs(t - starts[-1]) > 1.0:
            starts.append(t)
hm, cm = miller(host), miller(client)
print("Miller on the host's PC:", " ".join("(%.1f,%.1f)" % p for p in hm))
print("Miller on the joiner's PC:", " ".join("(%.1f,%.1f)" % p for p in cm))
for x in (turner, other):
    for l in x.log_lines():
        if "turn of" in l or "CRASH" in l:
            print("  %s %s" % (x.name, l[1:13] + l[19:200]))
went = lambda ps: bool(ps) and ps[-1][0] > 223.5
checks = [("both games ended by themselves", codes == [0, 0], str(codes)),
          ("no crash", not any("CRASH " in l for x in (host, client) for l in x.log_lines()), ""),
          ("the turn's end was told", any("turn of 'gate_wheel_0004' is done" in l and "the others are told" in l for l in turner.log_lines()), ""),
          ("... and given on the other PC", any("turn of 'gate_wheel_0004' is done: given here too" in l for l in other.log_lines()), ""),
          ("the other PC played the wheel's turns over and over", len(starts) >= 3, "%d turns seen" % len(starts)),
          ("Miller went through the gate on the host's PC", went(hm), str(hm[-1:] if hm else None)),
          ("... and on the joiner's PC", went(cm), str(cm[-1:] if cm else None))]
ok = True
for i, (name, good, info) in enumerate(checks, 1):
    ok &= good
    print("%2d %-4s %s %s" % (i, "ok" if good else "FAIL", name, info))
print("RESULT: %s (%d checks)" % ("PASS" if ok else "FAIL", len(checks)))
