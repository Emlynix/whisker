// Unit tests: Rust `#[test]` functions ported 1:1, written with doctest
// (third_party/doctest.h). Only compiled with WHISKER_TESTS;
// tests/test_main.cpp holds doctest's `main`.
//
//   #[test] fn name()            TEST_CASE("name")
//   #[test] #[ignore] fn name()  TEST_CASE("name" * doctest::skip())
//   assert!(cond)                CHECK(cond)   `&&` / `||`: CHECK((a && b))
//   assert_eq!(a, b)             CHECK_EQ(a, b)
//   assert_ne!(a, b)             CHECK_NE(a, b)
//   panic!("why")                FAIL_CHECK("why")
//
// A skipped test runs with `whisker_tests --no-skip --test-case=name`.
#pragma once

#ifdef WHISKER_TESTS

// The app builds without exceptions; doctest then has no REQUIRE.
#include "third_party/doctest.h"

#endif // WHISKER_TESTS
