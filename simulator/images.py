import csv
import hashlib
import struct
import tempfile
import zipfile
from pathlib import Path

FLASH_SIZE = 16 * 1024 * 1024
SD_SIZE = 16 * 1024 * 1024
SSID = "MarineSimulator"
PASSWORD = "simulator-only"


def partitions(image):
    if len(image) < 0x9000 or image[0] != 0xE9:
        raise ValueError("Select an offset-zero merged ESP32-S3 flash image, not an OTA binary")
    if struct.unpack_from("<H", image, 12)[0] != 9:
        raise ValueError("The merged bootloader must target ESP32-S3")
    result = {}
    for offset in range(0x8000, 0x9000, 32):
        magic, kind, subtype, start, size, label, _ = struct.unpack_from("<HBBII16sI", image, offset)
        if magic != 0x50AA:
            break
        try:
            name = label.split(b"\0", 1)[0].decode("ascii")
        except UnicodeDecodeError as error:
            raise ValueError("Invalid partition label") from error
        if not size or start < 0x9000 or start + size > FLASH_SIZE:
            raise ValueError(f"Invalid partition: {name}")
        if name in result or any(start < offset + length and offset < start + size
                                 for _, _, offset, length in result.values()):
            raise ValueError(f"Duplicate or overlapping partition: {name}")
        result[name] = (kind, subtype, start, size)
    if "nvs" not in result or "app0" not in result:
        raise ValueError("Image must have nvs and app0 partitions")
    kind, subtype, start, size = result["nvs"]
    if (kind, subtype) != (1, 2) or start % 4096 or size % 4096 or size < 0x3000:
        raise ValueError("Invalid NVS partition type, alignment or size")
    app = result["app0"]
    if app[0] != 0 or app[2] >= len(image) or image[app[2]] != 0xE9:
        raise ValueError("Image does not contain its app0 application")
    return result


def validate_knob_image(image):
    if len(image) > FLASH_SIZE:
        raise ValueError("Knob flash images must not exceed 16 MiB")
    partitions(image)
    return image


def load_knob_stock(path):
    """Read the S3 half of the official stock bundle without extracting it."""
    try:
        with zipfile.ZipFile(path) as archive:
            candidates = [entry for entry in archive.infolist()
                          if Path(entry.filename).name == "WX-ESP32S3-KNOB_V1.2.bin"]
            if len(candidates) != 1 or candidates[0].file_size > FLASH_SIZE:
                raise ValueError("Expected one WX-ESP32S3-KNOB_V1.2.bin in the Waveshare ZIP")
            image = archive.read(candidates[0])
    except zipfile.BadZipFile as error:
        raise ValueError(f"Invalid Waveshare firmware ZIP: {error}") from error
    return validate_knob_image(image)


def load_knob_firmware(path):
    with path.open("rb") as stream:
        return validate_knob_image(stream.read(FLASH_SIZE + 1))


def make_nvs(size, board=3):
    from esp_idf_nvs_partition_gen import nvs_partition_gen

    with tempfile.TemporaryDirectory() as directory:
        directory = Path(directory)
        source, target = directory / "settings.csv", directory / "nvs.bin"
        rows = [
            ("key", "type", "encoding", "value"),
            ("settings", "namespace", "", ""),
            ("ssid", "data", "string", SSID),
            ("password", "data", "string", PASSWORD),
            ("board_ver", "data", "u8", int(board == 4)),
            ("wifi_wait", "data", "u16", 5),
            ("n2kgw", "namespace", "", ""),
            ("use_wifi", "data", "u8", 1),
            ("fmt", "data", "u8", 0),
            ("udp", "data", "u8", 0),
            ("host", "data", "string", "192.168.4.1"),
            ("port", "data", "u16", 10110),
        ]
        with source.open("w", newline="", encoding="ascii") as stream:
            csv.writer(stream).writerows(rows)
        from argparse import Namespace
        nvs_partition_gen.generate(Namespace(
            input=str(source), output=target.name, size=hex(size), version=2,
            outdir=str(directory),
        ))
        return target.read_bytes()


def prepare_flash(image, previous=None, board=3, reset=False):
    if len(image) > FLASH_SIZE:
        raise ValueError("Flash images must not exceed 16 MiB")
    layout = partitions(image)
    _, _, start, size = layout["nvs"]
    flash = bytearray(b"\xff" * FLASH_SIZE)
    flash[:len(image)] = image
    if previous is not None and not reset:
        old = partitions(previous)
        if old != layout:
            raise ValueError("Partition layout changed; explicitly reset settings before importing")
        flash[start:start + size] = previous[start:start + size]
        # Preserve firmware-owned files without replacing the new application.
        if "spiffs" in layout:
            _, _, fs_start, fs_size = layout["spiffs"]
            flash[fs_start:fs_start + fs_size] = previous[fs_start:fs_start + fs_size]
    else:
        flash[start:start + size] = make_nvs(size, board)
    app_start, app_size = layout["app0"][2:]
    application = flash[app_start:app_start + app_size]
    return bytes(flash), hashlib.sha256(application).hexdigest()


def create_sd(path):
    from pyfatfs.PyFat import PyFat
    path = Path(path)
    path.touch(exist_ok=False)
    card = PyFat()
    try:
        card.mkfs(str(path), fat_type=PyFat.FAT_TYPE_FAT16, size=SD_SIZE, label="MARINE SIM")
    finally:
        card.close()
