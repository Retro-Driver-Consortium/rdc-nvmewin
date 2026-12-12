"""Run the real nvmecfg /diag entry point on NT with and without /trace."""

import argparse
from pathlib import Path
import subprocess
from uuid import uuid4


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("nvmecfg", type=Path, help="path to native nvmecfg.exe")
exe = parser.parse_args().nvmecfg.resolve(strict=True)

root = exe.parent / f"diag9x {uuid4().hex}"
root.mkdir()
output = root / "diag output.txt"
trace = output.with_suffix(".txt.trc")
stream = Path(str(output) + ":notice")

try:
    for flags in ([], ["/trace"]):
        result = subprocess.run([str(exe), "/diag", str(output), *flags], timeout=10)
        assert result.returncode == 1
        assert output.read_bytes() == b"Windows 9x required\r\n"
        assert not trace.exists()
        output.unlink()

    output.write_bytes(b"previous output")
    trace.write_bytes(b"previous trace")
    result = subprocess.run([str(exe), "/diag", str(output), "/trace"], timeout=10)
    assert result.returncode == 1
    assert output.read_bytes() == b"previous output"
    assert trace.read_bytes() == b"previous trace"

    result = subprocess.run([str(exe), "/diag", str(stream)], timeout=10)
    assert result.returncode == 1
    try:
        stream.read_bytes()
    except FileNotFoundError:
        pass
    else:
        raise AssertionError("NT /diag created an alternate data stream")

    missing = root / "missing" / "output.txt"
    result = subprocess.run([str(exe), "/diag", str(missing), "/trace"], timeout=10)
    assert result.returncode == 1 and not missing.parent.exists()
finally:
    output.unlink(missing_ok=True)
    trace.unlink(missing_ok=True)
    root.rmdir()

print("NT /diag exits 1, creates only a safe notice, and leaves existing output and trace intact")
