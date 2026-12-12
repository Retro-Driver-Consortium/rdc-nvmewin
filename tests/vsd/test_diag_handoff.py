"""Check the interrupt ordering around DCB reads and the IOS handoff."""

from pathlib import Path
import re


source = (Path(__file__).resolve().parents[2] / "src/9X/vsd/vsd.c").read_text()


def body(name):
    start = re.search(rf"(?m)^[^\n]+\b{name}\([^;\n]*\)\n\{{", source).end()
    return source[start:source.index("\n}", start)]


current = body("VsdDiagDiskCurrent")
assert current.index("VsdDiagClaim(") < current.index("dcb->")

disk = body("VsdDiagDisk")
assert (disk.index("flags = VsdIrqSave()") < disk.index("*generation = VsdDiagClaim(")
        < disk.index("VsdDiagDiskCurrent(dcb, *generation)") < disk.index("VsdIrqRestore(flags)"))

submit = body("VsdDiagSubmit")
assert "VsdDiagDisk(&generation)" in submit
criteria = submit.index("VsdIlb.ILB_int_io_criteria_rtn)(iop)")
before = submit[submit.rindex("flags = VsdIrqSave()", 0, criteria):criteria]
assert "VsdDiagDiskCurrent(dcb, generation)" in before
handoff = submit.index("VsdIosSubmit(")
assert (criteria < submit.index("VsdIrqSave()", criteria)
        < submit.index("VsdDiagDiskCurrent(dcb, generation)", criteria) < handoff)
# Restore calls nested in error branches are fine because those paths return.
assert not re.search(r"(?m)^    VsdIrqRestore", submit[criteria:handoff])
assert submit[handoff:].index("VsdIrqRestore(flags)") < submit[handoff:].index("return NVME_VSD_DIAG_PENDING")
print("VSD validates the DCB after IOS criteria and hands off while interrupts are masked")
