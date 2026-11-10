// Stand-in for `devices::listed_as` (src/devices.cpp not written yet), so
// the eternico tests link. It lists nothing: `catalogue_agrees` fails
// until the real catalogue is linked instead of this file.
#include "devices.hpp"

namespace devices {

const Model* listed_as(uint16_t, std::optional<uint16_t>, std::string_view) {
    return nullptr;
}

} // namespace devices
