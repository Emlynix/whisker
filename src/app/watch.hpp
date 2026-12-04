// Watches that the window still answers. A thread asks the UI thread
// once a second; five unanswered seconds go into the log as a hang,
// the answer after it as a recovery.
//
//   watch thread:  ask ─ 1 s ─ answered? ─ yes → ask again
//                                        └ no  → silent += 1; 5 → HANG
//
// Seconds are counted in wake-ups, not on the clock, so a computer
// that slept is no hang. app*.cpp only.
#pragma once

namespace app::watch {

// Starts the watch thread; the window must exist.
void start();

// The event loop is over: silence from now on is no hang.
void stop();

} // namespace app::watch
