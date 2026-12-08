"""carstuck.py --save <file> [--seconds N]

l00_intro from a checkpoint after the scene door (0.5.6; the real game of 2026-12-06 on 0.5.5: the car scene puts
"the player" on player_car_scene_pose_0000 (185.3 -7.6 -94.6) on every PC - both players' bodies stood in each
other, the host's steps sounded but it stood, and the scene, which ends when the player walks on, never ended).

The host keeps behind Miller until the scene puts it on its spot (the second "civil activate"), then stands. The
first ~30 s of the scene hold the player (the stalkers talk, Miller says miller_39); from 30 s on the host's player
pushes the stick (forward twice, back, aside: 2.5 s each), then keeps behind Miller again so that the scene can end.
The joined player keeps behind the host's body all along (it moves only when more than 2.5 m away, so two bodies on
one spot stay there unless the mod moves them). Both PCs log where their bodies are ("!net").

Checks: both ended, no crash; the scene put the host's body on its spot; the joined player's body is 0.6 m or more
from it a few seconds later (each PC's own line); the host's player walked (1 m or more) with the stick; the scene
ended ("civil deactivate") on both PCs.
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
if not save or not os.path.exists(save):
    sys.exit("carstuck.py: --save <file> is needed")
require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
dst = os.path.join(host.user, "4A Games", "Metro 2033")
os.makedirs(dst, exist_ok=True)
shutil.copy2(save, os.path.join(dst, "2033_lab_start"))
begin = "0.3: >stop_video | ?loader_finish: mapstate_running | +2.5: gameload lab_start | ?loader_finish: mapstate_running"
# (the scene begins with "civil activate" when the player walks into its zone; a second one comes when it puts the
# player on its spot, a moment later)
pushes = "".join(" | +0.2: !pad 0 %s 2500 | +2.8: !net" % p for p in ("0 32767", "0 32767", "0 -32767", "32767 0"))
hs = (begin + " | +3: !follow 5B04 %d | ?civil activate | ?civil activate | +0.1: !follow 5B04 0 | +3: !mark scene | +0.1: !net"
      " | +27: !mark push | +0.1: !net" + pushes + " | +1: !mark after | +0.5: !follow 5B04 90" + "".join(" | +5: !net" for _ in range(10))) % (seconds - 20)
ph = host.start(seconds + 30, hs, extra="[net]\nmode = host")
cs = ("0.3: >stop_video | 20: !finish | ?pid== | +1: !net | +2: !holdact 43 700 | +3: !holdact 43 700"
      " | +0.5: !follow F200 %d" % (seconds - 40) + "".join(" | +2: !net" for _ in range(80)))
pc = client.start(seconds, cs, bind_port=1001, autostart=False, after=(host, ph), extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], seconds + 300)

STATE = re.compile(r"net \[lab\]: network game \d+, host \w+, local slot (-?\d+), players \d+, level \w+, body ([0-9A-F]+) at "
                   r"\(([-\d.]+),([-\d.]+),([-\d.]+)\)")


def clock(t):
    h, m, s = t.split(":")
    return int(h) * 3600 + int(m) * 60 + float(s)


def states(c, after_mark=None):
    out, seen = [], after_mark is None
    for l in c.log_lines():
        if after_mark and "lab: mark " + after_mark in l:
            seen = True
        m = STATE.search(l)
        if seen and m:
            out.append((clock(l[1:13]), tuple(float(x) for x in m.group(3, 4, 5))))
    return out


def mark_time(c, mark):
    for l in c.log_lines():
        if "lab: mark " + mark in l:
            return clock(l[1:13])
    return None


flat = lambda p, q: ((p[0] - q[0]) ** 2 + (p[2] - q[2]) ** 2) ** 0.5
pose = (185.34, -7.55, -94.56)
h_scene, h_push, h_after = states(host, "scene"), states(host, "push"), mark_time(host, "after")
pushed = [s for s in h_push if h_after is None or s[0] <= h_after]
joiner_all = states(client)
t_scene = h_scene[0][0] if h_scene else None
# the joined body where its PC had it 2-6 s after the host's body came to the spot
near = [s for s in joiner_all if t_scene and t_scene + 2 <= s[0] <= t_scene + 6]
for c in (host, client):
    print("---- %s" % c.name)
    for t, own in (h_scene[:3] + pushed if c is host else [s for s in joiner_all if t_scene and t_scene - 4 <= s[0] <= t_scene + 40]):
        print("  %.1f own %s" % ((t - t_scene) if t_scene else t, own))
    for l in c.log_lines():
        if re.search(r"civil (activate|deactivate)|steps .* aside|stood inside|stands inside|CRASH|lab: mark|lab: pad", l):
            print("   " + l[1:13] + l[19:200])
on_spot = bool(h_scene) and flat(h_scene[0][1], pose) < 0.8
apart = bool(h_scene) and bool(near) and all(flat(h_scene[0][1], s[1]) >= 0.6 for s in near)
walked = len(pushed) >= 2 and max(flat(pushed[0][1], s[1]) for s in pushed[1:]) >= 1.0
ended = lambda c: any("civil deactivate" in l and t_scene and clock(l[1:13]) > t_scene for l in c.log_lines())
checks = [("both games ended by themselves", codes == [0, 0], str(codes)),
          ("no crash", not any("CRASH " in l for x in (host, client) for l in x.log_lines()), ""),
          ("the scene put the host's body on its spot", on_spot, str(h_scene[0][1] if h_scene else None)),
          ("the joined body is apart from it 2-6 s after", apart, " ".join(str(s[1]) for s in near)),
          ("the host's player walked with the stick", walked,
           "%.2f m" % max(flat(pushed[0][1], s[1]) for s in pushed[1:]) if len(pushed) >= 2 else ""),
          ("the scene ended on the host's PC", ended(host), ""),
          ("... and on the joiner's", ended(client), "")]
ok = True
for i, (name, good, info) in enumerate(checks, 1):
    ok &= good
    print("%2d %-4s %s %s" % (i, "ok" if good else "FAIL", name, info))
print("RESULT: %s (%d checks)" % ("PASS" if ok else "FAIL", len(checks)))
