"""gaschoke.py [--who host | joiner] [--seconds N]

l00_intro, host and joiner (0.5.5; the real game of 2026-12-05: the host "choked with the mask on" - the friend's copy
choked on the host's PC and took the host's camera down - and a choked player stood on, nobody could raise them).

One player (--who, the host by default) steps into the level's gas (gas_zone_0000, 244.6 -5.85 -170.7) with no mask
and stays; its own body's script chokes it (a camera track, the weapon away, the death menu - no hit). The other one
stays where it is, then comes up to it and holds Use.

Checks: both ended, no crash; the choking PC's player fell wounded ("falls: choked"); the other PC's player got
nothing of it (no camera track, no civil mode on that PC after the step into the gas); it was raised; after the raise
it is out of the civil mode its own body's scene put it in.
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


who = opt("--who", "host")
seconds = int(opt("--seconds", "190"))  # (waits on the log: the fall comes 40-70 s into the gas, slower on a busy PC)
GAS = "244.6 -5.85 -170.7"
NEAR = "245.3 -5.85 -170.9"
choke = "+2: !kits | +1: !move FFFF %s | +0.2: !mark in-gas | ?falls: choked | +0.5: !mark should-be-down | +0.1: !net | ?is up again | +2: !mark after-raise | +0.1: !net | +0.1: !kits" % GAS
other = "+2: !kits | +1.2: !mark other-waits | ?is down | +1: !move FFFF %s | +0.5: !holduse 8000 | +9: !mark other-raised | +0.1: !net" % NEAR

require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
hs, cs = (choke, other) if who == "host" else (other, choke)
ph = host.start(seconds, r"0.3: >stop_video | +0.5: disconnect | +0.5: map 2033\l00_intro | ?pid== | " + hs, extra="[net]\nmode = host")
pc = client.start(seconds, "0.3: >stop_video | 20: !finish | ?pid== | " + cs, bind_port=1001, autostart=False, after=(host, ph),
                  extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], seconds + 240)
choker, helper = (host, client) if who == "host" else (client, host)

RX = re.compile(r"revive:|death menu|player died|CAMERA_TRACK|civil (activate|deactivate)|gas_death|heart_1|triggers:.*(kept out|now:)|"
                r"mode: (civil|this PC)|lab: mark|CRASH|raised|raises")


def after(copy, mark):
    out, seen = [], False
    for l in copy.log_lines():
        if "lab: mark " + mark in l:
            seen = True
        elif seen:
            out.append(l)
    return out


for x in (host, client):
    print("---- %s%s" % (x.name, " (chokes)" if x is choker else ""))
    n = 0
    for l in x.log_lines():
        if RX.search(l) and "[trace]" not in l and n < 60:
            n += 1
            print(l[1:13] + l[19:230])
cl, hl = choker.log_lines(), helper.log_lines()
mark = "in-gas" if choker is host else "other-waits"
mark_h = "other-waits" if choker is host else "in-gas"
h_after = after(helper, mark_h)
stands = [l for l in after(choker, "after-raise") if "mode: lab:" in l]
checks = [("both games ended by themselves", codes == [0, 0], str(codes)),
          ("no crash", not any("CRASH " in l for x in (host, client) for l in x.log_lines()), ""),
          ("the choking player fell wounded (not the death menu, not standing on)", any("falls: choked" in l for l in cl), ""),
          ("the other PC's camera was not taken (no camera track there)", not any("CAMERA_TRACK" in l for l in h_after), ""),
          ("the other PC's player kept its weapon (no civil mode there)", not any("civil activate" in l for l in h_after), ""),
          ("the other player raised it", any("this player raised player" in l for l in hl), ""),
          ("it is up again", any("revive: player %d is up again" % (0 if choker is host else 1) in l for l in cl), ""),
          ("out of the civil mode of its body's scene after the raise", any("out of the civil mode its own body's scene" in l for l in cl),
           stands[-1][19:200] if stands else "")]
ok = True
for i, (name, good, info) in enumerate(checks, 1):
    ok &= good
    print("%2d %-4s %s %s" % (i, "ok" if good else "FAIL", name, info))
print("RESULT: %s (%d checks)" % ("PASS" if ok else "FAIL", len(checks)))
