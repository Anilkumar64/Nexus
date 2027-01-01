#pragma once

namespace nexus {

// The returned string literal stays valid for the lifetime of the program.
[[nodiscard]] const char* version() noexcept;

} // namespace nexus
