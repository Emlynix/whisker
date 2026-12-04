// Windows backend: Win32 shell, Direct2D/DirectWrite drawing,
// SetupDi/HID device access, registry and shell integration.
//
// Rust `platform/windows/mod.rs` only declares the modules and re-exports
// `sys`; here every module is its own .cpp implementing
// `platform/platform.hpp`, private helpers are in `internal.hpp`, and
// `UPDATE_KIND = UpdateKind::InPlace` is set in `platform.hpp`.
#include "platform/platform.hpp"

static_assert(platform::UPDATE_KIND == platform::UpdateKind::InPlace);
