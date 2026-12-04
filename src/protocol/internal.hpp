// Private items of `protocol` that its submodule `protocol::buttons`
// uses (`use super::frame`). Not for other modules.
#pragma once

#include <array>
#include <cstdint>
#include <span>

#include "protocol.hpp"

namespace protocol {

std::array<uint8_t, REPORT_LEN> frame(uint8_t cmd, uint8_t seq, std::span<const uint8_t> data);

} // namespace protocol
