#pragma once

#include "site.h"

namespace titan {

const CrusherBackend& gameBackend() noexcept;

// Invoke once per matching crusher step VM at the verified post-step event on its
// simulation thread, even if the script issued no request. The caller verifies single player.
// Fresh registration must have called forgetCrusherVm(L) before the first post-step event.
void serviceCrusherBackend(void* site, void* L) noexcept;
// Invoke on that thread before fresh registration and before VM destruction.
void forgetCrusherVm(void* L) noexcept;

} // namespace titan
