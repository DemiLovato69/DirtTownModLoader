#include "grains.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <exception>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>

namespace titan {
extern const std::uint8_t* game;

namespace {

// 25c710534b58 ARM64, UUID D2C66119-9835-3851-8EDE-4BCA9354C1C6.
constexpr std::size_t materialTable = 0x2f78;
constexpr std::size_t materialStride = 0x160;
constexpr std::size_t materialBalance = 0x1bc58;
constexpr std::size_t grainSolver = 0x47f0;
constexpr std::size_t snapshotReplacement = 0x14b72;
constexpr std::size_t clearanceHistory = 0x2b0;
constexpr std::size_t clearanceStride = 0x14;
constexpr std::size_t spawnQueue = 0x310;
constexpr unsigned materialLimit = 16;
constexpr unsigned grainLimit = 0x80000;
constexpr unsigned commandLimit = 0x10000;
constexpr unsigned intakeLimit = 64;
constexpr double grainVolume = 0.00125;
// The stock simulation widens this float for its per-material volume ledger.
constexpr double nativeGrainVolume = static_cast<double>(0.00125f);

struct GrainVec3 { float x, y, z; };
static_assert(sizeof(GrainVec3) == 12);

struct Grain {
    GrainVec3 position;
    MaterialId material;
    GrainVec3 velocity;
    std::uint32_t flags;
    std::byte rest[16];
};
static_assert(sizeof(Grain) == 0x30 && offsetof(Grain, flags) == 0x1c);

template<class T>
T read(const std::byte* address) noexcept {
    T value;
    std::memcpy(&value, address, sizeof(value));
    return value;
}

struct NativeVector {
    std::uintptr_t begin, end, capacity;

    std::optional<unsigned> size(std::size_t stride, unsigned limit = std::numeric_limits<unsigned>::max()) const noexcept {
        if (end < begin || capacity < end || (!begin && capacity) || begin % 4) return {};
        const auto bytes = end - begin;
        if (bytes % stride || (capacity - begin) % stride || bytes / stride > limit) return {};
        return static_cast<unsigned>(bytes / stride);
    }

    std::byte* data() const noexcept { return reinterpret_cast<std::byte*>(begin); }
};

std::byte* readySolver(std::byte* site) noexcept {
    if (!game || !site) return nullptr;
    // The stock site path at 0xb8613c can replace the snapshot later in this tick.
    if (read<std::uint8_t>(site + snapshotReplacement)) return nullptr;
    auto* solver = site + grainSolver;
    // The in-flight handle is cleared by harvest.
    if (read<std::uintptr_t>(solver + 0x228) || !read<std::uintptr_t>(solver + 0x248)) return nullptr;
    return solver;
}

unsigned commandRoom(const std::byte* solver) noexcept {
    // The stock submit routine at 0xcd429c shares its command budget among these queues.
    const auto spawns = read<NativeVector>(solver + spawnQueue).size(sizeof(Grain), commandLimit);
    const auto bonded = read<NativeVector>(solver + 0x328).size(0x1d0, commandLimit);
    const auto removals = read<NativeVector>(solver + 0x498).size(8, commandLimit);
    const auto moves = read<NativeVector>(solver + 0x4b0).size(0x40, commandLimit);
    if (!spawns || !bonded || !removals || !moves) return 0;
    return commandLimit - std::min(commandLimit, *spawns + *bonded + *removals + *moves);
}

unsigned grainMaterialCount(const std::byte* site) noexcept {
    const auto materials = read<NativeVector>(site + materialTable).size(materialStride);
    return std::min(materials.value_or(0), materialLimit);
}

std::byte* materialCounter(const std::byte* site, MaterialId id) noexcept {
    if (!site || id >= grainMaterialCount(site)) return nullptr;
    const auto balance = read<NativeVector>(site + materialBalance);
    const auto counters = balance.size(sizeof(double));
    if (!counters || id >= *counters) return nullptr;
    return balance.data() + id * sizeof(double);
}

bool canCreditGrain(double volume) noexcept {
    return std::isfinite(volume) && volume + nativeGrainVolume != volume;
}

bool hasGrainMaterial(const std::byte* site, MaterialId id) noexcept {
    const auto* balance = materialCounter(site, id);
    return balance && canCreditGrain(read<double>(balance));
}

std::string_view materialName(const std::byte* site, MaterialId id) noexcept {
    // The native lookup reads an Apple libc++ string at the start of each row.
    const auto* entry = read<NativeVector>(site + materialTable).data() + id * materialStride;
    const auto tag = read<std::uint8_t>(entry + 0x17);
    if (tag <= 22) return {reinterpret_cast<const char*>(entry), tag};
    const auto* text = read<const char*>(entry);
    if (!(tag & 0x80) || !text) return {};
    return {text, read<std::size_t>(entry + 8)};
}

bool finite(CrusherVec3 v) noexcept {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

constexpr double dot(CrusherVec3 a, CrusherVec3 b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

constexpr CrusherVec3 leftOf(CrusherVec3 up, CrusherVec3 forward) noexcept {
    return {up.y * forward.z - up.z * forward.y, up.z * forward.x - up.x * forward.z,
            up.x * forward.y - up.y * forward.x};
}

constexpr bool inside(CrusherBox box, CrusherVec3 v) noexcept {
    return v.x >= box.min.x && v.x <= box.max.x && v.y >= box.min.y && v.y <= box.max.y &&
           v.z >= box.min.z && v.z <= box.max.z;
}

std::optional<CrusherBox> intakeBounds(const CrusherGrains& request) noexcept {
    const auto& throat = request.throat;
    if (!finite(throat.position) || !finite(throat.up) || !finite(throat.forward) ||
        std::abs(dot(throat.up, throat.up) - 1) > 0.001 ||
        std::abs(dot(throat.forward, throat.forward) - 1) > 0.001 ||
        std::abs(dot(throat.up, throat.forward)) > 0.001 ||
        !finite(throat.bounds.min) || !finite(throat.bounds.max) ||
        !finite({request.rimMinX, request.rimHeight, request.rimMinZ}) ||
        !finite({request.rimMaxX, request.low, request.rimMaxZ}) || !std::isfinite(request.mouth) ||
        request.low > request.rimHeight) return {};

    // shortcut: take settled grains at the jaw only; add the feeder/rim draw-down after live calibration.
    const CrusherBox box{
        {std::max(throat.bounds.min.x, request.rimMinX), throat.bounds.min.y,
         std::max({throat.bounds.min.z, request.rimMinZ, request.mouth})},
        {std::min(throat.bounds.max.x, request.rimMaxX), std::min(throat.bounds.max.y, request.low),
         std::min(throat.bounds.max.z, request.rimMaxZ)}};
    if (box.min.x >= box.max.x || box.min.y >= box.max.y || box.min.z >= box.max.z) return {};
    return box;
}

constexpr bool canCollect(const Grain& grain, const CrusherHopper& throat, CrusherVec3 left,
                          CrusherBox bounds) noexcept {
    // In readback, 1 marks a live loose grain; bit 1 is used for bonded grains.
    if (grain.flags != 1) return false;
    const CrusherVec3 velocity{grain.velocity.x, grain.velocity.y, grain.velocity.z};
    if (!(dot(velocity, velocity) <= 0.04)) return false;
    const CrusherVec3 delta{grain.position.x - throat.position.x, grain.position.y - throat.position.y,
                            grain.position.z - throat.position.z};
    return inside(bounds, {dot(delta, left), dot(delta, throat.up), dot(delta, throat.forward)});
}

static_assert(leftOf({0, 1, 0}, {0, 0, 1}).x == 1);

} // namespace

std::optional<MaterialId> findGrainMaterial(const std::uint8_t* gameBase, const void* site,
                                            std::string_view name) noexcept {
    const auto* bytes = static_cast<const std::byte*>(site);
    if (!gameBase || !bytes || name.empty() || !grainMaterialCount(bytes)) return {};

    // Stock screener setup at RVA 0x9f937c passes this table to its material resolver.
    constexpr std::uintptr_t materialLookup = 0x456d20;
    static_assert(sizeof(std::string) == 24);
    const auto lookup = reinterpret_cast<int (*)(const void*, const std::string&)>(
        reinterpret_cast<std::uintptr_t>(gameBase) + materialLookup);
    try {
        const int id = lookup(bytes + materialTable, std::string(name));
        if (id >= 0 && hasGrainMaterial(bytes, static_cast<MaterialId>(id))) return static_cast<MaterialId>(id);
    } catch (const std::bad_alloc&) {
        return {};
    } catch (const std::length_error&) {
        return {};
    }
    return {};
}

bool validGrainMaterial(void* site, MaterialId id) noexcept {
    return hasGrainMaterial(static_cast<const std::byte*>(site), id);
}

bool spawnGrain(void* site, CrusherVec3 position, CrusherVec3 velocity, MaterialId material) noexcept {
    constexpr double positionLimit = 100000; // Keep the 21-bit, ~0.1 m spatial cells from wrapping.
    constexpr double velocityLimit = 12; // The installed grains.toml's max_speed, in m/s.
    if (!finite(position) || !finite(velocity) || std::abs(position.x) >= positionLimit ||
        std::abs(position.y) >= positionLimit || std::abs(position.z) >= positionLimit ||
        dot(velocity, velocity) > velocityLimit * velocityLimit) return false;

    auto* bytes = static_cast<std::byte*>(site);
    auto* solver = readySolver(bytes);
    if (!solver || !commandRoom(solver)) return false;
    auto* balance = materialCounter(bytes, material);
    if (!balance) return false;
    const double volume = read<double>(balance);
    if (!canCreditGrain(volume)) return false;

    // Clearance uses only the solver's CPU hash and history, not Jolt. The
    // stock probe requires power-of-two buckets and one chain link per entry.
    const auto history = read<NativeVector>(solver + clearanceHistory).size(clearanceStride, grainLimit);
    const auto buckets = read<NativeVector>(solver + 0x2c8).size(16, 4 * grainLimit);
    const auto links = read<NativeVector>(solver + 0x2e0).size(4, grainLimit);
    if (!history || !buckets || links != history || (*history && *history >= *buckets) ||
        (*buckets && (*buckets & (*buckets - 1)))) return false;
    const auto before = read<NativeVector>(solver + spawnQueue).size(sizeof(Grain), commandLimit);
    if (!before) return false;

    // The native queue takes absolute float XYZ. Submit subtracts the GPU origin from X/Z itself.
    const GrainVec3 at{static_cast<float>(position.x), static_cast<float>(position.y), static_cast<float>(position.z)};
    const GrainVec3 speed{static_cast<float>(velocity.x), static_cast<float>(velocity.y), static_cast<float>(velocity.z)};
    // Stock crusher discharge at 0x96f81c checks clearance before enqueuing.
    const auto spawn = reinterpret_cast<bool (*)(void*, const GrainVec3&, const GrainVec3&, MaterialId)>(
        reinterpret_cast<std::uintptr_t>(game) + 0xccefe0);
    try {
        if (!spawn(solver, at, speed, material)) return false;
    } catch (const std::exception&) {
        // The grain queue commits before clearance history grows. Never re-offer a committed grain.
        const auto after = read<NativeVector>(solver + spawnQueue).size(sizeof(Grain), commandLimit);
        if (after != *before + 1) return false;
        const auto recent = read<NativeVector>(solver + clearanceHistory);
        if (recent.size(clearanceStride, grainLimit + 1) == *history + 1) {
            // No chain link was installed for the last entry if an allocation threw.
            const auto end = recent.end - clearanceStride;
            std::memcpy(solver + clearanceHistory + offsetof(NativeVector, end), &end, sizeof end);
        }
    }
    const double updated = volume + nativeGrainVolume;
    std::memcpy(balance, &updated, sizeof updated);
    return true;
}

std::optional<CrusherMaterial> collectGrains(void* site, const CrusherGrains& request) noexcept {
    if (!request.count || request.count > intakeLimit) return {};
    const auto bounds = intakeBounds(request);
    auto* bytes = static_cast<std::byte*>(site);
    auto* solver = readySolver(bytes);
    if (!bounds || !solver || read<std::uint8_t>(solver + 0xc65) != 1) return {};

    const auto rows = read<NativeVector>(solver + 0x4c8);
    const auto rowCount = rows.size(sizeof(Grain), grainLimit);
    const unsigned limit = std::min(request.count, commandRoom(solver));
    if (!rowCount || *rowCount != read<std::uint32_t>(solver + 0xc60) || !limit) return {};

    const auto left = leftOf(request.throat.up, request.throat.forward);
    std::array<unsigned, intakeLimit> selected;
    unsigned count = 0;
    MaterialId material = 0;
    std::string_view name;
    std::byte* balance = nullptr;
    double volume = 0;
    // shortcut: scan CPU readback like the reference; use a verified spatial query if this dominates the tick.
    for (unsigned i = 0; i < *rowCount && count < limit; ++i) {
        const auto grain = read<Grain>(rows.data() + i * sizeof(Grain));
        if ((count && grain.material != material) || !canCollect(grain, request.throat, left, *bounds)) continue;
        if (!count) {
            material = grain.material;
            balance = materialCounter(bytes, material);
            if (!balance) continue;
            name = materialName(bytes, material);
            volume = read<double>(balance);
            if (name.empty() || !std::isfinite(volume) || volume - nativeGrainVolume == volume) continue;
        }
        selected[count++] = i;
    }

    // As at 0xa3a5fc, remove by current snapshot index and material. The native
    // function queues the removal and clears that row so a second intake can't eat it.
    const auto remove = reinterpret_cast<void (*)(void*, unsigned, MaterialId)>(
        reinterpret_cast<std::uintptr_t>(game) + 0xcd142c);
    unsigned removed = 0;
    try {
        for (; removed < count; ++removed) remove(solver, selected[removed], material);
    } catch (const std::bad_alloc&) {
        // A failed queue growth leaves that grain untouched; settle any preceding removals.
    } catch (const std::length_error&) {
    }
    if (!removed) return {};
    const double updated = volume - removed * nativeGrainVolume;
    std::memcpy(balance, &updated, sizeof updated);
    return CrusherMaterial{name, material, removed * grainVolume};
}

} // namespace titan
