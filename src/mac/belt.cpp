#include "belt.h"

#include <algorithm>
#include <cmath>

namespace titan {
namespace {
CrusherVec3 operator+(CrusherVec3 a, CrusherVec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
CrusherVec3 operator-(CrusherVec3 a, CrusherVec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
CrusherVec3 operator*(CrusherVec3 v, double n) { return {v.x * n, v.y * n, v.z * n}; }
CrusherVec3 cross(CrusherVec3 a, CrusherVec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
double length(CrusherVec3 v) { return std::hypot(v.x, v.y, v.z); }
} // namespace

CrusherBeltResult BeltQueue::step(const CrusherBelt& r, void* site, BeltSpawn spawn) noexcept {
    const auto first = r.knee - r.foot;
    const auto last = r.tip - r.knee;
    const double firstLength = length(first), lastLength = length(last);
    const double path = firstLength + lastLength;
    const double travel = r.speed * r.dt;
    const auto tangent = lastLength > 0 ? last * (1 / lastLength) :
        firstLength > 0 ? first * (1 / firstLength) : CrusherVec3{};
    const auto across = cross(r.up, tangent);
    const double widthDirection = length(across);
    const auto capacity = static_cast<unsigned>(grains_.size());
    const auto grainAt = [&](unsigned offset) -> Grain& { return grains_[(head_ + offset) % capacity]; };

    CrusherBeltResult result{};
    const bool running = r.speed > 0 && r.dt > 0 && std::isfinite(travel) &&
        path > 0 && std::isfinite(path) && widthDirection > 0 && std::isfinite(widthDirection) &&
        r.halfWidth > 0 && std::isfinite(r.halfWidth);
    if (running) {
        for (unsigned i = 0; i < size_; ++i) {
            auto& grain = grainAt(i);
            grain.distance = std::max(0.0, grain.distance - travel);
        }

        if (r.material && r.volume > 0 && std::isfinite(r.volume) &&
            r.feedStart >= 0 && r.feedEnd >= r.feedStart && std::isfinite(r.feedEnd)) {
            Fraction* fraction = nullptr;
            for (auto& slot : fractions_) {
                if (slot.volume > 0 && slot.material == *r.material) {
                    fraction = &slot;
                    break;
                }
                if (!fraction && slot.volume == 0) fraction = &slot;
            }
            const unsigned freeGrains = capacity - size_;
            const double room = freeGrains * BeltGrainVolume - fractionalVolume_;
            if (fraction && room > 0) {
                result.accepted = std::min(r.volume, room);
                const double prior = fraction->volume;
                const double volume = prior + result.accepted;
                auto count = static_cast<unsigned>(std::min<double>(freeGrains, volume / BeltGrainVolume));
                if (count && count * BeltGrainVolume > volume) --count;
                // shortcut: use the feed band's center in metres, spread feed positions if needed.
                const double feed = std::min(path, r.feedStart + (r.feedEnd - r.feedStart) / 2);
                for (unsigned i = 1; i <= count; ++i) {
                    const double fed = i * BeltGrainVolume - prior;
                    const double stepLeft = std::max(0.0, 1 - fed / result.accepted);
                    grainAt(size_++) = {std::max(0.0, path - feed - travel * stepLeft), *r.material};
                }
                *fraction = {volume - count * BeltGrainVolume, *r.material};
                fractionalVolume_ = std::max(0.0, fractionalVolume_ + (fraction->volume - prior));
            }
        }

        // About 13 grains/tick at Titan's peak. Limit catch-up after a long frame to a few rows.
        const double budget = std::min(32.0, dischargeCredit_ + travel * (960.0 / 3.7));
        const auto attempts = static_cast<unsigned>(budget);
        dischargeCredit_ = budget - attempts;
        constexpr double pitch = 0.11;
        const double lateral = std::max(0.0, r.halfWidth - pitch / 2);
        const auto lanes = static_cast<unsigned>(std::min(32.0, 1 + 2 * (lateral / pitch)));
        const auto side = across * (1 / widthDirection);
        const auto lip = r.tip + cross(tangent, side) * (pitch / 2);
        unsigned poured = 0;
        for (unsigned i = 0; site && spawn && i < attempts && size_ && grainAt(0).distance == 0; ++i) {
            const double offset = lanes > 1 ? lateral * (2.0 * (nextLane_++ % lanes) / (lanes - 1) - 1) : 0;
            const auto position = lip + side * offset + tangent * (pitch * (0.5 + i / lanes));
            if (!spawn(site, position, tangent * r.speed, grainAt(0).material)) continue;
            head_ = (head_ + 1) % capacity;
            --size_;
            ++poured;
        }
        result.poured = poured * BeltGrainVolume;
    }

    for (unsigned i = 0; i < size_; ++i) {
        if (grainAt(i).distance == 0) ++result.waiting;
    }
    result.secondary = size_ * BeltGrainVolume + fractionalVolume_;
    return result;
}

} // namespace titan
