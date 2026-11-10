// Private items of `devices` that its submodule `devices::data` uses
// (`use super::slug`). Not for other modules.
#pragma once

#include <string>
#include <string_view>

namespace devices {

// "Katar Pro XT" -> "katar-pro-xt".
std::string slug(std::string_view name);

} // namespace devices
