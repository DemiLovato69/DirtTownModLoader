"""Exercise the settings reader without starting the game."""
import os
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[2]
scratch = root / "build/mac/config"
scratch.mkdir(parents=True, exist_ok=True)
binary = scratch / "settings_test"
defaults = "3 3 2 1 2 1 1 2 1 1"

with tempfile.TemporaryDirectory(prefix="settings-", dir=scratch) as tmp:
    config = Path(tmp) / "config with spaces.toml"

    def check(contents, expected, invalid=False):
        if contents is not None:
            config.write_text(contents, encoding="utf-8")
        env = os.environ.copy()
        env["DIRT_TOWN_CRUSHER_CONFIG"] = str(config)
        result = subprocess.run([str(binary)], env=env, capture_output=True, text=True, check=True)
        assert result.stdout.strip() == expected, result
        assert ("invalid crusher config" in result.stderr) == invalid, result

    check(None, defaults)
    check("""
        [titan_xr]
        processing_speed = 3
        conveyor_speed = 3
        rock_yield = 2
        [tracked_crusher]
        enabled = true
        processing_speed = 1
        rock_yield = 2
        [gmm_mega_crusher]
        enabled = true
        processing_speed = 1
        rock_yield = 2
        [diagnostics]
        processing_stats = true
    """, defaults)
    check("""
        [titan_xr] # comment
        processing_speed = +0.5
        conveyor_speed = 2.75
        rock_yield = 3
        [tracked_crusher]
        enabled = false
        processing_speed = 2
        rock_yield = 1.5
        [gmm_mega_crusher]
        enabled = true
        processing_speed = 0.5
        rock_yield = 3
        [diagnostics]
        processing_stats = false
    """, "0.5 2.75 3 2 1.5 0 0.5 3 1 0")
    check("[tracked_crusher]\nenabled = true\nprocessing_speed = 0.5\nrock_yield = 3\n"
          "[gmm_mega_crusher]\nenabled = false\nprocessing_speed = 2\nrock_yield = 1\n",
          "3 3 2 0.5 3 1 2 1 0 1")
    check("""
        [titan_xr]
        processing_speed = nan
        conveyor_speed = 3.01
        rock_yield = 0.9
        [tracked_crusher]
        enabled = 1
        processing_speed = 2.01
        rock_yield = 4
        [gmm_mega_crusher]
        enabled = 1
        processing_speed = 2.01
        rock_yield = 0.9
        [diagnostics]
        processing_stats = True
    """, defaults, invalid=True)
    check("[titan_xr]\nprocessing_speed = 1junk\nconveyor_speed = 1e0\n"
          "rock_yield = 02\nrock_yield = 2 # valid\n" + "x" * 1100 + "\n"
          "processing_speed = 1\n[tracked_crusher]\nprocessing_speed = 0.5\n",
          "3 3 2 0.5 2 1 1 2 1 1", invalid=True)
    check("[tracked_crusher]\nprocessing_speed = 0.49999999999999994\n", defaults, invalid=True)
    check("[gmm_mega_crusher]\nprocessing_speed = 0.49999999999999994\nrock_yield = 3.01\n",
          defaults, invalid=True)

print("macOS settings tests passed")
