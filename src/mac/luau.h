#pragma once

#include <cstddef>
#include "../../sdk/modloader.h"

namespace titan {

// The subset of the Luau API used by the Titan bridge and crusher binding.
extern MLLuau lua;

// Bind the supported game's in-memory Luau API once at startup, before scripts run.
// Success means the API is bound; the caller still needs a machine-script setup callback.
bool installLuau(const uint8_t* base);

// After binding the in-process game image and installing the backend, test library
// registration, sandbox and thread teardown on a fresh state.
bool smokeLuau();

inline constexpr std::size_t luauSandboxCall = 0x2C8D8C;
inline constexpr std::size_t luauSandbox = 0x10F20CC;

// Call only from the verified single-player post-step callback. Register the
// idle machine scripts and return the bound step VM for backend service.
void* registerCrusherScripts(void* machine);

} // namespace titan
