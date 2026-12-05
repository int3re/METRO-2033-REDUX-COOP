// A way the host's story opened is open on every PC.
//
// A level keeps the player out of where the story has not come yet with restrictors ("res_*" entities) that the
// script block "actions/player/restrictor obstacle" makes solid for the player (its activate exe+4093E4: entity
// +512 |= 0x10000, then exe+72AD90(e, 1), the physics shell on) and lets through again (its deactivate exe+409490:
// the bit off, exe+72AD90(e, 0)); nothing else calls exe+72AD90. Which chain lets one through is the level's own:
// on l00_intro "res_mel_door_obstacle" in the hall door goes when Miller's scene opens that door - on the host. A
// joined game's Miller runs "as a client" on the host's records, its script never gets there: the friend saw the
// door open and walked into nothing (0.5.4, the real game of 2026-12-05).
//
// Here the host tells the joined games every restrictor its script lets through (and one it makes solid again);
// a joined game lets its own copy through too, and while the host has it open, its own script does not make it
// solid. A joined game asks for the host's list once its level runs and it has a body. Only ways the host opens
// go to the others: a way a script closes (behind the team, in front of one player) stays each PC's own.
#pragma once
#include "mod/config.h"

namespace ways {

void install(const Config& cfg);

// Once a frame (net.cpp's tick).
void tick();

// The lab: "!obstacle <id> [0 | 1]": logs a restrictor's state, or does to it what the restrictor block does.
void lab_obstacle(unsigned id, int on);

}  // namespace ways
