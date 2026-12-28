"""Runs every automatic test. Build compAInion in Release first.

    python tools/run_tests.py              everything except the installer's tests
    python tools/run_tests.py --setup      the installer's tests as well (builds the installer; opens hidden windows)
    python tools/run_tests.py dictation    only the tests with "dictation" in their name

--build names another build folder. The Python tests use the voice chat environment that Setup.cmd (Setup.command on
a Mac) creates when there is one; choose another Python with --python. The tests with "background" in their name open real windows and Chrome,
so they are only run by hand. What only exists on Windows is listed as skipped on a Mac, also inside a test file.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

PROJECT = Path(__file__).resolve().parents[1]
MANUAL = {"test_background_chrome", "test_background_input", "test_setup"}
WINDOWS_ONLY = {"setup": "the installer is only for Windows"}
BUILT = {"test_updates", "test_account", "test_approval_prompt"}  # These run the programs built below.
WINDOWS = sys.platform == "win32"
PROGRAM = ".exe" if WINDOWS else ""
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)


def cmake_of(build):
    """The CMake that made the build folder. Another one, such as an older one on PATH, may not know its generator."""
    for line in (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines():
        if line.startswith("CMAKE_COMMAND:"):
            return line.partition("=")[2]
    return "cmake"


def run(name, command, environment=None, timeout=300):
    started = time.monotonic()
    try:
        result = subprocess.run([str(part) for part in command], cwd=PROJECT, env={**os.environ, **(environment or {})},
                                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                creationflags=NO_WINDOW, timeout=timeout)
        passed, output = result.returncode == 0, result.stdout.decode("utf-8", "replace")
    except (OSError, subprocess.TimeoutExpired) as error:
        passed, output = False, str(error)
    skipped = re.search(r"^OK \(skipped=(\d+)\)|^\S+ skipped ([1-9]\d*)$", output, re.MULTILINE)
    note = f", {skipped[1] or skipped[2]} skipped" if passed and skipped else ""
    print(f"{'ok  ' if passed else 'FAIL'} {name} ({time.monotonic() - started:.1f} s{note})", flush=True)
    if not passed:
        print("     " + "\n     ".join(output.strip().splitlines()[-40:]), flush=True)
    return passed


def main():
    parser = argparse.ArgumentParser(description="Run compAInion's automatic tests.")
    parser.add_argument("name", nargs="?", default="", help="only tests with this in their name")
    parser.add_argument("--build", type=Path, default=PROJECT / "build")
    parser.add_argument("--python", type=Path,
                        default=PROJECT / "build/stt-venv" / ("Scripts/python.exe" if WINDOWS else "bin/python"))
    parser.add_argument("--skip", action="append", default=[], metavar="NAME", help="leave out the test with exactly this name; can be repeated")
    parser.add_argument("--setup", action="store_true", help="also test the installer")
    args = parser.parse_args()
    build = args.build.resolve()
    python = args.python if args.python.is_file() else Path(sys.executable)
    quiet = {"PYTHONDONTWRITEBYTECODE": "1"}

    together = [(file.stem.removeprefix("test_"), [python, file], quiet)
                for file in sorted((PROJECT / "tools").glob("test_*.py")) if file.stem not in MANUAL | BUILT]
    together += [(name, ["node", "--test", PROJECT / f"tools/test_{name}.mjs"], {"VOICE_EXIT_BUILD": str(build)}) for name in ("mcp_client", "locate_on_screen", "voice_exit")]
    together = [test for test in together if args.name in test[0] and test[0] not in args.skip]

    physics = [name for name in ("keyed_motion", "loop_momentum", "character_file") if args.name in name and name not in args.skip]
    viewer = args.name in "smoke_test" and "smoke_test" not in args.skip
    updates = args.name in "updates" and "updates" not in args.skip
    account = args.name in "account" and "account" not in args.skip
    prompt = args.name in "approval_prompt" and "approval_prompt" not in args.skip
    setup = args.setup and args.name in "setup"
    if not WINDOWS:
        setup = False
        for name, reason in WINDOWS_ONLY.items():
            if args.name in name:
                print(f"skip {name} ({reason})", flush=True)
    for name in args.skip:
        print(f"skip {name} (--skip)", flush=True)
    results = []

    targets = ["waifu_tests"] * bool(physics or updates or account or prompt) + ["waifu_setup_test", "waifu_setup_pack"] * setup
    built = True
    if targets:
        if not (build / "CMakeCache.txt").is_file():
            parser.error(f"{build} is not a build folder. Build compAInion first, as the README describes")
        built = run("build the test programs",
                    [cmake_of(build), "--build", build, "--config", "Release", "--target", *targets], timeout=900)
        results.append(built)
    with ThreadPoolExecutor(6) as pool:
        results += pool.map(lambda test: run(*test), together)
    if built:
        results += [run(name, [build / f"tests/Release/{name}_test{PROGRAM}"]) for name in physics]
    if updates and built:
        results.append(run("updates", [sys.executable, PROJECT / "tools/test_updates.py"], {**quiet, "UPDATES_BUILD": str(build)}, timeout=600))
    if account and built:
        results.append(run("account", [sys.executable, PROJECT / "tools/test_account.py"], {**quiet, "ACCOUNT_BUILD": str(build)}))
    if prompt and built:
        results.append(run("approval_prompt", [python, PROJECT / "tools/test_approval_prompt.py"], {**quiet, "APPROVAL_PROMPT_BUILD": str(build)}))
    if viewer:
        # Settings and characters of its own, so the real ones are never touched.
        with tempfile.TemporaryDirectory() as folder:
            release = build / "Release"
            results.append(run("smoke_test", [release / f"compAInion{PROGRAM}", "--smoke-test", release / "assets/CesiumMan.glb"],
                               {"LOCALAPPDATA": folder, "WAIFU_CHARACTER_DIRECTORY": str(Path(folder) / "characters"),
                                "WAIFU_LAUNCH_AGENTS": str(Path(folder) / "agents")}))
    if setup and built:
        results.append(run("setup", [sys.executable, PROJECT / "tools/test_setup.py"],
                           {**quiet, "SETUP_BUILD": str(build / "setup/Release")}, timeout=900))
    if not results:
        parser.error(f"no test has {args.name!r} in its name")
    print(f"{sum(results)} of {len(results)} passed")
    return not all(results)


if __name__ == "__main__":
    sys.exit(main())
