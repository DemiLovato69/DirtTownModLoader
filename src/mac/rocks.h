#pragma once

#include <array>

#include "crusher.h"

namespace titan {

// Execute once per queued ask on a live single-player site, at the stock crusher's
// post-physics stage of the simulation tick. A phase-2 Lua callback runs earlier.
// gameBase must be the loaded header of the UUID-checked 25c710534b58 arm64 image.
// Copy the material name before the site can unload. A null result maps to no Lua values.
std::optional<CrusherRock> processRockRequest(const std::uint8_t* gameBase, void* site,
                                             const CrusherAsk& request,
                                             const std::array<std::optional<BodyId>, 3>& otherJaw = {}) noexcept;

} // namespace titan
