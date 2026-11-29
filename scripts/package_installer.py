"""Update the web installer using the current PlatformIO build."""

import argparse
import json
import os
from pathlib import Path
import shutil
import struct


ROOT = Path(__file__).resolve().parents[1]
FLASH_SIZE = 4 * 1024 * 1024


def partition_entries(image):
    entries = {}
    for position in range(0, len(image), 32):
        magic, _, _, offset, size, name, _ = struct.unpack_from("<HBBII16sI", image, position)
        if magic != 0x50AA:
            break
        name = name.rstrip(b"\0").decode("ascii")
        entries[name] = (offset, size)
    return entries


def package(build, packages):
    web = ROOT / "web"
    manifest = json.loads((web / "manifest.json").read_text(encoding="utf-8"))
    parts = next(build for build in manifest["builds"] if build["chipFamily"] == "ESP32")["parts"]
    sources = {
        "firmware/bootloader.bin": (0x1000, build / "bootloader.bin"),
        "firmware/partitions.bin": (0x8000, build / "partitions.bin"),
        "firmware/boot_app0.bin": (
            0xE000, packages / "framework-arduinoespressif32/tools/partitions/boot_app0.bin"
        ),
        "firmware/cyd-home.bin": (0x10000, build / "firmware.bin"),
    }
    if len(parts) != len(sources) or {part["path"]: part["offset"] for part in parts} != {
        name: offset for name, (offset, _) in sources.items()
    }:
        raise ValueError("The manifest does not match the ESP32 flash layout.")

    boot = sources["firmware/bootloader.bin"][1].read_bytes()
    app = sources["firmware/cyd-home.bin"][1].read_bytes()
    ota = sources["firmware/boot_app0.bin"][1].read_bytes()
    table = sources["firmware/partitions.bin"][1].read_bytes()
    if boot[:1] != b"\xe9" or app[:1] != b"\xe9":
        raise ValueError("The bootloader and app must be ESP32 firmware images.")
    if len(boot) > 0x7000 or len(table) > 0x1000 or len(table) % 32:
        raise ValueError("The bootloader or partition table exceeds its flash region.")

    entries = partition_entries(table)
    if entries.get("nvs") != (0x9000, 0x5000) or entries.get("otadata") != (0xE000, len(ota)):
        raise ValueError("The partition table does not preserve the expected settings and boot data.")
    app_offset, app_size = entries.get("app0", (0, 0))
    if app_offset != 0x10000 or len(app) > app_size:
        raise ValueError("The app image does not fit the declared app partition.")
    end = 0x9000
    for offset, size in sorted(entries.values()):
        if offset < end or offset + size > FLASH_SIZE:
            raise ValueError("The partitions overlap or exceed 4 MB of flash.")
        end = offset + size

    for name, (_, source) in sources.items():
        destination = web / name
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)
    print(f"Packaged CYD Home Hub {manifest['version']} ({len(app):,} app bytes).")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    core = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
    cli.add_argument("--build", type=Path, default=ROOT / ".pio/build/cyd_2432s028")
    cli.add_argument("--packages", type=Path, default=Path(os.environ.get("PLATFORMIO_PACKAGES_DIR", core / "packages")))
    args = cli.parse_args()
    try:
        package(args.build, args.packages)
    except (OSError, ValueError, KeyError, StopIteration, struct.error) as error:
        cli.exit(1, f"Could not prepare installer. {error}\n")
