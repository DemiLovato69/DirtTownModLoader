#pragma once

#include <string>

#include "crusher.h"
#include "settings.h"

namespace titan {

// Verify the exact stock source before applying edits; leave it intact on failure.
bool tuneSource(std::string& source, CrusherKind kind, const Settings& config);

// Call once at first registration, after validating the live game's controller bytecode
// and its idle, writable sandbox thread, before it can take in any material.
bool applyTuning(void* L, CrusherKind kind);

} // namespace titan
