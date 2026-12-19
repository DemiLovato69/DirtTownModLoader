#include "luau.h"
#include "backend.h"

#include <CommonCrypto/CommonDigest.h>
#include <mach-o/loader.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace titan {

MLLuau lua{};

namespace {

const uint8_t* gameBase = nullptr;
constexpr int nilType = 0, numberType = 3, stringType = 5, tableType = 6, functionType = 7;
constexpr int globals = ML_LUA_GLOBALSINDEX;
uint8_t registrationKey;
std::atomic_flag warnedBytecode = ATOMIC_FLAG_INIT;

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

template <std::size_t N>
bool matchesInlineString(const uint8_t* field, const char (&expected)[N]) noexcept {
    static_assert(N <= 23);
    return field[0x17] == N - 1 && std::memcmp(field, expected, N) == 0;
}

bool matchesTitanBytecode(const uint8_t* bytecodeString) {
    // The script context stores the compiled string later passed to luau_load (+0x2C7D98).
    // Workshop 3858541653, xr_step.luau, compiled with Luau 0.749's default options.
    constexpr std::size_t expectedSize = 8350;
    constexpr uint8_t expected[] = {
        0x09, 0xa6, 0x64, 0xa4, 0x86, 0x91, 0x71, 0x7c, 0x51, 0xf7, 0x9a, 0x9f, 0x8c, 0x8c, 0x52, 0xf5,
        0x2b, 0x06, 0xbd, 0x96, 0x5b, 0xd1, 0x39, 0xb9, 0xf0, 0xd8, 0xe0, 0x5e, 0x54, 0x7d, 0x3f, 0x9a
    };
    if (!bytecodeString || !(bytecodeString[0x17] & 0x80)) return false;
    std::size_t size;
    std::memcpy(&size, bytecodeString + 8, sizeof(size));
    if (size != expectedSize) return false;
    const auto* data = readPointer(bytecodeString, 0);
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    return data && CC_SHA256(data, expectedSize, digest) && std::memcmp(digest, expected, sizeof(expected)) == 0;
}

struct TitanStep {
    const uint8_t* context;
    void* thread;
    void* root;
};

TitanStep titanStepContext(const void* object) noexcept {
    const auto* machine = static_cast<const uint8_t*>(object);
    if (!gameBase || !machine || readPointer(machine, 0) != gameBase + 0x1301CA8 ||
        !matchesInlineString(machine + 0x1E28, "titan_xr_crusher")) return {};
    const auto* context = readPointer(machine, 0x15A0);
    // The game clears the borrowed frame and inputs when step returns (+0x2CAD48).
    if (!context || context[0x18] != 0 || context[0xC0] != 0 || context[0x13C] != 1 ||
        readPointer(context, 0) || readPointer(context, 8) ||
        !matchesInlineString(context + 0xC8, "titan_xr") || !matchesInlineString(context + 0xE0, "xr_step.luau"))
        return {};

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

void pushRegistrationKey(void* L) {
    at<void (*)(void*, void*, int)>(0x10DBC28)(L, &registrationKey, 0);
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

Libraries libraries(void* L) {
    const int top = lua.gettop(L);
    lua.getfield(L, globals, "loader");
    lua.getfield(L, globals, "crusher_rocks");
    const int loader = lua.type(L, -2), crusher = lua.type(L, -1);
    Libraries result = Libraries::Conflict;
    if (loader == nilType && crusher == nilType) result = Libraries::Vacant;
    if (loader == tableType && crusher == tableType && readonly(L, -2) && readonly(L, -1)) {
        // This private key binds the two frozen tables to one registration.
        pushRegistrationKey(L);
        lua.rawget(L, -3);
        if (identity(L, -1) == identity(L, -2)) result = Libraries::Ours;
    }
    lua.settop(L, top);
    return result;
}

using LuaCallback = int (*)(void*);
using LuaPcall = int (*)(void*, int, int, int);

bool registerLibraries(void* L) {
    const int top = lua.gettop(L);
    const auto cpcall = at<int (*)(void*, LuaCallback, void*)>(0x10DD508);
    bool installed = false;
    const int status = cpcall(L, [](void* L) {
        const int loader = lua.gettop(L) + 1;
        lua.createtable(L, 0, 1);
        registerCrusher(L);
        lua.getfield(L, globals, "crusher_rocks");
        if (lua.type(L, -1) != tableType) return 0;
        freeze(L, -1);
        pushRegistrationKey(L);
        lua.pushvalue(L, -2);
        lua.rawset(L, loader);
        lua.settop(L, loader);
        freeze(L, loader);
        lua.setfield(L, globals, "loader");
        *static_cast<bool*>(const_cast<void*>(identity(L, 1))) = true;
        return 0;
    }, &installed);
    if (status != 0) {
        lua.settop(L, top);
        // Both names were vacant; roll back if Luau ran out of memory after publishing one.
        cpcall(L, [](void* L) {
            lua.pushnil(L);
            lua.setfield(L, globals, "loader");
            lua.pushnil(L);
            lua.setfield(L, globals, "crusher_rocks");
            return 0;
        }, nullptr);
        lua.settop(L, top);
    }
    return status == 0 && installed;
}

bool verifyRegistration(void* L) {
    const int top = lua.gettop(L);
    if (!registerLibraries(L) || lua.gettop(L) != top || libraries(L) != Libraries::Ours) return false;

    lua.getfield(L, ML_LUA_GLOBALSINDEX, "crusher_rocks");
    for (const char* key : {"session", "name", "open", "material", "ask", "grains", "belt"}) {
        lua.getfield(L, -1, key);
        if (lua.type(L, -1) != functionType) return false;
        lua.settop(L, -2);
    }
    lua.settop(L, top);
    return true;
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
    lua.pushnumber = at<decltype(lua.pushnumber)>(0x10DB288);
    lua.pushlstring = at<decltype(lua.pushlstring)>(0x10DB630);
    lua.pushcclosurek = at<decltype(lua.pushcclosurek)>(0x10DB948);
    lua.createtable = at<decltype(lua.createtable)>(0x10DC4E4);
    lua.getfield = [](void* L, int idx, const char* key) { at<int (*)(void*, int, const char*)>(0x10DBEB4)(L, idx, key); };
    lua.setfield = at<decltype(lua.setfield)>(0x10DCB80);
    lua.rawget = [](void* L, int idx) { at<int (*)(void*, int)>(0x10DC194)(L, idx); };
    lua.rawset = at<decltype(lua.rawset)>(0x10DCD48);
    lua.checknumber = at<decltype(lua.checknumber)>(0x10E0728);
    lua.checklstring = at<decltype(lua.checklstring)>(0x10E0454);
    return true;
}

bool smokeLuau() {
    if (!gameBase) return false;
    void* root = at<void* (*)()>(0x10F2294)(); // luaL_newstate
    if (!root) return false;
    const auto close = at<void (*)(void*)>(0x10F7524); // lua_close
    if (!ensureThreadCleanup(root) || !ensureThreadCleanup(root)) {
        close(root);
        return false;
    }

    // Only the scratch VM observes both notifications; still run the real cleanup.
    struct ThreadProbe { void* child = nullptr; bool freed = false; } probe;
    auto* probePtr = &probe;
    const UserThread observe = [](void* parent, void* child) {
        ThreadProbe* state;
        std::memcpy(&state, callbacks(child), sizeof(state));
        if (parent) state->child = child;
        else if (state->child == child) state->freed = true;
        onThread(parent, child);
    };
    auto* scratch = callbacks(root);
    std::memcpy(scratch, &probePtr, sizeof(probePtr));
    std::memcpy(scratch + 0x18, &observe, sizeof(observe));

    at<void (*)(void*)>(luauSandbox)(root);
    void* L = at<void* (*)(void*)>(0x10D95E0)(root); // lua_newthread
    at<void (*)(void*)>(0x10F2208)(L); // luaL_sandboxthread
    const auto abs = at<LuaCallback>(0x10F24B8);
    const auto pcall = at<LuaPcall>(0x10DD32C);
    const bool ok = probe.child == L && !ensureThreadCleanup(L) && sandboxThread(root, L) && !registerTitanStep(nullptr, L) &&
                    verifyVm(L, abs, pcall) && verifyLateImport(L, abs, pcall) && verifyRegistration(L) &&
                    readonly(root, globals) && !readonly(L, globals) && globalType(root, "titan_probe") == nilType &&
                    globalType(root, "loader") == nilType && globalType(root, "crusher_rocks") == nilType;
    close(root);
    return ok && probe.freed;
}

void* liveTitanStep(const void* machine) noexcept {
    return titanStepContext(machine).thread;
}

bool registerTitanStep(void* machine, void* L) {
    if (!L) return false;
    const auto step = titanStepContext(machine);
    if (step.thread != L) return false;
    const auto existing = libraries(L);
    if (existing != Libraries::Vacant) return existing == Libraries::Ours && ensureThreadCleanup(L);
    if (!matchesTitanBytecode(readPointer(step.context, 0xF8))) {
        if (!warnedBytecode.test_and_set(std::memory_order_relaxed))
            std::fprintf(stderr, "Titan: xr_step.luau bytecode differs from Workshop 3858541653; registration disabled\n");
        return false;
    }
    if (!sandboxThread(step.root, L) || !ensureThreadCleanup(L) || !registerLibraries(L)) return false;
    forgetCrusherVm(L);
    std::fprintf(stderr, "Titan: registered loader and crusher_rocks for XR-1000 step VM\n");
    return true;
}

} // namespace titan
