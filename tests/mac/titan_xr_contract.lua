-- Run the installed, unmodified controller against a simulated game/plugin API.
local script = assert(arg[1] and arg[1] ~= "" and arg[1], "usage: lua tests/mac/titan_xr_contract.lua /path/to/xr_step.luau")
local file = assert(io.open(script, "rb"))
local source = file:read("*a")
file:close()
-- The native harness verifies both Workshop fingerprints before tuning.
local v7 = #source == 10708 and source:find("4.156201,-2.736,-6.236", 1, true)
assert(v7 or #source == 8777 and source:find("4.45,-2.736,-6.236", 1, true), "unrecognized Titan controller")

local function same(actual, expected, where)
    assert(type(actual) == type(expected), where .. ": type mismatch")
    if type(expected) == "table" then
        for k, v in pairs(expected) do same(actual[k], v, where .. "[" .. tostring(k) .. "]") end
        for k in pairs(actual) do assert(expected[k] ~= nil, where .. ": unexpected key " .. tostring(k)) end
    elseif type(expected) == "number" then
        assert(math.abs(actual - expected) < 1e-9, where .. ": expected " .. expected .. ", got " .. actual)
    else
        assert(actual == expected, where .. ": expected " .. tostring(expected) .. ", got " .. tostring(actual))
    end
end

local function call(name, ...)
    return {name = name, args = table.pack(...)}
end

local function setup()
    local state = {calls = {}, toasts = {}, online = 0, pressed = false, speed = 0,
        ask = {}, grains = {}, belt = {0, 0, 0, 0}}
    local function record(name, ...)
        state.calls[#state.calls + 1] = call(name, ...)
    end
    local frame = {
        position = function() return {x = 10, y = 20, z = 30} end,
        up = function() return {x = 0, y = 1, z = 0} end,
        forward = function() return {x = 0, y = 0, z = 1} end,
    }
    local discharge = {
        up = function() return {x = 1, y = 0, z = 0} end,
        forward = function() return {x = 0, y = 0, z = 1} end,
    }
    local machine = {
        occupied = function() return true end,
        pressed = function(key) assert(key == "crusher"); return state.pressed end,
        running = function() return true end,
        forward_speed = function() return state.speed end,
        toast = function(message) state.toasts[#state.toasts + 1] = message end,
        joint = function(name) assert(name == "xr_run_state"); return 0 end,
        ram = function(name)
            assert(name == "xr_state_ram")
            return {ask = function(_, value) record("ram", value) end}
        end,
        body = function(name)
            assert(name == "frame" or name == "discharge", "unexpected body: " .. tostring(name))
            return name == "frame" and frame or discharge
        end,
    }
    local plugin = {}
    function plugin.session(...) record("session", ...); return state.online, state.peer end
    function plugin.name(...) record("name", ...); return 123 end
    function plugin.open(...) record("open", ...); return 7 end
    function plugin.material(name)
        record("material", name)
        return ({gravel = 101, quartz_gravel = 102})[name]
    end
    for _, name in ipairs({"ask", "grains", "belt"}) do
        plugin[name] = function(...)
            record(name, ...)
            return table.unpack(state[name], 1, state[name].n or #state[name])
        end
    end
    local env = {
        machine = machine, crusher_rocks = plugin, loader = true,
        ipairs = ipairs, type = type, tostring = tostring,
        math = {abs = math.abs, floor = math.floor, min = math.min, max = math.max},
        string = {find = string.find, lower = string.lower},
        table = {remove = table.remove},
    }
    local probe = assert(load("return _G, os, io, package, require, load, dofile, debug", "environment probe", "t", env))
    local exposed = table.pack(probe())
    for i = 1, exposed.n do assert(exposed[i] == nil, "host global exposed to controller") end
    local chunk, err = load(source, "@" .. script, "t", env)
    assert(chunk, "cannot load controller (pass its path as the first argument): " .. tostring(err))
    chunk()
    function state:step(dt, expected)
        self.calls = {}
        env.step(dt)
        same(self.calls, expected, "calls")
    end
    return state
end

local function common(first)
    local result = {call("session")}
    if v7 then result[#result + 1] = call("session") end
    result[#result + 1] = call("name", 10, 20, 30, first and 0 or 123)
    if first then
        result[#result + 1] = call("open", "titan_xr_123")
        result[#result + 1] = call("material", "gravel")
        result[#result + 1] = call("material", "quartz_gravel")
    end
    return result
end

local function processing(first, eat, threshold, grains, id, volume, speed, dt)
    local result = common(first)
    if eat then
        result[#result + 1] = call("ask", 7, 10, 20, 30, 0, 1, 0, 0, 0, 1,
            -2.676, 2.30, -6.164, 2.676, v7 and 5.0152 or 5.32, -0.34, eat, threshold, -1)
    end
    if grains then
        result[#result + 1] = call("grains", 7, 10, 20, 30, 0, 1, 0, 0, 0, 1,
            -0.96, 2.16, -5.40, 0.96, 2.86, -1.00, v7 and 4.156201 or 4.45, -2.736, -6.236,
            2.736, -0.27, 2.95, 8, -5.39)
    end
    result[#result + 1] = call("belt", 7, 0, 10.3, 21.4, 33.3, 13.05, 21.4, 40.8,
        0.938876, 0, -0.344255, 0.775, speed, dt, 1, id, volume, 0.08, 0.70,
        11.675, 21.4, 37.05)
    return result
end

-- An online session must refuse activation and must never call the processing API.
do
    local s = setup()
    s.online, s.pressed = 1, true
    s:step(1, {call("session")})
    if v7 then
        same(s.toasts, {}, "multiplayer notices without a peer")
        s.peer = 0
        s:step(1, {call("session"), call("ram", 1)})
        same(s.toasts, {"XR multiplayer: K starts/stops; wait for belt to drain",
            "XR multiplayer: starting"}, "multiplayer notices with a peer")
    else
        same(s.toasts, {"XR: processing available in single-player only",
            "XR: processing available in single-player only"}, "multiplayer notices")
    end
end

-- Switching online while running stops all processing until single-player returns.
do
    local s = setup()
    s.pressed = true
    s:step(1, processing(true, -1, 1e9, true, -1, 0, 3.7, 1))
    s.pressed, s.online = false, 1
    s:step(1, {call("session")})
    s.online = 0
    s:step(1, processing(false, v7 and -1 or nil, v7 and 1e9 or nil, v7, -1, 0, 3.7, 1))
end

-- Loose soil passes through unchanged; a consumed solid rock becomes twice its
-- volume in gravel. Only belt's first return value removes output from the queue.
do
    local s = setup()
    s.pressed = true
    s.ask = {42, "rock", 11, 0.5, 0}
    s.grains = {"soil", 22, 0.0025}
    s.belt = {0, 999, 0, 999}
    s:step(1, processing(true, -1, 1e9, true, 22, 0.0025, 3.7, 1))
    same(s.toasts, {"XR: K starts crusher; Up/Down adjusts belt", "XR crushing enabled; park before feeding"}, "start notices")

    s.pressed = false
    s.ask = {42, "rock", 11, 0.5, 1}
    s.grains = {}
    s.belt = {0.001, 999, 0, 999}
    s:step(1, processing(false, 42, 1e9, true, 22, 0.0025, 3.7, 1))

    s.pressed = true
    s.belt = {0.0015, 999, 0, 999}
    s:step(1, processing(false, nil, nil, false, 22, 0.0015, 3.7, 1))
    assert(s.toasts[#s.toasts] == "XR: intake stopped; draining material")

    s.pressed = false
    s.belt = {0.4, 999, 0, 999}
    s:step(1, processing(false, nil, nil, false, 101, 1, 3.7, 1))
    s.belt = {2, 999, 0, 999} -- acceptance is clamped to the offered volume
    s:step(1, processing(false, nil, nil, false, 101, 0.6, 3.7, 1))
    s:step(1, processing(false, nil, nil, false, -1, 0, 3.7, 1))
    s:step(9, processing(false, nil, nil, false, -1, 0, 0, 9))
end

-- Large bodies are requested with the break threshold; completed quartz rock
-- uses the quartz-gravel material and solid-volume multiplier.
do
    local s = setup()
    s.pressed = true
    s.ask = {88, "quartz", 33, 1.2, 0}
    s:step(1, processing(true, -1, 1e9, true, -1, 0, 3.7, 1))
    s.pressed = false
    s:step(1, processing(false, -1, 1e9, true, -1, 0, 3.7, 1))
    s.ask = {88, "quartz", 33, 1.2, 1}
    s:step(0.1, processing(false, 88, 0.80, true, 102, 0.096, 3.7, 0.1))
end

-- The third belt return, not the second or fourth, reports a blocked tip.
do
    local s = setup()
    s.pressed, s.belt = true, {0, 999, 41, 999}
    s:step(1, processing(true, -1, 1e9, true, -1, 0, 3.7, 1))
    s.pressed = false
    s:step(1, processing(false, -1, 1e9, true, -1, 0, 3.7, 1))
    assert(s.toasts[#s.toasts] == "XR: discharge blocked; clear the conveyor tip")
    s.belt = {0, 999, 0, 999}
    s:step(1, processing(false, nil, nil, false, -1, 0, 3.7, 1))
    s:step(1, processing(false, -1, 1e9, true, -1, 0, 3.7, 1))
end

print("Titan XR contract: all tests passed")
