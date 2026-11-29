"""Run the driver's real recovery stages against a timed controller double."""

import argparse
import os
import shutil
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--src", type=Path, default=ROOT.parents[2] / "src",
                    help="driver source directory containing the hot-plug recovery changes")
parser.add_argument("--out", type=Path, default=ROOT.parent / "out/bench")
parser.add_argument("--cc", default=os.getenv("CC", "gcc"))
parser.add_argument("--w9x", action="store_true", help="exercise the 9x recovery IRQ path")
args = parser.parse_args()
SRC = args.src.resolve()
OUT = args.out.resolve()
compiler = shutil.which(args.cc)
if compiler is None:
    parser.error(f"C compiler not found: {args.cc}")
gcc = Path(compiler).resolve()
OUT.mkdir(parents=True, exist_ok=True)
cmd = (SRC / "nvmecmd.c").read_text()
main = (SRC / "nvmemain.c").read_text()
satl = (SRC / "nvmesatl.c").read_text()
util = (SRC / "nvmeutil.c").read_text()
header = (SRC / "nvment.h").read_text()


def extract(source, name):
    signature = re.search(r"(?m)^(?:static )?(?:BOOLEAN|VOID|ULONG|USHORT|UCHAR|PSCSI_REQUEST_BLOCK|SCSI_ADAPTER_CONTROL_STATUS) " + name
                          + r"\([^;]*?\)\n\{", source)
    if signature is None:
        raise ValueError(name)
    return source[signature.start():source.index("\n}", signature.end()) + 2]


def enum(source, key):
    return re.search(r"enum \{\s*" + key + r"[^}]+\};", source).group()


prelude = (ROOT / "test-cxh10-double.c").read_text()
types, model, checks = prelude.split("/* DRIVER INSERT */\n")
constants = "\n".join(line for line in header.splitlines() if re.match(
    r"#define (NVMENT_(?:HOTPLUG_[A-Z_]+|PORT_SHUTDOWN_USEC|ADMIN_TIMEOUT_MS|"
    r"MAX_LUNS|MISSED_IRQ_LIMIT|TARGETS|LUNS_PER_TARGET|WATCHDOG_USEC)|ADMIN_CID_SYNC)\s", line))
functions = [
    (main, names) for names in (
        "NvmeSrbTimeLeft NvmeCanHoldRequest NvmeNextRequest",
        "NvmeTrackIssued NvmeTrackWrite NvmeUnlinkIssued NvmeMarkSuperseded NvmeCompleteSrb",
        "NvmeHoldRequest NvmeTakeHeldRequest NvmePushHeldRequest NvmeFailIssuedRequests NvmeFailHeldRequests",
    )
] + [
    (satl, "ScsiSetSense"),
    (cmd, "NvmeSetupStall NvmeAdminSync NvmeCreateIoCQ NvmeCreateIoSQ NvmeCreateIoQueues"),
    (cmd, "NvmeRejectSetup NvmeSameSavedNamespace"),
    (cmd, "NvmeIdentifyInto NvmeIdentifySync NvmeHasBytes NvmeReadNamespaceIds"),
    (cmd, "NvmeMissingNamespaceIds NvmeNamespaceIdentityIncomplete NvmeIdentifyNamespaces"),
    (cmd, "NvmeConfigureAer NvmePreserveCache NvmeStartReady"),
    (cmd, "NvmeIdentityTextPresent NvmeControllerIdentityPresent"),
    (cmd, "NvmeStartController NvmeSaveIdentity NvmeMatchNamespaces"),
    (main, "NvmeRestorePciDecode"),
    (cmd, "NvmeDiscardSetup NvmeReinitialize NvmeCheckState"),
    (main, "NvmeBeginRecovery NvmeTryRecovery NvmeReplayIssued NvmeFunctionAbsent NvmeTakeOffline"),
    (main, "NvmeRetireUnreachable NvmeRecoverDrop NvmeResetForPort HwResetBus"),
    (main, "NvmeAbortMatches NvmeAbortRequest"),
    (main, "HwStartIo NvmeTimer NvmeArmWatchdog NvmeArmHotPlug HwAdapterControl HwAdapterState"),
]
env = dict(os.environ, PATH=str(gcc.parent) + os.pathsep + os.environ["PATH"],
           TEMP=str(OUT), TMP=str(OUT), TMPDIR=str(OUT))


def compile_and_run(name, contents):
    source = OUT / (name + ".c")
    source.write_text(contents)
    exe = OUT / (name + ".exe")
    subprocess.run([str(gcc), "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(SRC),
                    str(source), "-o", str(exe)], cwd=OUT, env=env, check=True)
    subprocess.run([str(exe)], cwd=OUT, env=env, check=True)


names = ("NvmePciBarRelocated NvmeReadPciIdentityDword NvmeReadPciExtendedDword NvmeReadPciDsn "
         "NvmePciIdentity NvmeFencedCommand NvmeSavePciIdentity NvmePciIdentityMatches NvmeFencePci")
identity = [enum(util, "PciDsnUnavailable")]
identity += [extract(util, name) for name in names.split()]
port = [extract(util, "PciSelect"), extract(util, "NvmeReadPciPortDword")]
port += identity[:-3]
port += [enum(util, "PciPortRead"), extract(util, "NvmePciPortWriteMatches")]
# Replace only privileged interrupt instructions. The real selector and
# write gate run against the port double, including order of logging.
access = extract(util, "NvmeAccessPciPorts")
masks = iter(("    flags = masked; masked = TRUE;", "    masked = flags;"))
access, count = re.subn(r"#ifdef _MSC_VER\n.*?\n#endif", lambda _: next(masks), access, flags=re.S)
assert count == 2
port += [access, extract(util, "NvmeProbeRecoveryPci")] + identity[-3:]
harness = (ROOT / "test-pci-recovery.c").read_text()
pci_constants = harness.split("/* PCI CONSTANTS */")[1]
pci_fields = harness.split("/* PCI FIELDS */")[1]
pci_model = harness.split("/* PCI MODEL */")[1]
pci_code = "\n\n".join(port if args.w9x else identity)
if args.w9x:
    pci_code += "\n#undef NVMENT_W9X"
types = types.replace("/* PCI CONSTANTS */", pci_constants).replace("/* PCI FIELDS */", pci_fields)
model = model.replace("/* PCI MODEL */", pci_model)
parts = [constants, types, model, pci_code, enum(cmd, "HpCreateCq"), enum(cmd, "HpStartReady")]
for driver, names in functions:
    for name in names.split():
        part = extract(driver, name)
        if name == "HwAdapterState":
            part = part.replace("IN PVOID Context,", "IN PVOID Context __attribute__((unused)),")
        if args.w9x and name in {"NvmeBeginRecovery", "NvmeReinitialize"}:
            part = "#define NVMENT_W9X\n" + part + "\n#undef NVMENT_W9X"
        parts.append(part)
if args.w9x:
    parts.insert(0, "#define TEST_W9X\n#define NVMENT_W9X")
parts += [checks]
compile_and_run("test-recovery", "\n\n".join(parts))
compile_and_run("test-pci-recovery-nt", harness.replace("/* DRIVER INSERT */", "\n\n".join(identity)))
compile_and_run("test-pci-recovery-9x", "#define NVMENT_W9X\n" +
                harness.replace("/* DRIVER INSERT */", "\n\n".join(port)))

# Conservatively follow direct calls in both OS branches. The mapping entry
# points belong to discovery and BIOS handoff, outside the recovery graph.
definitions = {}
for path in SRC.glob("*.c"):
    source = path.read_text()
    for match in re.finditer(r"(?m)^(?![ \t])[^;{}\n]*?\b(\w+)\([^;{}]*?\)\n\{", source):
        name = match[1]
        definitions[name] = source[match.end():source.index("\n}", match.end())]

def check_no_mapping(name, chain, visited):
    assert name not in {"NvmeMapPhysToLinear", "ScsiPortGetDeviceBase"}, " -> ".join(chain + [name])
    if name in visited:
        return
    visited.add(name)
    for target in re.findall(r"\b(\w+)\s*\(", definitions.get(name, "")):
        check_no_mapping(target, chain + [name], visited)

for entry in ("NvmeTimer", "HwResetBus", "HwAdapterState", "HwAdapterControl", "NvmeReinitialize"):
    assert entry in definitions, entry
    reached = set()
    check_no_mapping(entry, [], reached)
    if entry in {"NvmeTimer", "HwResetBus", "HwAdapterState", "HwAdapterControl"}:
        assert "NvmeFencePci" in reached, entry
print("No physical mapping calls reachable from timer, reset, stop or reinitialization")
