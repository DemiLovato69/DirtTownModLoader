#include <cstddef>
#include "../../sdk/modloader.h"
#include "../../src/mac/backend.h"
#include "../../src/mac/grains.h"
#include "../../src/mac/rocks.h"
#include "lua.h"
#include "lualib.h"
#include "luacode.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

using namespace titan;
static int siteStorage, imageStorage, frame;
static void* site = &siteStorage;
static CrusherSession mode = CrusherSession::SinglePlayer;
static enum { Idle, Script, Service } phase = Idle;
static bool rockAlive = true, soilAvailable = true;
static int candidates, consumed, soilSpawned, gravelSpawned, harvested, validations, worldCalls;
static int spawnRefusals = 8, refusedSpawns;
static constexpr MaterialId soil = 3, gravel = 4, quartz = 5;

// Replace only native world access; crusher, backend, belt, and Luau are real.
namespace titan {
MLLuau lua{};
const std::uint8_t* game = reinterpret_cast<const std::uint8_t*>(&imageStorage);

SiteSession GetSiteSession(const std::uint8_t* base, void* L) noexcept {
    CHECK(base == game && L && phase == Script);
    return {mode, mode == CrusherSession::SinglePlayer ? site : nullptr};
}
std::uint32_t siteTick(const void* s) noexcept {
    CHECK(s == site);
    return static_cast<std::uint32_t>(frame);
}
std::optional<CrusherRock> processRockRequest(const std::uint8_t* base, void* s, const CrusherAsk& r) noexcept {
    CHECK(base == game && s == site && phase == Service && mode == CrusherSession::SinglePlayer);
    ++worldCalls;
    if (!rockAlive) { CHECK(!r.eat); return {}; }
    if (!r.eat) { ++candidates; return CrusherRock{42, {"rock", 11, .05}, CrusherRockOutcome::Candidate}; }
    CHECK(*r.eat == 42 && candidates > 0 && r.breakThreshold > .05);
    rockAlive = false; ++consumed;
    return CrusherRock{42, {"rock", 11, .05}, CrusherRockOutcome::Consumed};
}
std::optional<MaterialId> findGrainMaterial(const std::uint8_t* base, const void* s, std::string_view name) noexcept {
    CHECK(base == game && s == site && phase == Script && mode == CrusherSession::SinglePlayer);
    ++worldCalls;
    if (name == "gravel") return gravel;
    if (name == "quartz_gravel") return quartz;
    return {};
}
bool validGrainMaterial(void* s, MaterialId id) noexcept {
    CHECK(s == site && phase == Script && mode == CrusherSession::SinglePlayer);
    ++worldCalls; ++validations;
    return id == soil || id == gravel || id == quartz;
}
std::optional<CrusherMaterial> collectGrains(void* s, const CrusherGrains& r) noexcept {
    CHECK(s == site && phase == Script && mode == CrusherSession::SinglePlayer && r.count > 0 && r.count <= 8);
    ++worldCalls; ++harvested;
    if (!soilAvailable) return {};
    soilAvailable = false;
    return CrusherMaterial{"", soil, .0025};
}
bool spawnGrain(void* s, CrusherVec3 p, CrusherVec3 v, MaterialId id) noexcept {
    CHECK(s == site && phase == Script && mode == CrusherSession::SinglePlayer);
    CHECK(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
    CHECK(std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z));
    ++worldCalls;
    if (spawnRefusals) { --spawnRefusals; ++refusedSpawns; return false; }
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
static void run(lua_State* L, const std::string& source, const char* label) {
    size_t n = 0;
    char* code = luau_compile(source.data(), source.size(), nullptr, &n); CHECK(code);
    int status = luau_load(L, label, code, n, 0); std::free(code);
    phase = Script;
    if (!status) status = lua_pcall(L, 0, 0, 0);
    phase = Idle;
    if (status) { std::fprintf(stderr, "%s: %s\n", label, lua_tostring(L, -1)); std::exit(1); }
}
static void service(lua_State* L) {
    phase = Service; serviceCrusherBackend(site, L); phase = Idle;
}
static void tick(lua_State* L, bool pressed = false) {
    ++frame;
    lua_pushboolean(L, pressed); lua_setglobal(L, "pressed");
    lua_getglobal(L, "step"); lua_pushnumber(L, 1.0 / 60.0);
    phase = Script;
    if (lua_pcall(L, 1, 0, 0)) { std::fprintf(stderr, "tick %d: %s\n", frame, lua_tostring(L, -1)); std::exit(1); }
    phase = Idle;
    if (mode == CrusherSession::SinglePlayer) service(L);
}
static void ticks(lua_State* L, int count) { while (count-- > 0) tick(L); }
static void awaitRock(lua_State* L) {
    for (int i = 0; i < 120 && rockAlive; ++i) tick(L);
    CHECK(!rockAlive);
}
static int globalCount(lua_State* L) {
    int count = 0; lua_pushnil(L);
    while (lua_next(L, LUA_GLOBALSINDEX)) { ++count; lua_pop(L, 1); }
    return count;
}

int main(int argc, char** argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: bindings /path/to/xr_step.luau\n"); return 2; }
    std::ifstream file(argv[1], std::ios::binary);
    CHECK(file);
    const std::string script{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    CHECK(!file.bad());
    initApi();

    lua_State* root = luaL_newstate(); CHECK(root); luaL_openlibs(root); luaL_sandbox(root);
    lua_State* first = lua_newthread(root); CHECK(first); luaL_sandboxthread(first);
    CHECK(lua_getreadonly(root, LUA_GLOBALSINDEX) && !lua_getreadonly(first, LUA_GLOBALSINDEX));
    installCrusherBackend(nullptr);
    const int top = lua_gettop(first), globals = globalCount(first);
    registerCrusher(first);
    CHECK(lua_gettop(first) == top && globalCount(first) == globals);
    run(first, "assert(loader == nil and crusher_rocks == nil)", "missing backend");

    run(first, R"(
        local body = {}
        function body:position() return {x=10,y=20,z=30} end
        function body:up() return {x=0,y=1,z=0} end
        function body:forward() return {x=0,y=0,z=1} end
        machine = {occupied=function() return true end,
            pressed=function(key) assert(key=='crusher'); return pressed end,
            running=function() return true end, forward_speed=function() return 0 end,
            body=function(key) assert(key=='frame' or key=='discharge'); return body end,
            toast=function(message) notice=message end}
    )", "machine fixture");
    run(first, script, "controller");
    tick(first);
    CHECK(worldCalls == 0);
    run(first, "assert(notice=='XR: extended Luau loader required' and loader==nil and crusher_rocks==nil)", "first tick");
    installCrusherBackend(&gameBackend());
    registerCrusher(first);
    CHECK(lua_gettop(first) == top);
    lua_newtable(first); lua_setglobal(first, "loader");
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
    lua_State* second = lua_newthread(root); CHECK(second); luaL_sandboxthread(second);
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
    registerCrusher(first); lua_newtable(first); lua_setglobal(first, "loader");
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
