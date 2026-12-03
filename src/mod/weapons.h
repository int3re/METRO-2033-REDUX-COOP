// A joined player's own weapons (0.5.1).
//
// Every body the host gives a joined player is a copy of the host's own player, weapons included: at a level
// change, after a reload of the last checkpoint, at every new join the joined player's guns were the host's
// again. The game makes every new thing at run time as a copy: the clone writes the original into a stream of
// bytes (exe+686DB0) and makes the copy from that stream. So:
//  - a joined game writes its own player's weapons (each with its parts - a sight, a silencer...) the same way
//    into bytes, every few seconds, and sends them to the host when they change (link kWeapons; a file keeps
//    them for the next game);
//  - when the host makes that player's next body, the entries of the host's own weapons in the body's clone
//    list are given to the joined player's weapons instead, and the host tells every PC (kWeaponsUse) which
//    entry carries which bytes; every PC makes the copies from those bytes instead of from the host's weapons.
// The copies' ids, their parents and their place in the inventory follow the clone as before.
#pragma once
#include <cstdint>

#include "mod/config.h"

namespace weapons {

void install(const Config& cfg);

// A joined game, main thread, about once a second: `body` is the body this PC's player controls, handed over
// (its weapons are this player's: they came with this player's own data, or the player has none yet, or the
// player has changed a weapon since the body came).
void keep(uint8_t* body);
// A joined game, main thread, ~10 times a second, with or without a body: the player's own weapons go to the host
// as soon as it is connected (the first body of a game is made with them too).
void joined_tick();
// A joined game: a new body of this PC's player is here (its weapons are remembered as they came).
void body_ready(uint8_t* body);

// The host, spawn_body: the clone list of a body for `slot` ({source, copy, parent} x n, the body last). The
// entries of the host's weapons are given to that player's own weapons; returns the list's new size.
uint16_t body_list(int slot, uint16_t* data, uint16_t n);
// Every PC, around the spawn event of a player's body (the event's slot).
void spawn_begin(int slot);
void spawn_end(int slot);
// While a body is made: the inventory slot of a copy made from a joined player's own data (false: not one).
bool copy_slot(uint16_t copy, int* slot);
// The host: the player of `slot` has left (their weapons are not given to whoever comes next).
void forget(int slot);

// The lab.
void lab_capture();          // "!wcap": write this PC's player's weapons now and log them
void lab_magazine(int n);    // "!wmag <n>": the rounds in the magazine of every weapon of this PC's player
void lab_give(int slot);     // "!wset <slot>": the set this PC wrote last is the one of player `slot` (one copy)
uint16_t lab_weapon(int slot);  // the id of this PC's player's weapon in an inventory slot (FFFF: none)
void lab_log(uint8_t* body, const char* why);  // the weapons a body carries

}  // namespace weapons
