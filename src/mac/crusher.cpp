#include "crusher.h"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <variant>

#include "../../sdk/modloader.h"

namespace titan {
extern MLLuau lua;

namespace {
constexpr int nilType = 0, booleanType = 1, numberType = 3, stringType = 5;
constexpr double secondLane = 4294967296.0;
// shortcut: stock queue snapshots fit in 64 KiB; revisit if scripts can hold larger queues.
constexpr std::size_t maxStash = 64 * 1024;
const CrusherBackend* backend = nullptr;
const char* unavailableReason = nullptr;

using StoreValue = std::variant<std::monostate, bool, double>;

struct CrusherScratch {
    bool singlePlayer = false;
    std::string stash;
    StoreValue state;
    StoreValue left;
};

struct Binding {
    CrusherKind kind;
    void* machine;
    CrusherId slotId;
    std::shared_ptr<CrusherScratch> scratch;
    CrusherId backendId = 0;
    std::optional<MaterialId> gmmGravel = {};
    unsigned opened = 0;
    bool refreshed = false;
    CrusherVec3 position{};

    CrusherId uid() const { return scratch || backendId ? slotId : 0; }
    bool render() const { return isRender(kind); }
};

std::mutex bindingsMutex;
std::unordered_map<void*, Binding> bindings;
// All profiles share the Lua slot namespace, independently of backend identities.
std::uint64_t nextSlotId = 1;

Binding* binding(void* L) {
    const std::lock_guard lock(bindingsMutex);
    const auto found = bindings.find(L);
    // The game serializes callbacks, registration and teardown for the same child VM.
    // Other children can run concurrently; their insertions don't invalidate this entry.
    return found == bindings.end() ? nullptr : &found->second;
}

bool attachBinding(void* L, CrusherKind kind, void* machine) {
    const std::lock_guard lock(bindingsMutex);
    try {
        std::shared_ptr<CrusherScratch> scratch;
        CrusherId slotId = 0;
        if (!isTitan(kind)) {
            if (machine) {
                for (const auto& entry : bindings) {
                    const auto& other = entry.second;
                    if (other.machine != machine || !other.scratch || isGmm(other.kind) != isGmm(kind)) continue;
                    if (other.kind == kind) return false;
                    scratch = other.scratch;
                    slotId = other.slotId;
                }
            }
            if (!scratch) scratch = std::make_shared<CrusherScratch>();
        }
        if (!slotId) {
            if (nextSlotId > std::numeric_limits<CrusherId>::max()) return false;
            slotId = static_cast<CrusherId>(nextSlotId++);
        }
        return bindings.try_emplace(L, Binding{kind, machine, slotId, scratch}).second;
    } catch (const std::bad_alloc&) {
        return false;
    }
}

template<std::size_t N>
bool readNumbers(void* L, double (&args)[N], int count = static_cast<int>(N - 1)) {
    // Match Lua's one-based argument positions.
    if (count < 0 || static_cast<std::size_t>(count) >= N || lua.gettop(L) != count) return false;
    for (int i = 1; i <= count; ++i) {
        if (lua.type(L, i) != numberType) return false;
        args[i] = lua.checknumber(L, i);
        if (!std::isfinite(args[i])) return false;
    }
    return true;
}

std::optional<std::string_view> readString(void* L, int index) {
    if (lua.type(L, index) != stringType) return std::nullopt;
    std::size_t size;
    const char* text = lua.checklstring(L, index, &size);
    return std::string_view(text, size);
}

bool isId(double value) {
    return value >= 0 && value <= std::numeric_limits<std::uint32_t>::max() && std::trunc(value) == value;
}

CrusherVec3 vec(const double* args, int i) {
    return {args[i], args[i + 1], args[i + 2]};
}

CrusherHopper hopper(const double* args) {
    return {vec(args, 2), vec(args, 5), vec(args, 8), {vec(args, 11), vec(args, 14)}};
}

bool validBounds(const CrusherBox& box) {
    return box.min.x < box.max.x && box.min.y < box.max.y && box.min.z < box.max.z;
}

CrusherSession sessionFor(void* L, Binding& vm) {
    if (vm.render()) {
        const std::lock_guard lock(bindingsMutex);
        // Render has no live simulation context and must never enter the script's multiplayer branches.
        return vm.scratch->singlePlayer ? CrusherSession::SinglePlayer : CrusherSession::NotReady;
    }

    const auto state = backend->session(L);
    if (state != CrusherSession::SinglePlayer) {
        vm.refreshed = false;
        if (vm.scratch) {
            const std::lock_guard lock(bindingsMutex);
            vm.scratch->singlePlayer = false;
            return CrusherSession::NotReady;
        }
    }
    return state;
}

bool refreshName(Binding& vm) {
    const auto id = backend->name(vm.position, vm.backendId);
    vm.refreshed = id && *id && (!vm.backendId || *id == vm.backendId);
    if (vm.refreshed) vm.backendId = *id;
    return vm.refreshed;
}

bool checkedSlot(const Binding& vm, double arg, unsigned lane = 0) {
    return (vm.opened & (1u << lane)) && arg == vm.uid() + lane * secondLane;
}

bool worldSlot(void* L, Binding& vm, double arg, unsigned lane = 0) {
    return !vm.render() && checkedSlot(vm, arg, lane) &&
        sessionFor(L, vm) == CrusherSession::SinglePlayer && vm.refreshed;
}

std::optional<std::string_view> afterUid(std::string_view text, std::string_view prefix, CrusherId uid) {
    if (!uid || !text.starts_with(prefix)) return {};
    text.remove_prefix(prefix.size());
    char number[std::numeric_limits<CrusherId>::digits10 + 1];
    const auto end = std::to_chars(number, number + sizeof(number), uid).ptr;
    const std::string_view digits(number, end - number);
    if (!text.starts_with(digits)) return {};
    return text.substr(digits.size());
}

void pushMaterial(void* L, const CrusherMaterial& material, bool preserveUnnamed = false) {
    if (!material.name.empty()) lua.pushlstring(L, material.name.data(), material.name.size());
    else if (preserveUnnamed) lua.pushlstring(L, "", 0);
    else lua.pushnil(L);
    lua.pushnumber(L, material.id);
    lua.pushnumber(L, material.volume);
}

int session(void* L) {
    if (lua.gettop(L) != 0) return 0;
    auto* vm = binding(L);
    if (!vm) return 0;
    if (vm->render()) {
        // The render script polls sound only for a non-nil status. Always keep it on its local branch.
        lua.pushnumber(L, 0);
        return 1;
    }
    // Titan V7 polls twice before name(); neither poll starts backend work.
    vm->refreshed = false;
    auto state = sessionFor(L, *vm);
    if (state == CrusherSession::SinglePlayer && vm->scratch && vm->opened) {
        // Tracked and GMM keep their Lua slots after open; a failed refresh must stop them in whose().
        bool ready = refreshName(*vm);
        if (ready && vm->kind == CrusherKind::Gmm) {
            // GMM keeps its first gravel ID for the life of the script.
            ready = sessionFor(L, *vm) == CrusherSession::SinglePlayer && vm->gmmGravel &&
                backend->material("gravel") == vm->gmmGravel;
            vm->refreshed = ready;
        }
        const std::lock_guard lock(bindingsMutex);
        vm->scratch->singlePlayer = ready;
        if (!ready) state = CrusherSession::NotReady;
    }
    switch (state) {
    case CrusherSession::SinglePlayer: lua.pushnumber(L, 0); return 1;
    case CrusherSession::Multiplayer:
        // Titan V7 takes the multiplayer switch only if a numeric peer is supplied.
        lua.pushnumber(L, 1);
        return 1;
    case CrusherSession::NotReady: return 0;
    }
    return 0;
}

int name(void* L) {
    auto* vm = binding(L);
    if (!vm) return 0;
    double args[5];
    if (!readNumbers(L, args) || (args[4] != 0 && args[4] != vm->uid())) {
        vm->refreshed = false;
        if (vm->scratch && !vm->render()) {
            const std::lock_guard lock(bindingsMutex);
            vm->scratch->singlePlayer = false;
        }
        return 0;
    }
    if (!vm->render()) {
        vm->position = vec(args, 1);
        // An opened step with scratch already refreshed in session(); cache the position for next tick.
        if (!vm->scratch || !vm->opened) {
            vm->refreshed = false;
            if (sessionFor(L, *vm) == CrusherSession::SinglePlayer) refreshName(*vm);
        }
    }
    if (!vm->scratch && !vm->refreshed) return 0;
    lua.pushnumber(L, vm->uid());
    return 1;
}

int open(void* L) {
    if (lua.gettop(L) != 1) return 0;
    const auto text = readString(L, 1);
    auto* vm = binding(L);
    if (!text || !vm) return 0;
    const auto suffix = afterUid(*text, vm->scratch ? "crusher_" : "titan_xr_", vm->uid());
    if (!suffix || (!suffix->empty() && (!vm->scratch || *suffix != "+")) ||
        sessionFor(L, *vm) != CrusherSession::SinglePlayer) return 0;
    if (!vm->render()) {
        if (!vm->refreshed) return 0;
        if (!vm->opened) {
            std::optional<MaterialId> gravel;
            if (vm->kind == CrusherKind::Gmm) {
                gravel = backend->material("gravel");
                // The lookup consumed the backend call context; open needs its own session check.
                if (!gravel || sessionFor(L, *vm) != CrusherSession::SinglePlayer) return 0;
            }
            if (!backend->open(vm->backendId)) return 0;
            vm->gmmGravel = gravel;
        }
    }
    const unsigned lane = suffix->empty() ? 0 : 1;
    vm->opened |= 1u << lane;
    if (vm->scratch && !vm->render()) {
        const std::lock_guard lock(bindingsMutex);
        vm->scratch->singlePlayer = true;
    }
    lua.pushnumber(L, vm->uid() + lane * secondLane);
    return 1;
}

int material(void* L) {
    if (lua.gettop(L) != 1) return 0;
    const auto text = readString(L, 1);
    auto* vm = binding(L);
    if (!text || !vm || vm->render()) return 0;
    const bool sluicifer = isGmm(vm->kind) &&
        (*text == "gold_paydirt" || *text == "gold_concentrate" || *text == "fine_tailings" ||
         *text == "coarse_tailings" || *text == "oversize_rock" || *text == "gold");
    if ((*text != "gravel" && *text != "quartz_gravel" && !(vm->scratch && *text == "dirt") && !sluicifer) ||
        (vm->scratch && !vm->refreshed) ||
        sessionFor(L, *vm) != CrusherSession::SinglePlayer) return 0;
    const auto id = vm->kind == CrusherKind::Gmm && *text == "gravel" ? vm->gmmGravel : backend->material(*text);
    if (!id) return 0;
    lua.pushnumber(L, *id);
    return 1;
}

int ask(void* L) {
    double a[20];
    if (!readNumbers(L, a) || (a[17] != -1 && !isId(a[17])) || a[18] <= 0) return 0;
    auto* vm = binding(L);
    if (!vm || (a[19] != -1 && (!vm->scratch || !isId(a[19])))) return 0;
    const unsigned lane = vm->scratch && a[1] > secondLane ? 1 : 0;
    const CrusherAsk request{hopper(a), a[17] == -1 ? std::nullopt : std::optional{static_cast<BodyId>(a[17])},
                             a[18], lane, a[19] == -1 ? std::nullopt : std::optional{static_cast<BodyId>(a[19])}};
    if (!validBounds(request.hopper.bounds) || !worldSlot(L, *vm, a[1], lane)) return 0;
    const auto rock = backend->ask(vm->backendId, request);
    if (!rock) return 0;
    lua.pushnumber(L, rock->body);
    pushMaterial(L, rock->material);
    lua.pushnumber(L, static_cast<int>(rock->outcome));
    return 5;
}

int grains(void* L) {
    auto* vm = binding(L);
    if (!vm || vm->render()) return 0;
    const bool gmm = isGmm(vm->kind);
    double a[25];
    if (!readNumbers(L, a, gmm ? 23 : 24) || !isId(a[23]) || a[23] < 1 || a[23] > 64 ||
        a[18] >= a[20] || a[19] >= a[21] || a[22] >= a[17]) return 0;
    const auto throat = hopper(a);
    const CrusherGrains request{throat, a[17], a[18], a[19], a[20], a[21], a[22],
                                gmm ? throat.bounds.min.z : a[24],
                                static_cast<unsigned>(a[23])};
    if (!validBounds(request.throat.bounds) || !worldSlot(L, *vm, a[1])) return 0;
    const auto sample = backend->grains(vm->backendId, request);
    if (!sample) return 0;
    pushMaterial(L, *sample, true);
    return 3;
}

int belt(void* L) {
    double a[23];
    if (!readNumbers(L, a) || a[12] <= 0 || a[13] < 0 || a[14] < 0 ||
        (a[16] != -1 && !isId(a[16])) || a[17] < 0 || a[17] > 1 || (a[16] == -1 && a[17] != 0) ||
        a[18] < 0 || a[19] < a[18]) return 0;
    auto* vm = binding(L);
    if (!vm) return 0;
    const bool main = a[2] == 0 && a[15] == 1;
    const bool side = a[2] == 1 && (a[15] == 1 || a[15] == 2);
    const bool feed = a[2] == 2 && a[15] == 0;
    if ((!main && !(vm->scratch && (side || feed))) || !worldSlot(L, *vm, a[1])) return 0;
    const CrusherBelt request{vec(a, 3), vec(a, 6), vec(a, 9), vec(a, 20), a[12], a[13], a[14],
                              a[16] == -1 ? std::nullopt : std::optional{static_cast<MaterialId>(a[16])},
                              a[17], a[18], a[19], static_cast<unsigned>(a[2]), static_cast<unsigned>(a[15])};
    const auto result = backend->belt(vm->backendId, request);
    if (!result) return 0;
    lua.pushnumber(L, result->accepted);
    lua.pushnumber(L, result->secondary);
    lua.pushnumber(L, result->waiting);
    lua.pushnumber(L, result->poured);
    return 4;
}

int stash(void* L) {
    const int top = lua.gettop(L);
    if ((top != 1 && top != 2) || lua.type(L, 1) != numberType) return 0;
    auto* vm = binding(L);
    if (!vm || !vm->scratch || !checkedSlot(*vm, lua.checknumber(L, 1))) return 0;
    if (top == 2) {
        if (vm->render()) return 0;
        const auto note = readString(L, 2);
        if (!note || note->size() > maxStash || !vm->refreshed ||
            sessionFor(L, *vm) != CrusherSession::SinglePlayer) return 0;
        const std::lock_guard lock(bindingsMutex);
        try {
            vm->scratch->stash.assign(*note);
        } catch (const std::bad_alloc&) {
            // Keep the last complete snapshot if the new one cannot be stored.
        }
        return 0;
    }
    if (!vm->render() && sessionFor(L, *vm) != CrusherSession::SinglePlayer) return 0;
    // Luau can longjmp on allocation: copy under the lock, then push with the lock released.
    char note[maxStash];
    std::size_t size;
    {
        const std::lock_guard lock(bindingsMutex);
        // A cached render slot treats nil ~= "" as busy even when processing has stopped.
        size = !vm->render() || vm->scratch->singlePlayer ? vm->scratch->stash.size() : 0;
        std::memcpy(note, vm->scratch->stash.data(), size);
    }
    lua.pushlstring(L, note, size);
    return 1;
}

std::optional<bool> storeKey(void* L, const Binding& vm) {
    const auto space = readString(L, 1);
    const auto key = readString(L, 2);
    if (!space || *space != "tracked_crusher" || !key) return {};
    const auto suffix = afterUid(*key, "crusher_", vm.uid());
    if (!suffix || (!suffix->empty() && *suffix != "/left")) return {};
    return !suffix->empty();
}

int storeGet(void* L) {
    if (lua.gettop(L) != 2) return 0;
    auto* vm = binding(L);
    if (!vm || !vm->scratch) return 0;
    const auto left = storeKey(L, *vm);
    if (!left || (!vm->render() && sessionFor(L, *vm) != CrusherSession::SinglePlayer)) return 0;
    StoreValue value;
    {
        const std::lock_guard lock(bindingsMutex);
        if (!vm->render() || vm->scratch->singlePlayer) value = *left ? vm->scratch->left : vm->scratch->state;
    }
    if (const auto* number = std::get_if<double>(&value)) lua.pushnumber(L, *number);
    else if (const auto* flag = std::get_if<bool>(&value)) lua.pushboolean(L, *flag);
    else lua.pushnil(L);
    return 1;
}

int storeSet(void* L) {
    if (lua.gettop(L) != 3) return 0;
    auto* vm = binding(L);
    if (!vm || !vm->scratch) return 0;
    const auto left = storeKey(L, *vm);
    if (!left) return 0;
    const int type = lua.type(L, 3);
    // The stock render script clears only the obsolete multiplayer handoff flag.
    if (vm->render() && (!*left || type != nilType)) return 0;
    StoreValue value;
    if (type == booleanType) value = lua.toboolean(L, 3) != 0;
    else if (type == numberType && !*left) {
        const double bites = lua.checknumber(L, 3);
        if (!std::isfinite(bites) || bites < 0 || std::trunc(bites) != bites) return 0;
        value = bites;
    } else if (type != nilType) return 0;
    if (sessionFor(L, *vm) != CrusherSession::SinglePlayer) return 0;
    const std::lock_guard lock(bindingsMutex);
    (*left ? vm->scratch->left : vm->scratch->state) = value;
    return 0;
}

void setFunction(void* L, const char* key, int (*callback)(void*)) {
    lua.pushcclosurek(L, callback, key, 0, nullptr);
    lua.setfield(L, -2, key);
}
} // namespace

bool isGmmCrusherVm(void* L) noexcept {
    const auto* vm = binding(L);
    return vm && isGmm(vm->kind);
}

void installCrusherBackend(const CrusherBackend* implementation, const char* reason) {
    backend = implementation;
    unavailableReason = reason;
}

void forgetCrusherBindings(void* L) noexcept {
    const std::lock_guard lock(bindingsMutex);
    const auto found = bindings.find(L);
    if (found == bindings.end()) return;
    auto& vm = found->second;
    if (vm.scratch && !vm.render()) {
        auto& scratch = *vm.scratch;
        scratch.singlePlayer = false;
        // Only a surviving render child of this machine can keep the queue snapshot alive.
        scratch.state = {};
        scratch.left = {};
    }
    bindings.erase(found);
}

void registerCrusher(void* L, CrusherKind kind, void* machine) {
    if (!backend) {
        std::fprintf(stderr, "Titan: crusher unavailable: %s\n", unavailableReason ? unavailableReason : "no backend installed");
        return;
    }
    if (!backend->session || !backend->name || !backend->open || !backend->material ||
        !backend->ask || !backend->grains || !backend->belt) {
        std::fprintf(stderr, "Titan: crusher unavailable: backend is missing required operations\n");
        return;
    }

    const bool hasStore = !isTitan(kind);
    if (hasStore && (!lua.pushboolean || !lua.toboolean)) return;
    const int top = lua.gettop(L);
    lua.getfield(L, ML_LUA_GLOBALSINDEX, "crusher_rocks");
    if (hasStore) lua.getfield(L, ML_LUA_GLOBALSINDEX, "store");
    const bool existing = lua.type(L, top + 1) != nilType || (hasStore && lua.type(L, top + 2) != nilType);
    lua.settop(L, top);
    if (existing || !attachBinding(L, kind, machine)) return;

    lua.createtable(L, 0, hasStore ? 8 : 7);
    setFunction(L, "session", session);
    setFunction(L, "name", name);
    setFunction(L, "open", open);
    setFunction(L, "material", material);
    setFunction(L, "ask", ask);
    setFunction(L, "grains", grains);
    setFunction(L, "belt", belt);
    if (hasStore) {
        setFunction(L, "stash", stash);
        lua.createtable(L, 0, 2);
        setFunction(L, "get", storeGet);
        setFunction(L, "set", storeSet);
        lua.setfield(L, ML_LUA_GLOBALSINDEX, "store");
    }
    lua.setfield(L, ML_LUA_GLOBALSINDEX, "crusher_rocks");
}

} // namespace titan
