#!/usr/bin/env python3
"""Desktop emulator for the multimeter and scope screens on Linux with X11.
Builds with gcc, g++ and the libX11 development headers, including for headless use.
It uses the firmware's views and the same source lists as scripts/test_ui_screens.py.
The preview does not display or validate the device's external BMP icons.

  python3 scripts/emulator.py                           # build and open the window
  python3 scripts/emulator.py --dump-theme my.json      # write the stock theme.json to start from
  python3 scripts/emulator.py --theme my.json           # use my.json, reloaded every time it is saved
  python3 scripts/emulator.py --script m,h --shot a.png # headless: apply keys, write the screen, no window

Keys: m scope/meter, F1-F4 (or 1-4) meter function, Up/Down value (scope: CH1 frequency), o OL,
h HOLD, d meter display, f digits face, b bar graph, a statistics (both off: large reading),
l language, t reload theme, s screenshot (build/emulator/shots), q quit.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import fcntl
from functools import cache
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import cmsis_dsp  # noqa: E402
import ui_sources  # noqa: E402

BUILD = ROOT / "build/emulator"
FLAGS = ["-O1", "-g", "-DLV_CONF_INCLUDE_SIMPLE=1", "-DOPENOSC_BOARD=703", "-DOPENOSC_TEXT_DIAGNOSTICS=1",
         "-Itest/support", "-Ivendor/lvgl", "-Iinclude", "-Ivendor/arduinojson/src", f"-I{cmsis_dsp.INCLUDE}",
         "-Ivendor/cmsis", *[f"-D{d}" for d in cmsis_dsp.DEFINES]]
CC = ["gcc", "-std=c99", *FLAGS]
CXX = ["g++", "-std=c++17", "-Wall", "-Wextra", *FLAGS]

# theme.json: the firmware's parser, encoder and migration, and the JSON helpers they use.
THEME = ["src/settings/theme_parser.cpp", "src/settings/theme_json.cpp", "src/settings/theme_migration.cpp",
         "src/settings/json_workspace.cpp", "src/settings/json_input.cpp", "src/settings/plot_json.cpp",
         "src/settings/plot_parser.cpp"]


@cache
def dependency_time(name):
    path = re.sub(r"\\(.)", r"\1", name).replace("$$", "$")
    try:
        return os.stat(os.path.join(ROOT, path)).st_mtime_ns
    except FileNotFoundError:
        return None


def plan_object(command, source):
    """Locate an object and decide if its source, headers or compile flags changed."""
    source = Path(source) if Path(source).is_absolute() else ROOT / source
    output = BUILD / "objects" / source.relative_to(ROOT).with_suffix(".o")
    depends, stamp = output.with_suffix(".d"), output.with_suffix(".cmd")
    digest = hashlib.sha256("\0".join(command).encode()).hexdigest()
    if output.exists() and depends.exists() and stamp.exists() and stamp.read_text() == digest:
        built = output.stat().st_mtime_ns
        dependencies = depends.read_text().replace("\\\n", " ").split(":", 1)[1]
        inputs = re.findall(r"(?:\\.|[^\s\\])+", dependencies)
        if all((changed := dependency_time(name)) is not None and changed <= built for name in inputs):
            return output, None
    return output, (command, source, output, depends, stamp, digest)


def compile_object(job):
    command, source, output, depends, stamp, digest = job
    output.parent.mkdir(parents=True, exist_ok=True)
    stamp.unlink(missing_ok=True)
    subprocess.run([*command, "-MMD", "-MF", str(depends), "-c", str(source), "-o", str(output)], cwd=ROOT, check=True)
    stamp.write_text(digest)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--theme", help="theme.json to use; reloaded whenever the file is saved")
    output = parser.add_mutually_exclusive_group()
    output.add_argument("--dump-theme", help="write the stock theme.json to this path and exit")
    parser.add_argument("--script", help="comma-separated keys to apply headless")
    output.add_argument("--shot", help="write the screen to this PNG after --script, without a window")
    args = parser.parse_args(argv)
    if args.script is not None and not args.shot:
        parser.error("--script requires --shot")
    if args.dump_theme and args.theme:
        parser.error("--dump-theme writes the stock theme and cannot be combined with --theme")
    c_sources = ui_sources.lvgl(ROOT) + list(cmsis_dsp.SOURCES)
    cpp_sources = ([ROOT / "tools/emulator/main.cpp"] + ui_sources.ui(ROOT) + ui_sources.COMMON + ui_sources.RESULTS
                   + [s for s in THEME if s not in ui_sources.COMMON])
    BUILD.mkdir(parents=True, exist_ok=True)
    binary = BUILD / "emulator"
    with (BUILD / "build.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        dependency_time.cache_clear()
        plans = [plan_object(command, source) for command, sources in ((CC, c_sources), (CXX, cpp_sources))
                 for source in sources]
        with ThreadPoolExecutor() as pool:
            list(pool.map(compile_object, (job for _, job in plans if job)))
        objects = [output for output, _ in plans]
        linked = binary.with_suffix(".tmp")
        subprocess.run([*CXX, *map(str, objects), "-lX11", "-lm", "-o", str(linked)], cwd=ROOT, check=True)
        linked.replace(binary)
    shots = BUILD / "shots"
    shots.mkdir(parents=True, exist_ok=True)
    command = [str(binary), "--shots", str(shots)]
    if args.dump_theme:
        command += ["--dump-theme", str(Path(args.dump_theme).resolve())]
    if args.theme:
        command += ["--theme", str(Path(args.theme).resolve())]
    if args.shot:
        command += ["--script", args.script or "", "--shot", str(Path(args.shot).resolve())]
    return subprocess.run(command, cwd=ROOT).returncode


if __name__ == "__main__":
    sys.exit(main())
