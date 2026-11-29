"""FAT12 root-file media helpers from the existing NT guest rig."""
import os
import struct
import sys

SECTOR = 512
SECTORS = 2880
RESERVED = 1
FATS = 2
FAT_SECTORS = 9
ROOT_ENTRIES = 224
PER_CLUSTER = 1
ROOT_START = RESERVED + FATS * FAT_SECTORS          # 19
ROOT_SECTORS = ROOT_ENTRIES * 32 // SECTOR          # 14
DATA_START = ROOT_START + ROOT_SECTORS              # 33


def name83(path):
    base = os.path.basename(path).upper()
    stem, _, ext = base.partition(".")
    if not stem or len(stem) > 8 or len(ext) > 3:
        raise ValueError("not an 8.3 name: " + base)
    return stem.ljust(8).encode("ascii") + ext.ljust(3).encode("ascii")


def boot_sector(label):
    b = bytearray(SECTOR)
    b[0:3] = b"\xEB\x3C\x90"
    b[3:11] = b"MSWIN4.1"
    struct.pack_into("<HBHBHHBHHHII", b, 11, SECTOR, PER_CLUSTER, RESERVED, FATS,
                     ROOT_ENTRIES, SECTORS, 0xF0, FAT_SECTORS, 18, 2, 0, 0)
    struct.pack_into("<BBBI", b, 36, 0, 0, 0x29, 0x4C445431)
    b[43:54] = label.upper().ljust(11)[:11].encode("ascii")
    b[54:62] = b"FAT12   "
    # Not bootable: a short message loop for a BIOS that boots it anyway.
    b[62:64] = b"\xEB\xFE"
    b[510:512] = b"\x55\xAA"
    return b


def make(image, files, label="LDTEST"):
    img = bytearray(SECTOR * SECTORS)
    img[0:SECTOR] = boot_sector(label)
    fat = [0xFF0, 0xFFF]
    root = bytearray(ROOT_SECTORS * SECTOR)
    vol = label.upper().ljust(11)[:11].encode("ascii")
    root[0:11] = vol
    root[11] = 0x08
    slot = 1
    cluster = 2
    for path in files:
        data = open(path, "rb").read()
        n = (len(data) + SECTOR - 1) // SECTOR
        first = cluster if n else 0
        for i in range(n):
            fat.append(cluster + 1 if i < n - 1 else 0xFFF)
            off = (DATA_START + cluster - 2) * SECTOR
            img[off:off + SECTOR] = data[i * SECTOR:(i + 1) * SECTOR].ljust(SECTOR, b"\0")
            cluster += 1
        e = bytearray(32)
        e[0:11] = name83(path)
        e[11] = 0x20
        # A fixed time stamp, so that the image depends on the files alone.
        struct.pack_into("<HHHI", e, 22, 12 << 11, (15 << 9) | (1 << 5) | 1, first, len(data))
        root[slot * 32:(slot + 1) * 32] = e
        slot += 1
    if cluster - 2 > SECTORS - DATA_START:
        raise ValueError("files do not fit")
    fatb = bytearray(FAT_SECTORS * SECTOR)
    for i in range(0, len(fat), 2):
        a = fat[i]
        b = fat[i + 1] if i + 1 < len(fat) else 0
        o = i * 3 // 2
        fatb[o] = a & 0xFF
        fatb[o + 1] = ((a >> 8) & 0x0F) | ((b & 0x0F) << 4)
        fatb[o + 2] = (b >> 4) & 0xFF
    for k in range(FATS):
        o = (RESERVED + k * FAT_SECTORS) * SECTOR
        img[o:o + len(fatb)] = fatb
    o = ROOT_START * SECTOR
    img[o:o + len(root)] = root
    open(image, "wb").write(img)


def _fat_next(img, c):
    o = RESERVED * SECTOR + c * 3 // 2
    v = img[o] | (img[o + 1] << 8)
    return (v >> 4) if c & 1 else (v & 0xFFF)


def entries(image):
    img = open(image, "rb").read()
    out = []
    for i in range(ROOT_ENTRIES):
        e = img[ROOT_START * SECTOR + i * 32:ROOT_START * SECTOR + (i + 1) * 32]
        if e[0] == 0:
            break
        if e[0] == 0xE5 or e[11] & 0x08 or e[11] == 0x0F:
            continue
        stem = e[0:8].decode("ascii", "replace").rstrip()
        ext = e[8:11].decode("ascii", "replace").rstrip()
        first, size = struct.unpack_from("<HI", e, 26)
        out.append((stem + ("." + ext if ext else ""), first, size, e[11]))
    return img, out


def get(image, name):
    img, ents = entries(image)
    for n, first, size, _ in ents:
        if n.upper() == name.upper():
            data = bytearray()
            c = first
            while 2 <= c < 0xFF8 and len(data) < size:
                o = (DATA_START + c - 2) * SECTOR
                data += img[o:o + SECTOR]
                c = _fat_next(img, c)
            return bytes(data[:size])
    raise KeyError(name)
