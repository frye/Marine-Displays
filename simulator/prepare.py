"""Download the pinned browser runtime; firmware and saved state stay local."""
import hashlib
import io
import tarfile
import urllib.request
from pathlib import Path

VERSION = "1.3.0"
SHA256 = "04c1dd3e394234fd932561dabf78002cfbbfad9bb4a681cb20807be28eff7845"
ROOT = Path(__file__).resolve().parent


def main():
    url = f"https://github.com/espressif/esp-emulator/releases/download/v{VERSION}/esp-emu-{VERSION}-wasm.tar.gz"
    print(f"Downloading ESP-EMU {VERSION}")
    request = urllib.request.Request(url, headers={"User-Agent": "Marine-Displays simulator"})
    with urllib.request.urlopen(request, timeout=60) as response:
        archive = response.read(16 * 1024 * 1024 + 1)
    if hashlib.sha256(archive).hexdigest() != SHA256:
        raise RuntimeError("ESP-EMU archive checksum mismatch; nothing extracted")
    destination = ROOT / ".runtime"
    destination.mkdir(exist_ok=True)
    prefix = f"esp-emu-{VERSION}-wasm/www/"
    with tarfile.open(fileobj=io.BytesIO(archive), mode="r:gz") as bundle:
        for member in bundle.getmembers():
            if not member.isfile() or not member.name.startswith(prefix):
                continue
            relative = Path(member.name.removeprefix(prefix))
            if not (relative.parts[0] in ("pkg", "vendor") or relative.name == "package.json"):
                continue
            target = (destination / relative).resolve()
            if not target.is_relative_to(destination.resolve()) or member.size > 64 * 1024 * 1024:
                raise RuntimeError("Invalid runtime archive path or size")
            target.parent.mkdir(parents=True, exist_ok=True)
            with bundle.extractfile(member) as source:
                target.write_bytes(source.read())
    print("Runtime ready. Start server.py with a normal merged NMEA firmware image.")


if __name__ == "__main__":
    main()
