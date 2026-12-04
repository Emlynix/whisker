// Profiles: named button layouts with their macros. One is active; its
// layout is what the Buttons and Macros pages edit and what the mouse
// has. Switching sends the other layout to the mouse.
//
//   Profiles page · Overview · tray menu ── Act::Profile(i) / TrayAction::Profile(i)
//          │
//          ▼
//   switch_profile ── AppConfig::activate ── SetButtons to the mouse ── config.txt
//
// A profile belongs to the mouse it was made for; the pages and the tray
// list only the chosen mouse's profiles, so `Act::Profile(i)` counts rows
// of that list. Export writes the active profile or all of them to a
// file the user picks; import adds a file's profiles to the list.
//
// Automatic switching: a profile may name a program. Once a second the
// app in focus is looked up; while it is that program, its profile works.
//
//   app in focus      working profile
//   game.exe          the profile with app = game.exe
//   anything else     the profile the user chose (`Profile::current`),
//                     which is never one that works for an app
//   Whisker itself    no change, so the working profile can be edited
//
// Rust pub(super) items; the `impl Controller` methods of profiles.rs are
// declared on `Controller` in app/internal.hpp. app*.cpp only.
#pragma once

#include <cstddef>

#include "store.hpp"

namespace app::profiles {

// Undo of `remove`: the profile is back at its place and active.
void restore(::store::AppConfig& cfg, size_t at, ::store::Profile profile);

} // namespace app::profiles
