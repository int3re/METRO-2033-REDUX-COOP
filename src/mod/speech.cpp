#include "mod/speech.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "common/log.h"
#include "mod/engine.h"
#include "mod/game.h"
#include "mod/link.h"
#include "mod/patch.h"
#include "mod/triggers.h"

namespace net {
uint8_t* entity_by_id(uint16_t id);
uint8_t* parent_of(uint8_t* e);
}

namespace speech {
namespace {

constexpr uintptr_t kBlockMade = 0x467E94;   // block* (block*): the constructor of "actions/entity/play sound"
constexpr uintptr_t kBlockPlay = 0x6D8220;   // void (block*, void** target): the block's sound on one of its targets
constexpr uintptr_t kBlockClass = 0xB82F00;
constexpr size_t kTargets = 104;             // block + : its entities (a list: count exe+705F30, item exe+706030)
constexpr uintptr_t kListCount = 0x705F30, kListAt = 0x706030, kRefDrop = 0x7F00;
constexpr size_t kSoundDesc = 0x88;          // block + : what to play (the entity's play takes it as it is)
constexpr size_t kSoundResource = 0x98;      // block + : the sound (null / empty: the block plays nothing)
constexpr size_t kEntityPlay = 0xB98;        // entity vtbl + : (entity, desc, delegate* on_start, delegate* on_end)
constexpr size_t kEntityLock = 0xA8;         // entity + : u32, the thread that works on it now (0: none)
constexpr uint64_t kOwnWindow = 20000;       // a line this PC's own script said this long before or after the host's
constexpr uint64_t kDelay = 3000;            // ... the host's waits this long for this PC's own to come

// A block is named by the entity it plays on and its place among the level's "play sound" blocks that play on that
// entity, counted from the one made last (a joined game makes the level's blocks twice - from the level's data,
// then from the host's save; the last ones live - and the copies of the players' bodies bring blocks of their own,
// on their own entities, later).
#pragma pack(push, 1)
struct Note {
  uint16_t target;     // the entity it played on
  uint32_t name;       // FNV-1a of that entity's name (the PCs' ids are the same; the name makes sure)
  uint16_t from_last;  // the block's place among the blocks that play on that entity, from the one made last
  uint16_t count;      // how many such blocks the host has
};
#pragma pack(pop)

struct Played {
  uint8_t* block;
  uint16_t target;
  uint64_t at;
};

Config g_cfg;
using MadeFn = uint8_t* (*)(uint8_t*);
using PlayFn = void (*)(uint8_t*, void**);
MadeFn g_made = nullptr;
PlayFn g_play = nullptr;

std::mutex g_lock;
std::vector<uint8_t*> g_blocks;  // in the order they were made, for the level that is loaded
std::vector<Note> g_outbox;      // the host: to tell the joined games
std::vector<Played> g_own;       // a joined game: what its own script played lately
std::vector<Played> g_pending;   // a joined game: the host's lines, waiting a moment (at = when they are due)
std::unordered_map<uint8_t*, std::vector<uint16_t>> g_targets;  // each block's entities, read once
int g_told = 0;

int my_slot() { return game::ref<int>(game::kNetLocalPlayer); }
bool net_game() { return game::ref<uintptr_t>(game::kNetHost) > 1 && game::ref<uint8_t>(game::kNetGame); }

const char* name_of(const uint8_t* e) {
  const uint8_t* s = *reinterpret_cast<const uint8_t* const*>(e + game::kEntityName);
  return s ? reinterpret_cast<const char*>(s) + 0x14 : "";
}

uint32_t hash(const char* s) {
  uint32_t h = 2166136261u;
  for (; *s; ++s) h = (h ^ static_cast<uint8_t>(*s)) * 16777619u;
  return h;
}

uint16_t id_of(const uint8_t* e) { return *reinterpret_cast<const uint16_t*>(e + game::kEntityId); }

bool alive(const uint8_t* block) {
  return block && !IsBadReadPtr(block, 0xC0) && *reinterpret_cast<const uintptr_t*>(block) == game::at(kBlockClass);
}

// A block's entities (its list of them); -1: not readable.
int read_targets(uint8_t* block, uint16_t* ids, int most) {
  __try {
    unsigned n = reinterpret_cast<unsigned (*)(uint8_t*, unsigned)>(game::at(kListCount))(block + kTargets, 0);
    int got = 0;
    for (unsigned i = 0; i < n && i < 16; ++i) {
      void* handle = nullptr;
      reinterpret_cast<void* (*)(void**, uint8_t*, unsigned, unsigned, unsigned)>(game::at(kListAt))(&handle, block + kTargets, i, 0, 0);
      uint8_t* at = handle ? *reinterpret_cast<uint8_t**>(handle) : nullptr;
      if (at && got < most) ids[got++] = *reinterpret_cast<uint16_t*>(at - game::kEntityHandle + game::kEntityId);
      if (handle) reinterpret_cast<void (*)(void**)>(game::at(kRefDrop))(&handle);
    }
    return got;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return -1;
  }
}

// Whether a block plays on this entity (under g_lock).
bool plays_on(uint8_t* block, uint16_t id) {
  auto it = g_targets.find(block);
  if (it == g_targets.end()) {
    uint16_t ids[16];
    int n = read_targets(block, ids, 16);
    if (n < 0) return false;
    it = g_targets.emplace(block, std::vector<uint16_t>(ids, ids + n)).first;
  }
  return std::find(it->second.begin(), it->second.end(), id) != it->second.end();
}

// The alive blocks that play on this entity, in the order they were made (under g_lock).
std::vector<uint8_t*> blocks_on(uint16_t id) {
  std::vector<uint8_t*> out;
  for (uint8_t* b : g_blocks)
    if (alive(b) && plays_on(b, id)) out.push_back(b);
  return out;
}

// The entity a block's step plays on: target -> handle -> entity + 0xA0.
uint8_t* target_of(void** target) {
  if (!target || IsBadReadPtr(target, 8)) return nullptr;
  uint8_t* handle = static_cast<uint8_t*>(*target);
  if (!handle || IsBadReadPtr(handle, 8)) return nullptr;
  uint8_t* at = *reinterpret_cast<uint8_t**>(handle);
  return at ? at - game::kEntityHandle : nullptr;
}

// A character or a thing of the level - not a player's body, nor what hangs on one (hands, weapons, the torch):
// those sounds are each player's own.
bool shared(uint8_t* e) {
  if (!e || IsBadReadPtr(e, 0x200) || id_of(e) == 0xFFFF || triggers::is_body(e)) return false;
  if (!strncmp(name_of(e), "player", 6)) return false;
  uint8_t* p = e;
  for (int depth = 0; depth < 8; ++depth) {
    p = net::parent_of(p);
    if (!p) break;
    if (triggers::is_body(p)) return false;
  }
  return true;
}

// A level's load begins: its blocks come next (from its data, then - a joined game, a loaded save - again from the
// save: "load save bin" is told when those are made already, so the list is not cleared there).
void on_log(const char* line) {
  if (strstr(line, "loading content\\maps\\")) {
    std::lock_guard<std::mutex> hold(g_lock);
    g_blocks.clear();
    g_own.clear();
    g_pending.clear();
    g_targets.clear();
  }
}

uint8_t* on_made(uint8_t* block) {
  uint8_t* made = g_made(block);
  std::lock_guard<std::mutex> hold(g_lock);
  if (block && g_blocks.size() < 0xFFFF) {
    for (size_t i = 0; i < g_blocks.size(); ++i)
      if (g_blocks[i] == block) {  // (a block made where an old one was: the old entry goes)
        g_blocks.erase(g_blocks.begin() + static_cast<std::ptrdiff_t>(i));
        break;
      }
    g_blocks.push_back(block);
    g_targets.erase(block);
  }
  return made;
}

void on_play(uint8_t* block, void** target) {
  uint8_t* e = target_of(target);
  if (e && net_game() && shared(e)) {
    uint64_t now = GetTickCount64();
    uint16_t id = id_of(e);
    std::lock_guard<std::mutex> hold(g_lock);
    if (my_slot() == 0) {
      std::vector<uint8_t*> same = blocks_on(id);
      size_t at = std::find(same.begin(), same.end(), block) - same.begin();
      if (at < same.size() && g_outbox.size() < 256)
        g_outbox.push_back({id, hash(name_of(e)), static_cast<uint16_t>(same.size() - 1 - at), static_cast<uint16_t>(same.size())});
      else if (at >= same.size() && g_told++ < 40)
        LOGW("speech: a line on %X '%s' from a block this PC does not have listed for it (%zu): not told", id, name_of(e), same.size());
    } else if (my_slot() > 0) {
      for (size_t i = 0; i < g_pending.size(); ++i)
        if (g_pending[i].block == block && g_pending[i].target == id) {  // the host's, said here by this PC's own chain
          if (g_told++ < 60) LOGI("speech: the host's line on %X '%s' comes from this PC's own script too: said once", id, name_of(e));
          g_pending.erase(g_pending.begin() + static_cast<std::ptrdiff_t>(i));
          break;
        }
      g_own.erase(std::remove_if(g_own.begin(), g_own.end(), [now](const Played& p) { return now - p.at > kOwnWindow; }), g_own.end());
      if (g_own.size() < 256) g_own.push_back({block, id, now});
    }
  }
  g_play(block, target);
}

// A joined game: the host's line on its copy of the entity, as the block itself would play it - but with no "on
// start" / "on end" (those would run this PC's own chain on from the block: the story goes on from the host).
void say(uint8_t* block, uint16_t id) {
  uint8_t* e = net::entity_by_id(id);
  if (!alive(block) || !e) return;
  uint8_t* sound = *reinterpret_cast<uint8_t**>(block + kSoundResource);
  if (!sound || IsBadReadPtr(sound, 8) || !*reinterpret_cast<uintptr_t*>(sound)) return;
  struct Delegate {
    uint64_t object = 0, fn = 0;
  } on_start, on_end;
  volatile LONG* lock = reinterpret_cast<volatile LONG*>(e + kEntityLock);
  LONG me = static_cast<LONG>(GetCurrentThreadId());
  bool taken = false;
  for (int spin = 0; spin < 100000; ++spin) {
    LONG was = InterlockedCompareExchange(lock, me, 0);
    if (was == 0) {
      taken = true;
      break;
    }
    if (was == me) break;  // (this thread has it already)
    YieldProcessor();
  }
  using Play = int64_t (*)(uint8_t*, uint8_t*, Delegate*, Delegate*);
  int64_t r = reinterpret_cast<Play>((*reinterpret_cast<void***>(e))[kEntityPlay / 8])(e, block + kSoundDesc, &on_start, &on_end);
  if (taken) InterlockedExchange(lock, 0);
  if (g_told++ < 120) LOGI("speech: the host's line on %X '%s' is said here too (%lld)", id, name_of(e), static_cast<long long>(r));
}

void on_note(int, const uint8_t* data, size_t size) {
  Note n;
  if (size < sizeof(n) || my_slot() <= 0) return;
  memcpy(&n, data, sizeof(n));
  uint64_t now = GetTickCount64();
  std::lock_guard<std::mutex> hold(g_lock);
  uint8_t* e = net::entity_by_id(n.target);
  if (!e || hash(name_of(e)) != n.name) return;
  std::vector<uint8_t*> same = blocks_on(n.target);
  if (n.from_last >= same.size()) {
    if (g_told++ < 60)
      LOGW("speech: the host's line on %X '%s' (block %u from the last of %u) has no such block here (%zu): not said", n.target,
           name_of(e), n.from_last, n.count, same.size());
    return;
  }
  uint8_t* block = same[same.size() - 1 - n.from_last];
  for (const Played& p : g_own)
    if (p.block == block && p.target == n.target && now - p.at < kOwnWindow) return;  // said here already by its own script
  if (g_pending.size() < 64) g_pending.push_back({block, n.target, now + kDelay});
}

}  // namespace

void install(const Config& cfg) {
  g_cfg = cfg;
  if (!cfg.net_speech || cfg.net_mode == Config::NetMode::Off) return;
  patch::hook("play sound block made", game::at(kBlockMade), reinterpret_cast<void*>(&on_made), reinterpret_cast<void**>(&g_made));
  patch::hook("play sound block: a target", game::at(kBlockPlay), reinterpret_cast<void*>(&on_play), reinterpret_cast<void**>(&g_play));
  link::on(link::kSpeech, &on_note);
  engine::on_log(&on_log);
}

void tick() {
  if (!g_cfg.net_speech || !g_play) return;
  std::vector<Note> out;
  std::vector<Played> due;
  {
    std::lock_guard<std::mutex> hold(g_lock);
    out.swap(g_outbox);
    uint64_t now = GetTickCount64();
    size_t keep = 0;
    for (size_t i = 0; i < g_pending.size(); ++i) {
      if (g_pending[i].at <= now) due.push_back(g_pending[i]);
      else g_pending[keep++] = g_pending[i];
    }
    g_pending.resize(keep);
  }
  if (my_slot() == 0 && link::peers() > 0)
    for (const Note& n : out) link::send(link::kSpeech, &n, sizeof(n), true);
  for (const Played& p : due) say(p.block, p.target);
}

}  // namespace speech
