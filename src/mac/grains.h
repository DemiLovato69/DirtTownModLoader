#pragma once

#include "crusher.h"

namespace titan {

// Resolve a grain material in the live site's table, including site aliases.
// Call on the simulation thread with the current site and the UUID-checked
// 25c710534b58 ARM64 image. IDs are valid only for that site.
std::optional<MaterialId> findGrainMaterial(const std::uint8_t* gameBase, const void* site,
                                            std::string_view name) noexcept;
// Check the current site's grain slots and ledger before accepting belt volume.
[[nodiscard]] bool validGrainMaterial(void* site, MaterialId id) noexcept;

// Both operations require the current, validated single-player site, on the
// simulation thread after grain harvest and before the next solver submission.
// Transfers are refused on snapshot-replacement ticks.
// Positions are world metres and velocities are world metres/second.
// True commits one 0.00125 m³ grain to the engine's spawn queue. False leaves
// ownership with the caller, including when the stock clearance check refuses.
[[nodiscard]] bool spawnGrain(void* site, CrusherVec3 position, CrusherVec3 velocity,
                              MaterialId material) noexcept;

// Removes up to request.count (at most 64) grains of one material from the throat. Copy
// the returned name before the site can unload or replace its material table.
[[nodiscard]] std::optional<CrusherMaterial> collectGrains(void* site,
                                                           const CrusherGrains& request) noexcept;

} // namespace titan
