#pragma once

#include <array>

#include "crusher.h"

namespace titan {

inline constexpr double BeltGrainVolume = 0.00125;
using BeltSpawn = bool (*)(void* site, CrusherVec3 position, CrusherVec3 velocity, MaterialId material) noexcept;

// Keep one queue per physical belt in the live site. Discard it when that site ends.
class BeltQueue {
public:
    // A true spawn return commits one grain. secondary is buffered volume (m³);
    // waiting counts whole grains ready to pour, and poured is the volume spawned this step.
    // Internal feed transfers report only acceptance; the caller owns the accepted volume.
    CrusherBeltResult step(const CrusherBelt& request, void* site, BeltSpawn spawn) noexcept;

private:
    struct Grain { double distance; MaterialId material; };
    struct Fraction { double volume; MaterialId material; };
    std::array<Grain, 2048> grains_{}; // 2.56 m³, including in-flight output.
    // shortcut: 64 fractional material slots, increase if the live site can exceed that many IDs.
    std::array<Fraction, 64> fractions_{};
    unsigned head_ = 0, size_ = 0, nextLane_ = 0;
    double fractionalVolume_ = 0, dischargePhase_ = 0;
};

} // namespace titan
