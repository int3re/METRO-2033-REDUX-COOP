#include "mod/window.h"

#include <windows.h>

#include <atomic>
#include <cstring>

#include "common/log.h"
#include "mod/engine.h"
#include "mod/game.h"

namespace window {
namespace {

Config g_cfg;
uint64_t g_last = 0;
int g_told = 0;

BOOL CALLBACK pick(HWND w, LPARAM out) {
  if (!IsWindowVisible(w) || GetWindow(w, GW_OWNER)) return TRUE;
  RECT r;
  if (!GetWindowRect(w, &r) || r.right - r.left < 320 || r.bottom - r.top < 200) return TRUE;
  *reinterpret_cast<HWND*>(out) = w;
  return FALSE;
}

// --- the videos before the main menu (the legal page, "2033\legal", ~25 s at every start) ---------------------
// The game says "playing video: '<name>'" when one starts. Until the main menu is there the first time, each one
// is stopped at once: "stop_video", run right away on the main thread (the console's queue stands still while a
// video plays). The menu is there when the level runs ("loader_finish: mapstate_running"); later videos are left.
std::atomic<bool> g_video_started{false};
std::atomic<bool> g_menu_reached{false};
int g_skipped = 0;

void on_line(const char* line) {
  if (!line) return;
  if (strstr(line, "loader_finish: mapstate_running")) g_menu_reached.store(true);
  else if (!g_menu_reached.load() && strstr(line, "playing video:")) g_video_started.store(true);
}

void skip_intro() {
  if (!g_video_started.exchange(false)) return;
  ++g_skipped;
  LOGI("video: a video before the main menu: stopped (skip_intro; %d so far)", g_skipped);
  engine::command("stop_video", false);
}

}  // namespace

void install(const Config& cfg) {
  g_cfg = cfg;
  if (cfg.skip_intro && (!cfg.lab || cfg.lab_intro)) {  // (the lab stops it by its own script, unless [lab] intro = 1)
    engine::on_log(&on_line);
    engine::on_tick(&skip_intro);
  }
}

void tick() {
  if (!g_cfg.borderless || g_cfg.lab) return;
  uint64_t now = GetTickCount64();
  if (now - g_last < 500) return;
  g_last = now;
  HWND w = nullptr;
  EnumThreadWindows(GetCurrentThreadId(), &pick, reinterpret_cast<LPARAM>(&w));  // (the game's window is this thread's)
  if (!w) return;
  LONG_PTR style = GetWindowLongPtrW(w, GWL_STYLE);
  HMONITOR mon = MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{};
  mi.cbSize = sizeof(mi);
  if (!GetMonitorInfoW(mon, &mi)) return;
  const RECT& m = mi.rcMonitor;
  RECT r;
  GetWindowRect(w, &r);
  bool framed = (style & (WS_CAPTION | WS_THICKFRAME)) != 0;
  bool fits = r.left == m.left && r.top == m.top && r.right == m.right && r.bottom == m.bottom;
  if (!framed && fits) return;
  SetWindowLongPtrW(w, GWL_STYLE, (style & ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) | WS_POPUP);
  SetWindowPos(w, HWND_TOP, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
  if (g_told++ < 5)
    LOGI("window: the game's window without a frame over the monitor (%ldx%ld)", m.right - m.left, m.bottom - m.top);
}

}  // namespace window
