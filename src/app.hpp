// Controller: the only place that connects the UI with the services.
//
//   platform window --Act--> Controller --> MouseService --> HidLink
//        ^                       |-------> Stats (input hook)
//        +-- view::draw(View) ---+-------> store / autostart / install
//
// Lives on the UI thread in a thread-local; other threads reach it with
// `window::post(.. with_ctrl(..))`. The controller itself is in
// app/internal.hpp (app*.cpp only).
#pragma once

#include "log.hpp"

namespace app {

enum class StartMode {
    Visible,
    Hidden,
};

// Creates the window, starts the services and runs the event loop until quit.
void run(StartMode mode, ::log_::Last last);

} // namespace app
