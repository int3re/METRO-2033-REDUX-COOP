#include "mod/weapons.h"

#include <windows.h>
#include <shlobj.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "common/log.h"
#include "mod/game.h"
#include "mod/link.h"
#include "mod/patch.h"

namespace net {
uint8_t* entity_by_id(uint16_t id);
}

namespace weapons {
namespace {

Config g_cfg;

// The game's stream of an entity (what its clone writes and reads).
constexpr uintptr_t kMakeStream = 0x698680;   // (stream** out, storage** (null: a new one), int 1 = write, u8 flags, ctx*)
constexpr uintptr_t kSerialize = 0x686DB0;    // (server*, handle** entity, stream**): header + the entity's own data
constexpr uintptr_t kStreamGone = 0x92E0;     // (x, stream*): the stream is let go once nobody holds it (+20 = 0)
constexpr uintptr_t kStorageGrow = 0x2790;    // ({base**, cursor, u32 capacity}*, u32 bytes, 0, 0)
constexpr size_t kStreamBuffer = 144;         // stream + : its buffer {base**, cursor, u32 capacity}
constexpr size_t kStreamRefs = 20;            // stream + : i32 holders
constexpr uint8_t kStreamFlags = 0x10;        // as the clone (without its id map)

constexpr size_t kEntityChildren = 336, kEntityChildCount = 346;  // entity + : handle* [count]; u16 count
constexpr size_t kEntityParentHandle = 280;                        // entity + : handle* of the parent (null: none)
constexpr size_t kItemEntity = 0x430;                              // an inventory's item = its entity + this
constexpr size_t kInventoryItems = 0xF0, kInventoryItemCount = 0xFA;
constexpr size_t kMagazine = 0x448;                                // a firearm + : u32 rounds in the magazine
constexpr uint8_t kNoSlot = 255;
constexpr uintptr_t kNewId = 0x23030;         // (server + 328): a free id - 256 (what the clone list takes its ids with)
constexpr size_t kServerIds = 328;

uint16_t id_of(const uint8_t* e) { return *reinterpret_cast<const uint16_t*>(e + game::kEntityId); }

const char* name_of(const uint8_t* e) {
  const uint8_t* n = e ? *reinterpret_cast<uint8_t* const*>(e + game::kEntityName) : nullptr;
  return n ? reinterpret_cast<const char*>(n) + 0x14 : "";
}

uint8_t* item_of(uint8_t* e) {
  using AsItem = uint8_t* (*)(uint8_t*);
  return e ? (*reinterpret_cast<AsItem**>(e))[game::kEntityAsItem / 8](e) : nullptr;
}

uint16_t parent_id(const uint8_t* e) {
  uint8_t** h = *reinterpret_cast<uint8_t** const*>(e + kEntityParentHandle);
  return h && *h ? id_of(*h - game::kEntityHandle) : 0xFFFF;
}

bool weapon_slot(int slot) { return slot == 1 || slot == 2 || slot == 16; }

// The weapons of a player's body (the inventory of the player this PC controls): {slot, entity}.
std::vector<std::pair<int, uint8_t*>> weapons_of(uint8_t* body) {
  std::vector<std::pair<int, uint8_t*>> out;
  uint8_t* inv = body ? *reinterpret_cast<uint8_t**>(body + game::kActorInventory) : nullptr;
  if (!inv || *reinterpret_cast<uintptr_t*>(inv) != game::at(game::kPlayerInventory)) return out;
  uint8_t** items = *reinterpret_cast<uint8_t***>(inv + kInventoryItems);
  unsigned n = *reinterpret_cast<uint16_t*>(inv + kInventoryItemCount);
  for (unsigned k = 0; k < n && k < 256 && items; ++k) {
    uint8_t* item = items[k];
    if (!item || IsBadReadPtr(item, 0x100)) continue;
    int slot = item[game::kItemSlot];
    if (weapon_slot(slot)) out.push_back({slot, item - kItemEntity});
  }
  return out;
}

// --- one entity as bytes --------------------------------------------------------------------------------
using SerializeFn = int64_t (*)(void*, void**, void**);
SerializeFn g_serialize = nullptr;

struct Part {
  uint16_t id = 0xFFFF, parent = 0xFFFF;  // in the world it was written in
  uint8_t slot = kNoSlot;                 // the weapon's inventory slot; its parts: kNoSlot
  uint16_t head = 0;                      // where the header's u16 id (then u16 parent) is in the bytes
  uint32_t rounds = 0;                    // a weapon: the rounds in its magazine (not among what the game writes)
  std::string name;
  std::vector<uint8_t> bytes;
};
using Set = std::vector<Part>;  // per weapon its parts (children first) and then the weapon itself

bool write_entity(uint8_t* e, std::vector<uint8_t>& out) {
  void* server = game::ref<void*>(game::kServer);
  void* handle = *reinterpret_cast<void**>(e + game::kEntityHandle);
  if (!server || !handle || !g_serialize) return false;
  void* stream = nullptr;
  void* storage = nullptr;
  using Make = void** (*)(void**, void**, int, uint8_t, void*);
  reinterpret_cast<Make>(game::at(kMakeStream))(&stream, &storage, 1, kStreamFlags, nullptr);
  if (!stream) return false;
  uint8_t* s = static_cast<uint8_t*>(stream);
  uint8_t* buf = *reinterpret_cast<uint8_t**>(s + kStreamBuffer);
  out.clear();
  if (!buf || !*reinterpret_cast<uint8_t**>(buf)) return false;
  // (a new stream has already written its own first byte: what the entity writes comes after it, and a stream
  // made to read these bytes back writes that byte itself)
  size_t start = *reinterpret_cast<uint8_t**>(buf + 8) - **reinterpret_cast<uint8_t***>(buf);
  g_serialize(server, &handle, &stream);
  uint8_t* base = **reinterpret_cast<uint8_t***>(buf);
  uint8_t* cur = *reinterpret_cast<uint8_t**>(buf + 8);
  if (base && cur > base + start && cur - base < (1 << 20)) out.assign(base + start, cur);
  int& refs = *reinterpret_cast<int*>(s + kStreamRefs);
  if (--refs == 0) reinterpret_cast<int64_t (*)(void*, void*)>(game::at(kStreamGone))(nullptr, stream);
  return !out.empty();
}

// One weapon with its parts, children first (as the game's clone list has them).
bool write_tree(uint8_t* e, uint8_t slot, Set& set, int depth) {
  if (depth > 4 || set.size() > 40) return false;
  uint8_t* list = *reinterpret_cast<uint8_t**>(e + kEntityChildren);
  unsigned n = *reinterpret_cast<uint16_t*>(e + kEntityChildCount);
  for (unsigned i = 0; i < n && i < 16 && list; ++i) {
    uint8_t** h = *reinterpret_cast<uint8_t***>(list + 8 * i);
    uint8_t* child = h && *h ? *h - game::kEntityHandle : nullptr;
    if (child && !write_tree(child, kNoSlot, set, depth + 1)) return false;
  }
  Part p;
  p.id = id_of(e);
  p.parent = parent_id(e);
  p.slot = slot;
  p.name = name_of(e);
  if (slot != kNoSlot) p.rounds = *reinterpret_cast<uint32_t*>(e + kMagazine);
  if (!write_entity(e, p.bytes)) {
    LOGW("weapons: '%s' (%X) could not be written", p.name.c_str(), p.id);
    return false;
  }
  // The header: u32 class, u32 static data key, the attach bone, u16 id, u16 parent, ...
  bool found = false;
  for (size_t o = 8; o + 4 <= p.bytes.size() && o < 96; ++o) {
    uint16_t a, b;
    memcpy(&a, &p.bytes[o], 2);
    memcpy(&b, &p.bytes[o + 2], 2);
    if (a == p.id && b == p.parent) {
      p.head = static_cast<uint16_t>(o);
      found = true;
      break;
    }
  }
  if (!found) {
    LOGW("weapons: '%s' (%X): no id %X / parent %X in its header", p.name.c_str(), p.id, p.id, p.parent);
    return false;
  }
  set.push_back(std::move(p));
  return true;
}

Set write_weapons(uint8_t* body) {
  Set set;
  for (int want : {16, 2, 1}) {
    for (auto& [slot, e] : weapons_of(body)) {
      if (slot != want) continue;
      Set one;
      if (write_tree(e, static_cast<uint8_t>(slot), one, 0)) set.insert(set.end(), one.begin(), one.end());
    }
  }
  return set;
}

// --- a set on the wire and in the file ----------------------------------------------------------------------
void put16(std::vector<uint8_t>& b, uint16_t v) { b.push_back(v & 0xFF), b.push_back(v >> 8); }

std::vector<uint8_t> pack(const Set& set) {
  std::vector<uint8_t> b;
  b.push_back(static_cast<uint8_t>(set.size()));
  for (const Part& p : set) {
    put16(b, p.id), put16(b, p.parent), b.push_back(p.slot), put16(b, p.head);
    put16(b, static_cast<uint16_t>(p.rounds & 0xFFFF)), put16(b, static_cast<uint16_t>(p.rounds >> 16));
    put16(b, static_cast<uint16_t>(p.bytes.size()));
    b.push_back(static_cast<uint8_t>(p.name.size() > 60 ? 60 : p.name.size()));
    b.insert(b.end(), p.name.begin(), p.name.begin() + (p.name.size() > 60 ? 60 : p.name.size()));
    b.insert(b.end(), p.bytes.begin(), p.bytes.end());
  }
  return b;
}

bool unpack(const uint8_t* d, size_t size, Set& set) {
  set.clear();
  if (size < 1) return false;
  size_t at = 1;
  unsigned n = d[0];
  auto get16 = [&](uint16_t& v) {
    if (at + 2 > size) return false;
    v = static_cast<uint16_t>(d[at] | (d[at + 1] << 8));
    at += 2;
    return true;
  };
  for (unsigned i = 0; i < n; ++i) {
    Part p;
    uint16_t len = 0;
    if (!get16(p.id) || !get16(p.parent) || at + 1 > size) return false;
    p.slot = d[at++];
    uint16_t lo = 0, hi = 0;
    if (!get16(p.head) || !get16(lo) || !get16(hi) || !get16(len) || at + 1 > size) return false;
    p.rounds = lo | static_cast<uint32_t>(hi) << 16;
    unsigned nl = d[at++];
    if (at + nl + len > size) return false;
    p.name.assign(reinterpret_cast<const char*>(d + at), nl);
    at += nl;
    p.bytes.assign(d + at, d + at + len);
    at += len;
    if (p.head + 4u > p.bytes.size()) return false;
    set.push_back(std::move(p));
  }
  return true;
}

std::string describe(const Set& set) {
  std::string s;
  size_t bytes = 0;
  for (const Part& p : set) {
    bytes += p.bytes.size();
    if (p.slot != kNoSlot && s.size() < 300) s += " " + std::to_string(p.slot) + ":'" + p.name + "'";
  }
  return std::to_string(set.size()) + " entities, " + std::to_string(bytes) + " bytes:" + s;
}

std::wstring set_file() {
  wchar_t folder[MAX_PATH] = {};
  if (!g_cfg.lab_userdir.empty())
    lstrcpynW(folder, g_cfg.lab_userdir.c_str(), MAX_PATH);
  else if (g_cfg.lab || !SHGetSpecialFolderPathW(nullptr, folder, CSIDL_APPDATA, FALSE))
    return L"";
  std::wstring dir = std::wstring(folder) + L"\\metronet";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir + L"\\weapons.bin";
}

// --- a joined game: its own set -------------------------------------------------------------------------
Set g_mine;                    // this player's own weapons, last written
bool g_mine_loaded = false;
uint64_t g_written_at = 0, g_sent_at = 0;
uint32_t g_sent_connection = 0;
int g_sent_slot = -1;          // the player slot this PC had when the set went last
bool g_dirty = false;          // written, not yet sent
uint16_t g_body = 0xFFFF;      // the body of this PC's player the weapons are read from
bool g_body_own = false;       // that body came with this player's own weapons
bool g_body_adopted = false;   // its weapons have been written as this player's own once (they are theirs since)
std::vector<uint16_t> g_body_weapons;  // the weapons it came with (ids)

void load_mine() {
  if (g_mine_loaded) return;
  g_mine_loaded = true;
  std::wstring path = set_file();
  FILE* f = path.empty() ? nullptr : _wfopen(path.c_str(), L"rb");
  if (!f) return;
  std::vector<uint8_t> b;
  uint8_t chunk[4096];
  for (size_t got; (got = fread(chunk, 1, sizeof(chunk), f)) > 0;) b.insert(b.end(), chunk, chunk + got);
  fclose(f);
  if (unpack(b.data(), b.size(), g_mine)) {
    LOGI("weapons: this player's own weapons from the last game: %s", describe(g_mine).c_str());
    g_dirty = !g_mine.empty();
  } else {
    g_mine.clear();
  }
}

void save_mine() {
  std::wstring path = set_file();
  FILE* f = path.empty() ? nullptr : _wfopen(path.c_str(), L"wb");
  if (!f) return;
  std::vector<uint8_t> b = pack(g_mine);
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}

bool same(const Set& a, const Set& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (a[i].slot != b[i].slot || a[i].rounds != b[i].rounds || a[i].bytes != b[i].bytes) return false;
  return true;
}

// --- the host: each joined player's set; the substitution of a body being made ------------------------------
Set g_of_slot[32];

struct Armed {
  uint16_t src = 0xFFFF, copy = 0xFFFF;
  uint8_t slot = kNoSlot;
  std::vector<uint8_t> bytes;
};
struct Pending {
  bool set = false;
  std::vector<Armed> entries;
};
Pending g_pending[32];         // per body slot: what the next spawn event of that slot carries
std::vector<Armed> g_armed;    // the spawn being made right now
int g_armed_for = -1;

void on_weapons(int from, const uint8_t* data, size_t size) {
  if (game::ref<int>(game::kNetLocalPlayer) != 0 || from <= 0 || from >= 32) return;
  Set set;
  if (!unpack(data, size, set)) {
    LOGW("weapons: player %d sent weapons that cannot be read (%zu bytes)", from, size);
    return;
  }
  bool changed = !same(set, g_of_slot[from]);
  g_of_slot[from].swap(set);
  if (changed) LOGI("weapons: player %d's own weapons: %s", from, describe(g_of_slot[from]).c_str());
}

// kWeaponsUse: {u8 body slot; u8 count; {u16 source; u16 copy; u8 slot; u16 length; bytes}[count]}
void on_weapons_use(int, const uint8_t* d, size_t size) {
  if (size < 2 || d[0] >= 32) return;
  Pending p;
  p.set = true;
  size_t at = 2;
  for (unsigned i = 0; i < d[1]; ++i) {
    if (at + 7 > size) return;
    Armed a;
    a.src = static_cast<uint16_t>(d[at] | (d[at + 1] << 8));
    a.copy = static_cast<uint16_t>(d[at + 2] | (d[at + 3] << 8));
    a.slot = d[at + 4];
    unsigned len = d[at + 5] | (d[at + 6] << 8);
    at += 7;
    if (at + len > size) return;
    a.bytes.assign(d + at, d + at + len);
    at += len;
    p.entries.push_back(std::move(a));
  }
  g_pending[d[0]] = std::move(p);
}

// The clone makes every entry's copy by exe+6889C0: it writes the original into the clone's stream and makes the
// copy from that stream. The stream of a clone shares one dictionary among its entries (a string is written as
// its number there), so bytes written elsewhere cannot go into it: an armed entry's copy is made the same way
// from a stream of its own - the bytes as written without a dictionary - with the clone's id, parent and place.
using CloneOneFn = void* (*)(void*, void**, void**, void**, void**, void*, void*, uint64_t, uint64_t);
CloneOneFn g_clone_one = nullptr;
constexpr uintptr_t kCloneOne = 0x6889C0;     // (server*, handle** source, handle** parent, handle** out, storage**, ctx*, -, u16 copy id, u8)
constexpr uintptr_t kStreamToRead = 0x6985B0; // (stream*, ctx*): what was written is read from now on
constexpr uintptr_t kMakeFromStream = 0x688C40;  // (server*, 30, handle vector* out, u16 parent id, float m[16]*, stream**, -, u16 id, u8)
constexpr uintptr_t kSetHandle = 0xAED0;      // (handle** slot, old, new)
constexpr uintptr_t kFreeHandles = 0xA640;    // (handle vector*)

// (by the copy's id: an entry the host's weapons had too few of has another entry's original as its own)
const Armed* armed_for(uint16_t copy) {
  for (const Armed& a : g_armed)
    if (a.copy == copy && !a.bytes.empty()) return &a;
  return nullptr;
}

void* on_clone_one(void* server, void** src, void** parent, void** out, void** storage, void* ctx, void* x, uint64_t copy, uint64_t flag) {
  const Armed* a = g_armed.empty() || !src || !*src || !*reinterpret_cast<uint8_t**>(*src) ? nullptr : armed_for(copy & 0xFFFF);
  if (!a) return g_clone_one(server, src, parent, out, storage, ctx, x, copy, flag);
  void* stream = nullptr;
  void* own_storage = nullptr;
  using Make = void** (*)(void**, void**, int, uint8_t, void*);
  reinterpret_cast<Make>(game::at(kMakeStream))(&stream, &own_storage, 1, kStreamFlags, nullptr);
  uint8_t* s = static_cast<uint8_t*>(stream);
  uint8_t* buf = s ? *reinterpret_cast<uint8_t**>(s + kStreamBuffer) : nullptr;
  if (!buf || !*reinterpret_cast<uint8_t**>(buf)) {
    LOGW("weapons: no stream for the copy %X: it is made from the host's %X", static_cast<unsigned>(copy & 0xFFFF), a->src);
    return g_clone_one(server, src, parent, out, storage, ctx, x, copy, flag);
  }
  size_t used = *reinterpret_cast<uint8_t**>(buf + 8) - **reinterpret_cast<uint8_t***>(buf);
  if (used + a->bytes.size() + 64 > *reinterpret_cast<uint32_t*>(buf + 16))
    reinterpret_cast<int64_t (*)(void*, int, int, int)>(game::at(kStorageGrow))(buf, static_cast<int>(used + a->bytes.size() + 64), 0, 0);
  uint8_t*& cur = *reinterpret_cast<uint8_t**>(buf + 8);
  memcpy(cur, a->bytes.data(), a->bytes.size());
  cur += a->bytes.size();
  reinterpret_cast<int64_t (*)(void*, void*)>(game::at(kStreamToRead))(stream, nullptr);
  uint16_t parent_id = 0xFFFF;
  if (parent && *parent && *reinterpret_cast<uint8_t**>(*parent))
    parent_id = *reinterpret_cast<uint16_t*>(*reinterpret_cast<uint8_t**>(*parent) - game::kEntityHandle + game::kEntityId);
  uint8_t* original = *reinterpret_cast<uint8_t**>(*src) - game::kEntityHandle;
  struct Handles {
    void** data;
    uint16_t capacity, size;
    uint32_t pad;
  } made = {};
  int& refs = *reinterpret_cast<int*>(s + kStreamRefs);
  ++refs;
  void* reader = stream;
  using MakeFrom = void* (*)(void*, uint32_t, Handles*, uint32_t, void*, void**, void*, uint64_t, uint64_t);
  reinterpret_cast<MakeFrom>(game::at(kMakeFromStream))(server, 30, &made, parent_id, original + 0xC0, &reader, nullptr, copy & 0xFFFF,
                                                        flag & 0xFF);
  --refs;
  void* got = made.data && made.size ? made.data[0] : nullptr;
  if (got && got != *out) reinterpret_cast<void (*)(void**, void*, void*)>(game::at(kSetHandle))(out, *out, got);
  uint8_t* copy_entity = *out && *reinterpret_cast<uint8_t**>(*out) ? *reinterpret_cast<uint8_t**>(*out) - game::kEntityHandle : nullptr;
  if (copy_entity) *reinterpret_cast<uint32_t*>(copy_entity + game::kEntityFlags) |= 0x10000;
  reinterpret_cast<void (*)(Handles*)>(game::at(kFreeHandles))(&made);
  if (--refs == 0) reinterpret_cast<int64_t (*)(void*, void*)>(game::at(kStreamGone))(nullptr, stream);
  LOGD("weapons: copy %X made from that player's own bytes (%zu) instead of from %X: %s", static_cast<unsigned>(copy & 0xFFFF),
       a->bytes.size(), a->src, copy_entity ? name_of(copy_entity) : "NOTHING");
  return nullptr;
}

}  // namespace

void install(const Config& cfg) {
  g_cfg = cfg;
  if (!cfg.net_own_weapons || cfg.net_mode == Config::NetMode::Off) return;
  g_serialize = reinterpret_cast<SerializeFn>(game::at(kSerialize));
  patch::hook("one entry of a clone", game::at(kCloneOne), reinterpret_cast<void*>(&on_clone_one), reinterpret_cast<void**>(&g_clone_one));
  link::on(link::kWeapons, &on_weapons);
  link::on(link::kWeaponsUse, &on_weapons_use);
}

void body_ready(uint8_t* body) {
  if (!g_serialize || !body) return;
  g_body = id_of(body);
  g_body_weapons.clear();
  g_body_adopted = false;
  // The rounds in the magazines are not among what the game writes of a weapon: this player's own go in here.
  std::string said;
  for (auto& [slot, e] : weapons_of(body)) {
    g_body_weapons.push_back(id_of(e));
    if (!g_body_own) continue;
    for (const Part& p : g_mine) {
      if (p.slot != slot) continue;
      uint32_t& now = *reinterpret_cast<uint32_t*>(e + kMagazine);
      if (now != p.rounds && p.rounds < 1000) {
        said += " " + std::to_string(slot) + ": " + std::to_string(now) + "->" + std::to_string(p.rounds);
        now = p.rounds;
      }
      break;
    }
  }
  if (!said.empty()) LOGI("weapons: the rounds in this player's own magazines:%s", said.c_str());
  g_dirty = !g_mine.empty();  // (sent again: the host keeps it only while this player is in its game)
  if (g_cfg.lab) lab_log(body, "the new body");
}

void send_mine(bool only_new_connection);

void keep(uint8_t* body) {
  if (!g_serialize || !body || game::ref<int>(game::kNetLocalPlayer) <= 0) return;
  load_mine();
  uint64_t now = GetTickCount64();
  // Written again when a weapon, its rounds or its parts changed (at most every 3 s), else every 30 s.
  std::vector<uint32_t> sign;
  std::vector<uint16_t> ids;
  for (auto& [slot, e] : weapons_of(body)) {
    ids.push_back(id_of(e));
    sign.push_back(static_cast<uint32_t>(slot) << 24 | id_of(e));
    sign.push_back(*reinterpret_cast<uint32_t*>(e + kMagazine));
    sign.push_back(*reinterpret_cast<uint16_t*>(e + kEntityChildCount));
  }
  static std::vector<uint32_t> s_sign;
  bool changed = sign != s_sign;
  if (id_of(body) == g_body && now - g_written_at >= (changed ? 3000u : 30000u)) {
    g_written_at = now;
    s_sign = sign;
    // A body that came with the host's weapons (this player's own did not reach it) is read only once the
    // player has changed a weapon: else the host's weapons would take the place of this player's own.
    if (g_body_own || g_body_adopted || g_mine.empty() || ids != g_body_weapons) {
      g_body_adopted = true;
      Set now_set = write_weapons(body);
      if (!now_set.empty() && !same(now_set, g_mine)) {
        g_mine.swap(now_set);
        g_dirty = true;
        save_mine();
      }
    }
  }
  send_mine(false);
}

void send_mine(bool only_new_connection) {
  if (!g_serialize || g_mine.empty()) return;
  int slot = game::ref<int>(game::kNetLocalPlayer);
  if (slot <= 0) return;
  uint64_t now = GetTickCount64();
  bool fresh = link::connections() != g_sent_connection || slot != g_sent_slot;
  if (!fresh && (only_new_connection || !g_dirty || now - g_sent_at < 5000)) return;
  std::vector<uint8_t> b = pack(g_mine);
  if (link::send(link::kWeapons, b.data(), b.size(), true)) {
    g_sent_at = now;
    g_dirty = false;
    g_sent_connection = link::connections();
    g_sent_slot = slot;
    LOGI("weapons: this player's own weapons went to the host: %s", describe(g_mine).c_str());
  }
}

void joined_tick() {
  if (!g_serialize || game::ref<int>(game::kNetLocalPlayer) <= 0) return;
  load_mine();
  send_mine(true);  // (at a new connection at once: the host makes the first body with them too)
}

uint16_t body_list(int slot, uint16_t* d, uint16_t n) {
  if (!g_serialize || slot <= 0 || slot >= 32 || n < 2) return n;
  g_pending[slot] = Pending{};
  const Set& set = g_of_slot[slot];
  if (set.empty()) return n;
  const uint16_t root_src = d[(n - 1) * 3], root_copy = d[(n - 1) * 3 + 1];
  // The host's weapons in the list (children of the body in slots 1 / 2 / 16) and their parts.
  std::vector<bool> marked(n, false);
  std::vector<uint16_t> marked_copies;
  for (uint16_t i = 0; i + 1 < n; ++i) {
    if (d[i * 3 + 2] != root_copy) continue;
    uint8_t* src = net::entity_by_id(d[i * 3]);
    uint8_t* item = src ? item_of(src) : nullptr;
    if (item && weapon_slot(item[game::kItemSlot])) marked[i] = true, marked_copies.push_back(d[i * 3 + 1]);
  }
  for (bool again = true; again;) {
    again = false;
    for (uint16_t i = 0; i + 1 < n; ++i) {
      if (marked[i]) continue;
      for (uint16_t c : marked_copies)
        if (d[i * 3 + 2] == c) {
          marked[i] = true, marked_copies.push_back(d[i * 3 + 1]), again = true;
          break;
        }
    }
  }
  struct Entry {
    uint16_t src, copy, parent;
  };
  std::vector<Entry> pool, kept;
  for (uint16_t i = 0; i + 1 < n; ++i) (marked[i] ? pool : kept).push_back({d[i * 3], d[i * 3 + 1], d[i * 3 + 2]});
  // Each of the player's weapons (its parts, then itself) takes as many of those entries as it has entities; when
  // the host has fewer, a new id is taken the way the clone takes its ids, with one of the host's originals (any
  // child of the body: it only lends its place) - the copy is made from the bytes all the same.
  uint16_t filler = !pool.empty() ? pool[0].src : 0xFFFF;
  for (const Entry& e : kept)
    if (filler == 0xFFFF && e.parent == root_copy) filler = e.src;
  uint8_t* server = game::ref<uint8_t*>(game::kServer);
  if (filler == 0xFFFF || !server) return n;
  std::vector<Entry> slots = pool;
  std::vector<Entry> made;
  std::vector<Armed> armed;
  size_t next = 0;
  std::string said, skipped;
  for (size_t g = 0; g < set.size();) {
    size_t end = g;
    while (end < set.size() && set[end].slot == kNoSlot) ++end;
    if (end >= set.size()) break;  // (parts without their weapon)
    size_t count = end - g + 1;
    while (slots.size() < next + count) {
      uint16_t id = static_cast<uint16_t>(reinterpret_cast<uint16_t (*)(void*)>(game::at(kNewId))(server + kServerIds) + 256);
      if (id < 256 || id == 0xFFFF) break;
      slots.push_back({filler, id, root_copy});
    }
    if (slots.size() < next + count) {
      skipped += " '" + set[end].name + "' (" + std::to_string(count) + ")";
      g = end + 1;
      continue;
    }
    // part k of the group -> entry next + k; the parent of each by its id in the player's world
    auto entry_of = [&](uint16_t world_id) -> const Entry* {
      for (size_t k = 0; k < count; ++k)
        if (set[g + k].id == world_id) return &slots[next + k];
      return nullptr;
    };
    for (size_t k = 0; k < count; ++k) {
      const Part& p = set[g + k];
      const Entry& e = slots[next + k];
      const Entry* parent = p.slot != kNoSlot ? nullptr : entry_of(p.parent);
      if (p.slot == kNoSlot && !parent) {
        LOGW("weapons: '%s' of player %d: the parent %X of its part '%s' is not in it", set[end].name.c_str(), slot, p.parent,
             p.name.c_str());
        return n;
      }
      Armed a;
      a.src = e.src;
      a.copy = e.copy;
      a.slot = p.slot;
      a.bytes = p.bytes;
      uint16_t head_src = e.src, head_parent = parent ? parent->src : root_src;
      memcpy(&a.bytes[p.head], &head_src, 2);
      memcpy(&a.bytes[p.head + 2], &head_parent, 2);
      made.push_back({e.src, e.copy, parent ? parent->copy : root_copy});
      armed.push_back(std::move(a));
    }
    said += " " + std::to_string(set[end].slot) + ":'" + set[end].name + "'";
    next += count;
    g = end + 1;
  }
  if (armed.empty()) {
    LOGW("weapons: player %d's own weapons do not fit the %zu entries of the host's weapons:%s - the body gets the host's",
         slot, pool.size(), skipped.c_str());
    return n;
  }
  uint16_t m = 0;
  for (const Entry& e : kept) d[m * 3] = e.src, d[m * 3 + 1] = e.copy, d[m * 3 + 2] = e.parent, ++m;
  for (const Entry& e : made) d[m * 3] = e.src, d[m * 3 + 1] = e.copy, d[m * 3 + 2] = e.parent, ++m;
  d[m * 3] = root_src, d[m * 3 + 1] = root_copy, d[m * 3 + 2] = 0xFFFF, ++m;
  LOGI("weapons: the body for player %d carries that player's own weapons:%s (%zu entities: %zu entries of the host's weapons, %zu new)%s%s",
       slot, said.c_str(), made.size(), next < pool.size() ? next : pool.size(), next > pool.size() ? next - pool.size() : 0,
       skipped.empty() ? "" : "; left out:", skipped.c_str());
  // Every PC makes the copies itself: the bytes go to all of them before the spawn event.
  std::vector<uint8_t> msg = {static_cast<uint8_t>(slot), static_cast<uint8_t>(armed.size())};
  for (const Armed& a : armed) {
    put16(msg, a.src), put16(msg, a.copy), msg.push_back(a.slot), put16(msg, static_cast<uint16_t>(a.bytes.size()));
    msg.insert(msg.end(), a.bytes.begin(), a.bytes.end());
  }
  link::send(link::kWeaponsUse, msg.data(), msg.size(), true);
  g_pending[slot].set = true;
  g_pending[slot].entries = std::move(armed);
  return m;
}

void spawn_begin(int slot) {
  g_armed.clear();
  g_armed_for = -1;
  if (!g_serialize || slot <= 0 || slot >= 32) return;
  link::drain(link::kWeaponsUse);  // (it came before the event; poll() may not have handed it over yet)
  if (!g_pending[slot].set) return;
  g_armed = std::move(g_pending[slot].entries);
  g_pending[slot] = Pending{};
  g_armed_for = slot;
  if (!g_armed.empty()) LOGI("weapons: the body of player %d is made with that player's own weapons (%zu entities)", slot, g_armed.size());
}

void spawn_end(int slot) {
  if (slot > 0 && slot == game::ref<int>(game::kNetLocalPlayer)) g_body_own = g_armed_for == slot && !g_armed.empty();
  g_armed.clear();
  g_armed_for = -1;
}

bool copy_slot(uint16_t copy, int* slot) {
  for (const Armed& a : g_armed)
    if (a.copy == copy) {
      if (slot) *slot = a.slot;
      return true;
    }
  return false;
}

void forget(int slot) {
  if (slot > 0 && slot < 32 && !g_of_slot[slot].empty()) {
    g_of_slot[slot].clear();
    LOGI("weapons: player %d has left: their weapons are forgotten", slot);
  }
}

void lab_log(uint8_t* body, const char* why) {
  std::string s;
  for (auto& [slot, e] : weapons_of(body)) {
    char one[160];
    snprintf(one, sizeof(one), " %d:%X '%s' class +%llX magazine %u parent %X", slot, id_of(e), name_of(e),
             static_cast<unsigned long long>(*reinterpret_cast<uintptr_t*>(e) - game::base()), *reinterpret_cast<uint32_t*>(e + kMagazine),
             parent_id(e));
    s += one;
  }
  LOGI("weapons: %s %X carries:%s", why, body ? id_of(body) : 0xFFFF, s.c_str());
}

void lab_capture() {
  uint8_t* level = game::ref<uint8_t*>(game::kLevel);
  uint8_t* body = level ? *reinterpret_cast<uint8_t**>(level + game::kLevelControlled) : nullptr;
  if (!body || !g_serialize) return;
  Set set = write_weapons(body);
  for (const Part& p : set) {
    std::string hex;
    for (size_t i = 0; i < p.bytes.size() && i < 40; ++i) {
      char h[4];
      snprintf(h, sizeof(h), "%02X", p.bytes[i]);
      hex += h;
    }
    LOGI("weapons: lab: %X '%s' slot %d parent %X: %zu bytes, id at %u: %s", p.id, p.name.c_str(), p.slot == kNoSlot ? -1 : p.slot,
         p.parent, p.bytes.size(), p.head, hex.c_str());
  }
  g_mine = set;
  g_mine_loaded = true;
  LOGI("weapons: lab: written %s", describe(set).c_str());
  lab_log(body, "lab: the body");
}

void lab_magazine(int n) {
  uint8_t* level = game::ref<uint8_t*>(game::kLevel);
  uint8_t* body = level ? *reinterpret_cast<uint8_t**>(level + game::kLevelControlled) : nullptr;
  if (!body) return;
  for (auto& [slot, e] : weapons_of(body)) *reinterpret_cast<uint32_t*>(e + kMagazine) = static_cast<uint32_t>(n);
  lab_log(body, "lab: magazines set, the body");
}

uint16_t lab_weapon(int slot) {
  uint8_t* level = game::ref<uint8_t*>(game::kLevel);
  uint8_t* body = level ? *reinterpret_cast<uint8_t**>(level + game::kLevelControlled) : nullptr;
  for (auto& [s, e] : weapons_of(body))
    if (s == slot) return id_of(e);
  return 0xFFFF;
}

void lab_give(int slot) {
  if (slot <= 0 || slot >= 32) return;
  g_of_slot[slot] = g_mine;
  LOGI("weapons: lab: player %d's weapons are the ones written here: %s", slot, describe(g_mine).c_str());
}

}  // namespace weapons
