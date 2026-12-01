// The mod's words written on the main menu's desk the way the game writes its own (НАСТРОЙКИ on the radio, НОВАЯ
// ИГРА on the sheet in the typewriter): an item of the HUD's "3D text" list.
#pragma once
#include <string>

#include "mod/config.h"

namespace desktext {

void install(const Config& cfg);
// Main thread, every tick while the label is to stand. The two lines (UTF-8) are written on the desk; lit while
// `hot`. False when the desk's own words are not there (yet) to take the look from: nothing is written then.
bool show(const std::string& text, const std::string& hint, bool hot);
// Main thread. The lines are taken off (nothing happens when they are not there).
void hide();
// The middle of the thing the words are written on, in the world (for the pointer); false when nothing is written.
bool centre(float* x, float* y, float* z);
// The lab: "!desk3d x y z yaw pitch roll size line_up hint_down hint_size [lit]" - the place (world), the turn
// (degrees) and the sizes, tried in a running game.
void lab_place(const char* args);

}  // namespace desktext
