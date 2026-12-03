#!/usr/bin/env python3
"""Build OpenOSC and collect the versioned release assets."""

import argparse
import csv
from hashlib import sha256
import json
import os
from pathlib import Path
import re
from shutil import copyfile
import struct
import subprocess
from tempfile import TemporaryDirectory
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo
import zlib

import bin_to_ztk
import board_config
import i18n
import package_image

ROOT = Path(__file__).resolve().parents[1]
ESP = ROOT / "src/esp32c3"
ESP_BUILD = ESP / ".pio/build"
OUTPUT = ROOT / "build/esp32c3"
RECOVERY = "esp32c3-recovery"
APP = "esp32c3-supermini"
PANEL_APP = "esp32c3-supermini-panel"
STM32_BUILDS = (
    ("zt703s", "recovery", "firmware"),
    ("zt706s", "zt706s_recovery", "zt706s_firmware"),
)


def partitions():
    with (ESP / "partitions.csv").open(encoding="ascii") as stream:
        rows = csv.reader(line for line in stream if line.strip() and not line.lstrip().startswith("#"))
        return {row[0].strip(): (int(row[3], 0), int(row[4], 0)) for row in rows}


def ota_selection(size):
    # esp_ota_select_entry_t. Slot 0 starts at sequence 1 and state ESP_OTA_IMG_VALID.
    seq = struct.pack("<I", 1)
    crc = zlib.crc32(seq, 0xFFFFFFFF)
    entry = seq + b"\xff" * 20 + struct.pack("<II", 2, crc)
    return entry.ljust(size, b"\xff")


def esp_image(path, version):
    image = path.read_bytes()
    # esp_app_desc_t follows the 24-byte image header and the 8-byte segment header.
    descriptor = image[32:80]
    if image[:1] != b"\xe9" or len(descriptor) != 48 or descriptor[:4] != struct.pack("<I", 0xABCD5432):
        raise ValueError(f"{path} has no ESP application descriptor")
    embedded = descriptor[16:48].split(b"\0", 1)[0]
    if embedded != version.encode("ascii"):
        raise ValueError(f"{path} has version {embedded!r}, expected {version}")
    return image


def package(build, output, version, app_environment=APP):
    layout = partitions()
    app = esp_image(build / app_environment / "firmware.bin", version)
    recovery = esp_image(build / RECOVERY / "firmware.bin", version)
    table = (build / RECOVERY / "partitions.bin").read_bytes()
    if table != (build / app_environment / "partitions.bin").read_bytes():
        raise RuntimeError("The two ESP32-C3 builds used different partition tables")
    regions = [
        (0x0000, 0x8000, (build / RECOVERY / "bootloader.bin").read_bytes()),
        (0x8000, 0x1000, table),
        (*layout["otadata"], ota_selection(layout["otadata"][1])),
        (*layout["factory"], recovery),
        (*layout["companion"], app),
    ]
    merged = bytearray()
    for offset, capacity, data in regions:
        if len(merged) > offset or len(data) > capacity:
            raise RuntimeError(f"ESP32-C3 image does not fit the region at 0x{offset:x}")
        merged.extend(b"\xff" * (offset - len(merged)))
        merged.extend(data)
    output.mkdir(parents=True, exist_ok=True)
    ota = output / "OpenOSC-Companion-ESP32-C3.bin"
    web_recovery = output / "OpenOSC-Companion-ESP32-C3-Recovery.bin"
    usb = output / "OpenOSC-Companion-ESP32-C3-USB.bin"
    ota.write_bytes(app)
    web_recovery.write_bytes(recovery)
    usb.write_bytes(merged)
    for path in (ota, web_recovery, usb):
        print(f"{path.relative_to(ROOT)} ({path.stat().st_size} bytes)")
    return usb, ota, web_recovery


def zip_file(archive, name, data):
    # Timestamp-independent ZIP entries so identical inputs have identical checksums.
    archive.writestr(ZipInfo(name), data, compress_type=ZIP_DEFLATED)


def build_stm32(version, staged):
    # Reuse objects between languages while keeping release builds out of the normal .pio/build.
    with TemporaryDirectory(prefix="stm32-release-", dir=ROOT / "build") as directory, \
         ZipFile(staged / f"OpenOSC-Localized-Firmware-v{version}.zip", "w") as translations:
        build = Path(directory)
        for locale in i18n.load():
            english_only = locale.code == "en"
            environments = [env for _, recovery, firmware in STM32_BUILDS
                            for env in ((recovery, firmware) if english_only else (firmware,))]
            command = ["pio", "run"] + [arg for env in environments for arg in ("-e", env)]
            environment = {**os.environ, "PLATFORMIO_BUILD_DIR": directory, "OPENOSC_RELEASE_LANGUAGE": locale.code}
            print(f"Building {locale.code if english_only else 'en+' + locale.code}", flush=True)
            subprocess.run(command, cwd=ROOT, env=environment, check=True)

            for board_id, recovery_env, firmware_env in STM32_BUILDS:
                board = board_config.load(board_id)
                firmware = build / firmware_env / package_image.image_name(board)
                data = firmware.read_bytes()
                _, resources = package_image.unbundle(data, board)
                if bool(resources) == english_only:
                    raise ValueError(f"Unexpected font resources for {board.name}/{locale.code}")
                if english_only:
                    recovery = build / recovery_env / bin_to_ztk.MODELS[str(board.model)].filename
                    copyfile(recovery, staged / f"{recovery.stem}-v{version}.ZTK")
                    (staged / f"{firmware.stem}-v{version}.OSC").write_bytes(data)
                else:
                    zip_file(translations, f"{firmware.stem}-v{version}-en-{locale.code}.OSC", data)


def esp_members(version, esp_images):
    usb, ota, recovery = esp_images
    return (
        (usb, f"esp32c3-addon-v{version}.bin"),
        (ota, f"esp32c3-addon-app-v{version}.bin"),
        (recovery, f"esp32c3-addon-recovery-v{version}.bin"),
    )


def stage_release(version, esp_images, release):
    output = release / "assets"
    output.mkdir(parents=True, exist_ok=True)
    members = esp_members(version, esp_images)
    with TemporaryDirectory(prefix=".staging-", dir=release) as directory:
        staged = Path(directory)
        build_stm32(version, staged)
        with ZipFile(staged / f"OpenOSC-ESP32-C3-v{version}.zip", "w") as archive:
            for source, name in members:
                zip_file(archive, name, source.read_bytes())

        files = sorted(staged.iterdir())
        legacy = {name for _, name in members}
        unexpected = {path.name for path in output.iterdir()} - {path.name for path in files} - legacy
        if unexpected:
            raise ValueError(f"Unexpected files in {output}: {', '.join(sorted(unexpected))}. Use --release-dir for a separate build.")
        checksums = [f"{sha256(path.read_bytes()).hexdigest()}  {path.name}\n" for path in files]
        manifest = staged / "SHA256SUMS"
        manifest.write_text("".join(checksums), encoding="ascii")
        for path in files:
            destination = output / path.name
            path.replace(destination)
            print(destination)
        # Releases before the ZIP layout staged these same generated images individually.
        for name in legacy:
            (output / name).unlink(missing_ok=True)
        manifest.replace(release / "SHA256SUMS")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--esp32-only", action="store_true", help="Build and package only the ESP32-C3 companion")
    parser.add_argument("--panel", action="store_true", help="Include the OpenOSC Panel bundle in the ESP32-C3 companion")
    parser.add_argument("--release-dir", type=Path, help="Stage release assets here instead of build/releases/vX.Y.Z")
    options = parser.parse_args()
    version = (ROOT / "VERSION").read_text(encoding="ascii").strip()
    if not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version):
        parser.error("VERSION must have the form MAJOR.MINOR.PATCH")
    esp_only = options.esp32_only
    app_environment = PANEL_APP if options.panel else APP
    output = OUTPUT / "panel" if options.panel else OUTPUT
    if options.panel:
        panel = ROOT / "private/openosc-panel"
        if not (panel / "package.json").is_file():
            parser.error("place an OpenOSC Panel checkout with build:bundle in private/openosc-panel first")
        subprocess.run(["npm", "ci"], cwd=panel, check=True)
        subprocess.run(["npm", "run", "build:bundle"], cwd=panel, check=True)
    for environment in (app_environment, RECOVERY):
        build = ESP_BUILD / environment
        description = build / "project_description.json"
        # PlatformIO reuses its CMake results when only the shared VERSION file changes.
        if description.is_file() and json.loads(description.read_text(encoding="utf-8")).get("project_version") != version:
            (build / "CMakeCache.txt").unlink(missing_ok=True)
    subprocess.run(["pio", "run", "-d", str(ESP), "-e", app_environment, "-e", RECOVERY], cwd=ROOT, check=True)
    esp_images = package(ESP_BUILD, output, version, app_environment)
    if not esp_only:
        release = options.release_dir or ROOT / "build/releases" / f"v{version}"
        stage_release(version, esp_images, release.resolve())


if __name__ == "__main__":
    main()
