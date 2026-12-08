#include "mod/drive.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/log.h"
#include "mod/engine.h"
#include "mod/game.h"
#include "mod/hud.h"
#include "mod/link.h"
#include "mod/loot.h"
#include "mod/motions.h"
#include "mod/net.h"
#include "mod/patch.h"
#include "mod/players.h"
#include "mod/revive.h"
#include "mod/triggers.h"

namespace net {
uint8_t* entity_by_id(uint16_t id);
int chain_owner(const uint8_t* block);
void tag_chain(uint8_t* block, int slot);
void fire_as(uint8_t* output, int slot);
void fire_as_with_signals(uint8_t* output, int slot);
int lab_use_block_index(const uint8_t* block, int* count);
}  // namespace net

namespace drive {
namespace {

// --- the game ------------------------------------------------------------------------------------------------
// "actions/entity/play motion control": made by exe+6D7330 (0x13C bytes). + 32 the list of its targets (the things
// it moves), + 264 / + 272 the motions forwards / backwards, + 300 float speed (acc multiplies it by + 304, decc
// divides by + 308). Its inputs are {object, function} slots; the functions (one each, exe+486D0 ...) put the
// command into the script's job queue or change the speed. Its outputs: fwd_end at + 168, bwd_end + 200,
// pause_end + 232, fired by the delegates the motion calls at its end (exe+488F0, +48950, +489B0).
constexpr uintptr_t kClass = 0xBE8A80;
constexpr uintptr_t kMade = 0x6D7330;
constexpr size_t kTargets = 32;
constexpr uintptr_t kCommandFns[] = {0x486D0, 0x48730, 0x48790, 0x487F0, 0x48850, 0x488A0};
const char* const kCommandNames[] = {"fwd", "pause", "bwd", "stop", "acc", "decc"};
constexpr int kCommands = 6;
constexpr uintptr_t kEndFns[] = {0x488F0, 0x48950, 0x489B0};
constexpr size_t kEndOutputs[] = {168, 200, 232};
const char* const kEndNames[] = {"fwd_end", "bwd_end", "pause_end"};
constexpr uintptr_t kTargetCount = 0x705F30;   // unsigned (list*, 0)
constexpr uintptr_t kTargetAt = 0x706030;      // (handle** out, list*, unsigned i, 0, 0): a counted reference
constexpr uintptr_t kHandleDrop = 0x7F00;      // (handle**)
// The game's input (object at exe+D01EA8): vtbl + 0x148 gives an action to every listener (the level script's
// "triggers/player/input": action, flags 1 pressed / 2 let go, the player's handle) and then to the player;
// vtbl + 0x158 = exe+3E7CF0: is the action's key down now (a trigger asks it when it starts).
constexpr uintptr_t kInput = 0xD01EA8;
constexpr size_t kInputGive = 0x148;
constexpr uintptr_t kActionDown = 0x3E7CF0;

#pragma pack(push, 1)
struct DriveNote {
  uint8_t slot;        // the player whose use it is
  uint8_t command;     // 0 fwd, 1 pause, 2 bwd, 3 stop, 4 acc, 5 decc
  uint8_t n;           // how many target ids follow
  uint16_t ids[4];     // the block's targets, smallest first
  uint8_t from_end;    // which of the blocks on the same targets, counted from the one made last
  uint16_t motion;     // the first target's motion there before the command (0xFFFF: none)
  float time;          // ... and its time
};
struct BusyNote {
  uint8_t slot;
  uint8_t on;
  uint8_t n;
  uint16_t ids[4];
};
#pragma pack(pop)

Config g_cfg;
using BlockFn = void (*)(uint8_t*);
using MadeFn = uint8_t* (*)(uint8_t*);
using DownFn = int64_t (*)(void*, int64_t);
MadeFn g_made = nullptr;
BlockFn g_command[kCommands] = {};
BlockFn g_end[3] = {};
DownFn g_down = nullptr;
thread_local bool t_remote = false;  // the mod gives another PC's command here

std::vector<uint8_t*> g_blocks;  // the level's motion control blocks, in the order they were made
uint64_t g_block_at = 0;

struct Busy {
  int slot;
  uint64_t until;
};
std::unordered_map<uint16_t, Busy> g_busy;  // things other players are at
uint64_t g_slot_until[33] = {};             // per slot: until when its use goes on (its action, not a scene)

struct Mine {
  uint16_t ids[4] = {};
  int n = 0;
  bool on = false;
  uint64_t last = 0;   // the last sign of this player still being at it
  uint64_t sent = 0;
} g_mine;
uint64_t g_mine_end_at = 0;  // when a motion this player's hold drove came to its "fwd_end" (a held turn's gate open)

// A cabinet this PC's player opened: its chain makes the things in it takeable when the door has opened. In the lab
// it did not, now and then (4 runs of about 20, 2026-12-01): each time the copy had a long frame (0.35-0.5 s) right
// at the press - the door's motion was that far on before its "fwd" came - the door opened, but "set useful" never
// ran, and the player who had opened the cabinet could take nothing out of it. So 1.5 s after the door's "fwd_end"
// this player's own things in it are made takeable, as the chain does it (loot::open_for_this_player), if they are
// not yet; the log says when the chain had left them.
struct OwnOpen {
  uint16_t thing = 0xFFFF;
  uint64_t pressed_at = 0;
  uint64_t door_at = 0;  // its door's "fwd_end" (0: not yet)
} g_own_open;

std::atomic<unsigned> g_hold_action{0};
std::atomic<uint64_t> g_hold_until{0};
int g_told = 0;

int my_slot() { return game::ref<int>(game::kNetLocalPlayer); }

bool in_session() {
  return game::ref<uintptr_t>(game::kNetHost) > 1 && game::ref<uint8_t>(game::kNetGame) && my_slot() >= 0 && link::peers() > 0;
}

bool alive(const uint8_t* block) {
  return block && !IsBadReadPtr(block, 0x140) && *reinterpret_cast<const uintptr_t*>(block) == game::at(kClass);
}

// The ids of the things a block moves, smallest first (-1: the block cannot be read).
int targets(uint8_t* block, uint16_t* ids, int max) {
  __try {
    unsigned n = reinterpret_cast<unsigned (*)(uint8_t*, unsigned)>(game::at(kTargetCount))(block + kTargets, 0);
    int got = 0;
    for (unsigned i = 0; i < n && i < 16; ++i) {
      void* handle = nullptr;
      reinterpret_cast<void* (*)(void**, uint8_t*, unsigned, unsigned, unsigned)>(game::at(kTargetAt))(&handle, block + kTargets, i, 0, 0);
      uint8_t* target = handle ? *reinterpret_cast<uint8_t**>(handle) : nullptr;
      if (target && got < max) ids[got++] = *reinterpret_cast<uint16_t*>(target - game::kEntityHandle + game::kEntityId);
      if (handle) reinterpret_cast<void (*)(void**)>(game::at(kHandleDrop))(&handle);
    }
    for (int i = 1; i < got; ++i)
      for (int j = i; j > 0 && ids[j] < ids[j - 1]; --j) {
        uint16_t t = ids[j];
        ids[j] = ids[j - 1];
        ids[j - 1] = t;
      }
    return got;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -1;
  }
}

std::vector<uint8_t*> blocks_on(const uint16_t* ids, int n) {
  std::vector<uint8_t*> out;
  for (uint8_t* b : g_blocks) {
    if (!alive(b)) continue;
    uint16_t got[4];
    if (targets(b, got, 4) == n && !memcmp(got, ids, n * sizeof(uint16_t))) out.push_back(b);
  }
  return out;
}

const char* name_of(uint16_t id) {
  uint8_t* e = net::entity_by_id(id);
  const uint8_t* str = e ? *reinterpret_cast<uint8_t* const*>(e + game::kEntityName) : nullptr;
  return str ? reinterpret_cast<const char*>(str) + 0x14 : "?";
}

// Another player at one of these things now: its slot, else -1.
int busy_by(const uint16_t* ids, int n, uint64_t now) {
  for (int i = 0; i < n; ++i) {
    auto b = g_busy.find(ids[i]);
    if (b != g_busy.end() && b->second.until > now && b->second.slot != my_slot()) return b->second.slot;
  }
  return -1;
}

// A thing near the one this PC's player is at now (within 20 m): the wheel's gate is moved by a "motion control" the
// script gives commands to from the held key itself (exe+6FF530, "locker:on_input_def"), not in the use's chain.
bool near_mine(const uint16_t* ids, int n) {
  if (!g_mine.on || n <= 0) return false;
  for (int i = 0; i < n; ++i)
    for (int k = 0; k < g_mine.n; ++k)
      if (ids[i] == g_mine.ids[k]) return true;
  uint8_t* at = g_mine.n ? net::entity_by_id(g_mine.ids[0]) : nullptr;
  if (!at) return false;
  const float* a = reinterpret_cast<const float*>(at + game::kEntityPosition);
  for (int i = 0; i < n; ++i) {
    uint8_t* e = net::entity_by_id(ids[i]);
    if (!e) continue;
    const float* b = reinterpret_cast<const float*>(e + game::kEntityPosition);
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    if (dx * dx + dy * dy + dz * dz < 20.f * 20.f) return true;
  }
  return false;
}

void send_busy(bool on) {
  BusyNote note = {};
  note.slot = static_cast<uint8_t>(my_slot());
  note.on = on ? 1 : 0;
  note.n = static_cast<uint8_t>(g_mine.n);
  memcpy(note.ids, g_mine.ids, sizeof(note.ids));
  link::send(link::kBusy, &note, sizeof(note), true);
}

void mark_busy(int slot, const uint16_t* ids, int n, uint64_t until) {
  for (int i = 0; i < n; ++i) g_busy[ids[i]] = {slot, until};
  if (slot >= 0 && slot < 33 && g_slot_until[slot] < until) g_slot_until[slot] = until;
}

// --- the blocks ------------------------------------------------------------------------------------------------
uint8_t* on_made(uint8_t* block) {
  uint8_t* made = g_made(block);
  uint64_t now = GetTickCount64();
  if (now - g_block_at > 3000) g_blocks.clear();  // (a level's blocks are made in one go while it loads)
  g_block_at = now;
  if (made && g_blocks.size() < 4096) {
    for (size_t i = 0; i < g_blocks.size(); ++i)
      if (g_blocks[i] == made) {
        g_blocks.erase(g_blocks.begin() + static_cast<std::ptrdiff_t>(i));
        break;
      }
    g_blocks.push_back(made);
  }
  return made;
}

std::string stack(int skip, int count) {
  void* frames[16] = {};
  USHORT n = RtlCaptureStackBackTrace(skip, count, frames, nullptr);
  std::string s;
  for (USHORT i = 0; i < n; ++i) {
    uintptr_t a = reinterpret_cast<uintptr_t>(frames[i]);
    char one[24];
    if (a >= game::at(0) && a < game::at(0) + game::kSizeOfImage) snprintf(one, sizeof(one), " +%llX", static_cast<unsigned long long>(a - game::at(0)));
    else snprintf(one, sizeof(one), " mod");
    s += one;
  }
  return s;
}

void command(int c, uint8_t* block) {
  if (g_cfg.lab && g_told < 400 && alive(block)) {
    uint16_t lab_ids[4] = {};
    int ln = targets(block, lab_ids, 4);
    ++g_told;
    LOGI("drive lab: '%s' for block %p (%d: %s %X) chain %d%s, by%s", kCommandNames[c], static_cast<void*>(block), ln, ln > 0 ? name_of(lab_ids[0]) : "-",
         ln > 0 ? lab_ids[0] : 0, net::chain_owner(block), t_remote ? " (another PC's)" : "", stack(1, 8).c_str());
  }
  if (t_remote || !in_session() || !alive(block)) return g_command[c](block);
  int me = my_slot();
  int owner = net::chain_owner(block);
  uint16_t ids[4] = {};
  int n = targets(block, ids, 4);
  if (n < 0) n = 0;
  uint64_t now = GetTickCount64();
  int busy = busy_by(ids, n, now);
  if ((owner >= 0 && owner != me) || busy >= 0) {  // another player's thing now: its PC gives the commands
    if (g_told++ < 80)
      LOGI("drive: '%s' is player %d's now: this PC's own '%s' for it is left out", n ? name_of(ids[0]) : "?", owner >= 0 && owner != me ? owner : busy,
           kCommandNames[c]);
    return;
  }
  if (n == 0 || (owner != me && !near_mine(ids, n))) return g_command[c](block);  // the level's own script (each PC's)
  DriveNote note = {};
  note.slot = static_cast<uint8_t>(me);
  note.command = static_cast<uint8_t>(c);
  note.n = static_cast<uint8_t>(n);
  memcpy(note.ids, ids, sizeof(ids));
  note.from_end = 0xFF;
  std::vector<uint8_t*> same = blocks_on(ids, n);
  for (size_t i = 0; i < same.size(); ++i)
    if (same[i] == block) note.from_end = static_cast<uint8_t>(same.size() - 1 - i);
  uint16_t motion = 0xFFFF;
  float time = 0.f;
  if (!motions::time_of(ids[0], &motion, &time)) motion = 0xFFFF;
  note.motion = motion;
  note.time = time;
  g_command[c](block);
  for (int i = 0; i < n; ++i) motions::mark_driven(ids[i]);
  g_mine.last = now;
  bool sent = link::send(link::kDrive, &note, sizeof(note), true);
  if (g_told++ < 120)
    LOGI("drive: this player's '%s' for '%s' (%d thing%s; motion #%u at %.2f s)%s", kCommandNames[c], name_of(ids[0]), n, n == 1 ? "" : "s", note.motion,
         note.motion == 0xFFFF ? 0.f : note.time, sent ? ": the others are told" : "");
}

void cmd_fwd(uint8_t* b) { command(0, b); }
void cmd_pause(uint8_t* b) { command(1, b); }
void cmd_bwd(uint8_t* b) { command(2, b); }
void cmd_stop(uint8_t* b) { command(3, b); }
void cmd_acc(uint8_t* b) { command(4, b); }
void cmd_decc(uint8_t* b) { command(5, b); }
void (*const kCommandHooks[])(uint8_t*) = {cmd_fwd, cmd_pause, cmd_bwd, cmd_stop, cmd_acc, cmd_decc};

// The end of the motion: in another player's chain (its commands came from that PC), what the script does next
// is that player's chain here too - its scene blocks only finished, the story going on.
void end(int which, uint8_t* block) {
  int owner = in_session() && alive(block) ? net::chain_owner(block) : -1;
  if (g_cfg.lab && g_told < 400) {
    ++g_told;
    LOGI("drive lab: '%s' of block %p, chain %d", kEndNames[which], static_cast<void*>(block), owner);
  }
  if (owner < 0 || owner == my_slot()) {
    if (which == 0 && g_mine.on) g_mine_end_at = GetTickCount64();
    if (which == 0 && g_own_open.thing != 0xFFFF && !g_own_open.door_at && alive(block)) {
      uint16_t ids[4] = {};
      int n = targets(block, ids, 4);
      for (int i = 0; i < n; ++i)
        if (ids[i] == g_own_open.thing) g_own_open.door_at = GetTickCount64();
    }
    return g_end[which](block);
  }
  if (g_told++ < 120) LOGI("drive: '%s' of a thing player %d turns came here too: the story goes on in that player's chain", kEndNames[which], owner);
  net::fire_as(block + kEndOutputs[which], owner);
}

void end_fwd(uint8_t* b) { end(0, b); }
void end_bwd(uint8_t* b) { end(1, b); }
void end_pause(uint8_t* b) { end(2, b); }
void (*const kEndHooks[])(uint8_t*) = {end_fwd, end_bwd, end_pause};

// --- the messages ------------------------------------------------------------------------------------------------
void on_drive(int from, const uint8_t* data, size_t size) {
  DriveNote note;
  if (size < sizeof(note)) return;
  memcpy(&note, data, sizeof(note));
  if (my_slot() == 0 && from >= 1 && link::peers() > 1) link::send(link::kDrive, data, size, true);  // to the other joined games
  if (note.slot == static_cast<uint8_t>(my_slot()) || note.command >= kCommands || note.n == 0 || note.n > 4) return;
  uint64_t now = GetTickCount64();
  mark_busy(note.slot, note.ids, note.n, now + 4000);
  std::vector<uint8_t*> same = blocks_on(note.ids, note.n);
  uint8_t* block = nullptr;
  if (note.from_end < same.size()) block = same[same.size() - 1 - note.from_end];
  else if (!same.empty()) block = same.back();
  if (!block) {
    if (g_told++ < 120) LOGW("drive: player %d's '%s' for '%s': no such block here", note.slot, kCommandNames[note.command], name_of(note.ids[0]));
    return;
  }
  net::tag_chain(block, note.slot);
  for (int i = 0; i < note.n; ++i) motions::mark_driven(note.ids[i]);
  if (note.motion != 0xFFFF) motions::set_time(note.ids[0], note.motion, note.time);
  t_remote = true;
  g_command[note.command](block);
  t_remote = false;
  if (g_told++ < 120)
    LOGI("drive: player %d's '%s' for '%s' given here too (motion #%u at %.2f s there)", note.slot, kCommandNames[note.command], name_of(note.ids[0]),
         note.motion, note.motion == 0xFFFF ? 0.f : note.time);
}

void on_busy(int from, const uint8_t* data, size_t size) {
  BusyNote note;
  if (size < sizeof(note)) return;
  memcpy(&note, data, sizeof(note));
  if (my_slot() == 0 && from >= 1 && link::peers() > 1) link::send(link::kBusy, data, size, true);
  if (note.slot == static_cast<uint8_t>(my_slot()) || note.n > 4) return;
  uint64_t now = GetTickCount64();
  if (note.on) {
    mark_busy(note.slot, note.ids, note.n, now + 3500);
  } else {
    for (int i = 0; i < note.n; ++i) {
      auto b = g_busy.find(note.ids[i]);
      if (b != g_busy.end() && b->second.slot == note.slot) g_busy.erase(b);
    }
    if (note.slot < 33) g_slot_until[note.slot] = now + 1000;
  }
}

// --- the end of a held turn (0.5.5) ------------------------------------------------------------------------------
// The thing's own script (held by the wheel entity) turns its "open" motion over and over while the player holds:
// each turn's end gives a "logic/locker" (class exe+B89450) signal +48 - the next turn and the gate's "fwd". When the
// gate is fully open, its chain locks the lockers, and at the next turn's end a locker's activate (exe+4AF03C:
// signal +88) gives "done": the wheel's last motions, then the story (l00_intro: a zone of entity 1E00 - Miller goes
// through the gate). The other PCs only play the gate's commands and the wheel's motions - no turn ends there - so
// "done" never came: the host's Miller stood at the open gate asking to turn the wheel, until a later scene moved
// him on at once (the real game of 2026-12-05; the lab: he goes through after the host's own turn, stays after the
// joined player's). Now the PC whose player turns the thing tells the others which locker of the thing's script gave
// "done" (by its place among that script's lockers, from the last made: a joined game makes the level's blocks
// twice); they give the same signal as that player's chain.
constexpr uintptr_t kLockerClass = 0xB89450, kLockerMade = 0x46AF94, kLockerActivate = 0x4AF03C;
constexpr size_t kLockerDone = 88;

#pragma pack(push, 1)
struct LockerNote {
  uint8_t slot;     // the player who turned it
  uint16_t holder;  // the thing whose script it is
  uint32_t name;    // FNV-1a of the thing's name
  uint8_t from_end; // the locker's place among the thing's script's lockers, from the last made
};
#pragma pack(pop)

using LockerFn = uint8_t* (*)(uint8_t*);
LockerFn g_locker_made = nullptr, g_locker_activate = nullptr;
std::vector<uint8_t*> g_lockers;  // in the order they were made (main thread)
bool g_locker_remote = false;     // the mod gives another player's "done" now
uint16_t g_last_mine[4] = {};     // what this player was at last, and until when that still counts
int g_last_mine_n = 0;
uint64_t g_last_mine_until = 0;

uint32_t fnv(const char* s) {
  uint32_t h = 2166136261u;
  for (; *s; ++s) h = (h ^ static_cast<uint8_t>(*s)) * 16777619u;
  return h;
}

uint8_t* on_locker_made(uint8_t* block) {
  uint8_t* r = g_locker_made(block);
  if (g_lockers.size() > 8192) g_lockers.erase(g_lockers.begin(), g_lockers.begin() + 4096);
  g_lockers.push_back(block);
  return r;
}

// The live lockers of the thing's script, in the order they were made.
std::vector<uint8_t*> lockers_of(uint8_t* holder) {
  std::vector<uint8_t*> out;
  for (uint8_t* b : g_lockers)
    if (!IsBadReadPtr(b, 0x100) && *reinterpret_cast<uintptr_t*>(b) == game::at(kLockerClass) && triggers::holder_of(b) == holder)
      out.push_back(b);
  return out;
}

bool turned_by_me(uint16_t id) {
  if (mine(id)) return true;
  if (GetTickCount64() >= g_last_mine_until) return false;
  for (int k = 0; k < g_last_mine_n; ++k)
    if (g_last_mine[k] == id) return true;
  return false;
}

uint8_t* on_locker_activate(uint8_t* block) {
  if (!g_locker_remote && g_cfg.net_drive && in_session()) {
    uint8_t* holder = triggers::holder_of(block);
    uint16_t id = holder && !IsBadReadPtr(holder + game::kEntityId, 2) ? *reinterpret_cast<uint16_t*>(holder + game::kEntityId) : 0xFFFF;
    // only the "done" of a held turn: it comes at the end of the turn after the gate the hold drove is fully open
    // (a lever's lockers give theirs inside its use, which every PC plays itself - 0.5.5's first try sent those
    // too and pulled the other player to the lever); one per thing
    static uint16_t told_id = 0xFFFF;
    static uint64_t told_at = 0;
    uint64_t now = GetTickCount64();
    bool after_end = g_mine_end_at && now - g_mine_end_at < 8000;
    if (id != 0xFFFF && after_end && !(told_id == id && now - told_at < 10000) && net::entity_by_id(id) == holder && turned_by_me(id)) {
      told_id = id;
      told_at = now;
      std::vector<uint8_t*> all = lockers_of(holder);
      auto at = std::find(all.begin(), all.end(), block);
      if (at != all.end()) {
        LockerNote note = {static_cast<uint8_t>(my_slot()), id, fnv(name_of(id)), static_cast<uint8_t>(all.end() - at - 1)};
        link::send(link::kLockerDone, &note, sizeof(note), true);
        LOGI("drive: this player's turn of '%s' is done (its locker %d from the last of %zu): the others are told", name_of(id),
             note.from_end, all.size());
      }
    }
  }
  return g_locker_activate(block);
}

void on_locker_done(int from, const uint8_t* data, size_t size) {
  LockerNote note;
  if (size < sizeof(note)) return;
  memcpy(&note, data, sizeof(note));
  if (my_slot() == 0 && from >= 1 && link::peers() > 1) link::send(link::kLockerDone, data, size, true);  // to the other joined games
  if (note.slot == static_cast<uint8_t>(my_slot())) return;
  uint8_t* holder = net::entity_by_id(note.holder);
  if (!holder || fnv(name_of(note.holder)) != note.name) {
    LOGW("drive: player %d's turn of %X is done, but this PC has no such thing", note.slot, note.holder);
    return;
  }
  std::vector<uint8_t*> all = lockers_of(holder);
  if (note.from_end >= all.size()) {
    LOGW("drive: player %d's turn of '%s' is done, but its script here has %zu lockers (no %d-th from the last)", note.slot,
         name_of(note.holder), all.size(), note.from_end);
    return;
  }
  uint8_t* block = all[all.size() - 1 - note.from_end];
  LOGI("drive: player %d's turn of '%s' is done: given here too, as that player's chain", note.slot, name_of(note.holder));
  g_locker_remote = true;
  net::fire_as_with_signals(block + kLockerDone, note.slot);
  g_locker_remote = false;
}

// --- this player's Use button, for the log -----------------------------------------------------------------------
// (2026-11-28 on 0.4.6: the friend's game logged no use of his own at all - did his presses reach the game? The lab
// cannot press Use at a thing. A line per press, the first ones of a session; "a thing was used here" follows it
// when the press used something.)
constexpr uintptr_t kGiveAction = 0x3E7A00;  // BOOL8 (input*, action, flags 1 pressed / 2 let go, 0, handle** player, 0)
using GiveActionFn = int64_t (*)(void*, unsigned, unsigned, unsigned, void*, int);
GiveActionFn g_give_action = nullptr;
int g_presses = 0;

// What Use acts on: the player's search for the thing in front (exe+3AE740, every update of the player) fills
// +0x10A8 (+4264, a handle; saved as "_nearest_item"); it does not run while the byte +4945 is set ("friend mode"
// sets it, exe+409390 / exe+4093B4; the player's state carries it - and a joined player's body is a copy of the
// host's). The game's input acts for the body [exe+D01EA8]+56.
// The search gives up at once (no thing in front at all) when the player is "busy" (the object at +2928, its
// vtbl+136 asked (1, 1) - the search's own question) or stands on a ladder (+4760, a handle; the saved player
// state's "_ladder" - a joined player's body is made from the host's state). Its last list of things near the
// player: +4744, their count the word at +4754.
constexpr size_t kNoSearch = 4945, kInFront = 0x10A8, kBusyState = 2928, kLadder = 4760, kNearCount = 4754;
// A NEW thing in front is not kept at once: the search puts off a call by 5 frames (exe+1F3CB0, it only writes 2
// here) and marks +4008 = 1; the next search after it (2) keeps the thing at +4264 and clears the mark.
constexpr size_t kChangeWait = 4008;

// What the player looks at (+4256, a handle) goes to the body's look listeners (exe+287110 (body, handle*): its
// list +5368, their count the word at +5378): the level's "the player looked at it" triggers (class +B7DD50, made
// by exe+46D0FC; the thing to look at: the handle at +280). A cabinet's use comes on when its trigger has seen the
// player look at it for a while (exe+432F88 -> its output -> the use block on; exe+718C40 then marks the cabinet
// "useful" and the search for the thing in front lists it).
// The story switches such a trigger on (exe+432E34 (block, handle** entity): it goes onto that body's list - the
// level's "player") and off (exe+432F00). A joined game's story does not get there (the lab, 2026-11-29: the host's
// came on 7 times in a run, the joined PC's not once, its player's body had no listener): its cabinets never came on
// and its player's Use found nothing - the friend's cabinets (2026-11-28). [net] use_look: the host tells the joined
// games which of its triggers are on, and each puts its own copy onto its own player's body - each player looks for
// themselves; a trigger that fired there is not put on again while the host keeps it. A trigger is named by its place
// in the order they were made, counted from the last one: a joined game makes the level's, then (the live ones) those
// of the host's save, in the host's order. (What it looks for is not one field: +280 is mostly empty.)
constexpr size_t kLookListeners = 5368, kLookListenerCount = 5378, kLookListener = 136;
constexpr uintptr_t kLookMade = 0x46D0FC, kLookRegister = 0x432E34, kLookUnregister = 0x432F00;
uint8_t* own_body();
const char* entity_name(uint8_t* e);
using LookMadeFn = uint8_t* (*)(uint8_t*);
using LookRegFn = void (*)(uint8_t*, void**);
LookMadeFn g_look_made = nullptr;
LookRegFn g_look_register = nullptr, g_look_unregister = nullptr;
std::vector<uint8_t*> g_look_list;  // this PC's triggers in the order they were made (main thread)
ULONGLONG g_look_made_at = 0;
std::vector<uint8_t*> g_look_on;    // the host: its triggers that are on
std::vector<uint8_t*> g_look_mine;  // a joined game: the triggers the mod put onto its player's body
std::vector<uint8_t*> g_look_done;  // ... that fired there (the game took them off): not again while the host keeps them
uint8_t* g_look_body = nullptr;     // the body g_look_mine sit on
thread_local bool g_look_by_mod = false;  // inside the mod's own call (the body's look step: a worker thread)
ULONGLONG g_look_sent_at = 0;
std::string g_look_sent;
int g_look_told = 0;

template <class T>
void drop(std::vector<T>& v, const T& x) {
  v.erase(std::remove(v.begin(), v.end(), x), v.end());
}
template <class T>
bool has(const std::vector<T>& v, const T& x) {
  return std::find(v.begin(), v.end(), x) != v.end();
}

void* g_look_level = nullptr;

uint8_t* on_look_made(uint8_t* block) {
  uint8_t* made = g_look_made(block);
  ULONGLONG now = GetTickCount64();
  void* level = game::ref<void*>(game::kLevel);
  if (now - g_look_made_at > 3000 && level != g_look_level) {  // another level's blocks (made in one go): the old ones are gone
    g_look_list.clear();
    g_look_on.clear();
    g_look_mine.clear();
    g_look_done.clear();
    g_look_level = level;
  }
  g_look_made_at = now;
  if (made) {
    drop(g_look_list, made);  // (made where an old one was)
    drop(g_look_on, made);
    drop(g_look_mine, made);
    drop(g_look_done, made);
    g_look_list.push_back(made);
  }
  return made;
}

constexpr uintptr_t kLookClass = 0xB7DD50, kLookListenerClass = 0xB7DF60;

bool look_alive(const uint8_t* block) {
  return block && !IsBadReadPtr(block, 0x130) && *reinterpret_cast<const uintptr_t*>(block) == game::at(kLookClass) &&
         *reinterpret_cast<const uintptr_t*>(block + kLookListener) == game::at(kLookListenerClass);
}

// The triggers that are there now, in the order they were made (a joined game's first ones, the level's own, are gone
// once the host's save is in).
std::vector<uint8_t*> live_looks() {
  std::vector<uint8_t*> live;
  for (uint8_t* block : g_look_list)
    if (look_alive(block)) live.push_back(block);
  return live;
}

// its place among them counted from the one made last (-1: not one of them)
int look_from_end(const std::vector<uint8_t*>& live, uint8_t* block) {
  for (size_t i = live.size(); i-- > 0;)
    if (live[i] == block) return static_cast<int>(live.size() - 1 - i);
  return -1;
}

uint8_t* look_block(const std::vector<uint8_t*>& live, int from_end) {
  return from_end >= 0 && from_end < static_cast<int>(live.size()) ? live[live.size() - 1 - from_end] : nullptr;
}

bool listens(uint8_t* body, uint8_t* block) {
  unsigned n = *reinterpret_cast<uint16_t*>(body + kLookListenerCount);
  uint8_t** list = *reinterpret_cast<uint8_t***>(body + kLookListeners);
  for (unsigned i = 0; i < n && list; ++i)
    if (list[i] == block + kLookListener) return true;
  return false;
}

void on_look_register(uint8_t* block, void** entity) {
  if (!g_look_by_mod && !has(g_look_on, block)) g_look_on.push_back(block);
  if (g_cfg.lab && !g_look_by_mod && g_look_told++ < 12)
    LOGI("drive lab: a 'looked at' trigger comes on (%d from the last of %zu made, %s)", look_from_end(g_look_list, block), g_look_list.size(),
         look_alive(block) ? "alive" : "NOT a live trigger");
  g_look_register(block, entity);
}

void on_look_unregister(uint8_t* block, void** entity) {
  if (!g_look_by_mod) {
    drop(g_look_on, block);
    if (has(g_look_mine, block)) {  // the game took it off this PC's player: it fired here
      drop(g_look_mine, block);
      if (!has(g_look_done, block)) g_look_done.push_back(block);
    }
  }
  g_look_unregister(block, entity);
}

void* handle_of(uint8_t* body) { return *reinterpret_cast<void**>(body + game::kEntityHandle); }

void put_look_now(uint8_t* block, uint8_t* body, bool on) {
  void* h = handle_of(body);
  if (!h || !look_alive(block)) return;
  g_look_by_mod = true;
  (on ? g_look_register : g_look_unregister)(block, &h);
  g_look_by_mod = false;
}

// (0.5.6) The body's look listeners are walked by its look step (exe+3B0100 -> exe+287110), which runs on a worker
// thread - while the mod's tick (the message pump) put triggers on: the list grew under the walk, and the walk called
// a listener from the freed old list (tools/lab/carstuck.py, the joined game: CRASH at exe+287167, a listener with no
// vtable, 13 ms after 6 triggers were put onto its new body). So they go on and off inside that step, before its walk;
// one that waits longer (the step does not run) goes from the tick.
struct LookOp {
  uint8_t* block;
  uint8_t* body;
  bool on;
  ULONGLONG at;
};
std::mutex g_look_ops_lock;
std::vector<LookOp> g_look_ops;
std::atomic<bool> g_look_ops_waiting{false};
using LookStepFn = void (*)(uint8_t*);
LookStepFn g_look_step = nullptr;
constexpr uintptr_t kLookStep = 0x3B0100;  // the player's look (param: the body; walks its listeners with the thing in front)

void put_look(uint8_t* block, uint8_t* body, bool on) {
  if (!g_look_step) return put_look_now(block, body, on);
  std::lock_guard<std::mutex> hold(g_look_ops_lock);
  g_look_ops.push_back({block, body, on, GetTickCount64()});
  g_look_ops_waiting.store(true);
}

// body: the body whose step runs now (its own ops); null: the ops that waited too long, for the body that is this
// PC's own still (the tick)
void apply_looks(uint8_t* body, uint8_t* still_own) {
  std::vector<LookOp> ops;
  {
    std::lock_guard<std::mutex> hold(g_look_ops_lock);
    ULONGLONG now = GetTickCount64();
    size_t keep = 0;
    for (const LookOp& op : g_look_ops) {
      if (body ? op.body == body : now - op.at > 1500) ops.push_back(op);
      else g_look_ops[keep++] = op;
    }
    g_look_ops.resize(keep);
    g_look_ops_waiting.store(!g_look_ops.empty());
  }
  for (const LookOp& op : ops)
    if (body || op.body == still_own) put_look_now(op.block, op.body, op.on);
  static std::atomic<int> told{0};
  if (!ops.empty() && told.fetch_add(1) < 20)
    LOGI("drive: %zu 'looked at' trigger changes made %s", ops.size(), body ? "in the body's own look step" : "from the tick (its look step did not run)");
}

void on_look_step(uint8_t* body) {
  if (g_look_ops_waiting.load()) apply_looks(body, nullptr);
  g_look_step(body);
}

// (tick, the host) the triggers that are on, to the joined games: when they change, and every 4 s
void send_looks() {
  if (!g_cfg.net_use_look || my_slot() != 0 || !in_session()) return;
  // {u16 how many triggers the host has; u8 count; u16 from the last made[count]}
  std::vector<uint8_t*> live = live_looks();
  uint16_t total = static_cast<uint16_t>(live.size());
  std::string data(reinterpret_cast<const char*>(&total), 2);
  data.push_back('\0');
  for (uint8_t* block : g_look_on) {
    int k = look_from_end(live, block);
    if (k < 0 || k > 0xFFFF || static_cast<uint8_t>(data[2]) == 255) continue;
    uint16_t at = static_cast<uint16_t>(k);
    data.append(reinterpret_cast<const char*>(&at), 2);
    ++data[2];
  }
  ULONGLONG now = GetTickCount64();
  if (data == g_look_sent && now - g_look_sent_at < 4000) return;
  if (link::send(link::kLook, data.data(), data.size(), true)) {
    if (data != g_look_sent && g_look_told++ < 30)
      LOGI("drive: the host's 'looked at' triggers that are on: %u of %u (to the joined games)", static_cast<unsigned>(static_cast<uint8_t>(data[2])),
           static_cast<unsigned>(total));
    g_look_sent = data;
    g_look_sent_at = now;
  }
}

// a joined game: the host's triggers that are on - this PC's copies go onto its own player's body
void on_looks(int, const uint8_t* data, size_t size) {
  uint8_t* body = own_body();
  if (!g_cfg.net_use_look || my_slot() <= 0 || !body || size < 3) return;
  if (body != g_look_body) {  // a new body: what sat on the old one is gone with it
    g_look_mine.clear();
    g_look_done.clear();
    g_look_body = body;
  }
  uint16_t total;
  memcpy(&total, data, 2);
  unsigned n = data[2];
  std::vector<uint8_t*> live = live_looks();
  static int count_told = 0;
  if (live.size() != total && count_told++ < 5)
    LOGI("drive: the host has %u 'looked at' triggers, this PC %zu (of %zu made)%s", total, live.size(), g_look_list.size(),
         live.size() < total ? ": not matched yet" : ": matched from the last made");
  if (live.size() < total) return;  // (this PC has not made them all: not the same level yet)
  for (size_t i = g_look_mine.size(); i-- > 0;)  // (gone with their level)
    if (!look_alive(g_look_mine[i])) g_look_mine.erase(g_look_mine.begin() + static_cast<std::ptrdiff_t>(i));
  std::vector<uint8_t*> wanted;
  for (unsigned i = 0; i < n && 3 + 2 * i + 2 <= size; ++i) {
    uint16_t at;
    memcpy(&at, data + 3 + 2 * i, 2);
    if (uint8_t* block = look_block(live, at)) wanted.push_back(block);
  }
  int put = 0, taken = 0;
  for (uint8_t* block : wanted)
    if (!has(g_look_mine, block) && !has(g_look_done, block) && !listens(body, block)) {
      put_look(block, body, true);
      g_look_mine.push_back(block);
      ++put;
    }
  for (size_t i = g_look_mine.size(); i-- > 0;)
    if (!has(wanted, g_look_mine[i])) {
      put_look(g_look_mine[i], body, false);
      g_look_mine.erase(g_look_mine.begin() + static_cast<std::ptrdiff_t>(i));
      ++taken;
    }
  for (size_t i = g_look_done.size(); i-- > 0;)
    if (!has(wanted, g_look_done[i])) g_look_done.erase(g_look_done.begin() + static_cast<std::ptrdiff_t>(i));
  if ((put || taken) && g_look_told++ < 40)
    LOGI("drive: the host has %u 'looked at' triggers on: %d put onto this player (it looks for itself), %d taken off; %zu here now, %zu fired",
         n, put, taken, g_look_mine.size(), g_look_done.size());
}

uint8_t* body_of_slot(int slot) {
  net::Players& p = game::ref<net::Players>(game::kNetPlayers);
  if (slot < 0 || slot >= p.size || !p.array) return nullptr;
  uint16_t id = *reinterpret_cast<const uint16_t*>(p.array + game::kNetPlayerSize * slot + 0x64);
  return id == 0xFFFF ? nullptr : net::entity_by_id(id);
}


uint8_t* own_body() {
  uint8_t* level = game::ref<uint8_t*>(game::kLevel);
  return level ? *reinterpret_cast<uint8_t**>(level + game::kLevelControlled) : nullptr;
}

int ask_busy(uint8_t* body) {  // 1 / 0, -1 = no such object, -2 = it fell
  __try {
    void* o = *reinterpret_cast<void**>(body + kBusyState);
    if (!o) return -1;
    using Fn = int (*)(void*, int, int);
    return (*reinterpret_cast<Fn**>(o))[136 / 8](o, 1, 1) ? 1 : 0;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -2;
  }
}

std::string thing_at(uint8_t* body, size_t field) {
  uint8_t** h = *reinterpret_cast<uint8_t***>(body + field);
  uint8_t* thing = h && *h ? *h - game::kEntityHandle : nullptr;
  return thing ? name_of(*reinterpret_cast<uint16_t*>(thing + game::kEntityId)) : "none";
}

std::string use_state(uint8_t* body) {
  if (!body) return "no body";
  uint8_t* input = game::ref<uint8_t*>(kInput);
  uint8_t* input_body = input ? *reinterpret_cast<uint8_t**>(input + 56) : nullptr;
  int busy = ask_busy(body);
  char s[320];
  snprintf(s, sizeof(s),
           "the search for the thing in front %s, the thing in front %s, the game's input acts for %s; busy %s, on a ladder %s, "
           "things near %u",
           body[kNoSearch] ? "OFF" : "on", thing_at(body, kInFront).c_str(),
           input_body == body ? "this body" : input_body ? "ANOTHER body" : "nobody",
           busy == 1 ? "YES" : busy == 0 ? "no" : busy == -1 ? "(no state)" : "(fell)", thing_at(body, kLadder).c_str(),
           static_cast<unsigned>(*reinterpret_cast<uint16_t*>(body + kNearCount)));
  return std::string(s) + " (its change waits: " + std::to_string(body[kChangeWait]) + ")";
}

// --- the lab: what the search for the thing in front does in the 1.5 s after a Use press ---------------------------
// The search (exe+3AE740 (player, ms)) lists the things near (+4744, 112 bytes each: +48 handle, +56 on, +100 flags,
// 0x200 = "may be in front"), asks of each "is it in sight" (exe+3B11E0 (view, thing, out)) and then
// exe+3B19B0 (best, thing, distance, cos of the angle, place, out), which asks the thing "may this player use you"
// (its vtbl+544 (thing, player, 1, out, 0, 0)) and keeps the best one.
constexpr uintptr_t kSearch = 0x3AE740, kInSight = 0x3B11E0, kBestOf = 0x3B19B0;
using SearchFn = void (*)(uint8_t*, int);
using InSightFn = uint64_t (*)(void*, uint8_t*, void*);
using BestOfFn = void (*)(uint8_t**, uint8_t*, float, float, void*, int*);
SearchFn g_search = nullptr;
InSightFn g_in_sight = nullptr;
BestOfFn g_best_of = nullptr;
std::atomic<ULONGLONG> g_probe_until{0};
std::atomic<int> g_probe_told{0};
thread_local bool t_probing = false;

const char* entity_name(uint8_t* e) { return e ? name_of(*reinterpret_cast<uint16_t*>(e + game::kEntityId)) : "-"; }

void on_search(uint8_t* player, int ms) {
  bool probe = player && player == own_body() && GetTickCount64() < g_probe_until.load() && g_probe_told.load() < 300;
  t_probing = probe;
  g_search(player, ms);
  t_probing = false;
  if (!probe) return;
  unsigned n = *reinterpret_cast<uint16_t*>(player + kNearCount);
  uint8_t* list = *reinterpret_cast<uint8_t**>(player + 4744);
  for (unsigned i = 0; i < n && i < 8 && list; ++i) {
    uint8_t* at = list + 112 * i;
    uint8_t** h = *reinterpret_cast<uint8_t***>(at + 48);
    uint8_t* thing = h && *h ? *h - game::kEntityHandle : nullptr;
    ++g_probe_told;
    LOGI("drive lab: search: near %u: %s, on %u, flags %X; in front: %s, waits %u", i, entity_name(thing), *reinterpret_cast<uint32_t*>(at + 56),
         *reinterpret_cast<uint32_t*>(at + 100), thing_at(player, kInFront).c_str(), player[kChangeWait]);
  }
}

// exe+3AF450 (player, view, place, direction): the view the search looks with; 0 = no search this time. It answers
// 0 when the body's +776 (health) is not above 0, when the body is not the one the input acts for, when the
// player's current camera (+1600: a list, its +104 the current one, entries at +56; camera +264 -> +31) does not
// allow it, or when the game's HUD object ([exe+D01E50]+8, its +304) says no.
constexpr uintptr_t kView = 0x3AF450, kHud = 0xD01E50;
using ViewFn = uint64_t (*)(uint8_t*, void*, void*, void*);
ViewFn g_view = nullptr;

void read_view_marks(uint8_t* p, int& cam, int& hud) {
  cam = -1;
  hud = -1;
  __try {
    uint8_t* list = *reinterpret_cast<uint8_t**>(p + 1600);
    if (list) {
      int idx = *reinterpret_cast<int*>(list + 104);
      uint8_t* c = *reinterpret_cast<uint8_t**>(list + 8 * idx + 56);
      cam = (*reinterpret_cast<uint8_t**>(c + 264))[31];
    }
    uint8_t* h = game::ref<uint8_t*>(kHud);
    if (h) hud = static_cast<int>(*reinterpret_cast<uint32_t*>(*reinterpret_cast<uint8_t**>(h + 8) + 304));
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    cam = -2;
  }
}

std::string view_reasons(uint8_t* p) {
  char s[200];
  float hp = *reinterpret_cast<float*>(p + 776);
  uint8_t* input = game::ref<uint8_t*>(kInput);
  bool mine = input && *reinterpret_cast<uint8_t**>(input + 56) == p;
  int cam, hud;
  read_view_marks(p, cam, hud);
  snprintf(s, sizeof(s), "health %.2f, the input's body %s, the camera allows it %d, the HUD's no %d", hp, mine ? "yes" : "NO", cam, hud);
  return s;
}

uint64_t on_view(uint8_t* player, void* view, void* place, void* direction) {
  uint64_t r = g_view(player, view, place, direction);
  if (t_probing && g_probe_told++ < 300) LOGI("drive lab: search: the view %s (%s)", r & 0xFF ? "is there" : "is NOT there", view_reasons(player).c_str());
  return r;
}

// exe+3B1050 (ctx, found, count): the game's space query for the search (a job of exe+3AF070 on a worker thread)
// hands what it found here: each entry is entity + 16; exe+3B1BB0 then lists the usable ones (and what hangs on them).
constexpr uintptr_t kFound = 0x3B1050;
using FoundFn = void (*)(void*, uint8_t**, unsigned);
FoundFn g_found = nullptr;

void on_found(void* ctx, uint8_t** found, unsigned count) {
  if (GetTickCount64() < g_probe_until.load() && g_probe_told.load() < 300) {
    std::string names;
    for (unsigned i = 0; i < count && i < 12; ++i)
      if (found[i] && found[i] != reinterpret_cast<uint8_t*>(16)) {
        uint8_t* e = found[i] - 16;
        char marks[40];
        snprintf(marks, sizeof(marks), " (%X/%X)", *reinterpret_cast<uint32_t*>(e + 268), *reinterpret_cast<uint16_t*>(e + 48));
        names += std::string(names.empty() ? "" : ", ") + entity_name(e) + marks;
      }
    ++g_probe_told;
    LOGI("drive lab: search: the space query found %u: %s", count, names.empty() ? "-" : names.c_str());
  }
  g_found(ctx, found, count);
}

uint64_t on_in_sight(void* view, uint8_t* thing, void* out) {
  uint64_t r = g_in_sight(view, thing, out);
  if (t_probing && g_probe_told++ < 300) LOGI("drive lab: search: %s in sight: %d", entity_name(thing), static_cast<int>(r & 0xFF));
  return r;
}

int ask_may_use(uint8_t* thing, uint8_t* player) {
  __try {
    int out = 0;
    using Fn = int (*)(uint8_t*, uint8_t*, unsigned, int*, int, int);
    int r = (*reinterpret_cast<Fn**>(thing))[544 / 8](thing, player, 1, &out, 0, 0);
    return r ? 1 + out * 2 : 0;  // 0 no, 1 yes, 3 yes (with its out mark)
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -1;
  }
}

void on_best_of(uint8_t** best, uint8_t* thing, float distance, float cosine, void* place, int* out) {
  uint8_t** chosen = best ? reinterpret_cast<uint8_t**>(reinterpret_cast<uint64_t*>(best)[9]) : nullptr;  // a1[4].u64[1]
  uint8_t* before = chosen ? *chosen : nullptr;
  int may = t_probing && best ? ask_may_use(thing, best[0]) : -2;
  g_best_of(best, thing, distance, cosine, place, out);
  if (t_probing && g_probe_told++ < 300)
    LOGI("drive lab: search: %s: distance %.2f, angle cos %.2f, may this player use it %d, kept %s", entity_name(thing), distance, cosine, may,
         chosen && *chosen != before ? "YES" : "no");
}

// Cabinets / boxes another player opened on this PC (their use played here): this PC's player's own "look" switches
// the cabinet's opening on again, and its chain's input trigger takes the button (it hears it first) - the cabinet
// "opened" once more (left out: the other player's), and the game's own Use at an open cabinet, "take everything",
// never came (it comes only when no listener took the button). At such a press the button is not handed to the
// listeners: "not taken", and the game's Use takes this PC's player's own things out of it.
struct Opened {
  uint16_t thing;
  int slot;
};
std::vector<Opened> g_opened;
void* g_opened_level = nullptr;

const Opened* opened_here(uint16_t thing) {
  if (game::ref<void*>(game::kLevel) != g_opened_level) {
    g_opened.clear();
    g_opened_level = game::ref<void*>(game::kLevel);
  }
  for (const Opened& o : g_opened)
    if (o.thing == thing) return &o;
  return nullptr;
}

uint16_t in_front_id(uint8_t* body) {
  if (!body) return 0xFFFF;
  uint8_t** h = *reinterpret_cast<uint8_t***>(body + kInFront);
  return h && *h ? *reinterpret_cast<uint16_t*>(*h - game::kEntityHandle + game::kEntityId) : static_cast<uint16_t>(0xFFFF);
}

int g_open_told = 0;


int64_t on_give_action(void* input, unsigned action, unsigned flags, unsigned x, void* player, int y) {
  // Use at a cabinet or a box with loot: its own chain opens it (a motion control's "fwd" - the door - and at its end
  // "take" comes on), started by the input, not by the use the mod hears (exe+423508): the other PCs never learned
  // of it, the cabinet stayed shut there and the other player had to open it himself. It is this player's thing now
  // (as a wheel turned): the commands its chain gives go to every PC, and when the door has opened there the rest of
  // the chain runs there as this player's - "take" comes on for that PC's own player, whose own things are in it.
  std::vector<uint8_t*> blocks;
  std::vector<uint8_t> were_on;
  uint16_t thing = 0xFFFF;
  if ((action == 35 || action == 67) && flags == 1 && g_cfg.net_open_shared && in_session()) {
    thing = in_front_id(own_body());
    if (loot::holds_loot(thing)) {
      if (const Opened* o = opened_here(thing)) {
        // (the button is not handed to the level's listeners - the cabinet's own chain would take it to open it once
        // more; "not taken" makes the game do its own Use at the open cabinet: take everything, this player's own)
        if (g_open_told++ < 40)
          LOGI("drive: '%s' was opened by player %d: this player's Use takes its own things out of it", name_of(thing), o->slot);
        if (g_presses++ < 60)
          LOGI("drive: this player pressed Use (action %u; the game took it: 0, handed to the game's Use); %s", action, use_state(own_body()).c_str());
        return 0;
      }
    }
    if (loot::holds_loot(thing)) {
      int by = -1;
      if (may_use(&thing, 1, &by)) {
        used(&thing, 1);
        g_own_open.thing = thing;
        g_own_open.pressed_at = GetTickCount64();
        g_own_open.door_at = 0;
        if (g_open_told++ < 40) LOGI("drive: this player opens '%s' (loot in it): the others are told what its chain does", name_of(thing));
      }
      blocks = net::use_blocks_of(thing);
      for (uint8_t* b : blocks) were_on.push_back(b[96]);
    }
  }
  int64_t r = g_give_action(input, action, flags, x, player, y);  // (all 64 bits: a char left the rest to chance, and the press was "taken")
  for (size_t i = 0; i < blocks.size(); ++i)  // (a use block's state, +96: 1 on, 3 fired, 0 off)
    if (were_on[i] == 1 && blocks[i][96] != 1) {
      uint8_t* body = own_body();
      net::tell_own_use(blocks[i], body ? *reinterpret_cast<uint16_t*>(body + game::kEntityId) : static_cast<uint16_t>(0xFFFF));
    }
  if ((action == 35 || action == 67) && flags == 1 && in_session() && g_presses < 60) {
    if (g_cfg.lab) g_probe_until.store(GetTickCount64() + 1500);
    ++g_presses;
    LOGI("drive: this player pressed Use (action %u; the game took it: %d); %s", action, static_cast<int>(r), use_state(own_body()).c_str());
  }
  return r;
}

uint8_t g_no_search_was = 0xFF;
uint8_t* g_no_search_body = nullptr;
int g_no_search_told = 0;

// (tick) the own body's "no search" mark: logged when it changes in a session
void watch_use_search() {
  uint8_t* body = in_session() ? own_body() : nullptr;
  if (!body) {
    g_no_search_body = nullptr;
    return;
  }
  uint8_t now = body[kNoSearch];
  if (body != g_no_search_body) {
    g_no_search_body = body;
    g_no_search_was = now;
    if (g_no_search_told++ < 40)
      LOGI("drive: this player's body: %s; look listeners %u", use_state(body).c_str(),
           static_cast<unsigned>(*reinterpret_cast<uint16_t*>(body + kLookListenerCount)));
  } else if (now != g_no_search_was) {
    g_no_search_was = now;
    if (g_no_search_told++ < 40) LOGI("drive: this player's search for the thing in front is now %s", now ? "OFF" : "on");
  }
}

// --- the lab's held input ----------------------------------------------------------------------------------------
int64_t on_down(void* input, int64_t action) {
  if (g_hold_action.load() && static_cast<unsigned>(action) == g_hold_action.load() && GetTickCount64() < g_hold_until.load()) return 1;
  return g_down(input, action);
}

void give_action(unsigned action, int flags) {
  uint8_t* input = game::ref<uint8_t*>(kInput);
  uint8_t* level = game::ref<uint8_t*>(game::kLevel);
  uint8_t* own = level ? *reinterpret_cast<uint8_t**>(level + game::kLevelControlled) : nullptr;
  void* handle = own ? *reinterpret_cast<void**>(own + game::kEntityHandle) : nullptr;
  if (!input || !handle) {
    LOGI("lab: hold: no input or no body");
    return;
  }
  using GiveFn = char (*)(void*, unsigned, unsigned, unsigned, void*, int);
  char r = reinterpret_cast<GiveFn>((*reinterpret_cast<void***>(input))[kInputGive / 8])(input, action, static_cast<unsigned>(flags), 0, &handle, 0);
  LOGI("lab: input action %u %s (taken: %d)", action, flags == 1 ? "pressed" : "let go", static_cast<int>(r));
}

}  // namespace

void install(const Config& cfg) {
  g_cfg = cfg;
  if (cfg.lab) patch::hook("input: action down (lab)", game::at(kActionDown), reinterpret_cast<void*>(&on_down), reinterpret_cast<void**>(&g_down));
  if (!cfg.net_drive || !cfg.net_use) return;
  patch::hook("input: an action given", game::at(kGiveAction), reinterpret_cast<void*>(&on_give_action), reinterpret_cast<void**>(&g_give_action));
  if (cfg.net_use_look) {
    patch::hook("a 'looked at' trigger made", game::at(kLookMade), reinterpret_cast<void*>(&on_look_made), reinterpret_cast<void**>(&g_look_made));
    patch::hook("a 'looked at' trigger comes on", game::at(kLookRegister), reinterpret_cast<void*>(&on_look_register),
                reinterpret_cast<void**>(&g_look_register));
    patch::hook("a 'looked at' trigger goes off", game::at(kLookUnregister), reinterpret_cast<void*>(&on_look_unregister),
                reinterpret_cast<void**>(&g_look_unregister));
    if (!patch::hook("a body's look step", game::at(kLookStep), reinterpret_cast<void*>(&on_look_step), reinterpret_cast<void**>(&g_look_step)))
      g_look_step = nullptr;
    link::on(link::kLook, &on_looks);
  }
  if (cfg.lab) {
    patch::hook("lab: the search for the thing in front", game::at(kSearch), reinterpret_cast<void*>(&on_search), reinterpret_cast<void**>(&g_search));
    patch::hook("lab: is it in sight", game::at(kInSight), reinterpret_cast<void*>(&on_in_sight), reinterpret_cast<void**>(&g_in_sight));
    patch::hook("lab: the search's view", game::at(kView), reinterpret_cast<void*>(&on_view), reinterpret_cast<void**>(&g_view));
    patch::hook("lab: the search's space query", game::at(kFound), reinterpret_cast<void*>(&on_found), reinterpret_cast<void**>(&g_found));
    patch::hook("lab: the best thing in front", game::at(kBestOf), reinterpret_cast<void*>(&on_best_of), reinterpret_cast<void**>(&g_best_of));
  }
  patch::hook("motion control made", game::at(kMade), reinterpret_cast<void*>(&on_made), reinterpret_cast<void**>(&g_made));
  for (int c = 0; c < kCommands; ++c) {
    char what[48];
    snprintf(what, sizeof(what), "motion control: %s", kCommandNames[c]);
    patch::hook(what, game::at(kCommandFns[c]), reinterpret_cast<void*>(kCommandHooks[c]), reinterpret_cast<void**>(&g_command[c]));
  }
  for (int e = 0; e < 3; ++e) {
    char what[48];
    snprintf(what, sizeof(what), "motion control: %s", kEndNames[e]);
    patch::hook(what, game::at(kEndFns[e]), reinterpret_cast<void*>(kEndHooks[e]), reinterpret_cast<void**>(&g_end[e]));
  }
  link::on(link::kDrive, &on_drive);
  link::on(link::kBusy, &on_busy);
  patch::hook("locker made", game::at(kLockerMade), reinterpret_cast<void*>(&on_locker_made), reinterpret_cast<void**>(&g_locker_made));
  patch::hook("locker activate", game::at(kLockerActivate), reinterpret_cast<void*>(&on_locker_activate),
              reinterpret_cast<void**>(&g_locker_activate));
  link::on(link::kLockerDone, &on_locker_done);
}

void tick() {
  watch_use_search();
  send_looks();
  if (g_look_ops_waiting.load()) apply_looks(nullptr, own_body());
  uint64_t now = GetTickCount64();
  if (g_own_open.thing != 0xFFFF) {
    static uint16_t lab_dropped = 0xFFFF;
    if (g_cfg.lab && g_cfg.lab_drop_useful && g_own_open.door_at && now - g_own_open.door_at > 500 && lab_dropped != g_own_open.thing) {
      lab_dropped = g_own_open.thing;
      LOGI("drive lab: %d of this player's things in '%s' made untakeable again (as a chain that left them so)",
           loot::lab_close_for_this_player(g_own_open.thing), name_of(g_own_open.thing));
    }
    if (g_own_open.door_at && now - g_own_open.door_at > 1500) {
      int made = in_session() ? loot::open_for_this_player(g_own_open.thing) : 0;
      if (made)
        LOGI("drive: the door of '%s' this player opened is open, but its chain left %d of this player's own things in it untakeable: "
             "made takeable", name_of(g_own_open.thing), made);
      g_own_open.thing = 0xFFFF;
    } else if (!g_own_open.door_at && now - g_own_open.pressed_at > 20000) {
      g_own_open.thing = 0xFFFF;  // (its door never opened here)
    }
  }
  unsigned held = g_hold_action.load();
  if (held && now >= g_hold_until.load()) {
    g_hold_action.store(0);
    give_action(held, 2);
  }
  if (!g_mine.on) return;
  if (!in_session()) {
    g_mine.on = false;
    return;
  }
  if (revive::use_held()) g_mine.last = now;  // still holding Use: still at it
  {  // ... or still standing at it (the use hangs the player on a wheel: within a step of it)
    uint8_t* level = game::ref<uint8_t*>(game::kLevel);
    uint8_t* own = level ? *reinterpret_cast<uint8_t**>(level + game::kLevelControlled) : nullptr;
    uint8_t* thing = g_mine.n ? net::entity_by_id(g_mine.ids[0]) : nullptr;
    if (own && thing) {
      const float* a = reinterpret_cast<const float*>(own + game::kEntityPosition);
      const float* b = reinterpret_cast<const float*>(thing + game::kEntityPosition);
      float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
      if (dx * dx + dy * dy + dz * dz < 2.5f * 2.5f) g_mine.last = now;
    }
  }
  if (now - g_mine.last > 3000) {
    send_busy(false);
    g_mine.on = false;
    memcpy(g_last_mine, g_mine.ids, sizeof(g_last_mine));  // (a turn's "done" may come a moment after)
    g_last_mine_n = g_mine.n;
    g_last_mine_until = now + 8000;
    LOGI("drive: this player has let go of '%s'", name_of(g_mine.ids[0]));
  } else if (now - g_mine.sent > 1000) {
    send_busy(true);
    g_mine.sent = now;
  }
}

bool may_use(const uint16_t* ids, int n, int* by) {
  if (!g_cfg.net_drive || !in_session() || n <= 0) return true;
  int slot = busy_by(ids, n, GetTickCount64());
  if (slot < 0) return true;
  if (by) *by = slot;
  std::string who = players::name(slot);
  if (who.empty()) who = "Другой игрок";
  hud::notice(who + " уже использует это", (who == "Другой игрок" ? std::string("Another player") : who) + " is using it", 3);
  LOGI("drive: '%s' is player %d's now: this player's use is left out", name_of(ids[0]), slot);
  return false;
}

void used(const uint16_t* ids, int n) {
  if (!g_cfg.net_drive || n <= 0) return;
  uint64_t now = GetTickCount64();
  if (g_mine.on && (g_mine.n != n || memcmp(g_mine.ids, ids, n * sizeof(uint16_t)))) send_busy(false);  // (another thing now)
  g_mine.n = n > 4 ? 4 : n;
  memset(g_mine.ids, 0, sizeof(g_mine.ids));
  memcpy(g_mine.ids, ids, g_mine.n * sizeof(uint16_t));
  g_mine.on = true;
  g_mine.last = now;
  g_mine.sent = now;
  send_busy(true);
}

void remote_used(int slot, const uint16_t* ids, int n) {
  if (!g_cfg.net_drive) return;
  mark_busy(slot, ids, n > 4 ? 4 : n, GetTickCount64() + 3500);
}

bool others_busy() {
  uint64_t now = GetTickCount64();
  int me = my_slot();
  for (const auto& [id, b] : g_busy)
    if (b.slot != me && b.until > now) return true;
  return false;
}

bool mine(uint16_t id) {
  if (!g_mine.on) return false;
  for (int k = 0; k < g_mine.n; ++k)
    if (g_mine.ids[k] == id) return true;
  return false;
}

int user_of(uint16_t id) { return busy_by(&id, 1, GetTickCount64()); }

bool acting(int slot) {
  if (!g_cfg.net_drive || slot < 0 || slot >= 33) return true;
  return GetTickCount64() < g_slot_until[slot] + 1000;
}

void lab_may_use(unsigned id) {
  engine::on_main([id] {
    uint16_t one = static_cast<uint16_t>(id);
    int by = -1;
    bool ok = may_use(&one, 1, &by);
    LOGI("lab: may this player use %X now: %s", id, ok ? "yes" : "no");
  });
}

namespace {
int ask_listed(uint8_t* e) {
  __try {
    using Fn = int64_t (*)(uint8_t*);
    return (*reinterpret_cast<Fn**>(e))[1808 / 8](e) ? 1 : 0;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -1;
  }
}

// What exe+718C40 asks to mark a thing "useful" (+268 0x100, the search lists only such things): the thing's
// vtbl+544 (thing, user, 1, out, 0, 0), the user = the input's body's vtbl+1752. A cabinet (exe+234070) says yes
// when its vtbl+3536 (thing, user, 0) does, or when what hangs in it can be taken: each one's vtbl+1768 (its
// item part), the part's +178 (on), its vtbl+512, its vtbl+136 (part, user, 1, out, 0, 0).
struct UseAnswers {
  int may = -9, may_out = -9, direct = -9, part = -9, part_on = -9, part_512 = -9, take = -9, take_out = -9;
  uintptr_t part_class = 0;
  int handlers = -9, locked = -9, b1245 = -9, v3720 = -9;
};

void ask_use_answers(uint8_t* e, UseAnswers& a) {
  __try {
    uint8_t* input = game::ref<uint8_t*>(kInput);
    uint8_t* body = input ? *reinterpret_cast<uint8_t**>(input + 56) : nullptr;
    if (!body) return;
    using UserFn = uint8_t* (*)(uint8_t*);
    uint8_t* user = (*reinterpret_cast<UserFn**>(body))[1752 / 8](body);
    using MayFn = int (*)(uint8_t*, uint8_t*, unsigned, int*, int, int);
    int out = 0;
    a.may = (*reinterpret_cast<MayFn**>(e))[544 / 8](e, user, 1, &out, 0, 0) ? 1 : 0;
    a.may_out = out;
    using DirectFn = int (*)(uint8_t*, uint8_t*, int);
    a.direct = (*reinterpret_cast<DirectFn**>(e))[3536 / 8](e, user, 0) ? 1 : 0;
    a.handlers = *reinterpret_cast<uint16_t*>(e + 954);
    using AskFn = int64_t (*)(uint8_t*);
    a.locked = (*reinterpret_cast<AskFn**>(e))[2936 / 8](e) ? 1 : 0;
    a.b1245 = e[1245];
    a.v3720 = (*reinterpret_cast<AskFn**>(e))[3720 / 8](e) ? 1 : 0;
    using PartFn = uint8_t* (*)(uint8_t*);
    uint8_t* part = (*reinterpret_cast<PartFn**>(e))[1768 / 8](e);
    a.part = part ? 1 : 0;
    if (!part) return;
    a.part_class = *reinterpret_cast<uintptr_t*>(part) - game::at(0);
    a.part_on = part[178];
    using CountFn = int (*)(uint8_t*);
    a.part_512 = (*reinterpret_cast<CountFn**>(part))[512 / 8](part);
    out = 0;
    a.take = (*reinterpret_cast<MayFn**>(part))[136 / 8](part, user, 1, &out, 0, 0) ? 1 : 0;
    a.take_out = out;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    a.may = -1;
  }
}

// A thing's "directly" (exe+235510): its use handlers (+944, count the word at +954); one whose vtbl[0] (handler,
// user) says yes makes it usable.
void log_handlers(uint8_t* e) {
  __try {
    uint8_t* input = game::ref<uint8_t*>(kInput);
    uint8_t* body = input ? *reinterpret_cast<uint8_t**>(input + 56) : nullptr;
    using UserFn = uint8_t* (*)(uint8_t*);
    uint8_t* user = body ? (*reinterpret_cast<UserFn**>(body))[1752 / 8](body) : nullptr;
    unsigned n = *reinterpret_cast<uint16_t*>(e + 954);
    uint8_t** list = *reinterpret_cast<uint8_t***>(e + 944);
    uintptr_t base = game::base();
    LOGI("lab: usable: %u use handlers (the user %p, the input's body %p)", n, user, body);
    for (unsigned i = 0; i < n && i < 8 && list; ++i) {
      uint8_t* h = list[i];
      using AcceptFn = uint8_t (*)(uint8_t*, uint8_t*);
      uintptr_t vt = *reinterpret_cast<uintptr_t*>(h);
      int yes = (*reinterpret_cast<AcceptFn**>(h))[0](h, user);
      int count = 0;
      int nth = net::lab_use_block_index(h - 208, &count);  // (the handler sits in its use block at +208; +96 = on)
      LOGI("lab: usable:   handler %u: class +%llX, accepts this user %d, team %u; its use block %d of %d (%s)", i,
           static_cast<unsigned long long>(vt - base), yes, h[38], nth, count, h[-112] == 1 ? "on" : "off");
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    LOGI("lab: usable: the use handlers could not be read");
  }
}

void log_usable(uint8_t* e, int depth) {
  if (!e || depth > 2) return;
  if (!depth) log_handlers(e);
  UseAnswers ans;
  ask_use_answers(e, ans);
  LOGI("lab: usable %s%s: may this player use it %d (out %d), directly %d (handlers %d, vtbl+2936 %d, +1245 %d, vtbl+3720 %d); item part %d (+%llX), on %d, "
       "vtbl+512 %d, may take %d (out %d)",
       depth ? "  " : "", entity_name(e), ans.may, ans.may_out, ans.direct, ans.handlers, ans.locked, ans.b1245, ans.v3720, ans.part,
       static_cast<unsigned long long>(ans.part_class), ans.part_on, ans.part_512, ans.take, ans.take_out);
  uint32_t m268 = *reinterpret_cast<uint32_t*>(e + 268);
  uint16_t m48 = *reinterpret_cast<uint16_t*>(e + 48);
  uint16_t n = *reinterpret_cast<uint16_t*>(e + 346);
  LOGI("lab: usable %s%s: +268 %X (0x100 %s), +48 %X (0x400 %s), vtbl+1808 %d; +288 %X, +280 %s, +256 %s, +272 %s; %u hang on it",
       depth ? "  " : "", entity_name(e), m268, m268 & 0x100 ? "yes" : "no", m48, m48 & 0x400 ? "yes" : "no", ask_listed(e),
       *reinterpret_cast<uint16_t*>(e + 288), *reinterpret_cast<void**>(e + 280) ? "set" : "-", *reinterpret_cast<void**>(e + 256) ? "set" : "-",
       *reinterpret_cast<void**>(e + 272) ? "set" : "-", n);
  uint8_t* list = *reinterpret_cast<uint8_t**>(e + 336);
  for (unsigned i = 0; i < n && i < 12 && list; ++i) {
    uint8_t** h = *reinterpret_cast<uint8_t***>(list + 8 * i);
    log_usable(h && *h ? *h - game::kEntityHandle : nullptr, depth + 1);
  }
}
}  // namespace

void lab_usable(unsigned id) {
  uint8_t* e = net::entity_by_id(static_cast<uint16_t>(id));
  if (!e) {
    LOGI("lab: usable: no entity %X", id);
    return;
  }
  log_usable(e, 0);
}

void opened_by_other(uint16_t thing, int slot) {
  if (opened_here(thing)) return;
  g_opened.push_back({thing, slot});
}

void lab_hold(unsigned action, unsigned ms) {
  engine::on_main([action, ms] {
    g_hold_until.store(GetTickCount64() + ms);
    g_hold_action.store(action);
    if (action == 35) revive::lab_hold_use(ms);
    give_action(action, 1);
  });
}

}  // namespace drive
