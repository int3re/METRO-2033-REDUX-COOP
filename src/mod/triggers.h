// The level's "the player did it" triggers on a PC whose body came after the level's script started.
//
// A trigger of the level's script that waits for something the player does - "triggers/player/gasmask" (the gas
// mask put on), nightvision, the torch, the active item, out of filters, the player busy, ... - is not asked when
// it happens: when the script turns it on (its vtbl + 0x30, from the block's "on" exe+703340 and when a level is
// loaded with it on) it writes itself into a list on the body of the player, and the body calls that list. The
// body is the one this PC controls at that moment (exe+4B6860 / exe+4B68FC: the block's own entity if it names
// one, else the level's player; exe+444224: the script's player, this PC's body in a session).
//
// A joined game runs the level's script before its body is there (the host makes the body once the level runs):
// every such trigger that is on from the start was written into nothing and never fires on that PC. On l00_intro
// the friend could not go out of the door the script opens when the player has put the gas mask on (0.5.4, the
// real game of 2026-12-05). A new body (the joined player died, joined again) has the same gap: the triggers sit
// on the old one.
//
// Here every such "write into the body's list" is remembered with the body it went to; when the body this PC
// controls is another one, each remembered trigger that is still on is written into the new body's list.
// [net] player_triggers.
#pragma once
#include <cstdint>

#include "mod/config.h"

namespace triggers {

void install(const Config& cfg);

// Once a frame (net.cpp's tick): the body this PC controls is looked at.
void tick();

// The entity a script block belongs to (its script's holder): a player's body for the body's own scripts (each
// body has three - the gas mask, the filters, the suffocation), the level's things otherwise. Null if unknown.
uint8_t* holder_of(uint8_t* block);
// A player's body (the player entity's class).
bool is_body(const uint8_t* e);
// The block is in the own script of a player's body other than the one this PC controls (a network game only):
// another player's copy here, or this PC's next body before it is handed over.
bool others_own(uint8_t* block);
// The block is in the own script of the body of another player's slot (a network game only).
bool another_players(uint8_t* block);

}  // namespace triggers
