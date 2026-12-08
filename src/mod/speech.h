// What the characters say is heard on every PC (0.5.6, [net] speech).
//
// A character's line is a script block "actions/entity/play sound" (class exe+B82F00) firing on that character:
// the block's per-target step (exe+6D8220, its vtbl + 0x198) asks the entity to play the block's sound (entity
// vtbl + 0xB98, FaceFX for a person). The chains that fire Miller's lines on l00_intro start from his own steps
// (he came to a point, the player came near) - on the host. A joined game's Miller runs "as a client" on the host's
// records and its chain never gets there: the friend heard almost nothing (the real game of 2026-12-06; the lab:
// the host said miller_1, _2, _5, the joined game none of them - also with the 0.5.5 additions off, so 0.5.4 was the
// same).
//
// The host tells which block played on which entity (not a player's body or what it carries); a joined game plays
// the same block's sound on its copy of that entity - a moment later, and not at all when its own script plays it
// too (then the line comes from its own chain, as it did before).
#pragma once
#include "mod/config.h"

namespace speech {

void install(const Config& cfg);

// Once a frame (net.cpp's tick).
void tick();

}  // namespace speech
