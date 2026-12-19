#pragma once

#include <cstdint>

namespace titan {

// Call once at startup, after validating the executable's SHA and UUID.
bool installPhysics(const std::uint8_t* base);

} // namespace titan
