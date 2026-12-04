// Usage statistics: clicks, wheel, distance and measured report rate,
// taken from the platform input hook (Raw Input on Windows) of the
// configured mouse only. Battery history is
// sampled from mouse status. Persisted to `%APPDATA%\Whisker\stats.txt`.
#include "stats.hpp"

#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map>

#include "edition.hpp"
#include "platform/platform.hpp"
#include "store.hpp"
#include "util.hpp"

namespace stats {

namespace input = platform::input;
using store::STATS_FILE;
using Clock = std::chrono::steady_clock;

namespace {

constexpr double METERS_PER_INCH = 0.0254;

constexpr uint64_t BATTERY_SAMPLE_EVERY = 5 * 60;
constexpr uint64_t BATTERY_KEEP_SECS = 14 * 24 * 3600;

// Report-rate window; only windows with steady motion count.
constexpr std::chrono::milliseconds RATE_WINDOW{250};
constexpr uint32_t RATE_MIN_EVENTS = 20;
constexpr std::chrono::milliseconds RATE_HOLD{3000};

// Rust `s.parse::<T>()`: an optional `+`, then the whole text.
template <class T>
std::optional<T> parse(std::string_view s) {
    if (s.starts_with('+')) {
        s.remove_prefix(1);
    }
    if (s.empty()) {
        return std::nullopt;
    }
    T v{};
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || end != s.data() + s.size()) {
        return std::nullopt;
    }
    return v;
}

void add(Counters& self, const Counters& o) {
    self.left += o.left;
    self.right += o.right;
    self.middle += o.middle;
    self.side += o.side;
    self.wheel += o.wheel;
    self.distance_m += o.distance_m;
}

// Text format, one record per line:
// `day=2026-11-08 left right middle side wheel meters` and `bat=unix pct charging`.
struct StatsFile {
    std::map<std::string, Counters> days;
    std::vector<BatterySample> battery;

    static StatsFile parse(std::string_view text) {
        StatsFile f;
        for (const auto& [k, v] : store::pairs(text)) {
            const std::vector<std::string_view> p = util::split(v, ' ');
            if (k == "day" && p.size() == 7) {
                const auto n = [](std::string_view x) { return stats::parse<uint64_t>(x).value_or(0); };
                const Counters c{
                    .left = n(p[1]),
                    .right = n(p[2]),
                    .middle = n(p[3]),
                    .side = n(p[4]),
                    .wheel = n(p[5]),
                    .distance_m = stats::parse<double>(p[6]).value_or(0.0),
                };
                f.days.insert_or_assign(std::string(p[0]), c);
                continue;
            }
            if (k == "bat" && p.size() == 3) {
                const auto t = stats::parse<uint64_t>(p[0]);
                const auto pct = stats::parse<uint8_t>(p[1]);
                if (t && pct) {
                    f.battery.push_back(BatterySample{.t = *t, .pct = *pct, .charging = p[2] == "1"});
                }
            }
        }
        return f;
    }

    std::string format() const {
        std::string out;
        for (const auto& [d, c] : days) {
            out += util::format("day=%s %llu %llu %llu %llu %llu %.2f\n", d.c_str(), static_cast<unsigned long long>(c.left),
                                static_cast<unsigned long long>(c.right), static_cast<unsigned long long>(c.middle),
                                static_cast<unsigned long long>(c.side), static_cast<unsigned long long>(c.wheel), c.distance_m);
        }
        for (const BatterySample& b : battery) {
            out += util::format("bat=%llu %u %u\n", static_cast<unsigned long long>(b.t), b.pct, static_cast<unsigned>(b.charging));
        }
        return out;
    }
};

} // namespace

struct State {
    std::mutex mutex;
    StatsFile file;
    uint32_t dpi = 1600;
    bool dirty = false;
    // Input device id -> counts toward the statistics.
    std::unordered_map<size_t, bool> ours;
    // Only devices of this vendor id count; `None` = every mouse.
    std::optional<uint16_t> vendor;
    Clock::time_point rate_start = Clock::now();
    uint32_t rate_count = 0;
    std::optional<std::pair<uint32_t, Clock::time_point>> rate;
};

namespace {

// Rust `static STATE: OnceLock<Arc<Mutex<State>>>`: set once, read by the
// input thread. `KEEP` owns it, `STATE` publishes it.
std::shared_ptr<State> KEEP;
std::atomic<State*> STATE{nullptr};

// Local date `days_back` days ago as `YYYY-MM-DD`, e.g. `local_date(0)` is today.
std::string local_date(int64_t days_back);

void on_input(const MouseInput& m);

} // namespace

// Loads saved stats and starts the platform input hook.
Stats Stats::start() {
    auto state = std::make_shared<State>();
    state->file = store::load_text(STATS_FILE).transform([](const std::string& t) { return StatsFile::parse(t); }).value_or(StatsFile{});
    State* expected = nullptr;
    if (STATE.compare_exchange_strong(expected, state.get())) {
        KEEP = state;
    }

    // Demo mode counts nothing, so the numbers on screen stay put.
    if (!platform::demo()) {
        input::start(on_input);
    }
    return Stats(std::move(state));
}

// Restricts counting to one vendor id (the configured mouse) or all mice.
void Stats::set_vendor(std::optional<uint16_t> vid) const {
    std::lock_guard lock(state_->mutex);
    if (state_->vendor != vid) {
        state_->vendor = vid;
        state_->ours.clear();
    }
}

void Stats::set_dpi(uint32_t dpi) const {
    std::lock_guard lock(state_->mutex);
    state_->dpi = std::max<uint32_t>(dpi, 1);
}

void Stats::record_battery(uint8_t pct, bool charging) const {
    const uint64_t now = unix_now();
    std::lock_guard lock(state_->mutex);
    std::vector<BatterySample>& samples = state_->file.battery;

    bool due = true;
    if (!samples.empty()) {
        const BatterySample& l = samples.back();
        due = util::saturating_sub(now, l.t) >= BATTERY_SAMPLE_EVERY || l.charging != charging;
    }
    if (!due) {
        return;
    }

    samples.push_back(BatterySample{.t = now, .pct = pct, .charging = charging});
    std::erase_if(samples, [&](const BatterySample& b) { return util::saturating_sub(now, b.t) > BATTERY_KEEP_SECS; });
    state_->dirty = true;
}

Counters Stats::totals(Period period) const {
    std::lock_guard lock(state_->mutex);
    const std::string today = local_date(0);
    const std::string week_start = local_date(6);

    Counters sum;
    for (const auto& [day, c] : state_->file.days) {
        bool include = true;
        switch (period) {
        case Period::Today:
            include = day == today;
            break;
        case Period::Week:
            include = day >= week_start;
            break;
        case Period::All:
            include = true;
            break;
        }
        if (include) {
            add(sum, c);
        }
    }
    return sum;
}

// Last measured report rate while the mouse was moving, if recent.
std::optional<uint32_t> Stats::measured_hz() const {
    std::lock_guard lock(state_->mutex);
    if (!state_->rate) {
        return std::nullopt;
    }
    const auto [hz, at] = *state_->rate;
    if (Clock::now() - at >= RATE_HOLD) {
        return std::nullopt;
    }
    return hz;
}

std::vector<BatterySample> Stats::battery_history() const {
    std::lock_guard lock(state_->mutex);
    return state_->file.battery;
}

void Stats::save() const {
    std::lock_guard lock(state_->mutex);
    if (!state_->dirty) {
        return;
    }
    store::save_text(STATS_FILE, state_->file.format());
    state_->dirty = false;
}

// Last measured report rate, if recent; `None` before the statistics run.
std::optional<uint32_t> measured_now() {
    State* state = STATE.load();
    if (state == nullptr) {
        return std::nullopt;
    }
    std::lock_guard lock(state->mutex);
    if (!state->rate) {
        return std::nullopt;
    }
    const auto [hz, at] = *state->rate;
    if (Clock::now() - at >= RATE_HOLD) {
        return std::nullopt;
    }
    return hz;
}

uint64_t unix_now() {
    const auto since = std::chrono::system_clock::now().time_since_epoch();
    if (since.count() < 0) {
        return 0;
    }
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(since).count());
}

// Hours of battery left from the discharge since the last charge, e.g.
// 80 % -> 70 % over 10 h with 70 % left gives 70 h. `None` if too little data.
std::optional<double> hours_left(std::span<const BatterySample> samples) {
    constexpr uint64_t MIN_SPAN_SECS = 3 * 3600;
    constexpr uint8_t MIN_DROP = 2;

    if (samples.empty()) {
        return std::nullopt;
    }
    const BatterySample& last = samples.back();
    if (last.charging) {
        return std::nullopt;
    }

    // Start of the current discharge run: after the last charge or level rise.
    size_t start = samples.size() - 1;
    while (start > 0) {
        const BatterySample& prev = samples[start - 1];
        if (prev.charging || prev.pct < samples[start].pct) {
            break;
        }
        start -= 1;
    }

    const BatterySample& first = samples[start];
    const uint64_t span = util::saturating_sub(last.t, first.t);
    const uint8_t drop = util::saturating_sub(first.pct, last.pct);
    if (span < MIN_SPAN_SECS || drop < MIN_DROP) {
        return std::nullopt;
    }

    const double pct_per_hour = static_cast<double>(drop) / (static_cast<double>(span) / 3600.0);
    return static_cast<double>(last.pct) / pct_per_hour;
}

namespace {

// Rust `i64::div_euclid`.
int64_t div_euclid(int64_t a, int64_t b) {
    const int64_t q = a / b;
    if (a % b < 0) {
        return b > 0 ? q - 1 : q + 1;
    }
    return q;
}

// Gregorian calendar <-> day number (H. Hinnant's algorithms).
int64_t days_from_civil(int64_t y, int64_t m, int64_t d) {
    y = m <= 2 ? y - 1 : y;
    const int64_t era = div_euclid(y, 400);
    const int64_t yoe = y - era * 400;
    const int64_t mp = (m + 9) % 12;
    const int64_t doy = (153 * mp + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

std::tuple<int64_t, int64_t, int64_t> civil_from_days(int64_t z) {
    z = z + 719468;
    const int64_t era = div_euclid(z, 146097);
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    const int64_t d = doy - (153 * mp + 2) / 5 + 1;
    const int64_t m = mp < 10 ? mp + 3 : mp - 9;
    const int64_t y = yoe + era * 400 + static_cast<int64_t>(m <= 2);
    return {y, m, d};
}

std::string local_date(int64_t days_back) {
    const auto [ty, tm, td] = platform::today();
    const auto [y, m, d] = civil_from_days(days_from_civil(ty, tm, td) - days_back);
    return util::format("%04lld-%02lld-%02lld", static_cast<long long>(y), static_cast<long long>(m), static_cast<long long>(d));
}

// ---- Counting --------------------------------------------------------------

// Device of the wanted vendor (or any with `None`).
bool is_counted(size_t dev, std::optional<uint16_t> vendor) {
    if (!vendor) {
        return true;
    }
    return input::has_vendor(dev, *vendor);
}

// Counts motion reports per window; a full window gives the report rate.
void track_rate(State& s) {
    s.rate_count += 1;
    const auto elapsed = Clock::now() - s.rate_start;
    if (elapsed < RATE_WINDOW) {
        return;
    }

    if (s.rate_count >= RATE_MIN_EVENTS) {
        const double secs = std::chrono::duration<double>(elapsed).count();
        const auto hz = util::to_int<uint32_t>(std::round(static_cast<double>(s.rate_count) / secs));
        uint32_t best = hz;
        if (s.rate && Clock::now() - s.rate->second < RATE_HOLD) {
            best = std::max(s.rate->first, hz);
        }
        s.rate = std::pair{best, Clock::now()};
    }
    s.rate_start = Clock::now();
    s.rate_count = 0;
}

void on_input(const MouseInput& m) {
    State* state = STATE.load();
    if (state == nullptr) {
        return;
    }
    State& s = *state;
    std::lock_guard lock(s.mutex);

    const std::optional<uint16_t> vendor = s.vendor;
    auto it = s.ours.find(m.dev);
    if (it == s.ours.end()) {
        it = s.ours.emplace(m.dev, is_counted(m.dev, vendor)).first;
    }
    if (!it->second) {
        return;
    }

    const bool moved = m.dx != 0 || m.dy != 0;
    const auto dpi = static_cast<double>(s.dpi);

    // The attached edition's live numbers: presses and sensor counts.
    const edition::Presses presses{
        .left = static_cast<uint64_t>(m.left),
        .right = static_cast<uint64_t>(m.right),
        .other = static_cast<uint64_t>(m.middle) + static_cast<uint64_t>(m.side),
    };
    const double travel = std::sqrt(std::pow(static_cast<double>(m.dx), 2) + std::pow(static_cast<double>(m.dy), 2));
    edition::count(presses, util::to_int<uint64_t>(std::round(travel)));

    Counters& day = s.file.days[local_date(0)];
    day.left += static_cast<uint64_t>(m.left);
    day.right += static_cast<uint64_t>(m.right);
    day.middle += static_cast<uint64_t>(m.middle);
    day.side += static_cast<uint64_t>(m.side);
    day.wheel += static_cast<uint64_t>(m.wheel);

    if (moved) {
        const double counts = std::sqrt(std::pow(static_cast<double>(m.dx), 2) + std::pow(static_cast<double>(m.dy), 2));
        day.distance_m += counts / dpi * METERS_PER_INCH;
        track_rate(s);
    }
    s.dirty = true;
}

} // namespace

// Local `(month, day)` `days_back` days ago, for chart labels.
std::pair<int64_t, int64_t> month_day(int64_t days_back) {
    const auto [y, m, d] = platform::today();
    const auto [_, month, day] = civil_from_days(days_from_civil(y, m, d) - days_back);
    return {month, day};
}

} // namespace stats

#ifdef WHISKER_TESTS
#include "test.hpp"

using namespace stats;

namespace {

BatterySample s(uint64_t h, uint8_t pct) {
    return BatterySample{.t = h * 3600, .pct = pct, .charging = false};
}

} // namespace

TEST_CASE("eta_from_discharge_run") {
    const BatterySample v[] = {s(0, 80), s(5, 75), s(10, 70)};
    CHECK_EQ(std::round(util::must(hours_left(v))), 70.0);
}

TEST_CASE("eta_ignores_samples_before_charge") {
    const BatterySample v[] = {s(0, 20), s(1, 90), s(5, 88), s(9, 86)};
    CHECK_EQ(std::round(util::must(hours_left(v))), 172.0);
}

TEST_CASE("file_roundtrip") {
    const std::string_view text = "day=2026-11-08 5 4 3 2 1 12.50\nbat=100 60 0\n";
    CHECK_EQ(StatsFile::parse(text).format(), text);
}

TEST_CASE("calendar_roundtrip") {
    CHECK_EQ(days_from_civil(1970, 1, 1), 0);
    const int64_t d = days_from_civil(2026, 3, 1);
    CHECK((civil_from_days(d - 1) == std::tuple<int64_t, int64_t, int64_t>(2026, 2, 28)));
    CHECK((civil_from_days(days_from_civil(2024, 3, 1) - 1) == std::tuple<int64_t, int64_t, int64_t>(2024, 2, 29)));
}

TEST_CASE("eta_needs_enough_data") {
    const BatterySample two[] = {s(0, 80), s(1, 79)};
    CHECK(!hours_left(two).has_value());
    CHECK(!hours_left({}).has_value());
}
#endif
