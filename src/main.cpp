// The Whisker executable: a window program whose `main` is the library's
// `run`.
//
// Rust `#![windows_subsystem = "windows"]`: the build makes a WIN32
// program whose entry point is still `main`.
#ifndef WHISKER_TESTS

#include <cstdlib>

#include "platform/platform.hpp"
#include "whisker.hpp"

int main(int argc, char** argv) {
    platform::init_runtime();
    whisker::run(argc, argv);

    // As Rust: the process ends without waiting for its threads (mouse
    // service, scans, statistics hook) and without running destructors of
    // statics they may still use. Settings and statistics are saved by now.
    // _Exit, not quick_exit: MinGW's runtime has no quick_exit.
    std::_Exit(EXIT_SUCCESS);
}

#endif // WHISKER_TESTS
