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
// Luau accumulates batches over many ticks; this is less than a billionth of a grain.
constexpr double grainRoundingVolume = 1e-12;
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
    const bool geometry = r.dt > 0 && std::isfinite(r.dt) &&
        path > 0 && std::isfinite(path) && widthDirection > 0 && std::isfinite(widthDirection) &&
        r.halfWidth > 0 && std::isfinite(r.halfWidth);
    const bool running = geometry && r.speed > 0 && std::isfinite(travel);
    const bool drop = geometry && r.mode == 2;
    const bool offer = r.material && r.volume > 0 && std::isfinite(r.volume) &&
        r.feedStart >= 0 && r.feedEnd >= r.feedStart && std::isfinite(r.feedEnd);
    // The stock feed script puts accepted volume directly into its jaw queue.
    if (running && r.mode == 0 && offer) result.accepted = r.volume;

    if (running && r.mode == 1) {
        for (unsigned i = 0; i < size_; ++i) {
            auto& grain = grainAt(i);
            grain.distance = std::max(0.0, grain.distance - travel);
        }

        if (offer) {
            Fraction* fraction = nullptr;
            for (auto& slot : fractions_) {
                if (slot.volume > 0 && slot.material == *r.material) {
                    fraction = &slot;
                    break;
                }
                if (!fraction && slot.volume == 0) fraction = &slot;
            }
            const unsigned freeGrains = capacity - size_;
            const double room = std::max(0.0, freeGrains * BeltGrainVolume - fractionalVolume_);
            if (fraction && room > 0) {
                result.accepted = std::min(r.volume, room);
                const double prior = fraction->volume;
                const double volume = prior + result.accepted;
                const auto count = static_cast<unsigned>(std::min<double>(freeGrains,
                    (volume + grainRoundingVolume) / BeltGrainVolume));
                // shortcut: use the feed band's center in metres, spread feed positions if needed.
                const double feed = std::min(path, r.feedStart + (r.feedEnd - r.feedStart) / 2);
                for (unsigned i = 1; i <= count; ++i) {
                    const double fed = i * BeltGrainVolume - prior;
                    const double stepLeft = std::clamp(1 - fed / result.accepted, 0.0, 1.0);
                    grainAt(size_++) = {std::max(0.0, path - feed - travel * stepLeft), *r.material};
                }
                *fraction = {std::max(0.0, volume - count * BeltGrainVolume), *r.material};
                fractionalVolume_ = 0;
                for (const auto& slot : fractions_) fractionalVolume_ += slot.volume;
            }
        }
    }

    if ((running && r.mode == 1) || drop) {
        constexpr double lanePitch = .11, rowPitch = .13, layerPitch = .12;
        // Keep the fast belt's throw shorter without slowing the load on the belt.
        const double launchSpeed = std::min(r.speed, 6.5);
        const double movement = std::min((drop ? 2.6 : launchSpeed) * r.dt, .25);
        const auto velocity = drop ? CrusherVec3{} : tangent * launchSpeed;
        const auto fullLanes = static_cast<unsigned>(1 + std::min(31.0,
            2 * std::max(0.0, r.halfWidth - lanePitch / 2) / lanePitch));
        // Tracked's five-lane main belt must take both full-rate streams when folded.
        const unsigned layers = r.line == 0 && fullLanes == 5 ? 5 : 4;
        const auto side = across * (1 / widthDirection);
        const auto normal = cross(tangent, side);
        // Move the row phase with the stream, so the next tick fills behind the preceding rows.
        dischargePhase_ = std::fmod(dischargePhase_ + movement, rowPitch);
        unsigned poured = 0;
        const auto ready = [&] { return size_ && (drop || grainAt(0).distance == 0); };
        for (unsigned layer = 0; site && spawn && layer < layers && ready(); ++layer) {
            const unsigned lanes = fullLanes - (fullLanes > 1 ? layer % 2 : 0);
            double row = dischargePhase_ - rowPitch * layer / layers;
            if (row < 0) row += rowPitch;
            for (; row < movement && ready(); row += rowPitch) {
                const auto offset = normal * (lanePitch / 2 + layer * layerPitch) +
                    tangent * (lanePitch / 2 + row);
                const unsigned start = nextLane_++ % lanes;
                for (unsigned i = 0; i < lanes && ready(); ++i) {
                    const auto& grain = grainAt(0);
                    auto release = r.tip;
                    if (drop) {
                        const double distance = std::min(grain.distance, path);
                        release = distance > lastLength
                            ? r.knee - first * ((distance - lastLength) / firstLength)
                            : r.tip - tangent * distance;
                    }
                    const double lateral = lanePitch * (static_cast<double>((start + i) % lanes) - (lanes - 1) / 2.0);
                    ++result.attempts;
                    if (!spawn(site, release + offset + side * lateral, velocity, grain.material)) {
                        ++result.rejected;
                        continue;
                    }
                    head_ = (head_ + 1) % capacity;
                    --size_;
                    ++poured;
                }
            }
        }
        result.poured = poured * BeltGrainVolume;
    }

    for (unsigned i = 0; i < size_; ++i) {
        if (drop || grainAt(i).distance == 0) ++result.waiting;
    }
    result.secondary = size_ * BeltGrainVolume + fractionalVolume_;
    return result;
}

} // namespace titan
