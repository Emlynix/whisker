// CompX "report 8" mice configured by WebHID web apps: ATK, VXE, VGN and
// Lamzu Atlantis share one OEM protocol (as documented by OpenMouse).
// Output report 8 out, input report 8 back, on collection FF02:0002:
//
//    0    1     2       3..4       5     6..15   16
//    08 | cmd | status | addr (BE) | len | data | sum
//    sum = 0x55 - (bytes 0..=15), so the whole report sums to 0x55
//    cmd 08 read EEPROM, 07 write EEPROM, 04 battery, 10 CID/MID, 12 firmware
//
// EEPROM fields are `value, 0x55 - value` pairs: 0x00 report rate,
// 0x02 stage count, 0x04 active stage, 0x0C + 4n DPI stage n as
// `x, y, mode nibbles (y << 4 | x), check`. ATK receivers are shared
// between models, so the model (and with it the DPI encoding) comes from
// CID/MID. Writes happen only on model + transport pairs that OpenMouse
// verified on hardware; everything else is read-only.
#include "drivers/oemhid.hpp"

#include <algorithm>
#include <chrono>
#include <string>
#include <string_view>

#include "util.hpp"

namespace drivers::oemhid {

namespace {

using hid_link::raw::Channel;
using hid_link::raw::Interface;
using std::chrono::milliseconds;

constexpr uint16_t VID_ATK = 0x373B;
constexpr uint16_t VID_COMPX = 0x3554;

constexpr uint8_t REPORT_ID = 0x08;
// Report id + 16-byte payload.
constexpr size_t FRAME_LEN = 17;
// Generous input buffer; replies are `FRAME_LEN` long.
constexpr size_t READ_LEN = 64;
constexpr size_t DATA = 6;
constexpr size_t MAX_DATA = 10;
constexpr uint8_t SUM = 0x55;
constexpr uint8_t STATUS_OK = 0x00;

constexpr uint16_t CONFIG_PAGE = 0xFF02;
constexpr uint16_t CONFIG_USAGE = 0x0002;

constexpr uint8_t CMD_BATTERY = 0x04;
constexpr uint8_t CMD_WRITE = 0x07;
constexpr uint8_t CMD_READ = 0x08;
constexpr uint8_t CMD_CIDMID = 0x10;
constexpr uint8_t CMD_VERSION = 0x12;

constexpr uint16_t ADDR_SYSTEM = 0x0000;
constexpr uint8_t SYSTEM_LEN = 6;
constexpr uint16_t ADDR_STAGES = 0x000C;
constexpr uint8_t STAGE_LEN = 4;
constexpr uint8_t MAX_STAGES = 8;
constexpr uint8_t MAX_PERCENT = 100;

constexpr milliseconds REPLY_WAIT{500};
// Lamzu echoes a write, ATK does not; either way the mouse needs a moment.
constexpr milliseconds ACK_WAIT{250};
// A sleeping wireless mouse may miss the first CID/MID query.
constexpr uint8_t ID_TRIES = 3;

// Rate table row (code, Hz).
struct Rate {
    uint8_t code;
    uint32_t hz;
};

// Rate codes (= 1000 / interval, 2K+ as flags).
constexpr std::array<Rate, 7> RATES = {{{0x08, 125}, {0x04, 250}, {0x02, 500}, {0x01, 1000}, {0x10, 2000}, {0x20, 4000}, {0x40, 8000}}};
// Lamzu cable: 0x10 is also read as 1000 Hz (vendor UI showed 1000).
constexpr std::array<Rate, 5> RATES_LAMZU = {{{0x08, 125}, {0x04, 250}, {0x02, 500}, {0x01, 1000}, {0x10, 1000}}};

// Stage encoding families.
enum class Codec {
    // (count + 1) * 50; above 30,000 counts of 100.
    Step50,
    // (count + 1) * 10 up to 10,000, then 50s, above 30,000 100s.
    Ten,
};

enum class Access {
    Full,
    ReadOnly,
};

} // namespace

// One mouse model.
struct Spec {
    std::string_view name;
    Codec codec;
    uint32_t min_;
    uint32_t max_;
    std::span<const Rate> rates;
    uint32_t max_hz;
    Access access;
};

// One USB transport (cable or receiver).
struct Port {
    uint16_t vid;
    uint16_t pid;
    // Transport ceiling, e.g. a 1K receiver.
    uint32_t cap_hz;
    Access access;
    // `None`: shared receiver, model comes from CID/MID.
    const Spec* spec;
};

const std::array<uint16_t, 2> VIDS = {VID_ATK, VID_COMPX};

namespace {

constexpr Spec F1_ULTIMATE = {"ATK F1 Ultimate 2.0", Codec::Ten, 10, 42000, RATES, 8000, Access::Full};
constexpr Spec X1_PRO_MAX = {"ATK X1 Pro Max", Codec::Step50, 50, 36000, RATES, 8000, Access::Full};
constexpr Spec A9_PLUS_NK = {"ATK A9 Plus Nearlink", Codec::Step50, 100, 30000, RATES, 1000, Access::Full};
constexpr Spec R1_PRO_MAX = {"VXE R1 Pro Max", Codec::Step50, 100, 30000, RATES, 1000, Access::Full};
constexpr Spec VGN_F2 = {"VGN Dragonfly F2 Master+", Codec::Step50, 50, 26000, RATES, 8000, Access::ReadOnly};
constexpr Spec ATLANTIS = {"Lamzu Atlantis", Codec::Step50, 50, 26000, RATES_LAMZU, 1000, Access::Full};
constexpr Spec ATLANTIS_4K = {"Lamzu Atlantis", Codec::Step50, 50, 26000, RATES, 4000, Access::ReadOnly};

// Models by GetMouseCIDMID (command 0x10) reply.
struct ModelId {
    uint8_t cid;
    uint8_t mid;
    const Spec* spec;
};
constexpr std::array<ModelId, 4> MODELS = {{{1, 8, &F1_ULTIMATE}, {2, 39, &X1_PRO_MAX}, {2, 83, &A9_PLUS_NK}, {2, 27, &R1_PRO_MAX}}};

// Known transports. Unlisted ids (R1 SE+, Pulsar, …) are not opened.
constexpr std::array<Port, 13> PORTS = {{
    {VID_ATK, 0x1017, 8000, Access::Full, nullptr},
    {VID_ATK, 0x101B, 8000, Access::Full, nullptr},
    {VID_ATK, 0x101A, 1000, Access::Full, nullptr},
    {VID_ATK, 0x1115, 1000, Access::Full, nullptr},
    {VID_ATK, 0x10C9, 1000, Access::Full, nullptr},
    {VID_ATK, 0x11D9, 8000, Access::Full, nullptr},
    {VID_COMPX, 0xF58C, 1000, Access::Full, nullptr},
    // Pro Max receiver writes need a full 10-byte system row; not ported.
    {VID_COMPX, 0xF58A, 1000, Access::ReadOnly, nullptr},
    {VID_COMPX, 0xFB57, 8000, Access::ReadOnly, &VGN_F2},
    {VID_COMPX, 0xFB56, 8000, Access::ReadOnly, &VGN_F2},
    {VID_COMPX, 0xF50F, 1000, Access::Full, &ATLANTIS},
    {VID_COMPX, 0xF50D, 1000, Access::ReadOnly, &ATLANTIS},
    // The 4K receiver re-enumerates on a rate change.
    {VID_COMPX, 0xF510, 4000, Access::ReadOnly, &ATLANTIS_4K},
}};

const Port* port(uint16_t vid, uint16_t pid) {
    const auto it = std::ranges::find_if(PORTS, [&](const Port& p) { return p.vid == vid && p.pid == pid; });
    return it == PORTS.end() ? nullptr : &*it;
}

const Spec* model(uint8_t cid, uint8_t mid) {
    const auto it = std::ranges::find_if(MODELS, [&](const ModelId& m) { return m.cid == cid && m.mid == mid; });
    return it == MODELS.end() ? nullptr : it->spec;
}

// 0x55 minus the sum of report bytes 0..=15.
uint8_t checksum(std::span<const uint8_t> b) {
    // Rust panics on a short slice; callers pass whole frames.
    if (b.size() < FRAME_LEN - 1) {
        util::unreachable();
    }
    uint8_t a = SUM;
    for (uint8_t x : b.first(FRAME_LEN - 1)) {
        a = util::wrapping_sub(a, x);
    }
    return a;
}

// Request `[08, cmd, 0, addr hi, addr lo, len, data…, sum]`.
std::array<uint8_t, FRAME_LEN> frame(uint8_t cmd, uint16_t addr, uint8_t len, std::span<const uint8_t> data) {
    std::array<uint8_t, FRAME_LEN> b{};
    b[0] = REPORT_ID;
    b[1] = cmd;
    b[3] = static_cast<uint8_t>(addr >> 8);
    b[4] = static_cast<uint8_t>(addr);
    b[5] = len;
    const size_t n = std::min(data.size(), MAX_DATA);
    std::copy_n(data.begin(), n, b.begin() + DATA);
    b[FRAME_LEN - 1] = checksum(b);
    return b;
}

// Data of a valid, successful reply to one of `cmds`.
std::optional<std::vector<uint8_t>> parse(std::span<const uint8_t> r, std::span<const uint8_t> cmds) {
    if (r.size() < FRAME_LEN || r[0] != REPORT_ID || std::ranges::find(cmds, r[1]) == cmds.end()) {
        return std::nullopt;
    }
    if (r[2] != STATUS_OK || r[FRAME_LEN - 1] != checksum(r)) {
        return std::nullopt;
    }
    const size_t n = std::min<size_t>(r[5], MAX_DATA);
    const auto d = r.subspan(DATA, n);
    return std::vector<uint8_t>(d.begin(), d.end());
}

// Value of a `value, 0x55 - value` pair.
std::optional<uint8_t> pair(uint8_t v, uint8_t check) {
    if (util::wrapping_add(v, check) != SUM) {
        return std::nullopt;
    }
    return v;
}

// Above this, counts are of 100 (the doubled flag).
constexpr uint32_t DOUBLE_ABOVE = 30000;
// Top of the 10-DPI range of `Codec::Ten`.
constexpr uint32_t TEN_TOP = 10000;
constexpr uint32_t FIFTY_BASE = TEN_TOP + 50;
constexpr uint8_t MODE_DOUBLED = 0x01;
constexpr uint8_t MODE_FIFTY = 0x02;

// One axis: (value byte, mode nibble).
struct Axis {
    uint8_t byte;
    uint8_t nibble;
};

Axis encode_axis(Codec codec, uint32_t dpi) {
    const bool doubled = dpi > DOUBLE_ABOVE;
    const uint8_t flag = doubled ? MODE_DOUBLED : 0;
    uint32_t code = 0;
    uint8_t range = 0;
    if (codec == Codec::Step50) {
        code = dpi / (doubled ? 100 : 50) - 1;
    } else {
        const uint32_t v = doubled ? dpi / 2 : dpi;
        if (v <= TEN_TOP) {
            code = v / 10 - 1;
        } else {
            code = (v - FIFTY_BASE) / 50;
            range = MODE_FIFTY;
        }
    }
    return {static_cast<uint8_t>(code & 0xFF), static_cast<uint8_t>((((code >> 8) & 0x03) << 2) | range | flag)};
}

uint32_t decode_axis(Codec codec, uint8_t byte, uint8_t nibble) {
    const uint32_t code = (static_cast<uint32_t>((nibble >> 2) & 0x03) << 8) | byte;
    uint32_t base = 0;
    if (codec == Codec::Step50) {
        base = (code + 1) * 50;
    } else if ((nibble & MODE_FIFTY) != 0) {
        base = FIFTY_BASE + code * 50;
    } else {
        base = (code + 1) * 10;
    }
    return (nibble & MODE_DOUBLED) != 0 ? base * 2 : base;
}

// Stage row with the same DPI on both axes.
std::array<uint8_t, 4> pack_stage(Codec codec, uint32_t dpi) {
    const auto [b, n] = encode_axis(codec, dpi);
    const auto mode = static_cast<uint8_t>((n << 4) | n);
    return {b, b, mode, util::wrapping_sub(util::wrapping_sub(util::wrapping_sub(SUM, b), b), mode)};
}

// X-axis DPI of a stage row, `None` on a bad check byte.
std::optional<uint32_t> unpack_stage(Codec codec, std::span<const uint8_t> s) {
    if (s.size() < STAGE_LEN) {
        return std::nullopt;
    }
    uint8_t sum = 0;
    for (uint8_t x : s.first(4)) {
        sum = util::wrapping_add(sum, x);
    }
    if (sum != SUM) {
        return std::nullopt;
    }
    return decode_axis(codec, s[0], s[2] & 0x0F);
}

// Rust `(from..=to).step_by(step)` appended to `v`.
void push_range(std::vector<uint32_t>& v, uint32_t from, uint32_t to, uint32_t step) {
    for (uint32_t d = from; d <= to; d += step) {
        v.push_back(d);
    }
}

// Every DPI the codec can store between `min` and `max`.
std::vector<uint32_t> dpi_values(const Spec& s) {
    const uint32_t fine = s.codec == Codec::Step50 ? 50 : 10;
    const auto from = [&](uint32_t d) { return std::max(d, s.min_); };
    std::vector<uint32_t> v;
    push_range(v, s.min_, std::min(s.max_, TEN_TOP), fine);
    push_range(v, from(FIFTY_BASE), std::min(s.max_, DOUBLE_ABOVE), 50);
    push_range(v, from(DOUBLE_ABOVE + 100), s.max_, 100);
    return v;
}

uint32_t abs_diff(uint32_t a, uint32_t b) {
    return a > b ? a - b : b - a;
}

} // namespace

std::optional<std::pair<OemHid, hid_link::DeviceInfo>> OemHid::open(const Pick& pick) {
    for (uint16_t vid : VIDS) {
        std::optional<Interface> iface;
        const Port* p = nullptr;
        for (Interface& i : pick.interfaces(vid)) {
            p = port(i.info.vid, i.info.pid);
            if (p == nullptr) {
                continue;
            }
            const bool config = i.usage_page == CONFIG_PAGE && i.usage == CONFIG_USAGE && i.output_len == FRAME_LEN;
            if (config) {
                iface = std::move(i);
                break;
            }
        }
        if (!iface) {
            continue;
        }
        auto ch = Channel::open(iface->path);
        if (!ch) {
            continue;
        }
        return std::pair{OemHid(std::move(*ch), *p, p->spec, 0), std::move(iface->info)};
    }
    return std::nullopt;
}

std::optional<std::vector<uint8_t>> OemHid::call(uint8_t cmd, uint16_t addr, uint8_t len, std::span<const uint8_t> data,
                                                 std::span<const uint8_t> accept) const {
    const auto req = frame(cmd, addr, len, data);
    if (!ch_.write(req, REPLY_WAIT)) {
        return std::nullopt;
    }
    const std::array<uint8_t, 2> want = {static_cast<uint8_t>(addr >> 8), static_cast<uint8_t>(addr)};
    return ch_.read_until(READ_LEN, REPLY_WAIT, [&](std::span<const uint8_t> r) -> std::optional<std::vector<uint8_t>> {
        auto d = parse(r, accept);
        if (!d) {
            return std::nullopt;
        }
        // `parse` checked that `r` holds a whole frame.
        const bool same = cmd != CMD_READ || (r[3] == want[0] && r[4] == want[1] && d->size() >= len);
        if (!same) {
            return std::nullopt;
        }
        return d;
    });
}

std::optional<std::vector<uint8_t>> OemHid::query(uint8_t cmd) const {
    const std::array<uint8_t, 1> accept = {cmd};
    return call(cmd, 0, 0, {}, accept);
}

std::optional<std::vector<uint8_t>> OemHid::peek(uint16_t addr, uint8_t len) const {
    constexpr std::array<uint8_t, 2> ACCEPT = {CMD_READ, CMD_WRITE};
    return call(CMD_READ, addr, len, {}, ACCEPT);
}

bool OemHid::poke(uint16_t addr, std::span<const uint8_t> data) const {
    const auto req = frame(CMD_WRITE, addr, static_cast<uint8_t>(data.size()), data);
    if (!ch_.write(req, REPLY_WAIT)) {
        return false;
    }
    constexpr std::array<uint8_t, 1> ACCEPT = {CMD_WRITE};
    (void)ch_.read_until(READ_LEN, ACK_WAIT, [&](std::span<const uint8_t> r) { return parse(r, ACCEPT); });
    return true;
}

const Spec* OemHid::spec() {
    if (spec_ != nullptr || tries_ >= ID_TRIES) {
        return spec_;
    }
    tries_ += 1;
    const auto id = query(CMD_CIDMID);
    if (!id || id->size() < 2) {
        return nullptr;
    }
    tries_ = ID_TRIES;
    spec_ = model((*id)[0], (*id)[1]);
    return spec_;
}

const Spec* OemHid::writable() {
    const Spec* s = spec();
    if (s == nullptr) {
        return nullptr;
    }
    return port_->access == Access::Full && s->access == Access::Full ? s : nullptr;
}

uint32_t OemHid::ceiling() {
    const Spec* s = spec();
    return s == nullptr ? port_->cap_hz : std::min(s->max_hz, port_->cap_hz);
}

std::vector<uint32_t> OemHid::rates() {
    const uint32_t top = ceiling();
    const Spec* s = spec();
    const std::span<const Rate> table = s == nullptr ? std::span<const Rate>(RATES) : s->rates;
    std::vector<uint32_t> v;
    for (const Rate& r : table) {
        if (r.hz <= top) {
            v.push_back(r.hz);
        }
    }
    std::ranges::sort(v);
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

std::optional<std::array<uint8_t, 3>> OemHid::system() const {
    const auto s = peek(ADDR_SYSTEM, SYSTEM_LEN);
    // `call` only accepts a read reply holding at least `len` bytes.
    if (!s || s->size() < SYSTEM_LEN) {
        return std::nullopt;
    }
    const auto rate = pair((*s)[0], (*s)[1]);
    const auto count = pair((*s)[2], (*s)[3]);
    const auto active = pair((*s)[4], (*s)[5]);
    if (!rate || !count || !active) {
        return std::nullopt;
    }
    return std::array<uint8_t, 3>{*rate, *count, *active};
}

uint16_t OemHid::stage_addr(std::array<uint8_t, 3> sys) {
    const uint8_t count = std::clamp<uint8_t>(sys[1], 1, MAX_STAGES);
    return static_cast<uint16_t>(ADDR_STAGES + std::min<uint8_t>(sys[2], static_cast<uint8_t>(count - 1)) * STAGE_LEN);
}

Ident OemHid::ident() {
    Ident id;
    id.protocol = "CompX report 8";
    const Spec* s = spec();
    id.name = s == nullptr ? std::string() : std::string(s->name);
    // BCD: 02 18 is v2.18.
    const auto v = util::filter(query(CMD_VERSION), [](const std::vector<uint8_t>& x) { return x.size() >= 2; });
    if (v) {
        id.firmware = util::format("v%x.%02x", static_cast<unsigned>((*v)[0]), static_cast<unsigned>((*v)[1]));
    }
    return id;
}

Ability OemHid::ability() {
    Ability a;
    const Spec* s = spec();
    a.dpi = s == nullptr ? std::nullopt : std::optional<DpiRange>(dpi_range::List{dpi_values(*s)});
    a.rates = rates();
    a.battery = query(CMD_BATTERY).has_value();
    a.stages = std::nullopt;
    return a;
}

std::optional<Reading> OemHid::read() {
    const auto sys = system();
    if (!sys) {
        return std::nullopt;
    }
    Reading r;

    const uint32_t top = ceiling();
    const Spec* spec_now = spec();
    const std::span<const Rate> table = spec_now == nullptr ? std::span<const Rate>(RATES) : spec_now->rates;
    // A mouse keeps its 8K setting on a 1K receiver: report the cap.
    const auto hit = std::ranges::find_if(table, [&](const Rate& x) { return x.code == (*sys)[0]; });
    r.rate_hz = hit == table.end() ? std::nullopt : std::optional<uint32_t>(std::min(hit->hz, top));

    if (const Spec* s = spec()) {
        const auto d = peek(stage_addr(*sys), STAGE_LEN);
        r.dpi = d ? unpack_stage(s->codec, *d) : std::nullopt;
    }

    // Percent, charging, then millivolts (the length byte may say 2).
    const auto b = util::filter(query(CMD_BATTERY), [](const std::vector<uint8_t>& x) { return x.size() >= 2; });
    if (b) {
        r.battery = (*b)[0] <= MAX_PERCENT ? std::optional<uint8_t>((*b)[0]) : std::nullopt;
        r.charging = (*b)[1] != 0;
    }
    return r;
}

bool OemHid::set_dpi(uint32_t dpi) {
    const Spec* s = writable();
    if (s == nullptr) {
        return false;
    }
    const std::vector<uint32_t> values = dpi_values(*s);
    // `min_by_key`: the first of equal distances wins.
    const auto best = std::ranges::min_element(values, [&](uint32_t a, uint32_t b) { return abs_diff(a, dpi) < abs_diff(b, dpi); });
    if (best == values.end()) {
        return false;
    }
    const uint32_t value = *best;
    const auto sys = system();
    if (!sys) {
        return false;
    }

    const uint16_t addr = stage_addr(*sys);
    if (!poke(addr, pack_stage(s->codec, value))) {
        return false;
    }
    const auto d = peek(addr, STAGE_LEN);
    return d && unpack_stage(s->codec, *d) == std::optional<uint32_t>(value);
}

bool OemHid::set_rate(uint32_t hz) {
    const Spec* s = writable();
    if (s == nullptr) {
        return false;
    }
    const uint32_t top = ceiling();
    const Rate* best = nullptr;
    for (const Rate& r : s->rates) {
        if (r.hz > top) {
            continue;
        }
        if (best == nullptr || abs_diff(r.hz, hz) < abs_diff(best->hz, hz)) {
            best = &r;
        }
    }
    if (best == nullptr) {
        return false;
    }
    const uint8_t code = best->code;

    const std::array<uint8_t, 2> row = {code, util::wrapping_sub(SUM, code)};
    if (!poke(ADDR_SYSTEM, row)) {
        return false;
    }
    const auto sys = system();
    return sys && (*sys)[0] == code;
}

} // namespace drivers::oemhid

#ifdef WHISKER_TESTS
#include <charconv>
#include <cstdio>

#include "devices.hpp"
#include "test.hpp"

namespace {

using namespace drivers::oemhid;
using Vec = std::vector<uint8_t>;

Vec hex(std::string_view s) {
    Vec out;
    for (std::string_view b : util::split(s, ' ')) {
        uint8_t v = 0;
        const auto [end, ec] = std::from_chars(b.data(), b.data() + b.size(), v, 16);
        if (ec != std::errc{} || end != b.data() + b.size()) {
            util::unreachable();
        }
        out.push_back(v);
    }
    return out;
}

Vec vec(std::span<const uint8_t> s) {
    return {s.begin(), s.end()};
}

std::span<const uint8_t> bytes(std::initializer_list<uint8_t> l) {
    return std::span<const uint8_t>(l.begin(), l.size());
}

constexpr std::array<uint8_t, 1> ONLY_CIDMID = {CMD_CIDMID};
constexpr std::array<uint8_t, 1> ONLY_BATTERY = {CMD_BATTERY};
constexpr std::array<uint8_t, 1> ONLY_READ = {CMD_READ};

} // namespace

TEST_CASE("requests_match_captures") {
    // ATK X1 Pro Max cable (OpenMouse captures/atk-x1-pro-max).
    CHECK(vec(frame(CMD_CIDMID, 0, 0, {})) == hex("08 10 00 00 00 00 00 00 00 00 00 00 00 00 00 00 3d"));
    CHECK(vec(frame(CMD_READ, 0x0C, 4, {})) == hex("08 08 00 00 0c 04 00 00 00 00 00 00 00 00 00 00 35"));
    CHECK(vec(frame(CMD_WRITE, 0x10, 4, bytes({0x18, 0x18, 0x00, 0x25}))) == hex("08 07 00 00 10 04 18 18 00 25 00 00 00 00 00 00 dd"));
    CHECK(vec(frame(CMD_WRITE, 0x00, 2, bytes({0x20, 0x35}))) == hex("08 07 00 00 00 02 20 35 00 00 00 00 00 00 00 00 ef"));
    // Lamzu Atlantis 500 Hz write (docs/lamzu-atlantis-testing.md).
    CHECK(vec(frame(CMD_WRITE, 0x00, 2, bytes({0x02, 0x53}))) == hex("08 07 00 00 00 02 02 53 00 00 00 00 00 00 00 00 ef"));
}

TEST_CASE("replies_decode") {
    const Vec id = util::must(parse(hex("08 10 00 00 00 03 02 27 2c 00 00 00 00 00 00 00 e5"), ONLY_CIDMID));
    CHECK_EQ(util::must(model(id[0], id[1])).name, "ATK X1 Pro Max");

    const Vec bat = util::must(parse(hex("08 04 00 00 00 02 2d 01 0f 06 00 00 00 00 00 00 04"), ONLY_BATTERY));
    CHECK((bat == Vec{45, 1}));

    // 8000 Hz, two stages, stage 1 active.
    const Vec s = util::must(parse(hex("08 08 00 00 00 06 40 15 02 53 01 54 00 00 00 00 40"), ONLY_READ));
    CHECK(pair(s[0], s[1]) == std::optional<uint8_t>(uint8_t{0x40}));
    CHECK(pair(s[2], s[3]) == std::optional<uint8_t>(uint8_t{2}));
    CHECK(pair(s[4], s[5]) == std::optional<uint8_t>(uint8_t{1}));

    // Lamzu receiver reads 250 Hz.
    const Vec l = util::must(parse(hex("08 08 00 00 00 02 04 51 00 00 00 00 00 00 00 00 ee"), ONLY_READ));
    CHECK(pair(l[0], l[1]) == std::optional<uint8_t>(uint8_t{0x04}));
}

// Every model and port is in data/mice.toml under this family.
// CID/MID models have no product id there; ATK ones use ATK's vid.
TEST_CASE("catalogue_agrees") {
    const auto vid_of = [](std::string_view name) { return name.starts_with("ATK") ? VID_ATK : VID_COMPX; };
    for (const ModelId& x : MODELS) {
        const Spec& s = *x.spec;
        const devices::Model* c = devices::listed_as(vid_of(s.name), std::nullopt, s.name);
        CHECK(c != nullptr);
        if (c == nullptr) {
            std::printf("    %.*s not listed\n", static_cast<int>(s.name.size()), s.name.data());
            continue;
        }
        CHECK_EQ(c->family, devices::Family::OemHid);
    }

    for (const Port& p : PORTS) {
        if (p.spec == nullptr) {
            // Shared receiver: the vendor's auto entry.
            bool found = false;
            for (const devices::Model& m : devices::models()) {
                found = found || (m.entry == devices::Entry::Auto && m.vid == p.vid && m.family == devices::Family::OemHid);
            }
            CHECK(found);
            if (!found) {
                std::printf("    %04X\n", p.pid);
            }
            continue;
        }
        const Spec& s = *p.spec;
        const devices::Model* c = devices::listed_as(p.vid, p.pid, s.name);
        CHECK(c != nullptr);
        if (c == nullptr) {
            std::printf("    %.*s %04X not listed\n", static_cast<int>(s.name.size()), s.name.data(), p.pid);
            continue;
        }
        CHECK_EQ(c->family, devices::Family::OemHid);
    }
}

TEST_CASE("bad_checksum_or_status_rejected") {
    Vec r = hex("08 08 00 00 0c 04 0f 0f 00 37 00 00 00 00 00 00 e0");
    CHECK(parse(r, ONLY_READ).has_value());
    CHECK(!parse(r, ONLY_BATTERY));
    r[16] ^= 1;
    CHECK(!parse(r, ONLY_READ));
    r[16] ^= 1;
    r[2] = 1;
    r[16] = util::wrapping_sub<uint8_t>(r[16], 1);
    CHECK(!parse(r, ONLY_READ));
}

TEST_CASE("step50_stages") {
    // X1 Pro Max (PAW3950): 0f 0f 00 37 = 800, 17 17 00 27 = 1200.
    CHECK(unpack_stage(Codec::Step50, bytes({0x0F, 0x0F, 0x00, 0x37})) == std::optional<uint32_t>(800));
    CHECK(unpack_stage(Codec::Step50, bytes({0x17, 0x17, 0x00, 0x27})) == std::optional<uint32_t>(1200));
    CHECK((pack_stage(Codec::Step50, 1250) == std::array<uint8_t, 4>{0x18, 0x18, 0x00, 0x25}));
    CHECK(unpack_stage(Codec::Step50, bytes({0x0F, 0x0F, 0x00, 0x36})) == std::nullopt);
    for (uint32_t dpi : {50u, 12800u, 12850u, 26000u, 30000u, 30100u, 36000u}) {
        CHECK(unpack_stage(Codec::Step50, pack_stage(Codec::Step50, dpi)) == std::optional<uint32_t>(dpi));
    }
}

TEST_CASE("ten_stages") {
    // Pulsar CrazyLight: 800 DPI = raw 0x4f, flags 0.
    CHECK((pack_stage(Codec::Ten, 800) == std::array<uint8_t, 4>{0x4F, 0x4F, 0x00, 0xB7}));
    // 10,050 switches to the 50s range (mode bit 1 on both axes).
    CHECK_EQ(pack_stage(Codec::Ten, 10050)[2], 0x22);
    for (uint32_t dpi : {10u, 10000u, 10050u, 30000u, 30100u, 42000u}) {
        CHECK(unpack_stage(Codec::Ten, pack_stage(Codec::Ten, dpi)) == std::optional<uint32_t>(dpi));
    }
}

TEST_CASE("dpi_lists") {
    const std::vector<uint32_t> v = dpi_values(X1_PRO_MAX);
    CHECK((v.size() >= 2 && v[0] == 50 && v[1] == 100));
    CHECK((std::ranges::find(v, 30000u) != v.end() && std::ranges::find(v, 30100u) != v.end() && std::ranges::find(v, 30050u) == v.end()));
    CHECK_EQ(v.back(), 36000u);

    const std::vector<uint32_t> t = dpi_values(F1_ULTIMATE);
    CHECK((t.size() >= 2 && t[0] == 10 && t[1] == 20));
    CHECK((std::ranges::find(t, 10050u) != t.end() && std::ranges::find(t, 10010u) == t.end()));
    CHECK_EQ(t.back(), 42000u);
    CHECK_EQ(dpi_values(A9_PLUS_NK)[0], 100u);
}

TEST_CASE("ports_and_access") {
    CHECK(util::must(port(VID_ATK, 0x101B)).spec == nullptr);
    CHECK_EQ(util::must(util::must(port(VID_COMPX, 0xF50F)).spec).name, "Lamzu Atlantis");
    CHECK(util::must(port(VID_COMPX, 0xF58A)).access == Access::ReadOnly);
    CHECK(port(VID_COMPX, 0xF58F) == nullptr);
    // Lamzu cable reads 0x10 as 1000 Hz but writes 1000 Hz as 0x01.
    CHECK_EQ(std::ranges::find_if(RATES_LAMZU, [](const Rate& r) { return r.code == 0x10; })->hz, 1000u);
    CHECK_EQ(std::ranges::find_if(RATES_LAMZU, [](const Rate& r) { return r.hz == 1000; })->code, 0x01);
}
#endif
