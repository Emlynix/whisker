// Runs every TEST registered in the linked sources. `--ignored` runs the
// TEST_IGNORED ones instead; any other argument filters by substring.
#include "test.hpp"

#include <cstring>

int main(int argc, char** argv) {
    bool want_ignored = false;
    const char* filter = nullptr;
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--ignored") == 0) {
            want_ignored = true;
        } else {
            filter = argv[i];
        }
    }

    int passed = 0, failed = 0, ignored = 0;
    for (const test::Case& c : test::cases()) {
        if (filter != nullptr && std::strstr(c.name, filter) == nullptr) {
            continue;
        }
        if (c.ignored != want_ignored) {
            ignored += c.ignored ? 1 : 0;
            continue;
        }

        test::failures() = 0;
        c.run();
        if (test::failures() == 0) {
            passed += 1;
            continue;
        }
        failed += 1;
        std::printf("test %s ... FAILED (%s)\n", c.name, c.file);
    }

    std::printf("test result: %s. %d passed; %d failed; %d ignored\n", failed == 0 ? "ok" : "FAILED", passed, failed, ignored);
    return failed == 0 ? 0 : 1;
}
