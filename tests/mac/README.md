# Titan XR controller contract

Run from the repository root on macOS with Lua 5.2 or newer installed, passing
the path to the installed workshop controller:

```sh
lua tests/mac/titan_xr_contract.lua '/path/to/xr_step.luau'
```

The test loads that file directly with a limited set of Lua globals and simulated
machine and crusher APIs. This is not a security sandbox for untrusted scripts.
It does not launch the game, modify the controller or game data, or include
proprietary scripts or assets. The controller must remain compatible with
standard Lua; this harness is not a Luau interpreter or a test of the native
crusher plugin or game integration.

## Native binding contract

The game credits unmodified Luau `0.749` in `THIRD-PARTY-LICENSES.md`. To test
the C++ callbacks independently of the game, build that version once from the
repository root (requires Git and CMake):

```sh
git clone --depth 1 --branch 0.749 https://github.com/luau-lang/luau.git build/mac/test-luau-0.749
cmake -S build/mac/test-luau-0.749 -B build/mac/luau-obj -DCMAKE_BUILD_TYPE=Release \
  -DLUAU_BUILD_CLI=OFF -DLUAU_BUILD_TESTS=OFF
cmake --build build/mac/luau-obj --target Luau.VM Luau.Compiler -j 4
```

Then compile the binding test and pass it the three installed Workshop scripts:

```sh
mkdir -p build/mac/flows
clang++ -std=c++20 -Wall -Wextra -O2 -ffunction-sections -Wl,-dead_strip \
  -I build/mac/test-luau-0.749/VM/include \
  -I build/mac/test-luau-0.749/Compiler/include \
  tests/mac/bindings.cpp src/mac/crusher.cpp src/mac/backend.cpp src/mac/belt.cpp \
  src/mac/tuning.cpp src/mac/settings.cpp \
  build/mac/luau-obj/libLuau.Compiler.a build/mac/luau-obj/libLuau.Ast.a \
  build/mac/luau-obj/libLuau.Bytecode.a build/mac/luau-obj/libLuau.VM.a \
  build/mac/luau-obj/libLuau.Common.a -o build/mac/flows/bindings
workshop='/Volumes/External/SteamLibrary/steamapps/workshop/content/5275590'
build/mac/flows/bindings "$workshop/3858541653/xr_step.luau" \
  "$workshop/3857457528/step.luau" "$workshop/3857457528/render.luau"
```

The tests use real Luau, the native binding, the backend and the belt. They read
the original Workshop files and apply production tuning to in-memory copies.
Only the game world and machine APIs are simulated; no Workshop files are written
and the game is never launched.

- **Titan baseline:** late registration, single-player recovery after spawn
  refusals, multiplayer refusal and belt retention, slot isolation, failed
  refresh, unnamed loose material, and VM recycling. The initial
  `crusher unavailable` diagnostic is expected.
- **Titan throughput:** at 30 and 60 Hz the original and tuned controllers are
  measured over 30 seconds after warm-up. Rock processing rises from 0.48 to
  1.44 m³/s, yielding 0.96 and 2.88 m³/s of gravel respectively. Tuned loose
  throughput is 1.44 m³/s with no volume increase. The fixture supplies bounded
  grain batches and counts whole boulders and individual successful grain
  placements. It blocks discharge, stops intake, then drains and reconciles
  volume to within one grain.
- **Titan stopped with a blocked tip:** at 30 and 60 Hz, one processed rock
  waits on the tuned belt for 12 seconds after intake stops. Clearing the tip
  must deliver all 80 gravel grains without another key press or taking a second
  rock.
- **Tracked:** the stock step and render each run once without the loader, then
  step is registered and serviced before render joins it. The test covers
  switch on/off, operation with the seat empty, exclusion and consumption across
  both jaws, internal feed without world spawns, main/side sorting, folded-side
  bypass and in-flight drops, and fold hysteresis. Separate Luau VMs verify the
  shared store and stash, same-position machine isolation, and render's inability
  to write to the world or take over in multiplayer. Destroying the running step
  VM must stop the surviving render VM's crusher audio.

Pass only `xr_step.luau` to run the Titan baseline. For Tracked alone, pass
`--tracked` followed by its `step.luau` and `render.luau` paths.
