// The test runner: doctest's `main` runs every TEST_CASE linked in.
//
//   whisker_tests                              all but the skipped ones
//   whisker_tests --test-case=*profile*        by name
//   whisker_tests --no-skip --test-case=name   a skipped (Rust `#[ignore]`) test
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "test.hpp"
