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

Then compile the binding test and pass it the installed controller:

```sh
mkdir -p build/mac/tests
clang++ -std=c++20 -Wall -Wextra -O2 \
  -I build/mac/test-luau-0.749/VM/include \
  -I build/mac/test-luau-0.749/Compiler/include \
  tests/mac/bindings.cpp src/mac/crusher.cpp src/mac/backend.cpp src/mac/belt.cpp \
  build/mac/luau-obj/libLuau.Compiler.a build/mac/luau-obj/libLuau.Ast.a \
  build/mac/luau-obj/libLuau.Bytecode.a build/mac/luau-obj/libLuau.VM.a \
  build/mac/luau-obj/libLuau.Common.a -o build/mac/tests/bindings
build/mac/tests/bindings '/path/to/xr_step.luau'
```

This runs the original script in a real Luau VM through the `MLLuau` binding,
backend and belt, with test-only native world functions. The API is registered
on a writable script thread after the first tick. The test covers material
delivery and blocked-spawn retries, multiplayer refusal and belt retention,
slot isolation, failed refresh, an unnamed loose sample and VM recycling. It
does not link or launch the game or exercise its native world functions. The
no-backend check prints an expected `crusher unavailable` diagnostic.
