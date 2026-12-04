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
#include "app/verify.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "util.hpp"

namespace app::verify {

namespace {

// Rate the rate check sets: low enough to feel and to measure.
constexpr uint32_t TEST_RATE = 125;
// The test DPI is this many times lower (or higher) than the current one.
constexpr uint32_t DPI_FACTOR = 3;
// From this DPI on the test value goes down, below it up.
constexpr uint32_t DPI_PIVOT = 1200;
// A measured rate this close to the set one counts as a pass.
constexpr uint32_t RATE_TOLERANCE = 30;

// Rust `u32::abs_diff`.
constexpr uint32_t abs_diff(uint32_t a, uint32_t b) {
    return a > b ? a - b : b - a;
}

// Accepted value nearest to `want` (the first of equally near ones).
std::optional<uint32_t> nearest(std::span<const uint32_t> values, uint32_t want) {
    std::optional<uint32_t> best;
    for (uint32_t v : values) {
        if (!best || abs_diff(v, want) < abs_diff(*best, want)) {
            best = v;
        }
    }
    return best;
}

// A DPI clearly different from `dpi`: 1600 -> ~533, 400 -> ~1200.
std::optional<uint32_t> other_dpi(uint32_t dpi, std::span<const uint32_t> values) {
    const uint32_t want = dpi >= DPI_PIVOT ? dpi / DPI_FACTOR : dpi * DPI_FACTOR;
    return util::filter(nearest(values, want), [dpi](uint32_t v) { return v != dpi; });
}

// 125 Hz, or the highest rate when the mouse already runs at 125 Hz.
std::optional<uint32_t> other_rate(uint32_t rate, std::span<const uint32_t> rates) {
    uint32_t want = TEST_RATE;
    if (rate == TEST_RATE) {
        if (rates.empty()) {
            return std::nullopt;
        }
        want = std::ranges::max(rates);
    }
    if (std::ranges::find(rates, want) == rates.end() || want == rate) {
        return std::nullopt;
    }
    return want;
}

std::string_view word(Answer a) {
    switch (a) {
    case Answer::Yes:
        return "yes";
    case Answer::No:
        return "no";
    case Answer::Skip:
    case Answer::Done:
        return "skipped";
    }
    return "skipped";
}

std::string_view title(Check c) {
    switch (c) {
    case Check::Dpi:
        return "DPI";
    case Check::Rate:
        return "Report rate";
    case Check::Battery:
        return "Battery";
    }
    return "Battery";
}

} // namespace

// The checks this mouse allows; `None` when there is nothing to check.
std::optional<Verify> Verify::new_(Start start) {
    const std::optional<uint32_t> test_dpi = start.dpi.and_then([&](uint32_t d) { return other_dpi(d, start.values); });
    const std::optional<uint32_t> test_rate = start.rate.and_then([&](uint32_t r) { return other_rate(r, start.rates); });
    std::vector<Check> checks;
    if (test_dpi) {
        checks.push_back(Check::Dpi);
    }
    if (test_rate) {
        checks.push_back(Check::Rate);
    }
    if (start.battery) {
        checks.push_back(Check::Battery);
    }
    if (checks.empty()) {
        return std::nullopt;
    }
    Verify v;
    v.checks_ = std::move(checks);
    v.at_ = 0;
    v.start_ = std::move(start);
    v.test_dpi_ = test_dpi.value_or(0);
    v.test_rate_ = test_rate.value_or(0);
    return v;
}

// The open check; `None` once all are answered or cancelled.
std::optional<Check> Verify::current() const {
    if (at_ >= checks_.size()) {
        return std::nullopt;
    }
    return checks_[at_];
}

// (step, count) for "Check 1 of 3".
std::pair<size_t, size_t> Verify::position() const {
    return {at_ + 1, checks_.size()};
}

uint32_t Verify::test_dpi() const {
    return test_dpi_;
}

uint32_t Verify::test_rate() const {
    return test_rate_;
}

const Start& Verify::start() const {
    return start_;
}

// Applies the open check's change to the mouse.
void Verify::begin(Knobs& k) {
    const std::optional<Check> c = current();
    if (c == Check::Dpi) {
        k.set_dpi(test_dpi_);
    } else if (c == Check::Rate) {
        k.set_rate(test_rate_);
    } else {
        return;
    }
    pending_ = c;
}

// Records the answer, puts the setting back and opens the next check.
// `measured` = report rate measured during the rate check.
void Verify::answer(Answer a, std::optional<uint32_t> measured, Knobs& k) {
    const std::optional<Check> check = current();
    if (!check) {
        return;
    }
    restore(k);
    lines_.push_back(result(*check, a, measured));
    at_ += 1;
    begin(k);
}

// Puts back what is changed; the remaining checks count as cancelled.
void Verify::cancel(Knobs& k) {
    restore(k);
    while (const std::optional<Check> c = current()) {
        lines_.push_back("- " + std::string(title(*c)) + ": cancelled");
        at_ += 1;
    }
}

// Result lines for the report, one per check.
std::span<const std::string> Verify::lines() const {
    return lines_;
}

void Verify::restore(Knobs& k) {
    const std::optional<Check> p = std::exchange(pending_, std::nullopt);
    if (p == Check::Dpi) {
        k.set_dpi(start_.dpi.value_or(0));
    } else if (p == Check::Rate) {
        k.set_rate(start_.rate.value_or(0));
    }
}

std::string Verify::result(Check c, Answer a, std::optional<uint32_t> measured) const {
    const Start& s = start_;
    switch (c) {
    case Check::Dpi: {
        const uint32_t from = s.dpi.value_or(0);
        return util::format("- DPI: set %u -> %u DPI; cursor speed changed: %s (restored %u)", from, test_dpi_,
                            std::string(word(a)).c_str(), from);
    }
    case Check::Rate: {
        const uint32_t from = s.rate.value_or(0);
        std::string got;
        if (a == Answer::Skip) {
            got = "skipped";
        } else if (!measured) {
            got = "not measured";
        } else {
            const uint32_t hz = *measured;
            const char* ok = abs_diff(hz, test_rate_) <= RATE_TOLERANCE ? "pass" : "FAIL";
            got = util::format("measured %u Hz, %s", hz, ok);
        }
        return util::format("- Report rate: set %u -> %u Hz; %s (restored %u Hz)", from, test_rate_, got.c_str(), from);
    }
    case Check::Battery: {
        const uint8_t pct = s.battery.value_or(0);
        return util::format("- Battery: Whisker reads %u %%; matches the mouse or vendor app: %s", static_cast<unsigned>(pct),
                            std::string(word(a)).c_str());
    }
    }
    return {};
}

} // namespace app::verify

#ifdef WHISKER_TESTS
#include "test.hpp"

// Rust tests read the private `checks` field; this accessor stands in.
namespace app::verify {
struct VerifyTest {
    static const std::vector<Check>& checks(const Verify& v) {
        return v.checks_;
    }
};
} // namespace app::verify

namespace {

using namespace app::verify;

// Mouse settings as the fake mouse holds them.
struct Fake final : Knobs {
    uint32_t dpi = 0;
    uint32_t rate = 0;
    size_t writes = 0;

    Fake(uint32_t d, uint32_t r, size_t w) : dpi(d), rate(r), writes(w) {}

    void set_dpi(uint32_t d) override {
        dpi = d;
        writes += 1;
    }
    void set_rate(uint32_t hz) override {
        rate = hz;
        writes += 1;
    }
};

Start start() {
    std::vector<uint32_t> values;
    for (uint32_t v = 100; v <= 16000; v += 50) {
        values.push_back(v);
    }
    return Start{.dpi = 1600, .values = values, .rate = 1000, .rates = {125, 250, 500, 1000}, .battery = uint8_t{76}};
}

Fake mouse() {
    return Fake{1600, 1000, 0};
}

const std::vector<Check>& checks(const Verify& v) {
    return VerifyTest::checks(v);
}

std::string joined(std::span<const std::string> lines) {
    std::string out;
    for (size_t i = 0; i < lines.size(); i++) {
        if (i > 0) {
            out += "\n";
        }
        out += lines[i];
    }
    return out;
}

bool has(std::string_view t, std::string_view s) {
    return t.find(s) != std::string_view::npos;
}

} // namespace

TEST_CASE("checks_follow_what_can_be_restored") {
    const Verify v = util::must(Verify::new_(start()));
    CHECK((checks(v) == std::vector<Check>{Check::Dpi, Check::Rate, Check::Battery}));
    CHECK_EQ(v.test_dpi(), 550u);
    CHECK_EQ(v.test_rate(), 125u);

    // DPI or rate not read back: never changed.
    Start blind = start();
    blind.dpi = std::nullopt;
    blind.rate = std::nullopt;
    CHECK((checks(util::must(Verify::new_(blind))) == std::vector<Check>{Check::Battery}));
    Start nothing = start();
    nothing.dpi = std::nullopt;
    nothing.rate = std::nullopt;
    nothing.battery = std::nullopt;
    CHECK(!Verify::new_(nothing).has_value());
    // Already at 125 Hz: the highest rate instead.
    const uint32_t two[] = {125, 1000};
    CHECK((other_rate(125, two) == std::optional<uint32_t>(1000)));
    const uint32_t three[] = {400, 1200, 1600};
    CHECK((other_dpi(400, three) == std::optional<uint32_t>(1200)));
}

TEST_CASE("full_run_restores_every_setting") {
    Verify v = util::must(Verify::new_(start()));
    Fake m = mouse();
    v.begin(m);
    CHECK_EQ(m.dpi, 550u);
    v.answer(Answer::Yes, std::nullopt, m);
    CHECK((std::pair(m.dpi, m.rate) == std::pair(1600u, 125u)));
    v.answer(Answer::Done, 124u, m);
    CHECK((std::pair(m.dpi, m.rate) == std::pair(1600u, 1000u)));
    v.answer(Answer::No, std::nullopt, m);

    CHECK(!v.current().has_value());
    // Two changes, two restores.
    CHECK_EQ(m.writes, size_t{4});
    const std::string text = joined(v.lines());
    CHECK(has(text, "cursor speed changed: yes"));
    CHECK(has(text, "measured 124 Hz, pass"));
    CHECK(has(text, "76 %; matches the mouse or vendor app: no"));
}

TEST_CASE("cancel_restores_the_changed_setting") {
    // Cancel during the DPI check.
    {
        Verify v = util::must(Verify::new_(start()));
        Fake m = mouse();
        v.begin(m);
        v.cancel(m);
        CHECK((std::pair(m.dpi, m.rate) == std::pair(1600u, 1000u)));
        CHECK(!v.current().has_value());
        CHECK_EQ(v.lines().size(), size_t{3});
    }

    // Close during the rate check.
    Verify v = util::must(Verify::new_(start()));
    Fake m = mouse();
    v.begin(m);
    v.answer(Answer::Skip, std::nullopt, m);
    CHECK_EQ(m.rate, 125u);
    v.cancel(m);
    CHECK((std::pair(m.dpi, m.rate) == std::pair(1600u, 1000u)));

    // A second cancel sends nothing more.
    const size_t writes = m.writes;
    v.cancel(m);
    CHECK_EQ(m.writes, writes);
}

TEST_CASE("far_off_rate_fails") {
    Verify v = util::must(Verify::new_(start()));
    Fake m = mouse();
    v.begin(m);
    v.answer(Answer::Skip, std::nullopt, m);
    v.answer(Answer::Done, 1000u, m);
    CHECK(has(v.lines()[1], "measured 1000 Hz, FAIL"));
}
#endif
