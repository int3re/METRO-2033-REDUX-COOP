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

}  // namespace mode
