#include "mod/triggers.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "common/log.h"
#include "mod/engine.h"
#include "mod/game.h"
#include "mod/patch.h"

namespace triggers {

// The entity a block's script belongs to (block + 16: its script; script + 88: the entity that holds it).
uint8_t* holder_of(uint8_t* block) {
  if (!block || IsBadReadPtr(block + 16, 8)) return nullptr;
  uint8_t* script = *reinterpret_cast<uint8_t**>(block + 16);
  if (!script || IsBadReadPtr(script + 88, 8)) return nullptr;
  return *reinterpret_cast<uint8_t**>(script + 88);
}

bool is_body(const uint8_t* e) { return e && !IsBadReadPtr(e, 8) && *reinterpret_cast<const uintptr_t*>(e) == game::at(game::kPlayerClass); }

bool others_own(uint8_t* block) {
  if (!game::ref<uint8_t>(game::kNetGame)) return false;
  uint8_t* holder = holder_of(block);
  uint8_t* level = game::ref<uint8_t*>(game::kLevel);
  uint8_t* own = level ? *reinterpret_cast<uint8_t**>(level + game::kLevelControlled) : nullptr;
  return is_body(holder) && holder != own;
}

// The body of another player's slot (not this PC's own, not one handed over to nobody yet).
bool another_players(uint8_t* block) {
  if (!game::ref<uint8_t>(game::kNetGame)) return false;
  uint8_t* holder = holder_of(block);
  if (!is_body(holder)) return false;
  uint16_t id = *reinterpret_cast<uint16_t*>(holder + game::kEntityId);
  struct Players {
    uint8_t* array;
    uint16_t capacity;
    uint16_t size;
  };
  Players& p = game::ref<Players>(game::kNetPlayers);
  int me = game::ref<int>(game::kNetLocalPlayer);
  for (int s = 0; p.array && s < p.size && s < 32; ++s)
    if (s != me && *reinterpret_cast<uint16_t*>(p.array + game::kNetPlayerSize * s + 0x64) == id) return true;
  return false;
}

namespace {

// The classes (vtable RVAs) whose "on" writes the block into a list on the player's body, and that list:
// {pointer, u16 capacity at +8, u16 count at +10}; the item written is the block + 104 (its callback part).
// reference: the block's own list of entity references (count at +26), 0 when its "on" never looks at one -
// when it names an entity the trigger stands for that entity, not for the player.
struct Kind {
  uintptr_t vtable;
  uintptr_t bind;    // vtbl + 0x30
  size_t list;       // on the body
  size_t reference;  // on the block (0: none)
  const char* name;
};
constexpr Kind kKinds[] = {
    {0xB76250, 0x424534, 4952, 168, "gasmask"},  // exe+4B6860: the reference, else the level's player
    {0xB769F0, 0x424A70, 4968, 0, "nightvision"},  // exe+444224 (the script's player) from here on
    {0xB76C00, 0x424D00, 5000, 0, "is milestone"},
    {0xB76E00, 0x424EEC, 5016, 0, "is god mode"},
    {0xB77030, 0x4251D4, 5032, 0, "active item"},
    {0xB77250, 0x4253EC, 5048, 0, "is player busy"},
    {0xB77490, 0x425688, 5064, 0, "weapon taking"},
    {0xB776B0, 0x4258DC, 5080, 0, "gasmask clear"},
    {0xB78950, 0x42660C, 5096, 0, "charger"},
    {0xB78B70, 0x4267C8, 5112, 192, "torch"},  // exe+4B68FC: the reference, else the level's player
    {0xB782D0, 0x4261F4, 5160, 0, "out of filters"},
    {0xB76470, 0x42464C, 5176, 0, "ammo absent"},
    {0xB766B0, 0x4248BC, 5192, 0, "money"},
    {0xB784F0, 0x4262EC, 5224, 0, "pneumo"},
    {0xB73B90, 0x421408, 5256, 0, "player on ai map"},  // the level's player (level + 56, vtbl + 1752)
    {0xB7AEA0, 0x42F260, 5272, 0, "player can lean"},
    {0xB7E800, 0x43400C, 5416, 0, "gold spend"},  // the level's player
    {0xB77EC0, 0x425FC0, 5128, 120, "player die"},        // exe+4B6BB8: the reference, else the level's player
    {0xB780C0, 0x426110, 5144, 0, "low ammo"},
    {0xB7BE40, 0x430220, 5304, 0, "state"},
    {0xB7E3E0, 0x433A1C, 5384, 0, "filters time spend"},  // the level's player from here on
    {0xB7E5F0, 0x433B5C, 5400, 0, "gold saved"},
    {0xB7EA00, 0x4342CC, 5432, 0, "weapon customize"},
    {0xB7EE20, 0x434460, 5448, 0, "golden ammo ready"},
};
constexpr int kKindCount = static_cast<int>(sizeof(kKinds) / sizeof(kKinds[0]));
constexpr size_t kCallbackPart = 104;  // block + : what the body's list holds
constexpr size_t kOnState = 96;        // block + : u8, 1 = on (0 off, 2 / 3 on the way)

using BindFn = void (*)(uint8_t*);
BindFn g_bind[kKindCount] = {};

struct Bound {
  uint8_t* block;
  int kind;
  uint8_t* holder;  // the entity whose script the block is in (a player's body: that player's own script)
  uint8_t* body;    // the body whose list it is in (null: none)
};
std::vector<Bound> g_bound;
void* g_level = nullptr;
uint8_t* g_body = nullptr;  // the body this PC controlled at the last look
int g_told = 0, g_told_written = 0, g_lab_told = 0, g_told_other = 0;
bool g_lab = false;

uint8_t* controlled() {
  uint8_t* level = game::ref<uint8_t*>(game::kLevel);
  return level ? *reinterpret_cast<uint8_t**>(level + game::kLevelControlled) : nullptr;
}

bool in_session() { return game::ref<uintptr_t>(game::kNetHost) > 1 && game::ref<uint8_t>(game::kNetGame); }

bool in_list(uint8_t* body, size_t list, const uint8_t* item) {
  if (!body || IsBadReadPtr(body + list, 12)) return false;
  uint8_t* const* p = *reinterpret_cast<uint8_t* const* const*>(body + list);
  unsigned n = *reinterpret_cast<const uint16_t*>(body + list + 10);
  if (!p || n > 4096 || IsBadReadPtr(p, n * sizeof(void*))) return false;
  for (unsigned i = 0; i < n; ++i)
    if (p[i] == item) return true;
  return false;
}

void take_out(uint8_t* body, const Kind& kind, uint8_t* block) {  // (the game's own: exe+44C0D0 compares with block + 104)
  reinterpret_cast<unsigned (*)(uint8_t*, uint8_t*)>(game::at(0x44C0D0))(body + kind.list, block);
}

// Another level (or none): its blocks are other objects.
void same_level() {
  void* level = game::ref<void*>(game::kLevel);
  if (level == g_level) return;
  g_level = level;
  g_bound.clear();
  g_body = nullptr;
}

// A joined game makes the level's blocks twice: from the level's data (its script starts and turns them on) and
// then from the host's save, which takes the place of the first ones - they are gone. So is everything of a
// level that is loaded anew. What was remembered before is forgotten there.
std::atomic<bool> g_forget{false};
void on_log(const char* line) {
  if (strstr(line, "loading content\\maps\\") || strstr(line, "load save bin")) g_forget.store(true);
}

// How many of each kind the body's lists hold (the log: the host's against a joined game's).
void log_lists(uint8_t* body, const char* when) {
  std::string s;
  for (const Kind& kind : kKinds) {
    if (IsBadReadPtr(body + kind.list, 12)) continue;
    unsigned n = *reinterpret_cast<const uint16_t*>(body + kind.list + 10);
    if (n) s += std::string(" ") + kind.name + " " + std::to_string(n) + ",";
  }
  LOGI("triggers: %s: this PC's body %p holds:%s", when, static_cast<void*>(body), s.empty() ? " none" : s.c_str());
}
uint8_t* g_list_body = nullptr;
uint64_t g_list_at = 0;

void forget_if_loaded() {
  if (!g_forget.exchange(false)) return;
  g_bound.clear();
  g_body = nullptr;
  g_list_body = nullptr;
}

void bound(int k, uint8_t* block) {
  forget_if_loaded();
  same_level();
  uint8_t* own = controlled();
  g_bind[k](block);
  const Kind& kind = kKinds[k];
  bool on_own = own && in_list(own, kind.list, block + kCallbackPart);
  bool names_one = kind.reference && *reinterpret_cast<uint16_t*>(block + kind.reference + 26) != 0;
  if (g_lab && k == 0 && g_lab_told++ < 60) {  // the gas mask's: what the game's own getter answers for it
    uint8_t* stands_for = reinterpret_cast<uint8_t* (*)(uint8_t*)>(game::at(0x4B6860))(block);
    uint8_t* script = reinterpret_cast<uint8_t* (*)(uint8_t*)>((*reinterpret_cast<void***>(block))[40 / 8])(block);
    uint8_t* holder = script && !IsBadReadPtr(script + 88, 8) ? *reinterpret_cast<uint8_t**>(script + 88) : nullptr;
    const char* holder_name = "?";
    if (holder && !IsBadReadPtr(holder + game::kEntityName, 8)) {
      const uint8_t* s = *reinterpret_cast<const uint8_t* const*>(holder + game::kEntityName);
      if (s && !IsBadReadPtr(s + 0x14, 4)) holder_name = reinterpret_cast<const char*>(s) + 0x14;
    }
    LOGI("triggers lab: '%s' %p (state %u) on: this PC's body %p, in its list %d, entity links %u, the game's entity for it %p; "
         "its script %p is held by %p '%s' (id %X, class +%llX)",
         kind.name, static_cast<void*>(block), block[kOnState], static_cast<void*>(own), on_own ? 1 : 0,
         *reinterpret_cast<uint16_t*>(block + kind.reference + 26), static_cast<void*>(stands_for), static_cast<void*>(script),
         static_cast<void*>(holder), holder_name, holder && !IsBadReadPtr(holder + game::kEntityId, 2) ? *reinterpret_cast<uint16_t*>(holder + game::kEntityId) : 0,
         holder && !IsBadReadPtr(holder, 8) ? static_cast<unsigned long long>(*reinterpret_cast<uintptr_t*>(holder) - game::at(0)) : 0ull);
  }
  uint8_t* holder = holder_of(block);
  uint8_t* goes_to = own;
  if (game::ref<uint8_t>(game::kNetGame) && is_body(holder) && holder != own) {
    // A player body's own script (each body has three: the gas mask, the filters, ...), of a body this PC does not
    // control: another player's copy here, or this PC's next body before it is handed over. The game writes its
    // triggers into the level's player - this PC's body - and the other player's script then ran here on this PC's
    // player's deeds: on the host's PC the friend's copy choked on the host's gas, its scene took the host's camera
    // down and asked for the death menu (0.5.4, the real game of 2026-12-05). It waits for its own body instead.
    if (own && on_own) take_out(own, kind, block);
    goes_to = nullptr;
    if (g_told_other++ < 30)
      LOGI("triggers: '%s' (%p) of the own script of body %X is not this PC's player's: kept out of this PC's body",
           kind.name, static_cast<void*>(block), *reinterpret_cast<uint16_t*>(holder + game::kEntityId));
  } else if (!on_own && (own || names_one)) {
    return;  // it stands for another entity: not the player's
  }
  for (Bound& b : g_bound)
    if (b.block == block) {
      b.body = goes_to;
      b.holder = holder;
      return;
    }
  if (g_bound.size() < 4096) g_bound.push_back({block, k, holder, goes_to});
  if (!own && g_told++ < 40)
    LOGI("triggers: the level's '%s' trigger (%p) is on before this PC has a body: it is written into the body when it comes",
         kind.name, static_cast<void*>(block));
}

template <int K>
void on_bind(uint8_t* block) {
  bound(K, block);
}

template <int... K>
void hook_all(std::integer_sequence<int, K...>) {
  (patch::hook(kKinds[K].name, game::at(kKinds[K].bind), reinterpret_cast<void*>(&on_bind<K>), reinterpret_cast<void**>(&g_bind[K])), ...);
}

bool g_on = false;

}  // namespace

void tick() {
  if (!g_on) return;
  forget_if_loaded();
  same_level();
  uint8_t* own = controlled();
  if (own && in_session() && own != g_list_body && g_list_at == 0) g_list_at = GetTickCount64() + 5000;
  if (g_list_at && GetTickCount64() >= g_list_at) {  // (5 s after a new body: what its lists hold)
    g_list_at = 0;
    g_list_body = own;
    if (own) log_lists(own, "5 s after the body came");
  }
  if (own == g_body) return;
  g_body = own;
  if (!own || g_bound.empty() || !in_session()) return;
  int written = 0, off = 0, gone = 0, others = 0;
  for (Bound& b : g_bound) {
    if (b.body == own) continue;
    const Kind& kind = kKinds[b.kind];
    if (IsBadReadPtr(b.block, 0x100) || *reinterpret_cast<uintptr_t*>(b.block) != game::at(kind.vtable)) {
      b.body = own;  // not that block any more: left alone
      ++gone;
      continue;
    }
    if (b.block[kOnState] != 1) {  // off now: when the script turns it on again, it goes into the body there is then
      ++off;
      continue;
    }
    if (is_body(b.holder) && b.holder != own) {  // another player's own script: never this PC's player's
      if (in_list(own, kind.list, b.block + kCallbackPart)) take_out(own, kind, b.block);
      ++others;
      continue;
    }
    if (!in_list(own, kind.list, b.block + kCallbackPart)) {
      g_bind[b.kind](b.block);
      if (in_list(own, kind.list, b.block + kCallbackPart)) {
        ++written;
        if (g_told_written++ < 60) LOGI("triggers: the level's '%s' trigger (%p) is written into this PC's body now", kind.name, static_cast<void*>(b.block));
      }
    }
    b.body = own;
  }
  LOGI("triggers: this PC's body is %p now: %d of the level's player triggers written into it (%d off, %d gone, %d of other "
       "players' own scripts, %zu known)", static_cast<void*>(own), written, off, gone, others, g_bound.size());
}

void install(const Config& cfg) {
  if (cfg.net_mode == Config::NetMode::Off || !cfg.net_player_triggers) return;
  hook_all(std::make_integer_sequence<int, kKindCount>{});
  engine::on_log(&on_log);
  g_lab = cfg.lab;
  g_on = true;
}

}  // namespace triggers
