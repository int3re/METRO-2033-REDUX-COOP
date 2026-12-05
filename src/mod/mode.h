// The player's "civil mode" in a session: a new body of a joined player starts in the mode the host's player is in.
#pragma once
#include <cstdint>

#include "mod/config.h"

namespace mode {

void install(const Config& cfg);
// Main thread, every tick.
void tick();
// The signal hook asks: is this output one of a block the mod switched on itself a moment ago? (Its "done" must not
// run the story's next step once more.)
bool muted(const uint8_t* output);
// A joined game: whether this PC's player's new body has been put into the host's mode (or the host's mode is
// known to be none) - before that it is not known whether the body may take a weapon into its hands.
bool settled();
// This PC's player is in civil mode now (the mod's or the level script's).
bool own_civil();
// This PC's player was raised: out of the civil mode its own body's script put it in (a choke's scene puts the
// weapon away and nothing takes it out again when the death menu is not shown).
void leave_body_scene();

}  // namespace mode
