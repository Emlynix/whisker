// Guided checks of a driver not yet verified on hardware: each check
// changes one setting on the real mouse, asks the user what happened and
// puts the setting back. Every change is undone on answer, Cancel or close.
//
//   DPI      set a clearly different value  -> "did the cursor speed change?" -> restore
//   Rate     set 125 Hz, measure the input  -> "Done"                         -> restore
//   Battery  show the value read            -> "does it match?"               (nothing set)
//
// Checks whose current value is unknown are left out: what cannot be
// read back cannot be restored.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "view/report.hpp"

namespace app::verify {

// Rust `pub use crate::view::Answer`.
using Answer = view::report::Answer;

// What the checks may change on the mouse (the mouse service).
// Rust trait `Knobs`, taken as `&mut impl Knobs`: an interface here.
class Knobs {
public:
    virtual void set_dpi(uint32_t dpi) = 0;
    virtual void set_rate(uint32_t hz) = 0;

protected:
    ~Knobs() = default;
};

enum class Check {
    Dpi,
    Rate,
    Battery,
};

// Mouse state the checks start from (last reading and abilities).
struct Start {
    std::optional<uint32_t> dpi;
    // DPI values the mouse accepts.
    std::vector<uint32_t> values;
    std::optional<uint32_t> rate;
    // Report rates the mouse accepts.
    std::vector<uint32_t> rates;
    std::optional<uint8_t> battery;

    bool operator==(const Start&) const = default;
};

class Verify {
public:
    // Rust `Verify::new`: the checks this mouse allows; `None` when there
    // is nothing to check.
    static std::optional<Verify> new_(Start start);

    // The open check; `None` once all are answered or cancelled.
    std::optional<Check> current() const;

    // (step, count) for "Check 1 of 3".
    std::pair<size_t, size_t> position() const;

    uint32_t test_dpi() const;

    uint32_t test_rate() const;

    const Start& start() const;

    // Applies the open check's change to the mouse.
    void begin(Knobs& k);

    // Records the answer, puts the setting back and opens the next check.
    // `measured` = report rate measured during the rate check.
    void answer(Answer a, std::optional<uint32_t> measured, Knobs& k);

    // Puts back what is changed; the remaining checks count as cancelled.
    void cancel(Knobs& k);

    // Result lines for the report, one per check.
    std::span<const std::string> lines() const;

private:
#ifdef WHISKER_TESTS
    // The ported tests read `checks_`.
    friend struct VerifyTest;
#endif

    Verify() = default;

    void restore(Knobs& k);

    std::string result(Check c, Answer a, std::optional<uint32_t> measured) const;

    std::vector<Check> checks_;
    size_t at_ = 0;
    Start start_;
    uint32_t test_dpi_ = 0;
    uint32_t test_rate_ = 0;
    // A setting changed on the mouse and not yet put back.
    std::optional<Check> pending_;
    std::vector<std::string> lines_;
};

} // namespace app::verify
