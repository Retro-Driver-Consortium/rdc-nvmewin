/* rdbench.c - sequential/random read or write throughput of a whole disk
   through \\.\PhysicalDriveN, with N overlapped requests in flight
   (Windows NT 4.0 and later, 2000/XP/x64; msvcrt.dll).

   Copyright (c) 2026 ages2001
   License: the license of the driver it is part of (LICENSE in the repository root)

   rdbench <disk number> [block KB] [queue depth 1-64] [total MB] [r|w|rr] [seconds]
     r  = sequential read (default), rr = random read (block-aligned),
     w  = sequential WRITE (destroys the disk's data; asks first).
   Prints MB/s (10^6 bytes), I/O per second and the CPU time used by the
   whole system during the run (GetSystemTimes where present). */
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef BOOL (WINAPI *GST)(LPFILETIME, LPFILETIME, LPFILETIME);

static ULONGLONG ft(FILETIME f) { return ((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime; }

static ULONG rnd = 12345;
static ULONG next_rand(void) { rnd = rnd * 1103515245UL + 12345UL; return rnd >> 1; }

int main(int argc, char **argv)
{
    char path[64];
    HANDLE h;
    DISK_GEOMETRY g;
    DWORD got, i;
    ULONG blockKb = 1024, qd = 32, totalMb = 4096, seconds = 0, mode = 0;
    ULONGLONG diskBytes, blocks, nextBlock = 0, issued = 0, done = 0, limit, bytesDone = 0;
    LARGE_INTEGER f, t0, t1;
    OVERLAPPED *ov;
    PUCHAR *buf;
    HANDLE *ev;
    BOOL failed[MAXIMUM_WAIT_OBJECTS];
    GST gst;
    FILETIME a0, k0, u0, a1, k1, u1;
    BOOL haveCpu = FALSE;
    double secs, mbs;
    ULONG errors = 0;

    if (argc > 2) blockKb = strtoul(argv[2], NULL, 0);
    if (argc > 3) qd = strtoul(argv[3], NULL, 0);
    if (argc > 4) totalMb = strtoul(argv[4], NULL, 0);
    if (argc > 5) mode = !strcmp(argv[5], "w") ? 1 : !strcmp(argv[5], "rr") ? 2 : 0;
    if (argc > 6) seconds = strtoul(argv[6], NULL, 0);
    if (argc < 2 || blockKb < 1 || blockKb > 65536 || qd < 1 || qd > MAXIMUM_WAIT_OBJECTS) {
        printf("rdbench <disk number> [block KB] [queue depth 1-64] [total MB] [r|w|rr] [seconds]\n");
        return 1;
    }
    sprintf(path, "\\\\.\\PhysicalDrive%s", argv[1]);
    if (mode == 1) {
        char c[8];
        printf("WRITE test destroys the data on %s. Type YES: ", path);
        if (!fgets(c, sizeof(c), stdin) || strncmp(c, "YES", 3)) return 1;
    }
    h = CreateFile(path, GENERIC_READ | (mode == 1 ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE,
                   NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) { printf("open %s: error %lu\n", path, GetLastError()); return 1; }
    if (!DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0, &g, sizeof(g), &got, NULL)) {
        printf("geometry: error %lu\n", GetLastError()); return 1;
    }
    diskBytes = (ULONGLONG)g.Cylinders.QuadPart * g.TracksPerCylinder * g.SectorsPerTrack * g.BytesPerSector;
    blocks = diskBytes / ((ULONGLONG)blockKb * 1024);
    if (blocks == 0) { printf("disk too small\n"); return 1; }
    limit = (ULONGLONG)totalMb * 1048576 / ((ULONGLONG)blockKb * 1024);
    if (limit == 0) limit = 1;

    ov = (OVERLAPPED *)calloc(qd, sizeof(OVERLAPPED));
    buf = (PUCHAR *)calloc(qd, sizeof(PUCHAR));
    ev = (HANDLE *)calloc(qd, sizeof(HANDLE));
    for (i = 0; i < qd; i++) {
        buf[i] = (PUCHAR)VirtualAlloc(NULL, blockKb * 1024, MEM_COMMIT, PAGE_READWRITE);
        ev[i] = CreateEvent(NULL, TRUE, FALSE, NULL);
        if (!buf[i] || !ev[i]) { printf("out of memory\n"); return 1; }
        memset(buf[i], 0x5A, blockKb * 1024);
    }
    gst = (GST)GetProcAddress(GetModuleHandle("kernel32.dll"), "GetSystemTimes");
    QueryPerformanceFrequency(&f);
    if (gst) haveCpu = gst(&a0, &k0, &u0);
    QueryPerformanceCounter(&t0);

#define ISSUE(k) do { \
        ULONGLONG b = (mode == 2) ? ((((ULONGLONG)next_rand() << 31) | next_rand()) % blocks) : (nextBlock++ % blocks); \
        ULONGLONG off = b * blockKb * 1024; \
        memset(&ov[k], 0, sizeof(OVERLAPPED)); \
        ov[k].Offset = (DWORD)off; ov[k].OffsetHigh = (DWORD)(off >> 32); ov[k].hEvent = ev[k]; \
        ResetEvent(ev[k]); \
        failed[k] = FALSE; \
        if (!(mode == 1 ? WriteFile(h, buf[k], blockKb * 1024, NULL, &ov[k]) \
                        : ReadFile(h, buf[k], blockKb * 1024, NULL, &ov[k])) && GetLastError() != ERROR_IO_PENDING) { \
            failed[k] = TRUE; \
            errors++; SetEvent(ev[k]); \
        } \
        issued++; \
    } while (0)

    for (i = 0; i < qd && issued < limit; i++) ISSUE(i);
    while (done < issued) {
        DWORD w = WaitForMultipleObjects(qd, ev, FALSE, 60000);
        DWORD k;
        if (w == WAIT_TIMEOUT) { printf("timeout: %.0f of %.0f done\n", (double)done, (double)issued); break; }
        k = w - WAIT_OBJECT_0;
        if (k >= qd) { printf("wait error %lu\n", GetLastError()); break; }
        if (!failed[k]) {
            if (!GetOverlappedResult(h, &ov[k], &got, FALSE) || got != blockKb * 1024) errors++;
            else bytesDone += got;
        }
        done++;
        ResetEvent(ev[k]);
        if (seconds) {
            QueryPerformanceCounter(&t1);
            if ((ULONGLONG)(t1.QuadPart - t0.QuadPart) >= (ULONGLONG)seconds * f.QuadPart) limit = issued;
        }
        if (issued < limit) ISSUE(k);         /* else the slot stays idle: its event is reset */
    }
    QueryPerformanceCounter(&t1);
    secs = (double)(t1.QuadPart - t0.QuadPart) / (double)f.QuadPart;
    mbs = secs > 0 ? (double)bytesDone / secs / 1e6 : 0;
    printf("%s %s: %lu KB x QD %lu, %.0f MB in %.3f s: %.1f MB/s, %.0f IO/s, %lu errors\n",
           path, mode == 1 ? "write" : mode == 2 ? "random read" : "read", blockKb, qd,
           (double)(bytesDone / 1048576), secs, mbs, secs > 0 ? (double)done / secs : 0, errors);
    if (haveCpu && gst(&a1, &k1, &u1)) {
        ULONGLONG idle = ft(a1) - ft(a0), total = (ft(k1) - ft(k0)) + (ft(u1) - ft(u0));
        if (total) printf("CPU busy %.1f %% (all processors)\n", 100.0 * (double)(total - idle) / (double)total);
    }
    CloseHandle(h);
    return errors ? 2 : 0;
}
