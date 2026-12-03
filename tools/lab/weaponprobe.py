"""weaponprobe.py [--level L] [--then STEPS] [--seconds N] [--copy NAME]

One copy, the host alone (0.5.1 work on a joined player's own weapons): the host writes its own weapons into
bytes as the game's clone does ("!wcap"), says those are player 1's ("!wset 1"), and makes a body for an empty
slot ("!ghost"): the body's weapons must be made from those bytes, not copied from the host's. --then: more steps
after the body (for example a map change and a second body: the bytes made on one level, the body on another).
Prints the weapon lines, the body's entities and the end; a picture goes to re/shots/weaponprobe.
"""
import os, re, shutil, sys
from lab import Copy, wait, require_memory, REPO, shots

a = sys.argv[1:]
opt = lambda name, default: a[a.index(name) + 1] if name in a else default
level = opt("--level", r"2033\l19_defence")
seconds = int(opt("--seconds", "75"))
then = opt("--then", "")
copy = Copy(opt("--copy", "test-m33"))

require_memory(1)
script = (r"0.3: >stop_video | +0.5: disconnect | +0.5: map %s | ?loader_finish: mapstate_running | +6: !wcap | +1: !wset 1"
          r" | +1: !ghost | +3: !body | +1: !shot wp_ghost | +2: !net" % level) + ((" | " + then) if then else "")
p = copy.start(seconds, script, extra="[net]\nmode = host", bind_port=None if copy.name == "test-m33" else 1003)
codes = wait([p], seconds + 240)

RX = re.compile(r"weapons:|a body for slot|CRASH|lab: body|copy of|took .* (flags|cloning)|exception|!skipped|can't|cannot", re.I)
for l in copy.log_lines():
    if RX.search(l):
        print(l[1:13] + l[19:330])
print("exit codes", codes)
print(shots(copy, os.path.join(REPO, "re", "shots", "weaponprobe"), gain=1.6, gamma=0.8))
