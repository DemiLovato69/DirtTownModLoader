#include "rocks.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>

namespace titan {
namespace {

// RVAs and layouts for Mach-O UUID D2C66119-9835-3851-8EDE-4BCA9354C1C6.
constexpr std::size_t kRockVector = 0x10ab8;
constexpr std::size_t kRockSize = 0x480;
constexpr std::size_t kMaterialVector = 0x2f78;
constexpr std::size_t kMaterialSize = 0x160;
constexpr std::size_t kPhysics = 0x4780;
constexpr std::size_t kExcludedBody = 0x103f4;
constexpr std::size_t kOnlineSession = 0x14b70;
constexpr std::size_t kGetPose = 0x30efe0;
constexpr std::size_t kBodyIsAdded = 0xec90d8;
constexpr std::size_t kRemoveRock = 0xc1f110;
constexpr std::size_t kSplitAt = 0x8a12c0;

struct alignas(32) WorldPoint { double x, y, z, padding; };
struct alignas(32) BodyPose {
    std::byte basis[0x40];
    WorldPoint position;
};
static_assert(offsetof(BodyPose, position) == 0x40 && sizeof(BodyPose) == 0x60);

struct alignas(16) SplitOptions {
    // Fixed values from the reference crusher (DLL RVAs 0x1f8e and 0x1f99).
    float fragmentThrow = 0.05f;
    std::byte unusedBeforeCount[0x24]{};
    std::int32_t maxPieces = 3;
    std::byte unusedBeforeFlags[0x8]{};
    std::uint8_t splitRocks = 1;
    std::uint8_t crusher = 1;
    std::byte unusedAfterFlags[0x2a]{};
};
static_assert(offsetof(SplitOptions, maxPieces) == 0x28);
static_assert(offsetof(SplitOptions, splitRocks) == 0x34 && sizeof(SplitOptions) == 0x60);

template <typename T>
T read(const std::byte* address) noexcept {
    T value;
    std::memcpy(&value, address, sizeof(value));
    return value;
}

struct SiteRecords {
    const std::byte* data;
    std::size_t count;
};

SiteRecords siteRecords(const std::byte* vector, std::size_t stride) noexcept {
    const auto start = read<std::uintptr_t>(vector);
    const auto end = read<std::uintptr_t>(vector + 8);
    const auto capacity = read<std::uintptr_t>(vector + 16);
    if (!start || end < start || capacity < end || (end - start) % stride != 0) return {};
    return {reinterpret_cast<const std::byte*>(start), (end - start) / stride};
}

constexpr double dot(CrusherVec3 a, CrusherVec3 b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

constexpr CrusherVec3 cross(CrusherVec3 a, CrusherVec3 b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

bool finite(CrusherVec3 v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

constexpr bool includes(CrusherBox box, CrusherVec3 xyz) noexcept {
    return xyz.x >= box.min.x && xyz.x <= box.max.x &&
           xyz.y >= box.min.y && xyz.y <= box.max.y &&
           xyz.z >= box.min.z && xyz.z <= box.max.z;
}

std::string_view materialName(const std::byte* entry) noexcept {
    // The name is the first libc++ string in the stock material record.
    const auto lengthOrTag = read<std::uint8_t>(entry + 0x17);
    if (lengthOrTag <= 22) return {reinterpret_cast<const char*>(entry), lengthOrTag};
    if (!(lengthOrTag & 0x80)) return {};
    const auto* data = read<const char*>(entry);
    return data ? std::string_view(data, read<std::size_t>(entry + 8)) : std::string_view{};
}

static_assert(includes({{-2, 0, -4}, {2, 5, 0}}, {0, 1, -3}));
static_assert(!includes({{-2, 0, -4}, {2, 5, 0}}, {0, 1, 1}));
static_assert(cross({0, 1, 0}, {0, 0, 1}).x == 1);

} // namespace

std::optional<CrusherRock> processRockRequest(const std::uint8_t* gameBase, void* site,
                                             const CrusherAsk& request,
                                             const std::array<std::optional<BodyId>, 3>& otherJaw) noexcept {
    if (!gameBase || !site || !std::isfinite(request.breakThreshold) || request.breakThreshold <= 0)
        return {};
    const auto& hopper = request.hopper;
    if (!finite(hopper.position) || !finite(hopper.bounds.min) || !finite(hopper.bounds.max) ||
        !includes(hopper.bounds, hopper.bounds.min) || !finite(hopper.up) || !finite(hopper.forward) ||
        std::abs(dot(hopper.up, hopper.up) - 1) > 0.001 ||
        std::abs(dot(hopper.forward, hopper.forward) - 1) > 0.001 ||
        std::abs(dot(hopper.up, hopper.forward)) > 0.001) return {};

    auto* siteBytes = static_cast<std::byte*>(site);
    if (read<std::uint8_t>(siteBytes + kOnlineSession) != 0) return {};
    const auto rocks = siteRecords(siteBytes + kRockVector, kRockSize);
    const auto materials = siteRecords(siteBytes + kMaterialVector, kMaterialSize);
    const auto excluded = read<BodyId>(siteBytes + kExcludedBody);
    const auto image = reinterpret_cast<std::uintptr_t>(gameBase);
    auto* physics = siteBytes + kPhysics;
    const auto* physicsState = read<const std::byte*>(physics + 0x28);
    if (!physicsState) return {};
    const auto* physicsSystem = read<const std::byte*>(physicsState + 0x38);
    if (!physicsSystem) return {};
    const auto* bodyInterface = physicsSystem + 0x1a0;
    const auto bodyIsAdded = reinterpret_cast<bool (*)(const void*, const BodyId*)>(image + kBodyIsAdded);
    const auto getPose = reinterpret_cast<BodyPose (*)(void*, BodyId)>(image + kGetPose);
    const auto right = cross(hopper.up, hopper.forward);

    // shortcut: scans the site's rocks like the reference plugin; use a spatial query if large sites make this costly.
    double lowest = std::numeric_limits<double>::infinity();
    std::optional<CrusherRock> result;
    for (std::size_t i = 0; i < rocks.count; ++i) {
        const auto* rock = rocks.data + i * kRockSize;
        const auto body = read<BodyId>(rock);
        if (body == std::numeric_limits<BodyId>::max() || body == excluded || request.exclude == body ||
            std::find(otherJaw.begin(), otherJaw.end(), body) != otherJaw.end()) continue;
        const auto volume = read<double>(rock + 0x20);
        const auto material = read<MaterialId>(rock + 0x2c);
        if (!(volume > 0 && volume < 1000) || material >= materials.count) continue;

        // The pose getter returns identity at the origin for a stale body ID.
        if (!bodyIsAdded(bodyInterface, &body)) continue;
        const auto center = getPose(physics, body).position;
        const CrusherVec3 offset{center.x - hopper.position.x, center.y - hopper.position.y,
                                 center.z - hopper.position.z};
        const CrusherVec3 local{dot(offset, right), dot(offset, hopper.up), dot(offset, hopper.forward)};
        if (!includes(hopper.bounds, local)) continue;
        const bool eat = request.eat == body;
        if (!eat && local.y >= lowest) continue;
        const auto name = materialName(materials.data + material * kMaterialSize);
        if (name.empty()) continue;
        result = CrusherRock{body, {name, material, volume}, CrusherRockOutcome::Candidate};
        lowest = local.y;
        if (!eat) continue;

        if (volume > request.breakThreshold) {
            // The stock crusher uses this localized split path; it may leave the rock intact.
            const auto splitAt = reinterpret_cast<void (*)(void*, const WorldPoint*, const SplitOptions*)>(
                image + kSplitAt);
            const SplitOptions options;
            splitAt(site, &center, &options);
            result->outcome = CrusherRockOutcome::BreakAttempted;
        } else {
            // This is the stock jaw's removal call, including site and physics bookkeeping.
            const auto removeRock = reinterpret_cast<void (*)(void*, std::size_t)>(image + kRemoveRock);
            removeRock(site, i);
            result->outcome = CrusherRockOutcome::Consumed;
        }
        break;
    }
    return result;
}

} // namespace titan
