"""Evaluate the RDC NVMe driver for Windows 3.4 plain leg."""
from dataclasses import dataclass
import re

NAME = "NVMe Storage Controller (RDC)"
VERSION = "3.4.0.0"


@dataclass(frozen=True)
class Leg:
    name: str
    family: str
    machine: str
    cpu: str
    memory: int
    arch: str = "i386"
    layout: str = "qwerty"
    disks: bool = False
    smp: int = 1

    @property
    def images(self):
        if self.family == "legacy":
            return {"SYS": "NT/floppy/nvmewin.sys"}
        if self.family == "9x":
            return {"SYS": "9X/NVMEWIN.MPD", "VSD": "9X/NVMEWVSD.VXD"}
        return {"SYS": f"2KXP/{self.arch}/nvmewin.sys"}

    @property
    def bytes(self):
        return (64 if self.family == "9x" else 256) * 1024**2


LEGS = {
    "nt351": Leg("NT 3.51", "legacy", "pc", "pentium,-apic", 64),
    "nt4": Leg("NT 4.0", "legacy", "pc", "pentium", 64),
    "w2k": Leg("Windows 2000 SP4", "pnp", "q35", "pentium3", 512),
    "xp": Leg("Windows XP SP3 x86", "pnp", "q35", "pentium3", 1024, layout="dvorak", disks=True, smp=2),
    "xp64": Leg("Windows XP SP2 x64", "pnp", "q35", "qemu64", 2048, "amd64", "dvorak", True, 2),
    "w2k3": Leg("Windows Server 2003 x86", "pnp", "q35", "pentium3", 1024, disks=True),
    "98se": Leg("Windows 98 SE", "9x", "pc", "pentium3", 128),
    "me": Leg("Windows ME", "9x", "pc", "pentium3", 128),
}
PHASES = ("write", "warm", "cold")


def markers(serial, phase, key):
    prefix = f"NV {phase} {key} "
    return [line.strip()[len(prefix):] for line in serial.splitlines()
            if line.strip().startswith(prefix)]


def nvmewin_startup_errors(serial):
    """Return System error records whose source or insertion names nvmewin."""
    driver = re.compile(r"(?<![\w.-])nvmewin(?:\.sys)?(?![\w.-])", re.IGNORECASE)
    return [event for event in markers(serial, "scm", "EVENT") if driver.search(event)]


def checks(leg, serial, events, hashes, *, restored=False):
    """Return the check name, state (True/False/None), and observed reading."""
    out = []

    def exact(name, values, expected):
        out.append((name, all(v == expected for v in values) if values else None,
                    ", ".join(values) if values else "missing evidence"))

    def event(name):
        state = events.get(name)
        out.append((name, state, "observed" if state else "missing transition"))

    if leg.family == "9x":
        exact("stage", markers(serial, "stage", "END"), "ok")
    else:
        rc = markers(serial, "install", "RC")
        out.append(("install", all(value in ("0", "3") for value in rc) if rc else None,
                    ", ".join(rc) if rc else "missing install result"))
        if leg.family == "legacy":
            exact("scsi-adapter-name", markers(serial, "install", "NAME"), NAME)
    if leg == LEGS["nt351"]:
        startup_errors = nvmewin_startup_errors(serial)
        if startup_errors:
            out.append(("nvmewin-startup", False, "; ".join(startup_errors)))
    if leg.disks:
        exact("partition-format", markers(serial, "format", "END"), "ok")
    if leg.family == "9x":
        event("install-restart-repower")
        event("restart-repower")
    else:
        event("warm-reset")
    if not restored:
        event("cold-power-off")
    for phase in PHASES:
        label = phase
        # The shipped guest helper uses the same wire markers and filenames.
        if leg.family == "9x" and phase == "warm":
            label = "restart-repower"
        elif leg.family == "9x" and restored and phase == "cold":
            label = "restored"
        exact(f"{label}-complete", markers(serial, phase, "END"), "ok")
        exact(f"{label}-match", markers(serial, phase, "MATCH"), str(leg.bytes))
        if phase == "write":
            exact("write-bytes", markers(serial, phase, "WRITE"), str(leg.bytes))
        elif markers(serial, phase, "WRITE"):
            out.append((f"{label}-read-only", False, "unexpected write"))
        if leg.family != "legacy":
            exact(f"{label}-name", markers(serial, phase, "NAME"), NAME)
        exact(f"{label}-binding", [s.lower() for s in markers(serial, phase, "BIND")],
              "nvmewin.mpd" if leg.family == "9x" else "nvmewin")
        versions = markers(serial, phase, "REGVER")
        if leg.family == "9x" and not versions:
            inf = markers(serial, phase, "INFVER")
            versions = [v.split(",")[-1].strip() for v in inf]
        if leg.family == "9x" or versions:
            exact(f"{label}-installed-version", versions, VERSION)
        if leg.family != "9x":
            exact(f"{label}-file-version", markers(serial, phase, "FILEVER"), VERSION)
        for tag, manifest_path in leg.images.items():
            exact(f"{label}-{tag.lower()}-sha256", markers(serial, phase, tag + "SHA"), hashes[manifest_path])
    return out


def verdict(readings):
    missing = [name for name, passed, _ in readings if passed is not True]
    if any(passed is False for _, passed, _ in readings):
        return "FAIL", missing
    return ("INCOMPLETE", missing) if missing else ("PASS", [])
