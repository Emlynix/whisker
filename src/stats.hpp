// Usage statistics: clicks, wheel, distance and measured report rate,
// taken from the platform input hook (Raw Input on Windows) of the
// configured mouse only. Battery history is
// sampled from mouse status. Persisted to `%APPDATA%\Whisker\stats.txt`.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace stats {

// One mouse report from the platform input hook.
struct MouseInput {
    // Backend id of the reporting device, stable while it is connected.
    size_t dev = 0;
    // Button went down in this report (side = button 4 or 5).
    bool left = false;
    bool right = false;
    bool middle = false;
    bool side = false;
    // Vertical wheel turned.
    bool wheel = false;
    // Relative motion in sensor counts; 0 for absolute pointers.
    int32_t dx = 0;
    int32_t dy = 0;
};

struct Counters {
    uint64_t left = 0;
    uint64_t right = 0;
    uint64_t middle = 0;
    uint64_t side = 0;
    uint64_t wheel = 0;
    double distance_m = 0.0;

    uint64_t clicks() const {
        return left + right + middle + side;
    }
};

struct BatterySample {
    uint64_t t = 0;
    uint8_t pct = 0;
    bool charging = false;
};

enum class Period {
    Today,
    Week,
    All,
};

// Shared, mutex-guarded state; defined in stats.cpp.
struct State;

// Rust `#[derive(Clone)]` handle over `Arc<Mutex<State>>`: copies share
// the state.
class Stats {
public:
    // Loads saved stats and starts the platform input hook.
    static Stats start();

    // Restricts counting to one vendor id (the configured mouse) or all mice.
    void set_vendor(std::optional<uint16_t> vid) const;

    void set_dpi(uint32_t dpi) const;

    void record_battery(uint8_t pct, bool charging) const;

    Counters totals(Period period) const;

    // Last measured report rate while the mouse was moving, if recent.
    std::optional<uint32_t> measured_hz() const;

    std::vector<BatterySample> battery_history() const;

    void save() const;

private:
    explicit Stats(std::shared_ptr<State> state) : state_(std::move(state)) {}

    std::shared_ptr<State> state_;
};

uint64_t unix_now();

// Last measured report rate, if recent; `None` before the statistics run.
std::optional<uint32_t> measured_now();

// Hours of battery left from the discharge since the last charge, e.g.
// 80 % -> 70 % over 10 h with 70 % left gives 70 h. `None` if too little data.
std::optional<double> hours_left(std::span<const BatterySample> samples);

// Local `(month, day)` `days_back` days ago, for chart labels.
std::pair<int64_t, int64_t> month_day(int64_t days_back);

} // namespace stats
