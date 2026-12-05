"""gasdoor.py [--seconds N] [--host-mask] [--old]

l00_intro, host and joiner (0.5.5; the real game of 2026-12-05: the friend walked into nothing in Miller's open
hall door, the host choked with the gas mask on, nobody could raise the one who choked).

  - the hall door scene_hall_door_0000 (8900) is opened on both; the restrictor in it, res_mel_door_obstacle
    (3BD), is made solid on the joiner by "its own script" (!obstacle 3BD 1);
  - the joiner stands west of the door (248.3, -8.5, -172.6), turns east and walks 2.5 s: it must stay before the
    restrictor (x < 250.9);
  - the host's "script" makes it solid and lets the player through (!obstacle 3BD 1, then 0): the joiner must be
    told, its copy opens, the same walk takes it through the door (x > 251.5);
  - the joiner's own script makes it solid once more: it must stay open there, a third walk goes through too;
  - the gas: the host steps past the door (254.0, -8.4, -173.8) with no mask (--host-mask: puts it on first,
    input action 43); the joiner, past the door after its walks, puts its mask on. What the log says of the
    suffocation, the death menu and "down" is printed, and every few seconds both bodies' health.

--old: [net] ways = 0 and player_triggers = 0 (the mod as 0.5.4 for these).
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
host_mask = "--host-mask" in a
seconds = int(opt("--seconds", "150"))
if old:
    os.environ["METRONET_NET"] = (os.environ.get("METRONET_NET", "") + ";ways = 0;player_triggers = 0").strip(";")

WEST = "248.3 -8.5 -172.6"
walk = " | +0.3: !move FFFF %s | +0.5: !aim A300 1500 | +0.2: !pad 0 0 32000 2500 | +3: !mark %s | +0.1: !net"
health = "".join(" | +4: !net" for _ in range(12))

require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
h = (r"0.3: >stop_video | +0.5: disconnect | +0.5: map 2033\l00_intro | ?pid== | +2: !obstacle 3BD | +0.1: !kits"
     " | +1: !play 8900 l_00_open"
     " | +9: !mark host-opens | +0.1: !obstacle 3BD 1 | +0.3: !obstacle 3BD 0"
     + (" | +1: !holdact 43 400 | +2: !kits" if host_mask else " | +1: !kits")
     + " | +0.5: !move FFFF 254.0 -8.4 -173.8 | +0.2: !mark host-in-gas" + health + " | +0.1: !kits")
c = ("0.3: >stop_video | 20: !finish | ?pid== | +2: !obstacle 3BD | +0.1: !kits | +1: !play 8900 l_00_open | +0.3: !obstacle 3BD 1"
     + walk % (WEST, "walk1")
     + " | +4: !obstacle 3BD" + walk % (WEST, "walk2")
     + " | +0.5: !obstacle 3BD 1 | +0.3: !obstacle 3BD" + walk % (WEST, "walk3")
     + " | +0.5: !holdact 43 400 | +2: !kits | +0.2: !mark joiner-masked" + health)
ph = host.start(seconds, h, extra="[net]\nmode = host")
pc = client.start(seconds, c, bind_port=1001, autostart=False, after=(host, ph), extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], seconds + 240)

out_dir = os.path.join(REPO, "re", "shots", "gasdoor" + ("-old" if old else ""))
if os.path.isdir(out_dir):
    shutil.rmtree(out_dir)

POS = re.compile(r"local slot (-?\d+), players \d+, level \w+, body ([0-9A-F]+) at \(([-\d.]+),([-\d.]+),([-\d.]+)\)")
HP = re.compile(r" s(\d+)=([0-9A-F]+)/\d+/[^(]*\(([-\d.]+),([-\d.]+),([-\d.]+)\)h([-\d.]+)")


def after_mark(copy, mark):
    """The first network line after a mark: (x, y, z) of this PC's body."""
    seen = False
    for l in copy.log_lines():
        if "lab: mark " + mark in l:
            seen = True
            continue
        if seen:
            m = POS.search(l)
            if m:
                return float(m.group(3)), float(m.group(4)), float(m.group(5))
    return None


RX = re.compile(r"ways:|triggers:|revive:|death menu|player died|CAMERA_TRACK|civil (activate|deactivate)|gas_death|heart_1|"
                r"suffocat|lab: obstacle|lab: kits: body|CRASH|lab: mark")
for x in (host, client):
    print("---- %s" % x.name)
    for l in x.log_lines():
        if RX.search(l) and "[trace]" not in l:
            print(l[1:13] + l[19:230])
    print("  health by time:")
    for l in x.log_lines():
        if "net [lab]" in l:
            s = " ".join("s%s %s h%s" % (m.group(1), m.group(2), m.group(6)) for m in HP.finditer(l))
            print("   " + l[1:13] + " " + s)

w1, w2, w3 = after_mark(client, "walk1"), after_mark(client, "walk2"), after_mark(client, "walk3")
print("joiner after walk 1 / 2 / 3:", w1, w2, w3)
cl = client.log_lines()
checks = [("both games ended by themselves", codes == [0, 0], str(codes)),
          ("no crash", not any("CRASH " in l for x in (host, client) for l in x.log_lines()), ""),
          ("walk 1: the solid restrictor holds the joiner before the door", bool(w1) and w1[0] < 250.9, str(w1))]
if not old:
    checks += [("the host's 'let through' reached the joiner and opened its copy", any("ways: the host's story let the player through 'res_mel_door_obstacle'" in l for l in cl), ""),
               ("walk 2: the joiner goes through the door", bool(w2) and w2[0] > 251.5, str(w2)),
               ("the joiner's own script cannot make it solid again", any("stays open" in l and "res_mel_door_obstacle" in l for l in cl), ""),
               ("walk 3: through again", bool(w3) and w3[0] > 251.5, str(w3))]
ok = True
for i, (name, good, info) in enumerate(checks, 1):
    ok &= good
    print("%2d %-4s %s %s" % (i, "ok" if good else "FAIL", name, info))
print("RESULT: %s (%d checks)" % ("PASS" if ok else "FAIL", len(checks)))
