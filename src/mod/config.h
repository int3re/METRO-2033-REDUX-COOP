// metronet.ini, read once when the mod starts.
#pragma once
#include <string>
#include <vector>

#include "common/log.h"

struct Config {
  tlog::Level log_level = tlog::Info;
  bool log_engine = true;  // the engine's own log lines go into metronet.log too

  // [net]: the co-op session.
  // Auto: nothing is set by hand. Whoever plays the story can be joined by Steam friends (the level becomes a
  // network game when the first of them comes in); a game that stands in the main menu while a friend plays
  // asks its player whether to join. Host / Join: the role is fixed for the whole run (the lab; play by IP).
  enum class NetMode { Off, Host, Join, Auto };
  NetMode net_mode = NetMode::Auto;
  std::string net_address;       // join: the host's IP address, or "steam" (a Steam friend's game), "steam:<a part of the
                                 // friend's name>", "steam:<lobby number>"
  bool net_revive = true;        // [net] revive: a player who would die falls, a teammate raises them; the checkpoint
                                 // only when everybody is down (0: death as in single player)
  bool net_loot = true;          // [net] loot: what one player takes (ammunition, medkits, filters), every player gets
  bool net_motions_back = true;  // [net] motions_back: a joined game's own one-off motions go to the host too (0.4.1 had it
                                 //   on: the motions its level load sets the doors and cabinets with went to the host, and
                                 //   every door and box stood open for everybody)
  bool net_motions = true;       // [net] motions: the host's things (doors a character opens, gates, levers) move alike
                                 //   on every PC
  int net_hide_hands = 0;        // [net] hide_hands: the other players' first-person hands are put away on this PC
                                 //   (0.4.2: off - the game's "hide hands" goes through the server and took the hands of
                                 //   that player on every PC, theirs too: nobody could pick anything up)
                                 //   (1: as the game's own "hide hands"; 2: entity flag 0x4000; 3: off the body, far
                                 //   down; 0: left as the engine has them)
  bool net_own_gear = true;      // [net] own_gear: a joined player's rounds (and the military ones - the money) go with
                                 //   them to their next body (a level change, a death) instead of the host's
  bool net_own_kits = true;      // [net] own_kits: ... and so do their medkits and spare filters (0.5.0)
  bool net_own_guns_hidden = true;  // [net] own_guns_hidden: a joined PC does not draw its own body's holstered guns for
                                   //   its camera (the level's own player's are not drawn either) (0.5.2)
  bool net_own_weapons = true;   // [net] own_weapons: ... and their weapons (with sights, silencers, the rounds in the
                                 //   magazine): the host makes their next body with them instead of its own (0.5.1)
  bool net_physics = true;       // [net] physics: crates, barrels and other loose things one PC's physics moves lie
                                 //   alike on every PC
  bool net_scene_hands = false;  // [net] scene_hands (0.4.2: off, the same way as hide_hands): while a scene of the host's level script keeps its player's hands
                                 //   away, the joined players' hands are away too
  bool borderless = false;       // [net] borderless: the game in a window shows without a frame over the whole monitor
                                 //   (the launcher's "Режим экрана: Без рамки"; the game's own r_fullscreen must be off)
  bool net_menu = true;          // [net] menu: "СЕТЕВАЯ ИГРА" on the main menu's desk and its page
  bool net_desk_text = true;     // [net] desk_text: the label is the game's own 3D text on the desk (0: drawn over the picture, as before 0.5.0)
  bool screenshot = true;        // [video] print_screen: Print Screen puts the game's frame into the clipboard
  bool skip_intro = true;        // [net] skip_intro: the videos the game plays before its main menu (the legal
                                 //   page, ~25 s) are stopped at once (the launcher's "Пропускать заставки")
  bool net_names = true;         // [net] names: the other players' names float over their heads
  bool net_steam = true;         // [net] steam: the game goes through Steam too, under Spacewar (0: Steam is never touched)
  std::string net_name;          // [net] name: this player's name for the others when Steam is not there (UTF-8)
  int net_spawn_delay = 2;       // host: seconds between a joined game being ready and its player's body
  bool net_tree_lock = true;     // [net] tree_lock: the game's collision tree is taken for writing without holding the readers back
                                 // (0: the game's own way, which can lock the game up for good in a long fight)
  int net_timeout = 45;          // [net] timeout: seconds a PC that sends nothing is waited for before it is taken for gone
                                 // (0: the game's own 5 - 20 s, which a slow level load of the other PC runs over)
  bool net_friendly_fire = false;  // [net] friendly_fire: players' bullets hurt each other
  bool net_ride = true;            // [net] ride: a joined player sits beside the host on a rail vehicle (0: stays where it stands)
  bool net_ride_hang = true;       // [net] ride_hang: (0.5.4) that seat is the game's own: the body hangs on the vehicle's bone
                                   //   like the host's (0: the body is put there every frame - the game took it for running)
  bool net_use_on_host = true;     // [net] use_on_host: the host plays a joined player's use too (0.4.3: off - the
                                   //   use's scene went on by its own timers on the host and pulled the host's player)
  bool net_use_on_joined = false;  // [net] use_on_joined: a joined game plays the others' uses too (0.4.2: off - the
                                   //   host's use of a wheel ran its scene there and opened the door at once)
  bool net_drive = true;           // [net] drive: a wheel / crank one player turns is that player's alone, and every PC
                                   //   sees it turn as far as it went there (0.4.6, drive.cpp)
  bool net_use_scene_own = true;   // [net] use_scene: when another player's "use" is played here (the door opens here
                                   //   too), its scene (camera to the wheel, the hands' animation) stays theirs
  bool net_use_event = true;       // [net] use_event: the game's own network "used by" event of another player (the
                                   //   Use button's way: every PC fires the thing's use blocks) is played as that
                                   //   player's use - its scene stays theirs (0.4.7; before, it pulled this PC's player)
  bool net_lie = true;             // [net] lie: a wounded player's figure lies on the ground on the other PCs (0.5.0)
  bool net_near_fade = true;       // [net] near_fade: another player's figure is not drawn while this PC's camera is inside it (0.5.0)
  bool net_civil = true;           // [net] civil: a joined player's new body starts in the civil mode the host's player is
                                   //   in (the weapon away in the host's scene, at a station) (0.5.0)
  bool net_open_shared = true;     // [net] open_shared: a cabinet or a box with loot one player opens (Use) opens on every
                                   //   PC, and every player takes their own things out of it there (0.4.9)
  bool net_use_look = true;        // [net] use_look: what a joined game's player looks at reaches the level's "looked at
                                   //   it" triggers (they sit on the level's player, the host's body there): a cabinet's
                                   //   use comes on when the player has looked at it - before, never on a joined PC (0.4.8)
  bool net_zone_own = true;        // [net] zone_own: what a zone does to the player where they stand (civil mode at a
                                   //   station, the gas mask, fire) goes by each player's own steps
  bool net_zones = true;           // [net] zones: a level's "the player walked in" zones count every player (0: each PC its own)
  bool net_player_triggers = true; // [net] player_triggers: the level's "the player did it" triggers (the gas mask put on, the
                                   //   torch, ...) that a joined game's script turned on before its body came are written
                                   //   into its body when it comes, and into every new body (0.5.5, triggers.cpp)
  bool net_others_scripts_off = true;  // [net] others_scripts_off: the own scripts of another player's body (its copy
                                   //   here: the gas mask, the filters, choking) do not run on this PC (0.5.5)
  bool net_remote_signals = true;  // [net] remote_signals: the end of another player's held turn (a wheel) gives its chain's
                                   //   script signals here too - Miller goes on through the gate (0: left out, as 0.5.4) (0.5.5)
  bool net_ways = true;            // [net] ways: a restrictor the host's story lets the player through (Miller's door on
                                   //   l00_intro) is open on the joined PCs too (0.5.5, ways.cpp)
  bool net_use_signals = true;     // [net] use_signals: the script signals of another player's use go here too (the lamp of
                                   //   the prologue's switch turns green on every PC); what they start is that player's
                                   //   chain, a player body's own scripts left out (0: only a held turn's end, as 0.5.5) (0.5.6)
  bool net_apart = true;           // [net] apart: two players' bodies a scene put on one spot step apart (0.5.6)
  bool net_speech = true;          // [net] speech: what the characters say on the host is said on the joined PCs too (0.5.6)
  bool net_use_state = true;       // [net] use_state: a thing the host's story made usable (a door Miller waits at) is usable
                                   //   on the joined PCs too, and not usable when the host's is not (0.5.6)
  bool net_actors = true;          // [net] actors: the host tells the state of the characters the engine does not send (0: for finding faults)
  bool net_use = true;             // [net] use: a door / lever / talk one player used is used on every PC (0: on that PC only)
  bool net_missing_target = true;  // [net] missing_target: a joined game skips a character's action from the host that names an entity
                                   // which is not there any more (0: the game as it is - it reads the id as a motion's number and falls)

  // [lab]: test runs of the mod's own development. Nothing of it is on in a player's game.
  bool lab = false;            // the window off the screen and never active, no keyboard / mouse / cursor
  std::wstring lab_userdir;    // what the game gets as the user's "local application data" folder
  int lab_quit_after = 0;      // seconds after the engine's start-up, 0 = never
  int lab_steam = 0;           // the lab's stand-in for Steam: this copy's number (1, 2, 3...), 0 = real Steam
  int lab_bind_port = -1;      // the UDP port the engine's socket takes instead of 1000 (0 = any), -1 = as is
  bool lab_autostart = true;   // a loaded map starts by itself (no "press any key")
  bool lab_desk = false;       // [lab] desk: log what the main menu's desk script shows and opens
  bool lab_intro = false;      // [lab] intro: the mod's skip of the videos before the menu runs in the lab too
  bool lab_drop_useful = false;  // [lab] drop_useful: 0.5 s after the door of a cabinet this player opened, its things are
                                 //   made untakeable again (as a chain that left them so): the mod's safety net is tried
  int lab_fps = 30;            // the test copy draws no more frames a second than this (0 = as many as it can)
  int lab_cores = 4;           // ... and runs on this many processor cores only (0 = all), at a lowered priority
  // "seconds: command" steps, in order. "N:" = N seconds after the end of the engine's start-up, "+N:" = N
  // seconds after the step before. A command is a console command of the game (">cmd" = run now on the main
  // thread), one of the mod's own ("!host", "!net" ...), or "?text" = wait for an engine log line with the text.
  struct Step {
    double at = 0;
    bool relative = false;
    std::string cmd;
  };
  std::vector<Step> script;
};

// Folder of metro.exe with a trailing slash.
std::wstring module_dir();
// Returns false when the file does not exist (defaults are kept).
bool load_config(const std::wstring& path, Config& cfg);
