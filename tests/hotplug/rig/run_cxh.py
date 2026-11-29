"""Exercise the hot-removal fix with a command-triggered QEMU link drop."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time

import run_nv as nv

ROOT = nv.HERE.parent
NAME = "NVMe Storage Controller (RDC)"
SIGNATURE = b"CXH-RDC-NVME34-SCRATCH"
CHUNK = 65536
COUNT = 64
BATCH_DEPTH = 4
BATCH_LBAS = {4096 + i * (CHUNK // 512) for i in range(BATCH_DEPTH)}
FIRST = 1024 * 1024
DISK_SIZE = 64 * 1024 * 1024
SLOW_NAMESPACES = 32


def extra_namespaces(args):
    return range(2, 3 if args.mode == "default" else SLOW_NAMESPACES + 1)


def verify_slow_recovery(lines):
    shst = "CXH SHST COMPLETE OBSERVED"
    reset = "CXH SLOW RESET SHST=1"
    if (lines.count(shst) != 1 or lines.count(reset) != 1 or
            "CXH SLOW RESET SHST=0" in lines or lines.index(shst) >= lines.index(reset)):
        raise nv.RigFault("EN cleared without observing delayed SHST complete")
    after_reset = lines[lines.index(reset) + 1:]
    controller = "CXH DELAY IDENTIFY CNS=1 NSID=0"
    nsids = [int(line.rsplit("=", 1)[1]) for line in after_reset
             if re.fullmatch(r"CXH DELAY IDENTIFY CNS=0 NSID=\d+", line)]
    if controller not in after_reset or nsids != list(range(1, SLOW_NAMESPACES + 1)):
        raise nv.RigFault(f"Missing delayed controller/namespace Identify evidence: {nsids}")


def fixture_options(args, leg, tag):
    options = nv.qemu_args(args, args.work, leg, tag, False)
    original = args.work / "original.raw"
    options += [
        "-L", str(args.qemu.parent / "pc-bios"),
        "-blockdev", f"driver=file,node-name=original-file,filename={original}",
        "-blockdev", "driver=raw,node-name=nv0,file=original-file",
    ]
    extras = extra_namespaces(args)
    device = "nvme,serial=CXH-ORIGINAL,drive=nv0,mdts=9,ioeventfd=off"
    options += ["-device", device + (",id=cxhnvme" if extras else "")]
    for nsid in extras:
        raw = args.work / f"namespace{nsid}.raw"
        options += [
            "-drive", f"file={raw},format=raw,if=none,id=ns{nsid}",
            "-device", f"nvme-ns,bus=cxhnvme,drive=ns{nsid},nsid={nsid},shared=off",
        ]
    return options


def make_probe_disk(path, fill):
    with path.open("xb") as disk:
        disk.truncate(DISK_SIZE)
        disk.write(SIGNATURE)
        disk.seek(FIRST)
        for _ in range(COUNT):
            disk.write(bytes([fill]) * CHUNK)


def verify_pattern(path):
    with path.open("rb") as stream:
        stream.seek(FIRST)
        for block in range(COUNT):
            seed = ((block + 1) * 2654435761) & 0xFFFFFFFF
            expected = struct.pack("<16384I", *(seed ^ i for i in range(CHUNK // 4)))
            if stream.read(CHUNK) != expected:
                raise nv.RigFault(f"Original disk pattern mismatch at block {block}")


def stage(args, leg, hashes, fmt, fixed_hash):
    args.work.mkdir(parents=True, exist_ok=False)
    package = args.work / "package"
    for name in nv.package_files(leg):
        dest = package / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        source = args.pkg / name
        expected = hashes[name]
        if name.endswith("/nvmewin.sys"):
            source, expected = args.driver, fixed_hash
        shutil.copyfile(source, dest)
        if nv.sha256(dest) != expected:
            raise nv.RigFault(f"Staged file changed: {source}")
        hashes[name] = expected
    args.pkg = package
    probe_files = [args.fixture / "NVHP.EXE"]
    if not args.ide_kit:
        probe_files.append(nv.GUEST / "NVHP.CMD")
    nv.make_medium(args, args.work, leg, hashes, extra_files=probe_files, helper_dir=args.helpers)
    nv.img_command(args.img, "create", "-q", "-f", "qcow2", "-F", fmt,
                   "-b", args.base, args.work / "system.qcow2")
    make_probe_disk(args.work / "original.raw", 0)
    make_probe_disk(args.work / "replacement.raw", 0xC7)
    for nsid in extra_namespaces(args):
        with (args.work / f"namespace{nsid}.raw").open("xb") as disk:
            disk.truncate(DISK_SIZE if args.mode == "default" else 8 * 1024 * 1024)
    (args.work / "hp").mkdir()


def batch_commands(log, phase):
    return [tuple(map(int, entry)) for entry in re.findall(
        rf"(?m)^CXH BATCH {phase} LBA=(\d+) CID=(\d+) FUA=(\d+)\r?$", log
    )]


def verify_batch(log):
    held = batch_commands(log, "HELD")
    replay = batch_commands(log, "REPLAY")
    if (len(held) != BATCH_DEPTH or {lba for lba, _, _ in held} != BATCH_LBAS
            or len({cid for _, cid, _ in held}) != BATCH_DEPTH
            or any(cid & 0x8000 or fua for _, cid, fua in held)):
        raise nv.RigFault(f"Expected {BATCH_DEPTH} distinct cached, tagged writes at the drop: {held}")
    if held != replay or log.index("CXH BATCH REPLAY ") < log.index("CXH RESET AFTER HOLD s"):
        raise nv.RigFault(f"Batch replay did not follow reset in original issue order: {held} → {replay}")


class HotRemoval(nv.Reading):
    def __init__(self, args, leg, hashes):
        super().__init__(args, leg, hashes)
        self.hp = self.work / "hp"
        self.drop = self.hp / "nvctrl"
        self.reset = self.hp / "nvreset"

    def qemu_options(self, tag, attach_nvme):
        return fixture_options(self.args, self.leg, tag)

    def qemu_log(self):
        return (self.work / f"qemu-{self.tag}.log").read_text(errors="replace")

    def wait_for_hold(self, qemu_offset, serial_offset, mode):
        deadline = time.monotonic() + 75
        lba = 4096 if mode == "s" else 2048
        fua = int(self.args.mode == "write-through")
        expected = f"CXH WRITE HELD {mode} LBA={lba} FUA={fua}"
        while self.proc.poll() is None and time.monotonic() < deadline:
            log = self.qemu_log()[qemu_offset:]
            if mode == "b" and self.drop.exists() and "CXH BATCH DROP 4" in log.splitlines():
                if len(batch_commands(log, "HELD")) != BATCH_DEPTH:
                    raise nv.RigFault(f"Drop did not hold four commands: {log}")
                return time.monotonic()
            marker = self.reset if mode == "x" else self.drop
            if mode != "b" and (mode == "r" or marker.exists()) and "CXH WRITE HELD" in log:
                if expected not in log.splitlines():
                    raise nv.RigFault(f"Unexpected held WRITE, expected {expected}: {log}")
                return time.monotonic()
            serial = self.serial()[serial_offset:]
            if "CXH END " in serial:
                raise nv.RigFault(f"Probe exited before a target WRITE entered QEMU: {serial}")
            time.sleep(0.05)
        raise nv.RigFault(f"QEMU did not hold the target NVMe WRITE: {self.serial()[serial_offset:]}")

    def reboot(self, event, request=None):
        if event == "install-reset":
            level = 2 if self.args.mode == "write-through" else 1
            offset = self.probe("c" if level == 2 else "n")
            marker = f"CXH CONFIG HOTPLUG={level} "
            self.wait_serial(lambda s: marker + "OK" in s or marker + "FAIL" in s,
                             35, offset, operation=f"HOTPLUG={level} configuration")
            if marker + "OK" not in self.serial()[offset:]:
                raise nv.RigFault(f"Guest failed to configure HOTPLUG={level}")
        return super().reboot(event, request)

    def probe(self, mode):
        if not self.ide_kit:
            command = f"A:\\NVHP.CMD {mode}"
            if mode == "h":
                return self.launch_w2k_hole_probe(command)
            return self.run_box(command, verify_w2k=True)
        command = ("cmd.exe /c for %d in (D E F G H) do @if exist %d:\\NVHP.EXE "
                   f"%d:\\NVHP.EXE {mode}>COM1 2>&1")
        offset = len(self.serial())
        self.run_box(command)
        return offset

    def launch_w2k_hole_probe(self, command):
        ack = re.compile(r"(?m)^CXH MODE h\r?\n")

        def acknowledged_or_shell_error(text):
            if ack.search(text):
                return True
            if "CXH " in text:
                return False
            screen = nv.q.grab(self.port, self.scratch)
            if not nv.w2k_shell_launch_error(screen):
                return False
            path = self.shots / f"{self.tag}-typed-{self.command_count:03d}-shell-error.png"
            nv.q.write_png(str(path), screen)
            return True

        for attempt in (1, 2):
            offset = self.run_box(command, verify_w2k=True)
            observed = self.wait_serial(acknowledged_or_shell_error, 25, offset,
                                        operation="fresh CXH MODE h launch acknowledgement")
            if ack.search(observed):
                return offset
            # Serial can advance while the screen is being captured.
            fresh = self.serial()[offset:]
            if ack.search(fresh):
                return offset
            if "CXH " in fresh or attempt == 2:
                raise nv.RigFault(f"Windows 2000 shell could not launch {command!r}")
            self.note(f"Confirmed Windows 2000 shell launch error for {command!r}; retrying once")
            nv.q.send_chord(self.port, "ret")
            time.sleep(1)

    def finish_probe(self, offset, mode, timeout):
        log = self.wait_serial(lambda s: bool(re.search(r"(?m)^CXH END (OK|FAIL)\r?$", s)),
                               timeout, offset, operation=f"hot-removal probe {mode}")
        lines = [line for line in log.splitlines() if line.startswith("CXH ")]
        required = [f"CXH MODE {mode}", "CXH INSTALLED MATCH 3.4.0.0", "CXH BEGIN", "CXH END OK"]
        if mode in ("b", "s"):
            required += ["CXH WRITES 64", "CXH FLUSH OK", "CXH VERIFIED 64"]
        if mode == "b":
            required += ["CXH BATCH VERIFIED 4"]
        if mode == "v":
            required += ["CXH VERIFIED 64"]
        if mode == "a":
            required += ["CXH LUNS 1 2"]
        if mode == "h":
            required += ["CXH LUNS 1 0"]
        if mode == "r":
            required += ["CXH READONLY IOCTL OK", "CXH HELD WRITE OK"]
        errors = re.findall(r"(?m)^CXH WRITE ERROR ([1-9][0-9]*) BLOCK ([0-9]+)\r?$", log)
        expected_blocks = {"b": [], "s": [], "v": [], "r": [],
                           "x": ["0", "1"], "p": ["0", "1"],
                           "a": [], "h": []}[mode]
        if (any(lines.count(line) != 1 for line in required)
                or [block for _, block in errors] != expected_blocks):
            raise nv.RigFault(f"Unexpected probe {mode} result: {lines}")
        self.note(f"Probe {mode}: {'; '.join(lines)}")

    def replace_backend(self):
        replacement = str(self.work / "replacement.raw")
        nv.q.qmp(self.port, "blockdev-add", {
            "driver": "file", "node-name": "replacement-file", "filename": replacement,
        }, timeout=3)
        nv.q.qmp(self.port, "blockdev-reopen", {"options": [
            {"driver": "raw", "node-name": "nv0", "file": "replacement-file"},
        ]}, timeout=3)
        (self.hp / "replacement").touch(exist_ok=False)

    def exercise_permanent_removal(self, pci_absent=True):
        hidden = self.hp / "hide-ns2"
        check_hole = self.args.mode == "default"
        if check_hole:
            self.finish_probe(self.probe("a"), "a", 45)
            hidden.touch(exist_ok=False)
            self.finish_probe(self.probe("h"), "h", 45)
        arm = self.hp / "arm-permanent"
        absent = self.hp / "permanent"
        if pci_absent:
            absent.touch(exist_ok=False)
        arm.touch(exist_ok=False)
        qemu_offset = len(self.qemu_log())
        offset = self.probe("p")
        started = self.wait_for_hold(qemu_offset, offset, "p")
        arm.unlink()
        self.wait_serial(lambda s: "CXH WRITE ERROR" in s, 7, offset,
                         operation="permanently removed write retirement")
        elapsed = time.monotonic() - started
        if not 2.8 <= elapsed <= 7:
            raise nv.RigFault(f"Permanent removal completed outside the expiry window ({elapsed:.2f}s)")
        self.finish_probe(offset, "p", 10)
        log = self.qemu_log()[qemu_offset:]
        evidence = "CXH PCI CONFIG ABSENT" if pci_absent else "CXH PCI BUS MASTER CLEARED"
        contradictory = "CXH PCI BUS MASTER CLEARED" if pci_absent else "CXH PCI CONFIG ABSENT"
        if (evidence not in log or contradictory in log or "CXH RESET AFTER HOLD" in log or
                "CXH WRITE RESUBMITTED" in log or not self.drop.exists()):
            raise nv.RigFault(f"Permanent removal did not retire the write with PCI/MMIO absent: {log}")
        self.note(f"Expired write retired in {elapsed:.2f}s. {evidence}")
        # Both failed writes have returned while the original link is dark.
        # Restore the endpoint in the same guest, with NSID 2 visible again.
        time.sleep(max(0, 3.5 - (time.monotonic() - started)))
        if check_hole:
            hidden.unlink()
        if pci_absent:
            absent.unlink()
        self.drop.unlink()
        stop = time.monotonic() + 40
        while "CXH RESET AFTER HOLD p" not in self.qemu_log()[qemu_offset:]:
            if time.monotonic() >= stop:
                raise nv.RigFault("No reset after restoring the original endpoint")
            time.sleep(0.05)
        time.sleep(1)  # Let identity verification and queue setup finish.
        self.finish_probe(self.probe("v"), "v", 90)
        if check_hole:
            self.finish_probe(self.probe("a"), "a", 45)
        log = self.qemu_log()[qemu_offset:]
        if log.splitlines().count("CXH RESET AFTER HOLD p") != 1 or "CXH WRITE RESUBMITTED" in log:
            raise nv.RigFault(f"Late return did not reset cleanly without replay: {log}")
        self.note("Same endpoint accepted new I/O in the original guest after expiry")

    def exercise_drop(self, mode):
        arm = self.hp / {
            "b": "arm-batch", "s": "arm-short",
            "x": "arm-replacement", "r": "arm-readonly",
        }[mode]
        qemu_offset = len(self.qemu_log())
        slow = self.hp / "slow-admin"
        if mode == "s":
            slow.touch(exist_ok=False)
        arm.touch(exist_ok=False)
        offset = self.probe(mode)
        started = self.wait_for_hold(qemu_offset, offset, mode)
        arm.unlink()
        self.note(f"QEMU held {BATCH_DEPTH if mode == 'b' else 1} in-flight write(s) for probe {mode}")
        if mode == "r":
            self.wait_serial(lambda s: "CXH READONLY IOCTL " in s or "CXH END " in s,
                             8, offset, operation="Get Features while write is held")
            if ("CXH READONLY IOCTL OK" not in self.serial()[offset:] or
                    "CXH READONLY GET FEATURES WHILE WRITE HELD" not in self.qemu_log()[qemu_offset:]):
                raise nv.RigFault("Get Features did not complete while the original write was held")
            self.drop.touch(exist_ok=False)
            started = time.monotonic()
        if mode == "x":
            self.replace_backend()
        while time.monotonic() - started < 1.4:
            if "CXH END " in self.serial()[offset:]:
                raise nv.RigFault(f"Probe {mode} returned while old queues could still DMA")
            time.sleep(0.05)
        if time.monotonic() - started >= 2.5:
            raise nv.RigFault("Link returned too late for the short-window test")
        if mode == "x":
            self.reset.unlink()
        else:
            self.drop.unlink()
        self.finish_probe(offset, mode, 90)
        if mode == "s":
            slow.unlink()
        log = self.qemu_log()[qemu_offset:]
        fixture_mode = "s" if mode == "b" else mode
        reset = f"CXH RESET AFTER HOLD {fixture_mode}"
        shutdown = f"CXH NORMAL SHUTDOWN AFTER HOLD {fixture_mode}"
        lines = log.splitlines()
        if lines.count(reset) != 1 or lines.count(shutdown) != 1 or lines.index(shutdown) > lines.index(reset):
            raise nv.RigFault(f"Missing normal shutdown before reset for probe {mode}: {log}")

        if mode == "x":
            if (lines.count("CXH RESET CFS OBSERVED") != 1 or self.drop.exists() or
                    lines.count("CXH REPLACEMENT SERIAL") < 2 or
                    "CXH WRITE RESUBMITTED" in log or "CXH REPLACEMENT WRITE" in log):
                raise nv.RigFault(f"Expected replacement refusal after a readable-BAR reset: {log}")
            return

        if mode in ("b", "s") and lines.count("CXH BLANK SERIAL") != 1:
            raise nv.RigFault("The short drop did not exercise a transient blank serial")
        if mode == "b":
            verify_batch(log)
        elif mode == "s":
            verify_slow_recovery(lines)
            self.note(f"Delayed SHST and Identify passed for all {SLOW_NAMESPACES} namespaces")
            resumed = "CXH WRITE RESUBMITTED s LBA=4096 FUA=1"
            if lines.count(resumed) != 1 or lines.index(reset) > lines.index(resumed):
                raise nv.RigFault("The write-through command did not replay with FUA after reset")
        elif mode == "r":
            admin = "CXH READONLY GET FEATURES WHILE WRITE HELD"
            resumed = "CXH WRITE RESUBMITTED r LBA=2048 FUA=0"
            if (lines.count(admin) != 1 or lines.count(resumed) != 1 or
                    not lines.index(admin) < lines.index(shutdown) < lines.index(resumed)):
                raise nv.RigFault("The write did not replay after the read-only IOCTL")

    def run(self):
        replacement = self.work / "replacement.raw"
        before = nv.sha256(replacement)
        self.install()
        bound = self.step("bound", "pnp", expected="ok")
        if nv.E.markers(bound, "bound", "NAME") != [NAME] or [
                item.casefold() for item in nv.E.markers(bound, "bound", "BIND")] != ["nvmewin"]:
            raise nv.RigFault("Unexpected NVMe name or service binding")
        versions = nv.E.markers(bound, "bound", "REGVER")
        if versions and versions != ["3.4.0.0"]:
            raise nv.RigFault(f"Unexpected driver registry version: {versions}")
        if "CXH NAMESPACE NGUID=0 EUI64=0" not in self.qemu_log():
            raise nv.RigFault("Test namespace did not report both identifiers as zero")
        self.exercise_drop("b" if self.args.mode == "default" else "s")
        if self.args.mode == "default":
            self.exercise_drop("r")
        self.exercise_permanent_removal(pci_absent=self.args.mode == "default")
        self.exercise_drop("x")
        nv.q.qmp(self.port, "quit", timeout=10)
        if self.proc.wait(timeout=30):
            raise nv.RigFault("QEMU reported an error closing the test disks")
        verify_pattern(self.work / "original.raw")
        if nv.sha256(replacement) != before:
            raise nv.RigFault("Replacement disk content changed")
        self.note(f"Host readback matched all 64 blocks and replacement SHA-256 {before}")


def verify_fixture(args):
    build = json.loads((args.fixture / "SHA256.json").read_text(encoding="utf-8"))
    required = {
        "bin/2KXP/i386/nvmewin.sys", "NVHP.EXE", "NVHP.CMD",
        "qemu/qemu-system-x86_64.exe", "qemu/qemu-img.exe", "qemu/pc-bios/bios-256k.bin",
    }
    if not required <= build.keys():
        raise nv.RigFault("Test artifact manifest is incomplete")
    for name, digest in build.items():
        path = (args.fixture / name).resolve()
        if not path.is_relative_to(args.fixture) or nv.sha256(path) != digest:
            raise nv.RigFault(f"Test artifact failed SHA-256: {name}")
    # The repo copy is placed on the Windows 2000 floppy.
    if nv.sha256(nv.GUEST / "NVHP.CMD") != build["NVHP.CMD"]:
        raise nv.RigFault("Repository NVHP.CMD differs from the fixture manifest")
    return build["bin/2KXP/i386/nvmewin.sys"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("leg", choices=("w2k", "xp"))
    parser.add_argument("--mode", choices=("default", "write-through"), default="default")
    parser.add_argument("--inputs", type=Path, default=ROOT / "inputs",
                        help="root containing fixture, release, helpers and bases")
    parser.add_argument("--base", type=Path, help="override the pinned base's path")
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--port", type=int, required=True)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--dry-run", action="store_true")
    modes.add_argument("--stage-only", action="store_true")
    args = parser.parse_args()
    if not 1024 <= args.port <= 65516:
        parser.error("a valid GUESTQ_PORTBASE is required")
    if not (args.dry_run or args.stage_only) and (
            not os.getenv("GUESTQ_OWNER") or not os.getenv("GUESTQ_ID")
            or str(args.port) != os.getenv("GUESTQ_PORTBASE")):
        parser.error("guest launch requires the guestq environment")
    inputs = args.inputs.resolve()
    args.work = args.work.resolve()
    entry = json.loads((ROOT / "bases.json").read_text(encoding="utf-8"))[args.leg]
    args.base = (args.base or inputs / "bases" / entry["file"]).resolve()
    args.base_hash = entry["sha256"]
    args.fixture = inputs / "fixture"
    args.qemu = args.fixture / "qemu/qemu-system-x86_64.exe"
    args.img = args.qemu.with_name("qemu-img.exe")
    args.pkg = inputs / "release"
    args.driver = args.fixture / "bin/2KXP/i386/nvmewin.sys"
    args.helpers = inputs / "helpers"
    args.ide_kit = args.leg == "xp"
    leg = nv.E.LEGS[args.leg]
    reading = None
    try:
        if args.base.stat().st_size != entry["bytes"]:
            raise nv.RigFault(f"Unexpected base length: {args.base}")
        hashes = nv.verify_release(args.pkg)
        driver_hash = verify_fixture(args)
        fmt = nv.preflight(args, hashes, leg)
        for name in ("nvinst.exe", "nvprobe.exe"):
            if not (args.helpers / name).is_file():
                raise nv.RigFault(f"Missing guest helper: {args.helpers / name}")
        print(f"Mode {args.mode}. Verified {len(hashes)} release hashes and base {args.base} ({entry['bytes']} bytes)")
        print(subprocess.list2cmdline([str(args.qemu), *fixture_options(args, leg, "install")]))
        if args.dry_run:
            return 0
        stage(args, leg, hashes, fmt, driver_hash)
        if args.stage_only:
            return 0
        os.environ["QEMU_HP_DIR"] = str(args.work / "hp")
        reading = HotRemoval(args, leg, hashes)
        reading.run()
        return 0
    except (nv.RigFault, nv.q.QmpError, OSError, ValueError, subprocess.TimeoutExpired) as exc:
        print(f"cxH {args.leg}/{args.mode}: {exc}", file=sys.stderr)
        if reading:
            reading.shot("failure")
        return 1
    finally:
        if reading and reading.proc and reading.proc.poll() is None:
            nv.q.stop_qemu(reading.proc, args.port)


if __name__ == "__main__":
    sys.exit(main())
