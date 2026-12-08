#include "mod/mode.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "common/log.h"
#include "mod/game.h"
#include "mod/link.h"
#include "mod/patch.h"
#include "mod/triggers.h"

// "Civil mode" (actions/player/civil mode, class exe+B5C020): the weapon is put away and some of the player's
// actions are forbidden (the block's 22 marks from +104) - a station, a talk, a scene with the hands free. Its "on"
// (exe+408B3C (block)) and "off" (exe+408C70 (block)) act on the player the game's input acts for: each PC's script
// puts its own player into it.
// A joined player's body is made in the middle of things: the level's script on that PC comes from the host's save,
// where the mode was switched on long ago, and never switches it on for the new body. In the host's scene - the
// talk on the handcar of l03 - the host's hands were free and the joined player sat there with the weapon up, the
// sight and the reload hint on the screen (the lab, 2026-11-30).
// So the host tells which of the level's civil mode blocks its own player is in (by the block's place in the order
// they were made, counted from the last one: a joined game makes the level's blocks and then, the live ones, those
// of the host's save), and a joined player's NEW body is put into the same block's mode on its own PC. After that
// the PC's own script rules, as before (a zone's step in or out, the scene's end). If the mode the mod gave is
// still on when the host's goes off and this PC's script has not touched it, it is taken off too.
// A scene both PCs' scripts start may also be ended by the host's alone: in the vision of l03 each PC's script
// put its own player into the mode, but only the host's took it off - the joined player sat out the next fight
// with its weapon away (the lab, 2026-12-04). So when the host's player leaves civil mode and this PC's player is
// in it by the same scene - the very block (by the same place in the order), or one its own script switched on
// within kSameSceneMs of the host's (the vision's blocks are not at the same place on the two PCs) - and this PC's
// script has not followed within a few seconds, the mod takes this PC's player out of it too.
namespace mode {
namespace {

constexpr uintptr_t kCivilClass = 0xB5C020, kCivilMade = 0x4662B0, kCivilOn = 0x408B3C, kCivilOff = 0x408C70;
constexpr uintptr_t kInput = 0xD01EA8;

Config g_cfg;
using BlockFn = int64_t (*)(uint8_t*);
BlockFn g_made = nullptr, g_on = nullptr, g_off = nullptr;

std::vector<uint8_t*> g_blocks;  // in the order they were made (main thread)
ULONGLONG g_made_at = 0;
void* g_level = nullptr;

uint8_t* g_own = nullptr;       // the block this PC's player is in civil mode by (nullptr: not in it)
bool g_own_by_mod = false;      // ... and the mod put it there
bool g_by_mod_now = false;      // inside the mod's own call
uint8_t* g_mute = nullptr;      // the block whose outputs are held back for a moment
ULONGLONG g_mute_until = 0;

// the host: what it said last
int g_said = -2, g_said_peers = -1;
ULONGLONG g_said_at = 0;
// a joined game: what the host said last (from_end 0xFFFF: its player is not in civil mode), and this PC's body
bool g_host_known = false;
uint16_t g_host_total = 0, g_host_from_end = 0xFFFF;
uint8_t* g_body = nullptr;
ULONGLONG g_body_since = 0;
bool g_followed = false;
int g_told = 0;
uint16_t g_host_was = 0xFFFF;   // the host's block (from the end) while its player was in civil mode
uint8_t* g_leave = nullptr;     // this PC's block to leave with the host's ...
ULONGLONG g_leave_at = 0;       // ... at this time, unless this PC's script has done it
constexpr ULONGLONG kFollowOffMs = 3000, kSameSceneMs = 10000;
ULONGLONG g_own_on_at = 0;      // when this PC's script last switched its player's mode on
ULONGLONG g_host_on_at = 0;     // when the host's player last went into it (as told)

int my_slot() { return game::ref<int>(game::kNetLocalPlayer); }
bool in_session() {
  return game::ref<uintptr_t>(game::kNetHost) > 1 && game::ref<uint8_t>(game::kNetGame) && my_slot() >= 0 && link::peers() > 0;
}
uint8_t* own_body() {
  uint8_t* level = game::ref<uint8_t*>(game::kLevel);
  return level ? *reinterpret_cast<uint8_t**>(level + game::kLevelControlled) : nullptr;
}
// (the block's "on" acts on the body the game's input acts for)
bool input_is(uint8_t* body) {
  uint8_t* input = game::ref<uint8_t*>(kInput);
  return input && body && *reinterpret_cast<uint8_t**>(input + 56) == body;
}

bool alive(const uint8_t* block) {
  return block && !IsBadReadPtr(block, 0x140) && *reinterpret_cast<const uintptr_t*>(block) == game::at(kCivilClass);
}

std::vector<uint8_t*> live() {
  std::vector<uint8_t*> out;
  for (uint8_t* b : g_blocks)
    if (alive(b)) out.push_back(b);
  return out;
}

// (the lab) how the body stands: its list of civil mode requests (+5576, 24 bytes each, their count the word at
// +5586), the marks +5570 / +5592, the thing in its hands (+5976, a handle) and whether that one is "put away"
// (its +1152 object's +32, bit 0x40).
std::string stand(uint8_t* body) {
  if (!body) return "no body";
  char s[200];
  uint8_t** h = *reinterpret_cast<uint8_t***>(body + 5976);
  uint8_t* item = h && *h ? *h - game::kEntityHandle : nullptr;
  const uint8_t* name = item ? *reinterpret_cast<uint8_t* const*>(item + game::kEntityName) : nullptr;
  snprintf(s, sizeof(s), "civil requests %u, +5570 %u, +5592 %u, in the hands %X '%s'", *reinterpret_cast<uint16_t*>(body + 5586), body[5570],
           body[5592], item ? *reinterpret_cast<uint16_t*>(item + game::kEntityId) : 0xFFFF,
           name ? reinterpret_cast<const char*>(name) + 0x14 : "-");
  return s;
}

int64_t on_made(uint8_t* block) {
  int64_t r = g_made(block);
  ULONGLONG now = GetTickCount64();
  void* level = game::ref<void*>(game::kLevel);
  if (now - g_made_at > 3000 && level != g_level) {  // another level's blocks (made in one go)
    g_blocks.clear();
    g_own = nullptr;
    g_own_by_mod = false;
    g_level = level;
  }
  g_made_at = now;
  g_blocks.erase(std::remove(g_blocks.begin(), g_blocks.end(), block), g_blocks.end());
  g_blocks.push_back(block);
  return r;
}

int64_t on_on(uint8_t* block) {
  if (triggers::others_own(block)) {  // another player's body's own script: its "on" would take this PC's player's weapon away
    if (g_told++ < 260) LOGI("mode: civil mode ON by the own script of another player's body: not this PC's player's");
    return 0;
  }
  g_own = block;
  g_own_by_mod = g_by_mod_now;
  if (!g_by_mod_now) g_own_on_at = GetTickCount64();
  if (g_cfg.lab && g_told++ < 260) {
    std::string by;  // (the lab: who switched it on - the callers, as RVAs of the exe)
    void* frames[12] = {};
    USHORT n = RtlCaptureStackBackTrace(1, 12, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
      uintptr_t f = reinterpret_cast<uintptr_t>(frames[i]);
      char one[24];
      snprintf(one, sizeof(one), f >= game::at(0) && f < game::at(0) + game::kSizeOfImage ? " +%llX" : " mod",
               static_cast<unsigned long long>(f - game::at(0)));
      by += one;
    }
    LOGI("mode: civil mode ON for this PC's player%s; before: %s; by%s", g_by_mod_now ? " (by the mod: the host's)" : " (the level's script)",
         stand(own_body()).c_str(), by.c_str());
  }
  int64_t r = g_on(block);
  if (g_cfg.lab && g_told < 260) LOGI("mode:   after: %s", stand(own_body()).c_str());
  return r;
}

int64_t on_off(uint8_t* block) {
  g_own = nullptr;
  g_own_by_mod = false;
  if (g_cfg.lab && g_told++ < 260) LOGI("mode: civil mode OFF for this PC's player%s", g_by_mod_now ? " (by the mod: the host's)" : " (the level's script)");
  return g_off(block);
}

void on_note(int, const uint8_t* data, size_t size) {
  if (size < 4 || my_slot() <= 0) return;
  memcpy(&g_host_total, data, 2);
  memcpy(&g_host_from_end, data + 2, 2);
  g_host_known = true;
}

void call(BlockFn fn, uint8_t* block) {
  g_mute = block;
  g_mute_until = GetTickCount64() + 6000;
  g_by_mod_now = true;
  fn(block);
  g_by_mod_now = false;
}

void host_tick() {
  if (g_own && !alive(g_own)) g_own = nullptr;
  std::vector<uint8_t*> blocks = live();
  int from_end = 0xFFFF;
  for (size_t i = 0; g_own && i < blocks.size(); ++i)
    if (blocks[i] == g_own) from_end = static_cast<int>(blocks.size() - 1 - i);
  ULONGLONG now = GetTickCount64();
  int peers = link::peers();
  if (from_end == g_said && peers == g_said_peers && now - g_said_at < 3000) return;
  uint16_t note[2] = {static_cast<uint16_t>(blocks.size()), static_cast<uint16_t>(from_end)};
  if (!link::send(link::kCivil, note, sizeof(note), true)) return;
  if (from_end != g_said && g_told++ < 60)
    LOGI("mode: this player is %s (the joined games are told)", from_end == 0xFFFF ? "not in civil mode" : "in civil mode");
  g_said = from_end, g_said_peers = peers, g_said_at = now;
}

void joined_tick() {
  uint8_t* body = own_body();
  ULONGLONG now = GetTickCount64();
  if (body != g_body) {  // a new body: it starts as the host's player is
    g_body = body;
    g_body_since = now;
    g_followed = false;
    g_host_known = false;  // (what the host says from now on)
    g_host_was = 0xFFFF;
    g_leave = nullptr;
  }
  if (!body || !g_host_known) return;
  if (g_own && !alive(g_own)) g_own = nullptr, g_own_by_mod = false;
  std::vector<uint8_t*> blocks = live();
  bool host_on = g_host_from_end != 0xFFFF;
  // The host leaving a block this PC's player is in by its own script: looked at even while the game's input acts
  // for something else (the vision of l03 takes it from the body for its whole length).
  if (g_followed) {
    if (!host_on && g_host_was != 0xFFFF && g_own && !g_own_by_mod && !g_leave) {
      size_t at = blocks.size();
      for (size_t i = 0; i < blocks.size(); ++i)
        if (blocks[i] == g_own) at = i;
      bool same_block = at < blocks.size() && blocks.size() - 1 - at == g_host_was;
      ULONGLONG apart = g_own_on_at > g_host_on_at ? g_own_on_at - g_host_on_at : g_host_on_at - g_own_on_at;
      bool same_time = g_own_on_at && g_host_on_at && apart <= kSameSceneMs;
      if (same_block || same_time) {
        g_leave = g_own;
        g_leave_at = now + kFollowOffMs;
        LOGI("mode: the host's player has left civil mode; this player is in it by the same scene (%s): it follows in %llu s unless its "
             "own script does", same_block ? "the same block" : "switched on together", kFollowOffMs / 1000);
      } else if (g_told++ < 260) {
        LOGI("mode: the host's player has left its civil mode block (%u from the end), this player is in another (%d of %zu), "
             "switched on %llu s apart: left as it is",
             static_cast<unsigned>(g_host_was), at < blocks.size() ? static_cast<int>(blocks.size() - 1 - at) : -1, blocks.size(), apart / 1000);
      }
    }
    if (host_on && g_host_was == 0xFFFF) g_host_on_at = now;
    g_host_was = host_on ? g_host_from_end : 0xFFFF;
    if (g_leave && (host_on || g_own != g_leave || !alive(g_leave))) g_leave = nullptr;  // back in it / done here
  }
  if (!input_is(body) || now - g_body_since < 1000) {
    static ULONGLONG told_at = 0;
    if (g_leave && now >= g_leave_at && now - told_at > 10000 && g_told++ < 260) {
      told_at = now;
      LOGI("mode: this player is to leave the scene's civil mode with the host's, but the game's input is not on its body yet");
    }
    return;
  }
  if (!g_followed) {
    if (host_on && blocks.size() < g_host_total) return;  // (not the same level yet)
    g_followed = true;
    g_host_was = host_on ? g_host_from_end : 0xFFFF;
    if (host_on && !g_own) {
      uint8_t* block = g_host_from_end < blocks.size() ? blocks[blocks.size() - 1 - g_host_from_end] : nullptr;
      if (block) {
        call(g_on, block);
        // (the mod's call goes past on_on: what it gave is remembered here - up to 0.5.4 it was not, and the branch
        // "the mode the mod gave goes with the host's" never ran: a player who came in during the host's opening
        // scene stayed with the weapon away after it, and could not turn the prologue's wheel - the lab, 2026-12-05)
        g_own = block;
        g_own_by_mod = true;
        LOGI("mode: the host's player is in civil mode (a scene, a station): this player's new body is put into it too");
      }
    }
    return;
  }
  if (!host_on && g_own && g_own_by_mod) {  // the mode the mod gave goes with the host's
    uint8_t* block = g_own;
    call(g_off, block);
    g_own = nullptr, g_own_by_mod = false;  // (the mod's call goes past on_off)
    LOGI("mode: the host's player has left civil mode: this player's, given by the mod, is taken off too");
  }
  // (the "off" acts on the body the game's input acts for: only once the input is the body's again)
  if (g_leave && now >= g_leave_at) {
    uint8_t* block = g_leave;
    g_leave = nullptr;
    call(g_off, block);
    g_own = nullptr, g_own_by_mod = false;  // (the mod's call goes past on_off)
    LOGI("mode: the host's player has left the scene's civil mode and this PC's script did not: this player is taken out of it too");
  }
}

}  // namespace

bool settled() {
  if (!g_on || !in_session() || my_slot() <= 0) return true;
  uint8_t* body = own_body();
  return body && body == g_body && g_followed;
}

// (the body's own list of civil mode requests: the mode the mod gives goes by the game's "on" past the hook above)
bool own_civil() {
  uint8_t* body = own_body();
  return body && *reinterpret_cast<uint16_t*>(body + 5586) > 0;
}

void leave_body_scene() {
  uint8_t* body = own_body();
  if (!g_off || !g_own || !alive(g_own) || !body || triggers::holder_of(g_own) != body) return;
  LOGI("mode: this PC's player is raised: out of the civil mode its own body's scene put it in");
  call(g_off, g_own);
}

bool muted(const uint8_t* output) {
  return g_mute && output >= g_mute && output < g_mute + 0x200 && GetTickCount64() < g_mute_until;
}

void install(const Config& cfg) {
  g_cfg = cfg;
  if (cfg.net_mode == Config::NetMode::Off || !cfg.net_civil) return;
  patch::hook("civil mode block made", game::at(kCivilMade), reinterpret_cast<void*>(&on_made), reinterpret_cast<void**>(&g_made));
  patch::hook("civil mode on", game::at(kCivilOn), reinterpret_cast<void*>(&on_on), reinterpret_cast<void**>(&g_on));
  patch::hook("civil mode off", game::at(kCivilOff), reinterpret_cast<void*>(&on_off), reinterpret_cast<void**>(&g_off));
  link::on(link::kCivil, &on_note);
}

void tick() {
  if (g_cfg.lab && g_on) {  // (the lab: the body's standing every 5 s)
    static ULONGLONG told_at = 0;
    ULONGLONG now = GetTickCount64();
    if (now - told_at > 5000 && own_body() && g_told < 200) {
      told_at = now;
      ++g_told;
      LOGI("mode: lab: %s", stand(own_body()).c_str());
    }
  }
  if (!g_on || !in_session()) {
    if (g_on && !game::ref<void*>(game::kLevel)) g_body = nullptr;
    return;
  }
  if (my_slot() == 0) host_tick();
  else joined_tick();
}

}  // namespace mode
