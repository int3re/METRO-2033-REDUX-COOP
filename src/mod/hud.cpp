#include "mod/hud.h"

#include <windows.h>

#include <cmath>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include "common/log.h"
#include "mod/game.h"
#include "mod/patch.h"

namespace hud {
namespace {

// exe+29AE70: a method the game calls every frame to draw its debug texts (the frame counter of the "stats"
// command and the like, exe+29AF20). Its object holds three fonts, at +8, +0x10 and +0x18. A font's calls, as
// that code makes them (the 4A engine keeps X-Ray's CGameFont here):
//   vtbl+0x08  void set_colour(font*, u32 argb)
//   vtbl+0x18  void set_height(font*, float part_of_the_screen, int 0)
//   vtbl+0x48  void set_alignment(font*, int)                    0 = from the left
//   vtbl+0xC8  void out(font*, float x, float y, const char* format, ...)   x, y in -1..1, (-1, -1) = top left
//   vtbl+0xE8  void flush(font*, 0, 0)                           draws what was put out
//
// The text a font takes is not UTF-8 but the font's own codes: the game passes every string through its
// localisation first (exe+707770). For plain text that is exe+674C30, which takes the text byte by byte (ASCII
// only: any other byte becomes the "no such letter" code F8FF) and hands the wide string to
//   exe+66CFA0  void to_font(table*, str** out, const wchar_t* text)   out: a counted string, chars at +0x14,
//               the count at +8 (the caller lets it go)
// The table (exe+D01E90) is the language the game runs in: +8 = the letters its fonts have (u16 each), +0x12 =
// how many. A letter that is not among them is drawn as "?" here; with a game language that has no Cyrillic the
// mod's own lines are shown in English.
//
// The camera, in the exe's own data (found by the lab's "!scan": the place of the eyes and a projection with the
// picture's aspect and the game's 50.6 degrees): exe+D076F0 the camera's place (then its direction, top and right,
// 16 bytes each), exe+D07730 the view matrix, exe+D07770 the projection - both 4x4, rows, a point is a row vector
// (as Direct3D has it).
constexpr uintptr_t kViewMatrix = 0xD07730;
constexpr uintptr_t kProjectionMatrix = 0xD07770;
constexpr uintptr_t kDrawDebugTexts = 0x29AE70;
constexpr uintptr_t kToFont = 0x66CFA0;
constexpr uintptr_t kFontTable = 0xD01E90;
constexpr size_t kFonts[3] = {0x08, 0x10, 0x18};

using DrawFn = void (*)(uint8_t*);
DrawFn g_draw = nullptr;

struct Line {
  std::string text, english;
  uint64_t until = 0;
  std::string drawn;  // the text in the font's codes (made at the first draw)
};
std::mutex g_lock;
std::vector<Line> g_notices;

struct DrawnTag {
  Tag tag;
  std::string drawn;
};
std::vector<DrawnTag> g_tags;

struct LabLine {
  bool on = false;
  int font = 1;
  float x = -0.95f, y = -0.80f, height = 0.03f;
  uint32_t colour = 0xFFFFFFFF;
  bool raw = false;  // the text goes to the font as it is
  std::string text;
  std::string drawn;
} g_lab;
constexpr size_t kBarCells = 28;  // the bar: so many "|" of the game's font
struct Progress {
  std::string text, english, drawn, bar;
  float fraction = -1.f;
  bool on = false;
} g_progress;
std::atomic<uint64_t> g_frames{0};
uint32_t g_tag_colour = 0xFFE8E0C8;

// A label of the main menu's desk (the network item): a place of the world, two lines, whether it is lit.
struct DeskLabel {
  bool on = false;
  float x = 0, y = 0, z = 0;
  std::string text, english, hint, hint_english;
  std::string drawn, hint_drawn;
  bool hot = false;
  bool spot = false;  // written by the game itself: only its place on the screen is kept
  float spot_w = 0, spot_h = 0;
};
DeskLabel g_desk;
std::atomic<float> g_desk_sx{0.f}, g_desk_sy{0.f}, g_desk_w{0.f}, g_desk_h{0.f};
std::atomic<bool> g_desk_seen{false};
int g_tag_alignment = 2;  // the lab tries 0, 1, 2 ("!text 9 <alignment> 0 0 <colour> x")

template <typename Fn>
Fn method(void* object, size_t offset) {
  return *reinterpret_cast<Fn*>(*reinterpret_cast<uint8_t**>(object) + offset);
}

void put(void* font, float x, float y, float height, uint32_t colour, const char* text, int alignment = 0) {
  method<void (*)(void*, uint32_t)>(font, 0x08)(font, colour);
  method<void (*)(void*, float, int)>(font, 0x18)(font, height, 0);
  method<void (*)(void*, int)>(font, 0x48)(font, alignment);
  method<void (*)(void*, float, float, const char*, ...)>(font, 0xC8)(font, x, y, "%s", text);
}

bool has_letter(wchar_t c) {
  uint8_t* table = game::ref<uint8_t*>(kFontTable);
  if (!table) return false;
  const uint16_t* letters = *reinterpret_cast<const uint16_t**>(table + 8);
  unsigned count = *reinterpret_cast<const uint16_t*>(table + 0x12);
  if (!letters) return false;
  for (unsigned i = 0; i < count; ++i)
    if (letters[i] == c) return true;
  return false;
}

uint8_t* make_counted(const std::string& text) {
  void* table = game::ref<void*>(kFontTable);
  if (!table || text.empty()) return nullptr;
  wchar_t wide[512] = {};
  if (!MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide, 511)) return nullptr;
  for (wchar_t* c = wide; *c; ++c)
    if (!has_letter(*c)) *c = has_letter(L'?') ? L'?' : L' ';
  uint8_t* counted = nullptr;
  using Fn = void (*)(void*, uint8_t**, const wchar_t*);
  reinterpret_cast<Fn>(game::at(kToFont))(table, &counted, wide);
  return counted;
}

// "" when the game has no table (yet).
std::string to_font(const std::string& text) {
  uint8_t* counted = make_counted(text);
  if (!counted) return "";
  std::string out = reinterpret_cast<const char*>(counted + 0x14);
  InterlockedDecrement(reinterpret_cast<volatile LONG*>(counted + 8));
  return out;
}

// Where a place of the world is on the screen (-1..1, as the fonts count) and how far it is; false when it is
// behind the camera or off the picture.
bool on_screen(const Tag& t, float* x, float* y, float* distance) {
  const float* v = reinterpret_cast<const float*>(game::at(kViewMatrix));
  const float* p = reinterpret_cast<const float*>(game::at(kProjectionMatrix));
  float eye[4], clip[4];
  for (int c = 0; c < 4; ++c) eye[c] = t.x * v[c] + t.y * v[4 + c] + t.z * v[8 + c] + v[12 + c];
  for (int c = 0; c < 4; ++c) clip[c] = eye[0] * p[c] + eye[1] * p[4 + c] + eye[2] * p[8 + c] + eye[3] * p[12 + c];
  if (!(clip[3] > 0.3f)) return false;
  *x = clip[0] / clip[3];
  *y = -clip[1] / clip[3];
  *distance = clip[3];
  return *x > -1.1f && *x < 1.1f && *y > -1.1f && *y < 1.1f;
}

void flush(void* font) { method<void (*)(void*, int, int)>(font, 0xE8)(font, 0, 0); }

void on_draw(uint8_t* self) {
  g_draw(self);
  ++g_frames;
  if (!game::ref<void*>(game::kLevel) || !game::ref<void*>(kFontTable)) return;
  LabLine lab;
  Progress progress;
  std::vector<std::string> lines;
  std::vector<DrawnTag> tag_list;
  {
    std::lock_guard<std::mutex> hold(g_lock);
    for (DrawnTag& t : g_tags)
      if (t.drawn.empty()) t.drawn = to_font(t.tag.text);
    tag_list = g_tags;
    if (g_lab.on && g_lab.drawn.empty()) g_lab.drawn = g_lab.raw ? g_lab.text : to_font(g_lab.text);
    lab = g_lab;
    if (g_progress.on && g_progress.drawn.empty()) g_progress.drawn = to_font(has_letter(L'\u044F') ? g_progress.text : g_progress.english);
    if (g_progress.on && g_progress.bar.empty()) g_progress.bar = to_font(std::string(kBarCells, '|'));
    progress = g_progress;
    uint64_t now = GetTickCount64();
    for (size_t i = 0; i < g_notices.size();) {
      Line& n = g_notices[i];
      if (n.until <= now) {
        g_notices.erase(g_notices.begin() + i);
        continue;
      }
      if (n.drawn.empty()) n.drawn = to_font(has_letter(L'\u044F') ? n.text : n.english);
      lines.push_back(n.drawn);
      ++i;
    }
  }
  DeskLabel desk;
  {
    std::lock_guard<std::mutex> hold(g_lock);
    if (g_desk.on && !g_desk.spot && g_desk.drawn.empty()) {
      g_desk.drawn = to_font(has_letter(L'\u044F') ? g_desk.text : g_desk.english);
      g_desk.hint_drawn = to_font(has_letter(L'\u044F') ? g_desk.hint : g_desk.hint_english);
    }
    desk = g_desk;
  }
  if (!desk.on) g_desk_seen.store(false);
  if (!lab.on && lines.empty() && tag_list.empty() && !progress.on && !desk.on) return;
  void* font = *reinterpret_cast<void**>(self + kFonts[1]);
  if (font && !tag_list.empty()) {
    bool any = false;
    for (const DrawnTag& t : tag_list) {
      float x, y, distance;
      if (t.drawn.empty() || !on_screen(t.tag, &x, &y, &distance) || distance > 80.f) continue;
      // nearer than 6 m the letters keep their size; further away they shrink a little, never below two thirds
      float height = distance < 6.f ? 0.034f : distance > 30.f ? 0.023f : 0.034f - 0.011f * (distance - 6.f) / 24.f;
      put(font, x, y - height, height, g_tag_colour, t.drawn.c_str(), g_tag_alignment);
      any = true;
    }
    if (any) flush(font);
  }
  if (desk.on && desk.spot) {
    Tag at{desk.x, desk.y, desk.z, ""};
    float x, y, distance;
    if (on_screen(at, &x, &y, &distance)) {
      g_desk_sx.store(x), g_desk_sy.store(y), g_desk_w.store(desk.spot_w), g_desk_h.store(desk.spot_h);
      g_desk_seen.store(true);
    } else {
      g_desk_seen.store(false);
    }
  } else if (desk.on && !desk.drawn.empty()) {
    // the desk's own labels are big letters on its things; this one is drawn on its place in the world, centred
    void* f = *reinterpret_cast<void**>(self + kFonts[1]);
    Tag at{desk.x, desk.y, desk.z, ""};
    float x, y, distance;
    if (f && on_screen(at, &x, &y, &distance)) {
      const float height = 0.062f, small = 0.034f;
      uint32_t colour = desk.hot ? 0xFFFFC870 : 0xFFE8E0C8;
      put(f, x, y - height, height, colour, desk.drawn.c_str(), 2);
      if (!desk.hint_drawn.empty()) put(f, x, y + 0.01f, small, desk.hot ? 0xFFFFC870 : 0xC0E8E0C8, desk.hint_drawn.c_str(), 2);
      flush(f);
      g_desk_sx.store(x), g_desk_sy.store(y - height * 0.5f), g_desk_h.store(height * 1.6f);
      g_desk_w.store(height * 0.55f * static_cast<float>(desk.drawn.size()));
      g_desk_seen.store(true);
    } else {
      g_desk_seen.store(false);
    }
  }
  if (lab.on) {
    void* f = *reinterpret_cast<void**>(self + kFonts[lab.font - 1]);
    if (f) {
      put(f, lab.x, lab.y, lab.height, lab.colour, lab.drawn.c_str());
      flush(f);
    }
  }
  if (font && progress.on && !progress.drawn.empty()) {
    // the caption in the middle, under the sight; the bar under it: all its cells dim, the part done bright on top
    put(font, 0.f, 0.16f, 0.042f, 0xFFE8E0C8, progress.drawn.c_str(), 2);
    if (progress.fraction >= 0.f && !progress.bar.empty()) {
      const float height = 0.05f, left = -0.155f;
      put(font, left, 0.235f, height, 0x50E8E0C8, progress.bar.c_str(), 0);
      size_t done = static_cast<size_t>(progress.fraction * kBarCells + 0.5f);
      if (done > progress.bar.size()) done = progress.bar.size();
      if (done) put(font, left, 0.235f, height, 0xFFD8B070, progress.bar.substr(0, done).c_str(), 0);
    }
    flush(font);
  }
  if (font && !lines.empty()) {
    float y = -0.90f;
    for (const std::string& line : lines) {
      put(font, -0.95f, y, 0.04f, 0xFFE8E0C8, line.c_str());
      y += 0.085f;
    }
    flush(font);
  }
}

}  // namespace

uint8_t* counted_text(const std::string& text) { return make_counted(text); }
bool cyrillic() { return has_letter(L'\u044F'); }

void progress(const std::string& text, const std::string& english, float fraction) {
  std::lock_guard<std::mutex> hold(g_lock);
  if (text.empty()) {
    g_progress.on = false;
    return;
  }
  if (!g_progress.on || g_progress.text != text) {
    g_progress.text = text;
    g_progress.english = english;
    g_progress.drawn.clear();
  }
  g_progress.fraction = fraction > 1.f ? 1.f : fraction;
  g_progress.on = true;
}

void desk_label(bool on, float x, float y, float z, const std::string& text, const std::string& english, const std::string& hint,
                const std::string& hint_english, bool hot) {
  std::lock_guard<std::mutex> hold(g_lock);
  if (!on) {
    g_desk.on = false;
    return;
  }
  if (!g_desk.on || g_desk.text != text || g_desk.hint != hint) {
    g_desk.text = text, g_desk.english = english, g_desk.hint = hint, g_desk.hint_english = hint_english;
    g_desk.drawn.clear(), g_desk.hint_drawn.clear();
  }
  g_desk.x = x, g_desk.y = y, g_desk.z = z, g_desk.hot = hot, g_desk.on = true, g_desk.spot = false;
}

void desk_spot(bool on, float x, float y, float z, float w, float h) {
  std::lock_guard<std::mutex> hold(g_lock);
  g_desk.on = on;
  if (!on) return;
  g_desk.x = x, g_desk.y = y, g_desk.z = z, g_desk.spot = true, g_desk.spot_w = w, g_desk.spot_h = h;
  g_desk.drawn.clear(), g_desk.hint_drawn.clear(), g_desk.text.clear();
}

bool desk_label_rect(float* cx, float* cy, float* w, float* h) {
  if (!g_desk_seen.load()) return false;
  *cx = g_desk_sx.load(), *cy = g_desk_sy.load(), *w = g_desk_w.load(), *h = g_desk_h.load();
  return true;
}

void tags(std::vector<Tag> list) {
  std::lock_guard<std::mutex> hold(g_lock);
  std::vector<DrawnTag> next;
  next.reserve(list.size());
  for (Tag& t : list) {
    DrawnTag d;
    for (const DrawnTag& old : g_tags)  // the same name as a frame ago: its converted text is kept
      if (old.tag.text == t.text) d.drawn = old.drawn;
    d.tag = std::move(t);
    next.push_back(std::move(d));
  }
  g_tags.swap(next);
}

void notice(const std::string& text, const std::string& english, unsigned seconds) {
  LOGI("hud: %s", text.c_str());
  std::lock_guard<std::mutex> hold(g_lock);
  if (g_notices.size() >= 6) g_notices.erase(g_notices.begin());
  g_notices.push_back({text, english, GetTickCount64() + seconds * 1000ull, ""});
}

void lab_text(const char* args) {
  LabLine l;
  char text[256] = {};
  unsigned colour = 0xFFFFFFFF;
  int got = sscanf(args, "%d %f %f %f %x %255[^\n]", &l.font, &l.x, &l.y, &l.height, &colour, text);
  l.colour = colour;
  if (got == 6 && l.font == 9) {  // "!text 9 <alignment> 0 0 <colour> x": how the names over the heads are put
    g_tag_alignment = static_cast<int>(l.x);
    g_tag_colour = colour;
    LOGI("hud [lab]: names with alignment %d, colour %08X", g_tag_alignment, g_tag_colour);
    return;
  }
  if (got == 6 && l.font < 0) {  // a font number below zero: the text is not converted
    l.font = -l.font;
    l.raw = true;
  }
  if (got == 6 && l.font >= 1 && l.font <= 3) {
    for (const char* p = text; *p;) {  // "\xNN" = a byte
      if (p[0] == '\\' && p[1] == 'x' && isxdigit(static_cast<unsigned char>(p[2])) && isxdigit(static_cast<unsigned char>(p[3]))) {
        char hex[3] = {p[2], p[3], 0};
        l.text += static_cast<char>(strtoul(hex, nullptr, 16));
        p += 4;
      } else {
        l.text += *p++;
      }
    }
    l.on = true;
  }
  LOGI("hud [lab]: %s (the draw method ran %llu times so far)", l.on ? "a line is on" : "no line",
       static_cast<unsigned long long>(g_frames.load()));
  std::lock_guard<std::mutex> hold(g_lock);
  g_lab = l;
}

namespace {
void scan_floats(const char* what, uintptr_t where, const uint8_t* bytes, size_t size, const float* body, int* said) {
  const float* f = reinterpret_cast<const float*>(bytes);
  size_t n = size / 4;
  auto zero = [](float v) { return v == 0.f; };
  for (size_t i = 0; i + 16 <= n && *said < 120; ++i) {
    const float* m = f + i;
    if (m[0] > 0.3f && m[0] < 5.f && m[5] > 0.3f && m[5] < 5.f && zero(m[1]) && zero(m[2]) && zero(m[3]) && zero(m[4]) && zero(m[6]) &&
        zero(m[7]) && zero(m[8]) && zero(m[9]) && fabsf(fabsf(m[11]) - 1.f) < 1e-4f && zero(m[12]) && zero(m[13]) && zero(m[15])) {
      LOGI("hud [lab]: %s %llX + %zX: a projection? w %.4f h %.4f q %.5f near-term %.5f", what, static_cast<unsigned long long>(where), i * 4,
           m[0], m[5], m[10], m[14]);
      ++*said;
    }
    if (fabsf(m[0] - body[0]) < 0.4f && fabsf(m[2] - body[2]) < 0.4f && m[1] - body[1] > 0.8f && m[1] - body[1] < 2.2f) {
      LOGI("hud [lab]: %s %llX + %zX: the camera's place? (%.3f, %.3f, %.3f)", what, static_cast<unsigned long long>(where), i * 4, m[0],
           m[1], m[2]);
      ++*said;
    }
  }
}
}  // namespace

void lab_scan() {
  uint8_t* level = game::ref<uint8_t*>(game::kLevel);
  uint8_t* me = level ? *reinterpret_cast<uint8_t**>(level + game::kLevelControlled) : nullptr;
  if (!me) {
    LOGI("hud [lab]: scan: no body");
    return;
  }
  float body[3];
  memcpy(body, me + game::kEntityPosition, sizeof(body));
  LOGI("hud [lab]: scan; the body stands at (%.3f, %.3f, %.3f)", body[0], body[1], body[2]);
  int said = 0;
  // the exe's own data
  scan_floats("exe", 0xCF0000, reinterpret_cast<const uint8_t*>(game::at(0xCF0000)), 0x30000, body, &said);
  // the objects its global pointers lead to
  std::vector<uint8_t> buffer(0x4000);
  HANDLE self = GetCurrentProcess();
  for (uintptr_t g = 0xD01C00; g < 0xD02400; g += 8) {
    uint8_t* object = game::ref<uint8_t*>(g);
    if (!object || reinterpret_cast<uintptr_t>(object) < 0x10000) continue;
    SIZE_T got = 0;
    if (!ReadProcessMemory(self, object, buffer.data(), buffer.size(), &got) &&
        !ReadProcessMemory(self, object, buffer.data(), 0x1000 - (reinterpret_cast<uintptr_t>(object) & 0xFFF), &got))
      continue;
    scan_floats("object of global", g, buffer.data(), got, body, &said);
  }
  LOGI("hud [lab]: scan done, %d finds", said);
}

// The game's subtitles: a text of more than three lines scrolls, by its time (subtitles + 600, ms) divided by the
// number of its lines (exe+66E370, called once a frame from the HUD's update). A joined game that loads the level in
// the middle of the host's talk (the handcar of l03) starts the talk's subtitles with that time still 0: the division
// by it fell (0xC0000094 at exe+66E40D; the lab, 2026-12-03, one join in four). Single player never loads into the
// middle of a talk. For that frame the time is given as at least 64 ms: the text stands still instead.
using ScrollFn = int64_t (*)(uint8_t*, uint8_t*, int);
ScrollFn g_scroll = nullptr;
int g_scroll_told = 0;

int64_t on_scroll(uint8_t* subtitles, uint8_t* text, int now) {
  uint32_t& time = *reinterpret_cast<uint32_t*>(subtitles + 600);
  if (time >= 64) return g_scroll(subtitles, text, now);
  uint32_t was = time;
  time = 64;
  int64_t r = g_scroll(subtitles, text, now);
  if (time == 64) time = was;
  if (g_scroll_told++ < 3) LOGW("hud: a subtitle's time was %u ms (a talk joined in the middle): its scroll would divide by it", was);
  return r;
}

void install(const Config& cfg) {
  if (cfg.net_mode == Config::NetMode::Off && !cfg.lab) return;
  patch::hook("debug texts", game::at(kDrawDebugTexts), reinterpret_cast<void*>(&on_draw), reinterpret_cast<void**>(&g_draw));
  patch::hook("subtitle scroll", game::at(0x66E370), reinterpret_cast<void*>(&on_scroll), reinterpret_cast<void**>(&g_scroll));
}

}  // namespace hud
