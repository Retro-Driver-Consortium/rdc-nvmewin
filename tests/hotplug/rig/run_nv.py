"""Run one headless RDC NVMe 3.4 leg (a) using disposable guest disks."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

import nv_eval as E
from nv_media import DATA_SECTORS, SECTOR, fat16_disk, sha256, verify_release

HERE = Path(__file__).resolve().parent
GUEST = HERE / "guest"
DEBUG_VSD = "9X/NVMEWVSD.VXD"
DEBUG_VSD_SHA = "c664f5c797a9bcf8abc30c5ab64c677db82fa4ee652d544a02323b3124a2dcaf"
NT351_ATAPI_BASE_SHA = "ece7cfbda07969ab9fedfd5c00811a7350cd85123aba67aef100b7fae38414be"
# Inline REG_DWORDs at ControlSet001\Services\atapi\Start in SYSTEM and SYSTEM.ALT
# on the pinned FAT16 base. Select's Current, Default and LastKnownGood all use 001.
NT351_ATAPI_START_OFFSETS = (0x90E6BC, 0x26286BC)
sys.path.insert(0, str(HERE / "vendor"))
import floppy
import qemuguest as q
import screens


class RigFault(RuntimeError):
    pass


class GuestResultTimeout(RigFault):
    pass


class RunDialogUnavailable(RigFault):
    pass


class ShutdownNotReached(RigFault):
    pass


SHUTDOWN_9X_CONTROL = "shutdown-no-nvme"


def package_files(leg):
    if leg.family == "legacy":
        return ["NT/floppy/" + f for f in ("disk1", "oemsetup.inf", "nvmewin.sys", "txtsetup.oem")]
    if leg.family == "9x":
        return ["9X/" + f for f in ("nvmew9x.inf", "NVMEW9X.MPD", "NVMEWVSD.VXD")]
    return ["2KXP/nvmewin.inf", f"2KXP/{leg.arch}/nvmewin.sys", f"2KXP/{leg.arch}/nvmewpp.dll"]


def make_medium(args, work, leg, hashes, extra_package=(), extra_files=(), helper_dir=None):
    """Build a floppy or IDE kit from verified release files and rig helpers."""
    files = []
    for name in [*package_files(leg), *extra_package]:
        source = args.pkg / name
        if name == DEBUG_VSD and getattr(args, "debug_vsd", None):
            source = args.debug_vsd
        target = work / source.name
        shutil.copyfile(source, target)
        if sha256(target) != hashes[name]:
            raise RigFault(f"staged file changed: {name}")
        files.append(target)
    tools = helper_dir if helper_dir is not None else GUEST / "bin" / leg.arch
    gui9 = getattr(args, "gui9", False)
    plain_pnp = getattr(args, "plain_pnp", False)
    if gui9:
        files.append(tools / "nv9run.exe")
    else:
        files += [tools / "nvprobe.exe", GUEST / ("NVLEG9.BAT" if leg.family == "9x" else "NVLEG.CMD")]
    if leg.family == "pnp":
        files.append(tools / ("nvpnp.exe" if plain_pnp else "nvinst.exe"))
    if leg.family == "legacy":
        files.append(tools / "nvoem.exe")
    if args.leg == "nt351":
        files.append(tools / "nvscm.exe")
    if args.leg == "w2k" and not plain_pnp:
        files.append(work / "W2K.TAG")
        files[-1].touch()
    if leg.disks:
        files.append(work / "PART.TXT")
        files[-1].write_bytes(b"create partition primary\r\nassign letter=R\r\n")
    if getattr(args, "ide_kit", False):
        source = work / "kit"
        source.mkdir()
        for file in [*files, *extra_files]:
            shutil.copyfile(file, source / file.name)
        medium = work / "kit.qcow2"
        img_command(args.img, "convert", "-f", "vvfat", "-O", "qcow2", "fat:16:" + str(source), medium)
        return medium
    medium = work / "guest.img"
    floppy.make(medium, [*files, *extra_files], label="NV34KIT")
    return medium


def qemu_args(args, work, leg, tag, attach_nvme):
    options = [
        "-name", f"nvme34t-a-{args.leg}-{tag}",
        "-machine", leg.machine, "-accel", "tcg", "-cpu", leg.cpu,
        "-smp", str(leg.smp), "-m", str(leg.memory), "-vga", "cirrus" if args.leg == "w2k" else "std",
        "-display", "none", "-nic", "none", "-rtc", "base=localtime", "-boot", "order=c,strict=on",
        "-qmp", f"tcp:127.0.0.1:{args.port},server=on,wait=off",
        "-qmp", f"tcp:127.0.0.1:{args.port + 1},server=on,wait=off",
        "-serial", "file:" + str(work / f"serial-{tag}.log"),
        "-drive", f"if=none,id=hd0,format=qcow2,file={work / 'system.qcow2'}",
    ]
    ide_kit = getattr(args, "ide_kit", False)
    if not ide_kit:
        options += ["-drive", f"if=floppy,index=0,format=raw,file={work / 'guest.img'}"]
    if leg.machine == "q35":
        options += ["-global", "q35-pcihost.pci-hole64-size=0", "-device",
                    "piix3-ide,id=pide,bus=pcie.0,addr=0x1e"]
        bus = "pide.0"
    else:
        bus = "ide.0"
    options += ["-device", f"ide-hd,drive=hd0,bus={bus},unit=0,bootindex=0"]
    if leg.machine == "q35":
        options[-1] += ",lcyls=1024,lheads=255,lsecs=63"
    if ide_kit:
        options += ["-drive", f"if=none,id=kit,format=qcow2,file={work / 'kit.qcow2'}",
                    "-device", "ide-hd,drive=kit,bus=pide.1,unit=0"]
    if args.leg == "w2k":
        options += ["-global", "ide-device.win2k-install-hack=on"]
    if attach_nvme:
        options += ["-drive", f"if=none,id=nv0,format=qcow2,file={work / 'nvme.qcow2'}",
                    "-device", "nvme,serial=NVME34A01,drive=nv0,mdts=9"]
    return options


def plain_launch(args, work, leg, tag, attach_nvme):
    options = qemu_args(args, work, leg, tag, attach_nvme)
    if leg.family == "9x" and (tag == "control" or (tag == "install" and not attach_nvme)):
        options.append("-no-reboot")
    if getattr(args, "diagnostic9", None):
        options += ["-debugcon", f"file:{work / (tag + '-debugcon.log')}",
                    "-global", "isa-debugcon.iobase=0xe9"]
    if getattr(args, "diagnostic9", None) and attach_nvme:
        for event in ("pci_nvme_mmio_cfg", "pci_nvme_mmio_start_success", "pci_nvme_admin_cmd"):
            options += ["-trace", event]
        options += ["-D", str(work / f"nvme-{tag}.log")]
    return options


def img_command(exe, *args):
    result = subprocess.run([str(exe), *map(str, args)], capture_output=True, text=True)
    if result.returncode:
        raise RigFault(f"qemu-img {' '.join(map(str, args))}: {result.stderr.strip()}")
    return result.stdout


def preflight(args, hashes, leg=None):
    for name in package_files(leg if leg is not None else E.LEGS[args.leg]):
        if name not in hashes:
            raise RigFault(f"package manifest has no {name}")
    if not args.qemu.is_file() or not args.img.is_file():
        raise RigFault(f"QEMU toolchain missing at {args.qemu.parent}")
    info = json.loads(img_command(args.img, "info", "--output=json", args.base))
    if "backing-filename" in info or info["format"] not in ("raw", "qcow2"):
        raise RigFault("the OS base must be standalone raw or qcow2")
    if args.base_hash and sha256(args.base) != args.base_hash.casefold():
        raise RigFault("base SHA-256 mismatch")
    if getattr(args, "nt351_disable_atapi", False):
        if info["format"] != "raw" or (args.base_hash or "").casefold() != NT351_ATAPI_BASE_SHA:
            raise RigFault("NT 3.51 atapi edit requires the pinned raw base and its verified SHA-256")
        if not args.img.with_name("qemu-io.exe").is_file():
            raise RigFault("qemu-io is required for the NT 3.51 overlay edit")
    return info["format"]


def disable_nt351_atapi(args):
    """Disable the base's ATAPI service on the IDE HDD-only guest profile."""
    io = args.img.with_name("qemu-io.exe")
    overlay = args.work / "system.qcow2"

    def run(*commands, readonly=False):
        options = ["-r"] if readonly else []
        for command in commands:
            options += ["-c", command]
        try:
            result = subprocess.run([str(io), "-f", "qcow2", *options, str(overlay)],
                                    capture_output=True, text=True, timeout=30)
        except subprocess.TimeoutExpired as exc:
            raise RigFault("NT 3.51 overlay atapi edit timed out") from exc
        if result.returncode:
            raise RigFault(f"NT 3.51 overlay atapi edit failed: {(result.stdout + result.stderr).strip()}")

    run(*(f"read -q -P 0 {offset} 4" for offset in NT351_ATAPI_START_OFFSETS), readonly=True)
    run(*(f"write -q -P 4 {offset} 1" for offset in NT351_ATAPI_START_OFFSETS), "flush")
    run(*(command for offset in NT351_ATAPI_START_OFFSETS
          for command in (f"read -q -P 4 {offset} 1", f"read -q -P 0 {offset + 1} 3")), readonly=True)
    print("NT 3.51 overlay: verified atapi Start=4 in SYSTEM and SYSTEM.ALT before boot")


def prepare(args, leg, hashes, fmt, extra_package=(), extra_files=(), helper_dir=None):
    args.work.mkdir(parents=True, exist_ok=False)
    if getattr(args, "diagnostic9", None) == "control":
        floppy.make(args.work / "guest.img", [GUEST / "bin" / leg.arch / "nv9run.exe"],
                    label="NV34CTRL")
    else:
        make_medium(args, args.work, leg, hashes, extra_package, extra_files, helper_dir)
    img_command(args.img, "create", "-q", "-f", "qcow2", "-F", fmt,
                "-b", args.base.resolve(), args.work / "system.qcow2")
    if getattr(args, "nt351_disable_atapi", False):
        disable_nt351_atapi(args)
    if leg.disks:
        img_command(args.img, "create", "-q", "-f", "qcow2",
                    args.work / "nvme.qcow2", DATA_SECTORS * SECTOR)
    else:
        raw = args.work / "nvme.raw"
        fat16_disk(raw)
        img_command(args.img, "convert", "-f", "raw", "-O", "qcow2", raw, args.work / "nvme.qcow2")
        raw.unlink()


def collect_9x_disk(args):
    """Read the stopped overlay even when Windows could not return to Run."""
    logs = ("BOOTLOG.TXT", "BOOTLOG.PRV", "NV34/BOOTBASE.TXT",
            "WINDOWS/IOS.LOG", "SETUPLOG.TXT", "WINDOWS/SETUPAPI.LOG")
    images = ("WINDOWS/SYSTEM/IOSUBSYS/NVMEW9X.MPD", "WINDOWS/SYSTEM/IOSUBSYS/NVMEWVSD.VXD")
    staged = ("NV34/NVMEW9X.INF", "WINDOWS/INF/NVMEW9X.INF") if args.diagnostic9 == "control" else ()
    found = {}
    with tempfile.TemporaryDirectory(dir=args.work) as temporary:
        raw = Path(temporary) / "system.raw"
        img_command(args.img, "convert", "-O", "raw", args.work / "system.qcow2", raw)
        inventory = []
        for name in (*logs, *images, *staged):
            result = subprocess.run([str(args.seven_zip), "x", "-so", "-spd", str(raw), name],
                                    capture_output=True, timeout=45)
            if result.returncode:
                raise RigFault(f"7-Zip error reading {name}: {result.stderr.decode(errors='replace')}")
            if not result.stdout:
                inventory.append(f"{name}: absent or empty")
            elif name in logs:
                found[name] = len(result.stdout)
                (args.work / (Path(name).name.lower() + ".log")).write_bytes(result.stdout)
                inventory.append(f"{name}: {len(result.stdout)} bytes")
            else:
                found[name] = hashlib.sha256(result.stdout).hexdigest()
                inventory.append(f"{name}: SHA-256 {found[name]}")
        (args.work / "guest-disk.log").write_text("\n".join(inventory) + "\n", encoding="utf-8")
    return found


class QmpEvents:
    """Second QMP connection, armed before asking Windows to restart."""
    def __init__(self, port):
        self.port = port

    def __enter__(self):
        self.sock = socket.create_connection(("127.0.0.1", self.port), timeout=10)
        self.stream = self.sock.makefile("rwb")
        try:
            json.loads(self.stream.readline())
            self.stream.write(b'{"execute":"qmp_capabilities"}\r\n')
            self.stream.flush()
            q._answer(self.stream, "qmp_capabilities", False)
        except Exception:
            self.__exit__()
            raise
        return self

    def __exit__(self, *_):
        self.stream.close()
        self.sock.close()

    def guest_reset(self, seconds):
        return self.guest_event(seconds, "RESET")

    def guest_event(self, seconds, event, reason=None):
        return self.wait_event(seconds, event, lambda data:
                               data.get("guest") is True and (reason is None or data.get("reason") == reason))

    def wait_event(self, seconds, event, matches):
        return self.read_event(seconds, event, matches) is not None

    def read_event(self, seconds, event, matches, *, eof_is_error=False):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.sock.settimeout(max(0.1, deadline - time.monotonic()))
            try:
                line = self.stream.readline()
            except TimeoutError:
                return None
            if not line:
                if eof_is_error:
                    raise EOFError("QMP event monitor closed")
                return None
            msg = json.loads(line)
            if msg.get("event") == event and matches(msg.get("data", {})):
                return msg
        return None


def qmp_disconnected(error):
    return (isinstance(error, (ConnectionResetError, EOFError))
            or getattr(error, "winerror", None) == 10054
            or (isinstance(error, q.QmpError)
                and str(error).startswith("QMP closed while waiting for ")))


def confirm_9x_power_off(proc, monitor, disconnect=None):
    """Confirm a guest power-off after the guest logged its shutdown request."""
    if disconnect is not None:
        if not qmp_disconnected(disconnect):
            raise disconnect
        # QMP can close before the OS signals the QEMU process handle.
        try:
            code = proc.wait(timeout=15)
        except subprocess.TimeoutExpired as error:
            raise RigFault("QEMU did not exit after the shutdown QMP disconnect") from error
    else:
        code = proc.poll()
    if code != 0:
        raise RigFault(f"QEMU exit {code} during guest power-off") from disconnect
    try:
        event = monitor.read_event(5, "SHUTDOWN", lambda _: True, eof_is_error=True)
    except (OSError, EOFError, q.QmpError) as error:
        if not qmp_disconnected(error):
            raise
        event = None
        disconnect = error
    if event is not None:
        data = event.get("data", {})
        if data.get("guest") is True and data.get("reason") == "guest-shutdown":
            return "Observed guest power-off and QEMU exit 0"
        raise RigFault(f"Unexpected QMP SHUTDOWN during guest power-off: {data}")
    if disconnect is not None:
        return "Observed QMP disconnect after guest shutdown request and QEMU exit 0"
    raise RigFault("QEMU exit 0 without a guest power-off event or QMP disconnect")


def screen_origin(screen, sample):
    """Locate an exact pixel crop from a retained capture in the VGA image."""
    if not screen or screen.w < sample.w or screen.h < sample.h:
        return None
    width = sample.w * 3
    stride = screen.w * 3
    row = sample.rgb[2 * width:3 * width]
    offset = screen.rgb.find(row)
    while offset >= 0:
        y, x = divmod(offset, stride)
        y -= 2
        if (x % 3 == 0 and x + width <= stride and 0 <= y <= screen.h - sample.h
                and all(screen.rgb[(y + j) * stride + x:(y + j) * stride + x + width]
                        == sample.rgb[j * width:(j + 1) * width] for j in range(sample.h))):
            return x // 3, y
        offset = screen.rgb.find(row, offset + 1)
    return None


def screen_contains(screen, sample):
    return screen_origin(screen, sample) is not None


W2K_CXH_MODES = "abchlnprstvx"
W2K_MASK_HEIGHT = 12
WHITE = b"\xff\xff\xff"
BLACK = b"\x00\x00\x00"


def w2k_active_caption(screen, origin):
    # In the classic theme, the left side of the active title gradient is
    # dark blue. The inactive caption is gray and the desktop is lighter.
    x, y = origin
    if x < 25 or x + 10 >= screen.w:
        return False
    return any(
        all(screens.title_colour(c) and c[1] < 95 for c in
            (screen.px(x - 25, row), screen.px(x + 10, row)))
        for row in range(max(0, y - 41), y - 21)
    )


def w2k_open_field(screen, origin):
    # Run dialog resource 1003 in shell32 has the instruction and Open combo
    # at the same X, 26 dialog units apart vertically. Find the white edit
    # interior just below the instruction, excluding the combo arrow.
    x, y = origin
    stride = screen.w * 3
    left = max(0, x - 5) * 3
    right = min(screen.w, x + 310) * 3
    for row in range(y + 29, min(y + 50, screen.h - 18)):
        rgb = screen.rgb[row * stride + left:row * stride + right]
        match = re.search(rb"(?:\xff\xff\xff){180,}", rgb)
        if not match or match.start() > 30 or match.start() % 3:
            continue
        start = (left + match.start()) // 3
        end = (left + match.end()) // 3
        # Check both sides for the bottom edge of the white edit interior.
        for bottom in range(row + 1, row + 19):
            if (screen.px(start, bottom) != (255, 255, 255)
                    or screen.px(end - 1, bottom) != (255, 255, 255)):
                if 12 <= bottom - row <= 18:
                    return start, row, end, bottom
                break
    return None


def w2k_edit_mask(screen, field):
    """Return the printed edit text as a trimmed mask, or None if obscured."""
    left, top, right, bottom = field
    stride = screen.w * 3
    rows = [screen.rgb[y * stride + left * 3:y * stride + right * 3]
            for y in range(top, bottom)]
    columns = []
    for x in range(0, (right - left) * 3, 3):
        column = [row[x:x + 3] for row in rows]
        if any(pixel not in (WHITE, BLACK) for pixel in column):
            return None
        ink = [y for y, pixel in enumerate(column) if pixel == BLACK]
        # The 8-point Tahoma glyphs here have no stroke 12 pixels high.
        # A taller contiguous stroke is the blinking caret.
        if ink and not (len(ink) >= 12 and ink[-1] - ink[0] + 1 == len(ink)):
            columns.append((x // 3, ink))
    if not columns:
        return ()
    x0, x1 = columns[0][0], columns[-1][0]
    y0 = min(ink[0] for _, ink in columns)
    y1 = max(ink[-1] for _, ink in columns)
    return tuple(row[x0 * 3:(x1 + 1) * 3] for row in rows[y0:y1 + 1])


def w2k_command_mask(line):
    if not re.fullmatch(r"A:\\NVHP\.CMD [" + W2K_CXH_MODES + "]", line):
        raise RigFault(f"No Windows 2000 Open field reference for {line!r}")
    # Each 12-row band renders one full command in Windows 2000's 8 pt
    # Tahoma, in W2K_CXH_MODES order, with white padding on the right.
    atlas = q.read_ppm(str(GUEST / "dialogs" / "w2k-run-cxh.ppm"))
    top = W2K_CXH_MODES.index(line[-1]) * W2K_MASK_HEIGHT
    return w2k_edit_mask(atlas, (0, top, atlas.w, top + W2K_MASK_HEIGHT))


def w2k_shell_launch_error(screen):
    sample = q.read_ppm(str(GUEST / "dialogs" / "w2k-run-file-error.ppm"))
    origin = screen_origin(screen, sample)
    if origin is None or not w2k_active_caption(screen, origin):
        return False
    # The red error icon to the left distinguishes the shell's file error.
    x, y = origin
    return x >= 55 and any(screen.px(col, y + 4) == (255, 0, 0)
                          for col in range(x - 55, x - 15))


def shutdown_logo(screen, sample, x, y):
    """Match a LOGOS.SYS or LOGOW.SYS crop in the VGA bitmap."""
    sx, sy = screen.w // 320, screen.h // 400
    if sx not in (1, 2) or sy not in (1, 2) or (screen.w, screen.h) != (320 * sx, 400 * sy):
        return False
    # VGA DAC conversion can round each component of the source palette.
    matching = 0
    for row in range(sample.h):
        for col in range(sample.w):
            pixel = screen.px((x + col) * sx, (y + row) * sy)
            reference = sample.px(col, row)
            matching += all(abs(a - b) <= 8 for a, b in zip(pixel, reference))
    return matching >= 0.98 * sample.w * sample.h


def shutdown_samples(leg):
    if leg not in ("98se", "me"):
        return {}
    names = ("9x-safe", "9x-password")
    if leg == "98se":
        names += ("98se-shutting-down",)
    return {name: q.read_ppm(str(GUEST / "shutdown" / (name + ".ppm"))) for name in names}


def nt351_pointer(screen):
    """Locate the hotspot of the default monochrome NT 3.51 arrow."""
    stride = screen.w * 3
    black, white = (0, 0, 0), (255, 255, 255)
    anchor = bytes(15)  # The five-pixel bar at hotspot + (7, 10).
    matches = []
    offset = screen.rgb.find(anchor)
    while offset >= 0:
        y, column = divmod(offset, stride)
        x, y = column // 3 - 7, y - 10
        if (column % 3 == 0 and x >= 0 and x + 11 < screen.w and 0 <= y <= screen.h - 16
                and all(screen.px(x, y + i) == black for i in range(1, 16))
                and all(screen.px(x + i + 1, y + i) == black for i in range(1, 10))
                and all(screen.px(x + 1, y + i) == white for i in range(2, 11))):
            matches.append((x, y))
        offset = screen.rgb.find(anchor, offset + 1)
    return matches[0] if len(matches) == 1 else None


class Wizard9(screens.Watcher):
    """Handle a copy prompt separately from an Insert Disk or restart prompt."""
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.templates = {name: q.read_ppm(str(GUEST / "wizard" / (name + ".ppm")))
                          for name in ("insert", "copy", "restart")}

    def look9x(self, screen):
        kind = next((name for name, sample in self.templates.items()
                     if screen_contains(screen, sample)), None)
        if kind == "restart":
            q.send_chord(self.port, "alt-n", self.layout)
            self.log("9x restart declined so the runner can observe its own OS request")
            return
        if kind == "insert":
            q.send_chord(self.port, "ret")
            self.log("9x insert-disk prompt acknowledged")
            return
        if kind == "copy" or screens.dialog98(screen) == "copy-files":
            digest = screen.digest()
            if digest != self.last:
                self.last = digest
                return
            self.last = None
            # First accept the focused default (Insert Disk, or the
            # pre-staged source). A repeated Copy Files asks for a path.
            save = self.keep(screen, "copy-files")
            if kind == "copy" or self.copy_typed % 3:
                path = (r"C:\NV34", "A:\\", r"C:\WINDOWS\INF")[self.copy_typed % 3]
                q.send_chord(self.port, "alt-c", self.layout)
                q.send_chord(self.port, "home")
                q.send_chord(self.port, "shift-end")
                q.send_text(self.port, path, self.layout)
                self.log(f"9x source {path} ({save})")
            q.send_chord(self.port, "ret")
            self.copy_typed += 1
        else:
            super().look9x(screen)


class DiagnosticWizard9(screens.Watcher):
    """Drive the known Setup dialogs and preserve Windows faults in place."""
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.templates = {name: q.read_ppm(str(GUEST / "wizard" / (name + ".ppm")))
                          for name in ("insert", "copy", "restart", "wizard-title",
                                       "cmdninst", "start", "protection", "run-dialog")}

    def matches(self, screen, name):
        return screen_contains(screen, self.templates[name])

    def run_dialog(self, screen):
        """Return None if Run is absent, otherwise whether it owns focus."""
        origin = screen_origin(screen, self.templates["run-dialog"])
        if origin is None:
            return None
        x, y = origin
        # Sample the title bar relative to the dialog's instruction line.
        return y >= 27 and screens.title_colour(screen.px(x, y - 27))

    def fault(self, screen):
        if self.matches(screen, "protection"):
            return "Windows protection error (system halted)"
        if screens.blue_message(screen):
            return "Windows displayed a blue-screen message"
        if self.matches(screen, "cmdninst"):
            return "Windows reported a Cmdninst fault"
        return None

    def look9x(self, screen, control=False):
        fault = self.fault(screen)
        if fault:
            raise RigFault(f"{fault} ({self.keep(screen, 'windows-fault')})")
        if self.run_dialog(screen) is not None:
            self.last = None
            return
        kind = next((name for name in ("restart", "insert", "copy")
                     if self.matches(screen, name)), None)
        dialog = screens.dialog98(screen)
        if kind is None and dialog == "copy-files":
            kind = "copy"
        if kind is None and self.matches(screen, "wizard-title"):
            kind = "wizard"
        if kind is None:
            self.last = None
            return
        digest = screen.digest()
        if digest != self.last:
            self.last = digest
            return
        self.last = None
        save = self.keep(screen, kind)
        if control:
            if kind != "wizard":
                raise RigFault(f"unexpected setup dialog in driver-free control ({save})")
            q.send_chord(self.port, "esc")
            self.log(f"9x driver-free control: cancel hardware wizard ({save})")
            return
        if kind == "restart":
            q.send_chord(self.port, "alt-n", self.layout)
            self.log(f"9x restart declined so the runner can request it ({save})")
            return
        if kind == "copy":
            paths = (r"C:\NV34", "A:\\", r"C:\WINDOWS\INF")
            if self.copy_typed >= len(paths):
                raise RigFault(f"Windows still requests driver files after all known sources ({save})")
            path = paths[self.copy_typed]
            self.copy_typed += 1
            q.send_chord(self.port, "alt-c", self.layout)
            q.send_chord(self.port, "home")
            q.send_chord(self.port, "shift-end")
            q.send_text(self.port, path, self.layout)
            self.log(f"9x source {path} ({save})")
        else:
            self.log(f"9x {kind}: Enter ({save})")
        q.send_chord(self.port, "ret")


class Reading:
    def __init__(self, args, leg, hashes):
        self.args, self.leg, self.hashes = args, leg, hashes
        self.work, self.port = args.work, args.port
        self.scratch = str(self.work / "watch.ppm")
        self.shots = self.work / "screens"
        self.shots.mkdir()
        self.proc, self.tag = None, ""
        self.events = {}
        self.layout = leg.layout
        self.ide_kit = getattr(args, "ide_kit", False)
        self.gui9 = getattr(args, "gui9", False)
        self.diagnostic9 = getattr(args, "diagnostic9", None)
        self.plain_pnp = getattr(args, "plain_pnp", False)
        self.legacy_model_screen = False
        self.command_count = 0

    def note(self, message):
        print(time.strftime("%H:%M:%S"), message, flush=True)

    def shot(self, tag):
        if self.proc and self.proc.poll() is None:
            try:
                q.shot(self.port, str(self.shots / f"{tag}.png"), self.scratch)
            except (q.QmpError, OSError) as exc:
                self.note(f"screen capture: {exc}")

    def qemu_options(self, tag, attach_nvme):
        return plain_launch(self.args, self.work, self.leg, tag, attach_nvme)

    def matches(self, screen, name):
        sample = q.read_ppm(str(GUEST / "dialogs" / (name + ".ppm")))
        return screen_contains(screen, sample)

    def clear_startup_prompts(self):
        for i in range(8):
            screen = q.grab(self.port, self.scratch)
            if self.matches(screen, "xp-restart"):
                self.shot(f"{self.tag}-startup-restart-{i}")
                # Keep the already-completed device setup and finish booting.
                q.send_chord(self.port, "tab")
                time.sleep(0.5)
                q.send_chord(self.port, "ret")
            elif self.matches(screen, "xp-connection"):
                self.shot(f"{self.tag}-startup-connection-{i}")
                q.send_chord(self.port, "alt-f4")
            elif screens.fnh_navy(screen) >= 20:
                self.note("Found New Hardware: " + self.watcher.cancel_fnh(tries=1))
            else:
                return
            time.sleep(3)

    def xp_startup_dialog(self, screen):
        if self.matches(screen, "xp-fnh-active"):
            return "hardware"
        if self.matches(screen, "xp-restart-active"):
            return "restart"
        connection = q.read_ppm(str(GUEST / "dialogs" / "xp-connection.ppm"))
        origin = screen_origin(screen, connection)
        if origin:
            x, y = origin
            # The retained crop starts in the body. Sample the Luna caption
            # just left of its text, where inactive captions are pale blue.
            if x >= 169 and y >= 23 and screen.px(x - 169, y - 23) == (0, 88, 235):
                return "connection"
        if origin or self.matches(screen, "xp-fnh-icon"):
            return "background"
        return None

    def clear_xp_startup_prompts(self):
        p = self.port
        hardware_attempts = 0
        for attempt in range(8):
            screen = q.grab(p, self.scratch)
            dialog = self.xp_startup_dialog(screen)
            if dialog is None:
                return
            if dialog == "hardware":
                # The unattended install uses the release INF later. Cancel
                # the automatic wizard, including any queued replacement.
                hardware_attempts += 1
                key = "esc" if hardware_attempts % 2 else "alt-f4"
                self.watcher.keep(screen, "fnh-cancel")
                self.note(f"Found New Hardware: cancel attempt {hardware_attempts} ({key})")
            else:
                self.shot(f"{self.tag}-startup-{dialog}-{attempt}")
                # Alt+Esc cycles focus without closing an unrelated window.
                # No defers the restart to the rig's explicit install restart.
                key = {"connection": "alt-f4", "restart": "alt-n", "background": "alt-esc"}[dialog]
            q.send_chord(p, key, self.layout)
            time.sleep(6 if dialog == "hardware" else 3)
        if self.xp_startup_obstructed(q.grab(p, self.scratch)):
            raise RunDialogUnavailable("XP startup dialog still open after 8 attempts")

    def xp_startup_obstructed(self, screen):
        return self.xp_startup_dialog(screen) is not None

    def require_xp_run(self, message):
        screen = q.grab(self.port, self.scratch)
        if self.xp_startup_obstructed(screen) or not self.matches(screen, "xp-run-active"):
            raise RunDialogUnavailable(f"XP Run did not have unobstructed focus {message}")

    def xp_kit_ready(self):
        # PnP can put up another wizard between the console and kit probes.
        for attempt in range(4):
            console_ok = False
            try:
                self.clear_xp_startup_prompts()
                offset = len(self.serial())
                self.run_box("cmd /c echo NV console END ok>COM1", verify_xp_startup=True)
                self.wait_serial(lambda s: E.markers(s, "console", "END") == ["ok"],
                                 30, offset, operation="Windows Run/COM1 ping")
                console_ok = True
                self.step("ping", self.leg.family, expected="ok", timeout=45,
                          verify_xp_startup=True)
                return
            except (GuestResultTimeout, RunDialogUnavailable) as exc:
                if attempt == 3 or self.proc.poll() is not None:
                    raise
                self.shot(f"{self.tag}-xp-ping-retry-{attempt + 1}")
                self.note(f"Retrying XP console and kit pings: {exc}")
                if not console_ok and isinstance(exc, GuestResultTimeout):
                    if not self.xp_startup_obstructed(q.grab(self.port, self.scratch)):
                        other = "qwerty" if self.layout == "dvorak" else "dvorak"
                        self.layout = self.watcher.layout = other

    def start(self, tag, attach_nvme=True):
        self.tag = tag
        options = self.qemu_options(tag, attach_nvme)
        (self.work / f"cmdline-{tag}.txt").write_text(
            subprocess.list2cmdline([str(self.args.qemu), *options]) + "\n", encoding="utf-8")
        for port in (self.port, self.port + 1):
            if not q.port_free(port):
                raise RigFault(f"QMP port {port} is in use")
        with (self.work / f"qemu-{tag}.log").open("wb") as log:
            self.proc = subprocess.Popen([str(self.args.qemu), *options], cwd=self.work,
                stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                creationflags=subprocess.CREATE_NO_WINDOW)
        deadline = time.monotonic() + 60
        while not (q.qmp_up(self.port) and q.qmp_up(self.port + 1)):
            if self.proc.poll() is not None or time.monotonic() >= deadline:
                raise RigFault(f"QEMU {tag} failed at start; see qemu-{tag}.log")
            time.sleep(1)
        watcher = screens.Watcher
        if self.leg.family == "9x":
            watcher = DiagnosticWizard9 if self.diagnostic9 else Wizard9
        self.watcher = watcher(self.port, self.layout,
            "9x" if self.leg.family == "9x" else "xp", str(self.shots), self.note,
            any_size_logo=True)
        self.watcher.prefix = tag + "-"
        self.watcher.question_key = "alt-n"
        self.note(f"Start {tag}, PID {self.proc.pid}, NVMe attached={attach_nvme}")

    def serial(self):
        return q._read(str(self.work / f"serial-{self.tag}.log"))

    def wait_serial(self, predicate, timeout, offset=0, signing=False, poll=None, operation=None,
                    watch_faults=True):
        deadline = time.monotonic() + timeout
        next_shot = 0
        while time.monotonic() < deadline:
            text = self.serial()[offset:]
            if predicate(text):
                return text
            if self.proc.poll() is not None:
                break
            if self.diagnostic9 and watch_faults:
                screen = q.grab(self.port, self.scratch)
                fault = self.watcher.fault(screen)
                if fault:
                    raise RigFault(f"{fault} ({self.watcher.keep(screen, 'windows-fault')})")
            if poll is not None:
                poll(text)
            if signing and time.monotonic() >= next_shot:
                next_shot = time.monotonic() + 8
                self.watcher.look()
            time.sleep(2)
        detail = f" ({operation})" if operation else ""
        raise GuestResultTimeout(f"guest did not emit the expected result in {self.tag}{detail}")

    def settle(self, minimum=45, maximum=240, browse_wizard=False):
        deadline = time.monotonic() + maximum
        time.sleep(minimum)
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                raise RigFault(f"guest stopped during boot ({self.tag})")
            if browse_wizard:
                screen = q.grab(self.port, self.scratch)
                if screens.dialog98(screen) in ("wizard", "copy-files", "box") or screens.blue_message(screen):
                    self.watcher.look9x(screen)
                    time.sleep(3)
                    continue
            if q.settled(self.port, self.scratch, 5):
                return
        raise RigFault(f"guest desktop did not settle ({self.tag})")

    def settle_9x(self):
        deadline = time.monotonic() + 240
        ready_since = None
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                raise RigFault(f"guest stopped during Windows startup ({self.tag})")
            screen = q.grab(self.port, self.scratch)
            self.watcher.look9x(screen, control=self.tag == "control")
            if (self.watcher.matches(screen, "start")
                    and screens.dialog98(screen) == "other"):
                if ready_since is None:
                    ready_since = time.monotonic()
                elif time.monotonic() - ready_since >= 5:
                    return
            else:
                ready_since = None
            time.sleep(1)
        raise RigFault(f"Windows 9x desktop and Start button were not ready ({self.tag})")

    def capture_9x_state(self):
        if not self.proc or self.proc.poll() is not None:
            return
        try:
            q.qmp(self.port, "stop", timeout=5)
        except (OSError, q.QmpError) as exc:
            self.note(f"Could not pause the faulted guest: {exc}")
        for command, label in (("info registers", "registers"), ("info pci", "pci"),
                               ("info mem", "memory-map")):
            try:
                state = q.hmp(self.port, command, timeout=5)
                (self.work / f"{self.tag}-{label}.log").write_text(state, encoding="utf-8")
            except (OSError, q.QmpError) as exc:
                self.note(f"Could not capture {command}: {exc}")
        try:
            q.qmp(self.port, "dump-guest-memory", {
                "paging": False, "protocol": f"file:{(self.work / 'fault-memory.elf').as_posix()}"
            }, timeout=45)
        except (OSError, q.QmpError) as exc:
            self.note(f"Could not dump guest memory: {exc}")

    def desktop_nt4(self):
        # A stable frame can still be the secure logon desktop. Drive only the
        # recognized prompt, and wait for Explorer before using Windows Run.
        begin, welcome, start = (
            q.read_ppm(str(GUEST / "dialogs" / f"nt4-{name}.ppm"))
            for name in ("begin-logon", "welcome", "start")
        )
        deadline = time.monotonic() + 240
        pings = 0
        while time.monotonic() < deadline and self.proc.poll() is None:
            screen = q.grab(self.port, self.scratch)
            if screen_contains(screen, begin):
                self.note("NT 4.0 Begin Logon is visible")
                q.send_chord(self.port, "ctrl-alt-delete", self.layout)
                time.sleep(3)
                screen = q.grab(self.port, self.scratch)
                if not screen_contains(screen, begin) and not screen_contains(screen, start):
                    q.send_chord(self.port, "alt-u", self.layout)
                    q.send_chord(self.port, "ctrl-a", self.layout)
                    q.send_text(self.port, "Administrator", self.layout)
                    q.send_chord(self.port, "ret")
                    time.sleep(10)
            elif screen_contains(screen, welcome):
                self.note("Closing the NT 4.0 Welcome window")
                q.send_chord(self.port, "alt-f4", self.layout)
            elif screen_contains(screen, start):
                pings += 1
                tag = f"{self.tag}-nt4-ping-{len(self.serial())}-{pings}"
                q.write_png(str(self.shots / f"{tag}.png"), screen)
                try:
                    self.step("ping", self.leg.family, expected="ok", timeout=30)
                    return
                except GuestResultTimeout:
                    self.shot(f"{tag}-timeout")
                    if pings == 3 or self.proc.poll() is not None:
                        raise
                    self.note("NT 4.0 COM1 ping timed out; checking the desktop again")
            time.sleep(3)
        raise RigFault(f"NT 4.0 desktop did not become ready in {self.tag}")

    def desktop(self, follow_wizard=False):
        if self.args.leg == "nt4":
            self.desktop_nt4()
            return
        scm_warning = False
        if self.diagnostic9:
            self.settle_9x()
        else:
            self.settle(minimum=120 if self.ide_kit else 45, browse_wizard=follow_wizard)
        if self.leg.family == "legacy":
            q.send_chord(self.port, "ctrl-alt-delete", self.layout)
            time.sleep(3)
            q.send_chord(self.port, "alt-u", self.layout)
            q.send_chord(self.port, "ctrl-a", self.layout)
            q.send_text(self.port, "Administrator", self.layout)
            q.send_chord(self.port, "ret")
            self.settle(15, 100)
            scm_warning = self.clear_nt351_warning()
        elif self.leg.family == "pnp":
            if self.ide_kit and self.args.leg == "xp":
                time.sleep(30)
                self.shot(f"{self.tag}-desktop-{len(self.serial())}")
                self.xp_kit_ready()
                return
            if self.plain_pnp and self.tag == "wizard":
                self.watcher.fnh = True
                self.follow_w2k_wizard()
            else:
                self.note("Found New Hardware: " + self.watcher.cancel_fnh())
            if self.ide_kit:
                time.sleep(30)
                self.clear_startup_prompts()
        self.shot(f"{self.tag}-desktop-{len(self.serial())}")
        attempts = 4 if self.ide_kit else (2 if self.leg.family == "pnp" or self.diagnostic9 else 1)
        for attempt in range(attempts):
            try:
                if self.ide_kit:
                    offset = len(self.serial())
                    self.run_box("cmd /c echo NV console END ok>COM1")
                    self.wait_serial(lambda s: E.markers(s, "console", "END") == ["ok"],
                                     30, offset, operation="Windows Run/COM1 ping")
                elif self.args.leg == "nt351":
                    self.check_nt351_startup(scm_warning)
                else:
                    self.step("ping", self.leg.family, expected="ok", timeout=30)
                break
            except RigFault as exc:
                if attempt + 1 == attempts or self.proc.poll() is not None:
                    raise
                if self.diagnostic9:
                    if not isinstance(exc, (GuestResultTimeout, RunDialogUnavailable)):
                        raise
                    self.shot(f"{self.tag}-ping-retry")
                    self.note(f"Retrying the Run/COM1 ping in {self.layout}: {exc}")
                    continue
                if self.ide_kit:
                    self.clear_startup_prompts()
                other = "qwerty" if self.layout == "dvorak" else "dvorak"
                self.layout = self.watcher.layout = other
        if self.ide_kit:
            self.step("ping", self.leg.family, expected="ok", timeout=45)

    def run_box(self, line, *, verify_w2k=False, verify_xp_startup=False):
        p = self.port
        self.command_count += 1
        if verify_w2k:
            return self.run_box_w2k(line)
        if self.diagnostic9:
            self.run_box_9x(line)
            return
        if self.args.leg == "nt351" and self.matches(q.grab(p, self.scratch), "nt351-scm"):
            raise RigFault("NT 3.51 Service Control Manager warning appeared before opening Run")
        if not verify_xp_startup:
            q.send_chord(p, "esc")
        if self.args.leg == "nt351":
            q.send_chord(p, "alt-f")
            time.sleep(1)
            q.send_chord(p, "r")
        elif self.args.leg == "nt4":
            q.send_chord(p, "ctrl-esc")
            time.sleep(1)
            q.send_chord(p, "r")
        else:
            q.send_chord(p, "meta_l-r", self.layout)
        time.sleep(5 if self.ide_kit else 2)
        if verify_xp_startup:
            self.require_xp_run("after opening it")
            # A Run dialog left open by a focus race may contain partial input.
            for key in ("home", "shift-end"):
                q.send_chord(p, key, self.layout)
                time.sleep(0.2)
            self.require_xp_run("before typing")
        q.send_text(p, line, self.layout)
        if self.ide_kit:
            self.shot(f"{self.tag}-typed-{self.command_count:03d}")
            time.sleep(1)
        if verify_xp_startup:
            self.require_xp_run("after typing")
            time.sleep(0.25)
            self.require_xp_run("before Enter")
        q.send_chord(p, "ret")
        self.note(f"Guest command ({self.layout}) {line}")

    def run_box_w2k(self, line):
        expected = w2k_command_mask(line)
        # The two instruction lines are unchanged when Open contains selected text.
        # Use the guest's actual raster from the post-install Run dialog.
        sample = q.read_ppm(str(GUEST / "dialogs" / "w2k-run-label.ppm"))
        p = self.port
        tag = f"{self.tag}-typed-{self.command_count:03d}"
        removal = None
        if line == r"A:\NVHP.CMD h":
            # The namespace removal can put a modal warning in front of Run.
            # The crop includes the active title bar, so Enter targets that warning.
            removal = q.read_ppm(str(GUEST / "dialogs" / "w2k-unsafe-removal.ppm"))
        run_requested = removal is None
        if run_requested:
            q.send_chord(p, "esc")
            time.sleep(1)
            q.send_chord(p, "meta_l-r", self.layout)
        deadline = time.monotonic() + 15
        previous = None
        refocused = False
        acknowledged = False
        while time.monotonic() < deadline:
            screen = q.grab(p, self.scratch)
            if removal is not None and screen_contains(screen, removal):
                if not acknowledged:
                    path = self.shots / (tag + "-unsafe-removal.png")
                    q.write_png(str(path), screen)
                    q.send_chord(p, "ret")
                    self.note(f"Windows 2000 Unsafe Removal of Device acknowledged ({path.name})")
                    acknowledged = True
                    run_requested = False
                    refocused = False
                    previous = None
                    deadline = time.monotonic() + 15
                time.sleep(1)
                continue
            if not run_requested:
                q.send_chord(p, "meta_l-r", self.layout)
                run_requested = True
                time.sleep(1)
                continue
            origin = screen_origin(screen, sample)
            active = origin is not None and w2k_active_caption(screen, origin)
            if active and origin == previous:
                break
            if origin is not None and not active and not refocused:
                q.send_chord(p, "alt-tab")
                refocused = True
            previous = origin if active else None
            time.sleep(1)
        else:
            self.shot(tag + "-run-unavailable")
            raise RunDialogUnavailable(f"Windows 2000 Run did not gain focus in {self.tag}")

        for chord in ("alt-o", "home", "shift-end", "backspace"):
            q.send_chord(p, chord, self.layout)
            time.sleep(0.3)
        screen = q.grab(p, self.scratch)
        field = w2k_open_field(screen, origin)
        if (not field or screen_origin(screen, sample) != origin
                or not w2k_active_caption(screen, origin) or w2k_edit_mask(screen, field) != ()):
            q.write_png(str(self.shots / (tag + "-open-not-clear.png")), screen)
            raise RunDialogUnavailable("Windows 2000 Run Open field could not be cleared")

        q.send_text(p, line, self.layout, gap=0.2)
        for _ in range(3):
            time.sleep(0.6)
            screen = q.grab(p, self.scratch)
            verified = (screen_origin(screen, sample) == origin
                        and w2k_active_caption(screen, origin)
                        and w2k_open_field(screen, origin) == field
                        and w2k_edit_mask(screen, field) == expected)
            if verified:
                break
        q.write_png(str(self.shots / (tag + ".png")), screen)
        if not verified:
            raise RunDialogUnavailable(f"Windows 2000 Run Open field did not match {line!r}")
        offset = len(self.serial())
        q.send_chord(p, "ret")
        self.note(f"Guest command ({self.layout}) {line}")
        return offset

    def run_box_9x(self, line):
        p = self.port
        q.send_chord(p, "esc")
        time.sleep(2)
        q.send_chord(p, "meta_l-r", self.layout)
        opened = time.monotonic()
        deadline = opened + 15
        active = False
        refocused = False
        reopened = False
        while time.monotonic() < deadline:
            screen = q.grab(p, self.scratch)
            fault = self.watcher.fault(screen)
            if fault:
                raise RigFault(f"{fault} ({self.watcher.keep(screen, 'windows-fault')})")
            focused = self.watcher.run_dialog(screen)
            if focused and active:
                break
            if focused is False and not refocused:
                q.send_chord(p, "alt-tab")
                refocused = True
            if (focused is None and not reopened and time.monotonic() >= opened + 5
                    and self.watcher.matches(screen, "start") and screens.dialog98(screen) == "other"):
                q.send_chord(p, "meta_l-r", self.layout)
                reopened = True
            active = focused
            time.sleep(1)
        else:
            raise RunDialogUnavailable(f"Windows Run did not gain focus in {self.tag}")
        for chord in ("alt-o", "home", "shift-end"):
            q.send_chord(p, chord, self.layout)
            time.sleep(0.3)
        q.send_text(p, line, self.layout, gap=0.2)
        time.sleep(1)
        screen = q.grab(p, self.scratch)
        q.write_png(str(self.shots / f"{self.tag}-typed-{self.command_count:03d}.png"), screen)
        if not self.watcher.run_dialog(screen):
            raise RunDialogUnavailable(f"Windows Run lost focus while typing in {self.tag}")
        q.send_chord(p, "ret")
        self.note(f"Guest command ({self.layout}) {line}")

    def clear_nt351_warning(self):
        sample = q.read_ppm(str(GUEST / "dialogs" / "nt351-scm.ppm"))
        screen = q.grab(self.port, self.scratch)
        match = screen_origin(screen, sample)
        if match is None:
            return False
        prefix = f"{self.tag}-scm-{self.command_count}"
        self.shot(prefix + "-seen")
        for attempt in range(2):
            x, y = match
            target = x + 129, y + 102  # OK button centre relative to the text crop.
            for _ in range(18):
                pointer = nt351_pointer(screen)
                if pointer is None:
                    raise RigFault("NT 3.51 startup warning: could not locate the mouse pointer")
                dx, dy = (target[i] - pointer[i] for i in range(2))
                if abs(dx) <= 5 and abs(dy) <= 5:
                    break
                q.qmp(self.port, "input-send-event", {"events": [
                    {"type": "rel", "data": {"axis": axis, "value": max(-8, min(8, delta))}}
                    for axis, delta in (("x", dx), ("y", dy)) if delta
                ]})
                time.sleep(0.35)
                screen = q.grab(self.port, self.scratch)
            else:
                raise RigFault("NT 3.51 startup warning: mouse pointer did not reach OK")
            if screen_origin(screen, sample) != match:
                raise RigFault("NT 3.51 startup warning moved while aiming at OK")
            before = screen.digest()
            self.shot(f"{prefix}-ok-{attempt + 1}")
            self.note(f"NT 3.51 Service Control Manager: click OK at {pointer}")
            q.hmp(self.port, "mouse_button 1")
            try:
                time.sleep(0.2)
            finally:
                q.hmp(self.port, "mouse_button 0")
            time.sleep(2)
            screen = q.grab(self.port, self.scratch)
            match = screen_origin(screen, sample)
            if match is None:
                time.sleep(1)
                screen = q.grab(self.port, self.scratch)
                match = screen_origin(screen, sample)
            if match is None and screen.digest() != before:
                self.shot(prefix + "-cleared")
                self.note("NT 3.51 Service Control Manager startup warning cleared")
                return True
        raise RigFault("NT 3.51 Service Control Manager startup warning still on screen")

    def check_nt351_startup(self, warning_seen):
        offset = len(self.serial())
        self.run_box("cmd /c A:\\NVSCM.EXE >COM1")
        text = self.wait_serial(
            lambda log: any(line.startswith("NV scm END ") for line in log.split("\n")[:-1]),
            45, offset, operation="NT 3.51 System event log")
        failures = E.nvmewin_startup_errors(text)
        if failures:
            raise RigFault("NT 3.51 nvmewin startup failure: " + "; ".join(failures))
        if E.markers(text, "scm", "END") != ["ok"]:
            raise RigFault("NT 3.51 System event log scan failed: "
                           + ", ".join(E.markers(text, "scm", "ERROR")))
        events = E.markers(text, "scm", "EVENT")
        if warning_seen and not events:
            raise RigFault("NT 3.51 startup warning had no current-boot SCM error in the System event log")
        self.note("NT 3.51 System startup: " + ("; ".join(events) if events else "no SCM errors"))

    def follow_w2k_wizard(self):
        deadline = time.monotonic() + 180
        while time.monotonic() < deadline:
            screen = q.grab(self.port, self.scratch)
            if screens.fnh_navy(screen) < 20 and not screens.xp_logo(screen, True):
                return
            self.watcher.lookxp(screen)
            time.sleep(3)
        raise RigFault("Windows 2000 Found New Hardware wizard did not finish")

    def step(self, action, argument="", timeout=160, expected=None, *, verify_xp_startup=False):
        start = len(self.serial())
        if self.gui9:
            command = f"A:\\NV9RUN.EXE 9x {action}"
        elif self.leg.family == "9x":
            command = f"A:\\NVLEG9.BAT {action}"
        else:
            command = self.nt_command(action, argument)
        if verify_xp_startup:
            self.run_box(command, verify_xp_startup=True)
        else:
            self.run_box(command)
        prefix = f"NV {action} END "
        text = self.wait_serial(
            lambda log: any(line.startswith(prefix) for line in log.split("\n")[:-1]),
            timeout, start, operation=action)
        if expected and E.markers(text, action, "END") != [expected]:
            raise RigFault(f"guest {action} did not report {expected}")
        return text

    def nt_command(self, action, argument):
        if self.ide_kit:
            # The FAT kit can take D: or E: depending on the base and NVMe.
            # A separate child CMD expands no paths before its medium exists.
            return ("cmd /c for %d in (D E F G H) do @if exist "
                    f"%d:\\NVLEG.CMD %d:\\NVLEG.CMD {action} {argument}").rstrip()
        return f"cmd /c A:\\NVLEG.CMD {action} {argument}".rstrip()

    def reboot(self, event, request=None):
        start = len(self.serial())
        with QmpEvents(self.port + 1) as monitor:
            if request is None:
                self.request("restart")
            else:
                request()
            if self.leg.family == "legacy":
                self.wait_legacy_shutdown("restart", "RESTART", start)
            if not monitor.guest_reset(150):
                self.events[event] = False
                self.check_shutdown_error("restart", self.serial()[start:])
                raise RigFault("no guest-originated QMP RESET after restart request")
        self.events[event] = "NV restart REQUEST RESTART" in self.serial()[start:]
        if not self.events[event]:
            raise RigFault("RESET arrived without the OS restart command marker")
        self.note("Observed guest-originated QEMU RESET")
        self.desktop(follow_wizard=self.leg.family == "9x")

    def restart_repower(self, tag):
        self.events[tag] = False
        offset = len(self.serial())
        with QmpEvents(self.port + 1) as monitor:
            # Let QEMU flush and exit on the next Windows restart.
            q.qmp(self.port, "set-action", {"reboot": "shutdown"}, timeout=5)
            self.request("restart")
            if not monitor.guest_event(150, "SHUTDOWN", "guest-reset"):
                self.check_shutdown_error("restart", self.serial()[offset:])
                raise RigFault("no guest-originated QMP SHUTDOWN for a Windows restart")
        try:
            code = self.proc.wait(timeout=15)
        except subprocess.TimeoutExpired as exc:
            raise RigFault("QEMU did not exit after the Windows restart") from exc
        if code:
            raise RigFault(f"QEMU returned {code} after the Windows restart")
        if E.markers(self.serial()[offset:], "restart", "REQUEST") != ["RESTART"]:
            raise RigFault("guest reset arrived without the Windows restart command marker")
        self.note(f"Observed guest-reset shutdown, QEMU PID {self.proc.pid} exited")
        self.start(tag)
        self.events[tag] = True
        self.desktop(follow_wizard=True)

    def restart_persistence(self):
        if self.leg.family == "9x":
            self.restart_repower("restart-repower")
        else:
            self.reboot("warm-reset")

    def check_shutdown_error(self, action, text):
        errors = E.markers(text, action, "SHUTDOWN_ERROR")
        if errors:
            raise RigFault(f"guest {action} failed with Win32 error {errors[-1]}")

    def wait_legacy_shutdown(self, action, marker, offset):
        def ready(text):
            self.check_shutdown_error(action, text)
            return marker in E.markers(text, action, "REQUEST")

        try:
            self.wait_serial(ready, 55, offset, operation=action + " command")
        except RigFault:
            text = self.serial()[offset:]
            self.check_shutdown_error(action, text)
            if not E.markers(text, action, "BEGIN"):
                raise RigFault(f"guest {action} helper did not start in {self.tag}") from None
            raise

    def request(self, action):
        if self.gui9:
            self.run_box(f"A:\\NV9RUN.EXE 9x {action}")
            if self.tag in ("install", "control"):
                self.wait_serial(lambda log: "NV restart REQUEST RESTART" in log, 55,
                                 operation=action)
        elif self.leg.family == "9x":
            offset = len(self.serial())
            self.run_box(f"A:\\NVLEG9.BAT {action}")
            marker = "RESTART" if action == "restart" else "SHUTDOWN"
            self.wait_serial(lambda text: marker in E.markers(text, action, "REQUEST"),
                             55, offset, operation=action)
            # Start the Win32 shutdown directly from Explorer. A console
            # helper under COMMAND.COM keeps the DOS session open at exit.
            operation = 2 if action == "restart" else 8
            self.run_box(f"rundll32.exe shell32.dll,SHExitWindowsEx {operation}")
        else:
            self.run_box(self.nt_command(action, self.leg.family))

    def power_off(self, request=None):
        if self.tag in ("install", "control") and self.leg.family == "9x":
            self.request("restart")
            try:
                code = self.proc.wait(timeout=150)
            except subprocess.TimeoutExpired as exc:
                raise RigFault("9x staging reboot did not close QEMU") from exc
            if code:
                raise RigFault(f"QEMU returned {code} on 9x staging reboot")
            return
        samples = shutdown_samples(self.args.leg)
        if samples:
            try:
                self.power_off_9x(samples, request or (lambda: self.request("off")))
            except ShutdownNotReached as exc:
                self.note(str(exc))
                self.compare_detached_shutdown(samples)
                raise
            return
        offset = len(self.serial())
        if request is None:
            self.request("off")
        else:
            request()
        if self.leg.family == "legacy":
            self.wait_legacy_shutdown("off", "SHUTDOWN", offset)
        else:
            self.wait_serial(lambda log: "NV off REQUEST SHUTDOWN" in log, 55, offset)
        sample_path = GUEST / "shutdown" / (self.args.leg + ".ppm")
        sample = q.read_ppm(str(sample_path)) if sample_path.exists() else None
        deadline = time.monotonic() + 150
        while time.monotonic() < deadline:
            if self.leg.family == "legacy":
                self.check_shutdown_error("off", self.serial()[offset:])
            rc = self.proc.poll()
            if rc is not None:
                if rc != 0:
                    raise RigFault(f"QEMU exited with {rc} during shutdown")
                self.note("Guest shut down and QEMU exited")
                return
            if sample:
                try:
                    screen = q.grab(self.port, self.scratch)
                except (OSError, q.QmpError):
                    if self.proc.poll() != 0:
                        raise
                    continue
                if screen_contains(screen, sample):
                    tag = self.tag + "-safe-to-turn-off"
                    q.write_png(str(self.shots / f"{tag}.png"), screen)
                    try:
                        q.qmp(self.port, "quit", timeout=5)
                    except (OSError, q.QmpError):
                        if self.proc.poll() != 0:
                            raise
                    try:
                        rc = self.proc.wait(timeout=15)
                    except subprocess.TimeoutExpired as exc:
                        raise RigFault("QEMU did not exit after QMP quit at the guest halt screen") from exc
                    if rc != 0:
                        raise RigFault(f"QEMU exited with {rc} after the guest halt screen")
                    self.note("Guest reached its safe-to-turn-off screen and QEMU exited")
                    return
            time.sleep(3)
        raise RigFault("no guest power-off or matching safe-to-turn-off screen")

    def power_off_9x(self, samples, request):
        offset = len(self.serial())
        progress = None
        screen = None
        with QmpEvents(self.port + 1) as monitor:
            q.qmp(self.port, "set-action", {"reboot": "shutdown"}, timeout=5)
            request()
            self.wait_serial(lambda log: E.markers(log, "off", "REQUEST") == ["SHUTDOWN"],
                             55, offset, operation="Windows 9x shutdown command", watch_faults=False)
            deadline = time.monotonic() + 150
            while time.monotonic() < deadline:
                self.check_shutdown_error("off", self.serial()[offset:])
                if self.proc.poll() is not None:
                    self.note(confirm_9x_power_off(self.proc, monitor))
                    return
                try:
                    screen = q.grab(self.port, self.scratch)
                except (OSError, EOFError, q.QmpError) as error:
                    if not qmp_disconnected(error):
                        raise
                    note = confirm_9x_power_off(self.proc, monitor, error)
                    self.check_shutdown_error("off", self.serial()[offset:])
                    self.note(note)
                    return
                if shutdown_logo(screen, samples["9x-safe"], 74, 141):
                    q.write_png(str(self.shots / f"{self.tag}-safe-to-turn-off.png"), screen)
                    quit_error = None
                    try:
                        q.qmp(self.port, "quit", timeout=5)
                    except (OSError, EOFError, q.QmpError) as exc:
                        quit_error = exc
                    try:
                        rc = self.proc.wait(timeout=15)
                    except subprocess.TimeoutExpired as exc:
                        raise RigFault("QEMU did not exit after QMP quit at the guest halt screen") from exc
                    if rc != 0:
                        raise RigFault(f"QEMU exited with {rc} after the guest halt screen")
                    if quit_error and not qmp_disconnected(quit_error) and not monitor.wait_event(5, "SHUTDOWN", lambda data:
                            data.get("reason") in ("host-qmp-quit", "guest-shutdown")):
                        raise RigFault("QEMU closed without confirming quit at the guest halt screen") from quit_error
                    self.note("Observed Windows 9x safe-to-turn-off screen and QEMU exit 0")
                    return
                if screen_contains(screen, samples["9x-password"]):
                    progress = "Enter Windows Password"
                elif "98se-shutting-down" in samples and shutdown_logo(
                        screen, samples["98se-shutting-down"], 105, 366):
                    progress = "Windows is shutting down"
                else:
                    progress = None
                time.sleep(3)
        if screen is not None:
            q.write_png(str(self.shots / f"{self.tag}-shutdown-timeout.png"), screen)
        if progress == "Enter Windows Password":
            raise ShutdownNotReached(f"{self.tag}: shutdown returned to Enter Windows Password")
        if progress:
            raise ShutdownNotReached(f"{self.tag}: shutdown timed out on '{progress}'")
        raise ShutdownNotReached(f"{self.tag}: shutdown timed out without guest power-off or halt screen")

    def compare_detached_shutdown(self, samples):
        self.capture_9x_state()
        q.stop_qemu(self.proc, self.port)
        try:
            self.start(SHUTDOWN_9X_CONTROL, attach_nvme=False)
            self.desktop()
            self.power_off_9x(samples, lambda: self.request("off"))
        except (RigFault, OSError, q.QmpError) as exc:
            self.shot("shutdown-no-nvme-failure")
            self.note(f"Shutdown comparison on the same installed overlay without NVMe did not pass: {exc}")
        else:
            self.note("Shutdown passed without NVMe on the same installed overlay. "
                      "Investigate the attached failure in the controller and driver path.")
        finally:
            if self.proc and self.proc.poll() is None:
                q.stop_qemu(self.proc, self.port)

    def accept_nt4_model(self, serial):
        if self.args.leg != "nt4" or self.legacy_model_screen or "NV OEM MODEL_UI" not in serial:
            return
        if self.matches(q.grab(self.port, self.scratch), "nt4-model"):
            self.shot("nt4-oem-model")
            self.legacy_model_screen = True
            q.send_chord(self.port, "ret")

    def install_oem(self, restart=False):
        offset = len(self.serial())
        if restart:
            # Setup can leave its windows in front of File Manager on NT 3.51.
            self.run_box(self.nt_command("oem-restart", "legacy"))
        else:
            self.run_box("cmd /c A:\\NVOEM.EXE >COM1 2>&1")
        text = self.wait_serial(lambda s: "NV install END" in s, 300, offset,
                                poll=self.accept_nt4_model, operation="OEM install")
        named = E.markers(text, "install", "NAME") == [E.NAME] or self.legacy_model_screen
        if not named or E.markers(text, "install", "RC") != ["0"]:
            raise RigFault("legacy OEM SCSI adapter setup failed")

    def install(self):
        self.start("install", attach_nvme=self.leg.family != "9x" and not self.plain_pnp)
        self.desktop(follow_wizard=self.leg.family == "9x")
        if self.leg.family == "9x":
            self.step("stage", expected="ok")
            if self.diagnostic9:
                self.step("bootlog", expected="ok")
            self.power_off()
            self.start("wizard")
            self.desktop(follow_wizard=True)
            self.step("bound", expected="ok")
        elif self.args.leg == "nt351":
            self.reboot("install-reset", request=lambda: self.install_oem(restart=True))
            return
        elif self.leg.family == "legacy":
            self.install_oem()
        else:
            offset = len(self.serial())
            source = self.leg.arch + (" prestage" if self.plain_pnp else "")
            self.run_box(self.nt_command("inst", source))
            text = self.wait_serial(lambda s: "NV install END" in s, 270, offset,
                                    signing=self.args.leg != "xp64", operation="PnP install")
            if E.markers(text, "install", "RC") not in (["0"], ["3"]):
                raise RigFault("PnP driver installation failed")
            if self.plain_pnp:
                self.power_off()
                self.start("wizard")
                self.desktop()
                # Save SetupAPI evidence before testing the binding, including failed matches.
                self.step("pnp-log", expected="ok")
                setup = floppy.get(self.work / "guest.img", "PNP.LOG")
                (self.work / "pnp-setupapi.log").write_bytes(setup)
                if not re.search(rb"(?im)^Found PCI\\CC_010802 in [^\r\n]+\\oem\d+\.inf; Device: "
                                 rb"NVMe Storage Controller \(RDC\);", setup):
                    raise RigFault("Windows 2000 SetupAPI did not record the release class-ID match")
                self.step("bound", "pnp", expected="ok")
        self.shot("adapter-install")
        if self.leg.family == "9x":
            self.restart_repower("install-restart-repower")
        else:
            self.reboot("install-reset")

    def driver_free_control(self):
        self.start("control")
        self.desktop()
        self.power_off()
        self.events["driver-free-control"] = True

    def run(self):
        if self.diagnostic9 == "control":
            self.driver_free_control()
            return
        self.install()
        if self.args.leg == "nt351":
            self.run_nt351_io()
            return
        if self.leg.disks:
            self.step("format", expected="ok", timeout=330)
        self.step("write", self.leg.family, expected="ok", timeout=700)
        self.restart_persistence()
        self.step("warm", self.leg.family, expected="ok", timeout=420)
        self.power_off()
        self.events["cold-power-off"] = True
        self.start("cold")
        self.desktop(follow_wizard=self.leg.family == "9x")
        self.step("cold", self.leg.family, expected="ok", timeout=420)
        self.power_off()

    def run_nt351_io(self):
        # When the probe's console closes, Program Manager can lose focus.
        # Arm transition observation before launching each probe-and-shutdown batch.
        self.reboot("warm-reset", request=lambda: self.step(
            "write", "legacy restart", expected="ok", timeout=700))
        self.power_off(request=lambda: self.step(
            "warm", "legacy off", expected="ok", timeout=420))
        self.events["cold-power-off"] = True
        self.start("cold")
        self.desktop()
        self.power_off(request=lambda: self.step(
            "cold", "legacy off", expected="ok", timeout=420))

    def collect(self, restored=False):
        if self.diagnostic9 == "control":
            ready = self.events.get("driver-free-control", False)
            return [("driver-free-control", ready, "Reached Explorer and verified Run/COM1"
                     if ready else "Clean desktop could not be verified")]
        serial = "\n".join(q._read(str(self.work / f"serial-{tag}.log")) for tag in (
            "install", "wizard", "install-restart-repower", "restart-repower",
            "restore-restart-repower", "cold"))
        evidence = []
        if self.legacy_model_screen:
            evidence.append(f"NV install NAME {E.NAME}")
        for phase, prefix in (("write", "I"), ("warm", "W"), ("cold", "C")):
            for tag in self.leg.images:
                filename = f"{prefix}{tag}.BIN"
                if self.ide_kit:
                    data = q.fat_read_file(str(self.args.img), str(self.work / "kit.qcow2"), filename, str(self.work))
                    if data is None:
                        continue
                else:
                    try:
                        data = floppy.get(self.work / "guest.img", filename)
                    except KeyError:
                        continue
                evidence.append(f"NV {phase} {tag}SHA {hashlib.sha256(data).hexdigest()}")
        serial += "\n" + "\n".join(evidence) + "\n"
        (self.work / "evidence.log").write_text(serial, encoding="utf-8")
        return E.checks(self.leg, serial, self.events, self.hashes, restored=restored)
