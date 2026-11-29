"""usestate.py [--level level] [--wait N] [--seconds N]

Are the level's use blocks switched on alike on both PCs? The host plays l00_intro past its opening (--wait
seconds, 45 by default), then a second copy joins; both list their use blocks ("!uses": on / off and the things each
waits on). A block that is off does nothing when its thing is used: the user's game of 2026-11-28 - the friend
could not use the cabinets.

Prints, for every thing that has use blocks, the on / off states on the host and on the joined PC.
Check: no thing is on at the host and off at the joined PC.
"""
import re, sys, time
from lab import Copy, wait, wait_hosting, require_memory

a = sys.argv[1:]


def opt(name, default=None):
    if name in a:
        i = a.index(name)
        v = a[i + 1]
        del a[i:i + 2]
        return v
    return default


level = opt("--level", r"2033\l00_intro")
pause = int(opt("--wait", "45"))
seconds = int(opt("--seconds", "130"))
host_then = opt("--host-then", "")
client_then = opt("--client-then", "")
require_memory(2)
host, client = Copy("test-m33"), Copy("test-m33b")
ph = host.start(seconds, r"0.3: >stop_video | +0.5: disconnect | +0.5: map %s | ?loader_finish: mapstate_running | ?pid==%s | +14: !uses" % (level, host_then),
                extra="[net]\nmode = host")
late = wait_hosting(host, ph)
time.sleep(pause)
pc = client.start(max(60, int(round(seconds - late - pause))), "0.3: >stop_video | 8: !finish | ?pid==%s | +12: !uses" % client_then, bind_port=1001,
                  autostart=False, extra="[net]\nmode = join\naddress = 127.0.0.1")
codes = wait([ph, pc], seconds + 240)
LINE = re.compile(r"net:   use block (\d+) \((on|off)\):(.*)$")


def states(c):
    out = {}
    for l in c.log_lines():
        m = LINE.search(l)
        if m:
            out.setdefault(m.group(3).strip(), []).append(m.group(2))
    return out


hs, cs = states(host), states(client)
bad = []
for thing in sorted(set(hs) | set(cs)):
    h, c = hs.get(thing, []), cs.get(thing, [])
    mark = ""
    if "on" in h and "on" not in c:
        mark = "   <-- on at the host, not on the joined PC"
        bad.append(thing)
    print("%-60s host %-14s joined %s%s" % (thing[:60], "/".join(h) or "-", "/".join(c) or "-", mark))
print("codes %s" % codes)
print("RESULT: %s" % ("PASS" if not bad and hs and cs else "FAIL (%d things)" % len(bad)))
sys.exit(1 if bad or not hs or not cs else 0)
