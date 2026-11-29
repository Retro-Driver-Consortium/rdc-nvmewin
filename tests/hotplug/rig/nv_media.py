"""Release verification and plain-leg FAT16 media."""
import argparse
import hashlib
from pathlib import Path, PurePosixPath
import re
import struct

MANIFEST_ROW = re.compile(r"(\S+)\s+(\d+)\s+([0-9a-f]{64})", re.ASCII)
SECTOR = 512
DATA_SECTORS = 2 * 1024**3 // SECTOR
PART_START = 2048
FAT_SECTORS = 256
ROOT_ENTRIES = 512


def sha256(path):
    with Path(path).open("rb") as stream:
        digest = hashlib.sha256()
        for block in iter(lambda: stream.read(1024**2), b""):
            digest.update(block)
    return digest.hexdigest()


def verify_release(package):
    """Verify the complete inventory before any release file is staged."""
    package = Path(package)
    manifest = (package / "README.txt").read_text(encoding="utf-8")
    title = "RDC NVMe driver for Windows 3.4"
    if manifest.splitlines()[0] != title:
        raise ValueError("wrong release manifest")
    _, heading, table = manifest.partition("Release file list")
    if not heading:
        raise ValueError("release file list is missing")
    hashes = {}
    for line in table.splitlines():
        if not line.strip() or line.startswith("Path "):
            continue
        row = MANIFEST_ROW.fullmatch(line.strip())
        if not row:
            raise ValueError(f"invalid manifest row: {line!r}")
        name, length, digest = row.groups()
        parts = PurePosixPath(name)
        if (parts.is_absolute() or ".." in parts.parts or "\\" in name or ":" in name
                or name in hashes):
            raise ValueError(f"invalid manifest filename: {name}")
        file = package / name
        if file.stat().st_size != int(length) or sha256(file) != digest:
            raise ValueError(f"release manifest mismatch: {name}")
        hashes[name] = digest
    disk_files = {p.relative_to(package).as_posix() for p in package.rglob("*")
                  if p.is_file()} - {"README.txt"}
    if not hashes or hashes.keys() != disk_files:
        raise ValueError("package files differ from the release manifest")
    return hashes


def fat16_disk(path):
    """Create a fresh 2 GiB raw disk with one empty 32 KiB cluster FAT16 volume."""
    label = b"NV34DATA   "
    mbr = bytearray(SECTOR)
    # Nonzero MBR signature. Type 06 is understood by the older NTs as well.
    struct.pack_into("<I", mbr, 440, 0x4E563334)
    mbr[446:454] = bytes((0, 32, 33, 0, 0x06, 254, 255, 255))
    struct.pack_into("<II", mbr, 454, PART_START, DATA_SECTORS - PART_START)
    mbr[510:] = b"\x55\xaa"
    boot = bytearray(SECTOR)
    boot[:11] = b"\xeb\x3c\x90MSDOS5.0"
    struct.pack_into("<HBHBHHBHHHII", boot, 11, SECTOR, 64, 1, 2, ROOT_ENTRIES,
                     0, 0xF8, FAT_SECTORS, 63, 255, PART_START, DATA_SECTORS - PART_START)
    struct.pack_into("<BBBI", boot, 36, 0x80, 0, 0x29, 0x4E563334)
    boot[43:62] = label + b"FAT16   "
    boot[62:64] = b"\xeb\xfe"
    boot[510:] = b"\x55\xaa"
    fat = bytes.fromhex("f8ffffff").ljust(FAT_SECTORS * SECTOR, b"\0")
    root = label + b"\x08" + bytes(20)
    with Path(path).open("xb") as disk:
        disk.truncate(DATA_SECTORS * SECTOR)
        disk.write(mbr)
        disk.seek(PART_START * SECTOR)
        disk.write(boot)
        disk.write(fat)
        disk.write(fat)
        disk.write(root)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("package", type=Path)
    files = verify_release(parser.parse_args().package)
    print(f"Verified {len(files)} release files against SHA-256 manifest")
