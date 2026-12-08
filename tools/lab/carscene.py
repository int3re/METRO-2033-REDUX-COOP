"""carscene.py --save <file> [--solo] [--seconds N]

l00_intro from a checkpoint after the scene door (0.5.6; the real game of 2026-12-06 on 0.5.5: in the car scene
outside the two players' bodies stood in each other, the host sat with raised hands and could do nothing, its steps
sounded but it stood; the friend heard no characters).

The host loads the save (a copy of the user's coop_auto_save of that moment, kept out of the repository) and walks
with Miller (melnik_0000, 5B04) 2 m behind him from the load on (a jump past the story's zones leaves him waiting);
the joined player puts its gas mask on (outside is gas) and keeps behind the host's body (F200). Both PCs dump the
world every 10 s and log the characters' lines (lab: speech ... voices\\...). --solo: the host alone.

Printed: Miller's and the jeep's (car_scene_jeep, 606) way on each PC, the civil mode lines, the lines said.
"""
import os, re, shutil, sys
from lab import Copy, wait, require_memory

a = sys.argv[1:]


def opt(name, default=None):
    if name in a:
        i = a.index(name)
        v = a[i + 1]
        del a[i:i + 2]
        return v
    return default


save = opt("--save")
seconds = int(opt("--seconds", "260"))
solo = "--solo" in a
if not save or not os.path.exists(save):
    sys.exit("carscene.py: --save <file> is needed")
require_memory(1 if solo else 2)
host = Copy("test-m33")
client = None if solo else Copy("test-m33b")
for c in [x for x in (host, client) if x]:
    for f in os.listdir(c.dir) if os.path.isdir(c.dir) else []:
        if re.match(r"world-\d+\.txt$", f):
            os.remove(os.path.join(c.dir, f))
dst = os.path.join(host.user, "4A Games", "Metro 2033")
os.makedirs(dst, exist_ok=True)
shutil.copy2(save, os.path.join(dst, "2033_lab_start"))
dumps = "".join(" | +10: !world %d" % i for i in range(1, 20))
begin = "0.3: >stop_video | ?loader_finish: mapstate_running | +2.5: gameload lab_start | ?loader_finish: mapstate_running"
hs = begin + " | +3: !world 0 | +0.5: !follow 5B04 %d | +1: !net" % (seconds - 20) + dumps + " | +1: !net"
ph = host.start(seconds + (0 if solo else 30), hs, extra="[net]\nmode = host")
procs = [ph]
if client:
    cs = ("0.3: >stop_video | 20: !finish | ?pid== | +1: !net | +2: !holdact 43 700 | +3: !holdact 43 700 | +0.5: !world 0"
          " | +0.5: !follow F200 %d" % (seconds - 40) + dumps + " | +1: !net")
    procs.append(client.start(seconds, cs, bind_port=1001, autostart=False, after=(host, ph),
                              extra="[net]\nmode = join\naddress = 127.0.0.1"))
codes = wait(procs, seconds + 300)


def way(c, name):
    out = []
    for n in range(21):
        p = os.path.join(c.dir, "world-%d.txt" % n)
        if not os.path.exists(p):
            continue
        for l in open(p, encoding="latin1"):
            f = l.rstrip("\n").split("\t")
            if len(f) >= 11 and f[10] == name:
                out.append("%d:(%.0f,%.0f,%.0f)%s" % (n, float(f[4]), float(f[5]), float(f[6]), "" if f[9] == "FFFF" else "^" + f[9]))
    return out


def said(l):
    m = re.search(r"lab: speech '([^']*)'", l)
    return m.group(1).split("\\")[-1] if m else ""


RX = re.compile(r"civil (activate|deactivate)|loading content\\maps|change_map|CRASH|player \d+'s body|vehicle|seat|"
                r"the host's story made|\^map|is down|is up again|choked|own body .* is here|lab: attach")
for c in [x for x in (host, client) if x]:
    print("---- %s" % c.name)
    print("  Miller:", " ".join(way(c, "melnik_0000")))
    print("  jeep:  ", " ".join(way(c, "car_scene_jeep")))
    lines = c.log_lines()
    speech = [l for l in lines if "lab: speech" in l and "voices\\" in l]
    print("  characters' lines: %d: %s" % (len(speech), " ".join(l[7:12] + "=" + said(l) for l in speech)))
    n = 0
    for l in lines:
        if RX.search(l) and "[trace]" not in l and "lab: civil requests" not in l and n < 80:
            n += 1
            print("   " + l[1:13] + l[19:220])
print("codes", codes)
print("RESULT: %s" % ("DONE" if all(x == 0 for x in codes) else "ENDED BADLY"))
