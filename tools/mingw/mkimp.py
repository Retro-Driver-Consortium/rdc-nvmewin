# mkimp.py objs...: import libraries (libscsiport.a, libhal.a, libntoskrnl.a)
# for the externals of the objects that none of them defines, with
# dlltool -k (stdcall names without @n in the DLL). Used by mkdrv.sh.
import subprocess, sys
objs = sys.argv[1:]
pre = "i686-w64-mingw32-"
def nm(*a):
    return subprocess.run([pre + "nm"] + list(a) + objs, capture_output=True, text=True, check=True).stdout
syms = set(p[1] for p in (l.split() for l in nm("-u").splitlines()) if len(p) == 2 and p[0] == "U")
syms -= set(p[2] for p in (l.split() for l in nm("--defined-only").splitlines()) if len(p) == 3)
HAL = {"KeGetCurrentIrql", "KfAcquireSpinLock", "KfReleaseSpinLock", "KfRaiseIrql", "KfLowerIrql",
       "KeStallExecutionProcessor", "KeQueryPerformanceCounter",
       "READ_PORT_UCHAR", "READ_PORT_USHORT", "READ_PORT_ULONG",
       "WRITE_PORT_UCHAR", "WRITE_PORT_USHORT", "WRITE_PORT_ULONG"}
names = {"scsiport": "SCSIPORT.SYS", "hal": "hal.dll", "ntoskrnl": "ntoskrnl.exe"}
dlls = {k: [] for k in names}
for s in sorted(syms):
    n = s[6:] if s.startswith("__imp_") else s
    if n.startswith("@"):
        exp = n[1:].split("@")[0]; entry = n
    else:
        if not n.startswith("_"): continue
        exp = n[1:]; entry = exp
    if exp.startswith("ScsiPort") or exp == "ScsiDebugPrint": dll = "scsiport"
    elif exp.startswith("Hal") or exp in HAL: dll = "hal"
    else: dll = "ntoskrnl"
    if entry not in dlls[dll]: dlls[dll].append(entry)
for k, ents in dlls.items():
    if not ents: continue
    ents.sort(key=lambda e: e.lstrip("@").split("@")[0])
    open(k + ".def", "w").write("LIBRARY %s\nEXPORTS\n%s\n" % (names[k], "\n".join("  " + e for e in ents)))
    subprocess.run([pre + "dlltool", "-k", "-d", k + ".def", "-l", "lib%s.a" % k], check=True)
    print(names[k], ents)
