"""Smoke-test Titan against the supported Dirt Town macOS build."""
import argparse, hashlib, os, platform, shutil, subprocess, tempfile
from pathlib import Path

SHA256 = "d0f3514eacdf82b1f18f396dafa2279f676096b360fa759e8c6e7d7367d93a00"
STEP_SHA256 = "640b353489305f82938a8b758f35d25c8bb57a34cbe63e336583a9453f5b178f"
TUNING = "Titan: Workshop step tuning smoke passed"
READY = "Titan: ready for Dirt Town 25c710534b58"
CALLBACKS = "Titan: ARM64 callbacks installed"
VERSION = "Dirt Town 0.2.0 (25c710534b58)"
checkout = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--game", type=Path, required=True, help="Installed game directory")
args = parser.parse_args()
if platform.system() != "Darwin" or platform.machine() != "arm64":
    parser.error("requires ARM64 macOS")
game = args.game.resolve()
exe, steam, data = (game / name for name in ("Dirt Town", "libsteam_api.dylib", "data.pack"))
dylib = checkout / "build/mac/titan.dylib"
for path in (exe, steam, data, dylib):
    if not path.is_file():
        parser.error(f"required file not found: {path}")

with tempfile.TemporaryDirectory(prefix="dirt-town-mac-") as tmp:
    root = Path(tmp)
    staged = root / "Dirt Town"
    shutil.copy2(exe, staged)
    shutil.copy2(steam, root / steam.name)
    shutil.copy2(dylib, root / dylib.name)
    (root / data.name).symlink_to(data)
    digest = hashlib.sha256(staged.read_bytes()).hexdigest()
    if digest != SHA256:
        parser.error(f"unsupported staged executable SHA-256: {digest} (expected {SHA256})")
    home = root / "home"
    home.mkdir()
    env = {k: v for k, v in os.environ.items() if not k.startswith("DYLD_")}
    workshop = root / "workshop"
    workshop.mkdir()
    source = os.environ.get("DIRT_TOWN_WORKSHOP")
    if source:
        for name in ("3858541653/xr_step.luau", "3857457528/step.luau", "3857457528/render.luau"):
            installed = Path(source) / name
            if installed.is_file():
                destination = workshop / name
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(installed, destination)
    step = workshop / "3858541653/xr_step.luau"
    recognized = step.is_file() and hashlib.sha256(step.read_bytes()).hexdigest() == STEP_SHA256
    env.update(HOME=str(home), CFFIXED_USER_HOME=str(home),
               DIRT_TOWN_WORKSHOP=str(workshop),
               DIRT_TOWN_CRUSHER_CONFIG=str(root / "mac_crushers.toml"),
               DYLD_INSERT_LIBRARIES=str(root / dylib.name))

    def run(name):
        try:
            return subprocess.run([str(root / name), "--version"], cwd=root, env=env,
                                  stdin=subprocess.DEVNULL, capture_output=True, text=True,
                                  errors="replace", timeout=30)
        except (OSError, subprocess.TimeoutExpired) as error:
            raise SystemExit(f"{name} --version failed: {error}") from error

    def check(name, result, marker, forbidden=()):
        details = (f"{name} --version: exit {result.returncode}\n"
                   f"stdout:\n{result.stdout[-2000:]}\nstderr:\n{result.stderr[-4000:]}")
        if result.returncode != 0:
            raise SystemExit(f"unexpected exit status\n{details}")
        if VERSION not in result.stdout:
            raise SystemExit(f"missing game version {VERSION!r}\n{details}")
        if marker not in result.stderr:
            raise SystemExit(f"missing stderr marker {marker!r}\n{details}")
        for unwanted in forbidden:
            if unwanted in result.stderr:
                raise SystemExit(f"unexpected stderr marker {unwanted!r}\n{details}")

    result = run("Dirt Town")
    check("Dirt Town", result, READY)
    check("Dirt Town", result, "Titan: embedded Luau VM passed")
    check("Dirt Town", result, CALLBACKS)
    if recognized:
        check("Dirt Town", result, TUNING)
    shutil.copy2(staged, root / "Unrecognized")
    rejected = run("Unrecognized")
    check("Unrecognized", rejected, "Titan: unsupported executable; bootstrap disabled", (READY, CALLBACKS))
    print(READY)
    print(TUNING if recognized else "Titan: Workshop step tuning not checked (missing or unrecognized source)")
