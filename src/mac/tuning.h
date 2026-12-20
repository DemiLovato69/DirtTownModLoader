#pragma once

#include <optional>
#include <string>

#include "crusher.h"
#include "settings.h"

namespace titan {

// Workshop-relative path, or null for an unsupported kind.
const char* controllerPath(CrusherKind kind);
std::optional<std::string> loadControllerSource(CrusherKind kind);

// Verify the exact stock source for kind before applying edits; leave it intact on failure.
bool tuneSource(std::string& source, CrusherKind kind, const Settings& config);

// Call once at first registration, after validating the live game's controller bytecode
// and its idle, writable sandbox thread, before it can take in any material.
bool applyTuning(void* L, CrusherKind kind);

} // namespace titan
