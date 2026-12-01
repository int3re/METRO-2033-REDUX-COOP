#include "mod/desktext.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "common/log.h"
#include "mod/game.h"
#include "mod/hud.h"

// The main menu's desk has its words written on its things - НАСТРОЙКИ on the radio, НОВАЯ ИГРА on the sheet in the
// typewriter. Each is a "3D text" block of the level's script (actions/hud/3D text, class exe+BE7590); the block
// holds a text item (block + 136, class exe+B87EC0) and gives it to the HUD (exe+D01EA0): exe+66FC60 (hud, item)
// puts it on the HUD's list (+64, the count the word at +74) and marks the list changed (+669), exe+66FBE0 takes it
// off. The HUD (exe+66EBC0, every frame) reads an item like this:
//   vtbl[0] (item, handle** out) -> out   the entity the text hangs on (a counted handle; nullptr: none)
//   vtbl[1] (item) -> its block           only when a game is SAVED (the list goes into the save)
//   vtbl[2] (item)                        "put yourself on the list again" (exe+66EAC0 empties the list first)
//   +8  float[3]  the text's place from the bone, along the text's own axes
//   +20 float     the letters' size (the desk: 70..100)
//   +24 float     a turn in the text's own plane
//   +28 u32       the colour
//   +32 str       the font ('menu', 'main_menu_lcd')       +40 str, +48 kind, +52: the words (exe+707770's Text)
//   +56 str       the bone of the entity's model the text hangs on ('joint1')
//   +64, +68 u32; +73..+75 bytes: copied as they are
// and makes the text's place each frame as bone (of the entity's model, entity + 256) x the entity's matrix
// (entity + 192). Nothing else of the entity is read.
// So the mod's own words are two such items on the same list: they look like the desk's own, stand in the picture's
// depth and move with the camera's sway - before 0.5.0 they were drawn over the picture, flat (hud::desk_label).
// The look - font, bone, flags, colour - is taken from one of the desk's own items (the white words on the map),
// and so is the model: the items hang on a "carrier" of the mod's own, 0x180 bytes that hold just what the HUD
// reads - the model of that item's entity and a matrix the mod sets, so the words can stand anywhere and at any
// turn. The items give the carrier only while that entity lives (its handle is held and asked every time).
// The list is changed by the game on the main thread without the HUD's lock (+656); the mod takes the lock for
// its own changes, so the HUD's turn over the list never sees them half done.
// The items are on the list only while the menu's desk is shown; the menu's level is never saved, so vtbl[1] is not
// asked (it would give nullptr).
namespace desktext {
namespace {

constexpr uintptr_t kHud = 0xD01EA0, kItemClass = 0xB87EC0, kAdd = 0x66FC60, kRemove = 0x66FBE0;
constexpr uintptr_t kHandleLock = 0xD03FD0, kHandleFree = 0xD03FD8;  // the handles' free list (a spin lock, the head)
constexpr uintptr_t kCamera = 0xD076F0;
constexpr size_t kList = 64, kCount = 74, kRecords = 80, kLock = 656, kDirty = 669;
constexpr size_t kRecordSize = 144, kRecordBone = 120;
constexpr size_t kEntityMatrix = 192, kEntityModel = 256, kHandleToEntity = 160;

struct Handle {
  uint8_t* target;  // the entity + 160; nullptr once the entity is gone
  volatile LONG refs;
  LONG pad;
};

struct Item {
  void** vtbl;
  float offset[3];
  float size;
  float angle;
  uint32_t colour;
  uint8_t* font;
  uint8_t* text;
  uint32_t kind;
  uint32_t found;
  uint8_t* bone;
  uint32_t a, b;
  uint8_t flags[4];
  uint32_t pad;
};
static_assert(sizeof(Item) == 80 && offsetof(Item, colour) == 28 && offsetof(Item, bone) == 56 && offsetof(Item, flags) == 72,
              "the HUD reads the item by these places");

// Where the words are written: on the record of the gramophone at the left front of the desk (world dump of
// 2033\000: mafon_0002 at -1.44, 0.99, -6.35; the record's middle by the lab's pictures). The menu's camera is at
// -0.71, 2.09, -7.25 and looks along +z, 25 degrees down. The record is black with a yellow label in the middle: the
// big line lies across its far half, the small one across the near half.
struct Place {
  float x, y, z;    // the record's middle, a little over it
  float yaw;        // degrees: 0 = the lines run along the world's +x (the screen's right), + = their right end further away
  float pitch;      // 0 = upright, facing the camera's side; 90 = lying flat, the letters' tops away
  float roll;       // a turn in the text's own plane
  float size;       // the big line's letters (the desk's own: 70..100)
  float line_up;    // the big line: so far from the middle along the text's own "up"
  float hint_down;  // the small line: so far the other way
  float hint_size;  // ... and its letters, of the big line's
};
Place g_place = {-1.417f, 1.15f, -6.368f, 0.f, 90.f, 0.f, 50.f, 0.068f, 0.082f, 0.55f};
int g_lab_hot = -1;  // the lab: the lit look tried without a pointer

Config g_cfg;
alignas(16) uint8_t g_carrier[0x180] = {};  // what the HUD reads of an entity: +192 the matrix, +256 the model
Handle g_handle = {};                       // the carrier's handle (never let go by the last reference)
Handle* g_real = nullptr;                   // the look's entity (a reference held while the words stand)
uint8_t* g_model = nullptr;
void* g_vtbl[3] = {};
Item g_line = {}, g_hint = {};
std::atomic<bool> g_on{false};
bool g_hot = false;
std::string g_text, g_hint_text, g_look;
float g_rec[16] = {}, g_entity[16] = {};  // the look: where its words stand, its entity's matrix
uint32_t g_colour = 0xFFFFFFFF;
std::map<std::string, uint8_t*> g_counted;
int g_told = 0;

uint8_t* hud_object() { return game::ref<uint8_t*>(kHud); }

std::string text_of(const uint8_t* s) {
  if (!s || IsBadReadPtr(s, 24)) return "";
  uint16_t n = *reinterpret_cast<const uint16_t*>(s + 12);
  if (n > 200 || IsBadReadPtr(s + 20, n)) return "";
  return std::string(reinterpret_cast<const char*>(s) + 20, n);
}

uint8_t* counted(const std::string& text) {  // made once per text, never let go
  auto it = g_counted.find(text);
  if (it != g_counted.end()) return it->second;
  uint8_t* c = hud::counted_text(text);
  if (c) g_counted[text] = c;
  return c;
}

void lock(uint8_t* hud) {
  while (InterlockedCompareExchange(reinterpret_cast<volatile LONG*>(hud + kLock), -1, 0)) YieldProcessor();
}
void unlock(uint8_t* hud) { InterlockedExchange(reinterpret_cast<volatile LONG*>(hud + kLock), 0); }

// A handle's reference let go, as the game does it (the last one: back to the free list).
void let_go(Handle* h) {
  if (!h) return;
  if (InterlockedExchangeAdd(&h->refs, -1) != 1) return;
  if (InterlockedCompareExchange(&h->refs, static_cast<LONG>(0xC0000005), 0) != 0) return;
  volatile LONG* spin = reinterpret_cast<volatile LONG*>(game::at(kHandleLock));
  while (InterlockedCompareExchange(spin, -1, 0)) YieldProcessor();
  Handle** head = reinterpret_cast<Handle**>(game::at(kHandleFree));
  h->target = reinterpret_cast<uint8_t*>(*head);
  *head = h;
  InterlockedExchange(spin, 0);
}

bool carrier_lives() {
  Handle* real = g_real;
  if (!real || !real->target) return false;
  return *reinterpret_cast<uint8_t**>(real->target - kHandleToEntity + kEntityModel) == g_model;
}

// --- the items' three methods (the HUD's thread) ---------------------------------------------------------------
Handle** item_entity(Item*, Handle** out) {
  *out = nullptr;
  if (g_on.load() && carrier_lives()) {
    InterlockedIncrement(&g_handle.refs);
    *out = &g_handle;
  }
  return out;
}
void* item_block(Item*) { return nullptr; }
void item_again(Item* item) {
  uint8_t* hud = hud_object();
  if (hud && g_on.load() && item->font) reinterpret_cast<int64_t (*)(uint8_t*, Item*)>(game::at(kAdd))(hud, item);
}

// --- 4x4, rows, a point is a row vector (as the game has it) -----------------------------------------------------
void mul(const float* a, const float* b, float* out) {
  float r[16];
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
  memcpy(out, r, sizeof(r));
}

bool invert(const float* m, float* out) {  // (rows 0..2 a turn with a scale, row 3 the place)
  float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
  float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
  if (std::fabs(det) < 1e-9f) return false;
  float r[16] = {(e * i - f * h) / det, (c * h - b * i) / det, (b * f - c * e) / det, 0,
                 (f * g - d * i) / det, (a * i - c * g) / det, (c * d - a * f) / det, 0,
                 (d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det, 0,
                 0,                     0,                     0,                     1};
  for (int j = 0; j < 3; ++j) r[12 + j] = -(m[12] * r[j] + m[13] * r[4 + j] + m[14] * r[8 + j]);
  memcpy(out, r, sizeof(r));
  return true;
}

// The carrier's matrix. The desk's own words stand like this (the lab): the text's x = against the way the line
// runs, y = the letters' up, z = towards the reader; the mod's frame is built the same from the place's angles. The
// HUD makes bone x carrier, and the look's words stand as bone x their entity:
// carrier = that entity x (that stand)^-1 x the wanted stand.
bool place() {
  const float rad = 3.14159265f / 180.f;
  float cy = std::cos(g_place.yaw * rad), sy = std::sin(g_place.yaw * rad);
  float cp = std::cos(g_place.pitch * rad), sp = std::sin(g_place.pitch * rad);
  float cr = std::cos(g_place.roll * rad), sr = std::sin(g_place.roll * rad);
  float run[3] = {cy, 0, sy}, away[3] = {-sy, 0, cy};
  float up[3] = {sp * away[0], cp, sp * away[2]};
  float x[3], y[3];
  for (int i = 0; i < 3; ++i) {
    x[i] = -(cr * run[i] + sr * up[i]);
    y[i] = -sr * run[i] + cr * up[i];
  }
  float want[16] = {x[0], x[1], x[2], 0, y[0], y[1], y[2], 0,
                    x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0], 0,
                    g_place.x, g_place.y, g_place.z, 1};
  float inv[16], t[16];
  if (!invert(g_rec, inv)) return false;
  mul(g_entity, inv, t);
  mul(t, want, t);
  memcpy(g_carrier + kEntityMatrix, t, sizeof(t));
  g_line.size = g_place.size;
  g_hint.size = g_line.size * g_place.hint_size;
  g_line.offset[0] = g_hint.offset[0] = 0, g_line.offset[2] = g_hint.offset[2] = 0;
  g_line.offset[1] = g_place.line_up, g_hint.offset[1] = -g_place.hint_down;
  return true;
}

void changed(uint8_t* hud) {  // (the HUD makes its copies of the items anew)
  lock(hud);
  hud[kDirty] = 1;
  unlock(hud);
}

bool listed(uint8_t* hud, const Item* item) {
  uint8_t** list = *reinterpret_cast<uint8_t***>(hud + kList);
  uint16_t n = *reinterpret_cast<uint16_t*>(hud + kCount);
  for (uint16_t i = 0; list && i < n; ++i)
    if (list[i] == reinterpret_cast<const uint8_t*>(item)) return true;
  return false;
}

void add(uint8_t* hud, Item* item) {
  lock(hud);
  if (item->font && item->text && !listed(hud, item)) reinterpret_cast<int64_t (*)(uint8_t*, Item*)>(game::at(kAdd))(hud, item);
  unlock(hud);
}
void remove(uint8_t* hud, Item* item) {
  lock(hud);
  if (listed(hud, item)) reinterpret_cast<int64_t (*)(uint8_t*, Item*)>(game::at(kRemove))(hud, item);
  unlock(hud);
}

void log_rows(const char* what, const float* m) {
  LOGI("desktext: lab: %s: right %.3f %.3f %.3f | up %.3f %.3f %.3f | out %.3f %.3f %.3f | at %.3f %.3f %.3f", what, m[0], m[1], m[2], m[4],
       m[5], m[6], m[8], m[9], m[10], m[12], m[13], m[14]);
}

// The desk's own item the look is taken from. The desk has two kinds (the lab): black letters on a light thing
// (colour FF000000, byte +74 = 0: the radio's plate, the sheet in the typewriter, the TV) and white ones drawn in the
// HUD's second pass (FFFFFFFF, byte +74 = 1, font 'menu': the map). The gramophone is dark: the white kind is taken;
// a desk without one gives any item with the 'menu' font, then any at all.
// The item's copy in the HUD must be made (the list not marked changed) and stand on a bone.
bool take_look(uint8_t* hud) {
  uint8_t** list = *reinterpret_cast<uint8_t***>(hud + kList);
  uint16_t n = *reinterpret_cast<uint16_t*>(hud + kCount);
  if (!list || !n || hud[kDirty]) return false;
  int found = -1, best = 0;
  for (uint16_t i = 0; i < n; ++i) {
    const Item* it = reinterpret_cast<const Item*>(list[i]);
    if (!it || IsBadReadPtr(it, sizeof(Item)) || reinterpret_cast<uintptr_t>(it->vtbl) != game::at(kItemClass)) continue;
    std::string key = text_of(it->text), font = text_of(it->font);
    if (g_cfg.lab && g_told < 40) {
      ++g_told;
      LOGI("desktext: lab: item %u '%s' font '%s' bone '%s' size %.1f angle %.3f offset %.3f %.3f %.3f colour %08X kind %u found %u a %X b %X "
           "flags %02X %02X %02X %02X",
           i, key.c_str(), font.c_str(), text_of(it->bone).c_str(), it->size, it->angle, it->offset[0], it->offset[1], it->offset[2], it->colour,
           it->kind, it->found, it->a, it->b, it->flags[0], it->flags[1], it->flags[2], it->flags[3]);
    }
    if (font.empty() || !it->bone) continue;
    int good = (font == "menu" ? 2 : 0) + (it->colour == 0xFFFFFFFF && it->flags[2] ? 4 : 0) + 1;
    if (good > best) best = good, found = i;
  }
  if (found < 0) return false;
  Item* it = reinterpret_cast<Item*>(list[found]);
  // its entity (a reference to its handle is taken) and that one's model
  Handle* h = nullptr;
  using EntityFn = Handle** (*)(Item*, Handle**);
  reinterpret_cast<EntityFn>(it->vtbl[0])(it, &h);
  if (!h || !h->target) {
    let_go(h);
    return false;
  }
  uint8_t* entity = h->target - kHandleToEntity;
  uint8_t* model = *reinterpret_cast<uint8_t**>(entity + kEntityModel);
  lock(hud);
  uint8_t* records = *reinterpret_cast<uint8_t**>(hud + kRecords);
  bool made = records && !hud[kDirty] && *reinterpret_cast<uint16_t*>(records + found * kRecordSize + kRecordBone) != 0xFFFF;
  if (made) memcpy(g_rec, records + found * kRecordSize, sizeof(g_rec));
  unlock(hud);
  if (!made || !model) {
    let_go(h);
    return false;
  }
  memcpy(g_entity, entity + kEntityMatrix, sizeof(g_entity));
  let_go(g_real);
  g_real = h;
  g_model = model;
  memset(g_carrier, 0, sizeof(g_carrier));
  *reinterpret_cast<uint8_t**>(g_carrier + kEntityModel) = model;
  g_handle.target = g_carrier + kHandleToEntity;
  if (g_handle.refs < 1000) g_handle.refs = 1 << 20;
  g_colour = it->colour;
  g_look = text_of(it->text);
  // the look; the font's and the bone's names are the game's own strings (a reference each, never let go)
  for (Item* mine : {&g_line, &g_hint}) {
    *mine = *it;
    mine->vtbl = g_vtbl;
    mine->offset[0] = mine->offset[1] = mine->offset[2] = 0;
    mine->angle = 0;
    mine->kind = (it->kind & ~7u) | 6;  // the words as they are (already in the fonts' codes)
    mine->found = 0;
    if (mine->font) InterlockedIncrement(reinterpret_cast<volatile LONG*>(mine->font + 8));
    if (mine->bone) InterlockedIncrement(reinterpret_cast<volatile LONG*>(mine->bone + 8));
  }
  if (g_cfg.lab) {
    log_rows("the look's words stand", g_rec);
    log_rows("the look's entity", g_entity);
    const float* cam = reinterpret_cast<const float*>(game::at(kCamera));
    LOGI("desktext: lab: camera at %.3f %.3f %.3f, looks %.3f %.3f %.3f, top %.3f %.3f %.3f, right %.3f %.3f %.3f", cam[0], cam[1], cam[2], cam[4],
         cam[5], cam[6], cam[8], cam[9], cam[10], cam[12], cam[13], cam[14]);
  }
  return true;
}

}  // namespace

void install(const Config& cfg) {
  g_cfg = cfg;
  g_vtbl[0] = reinterpret_cast<void*>(&item_entity);
  g_vtbl[1] = reinterpret_cast<void*>(&item_block);
  g_vtbl[2] = reinterpret_cast<void*>(&item_again);
}

bool show(const std::string& text, const std::string& hint, bool hot) {
  uint8_t* hud = hud_object();
  if (!hud || !g_vtbl[0]) return false;
  if (!g_on.load()) {
    if (!take_look(hud)) return false;
    g_text.clear(), g_hint_text.clear();
    g_hot = !hot;  // (the colour is set below)
    if (!place()) return false;
    g_on.store(true);
    LOGI("desktext: the words are written on the desk as the game's own 3D text (the look of '%s', font '%s')", g_look.c_str(),
         text_of(g_line.font).c_str());
  }
  if (!carrier_lives()) {  // (the desk is gone: the level goes)
    hide();
    return false;
  }
  bool again = false;
  if (g_lab_hot >= 0) hot = g_lab_hot != 0;
  if (text != g_text || hint != g_hint_text) {
    g_text = text, g_hint_text = hint;
    g_line.text = counted(text);
    g_hint.text = hint.empty() ? nullptr : counted(hint);
    if (!g_hint.text) remove(hud, &g_hint);
    again = true;
  }
  if (hot != g_hot) {
    g_hot = hot;
    g_line.colour = hot ? 0xFFFFC870 : g_colour;
    g_hint.colour = g_line.colour;
    again = true;
  }
  if (!g_line.text) return false;
  if (!listed(hud, &g_line) || (g_hint.text && !listed(hud, &g_hint))) {
    add(hud, &g_line);
    add(hud, &g_hint);
  } else if (again) {
    changed(hud);
  }
  return true;
}

void hide() {
  if (!g_on.exchange(false)) return;
  uint8_t* hud = hud_object();
  if (hud) {
    remove(hud, &g_line);
    remove(hud, &g_hint);
  }
  let_go(g_real);
  g_real = nullptr;
  g_model = nullptr;
  LOGI("desktext: the words are taken off the desk");
}

bool centre(float* x, float* y, float* z) {
  if (!g_on.load()) return false;
  *x = g_place.x, *y = g_place.y, *z = g_place.z;
  return true;
}

void lab_place(const char* args) {
  Place p = g_place;
  int hot = -1;
  int n = sscanf(args, "%f %f %f %f %f %f %f %f %f %f %d", &p.x, &p.y, &p.z, &p.yaw, &p.pitch, &p.roll, &p.size, &p.line_up, &p.hint_down,
                 &p.hint_size, &hot);
  g_place = p;
  g_lab_hot = hot;
  uint8_t* hud = hud_object();
  bool ok = g_on.load() && hud && place();
  if (ok) changed(hud);
  LOGI("desktext: lab: %d values: at %.3f %.3f %.3f, yaw %.1f pitch %.1f roll %.1f, size %.1f, the line %.3f up, the hint %.3f down, %.2f of "
       "the size, lit %d: %s",
       n, p.x, p.y, p.z, p.yaw, p.pitch, p.roll, p.size, p.line_up, p.hint_down, p.hint_size, hot, ok ? "set" : "the words are not on the desk");
}

}  // namespace desktext
