# Dirt Town Mod Loader

**4.0.6** for Windows x64 supports staging3 `6b14b4017d86` (Steam 27489676), public `25c710534b58` (Steam 27366926) and staging2 `3c3449b46d64` (Steam 27345207). The loader handles file replacements, text edits, packaged sites and native plugins. Check [game builds](docs/GAME_VERSIONS.md) for older versions and plugin compatibility.

**Making a machine?** Start with Dirt Town's [own mod format](docs/OFFICIAL_MODS.md). The game loads the machine, runs its standard Luau scripts and lists it at the station. Use the game's MODS page, Reload and Workshop for native content. None of those features requires this DLL.

| What you're doing | What to use |
| --- | --- |
| Adding a vehicle, implement, cab script or other supported machine feature | The game's tools and MODS folder |
| Replacing a picture, editing a stock machine or combining prop entries | [Data mod](docs/QUICKSTART.md) |
| Shipping a site with its assets | [Site package](docs/MAKING_MODS.md) |
| Adding in-game behavior that needs native events | [Plugin SDK](docs/CODE_MODS.md) on a supported build |
| Opening a machine menu anywhere | Optional F10 spawner |
| Accessing the world from a trusted script | Optional [extended Luau](docs/LUAU.md) |
| Inspecting a site or rebuilding a plugin while testing | [Modder mode](docs/MODDER_MODE.md) |

## Players

Use the **player ZIP**. Close the game, back up your profiles and existing loader, then copy only `version.dll` next to `dirttown.exe`. Put trusted loader mods in `mods/` beside the executable and restart. Use one ZIP or one folder per mod. Prefix it with `_` to disable it.

Read [installation and rollback](INSTALL.txt) before upgrading. The first launch creates `mod_configs/mod_loader.ini`. F10, extended Luau and developer tools default to off. Existing settings are preserved. [Changes from v3](docs/COMPATIBILITY.md) and [troubleshooting](docs/TROUBLESHOOTING.md) cover older packs.

## Authors

Unpack the **SDK ZIP** in a work folder. [Choose a format](docs/README.md), try an example, then ship only your own mod. Leave the DLL and player settings out of your release. SDK API v5 is unchanged.

## Apple Silicon: Titan XR-1000 development build

The source checkout includes an experimental macOS target for [Workshop item 3858541653](https://steamcommunity.com/sharedfiles/filedetails/?id=3858541653), Titan XR-1000 v2, on Dirt Town `25c710534b58` (Steam 27366926). It implements the part of Volsa's `crusher_rocks` interface used by Titan in single player. It does not load Windows DLLs or provide the general extended Luau API.

With Xcode Command Line Tools and Python 3, run from the checkout:

```sh
make -f Makefile.mac check GAME="/path/to/steamapps/common/Dirt Town"
```

This builds `build/mac/titan.dylib`, tests the conveyor and checks startup with a temporary copy of the game and `--version`. It does not install the library or open a site. The [controller tests](tests/mac/README.md) run the installed Titan script against simulated inputs. These checks do not establish live gameplay compatibility.

For a gameplay test, start Steam, enable the Workshop item and quit Dirt Town. Launch from the checkout:

```sh
make -f Makefile.mac run GAME="/path/to/steamapps/common/Dirt Town"
```

Use a disposable single-player site. Order the Titan and look for `Titan: registered loader and crusher_rocks for XR-1000 step VM` in the terminal. This confirms the script received the bindings. The startup message alone only confirms the library loaded. A game update or a change to the compiled Workshop script can disable registration.

Park, start the engine, press **K**, and feed one small rock. Check that the rock disappears once and gravel comes off the raised conveyor. Press **K** again to drain. Test loose dirt separately. Empty the machine before saving or returning it; material in transit isn't saved. Quit and launch normally from Steam to run without the library.

## Building the Windows loader from source

Use the repository checkout, Visual Studio with Desktop development with C++ (x64) and Python 3.11+. From the repository root run

```bat
build.bat
tests\run.bat
python -B tools\package.py
```

The build stays under `build/v4/`. Packaging writes separate player and SDK ZIPs to `build/v4/release/`. See [runtime and test notes](docs/HOW_IT_WORKS.md) for additional local checks.

[License](LICENSE)
