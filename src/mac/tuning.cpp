#include "tuning.h"

#include "luau.h"

#include <CommonCrypto/CommonDigest.h>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string_view>

namespace titan {

extern const uint8_t* game;

namespace {

struct Controller {
    const char* path;
    std::size_t size;
    const char* sha256;
    const char* entry;
};

const Controller* controller(CrusherKind kind) {
    static constexpr Controller titan = {
        "/3858541653/xr_step.luau", 8777, "640b353489305f82938a8b758f35d25c8bb57a34cbe63e336583a9453f5b178f", "step"
    };
    static constexpr Controller tracked = {
        "/3857457528/step.luau", 21944, "a301b9eb8cd308875c7a709b6529a6ae45c1acfa3baa188039d3f1fa4e7f64f1", "step"
    };
    static constexpr Controller render = {
        "/3857457528/render.luau", 25379, "aaedfaf20270d4e56013554fdc81b20ce91762671b3906b6e37568c5c98f6aed", "render"
    };
    switch (kind) {
    case CrusherKind::Titan: return &titan;
    case CrusherKind::Tracked: return &tracked;
    case CrusherKind::TrackedRender: return &render;
    }
    return nullptr;
}

bool verified(std::string_view source, const Controller& original) {
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    if (source.size() != original.size || !CC_SHA256(source.data(), static_cast<CC_LONG>(source.size()), digest))
        return false;
    constexpr char hex[] = "0123456789abcdef";
    for (std::size_t i = 0; i < sizeof(digest); ++i) {
        if (hex[digest[i] >> 4] != original.sha256[i * 2] || hex[digest[i] & 15] != original.sha256[i * 2 + 1])
            return false;
    }
    return true;
}

bool replace(std::string& text, std::string_view from, std::string_view to) {
    const auto at = text.find(from);
    if (at == text.npos || text.find(from, at + from.size()) != text.npos) return false;
    text.replace(at, from.size(), to);
    return true;
}

std::string literal(double n) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), n);
    return std::string(buffer, result.ptr);
}

bool tuneTitan(std::string& text, const Settings& config) {
    const auto speed = literal(config.titanSpeed);
    const auto belt = literal(config.titanConveyor);
    const auto yield = literal(config.titanYield);
    const auto normalDelay = ".35 / " + speed;
    const auto jawBlend = "(" + speed + " - 1) / 2";
    // Blend in the two-tick request/reply latency so a modest speed increase keeps most of the jaw delay.
    const auto smallDelay = config.titanSpeed <= 1 ? normalDelay :
        "(" + normalDelay + " * (1 - " + jawBlend + ") + " + jawBlend +
        " * math.min(" + normalDelay + ", math.max(0, candidate.volume / SOLID_RATE - 2 * dt)))";
    return replace(text, "= 0.48, 0.48, 3.7", "= 0.48 * " + speed + ", 0.48 * " + speed + ", 3.7 * " + belt) &&
        replace(text, "solid and quartz_gravel and 2 or 1", "solid and quartz_gravel and " + yield + " or 1") &&
        replace(text, "return gravel, solid and 2 or 1", "return gravel, solid and " + yield + " or 1") &&
        replace(text, "(big and 1.10 or .35)", "(big and 1.10 / " + speed + " or " + smallDelay + ")") &&
        replace(text, "local function loose_intake(frame)", "local function loose_intake(frame,dt)") &&
        replace(text, "then loose_intake(frame) end", "then loose_intake(frame,dt) end") &&
        replace(text, "math.min(8,math.max(0,math.floor(room/GRAIN)))",
            "math.max(0,math.min(64,math.ceil(dt*LOOSE_RATE/GRAIN),math.floor(room/GRAIN)))") &&
        replace(text, "local accepted, _, waiting, poured", "local accepted, buffered, waiting, poured") &&
        // The buffer can report several fractions without having a whole grain to discharge.
        replace(text, "if (waiting or 0)>40 then",
            "if (waiting or 0)>0 or ((poured or 0)>0 and (buffered or 0)>=GRAIN) then drain=10 end\n"
            "    if (waiting or 0)>40 and (poured or 0)<=EPS then") &&
        replace(text, "local amount=math.min(item.volume,dt*(item.solid and SOLID_RATE or LOOSE_RATE),headroom/item.mult)",
            "local rate=item.solid and SOLID_RATE or LOOSE_RATE\n    local amount=math.min(item.volume,dt*rate,headroom/item.mult)") &&
        replace(text, "if item.volume<=EPS then table.remove(raw,1) end",
            "if item.volume<=EPS then\n        table.remove(raw,1)\n        return dt-amount/rate\n    end") &&
        replace(text, "        process(dt)",
            "        local remaining=dt\n        while remaining and remaining>0 do remaining=process(remaining) end");
}

bool tuneTracked(std::string& text, CrusherKind kind, const Settings& config) {
    if (config.trackedYield != 2 && !replace(text, "local SWELL = 2", "local SWELL = " + literal(config.trackedYield)))
        return false;
    if (config.trackedSpeed == 1) return true;
    const auto speed = literal(config.trackedSpeed);
    return replace(text, "local BLOW = 1.5", "local BLOW = 1.5 / " + speed) &&
        replace(text, "big and BLOW or 0.35", "big and BLOW or 0.35 / " + speed) &&
        replace(text, "lps = tune.pass_lps", "lps = tune.pass_lps * " + speed) &&
        replace(text, "lps = tune.crush_lps", "lps = tune.crush_lps * " + speed) &&
        replace(text, "* tune.belt_speed, dt", "* tune.belt_speed * " + speed + ", dt") &&
        replace(text, "math.min(8, math.floor((ROOM - inside(lanes.loose)) / GRAIN_M3))",
            "math.min(64, math.ceil(dt * lanes.loose.lps * 0.001 / GRAIN_M3), math.floor((ROOM - inside(lanes.loose)) / GRAIN_M3))") &&
        (kind != CrusherKind::TrackedRender ||
            replace(text, "speed * dt * tune.belt_speed *", "speed * dt * tune.belt_speed * " + speed + " *"));
}

bool prepareController(std::string& text, const char* entry) {
    const auto declaration = std::string("function ") + entry + "(dt)";
    if (!replace(text, declaration, "local " + declaration)) return false;
    text += std::string("\nreturn ") + entry + '\n';
    return true;
}

template <typename Fn>
Fn at(std::size_t offset) {
    return reinterpret_cast<Fn>(reinterpret_cast<uintptr_t>(game) + offset);
}

struct Installation {
    const char* entry;
    const char* bytecode;
    std::size_t size;
    const char* failure = "could not install replacement callback";
};

constexpr int globals = ML_LUA_GLOBALSINDEX;
constexpr int functionType = 7;
constexpr int entryKey = globals - 1, stock = globals - 2, initializer = globals - 3;

int startController(void* L) {
    const int nargs = lua.gettop(L);
    const auto pcall = at<int (*)(void*, int, int, int)>(0x10DD32C);
    // The game has installed the frame and reset its watchdog for this callback.
    lua.pushvalue(L, initializer);
    if (pcall(L, 0, 1, 0) != 0 || lua.type(L, -1) != functionType) {
        lua.settop(L, nargs);
        lua.pushvalue(L, stock);
        std::fprintf(stderr, "Titan: replacement controller initialization failed; using stock controller\n");
    }

    lua.pushvalue(L, entryKey);
    lua.pushvalue(L, -2);
    lua.rawset(L, globals);
    for (int i = 1; i <= nargs; ++i) lua.pushvalue(L, i);
    const int status = pcall(L, nargs, 0, 0);
    // A real step may have committed material. Report its error through the game's
    // protected dispatcher without retrying it or switching controllers.
    if (status != 0) at<void (*)(void*, int)>(0x1119944)(L, status); // luaD_throw
    return 0;
}

int install(void* L) {
    const auto userData = at<const void* (*)(void*, int)>(0x10DB118); // lua_topointer
    auto& install = *static_cast<Installation*>(const_cast<void*>(userData(L, 1)));
    lua.pushlstring(L, install.entry, std::strlen(install.entry));
    lua.pushvalue(L, -1);
    lua.pushvalue(L, -1);
    lua.rawget(L, globals);
    if (lua.type(L, -1) != functionType) {
        install.failure = "stock callback unavailable";
        return 0;
    }
    const auto load = at<int (*)(void*, const char*, const char*, std::size_t, int)>(0x110FAE0);
    if (load(L, "=crusher tuning", install.bytecode, install.size, 0) != 0) {
        install.failure = "replacement callback failed to load";
        return 0;
    }

    // Loading doesn't run Lua. Keep the stock callback until initialization under the game watchdog.
    lua.pushcclosurek(L, startController, "crusher tuning", 3, nullptr);
    lua.rawset(L, globals);
    install.failure = nullptr;
    return 0;
}

bool fallback(const Controller& original, const char* reason) {
    std::fprintf(stderr, "Titan: tuning %s: %s; using stock controller\n", original.path + 1, reason);
    return false;
}

} // namespace

bool tuneSource(std::string& source, CrusherKind kind, const Settings& config) {
    const auto* original = controller(kind);
    if (!original || !verified(source, *original)) return false;
    const bool titan = kind == CrusherKind::Titan;
    const auto speed = titan ? config.titanSpeed : config.trackedSpeed;
    const auto yield = titan ? config.titanYield : config.trackedYield;
    if (!(speed >= 0.5 && speed <= (titan ? 3 : 2) && yield >= 1 && yield <= 3) ||
        (titan && !(config.titanConveyor >= 0.5 && config.titanConveyor <= 3))) return false;
    if (!titan && speed == 1 && yield == 2) return true;

    auto tuned = source;
    if (!(titan ? tuneTitan(tuned, config) : tuneTracked(tuned, kind, config))) return false;
    source.swap(tuned);
    return true;
}

bool applyTuning(void* L, CrusherKind kind) {
    const auto* original = controller(kind);
    if (!L || !game || !original) return false;
    const auto& config = settings();
    if (kind != CrusherKind::Titan && config.trackedSpeed == 1 && config.trackedYield == 2) return true;
    try {
        const char* workshop = std::getenv("DIRT_TOWN_WORKSHOP");
        if (!workshop || !*workshop) return fallback(*original, "DIRT_TOWN_WORKSHOP unavailable");
        const auto path = std::string(workshop) + original->path;
        const std::unique_ptr<std::FILE, decltype(&std::fclose)> file(std::fopen(path.c_str(), "rb"), std::fclose);
        if (!file) return fallback(*original, "Workshop source unavailable");

        std::string source(original->size, '\0');
        if (std::fread(source.data(), 1, source.size(), file.get()) != source.size() ||
            std::fgetc(file.get()) != EOF || std::ferror(file.get()) ||
            !tuneSource(source, kind, config) || !prepareController(source, original->entry))
            return fallback(*original, "Workshop source or tuning settings did not verify");

        std::size_t size = 0;
        const auto compile = at<char* (*)(const char*, std::size_t, void*, std::size_t*)>(0x10D7F78);
        const std::unique_ptr<char, decltype(&std::free)> bytecode(compile(source.data(), source.size(), nullptr, &size), std::free);
        if (!bytecode || !size || bytecode.get()[0] == 0) return fallback(*original, "replacement compilation failed");

        Installation replacement{original->entry, bytecode.get(), size};
        const int top = lua.gettop(L);
        const auto cpcall = at<int (*)(void*, int (*)(void*), void*)>(0x10DD508);
        const int status = cpcall(L, install, &replacement);
        lua.settop(L, top);
        if (status != 0 || replacement.failure)
            return fallback(*original, replacement.failure ? replacement.failure : "protected installation failed");
        return true;
    } catch (...) {
        return fallback(*original, "could not prepare replacement callback");
    }
}

} // namespace titan
