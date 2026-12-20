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

## Apple Silicon: single-player crushers

The macOS target supports these Steam Workshop controllers on Dirt Town `25c710534b58` (Steam 27366926). Subscribe to the machines you want and enable them in the game's MODS page. They use the Mac loader's built-in processing functions; you don't need `version.dll`, `crusher_rocks.dll` or the Windows `extended luau` setting.

| Machine | Default processing targets per simulation second |
| --- | --- |
| [Titan XR-1000 v7](https://steamcommunity.com/sharedfiles/filedetails/?id=3859130812) or [v2](https://steamcommunity.com/sharedfiles/filedetails/?id=3858541653) | 3× jaw and conveyor speed. Up to 1.44 m³ of rock → 2.88 m³ of gravel, or 1.44 m³ of loose material. |
| [Tracked Crusher-Screener v1](https://steamcommunity.com/sharedfiles/filedetails/?id=3857457528) | Stock rates: 0.14 m³ of rock → 0.28 m³ of gravel and up to 0.20 m³ of loose material in parallel. |
| [G.M.M Mega Rock Crusher 6X v1](https://steamcommunity.com/sharedfiles/filedetails/?id=3858491964) | Wider hopper and double the internal buffers of Tracked, with the same stock processing rates. |

With Steam running and Dirt Town closed, use Xcode Command Line Tools and Python 3 to launch from the checkout:

```sh
make -f Makefile.mac run GAME="/path/to/steamapps/common/Dirt Town"
```

This builds `build/mac/titan.dylib` and runs the startup checks before launch. Use `check` instead of `run` for the conveyor, configuration and temporary `--version` tests alone. The [controller tests](tests/mac/README.md) use simulated inputs. Launch normally from Steam to play without the library.

The default Workshop directory is `steamapps/workshop/content/5275590` in the game's Steam library. With a different library, add `WORKSHOP="/path/to/steamapps/workshop/content/5275590"`. The loader checks the game and controller fingerprints and applies tuning in memory. An update may require new fingerprints and compatibility checks.

Enable one Titan version at a time: both use the same game item ID. The loader recognizes the active version by its compiled step script. Titan v7's network controller is outside this single-player integration. When you order GMM, look for `registered libraries for gmm_mega_rock_crusher_6x/step.luau` and `.../render.luau` in the terminal. The startup check alone doesn't confirm that a spawned machine registered.

### Operating and tuning

Test on a disposable single-player site. Park, start the engine, press **K**, and feed one small rock. Use **Up/Down** for conveyor height. On Tracked and GMM, **Left/Right** moves the side belt; lower it to sort fines and fold it up to send new output to the main belt. On Titan, press **K** again to stop intake and drain. On Tracked and GMM, let the belts empty before switching off. Material in transit isn't saved.

GMM needs the site's gravel material to start. Its messages about missing gold or tailings materials are informational. Those materials pass through only if the site provides them.

Edit `mod_configs/mac_crushers.toml` in the checkout and restart. Each machine has its own section: `[titan_xr]`, `[tracked_crusher]` and `[gmm_mega_crusher]`. `processing_speed` and Titan's `conveyor_speed` are multipliers; `rock_yield` is the volume ratio for qualifying solid rock. Set both Titan speeds to `1.0` for stock rate targets. Keep yield at `2.0` for the normal conversion. Loose material keeps its volume. Higher yields or a slower belt can limit sustained output.

`processing_stats = true` prints a per-machine report to the terminal about every 10 active simulation seconds. Compare input, accepted output, actual discharge and belt backlog. A rising backlog with rejected placements means the tip cannot discharge fast enough; raise the belt or clear the pile before increasing speed. Reports measure simulation time, so a slow site can deliver less per real-world second.

## Building the Windows loader from source

Use the repository checkout, Visual Studio with Desktop development with C++ (x64) and Python 3.11+. From the repository root run

```bat
build.bat
tests\run.bat
python -B tools\package.py
```

The build stays under `build/v4/`. Packaging writes separate player and SDK ZIPs to `build/v4/release/`. See [runtime and test notes](docs/HOW_IT_WORKS.md) for additional local checks.

[License](LICENSE)
