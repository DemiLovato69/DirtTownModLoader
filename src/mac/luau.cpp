#include "luau.h"
#include "backend.h"
#include "settings.h"
#include "tuning.h"

#include <CommonCrypto/CommonDigest.h>
#include <mach-o/loader.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace titan {

MLLuau lua{};

namespace {

const uint8_t* gameBase = nullptr;
constexpr int nilType = 0, boolType = 1, numberType = 3, stringType = 5, tableType = 6, functionType = 7;
constexpr int globals = ML_LUA_GLOBALSINDEX;

struct ScriptIdentity {
    std::string_view mod, machine, file;
    std::size_t bytecodeSize;
    uint8_t sha256[CC_SHA256_DIGEST_LENGTH];
};

// Workshop controllers compiled with Luau 0.749 default options.
constexpr std::string_view gmmId = "gmm_mega_rock_crusher_6x";
constexpr ScriptIdentity scripts[] = {
    {"titan_xr", "titan_xr_crusher", "xr_step.luau", 8350,
     {0x09, 0xa6, 0x64, 0xa4, 0x86, 0x91, 0x71, 0x7c, 0x51, 0xf7, 0x9a, 0x9f, 0x8c, 0x8c, 0x52, 0xf5,
      0x2b, 0x06, 0xbd, 0x96, 0x5b, 0xd1, 0x39, 0xb9, 0xf0, 0xd8, 0xe0, 0x5e, 0x54, 0x7d, 0x3f, 0x9a}},
    {"tracked_crusher_mod", "tracked_crusher", "step.luau", 16680,
     {0x1d, 0x71, 0x98, 0x13, 0x8d, 0x4c, 0x40, 0x7b, 0xa6, 0x32, 0xa9, 0x88, 0x38, 0xcf, 0xc2, 0x6b,
      0x7e, 0xe1, 0x39, 0x43, 0x90, 0x80, 0xf5, 0xe8, 0x13, 0x0d, 0xd3, 0xc5, 0x8d, 0x5b, 0x63, 0x24}},
    {"tracked_crusher_mod", "tracked_crusher", "render.luau", 21181,
     {0xf8, 0xb1, 0xa3, 0xa9, 0x90, 0x02, 0xf2, 0xfa, 0x59, 0xff, 0x6d, 0x34, 0x65, 0xe7, 0xb5, 0x9e,
      0x77, 0x36, 0x72, 0x6c, 0x3d, 0xa4, 0x39, 0xd8, 0xd3, 0x29, 0xe4, 0x2a, 0xe8, 0xcd, 0x35, 0x5e}},
    {gmmId, gmmId, "step.luau", 17380,
     {0x23, 0x79, 0xe2, 0xec, 0x35, 0x2d, 0x64, 0x11, 0x46, 0xc1, 0x68, 0x20, 0xdc, 0x0e, 0x6b, 0xd5,
      0x17, 0x5d, 0x00, 0xf0, 0xe2, 0xcf, 0xb0, 0x9a, 0x2a, 0x63, 0x67, 0xc1, 0x84, 0x60, 0xf0, 0x34}},
    {gmmId, gmmId, "render.luau", 21359,
     {0xf2, 0x7a, 0x3f, 0x59, 0x7d, 0xcf, 0x92, 0xe3, 0x89, 0x0b, 0x9c, 0xeb, 0x04, 0x15, 0x7a, 0x0f,
      0xab, 0x62, 0x2c, 0x66, 0xb9, 0x28, 0xfb, 0xd8, 0xcc, 0x6e, 0xf9, 0xc2, 0x24, 0x19, 0x6e, 0x9f}},
    {"titan_xr", "titan_xr_crusher", "xr_step.luau", 9684,
     {0x7d, 0x33, 0x34, 0x84, 0xaa, 0x1a, 0x1c, 0x2a, 0xa3, 0xa2, 0xb8, 0xfc, 0x0f, 0xca, 0xe8, 0xb5,
      0x58, 0x45, 0x11, 0x6c, 0xa8, 0x6d, 0x99, 0x20, 0x22, 0x53, 0xf9, 0x60, 0xeb, 0x34, 0x9b, 0x59}},
};

constexpr auto scriptIndex(CrusherKind kind) { return static_cast<std::size_t>(kind); }
constexpr const ScriptIdentity& scriptFor(CrusherKind kind) { return scripts[scriptIndex(kind)]; }
static_assert(scriptIndex(CrusherKind::Titan) == 0 && scriptIndex(CrusherKind::Tracked) == 1 &&
              scriptIndex(CrusherKind::TrackedRender) == 2 && scriptIndex(CrusherKind::Gmm) == 3 &&
              scriptIndex(CrusherKind::GmmRender) == 4 && scriptIndex(CrusherKind::TitanV7) == 5);
static_assert(scriptFor(CrusherKind::Titan).mod == scriptFor(CrusherKind::TitanV7).mod &&
              scriptFor(CrusherKind::Titan).machine == scriptFor(CrusherKind::TitanV7).machine &&
              scriptFor(CrusherKind::Titan).file == scriptFor(CrusherKind::TitanV7).file);
uint8_t registrationKeys[std::size(scripts)], storeKey;
std::atomic_flag warnedIdentity[std::size(scripts)]{};

void refuseIdentity(CrusherKind kind, const char* reason) noexcept {
    const auto index = scriptIndex(kind);
    const auto& script = scripts[index];
    if (!warnedIdentity[index].test_and_set(std::memory_order_relaxed))
        std::fprintf(stderr, "Titan: %s/%s: %s; registration disabled\n", script.machine.data(), script.file.data(), reason);
}

bool supportedImage(const uint8_t* base) {
    const auto* header = reinterpret_cast<const mach_header_64*>(base);
    if (!header || header->magic != MH_MAGIC_64 || header->cputype != CPU_TYPE_ARM64 ||
        header->cpusubtype != CPU_SUBTYPE_ARM64_ALL || header->filetype != MH_EXECUTE) return false;

    constexpr uint8_t uuid[] = {
        0xd2, 0xc6, 0x61, 0x19, 0x98, 0x35, 0x38, 0x51,
        0x8e, 0xde, 0x4b, 0xca, 0x93, 0x54, 0xc1, 0xc6
    };
    const auto* command = reinterpret_cast<const uint8_t*>(header + 1);
    std::size_t remaining = header->sizeofcmds;
    for (uint32_t i = 0; i < header->ncmds && remaining >= sizeof(load_command); ++i) {
        const auto* load = reinterpret_cast<const load_command*>(command);
        if (load->cmdsize < sizeof(load_command) || load->cmdsize % 8 || load->cmdsize > remaining)
            return false;
        if (load->cmd == LC_UUID) {
            const auto* imageUuid = reinterpret_cast<const uuid_command*>(load);
            return load->cmdsize == sizeof(uuid_command) && std::memcmp(imageUuid->uuid, uuid, sizeof(uuid)) == 0;
        }
        command += load->cmdsize;
        remaining -= load->cmdsize;
    }
    return false;
}

template <typename Fn>
Fn at(std::size_t offset) {
    return reinterpret_cast<Fn>(reinterpret_cast<uintptr_t>(gameBase) + offset);
}

const uint8_t* readPointer(const uint8_t* object, std::size_t offset) noexcept {
    const uint8_t* value;
    std::memcpy(&value, object + offset, sizeof(value));
    return value;
}

const uint8_t* exactStringData(const uint8_t* field, std::size_t expectedSize) noexcept {
    // This image uses libc++'s alternate string layout (see the luau_load call at +0x2C7D98).
    if (!field) return nullptr;
    const uint8_t tag = field[0x17];
    if (!(tag & 0x80)) return tag < 0x17 && tag == expectedSize && !field[tag] ? field : nullptr;

    std::size_t size, capacity;
    std::memcpy(&size, field + 8, sizeof(size));
    std::memcpy(&capacity, field + 16, sizeof(capacity));
    constexpr std::size_t longFlag = std::size_t{1} << 63;
    if (size != expectedSize || size >= (capacity & ~longFlag)) return nullptr;
    const auto* data = readPointer(field, 0);
    return data && !data[size] ? data : nullptr;
}

bool matchesString(const uint8_t* field, std::string_view expected) noexcept {
    const auto* data = exactStringData(field, expected.size());
    return data && std::memcmp(data, expected.data(), expected.size()) == 0;
}

bool matchesBytecode(const uint8_t* bytecodeString, const ScriptIdentity& script) {
    const auto* data = exactStringData(bytecodeString, script.bytecodeSize);
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    return data && CC_SHA256(data, static_cast<CC_LONG>(script.bytecodeSize), digest) &&
           std::memcmp(digest, script.sha256, sizeof(digest)) == 0;
}

std::optional<CrusherKind> bytecodeKind(const uint8_t* bytecode, CrusherKind kind) {
    if (matchesBytecode(bytecode, scriptFor(kind))) return kind;
    if (kind == CrusherKind::Titan && matchesBytecode(bytecode, scriptFor(CrusherKind::TitanV7)))
        return CrusherKind::TitanV7;
    return std::nullopt;
}

struct CrusherScript {
    const uint8_t* context;
    void* thread;
    void* root;
};

CrusherScript scriptContext(const uint8_t* machine, CrusherKind kind) noexcept {
    const auto& script = scriptFor(kind);
    const bool render = isRender(kind);
    const auto* context = readPointer(machine, render ? 0x15A8 : 0x15A0);
    // Step (+0x2CAD48) and render (+0x2CB030) clear their borrowed frame and input/output pointers.
    if (!context || context[0x18] != 0 || context[0x13C] != 1 ||
        readPointer(context, 0) || readPointer(context, 8) || readPointer(context, 0x10)) return {};
    if (context[0xC0] != render) {
        refuseIdentity(kind, "game script role does not match the supported Workshop item");
        return {};
    }
    if (!matchesString(context + 0xC8, script.mod)) {
        refuseIdentity(kind, "game script mod ID does not match the supported Workshop item");
        return {};
    }
    if (!matchesString(context + 0xE0, script.file)) {
        refuseIdentity(kind, "game script filename does not match the supported Workshop item");
        return {};
    }

    const auto* thread = readPointer(context, 0x130);
    const auto* root = readPointer(context, 0x128);
    if (!thread || !root || thread == root) return {};
    const auto* global = readPointer(thread, 0x18);
    // lua_callbacks(L) is at global+0x668; its first fields are userdata and interrupt.
    if (!global || readPointer(root, 0x18) != global || readPointer(global, 0x668) != context ||
        readPointer(global, 0x670) != gameBase + 0x2C85E0) return {};
    return {context, const_cast<uint8_t*>(thread), const_cast<uint8_t*>(root)};
}

bool readonly(void* L, int index) {
    return at<int (*)(void*, int)>(0x10DC6D0)(L, index) != 0;
}

void freeze(void* L, int index) {
    at<void (*)(void*, int, int)>(0x10DC62C)(L, index, 1);
}

const void* identity(void* L, int index) {
    return at<const void* (*)(void*, int)>(0x10DB118)(L, index);
}

void pushKey(void* L, void* key) {
    at<void (*)(void*, void*, int)>(0x10DBC28)(L, key, 0);
}

bool sandboxThread(void* root, void* L) {
    if (!readonly(root, globals) || readonly(L, globals)) return false;
    const int top = lua.gettop(L);
    if (!at<int (*)(void*, int)>(0x10DC7AC)(L, globals)) return false; // lua_getmetatable
    lua.getfield(L, -1, "__index");
    const bool matches = readonly(L, -2) && identity(L, -1) == identity(root, globals);
    lua.settop(L, top);
    return matches;
}

using UserThread = void (*)(void*, void*);

uint8_t* callbacks(void* L) {
    return at<uint8_t* (*)(void*)>(0x10DFE40)(L); // lua_callbacks
}

void onThread(void* parent, void* child) {
    if (!parent) forgetCrusherVm(child);
}

bool ensureThreadCleanup(void* L) {
    auto* slot = callbacks(L) + 0x18; // lua_Callbacks::userthread
    UserThread current;
    std::memcpy(&current, slot, sizeof(current));
    if (current) return current == onThread;
    const UserThread cleanup = onThread;
    std::memcpy(slot, &cleanup, sizeof(cleanup));
    return true;
}

int globalType(void* L, const char* key) {
    const int top = lua.gettop(L);
    lua.getfield(L, globals, key);
    const int type = lua.type(L, -1);
    lua.settop(L, top);
    return type;
}

enum class Libraries { Vacant, Ours, Conflict };

bool hasLog(CrusherKind kind) {
    return kind == CrusherKind::Tracked || isGmm(kind);
}

bool matchesTable(void* L, int loader, int table, void* key) {
    if (lua.type(L, table) != tableType || !readonly(L, table)) return false;
    pushKey(L, key);
    lua.rawget(L, loader);
    return identity(L, -1) == identity(L, table);
}

Libraries libraries(void* L, CrusherKind kind) {
    const int top = lua.gettop(L);
    lua.getfield(L, globals, "loader");
    lua.getfield(L, globals, "crusher_rocks");
    const bool paired = !isTitan(kind);
    if (paired) lua.getfield(L, globals, "store");
    const int loader = top + 1, crusher = top + 2, store = top + 3;
    Libraries result = Libraries::Conflict;
    if (lua.type(L, loader) == nilType && lua.type(L, crusher) == nilType &&
        (!paired || lua.type(L, store) == nilType)) result = Libraries::Vacant;
    if (lua.type(L, loader) == tableType && readonly(L, loader) &&
        matchesTable(L, loader, crusher, &registrationKeys[scriptIndex(kind)]) &&
        (!paired || matchesTable(L, loader, store, &storeKey))) result = Libraries::Ours;
    lua.settop(L, top);
    return result;
}

using LuaCallback = int (*)(void*);
using LuaPcall = int (*)(void*, int, int, int);

bool registerLibraries(void* L, CrusherKind kind, void* machine) {
    if (libraries(L, kind) != Libraries::Vacant) return false;
    forgetCrusherVm(L);
    struct Registration {
        CrusherKind kind;
        void* machine;
        bool installed = false;
    } registration{kind, machine};
    const int top = lua.gettop(L);
    const auto cpcall = at<int (*)(void*, LuaCallback, void*)>(0x10DD508);
    const int status = cpcall(L, [](void* L) {
        auto& registration = *static_cast<Registration*>(const_cast<void*>(identity(L, 1)));
        const auto kind = registration.kind;
        const int loader = lua.gettop(L) + 1;
        lua.createtable(L, 0, 3);
        if (hasLog(kind)) {
            const char* name = isGmm(kind) ? "GMM 6X" : "Tracked Crusher";
            lua.pushlstring(L, name, std::strlen(name));
            lua.pushcclosurek(L, [](void* L) {
                std::fprintf(stderr, "%s: %.512s\n", lua.checklstring(L, globals - 1, nullptr),
                             lua.checklstring(L, 1, nullptr));
                return 0;
            }, "log", 1, nullptr);
            lua.setfield(L, loader, "log");
        }
        registerCrusher(L, kind, registration.machine);
        lua.getfield(L, globals, "crusher_rocks");
        if (lua.type(L, -1) != tableType) return 0;
        freeze(L, -1);
        const int crusher = lua.gettop(L);
        pushKey(L, &registrationKeys[scriptIndex(kind)]);
        lua.pushvalue(L, crusher);
        lua.rawset(L, loader);
        if (!isTitan(kind)) {
            lua.getfield(L, globals, "store");
            if (lua.type(L, -1) != tableType) return 0;
            freeze(L, -1);
            const int store = lua.gettop(L);
            pushKey(L, &storeKey);
            lua.pushvalue(L, store);
            lua.rawset(L, loader);
        }
        lua.settop(L, loader);
        freeze(L, loader);
        lua.setfield(L, globals, "loader");
        registration.installed = true;
        return 0;
    }, &registration);
    if (status != 0 || !registration.installed) {
        lua.settop(L, top);
        // The names were vacant; roll back if a binding failed after publishing a table.
        cpcall(L, [](void* L) {
            const auto& registration = *static_cast<const Registration*>(identity(L, 1));
            lua.pushnil(L);
            lua.setfield(L, globals, "loader");
            lua.pushnil(L);
            lua.setfield(L, globals, "crusher_rocks");
            if (!isTitan(registration.kind)) {
                lua.pushnil(L);
                lua.setfield(L, globals, "store");
            }
            return 0;
        }, &registration);
        lua.settop(L, top);
        forgetCrusherVm(L);
        return false;
    }
    return true;
}

bool registerScript(const CrusherScript& live, CrusherKind kind, void* machine) {
    void* L = live.thread;
    if (!L) return false;
    const auto existing = libraries(L, kind);
    // The frozen tables identify a previously verified child, including Titan v7.
    if (existing != Libraries::Vacant)
        return (existing == Libraries::Ours ||
                (kind == CrusherKind::Titan && libraries(L, CrusherKind::TitanV7) == Libraries::Ours)) &&
               ensureThreadCleanup(L);

    const auto verified = bytecodeKind(readPointer(live.context, 0xF8), kind);
    if (!verified) {
        refuseIdentity(kind, "game script bytecode does not match the supported Workshop item");
        return false;
    }
    kind = *verified;
    if (!sandboxThread(live.root, L) || !ensureThreadCleanup(L) || !registerLibraries(L, kind, machine)) return false;
    // Tuning defers initialization to the next stock callback, when machine APIs have a live frame.
    if (!isRender(kind) || (isGmm(kind) ? settings().gmmSpeed : settings().trackedSpeed) != 1)
        applyTuning(L, kind);
    const auto& script = scriptFor(kind);
    std::fprintf(stderr, "Titan: registered libraries for %s/%s (Workshop %s)\n",
                 script.mod.data(), script.file.data(), controllerPath(kind));
    return true;
}

bool verifyFunctions(void* L, const char* library, std::initializer_list<const char*> names) {
    const int top = lua.gettop(L);
    lua.getfield(L, globals, library);
    if (lua.type(L, -1) != tableType) return false;
    for (const char* key : names) {
        lua.getfield(L, -1, key);
        if (lua.type(L, -1) != functionType) return false;
        lua.settop(L, -2);
    }
    lua.settop(L, top);
    return true;
}

bool verifyRegistration(void* L, CrusherKind kind, void* machine) {
    const bool paired = !isTitan(kind);
    const char* reserved = paired ? "store" : "loader";
    const int top = lua.gettop(L);
    lua.pushboolean(L, 1);
    lua.setfield(L, globals, reserved);
    if (registerLibraries(L, kind, machine) || globalType(L, reserved) != boolType ||
        globalType(L, "crusher_rocks") != nilType) return false;
    lua.pushnil(L);
    lua.setfield(L, globals, reserved);
    if (!registerLibraries(L, kind, machine) || lua.gettop(L) != top || libraries(L, kind) != Libraries::Ours ||
        registerLibraries(L, kind, machine)) return false;

    if (!verifyFunctions(L, "crusher_rocks", {"session", "name", "open", "material", "ask", "grains", "belt"})) return false;
    if (!paired) return globalType(L, "store") == nilType &&
                        libraries(L, kind == CrusherKind::Titan ? CrusherKind::TitanV7 : CrusherKind::Titan) == Libraries::Conflict;
    return verifyFunctions(L, "crusher_rocks", {"stash"}) && verifyFunctions(L, "store", {"get", "set"}) &&
           (!hasLog(kind) || verifyFunctions(L, "loader", {"log"}));
}

bool verifyVm(void* L, LuaCallback abs, LuaPcall pcall) {
    if (lua.gettop(L) != 0) return false;
    lua.createtable(L, 0, 1);
    lua.pushcclosurek(L, abs, "abs", 0, nullptr);
    lua.setfield(L, -2, "abs");
    lua.getfield(L, -1, "abs");
    if (lua.type(L, -1) != functionType) return false;
    lua.pushnumber(L, -2.5);
    if (pcall(L, 1, 1, 0) != 0 || lua.gettop(L) != 2 || lua.type(L, -1) != numberType ||
        lua.checknumber(L, -1) != 2.5)
        return false;

    constexpr char payload[] = "XR\0VM";
    lua.pushnil(L);
    lua.pushlstring(L, payload, sizeof(payload) - 1);
    lua.pushvalue(L, -1);
    if (lua.type(L, -3) != nilType || lua.type(L, -1) != stringType) return false;
    std::size_t size = 0;
    const char* value = lua.checklstring(L, -1, &size);
    if (!value || size != sizeof(payload) - 1 || std::memcmp(value, payload, size) != 0) return false;
    lua.settop(L, 0);
    return lua.gettop(L) == 0;
}

bool verifyBooleans(void* L) {
    const int top = lua.gettop(L);
    lua.pushboolean(L, 0);
    lua.pushboolean(L, 1);
    const bool ok = lua.gettop(L) == top + 2 && lua.type(L, -2) == boolType && !lua.toboolean(L, -2) &&
                    lua.type(L, -1) == boolType && lua.toboolean(L, -1);
    lua.settop(L, top);
    return ok;
}

bool verifyLateImport(void* L, LuaCallback abs, LuaPcall pcall) {
    constexpr char probe[] = "return titan_probe and titan_probe.abs";
    std::size_t size = 0;
    char* bytecode = at<char* (*)(const char*, std::size_t, void*, std::size_t*)>(0x10D7F78)(probe, sizeof(probe) - 1, nullptr, &size);
    if (!bytecode) return false;
    const int status = at<int (*)(void*, const char*, const char*, std::size_t, int)>(0x110FAE0)(L, "=titan_probe", bytecode, size, 0);
    std::free(bytecode);
    if (status != 0) return false;

    lua.pushvalue(L, 1);
    if (pcall(L, 0, 1, 0) != 0 || lua.type(L, -1) != nilType) return false;
    lua.settop(L, 1);
    lua.createtable(L, 0, 1);
    lua.pushcclosurek(L, abs, "abs", 0, nullptr);
    lua.setfield(L, -2, "abs");
    freeze(L, -1);
    lua.setfield(L, globals, "titan_probe");

    // GETIMPORT falls back to the closure's environment for imports missing at load time.
    lua.pushvalue(L, 1);
    if (pcall(L, 0, 1, 0) != 0 || lua.type(L, -1) != functionType) return false;
    lua.pushnumber(L, -2.5);
    if (pcall(L, 1, 1, 0) != 0 || lua.type(L, -1) != numberType || lua.checknumber(L, -1) != 2.5) return false;
    lua.settop(L, 0);
    return true;
}

enum class BytecodeSmoke { Unavailable, Verified, ModifiedAccepted };

BytecodeSmoke verifyInstalledBytecode(CrusherKind kind) {
    // Source edits can produce identical bytecode; tuning still requires the original source.
    const auto source = loadControllerSource(kind);
    if (!source) return BytecodeSmoke::Unavailable;
    const auto compile = at<char* (*)(const char*, std::size_t, void*, std::size_t*)>(0x10D7F78);
    std::size_t compiledSize = 0;
    const std::unique_ptr<char, decltype(&std::free)> compiled(
        compile(source->data(), source->size(), nullptr, &compiledSize), std::free);
    if (!compiled || !compiledSize || !compiled.get()[0]) return BytecodeSmoke::Unavailable;

    std::string bytecode(compiled.get(), compiledSize);
    const auto* field = reinterpret_cast<const uint8_t*>(&bytecode);
    const auto candidate = isTitan(kind) ? CrusherKind::Titan : kind;
    if (bytecodeKind(field, candidate) != kind) return BytecodeSmoke::Unavailable;
    bytecode.back() ^= 1; // Same length, so it can only be rejected by the digest check.
    return bytecodeKind(field, candidate) ? BytecodeSmoke::ModifiedAccepted : BytecodeSmoke::Verified;
}

bool verifyIdStrings() {
    const auto titanId = scriptFor(CrusherKind::Titan).machine;
    const std::string longId(gmmId), nearMiss = std::string(gmmId) + 'x', inlineId(titanId);
    const auto* longField = reinterpret_cast<const uint8_t*>(&longId);
    const auto* inlineField = reinterpret_cast<const uint8_t*>(&inlineId);
    return (longField[0x17] & 0x80) && matchesString(longField, gmmId) && !matchesString(longField, titanId) &&
           !matchesString(reinterpret_cast<const uint8_t*>(&nearMiss), gmmId) &&
           !(inlineField[0x17] & 0x80) && matchesString(inlineField, titanId) && !matchesString(inlineField, gmmId);
}

bool verifyTitanTuning(void* L, CrusherKind kind, LuaCallback probe, LuaPcall pcall) {
    const int top = lua.gettop(L);
    lua.pushcclosurek(L, probe, "stock_step_probe", 0, nullptr);
    const auto* stock = identity(L, -1);
    lua.setfield(L, globals, "step");
    if (!applyTuning(L, kind)) return false;
    if (lua.gettop(L) != top || libraries(L, kind) != Libraries::Ours) return false;
    lua.getfield(L, globals, "step");
    const bool function = lua.type(L, -1) == functionType;
    const auto* pending = identity(L, -1);
    lua.settop(L, top);
    if (!function || pending == stock) return false;

    // The real callback exits at "waiting for site" on this scratch VM.
    lua.createtable(L, 0, 1);
    lua.pushcclosurek(L, [](void* L) { lua.pushboolean(L, 0); return 1; }, "occupied", 0, nullptr);
    lua.setfield(L, -2, "occupied");
    lua.setfield(L, globals, "machine");
    lua.getfield(L, globals, "step");
    lua.pushnumber(L, 0);
    if (pcall(L, 1, 0, 0) != 0 || lua.gettop(L) != top) return false;
    lua.getfield(L, globals, "step");
    const auto* active = identity(L, -1);
    const bool activated = lua.type(L, -1) == functionType && active != stock && active != pending;
    lua.settop(L, top);
    if (activated) std::fprintf(stderr, "Titan: Workshop step tuning smoke passed\n");
    return activated;
}

} // namespace

bool installLuau(const uint8_t* base) {
    if (gameBase) return base == gameBase;
    if (!supportedImage(base)) return false;
    uint32_t instruction;
    std::memcpy(&instruction, base + luauSandboxCall, sizeof(instruction));
    if (instruction != 0x9438A4D0) return false; // bl to luaL_sandbox

    // shortcut: these offsets are for public 25c710534b58 arm64; re-map them for a new UUID.
    gameBase = base;
    lua.gettop = at<decltype(lua.gettop)>(0x10D976C);
    lua.settop = at<decltype(lua.settop)>(0x10D977C);
    lua.type = at<decltype(lua.type)>(0x10D9D00);
    lua.pushvalue = at<decltype(lua.pushvalue)>(0x10D9BCC);
    lua.pushnil = at<decltype(lua.pushnil)>(0x10DB1C0);
    lua.pushboolean = at<decltype(lua.pushboolean)>(0x10DBB40);
    lua.pushnumber = at<decltype(lua.pushnumber)>(0x10DB288);
    lua.pushlstring = at<decltype(lua.pushlstring)>(0x10DB630);
    lua.pushcclosurek = at<decltype(lua.pushcclosurek)>(0x10DB948);
    lua.createtable = at<decltype(lua.createtable)>(0x10DC4E4);
    lua.getfield = [](void* L, int idx, const char* key) { at<int (*)(void*, int, const char*)>(0x10DBEB4)(L, idx, key); };
    lua.setfield = at<decltype(lua.setfield)>(0x10DCB80);
    lua.rawget = [](void* L, int idx) { at<int (*)(void*, int)>(0x10DC194)(L, idx); };
    lua.rawset = at<decltype(lua.rawset)>(0x10DCD48);
    lua.toboolean = at<decltype(lua.toboolean)>(0x10DA5FC);
    lua.checknumber = at<decltype(lua.checknumber)>(0x10E0728);
    lua.checklstring = at<decltype(lua.checklstring)>(0x10E0454);
    return true;
}

bool smokeLuau() {
    const auto fail = [](const char* check) {
        std::fprintf(stderr, "Titan: Luau smoke failed: %s\n", check);
        return false;
    };
    if (!gameBase || registerCrusherScripts(nullptr)) return fail("image or null-machine validation");
    if (!verifyIdStrings()) return fail("inline or heap-backed Workshop ID matching");
    void* root = at<void* (*)()>(0x10F2294)(); // luaL_newstate
    if (!root) return fail("scratch VM allocation");
    const auto close = at<void (*)(void*)>(0x10F7524); // lua_close
    if (!ensureThreadCleanup(root) || !ensureThreadCleanup(root)) {
        close(root);
        return fail("thread cleanup registration");
    }

    // Only the scratch VM observes both notifications; still run the real cleanup.
    struct ThreadProbe { void* child = nullptr; unsigned freed = 0; } probe;
    auto* probePtr = &probe;
    const UserThread observe = [](void* parent, void* child) {
        ThreadProbe* state;
        std::memcpy(&state, callbacks(child), sizeof(state));
        if (parent) state->child = child;
        else ++state->freed;
        onThread(parent, child);
    };
    auto* scratch = callbacks(root);
    std::memcpy(scratch, &probePtr, sizeof(probePtr));
    std::memcpy(scratch + 0x18, &observe, sizeof(observe));

    at<void (*)(void*)>(luauSandbox)(root);
    const auto newThread = at<void* (*)(void*)>(0x10D95E0);
    const auto sandbox = at<void (*)(void*)>(0x10F2208);
    const auto abs = at<LuaCallback>(0x10F24B8);
    const auto pcall = at<LuaPcall>(0x10DD32C);
    int scratchMachine = 0;
    double trackedName = 0;
    const char* failure = nullptr;
    constexpr CrusherKind smokeKinds[] = {CrusherKind::Titan, CrusherKind::Tracked, CrusherKind::TrackedRender,
                                         CrusherKind::Gmm, CrusherKind::GmmRender, CrusherKind::TitanV7};
    double gmmName = 0;
    bool verifiedScripts[std::size(scripts)]{};
    for (const auto kind : smokeKinds) {
        void* L = newThread(root);
        sandbox(L);
        if (probe.child != L || ensureThreadCleanup(L)) failure = "thread callback";
        else if (!sandboxThread(root, L)) failure = "child sandbox";
        else if (!verifyVm(L, abs, pcall)) failure = "stack, value types, or protected call";
        else if (!verifyBooleans(L)) failure = "boolean push, type, or conversion";
        else if (!verifyLateImport(L, abs, pcall)) failure = "late import";
        else if (!verifyRegistration(L, kind, &scratchMachine)) failure = "protected library registration";
        if (failure) break;
        const auto bytecode = verifyInstalledBytecode(kind);
        if (bytecode == BytecodeSmoke::ModifiedAccepted) {
            failure = "modified Workshop bytecode matched";
            break;
        }
        verifiedScripts[scriptIndex(kind)] = bytecode == BytecodeSmoke::Verified;
        if (isTitan(kind)) {
            if (bytecode == BytecodeSmoke::Verified && !verifyTitanTuning(L, kind, abs, pcall)) {
                failure = "Titan Workshop step installation or activation";
                break;
            }
            continue;
        }

        // Calling name before a site exists must still give the same number to both Workshop scripts.
        lua.getfield(L, globals, "crusher_rocks");
        lua.getfield(L, -1, "name");
        for (int i = 0; i < 4; ++i) lua.pushnumber(L, 0);
        if (pcall(L, 4, 1, 0) != 0 || lua.type(L, -1) != numberType) {
            failure = "paired crusher name call";
            break;
        }
        const double name = lua.checknumber(L, -1);
        auto& stepName = isGmm(kind) ? gmmName : trackedName;
        if (!isRender(kind)) stepName = name;
        else if (name == 0 || name != stepName) failure = "crusher step/render identity";
    }
    if (!failure && (gmmName == 0 || gmmName == trackedName)) failure = "GMM and Tracked binding isolation";
    if (!failure && (!readonly(root, globals) || globalType(root, "titan_probe") != nilType ||
        globalType(root, "loader") != nilType || globalType(root, "crusher_rocks") != nilType ||
        globalType(root, "store") != nilType)) failure = "root sandbox isolation";
    close(root);
    if (failure) return fail(failure);
    if (probe.freed != std::size(smokeKinds)) return fail("thread teardown");
    for (const auto kind : smokeKinds) {
        if (verifiedScripts[scriptIndex(kind)]) std::fprintf(stderr, "Titan: verified %s\n", controllerPath(kind));
    }
    if (verifiedScripts[scriptIndex(CrusherKind::Gmm)] && verifiedScripts[scriptIndex(CrusherKind::GmmRender)])
        std::fprintf(stderr, "Titan: GMM Workshop scripts verified\n");
    return true;
}

void* registerCrusherScripts(void* object) {
    const auto* machine = static_cast<const uint8_t*>(object);
    if (!gameBase || !machine || readPointer(machine, 0) != gameBase + 0x1301CA8) return nullptr;
    const auto* item = machine + 0x1E28;
    for (const auto kind : {CrusherKind::Titan, CrusherKind::Tracked, CrusherKind::Gmm}) {
        if (!matchesString(item, scriptFor(kind).machine)) continue;
        if ((kind == CrusherKind::Tracked && !settings().trackedEnabled) ||
            (kind == CrusherKind::Gmm && !settings().gmmEnabled)) return nullptr;
        const auto step = scriptContext(machine, kind);
        if (!registerScript(step, kind, object)) return nullptr;
        if (!isTitan(kind)) {
            const auto render = isGmm(kind) ? CrusherKind::GmmRender : CrusherKind::TrackedRender;
            registerScript(scriptContext(machine, render), render, object);
        }
        return step.thread == scriptContext(machine, kind).thread ? step.thread : nullptr;
    }
    return nullptr;
}

} // namespace titan
