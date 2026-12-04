// Release signatures: Linux updates open the release page, nothing is
// installed in place, so nothing is verified here yet.
#include "platform/platform.hpp"

namespace platform::sign {

// Always false: no in-place install on Linux.
bool verify_p256(const std::array<uint8_t, 64>&, const std::array<uint8_t, 32>&, const std::array<uint8_t, 64>&) {
    return false;
}

} // namespace platform::sign
