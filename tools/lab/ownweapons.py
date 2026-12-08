"""ownweapons.py [--reload] [--seconds N]

A joined player's own weapons go with them to the next level (0.5.1), not the host's copy.

l19_defence: the host hosts, a second copy joins and gets its body (a copy of the host's: AK, revolver, double
barrel with their parts). The joined player sets 2 rounds into the magazine of every weapon (the double barrel holds 2) ("!wmag 2"); its game
writes its weapons into bytes and sends them to the host. The host then throws its own revolver away ("!wdrop 2")
and goes on to l21_nazi_outpost (save_player + change_map); the joined game follows and gets a new body. That body
must carry the joined player's weapons - the revolver the host no longer has among them, every magazine with 2
rounds - made from the joined player's bytes on both PCs. The joined player then takes the revolver and fires.

Checks: the smoke test's own (both ended, no crash, joined, bodies, places); the joined game sent its weapons and
the host has them; the host's revolver is gone; the new body was made from the joined player's weapons on the host
and on the joined PC; the new body carries a revolver and every weapon has 3 rounds; the host itself has no
revolver on the new level.

--reload: the host saves the level's start and loads it again later (what "load the last checkpoint" does) instead
of the level change, and throws nothing away; the new body comes on l19 again, where the joined player then takes
the revolver and fires it (l21 begins in a scene with the hands put away): fewer than 2 rounds in it after.
"""
import os, re, subprocess, sys
from lab import Copy, shots, REPO

HERE = os.path.dirname(os.path.abspath(__file__))
a = sys.argv[1:]
seconds = a[a.index("--seconds") + 1] if "--seconds" in a else "250"
reload = "--reload" in a
NEXT = r"2033\l21_nazi_outpost"
if reload:
    host_then = "+1: gamesave lab_w | +16: gameload lab_w | ?pid== | +12: !wcap"
    client_then = ("+1: !wmag 2 | ?pid== | +8: !act 1A | +5: !shot ow_revolver | +0.5: !pad 0 0 0 700 0 0 0 255"
                   " | +2: !wcap")
else:
    host_then = r"+14: !wdrop 2 | +2: save_player %s | +0.5: change_map %s | ?pid== | +12: !wcap" % (NEXT, NEXT)
    client_then = "+1: !wmag 2 | ?pid== | +12: !wcap"
p = subprocess.run([sys.executable, os.path.join(HERE, "smoke.py"), "--level", r"2033\l19_defence", "--seconds", seconds,
                    "--host-then", host_then, "--client-then", client_then, "--show", r"weapons:|the weapon of slot"],
                   capture_output=True, text=True, errors="replace")
print(p.stdout[-6000:])
# (the smoke test's own checks: the tail above may cut them off)
print("\n".join("  smoke: " + l.strip() for l in p.stdout.splitlines() if re.match(r"\s*\d+\s+(ok|FAIL)\b", l)))
smoke_ok = p.returncode == 0

host, client = Copy("test-m33"), Copy("test-m33b")
hl, cl = host.log_lines(), client.log_lines()
has = lambda lines, rx: any(re.search(rx, l) for l in lines)
after = lambda lines, mark: lines[next((i for i, l in enumerate(lines) if mark in l), len(lines)):]
c_new = after(cl, "made with that player's own")
h_new = after(hl, "gameload lab_w" if reload else "change_map")
new_body = next((l for l in c_new if "weapons: the new body" in l), "")
mags = re.findall(r"magazine (\d+)", new_body)
def revolver_rounds(line):
    m = re.search(r"'wpn_revolver\w*' class \+\w+ magazine (\d+)", line)
    return int(m.group(1)) if m else None


last_body = [l for l in c_new if "weapons: lab: the body" in l]
after_shot = revolver_rounds(last_body[-1]) if last_body else None
checks = [
    ("the smoke test passed (joined, bodies, places, no crash)", smoke_ok, ""),
    ("the joined game sent its own weapons to the host", has(cl, r"own weapons went to the host: .*'wpn_revolver"), ""),
    ("the host has them", has(hl, r"player 1's own weapons: .*'wpn_revolver"), ""),
    ("the host made the new body with the joined player's weapons", has(h_new, r"the body for player 1 carries that player's own weapons: .*2:'wpn_revolver"), ""),
    ("the joined PC made it the same way", has(cl, r"the body of player 1 is made with that player's own weapons"), ""),
    ("the new body carries a revolver", "'wpn_revolver" in new_body, new_body[30:200]),
    ("every weapon of the new body has the joined player's 2 rounds", bool(mags) and all(m == "2" for m in mags), ",".join(mags)),
]
if reload:
    checks += [("the joined player fired the revolver (fewer than 2 rounds in it after)", after_shot is not None and after_shot < 2, str(after_shot))]
else:
    checks += [("the host threw its own revolver away", has(hl, r"the weapon of slot 2 is [0-9A-F]+: taken out") and not has(hl, r"slot 2 is FFFF"), ""),
               ("the host itself has no revolver on the new level", has(h_new, r"weapons: lab: written") and not has(h_new, r"weapons: lab: written .*'wpn_revolver"), "")]
if reload:
    print(shots(client, os.path.join(REPO, "re", "shots", "ownweapons"), gain=1.6, gamma=0.8))
failed = 0
for n, (what, ok, detail) in enumerate(checks, 1):
    print("%2d  %-4s %s%s" % (n, "ok" if ok else "FAIL", what, ("   [" + detail + "]") if detail else ""))
    failed += not ok
print("RESULT: %s" % ("PASS (%d checks)" % len(checks) if not failed else "FAIL (%d of %d)" % (failed, len(checks))))
sys.exit(1 if failed else 0)
