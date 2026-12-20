#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace titan {

using CrusherId = std::uint32_t; // Nonzero backend identity.
using BodyId = std::uint32_t;
using MaterialId = std::uint32_t;

struct CrusherVec3 { double x, y, z; };
struct CrusherBox { CrusherVec3 min, max; };
struct CrusherHopper {
    CrusherVec3 position, up, forward;
    CrusherBox bounds;
};

struct CrusherAsk {
    CrusherHopper hopper;
    std::optional<BodyId> eat;
    double breakThreshold;
    unsigned lane = 0;
    std::optional<BodyId> exclude = {};
};

struct CrusherGrains {
    CrusherHopper throat;
    double rimHeight, rimMinX, rimMinZ, rimMaxX, rimMaxZ;
    double low, mouth;
    unsigned count;
};

struct CrusherBelt {
    CrusherVec3 foot, tip, up, knee;
    double halfWidth, speed, dt;
    std::optional<MaterialId> material;
    double volume, feedStart, feedEnd;
    unsigned line = 0, mode = 1;
};

struct CrusherMaterial {
    std::string_view name; // Backing text must remain valid until copied by the callback.
    MaterialId id;
    double volume;
};

enum class CrusherSession { NotReady, SinglePlayer, Multiplayer };
enum class CrusherRockOutcome { Candidate = 0, Consumed = 1, BreakAttempted = 2 };

struct CrusherRock {
    BodyId body;
    CrusherMaterial material;
    CrusherRockOutcome outcome;
};

struct CrusherBeltResult {
    double accepted;
    double secondary; // Second return value of crusher_rocks.belt; Titan ignores it.
    unsigned waiting;
    double poured;
    unsigned attempts = 0, rejected = 0;
};

struct CrusherBackend {
    CrusherSession (*session)(void* L) noexcept;
    // Allocate a unique ID on previous == 0; otherwise update that same ID's position.
    std::optional<CrusherId> (*name)(CrusherVec3 position, CrusherId previous) noexcept;
    bool (*open)(CrusherId id) noexcept;
    std::optional<MaterialId> (*material)(std::string_view name) noexcept;
    std::optional<CrusherRock> (*ask)(CrusherId id, const CrusherAsk& request) noexcept;
    std::optional<CrusherMaterial> (*grains)(CrusherId id, const CrusherGrains& request) noexcept;
    std::optional<CrusherBeltResult> (*belt)(CrusherId id, const CrusherBelt& request) noexcept;
};

// Configure once before VM setup. The backend and any reason text must outlive the VMs.
// The backend owns site lifetime and must revalidate live bodies and current session before world writes.
void installCrusherBackend(const CrusherBackend* backend, const char* unavailableReason = nullptr);
enum class CrusherKind { Titan, Tracked, TrackedRender, Gmm, GmmRender, TitanV7 };
constexpr bool isTitan(CrusherKind kind) { return kind == CrusherKind::Titan || kind == CrusherKind::TitanV7; }
constexpr bool isRender(CrusherKind kind) { return kind == CrusherKind::TrackedRender || kind == CrusherKind::GmmRender; }
constexpr bool isGmm(CrusherKind kind) { return kind == CrusherKind::Gmm || kind == CrusherKind::GmmRender; }
bool isGmmCrusherVm(void* L) noexcept;

// Call on a freshly prepared VM before the library tables are frozen. Paired crusher
// children use the same live machine pointer and are retired before it can be reused.
void registerCrusher(void* L, CrusherKind kind = CrusherKind::Titan, void* machine = nullptr);
// Run on the child's owning thread, outside any callback of that child.
void forgetCrusherBindings(void* L) noexcept;

} // namespace titan
