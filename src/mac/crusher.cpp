#include "crusher.h"

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <limits>

#include "../../sdk/modloader.h"

namespace titan {
extern MLLuau lua;

namespace {
constexpr int nilType = 0, numberType = 3, stringType = 5;
constexpr int machineState = ML_LUA_GLOBALSINDEX - 1; // First Luau closure upvalue.
const CrusherBackend* backend = nullptr;
const char* unavailableReason = nullptr;

template<std::size_t N>
bool readNumbers(void* L, double (&args)[N]) {
    // Match Lua's one-based argument positions.
    if (lua.gettop(L) != static_cast<int>(N - 1)) return false;
    for (int i = 1; i < static_cast<int>(N); ++i) {
        if (lua.type(L, i) != numberType) return false;
        args[i] = lua.checknumber(L, i);
        if (!std::isfinite(args[i])) return false;
    }
    return true;
}

std::optional<std::string_view> readString(void* L) {
    if (lua.gettop(L) != 1 || lua.type(L, 1) != stringType) return std::nullopt;
    std::size_t size;
    const char* text = lua.checklstring(L, 1, &size);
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

CrusherId vmId(void* L, const char* key) {
    const int top = lua.gettop(L);
    lua.getfield(L, machineState, key);
    const auto id = lua.type(L, -1) == numberType ? static_cast<CrusherId>(lua.checknumber(L, -1)) : 0;
    lua.settop(L, top);
    return id;
}

void setVmId(void* L, const char* key, CrusherId id) {
    lua.pushnumber(L, id);
    lua.setfield(L, machineState, key);
}

bool singlePlayer(void* L) {
    if (backend->session(L) == CrusherSession::SinglePlayer) return true;
    setVmId(L, "refreshed", 0);
    return false;
}

CrusherId checkedSlot(void* L, double arg) {
    const CrusherId slot = vmId(L, "slot");
    return slot != 0 && arg == slot && singlePlayer(L) && vmId(L, "refreshed") == slot ? slot : 0;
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
    // Titan starts each step with session(), even when it will skip name().
    setVmId(L, "refreshed", 0);
    switch (backend->session(L)) {
    case CrusherSession::SinglePlayer: lua.pushnumber(L, 0); return 1;
    case CrusherSession::Multiplayer: lua.pushnumber(L, 1); return 1;
    case CrusherSession::NotReady: return 0;
    }
    return 0;
}

int name(void* L) {
    setVmId(L, "refreshed", 0);
    double args[5];
    if (!readNumbers(L, args) || !singlePlayer(L)) return 0;
    const CrusherId previous = vmId(L, "uid");
    if (args[4] != 0 && args[4] != previous) return 0;
    const auto id = backend->name(vec(args, 1), previous);
    if (!id || *id == 0 || (previous != 0 && *id != previous)) return 0;
    setVmId(L, "uid", *id);
    setVmId(L, "refreshed", *id);
    lua.pushnumber(L, *id);
    return 1;
}

int open(void* L) {
    const auto text = readString(L);
    if (!text) return 0;
    const CrusherId id = vmId(L, "uid");
    constexpr std::string_view prefix = "titan_xr_";
    if (id == 0 || !text->starts_with(prefix)) return 0;
    char number[std::numeric_limits<CrusherId>::digits10 + 1];
    const auto end = std::to_chars(number, number + sizeof(number), id).ptr;
    if (text->substr(prefix.size()) != std::string_view(number, end - number) ||
        !singlePlayer(L) || vmId(L, "refreshed") != id) return 0;
    if (vmId(L, "slot") == 0) {
        if (!backend->open(id)) return 0;
        setVmId(L, "slot", id);
    }
    lua.pushnumber(L, id);
    return 1;
}

int material(void* L) {
    const auto text = readString(L);
    if (!text || (*text != "gravel" && *text != "quartz_gravel") || !singlePlayer(L)) return 0;
    const auto id = backend->material(*text);
    if (!id) return 0;
    lua.pushnumber(L, *id);
    return 1;
}

int ask(void* L) {
    double a[20];
    if (!readNumbers(L, a) || (a[17] != -1 && !isId(a[17])) || a[18] <= 0 || a[19] != -1) return 0;
    const CrusherAsk request{hopper(a), a[17] == -1 ? std::nullopt : std::optional{static_cast<BodyId>(a[17])}, a[18]};
    const CrusherId slot = checkedSlot(L, a[1]);
    if (!slot || !validBounds(request.hopper.bounds)) return 0;
    const auto rock = backend->ask(slot, request);
    if (!rock) return 0;
    lua.pushnumber(L, rock->body);
    pushMaterial(L, rock->material);
    lua.pushnumber(L, static_cast<int>(rock->outcome));
    return 5;
}

int grains(void* L) {
    double a[25];
    if (!readNumbers(L, a) || !isId(a[23]) || a[23] < 1 || a[23] > 8 ||
        a[18] >= a[20] || a[19] >= a[21] || a[22] >= a[17]) return 0;
    const CrusherGrains request{hopper(a), a[17], a[18], a[19], a[20], a[21], a[22], a[24],
                                static_cast<unsigned>(a[23])};
    const CrusherId slot = checkedSlot(L, a[1]);
    if (!slot || !validBounds(request.throat.bounds)) return 0;
    const auto sample = backend->grains(slot, request);
    if (!sample) return 0;
    pushMaterial(L, *sample, true);
    return 3;
}

int belt(void* L) {
    double a[23];
    if (!readNumbers(L, a) || a[2] != 0 || a[12] <= 0 || a[13] < 0 || a[14] < 0 || a[15] != 1 ||
        (a[16] != -1 && !isId(a[16])) || a[17] < 0 || a[17] > 1 || (a[16] == -1 && a[17] != 0) ||
        a[18] < 0 || a[19] < a[18]) return 0;
    const CrusherBelt request{vec(a, 3), vec(a, 6), vec(a, 9), vec(a, 20), a[12], a[13], a[14],
                              a[16] == -1 ? std::nullopt : std::optional{static_cast<MaterialId>(a[16])},
                              a[17], a[18], a[19]};
    const CrusherId slot = checkedSlot(L, a[1]);
    if (!slot) return 0;
    const auto result = backend->belt(slot, request);
    if (!result) return 0;
    lua.pushnumber(L, result->accepted);
    lua.pushnumber(L, result->secondary);
    lua.pushnumber(L, result->waiting);
    lua.pushnumber(L, result->poured);
    return 4;
}
} // namespace

void installCrusherBackend(const CrusherBackend* implementation, const char* reason) {
    backend = implementation;
    unavailableReason = reason;
}

void registerCrusher(void* L) {
    if (!backend) {
        std::fprintf(stderr, "Titan: crusher unavailable: %s\n", unavailableReason ? unavailableReason : "no backend installed");
        return;
    }
    if (!backend->session || !backend->name || !backend->open || !backend->material ||
        !backend->ask || !backend->grains || !backend->belt) {
        std::fprintf(stderr, "Titan: crusher unavailable: backend is missing required operations\n");
        return;
    }

    const int top = lua.gettop(L);
    lua.getfield(L, ML_LUA_GLOBALSINDEX, "crusher_rocks");
    const bool existing = lua.type(L, -1) != nilType;
    lua.settop(L, top);
    if (existing) return;

    lua.createtable(L, 0, 3);
    lua.createtable(L, 0, 7);
    const struct { const char* key; int (*callback)(void*); } functions[] = {
        {"session", session}, {"name", name}, {"open", open}, {"material", material},
        {"ask", ask}, {"grains", grains}, {"belt", belt},
    };
    for (const auto& fn : functions) {
        lua.pushvalue(L, top + 1);
        lua.pushcclosurek(L, fn.callback, fn.key, 1, nullptr);
        lua.setfield(L, -2, fn.key);
    }
    lua.setfield(L, ML_LUA_GLOBALSINDEX, "crusher_rocks");
    lua.settop(L, top);
}

} // namespace titan
