#pragma once

#include "crusher.h"

namespace titan {

struct SiteSession {
    CrusherSession session = CrusherSession::NotReady;
    void* site = nullptr;
};

// base is the main Mach-O image in memory. L must be a live game Luau state.
// The site is borrowed for this synchronous step callback and only returned in single player.
[[nodiscard]] SiteSession GetSiteSession(const std::uint8_t* base, void* L) noexcept;

// site must be a verified live site from this build.
[[nodiscard]] std::uint32_t siteTick(const void* site) noexcept;

} // namespace titan
