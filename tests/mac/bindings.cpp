#include <cstddef>
#include "../../sdk/modloader.h"
#include "../../src/mac/backend.h"
#include "../../src/mac/belt.h"
#include "../../src/mac/grains.h"
#include "../../src/mac/rocks.h"
#include "../../src/mac/tuning.h"
#include "lua.h"
#include "lualib.h"
#include "luacode.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

using namespace titan;
static int siteStorage, imageStorage, frame;
static void* site = &siteStorage;
static CrusherSession mode = CrusherSession::SinglePlayer;
static enum { Idle, Script, Service, Render } phase = Idle;
static bool rockAlive = true, soilAvailable = true;
static int candidates, consumed, soilSpawned, gravelSpawned, harvested, validations, worldCalls;
static int spawnRefusals = 8, refusedSpawns;
static constexpr MaterialId soil = 3, gravel = 4, quartz = 5, roadmix = 6;
static std::vector<bool> rocks;
static double rockVolume = .05;
static unsigned exclusions, jawConsumes, looseStock, looseTaken, foldedDrops;
static bool sawOtherJawCandidate;
static bool tracked, blocked;
static std::array<unsigned, 2> mainOut, sideOut; // gravel, dirt

// Replace only native world access; crusher, backend, belt, and Luau are real.
namespace titan {
MLLuau lua{};
const std::uint8_t* game = reinterpret_cast<const std::uint8_t*>(&imageStorage);

SiteSession GetSiteSession(const std::uint8_t* base, void* L) noexcept {
    CHECK(base == game && L && (phase == Script || phase == Render));
    return {mode, mode == CrusherSession::SinglePlayer ? site : nullptr};
}
std::uint32_t siteTick(const void* s) noexcept {
    CHECK(s == site);
    return static_cast<std::uint32_t>(frame);
}
std::optional<CrusherRock> processRockRequest(const std::uint8_t* base, void* s, const CrusherAsk& r,
                                              const std::array<std::optional<BodyId>, 3>& otherJaw) noexcept {
    CHECK(base == game && s == site && phase == Service && mode == CrusherSession::SinglePlayer);
    ++worldCalls;
    if (!rocks.empty()) {
        if (r.exclude) ++exclusions;
        if (r.lane == 1 && otherJaw[1] && !consumed) sawOtherJawCandidate = true;
        std::optional<CrusherRock> found;
        for (unsigned i = 0; i < rocks.size(); ++i) {
            const BodyId body = 100 + i;
            if (!rocks[i] || r.exclude == body ||
                std::find(otherJaw.begin(), otherJaw.end(), body) != otherJaw.end()) continue;
            if (r.eat != body) {
                if (!found) found = CrusherRock{body, {"rock", 11, rockVolume}, CrusherRockOutcome::Candidate};
                continue;
            }
            CHECK(r.breakThreshold > rockVolume);
            rocks[i] = false;
            ++consumed;
            jawConsumes |= 1u << r.lane;
            return CrusherRock{body, {"rock", 11, rockVolume}, CrusherRockOutcome::Consumed};
        }
        if (found) ++candidates;
        return found;
    }
    if (!rockAlive) { CHECK(!r.eat); return {}; }
    if (!r.eat) { ++candidates; return CrusherRock{42, {"rock", 11, .05}, CrusherRockOutcome::Candidate}; }
    CHECK(*r.eat == 42 && candidates > 0 && r.breakThreshold > .05);
    rockAlive = false; ++consumed;
    return CrusherRock{42, {"rock", 11, .05}, CrusherRockOutcome::Consumed};
}
std::optional<MaterialId> findGrainMaterial(const std::uint8_t* base, const void* s, std::string_view name) noexcept {
    CHECK(base == game && s == site && (phase == Script || phase == Render) && mode == CrusherSession::SinglePlayer);
    ++worldCalls;
    if (name == "gravel") return gravel;
    if (name == "quartz_gravel") return quartz;
    if (name == "dirt") return soil;
    return {};
}
bool validGrainMaterial(void* s, MaterialId id) noexcept {
    CHECK(s == site && phase == Script && mode == CrusherSession::SinglePlayer);
    ++worldCalls; ++validations;
    return id == soil || id == gravel || id == quartz || id == roadmix;
}
std::optional<CrusherMaterial> collectGrains(void* s, const CrusherGrains& r) noexcept {
    CHECK(s == site && phase == Script && mode == CrusherSession::SinglePlayer && r.count > 0 && r.count <= 64);
    ++worldCalls; ++harvested;
    if (looseStock) {
        const auto grains = std::min(looseStock, r.count);
        looseStock -= grains;
        looseTaken += grains;
        return CrusherMaterial{tracked ? "roadmix" : "dirt", tracked ? roadmix : soil, grains * BeltGrainVolume};
    }
    if (!soilAvailable) return {};
    soilAvailable = false;
    return CrusherMaterial{"", soil, .0025};
}
bool spawnGrain(void* s, CrusherVec3 p, CrusherVec3 v, MaterialId id) noexcept {
    CHECK(s == site && phase == Script && mode == CrusherSession::SinglePlayer);
    CHECK(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
    CHECK(std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z));
    ++worldCalls;
    if (blocked || spawnRefusals) {
        if (spawnRefusals) --spawnRefusals;
        ++refusedSpawns;
        return false;
    }
    if (tracked) {
        CHECK(id == soil || id == gravel);
        if (v.x == 0 && v.y == 0 && v.z == 0) {
            CHECK(id == soil && p.x > 10 && p.x < 14 && p.z > 29 && p.z < 31);
            ++foldedDrops;
        } else if (std::abs(v.x) > std::abs(v.z)) {
            CHECK(p.x > 14 && p.z > 29 && p.z < 31);
            ++sideOut[id == soil];
        } else {
            CHECK(p.z > 36 && v.z > 0);
            ++mainOut[id == soil];
        }
    }
    if (id == soil) ++soilSpawned;
    else { CHECK(id == gravel); ++gravelSpawned; }
    return true;
}
}

static lua_State* state(void* p) { return static_cast<lua_State*>(p); }
static void initApi() {
    static_assert(ML_LUA_GLOBALSINDEX == LUA_GLOBALSINDEX);
    static_assert(LUA_TNIL == 0 && LUA_TNUMBER == 3 && LUA_TSTRING == 5);
    auto& a = titan::lua;
    a.gettop = [](void* L) { return lua_gettop(state(L)); };
    a.settop = [](void* L, int i) { lua_settop(state(L), i); };
    a.type = [](void* L, int i) { return lua_type(state(L), i); };
    a.pushvalue = [](void* L, int i) { lua_pushvalue(state(L), i); };
    a.pushnil = [](void* L) { lua_pushnil(state(L)); };
    a.pushnumber = [](void* L, double n) { lua_pushnumber(state(L), n); };
    a.pushboolean = [](void* L, int b) { lua_pushboolean(state(L), b); };
    a.toboolean = [](void* L, int i) { return lua_toboolean(state(L), i); };
    a.pushlstring = [](void* L, const char* s, size_t n) { lua_pushlstring(state(L), s, n); };
    a.pushcclosurek = [](void* L, int (*fn)(void*), const char* name, int n, void* cont) {
        CHECK(!cont); lua_pushcclosurek(state(L), reinterpret_cast<lua_CFunction>(fn), name, n, nullptr);
    };
    a.createtable = [](void* L, int n, int m) { lua_createtable(state(L), n, m); };
    a.getfield = [](void* L, int i, const char* k) { lua_getfield(state(L), i, k); };
    a.setfield = [](void* L, int i, const char* k) { lua_setfield(state(L), i, k); };
    a.checknumber = [](void* L, int i) { return luaL_checknumber(state(L), i); };
    a.checklstring = [](void* L, int i, size_t* n) { return luaL_checklstring(state(L), i, n); };
}
static void run(lua_State* L, const std::string& source, const char* label, bool render = false) {
    size_t n = 0;
    char* code = luau_compile(source.data(), source.size(), nullptr, &n); CHECK(code);
    int status = luau_load(L, label, code, n, 0); std::free(code);
    phase = render ? Render : Script;
    if (!status) status = lua_pcall(L, 0, 0, 0);
    phase = Idle;
    if (status) { std::fprintf(stderr, "%s: %s\n", label, lua_tostring(L, -1)); std::exit(1); }
}
static void service(lua_State* L) {
    phase = Service; serviceCrusherBackend(site, L); phase = Idle;
}
static void tick(lua_State* L, bool pressed = false, int hz = 60, bool render = false) {
    if (!render) ++frame;
    lua_pushboolean(L, pressed); lua_setglobal(L, "pressed");
    lua_getglobal(L, render ? "render" : "step"); lua_pushnumber(L, 1.0 / hz);
    phase = render ? Render : Script;
    if (lua_pcall(L, 1, 0, 0)) { std::fprintf(stderr, "tick %d: %s\n", frame, lua_tostring(L, -1)); std::exit(1); }
    phase = Idle;
    if (!render && mode == CrusherSession::SinglePlayer) service(L);
}
static void ticks(lua_State* L, int count, int hz = 60, bool render = false) {
    while (count-- > 0) tick(L, false, hz, render);
}
static void awaitRock(lua_State* L) {
    for (int i = 0; i < 120 && rockAlive; ++i) tick(L);
    CHECK(!rockAlive);
}
static int globalCount(lua_State* L) {
    int count = 0; lua_pushnil(L);
    while (lua_next(L, LUA_GLOBALSINDEX)) { ++count; lua_pop(L, 1); }
    return count;
}

static std::string readSource(const char* path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) { std::fprintf(stderr, "cannot read %s\n", path); std::exit(1); }
    const std::string script{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    CHECK(!file.bad());
    return script;
}

static lua_State* newVm() {
    lua_State* L = luaL_newstate(); CHECK(L); luaL_openlibs(L); luaL_sandbox(L);
    return L;
}

static lua_State* newScript(lua_State* root) {
    lua_State* L = lua_newthread(root); CHECK(L); luaL_sandboxthread(L);
    return L;
}

static void machineFixture(lua_State* L) {
    run(L, R"(
        local body, ram, voice, part = {}, {}, {}, {}
        function body:position() return {x=10,y=20,z=30} end
        function body:right() return {x=-1,y=0,z=0} end
        function body:up() return {x=0,y=1,z=0} end
        function body:forward() return {x=0,y=0,z=1} end
        function ram:ask() end
        function ram:float() end
        function voice:load(v) drive_load=v end
        function voice:hit(v) last_sound=v; sounds=(sounds or 0)+1 end
        function part:turn() end
        machine = {occupied=function() return not unseated end,
            pressed=function(key) assert(key=='crusher'); return pressed end,
            running=function() return not engine_off end, forward_speed=function() return 0 end,
            body=function(key)
                assert(key=='frame' or key=='discharge' or key=='main_conveyor' or key=='side_conveyor'); return body
            end,
            ram=function(key) assert(key=='works_ram'); return ram end,
            joint=function(key) return key=='side_fold' and fold or 0 end,
            is_copy=function() return remote_copy end, drive_load=function() return 0 end,
            joint_speed=function() return 0 end, voice=function() return voice end, part=function() return part end,
            toast=function(message) notice=message end}
        -- Defaults from the Workshop tracked_crusher.toml [tune] table.
        tune={crush_lps=140,pass_lps=200,belt_speed=2.6,debug_log=0}
    )", "machine fixture");
}

static void addLoader(lua_State* L) {
    lua_newtable(L); lua_setglobal(L, "loader");
}

static int baseline(const std::string& script) {
    lua_State* root = newVm();
    lua_State* first = newScript(root);
    CHECK(lua_getreadonly(root, LUA_GLOBALSINDEX) && !lua_getreadonly(first, LUA_GLOBALSINDEX));
    installCrusherBackend(nullptr);
    const int top = lua_gettop(first), globals = globalCount(first);
    registerCrusher(first);
    CHECK(lua_gettop(first) == top && globalCount(first) == globals);
    run(first, "assert(loader == nil and crusher_rocks == nil)", "missing backend");

    machineFixture(first);
    run(first, script, "controller");
    tick(first);
    CHECK(worldCalls == 0);
    run(first, "assert(notice=='XR: extended Luau loader required' and loader==nil and crusher_rocks==nil)", "first tick");
    installCrusherBackend(&gameBackend());
    registerCrusher(first);
    CHECK(lua_gettop(first) == top);
    addLoader(first);
    run(first, "assert(type(loader)=='table' and type(crusher_rocks)=='table')", "late registration");
    lua_getglobal(root, "loader"); CHECK(lua_isnil(root, -1)); lua_pop(root, 1);
    lua_getglobal(root, "crusher_rocks"); CHECK(lua_isnil(root, -1)); lua_pop(root, 1);

    mode = CrusherSession::Multiplayer;
    tick(first, true); ticks(first, 60);
    CHECK(worldCalls == 0 && !consumed && !soilSpawned && !gravelSpawned);
    mode = CrusherSession::SinglePlayer;
    tick(first); tick(first, true); ticks(first, 600);
    CHECK(consumed == 1 && soilSpawned == 2 && gravelSpawned == 80 && validations > 0 && refusedSpawns == 8);
    std::puts("single player: 80 gravel and 2 loose grains delivered after blocked retries");

    // Recover the first slot through the public binding and open a second VM.
    run(first, "slot=crusher_rocks.name(10,20,30,0); assert(slot)", "first slot");
    lua_getglobal(first, "slot"); int firstSlot = lua_tointeger(first, -1); lua_pop(first, 1);
    service(first);
    lua_State* second = newScript(root);
    registerCrusher(second);
    run(second, "assert(crusher_rocks.session()==nil)", "second bootstrap"); service(second);
    lua_pushinteger(second, firstSlot); lua_setglobal(second, "foreign");
    run(second, R"(
        slot=crusher_rocks.name(10,20,30,0); assert(slot and slot~=foreign)
        assert(crusher_rocks.open('titan_xr_'..tostring(slot))==slot)
        assert(crusher_rocks.belt(slot,0,10,21.7,33.3,10,24.45,40.8,0,.938876,-.344255,.775,3.7,1/60,1,-1,0,.08,.70,10,23.075,37.05)==0)
    )", "second slot");
    const char* denied = R"(
        assert(crusher_rocks.ask(foreign,10,20,30,0,1,0,0,0,1,-2.676,2.3,-6.164,2.676,5.32,-.34,-1,1e9,-1)==nil)
        assert(crusher_rocks.grains(foreign,10,20,30,0,1,0,0,0,1,-.96,2.16,-5.4,.96,2.86,-1,4.45,-2.736,-6.236,2.736,-.27,2.95,8,-5.39)==nil)
        assert(crusher_rocks.belt(foreign,0,10,21.7,33.3,10,24.45,40.8,0,.938876,-.344255,.775,3.7,1/60,1,-1,0,.08,.70,10,23.075,37.05)==nil)
    )";
    int beforeCalls = worldCalls;
    run(second, denied, "foreign slot"); service(second);
    CHECK(worldCalls == beforeCalls);
    run(first, R"(
        assert(crusher_rocks.name(10,20,30,-1)==nil)
        foreign=slot
    )", "failed refresh");
    beforeCalls = worldCalls;
    run(first, denied, "unrefreshed slot"); service(first);
    CHECK(worldCalls == beforeCalls);

    // Drain another complete rock after going online with its output in flight.
    rockAlive = true; candidates = 0;
    const int before = gravelSpawned;
    const int validationsBefore = validations;
    awaitRock(first); ticks(first, 20);
    CHECK(validations > validationsBefore);
    const int offered = validations;
    ticks(first, 5);
    CHECK(validations == offered);
    CHECK(gravelSpawned == before);
    beforeCalls = worldCalls;
    mode = CrusherSession::Multiplayer;
    ticks(first, 120);
    run(first, R"(
        assert(crusher_rocks.session()==1)
        assert(crusher_rocks.name(10,20,30,0)==nil)
        assert(crusher_rocks.open('titan_xr_'..tostring(slot))==nil)
        assert(crusher_rocks.material('gravel')==nil)
    )", "online denial");
    run(first, denied, "online processing denial");
    CHECK(worldCalls == beforeCalls && gravelSpawned == before);
    mode = CrusherSession::SinglePlayer;
    tick(first); tick(first, true); ticks(first, 600);
    const int resumed = gravelSpawned - before;
    std::printf("multiplayer transition: expected 80 gravel grains, delivered %d\n", resumed);
    int failures = resumed != 80;

    // Recycle the same VM as the late-registration path does: forget first.
    rockAlive = true; candidates = 0;
    awaitRock(first); ticks(first, 20);
    const int reuseBefore = gravelSpawned;
    forgetCrusherVm(first);
    lua_pushnil(first); lua_setglobal(first, "crusher_rocks");
    lua_pushnil(first); lua_setglobal(first, "loader");
    run(first, script, "recycled controller");
    tick(first);
    registerCrusher(first); addLoader(first);
    rockAlive = true; candidates = 0;
    tick(first); tick(first, true); ticks(first, 600);
    const int reused = gravelSpawned - reuseBefore;
    std::printf("recycled VM: expected 80 new gravel grains, delivered %d\n", reused);
    if (reused != 80) ++failures;
    forgetCrusherVm(second); forgetCrusherVm(first); lua_close(root);
    if (failures) std::fprintf(stderr, "native backend: %d failed scenario(s)\n", failures);
    else std::puts("native backend: all scenarios passed");
    return failures ? 1 : 0;
}

static void resetWorld() {
    rockAlive = soilAvailable = blocked = tracked = false;
    rocks.clear();
    consumed = soilSpawned = gravelSpawned = candidates = refusedSpawns = spawnRefusals = 0;
    exclusions = jawConsumes = looseStock = looseTaken = foldedDrops = 0;
    sawOtherJawCandidate = false;
    mainOut = sideOut = {};
}

static lua_State* startTitan(lua_State* root, const std::string& script, int hz) {
    auto* L = newScript(root);
    registerCrusher(L);
    addLoader(L);
    machineFixture(L);
    run(L, script, "Titan controller");
    ticks(L, 2, hz);
    tick(L, true, hz);
    return L;
}

static void titanStoppedBlockage(const std::string& script, int hz) {
    resetWorld();
    rocks.assign(1, true);
    rockVolume = .05;
    blocked = true;
    auto* root = newVm();
    auto* L = startTitan(root, script, hz);
    // One small rock is fully processed before stopping, so only the belt holds material.
    ticks(L, 4 * hz, hz);
    CHECK(consumed == 1 && refusedSpawns > 0 && gravelSpawned == 0);

    tick(L, true, hz);
    run(L, "assert(notice=='XR: intake stopped; draining material')", "Titan stopped with blocked tip");
    rocks.push_back(true);
    ticks(L, 12 * hz, hz);
    CHECK(consumed == 1 && gravelSpawned == 0);

    blocked = false;
    ticks(L, 12 * hz, hz);
    if (gravelSpawned != 80) {
        std::fprintf(stderr, "Titan %d Hz after 12 seconds stopped and obstructed: delivered %d of 80 grains without restarting\n",
            hz, gravelSpawned);
        std::exit(1);
    }
    CHECK(consumed == 1 && rocks.back() && soilSpawned == 0);
    std::printf("Titan %d Hz: 80 grains drained after 12 seconds stopped and obstructed\n", hz);
    forgetCrusherVm(L);
    lua_close(root);
}

static void titanThroughput(const std::string& script, int hz, double rate, bool solid) {
    resetWorld();
    if (solid) {
        rocks.assign(200, true);
        rockVolume = .75;
    } else {
        looseStock = 100000;
    }
    auto* root = newVm();
    auto* L = startTitan(root, script, hz);
    ticks(L, 12 * hz, hz);
    const int beforeRocks = consumed;
    const int beforeGrains = solid ? gravelSpawned : soilSpawned;
    constexpr int seconds = 30;
    ticks(L, seconds * hz, hz);
    const double solidRate = (consumed - beforeRocks) * rockVolume / seconds;
    const double outputRate = ((solid ? gravelSpawned : soilSpawned) - beforeGrains) * BeltGrainVolume / seconds;
    std::printf("Titan %d Hz %s: %.3f m³/s out (expected %.2f), %.3f m³/s solid in\n",
        hz, solid ? "rock" : "loose", outputRate, rate * (solid ? 2 : 1), solidRate);
    CHECK(std::abs(outputRate - rate * (solid ? 2 : 1)) < .025);
    if (solid) CHECK(std::abs(solidRate - rate) < rockVolume / seconds + .005);

    const int beforeBlock = gravelSpawned + soilSpawned;
    blocked = true;
    ticks(L, 4 * hz, hz);
    CHECK(gravelSpawned + soilSpawned == beforeBlock && refusedSpawns > 0);
    tick(L, true, hz); // Stop intake while the output remains blocked.
    blocked = false;
    ticks(L, 30 * hz, hz);
    const double input = solid ? consumed * rockVolume : looseTaken * BeltGrainVolume;
    const double output = (solid ? gravelSpawned : soilSpawned) * BeltGrainVolume;
    const double expected = input * (solid ? 2 : 1);
    if (output > expected + 1e-6 || expected - output >= 1.01 * BeltGrainVolume) {
        std::fprintf(stderr, "Titan %d Hz %s after clearing the blockage: %.6f m³ out, expected %.6f; %d refusals\n",
            hz, solid ? "rock" : "loose", output, expected, refusedSpawns);
        std::exit(1);
    }
    CHECK(solid ? soilSpawned == 0 : gravelSpawned == 0);
    forgetCrusherVm(L);
    lua_close(root);
}

static void expectTrackedOutput(unsigned coarse, unsigned fines) {
    if (mainOut[1] || sideOut[0] || mainOut[0] > coarse || mainOut[0] + 1 < coarse ||
        sideOut[1] > fines || sideOut[1] + 1 < fines) {
        std::fprintf(stderr, "Tracked output: main gravel/dirt %u/%u, side gravel/dirt %u/%u; expected %u/0 and 0/%u\n",
            mainOut[0], mainOut[1], sideOut[0], sideOut[1], coarse, fines);
        std::exit(1);
    }
}

static void trackedContract(const char* stepPath, const char* renderPath) {
    resetWorld();
    tracked = true;
    rocks.assign(2, true);
    rockVolume = .05;
    looseStock = 100;
    const auto step = readSource(stepPath);
    const auto render = readSource(renderPath);

    int machine, otherMachine;
    auto* root = newVm();
    auto* L = newScript(root);
    auto* other = newScript(root);
    auto* renderRoot = newVm();
    auto* R = newScript(renderRoot);
    const char* observe = R"(
        local original_name, original_stash = crusher_rocks.name, crusher_rocks.stash
        crusher_rocks.name = function(...)
            uid = original_name(...)
            return uid
        end
        crusher_rocks.stash = function(slot, note)
            slot_seen = slot
            if note ~= nil then
                written = note
                return original_stash(slot, note)
            end
            recalled = original_stash(slot)
            return recalled
        end
    )";
    machineFixture(L);
    machineFixture(R);
    run(L, step, "Workshop Tracked step");
    run(R, render, "Workshop Tracked render", true);
    const int beforeRegistration = worldCalls;
    ++frame;
    run(L, "step(1/60); assert(notice=='Crusher: turn on extended luau in mod_configs/mod_loader.ini')",
        "first Tracked step without loader");
    tick(R, false, 60, true);
    run(R, "assert(loader==nil and crusher_rocks==nil and store==nil and not sounds and drive_load==0)",
        "first Tracked render without loader", true);
    CHECK(worldCalls == beforeRegistration);

    installCrusherBackend(&gameBackend());
    addLoader(L);
    registerCrusher(L, CrusherKind::Tracked, &machine);
    run(L, observe, "Tracked step observers");
    service(L);
    const int beforeHarvest = harvested;
    ticks(L, 120);
    CHECK(consumed == 0 && harvested == beforeHarvest && soilSpawned == 0 && gravelSpawned == 0);
    run(L, "assert(uid and slot_seen and store.get('tracked_crusher','crusher_'..uid)==false)",
        "Tracked step ready before render registration");
    addLoader(R);
    registerCrusher(R, CrusherKind::TrackedRender, &machine);
    run(R, observe, "Tracked render observers", true);
    ticks(R, 12, 60, true);
    run(R, "assert(not sounds and uid and store.get('tracked_crusher','crusher_'..uid)==false)", "initial off store", true);

    tick(L, true);
    run(L, "assert(notice=='Crusher on, it runs on when you leave'); unseated=true", "Tracked on");
    ticks(L, 12);
    CHECK(looseTaken > 0 && soilSpawned == 0 && gravelSpawned == 0);
    run(L, "assert(written and written ~= '')", "material held inside on the way to the screen");
    lua_getglobal(L, "written");
    size_t noteSize;
    const char* note = lua_tolstring(L, -1, &noteSize);
    lua_pushlstring(R, note, noteSize); lua_setglobal(R, "expected_note"); lua_pop(L, 1);
    const auto beforeRender = looseTaken;
    ticks(R, 12, 60, true);
    run(R, R"(
        assert(sounds and last_sound>0.02)
        assert(type(store.get('tracked_crusher','crusher_'..uid))=='number')
        assert(recalled==expected_note)
    )", "render shares running state and stash", true);

    lua_getglobal(L, "uid"); CHECK(lua_isnumber(L, -1));
    const int uid = lua_tointeger(L, -1); lua_pop(L, 1);
    lua_getglobal(L, "slot_seen"); CHECK(lua_isnumber(L, -1));
    const int slot = lua_tointeger(L, -1); lua_pop(L, 1);
    lua_pushinteger(R, uid); lua_setglobal(R, "owner_uid");
    run(R, R"(
        assert(uid==owner_uid and slot_seen)
        assert(crusher_rocks.ask(slot_seen,10,20,30,0,1,0,0,0,1,-1.65,0.2,-4.05,1.65,3.65,-.45,-1,1e9,-1)==nil)
        assert(crusher_rocks.grains(slot_seen,10,20,30,0,1,0,0,0,1,-.66,.9638,-3.1743,.66,1.54,-.8,2.45,-1.75,-4.05,1.75,-.45,1.64,8,-1.88)==nil)
        assert(crusher_rocks.belt(slot_seen,0,10,20.2,32,10,22.5,36.4,0,.891,-.454,.32,2.6,.1,1,4,.1,.05,.6,10,21.35,34.2)==nil)
        local note=crusher_rocks.stash(slot_seen)
        crusher_rocks.stash(slot_seen, '')
        assert(crusher_rocks.stash(slot_seen)==note)
        local key='crusher_'..uid
        local current=store.get('tracked_crusher', key)
        store.set('tracked_crusher', key, false)
        assert(store.get('tracked_crusher', key)==current)
    )", "render cannot mutate the world", true);
    CHECK(looseTaken == beforeRender && !consumed && !gravelSpawned && !soilSpawned);

    registerCrusher(other, CrusherKind::Tracked, &otherMachine);
    lua_pushinteger(other, uid); lua_setglobal(other, "foreign_uid");
    lua_pushinteger(other, slot); lua_setglobal(other, "foreign_slot");
    run(other, "crusher_rocks.session()", "bootstrap second Tracked"); service(other);
    run(other, R"(
        local own=crusher_rocks.name(10,20,30,0)
        assert(own and own~=foreign_uid)
        assert(crusher_rocks.open('crusher_'..foreign_uid)==nil)
        assert(crusher_rocks.stash(foreign_slot)==nil)
        assert(store.get('tracked_crusher','crusher_'..foreign_uid)==nil)
        assert(store.get('tracked_crusher','crusher_'..own)==nil)
    )", "same-pose Tracked identities are isolated");

    ticks(L, 600);
    CHECK(exclusions > 0 && sawOtherJawCandidate && jawConsumes == 3 && consumed == 2 && looseTaken == 100);
    expectTrackedOutput(220, 40);
    run(R, "assert(store.get('tracked_crusher','crusher_'..uid)==2)", "render sees both jaw bites", true);
    run(L, "fold=17", "fold side conveyor");
    looseStock = 100;
    ticks(L, 600);
    expectTrackedOutput(320, 40);
    run(L, "fold=15", "hold above unfold threshold");
    looseStock = 100;
    ticks(L, 600);
    expectTrackedOutput(420, 40);
    run(L, "fold=12; unseated=false", "unfold side conveyor and enter seat");
    looseStock = 100;
    ticks(L, 600);
    expectTrackedOutput(480, 80);
    const auto previousSide = sideOut;
    looseStock = 100;
    ticks(L, 30);
    CHECK(sideOut == previousSide && foldedDrops == 0);
    run(L, "fold=17", "fold with material on the side conveyor");
    ticks(L, 600);
    CHECK(foldedDrops > 0 && sideOut == previousSide);
    CHECK(soilSpawned + gravelSpawned >= 658 && soilSpawned + gravelSpawned <= 660);

    tick(L, true);
    run(L, "assert(notice=='Crusher off')", "Tracked off");
    looseStock = 100;
    const int offHarvest = harvested;
    ticks(L, 120);
    CHECK(harvested == offHarvest && looseStock == 100);
    ticks(R, 12, 60, true);
    run(R, "assert(last_sound==0.02 and store.get('tracked_crusher','crusher_'..uid)==false)", "render sees Tracked switch off", true);

    // A copied machine must not take over processing when the site goes online.
    mode = CrusherSession::Multiplayer;
    const int beforeOnline = worldCalls;
    run(R, "remote_copy=true", "remote Tracked copy", true);
    tick(L, true);
    for (int i = 0; i < 30; ++i) {
        tick(L);
        tick(R, false, 60, true);
    }
    CHECK(worldCalls == beforeOnline);

    mode = CrusherSession::SinglePlayer;
    run(R, "remote_copy=false", "local Tracked copy", true);
    ticks(L, 2);
    tick(L, true);
    run(L, "assert(notice=='Crusher on, it runs on when you leave')", "Tracked running before step teardown");
    ticks(R, 12, 60, true);
    run(R, "assert(last_sound>0.02); running_sounds=sounds", "render hears Tracked before step teardown", true);
    forgetCrusherVm(L);
    forgetCrusherVm(other);
    lua_close(root);
    const int beforeRenderAfterTeardown = worldCalls;
    ticks(R, 120, 60, true);
    run(R, "assert(last_sound==0.02 and sounds==running_sounds+1 and drive_load==0)",
        "render stops after Tracked step teardown", true);
    CHECK(worldCalls == beforeRenderAfterTeardown);
    forgetCrusherVm(R);
    lua_close(renderRoot);
    std::puts("Tracked: late registration, switching, double jaw, internal feed, sorting, fold hysteresis, VM sharing and render teardown passed");
}

int main(int argc, char** argv) {
    if (argc != 2 && argc != 4) {
        std::fprintf(stderr, "usage: bindings /path/to/xr_step.luau [/path/to/step.luau /path/to/render.luau]\n"
                             "       bindings --tracked /path/to/step.luau /path/to/render.luau\n");
        return 2;
    }
    initApi();
    if (argc == 4 && std::string_view(argv[1]) == "--tracked") {
        trackedContract(argv[2], argv[3]);
        return 0;
    }
    const auto original = readSource(argv[1]);
    const int baselineResult = baseline(original);
    if (argc == 2) return baselineResult;

    const Settings defaults;
    auto titan = original;
    CHECK(tuneSource(titan, CrusherKind::Titan, defaults) && titan != original);
    for (int hz : {30, 60}) titanStoppedBlockage(titan, hz);
    for (int hz : {30, 60}) {
        titanThroughput(original, hz, .48, true);
        titanThroughput(titan, hz, 1.44, true);
        titanThroughput(titan, hz, 1.44, false);
    }
    trackedContract(argv[2], argv[3]);
    return baselineResult;
}
