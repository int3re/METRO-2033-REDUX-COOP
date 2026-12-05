#include "mod/ways.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

#include "common/log.h"
#include "mod/engine.h"
#include "mod/game.h"
#include "mod/link.h"
#include "mod/patch.h"

namespace net {
uint8_t* entity_by_id(uint16_t id);
}

namespace ways {
namespace {

constexpr uintptr_t kShellSwitch = 0x72AD90;  // (entity*, u8 on): the restrictor's physics shell on / off
constexpr size_t kObstacleFlags = 512;        // entity + : u32; 0x10000 - solid for the player now
constexpr uint32_t kObstacleBit = 0x10000;

#pragma pack(push, 1)
struct Note {
  uint16_t id;
  uint32_t name;  // FNV-1a of the entity's name (the PCs' ids are the same; the name makes sure)
  uint8_t open;
};
#pragma pack(pop)

Config g_cfg;
using ShellFn = int64_t (*)(uint8_t*, uint8_t);
ShellFn g_shell = nullptr;

std::mutex g_lock;
std::map<uint16_t, uint32_t> g_open;       // the host: what its script let through on this level {id: name hash}
std::vector<Note> g_outbox;                // the host: to tell the joined games
std::vector<int> g_asks;                   // the host: who asked for the whole list
std::vector<Note> g_inbox;                 // a joined game: from the host
std::map<uint16_t, uint32_t> g_host_open;  // a joined game: what the host has open
std::atomic<uint32_t> g_level_seq{0};
std::atomic<bool> g_loading{false};
uint32_t g_asked_seq = 0;
bool g_applying = false;  // the mod itself switches a shell now
int g_told = 0;

int my_slot() { return game::ref<int>(game::kNetLocalPlayer); }
bool net_game() { return game::ref<uintptr_t>(game::kNetHost) > 1 && game::ref<uint8_t>(game::kNetGame); }
bool joined() { return net_game() && my_slot() > 0; }
bool in_session() { return net_game() && my_slot() >= 0 && link::peers() > 0; }
bool level_runs() { return game::ref<void*>(game::kLevel) && game::ref<int>(game::kMapState) != 2 && !g_loading.load(); }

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
uint32_t& obstacle_flags(uint8_t* e) { return *reinterpret_cast<uint32_t*>(e + kObstacleFlags); }

int64_t on_shell(uint8_t* e, uint8_t on) {
  if (!e || g_applying) return g_shell(e, on);
  uint16_t id = id_of(e);
  if (joined()) {
    if (on) {
      bool open_there = false;
      {
        std::lock_guard<std::mutex> hold(g_lock);
        auto it = g_host_open.find(id);
        open_there = it != g_host_open.end() && it->second == hash(name_of(e));
      }
      if (open_there) {
        obstacle_flags(e) &= ~kObstacleBit;
        if (g_told++ < 60) LOGI("ways: this PC's script would make '%s' (%X) solid, but the host's story has it open: it stays open", name_of(e), id);
        return 0;
      }
    }
    return g_shell(e, on);
  }
  // the host (or a game not in a session yet: a level runs alone before a friend comes)
  int64_t r = g_shell(e, on);
  uint32_t h = hash(name_of(e));
  bool told = false;
  {
    std::lock_guard<std::mutex> hold(g_lock);
    bool known = g_open.count(id) != 0;
    if (!on && !known) {
      g_open[id] = h;
      if (g_outbox.size() < 4096) g_outbox.push_back({id, h, 1});
      told = true;
    } else if (on && known) {
      g_open.erase(id);
      if (g_outbox.size() < 4096) g_outbox.push_back({id, h, 0});
      told = true;
    }
  }
  if (told && g_told++ < 60)
    LOGI("ways: this PC's script %s '%s' (%X)", on ? "makes solid again" : "lets the player through", name_of(e), id);
  return r;
}

void send_notes(const std::vector<Note>& notes, int to) {
  for (size_t i = 0; i < notes.size(); i += 60) {
    size_t k = notes.size() - i < 60 ? notes.size() - i : 60;
    std::vector<uint8_t> pack(1 + k * sizeof(Note));
    pack[0] = static_cast<uint8_t>(k);
    memcpy(pack.data() + 1, notes.data() + i, k * sizeof(Note));
    link::send(link::kWays, pack.data(), pack.size(), true, to);
  }
}

void on_ways(int from, const uint8_t* data, size_t size) {
  if (size < 1) return;
  unsigned count = data[0];
  if (size < 1 + count * sizeof(Note)) return;
  std::lock_guard<std::mutex> hold(g_lock);
  if (my_slot() == 0) {  // the host: an empty one asks for the list
    if (from >= 1 && count == 0 && g_asks.size() < 64) g_asks.push_back(from);
    return;
  }
  if (from != 0) return;  // a joined game takes the host's word only
  for (unsigned i = 0; i < count && g_inbox.size() < 4096; ++i) {
    Note n;
    memcpy(&n, data + 1 + i * sizeof(Note), sizeof(Note));
    g_inbox.push_back(n);
  }
}

void on_log(const char* line) {
  if (strstr(line, "loading content\\maps\\") || strstr(line, "load save bin")) {
    g_loading.store(true);
    std::lock_guard<std::mutex> hold(g_lock);
    g_open.clear();
    g_outbox.clear();
    g_inbox.clear();
    g_host_open.clear();
  } else if (strstr(line, "loader_finish: mapstate_running")) {
    g_loading.store(false);
    ++g_level_seq;
  }
}

// A joined game: the host's word about one restrictor.
void apply(const Note& n) {
  if (!n.open) {
    g_host_open.erase(n.id);
    return;
  }
  g_host_open[n.id] = n.name;
  uint8_t* e = net::entity_by_id(n.id);
  if (!e || hash(name_of(e)) != n.name) {
    if (g_told++ < 60) LOGI("ways: the host's story let the player through %X, which this PC does not have as such", n.id);
    return;
  }
  if (!(obstacle_flags(e) & kObstacleBit)) return;  // not solid here: nothing to do (and kept open if the script tries)
  obstacle_flags(e) &= ~kObstacleBit;
  g_applying = true;
  g_shell(e, 0);
  g_applying = false;
  if (g_told++ < 60) LOGI("ways: the host's story let the player through '%s' (%X): open here too", name_of(e), n.id);
}

}  // namespace

void tick() {
  if (!g_shell) return;
  if (!joined()) {  // the host, or not in a session
    std::vector<Note> out, all;
    std::vector<int> asks;
    {
      std::lock_guard<std::mutex> hold(g_lock);
      out.swap(g_outbox);
      asks.swap(g_asks);
      if (!asks.empty())
        for (auto& [id, name] : g_open) all.push_back({id, name, 1});
    }
    if (!in_session()) return;
    if (!out.empty()) send_notes(out, -1);
    for (int slot : asks) {
      LOGI("ways: player %d asks for the ways the host's story opened: %zu", slot, all.size());
      if (!all.empty()) send_notes(all, slot);
    }
    return;
  }
  if (!in_session() || !level_runs()) return;
  uint8_t* level = game::ref<uint8_t*>(game::kLevel);
  if (!*reinterpret_cast<uint8_t**>(level + game::kLevelControlled)) return;  // no body of its own yet
  uint32_t seq = g_level_seq.load();
  if (g_asked_seq != seq) {
    g_asked_seq = seq;
    uint8_t none = 0;
    link::send(link::kWays, &none, 1, true);
  }
  std::vector<Note> in;
  {
    std::lock_guard<std::mutex> hold(g_lock);
    in.swap(g_inbox);
    for (const Note& n : in) apply(n);
  }
}

void lab_obstacle(unsigned id, int on) {
  engine::on_main([id, on] {
    uint8_t* e = net::entity_by_id(static_cast<uint16_t>(id));
    if (!e) {
      LOGI("lab: obstacle %X: no such entity", id);
      return;
    }
    if (on == 1) obstacle_flags(e) |= kObstacleBit;
    if (on == 0) obstacle_flags(e) &= ~kObstacleBit;
    if (on >= 0) reinterpret_cast<ShellFn>(game::at(kShellSwitch))(e, static_cast<uint8_t>(on));  // (through the hook)
    LOGI("lab: obstacle %X '%s': %s for the player (flags %08X)", id, name_of(e), (obstacle_flags(e) & kObstacleBit) ? "SOLID" : "open",
         obstacle_flags(e));
  });
}

void install(const Config& cfg) {
  g_cfg = cfg;
  if (cfg.net_mode == Config::NetMode::Off || !cfg.net_ways) return;
  patch::hook("restrictor shell", game::at(kShellSwitch), reinterpret_cast<void*>(&on_shell), reinterpret_cast<void**>(&g_shell));
  link::on(link::kWays, &on_ways);
  engine::on_log(&on_log);
}

}  // namespace ways
