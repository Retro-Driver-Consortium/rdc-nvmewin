/* Raw-disk hot-removal probe for Windows 2000 and XP. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <ntddscsi.h>

#define FIRST (1024UL * 1024)
#define CHUNK (64UL * 1024)
#define CHUNKS 64
#define BATCH_START 16
#define BATCH_DEPTH 4
static const char marker[] = "CXH-RDC-NVME34-SCRATCH";
static DWORD *data;
static char disk_path[40];
static BYTE install1[4096], install2[4096], version[4096];

static void say(const char *line)
{
    DWORD bytes;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), line, (DWORD)lstrlenA(line), &bytes, NULL);
}

static BOOL equal(const BYTE *a, const BYTE *b, DWORD n)
{
    DWORD i;
    for (i = 0; i < n; i++) if (a[i] != b[i]) return FALSE;
    return TRUE;
}

static BOOL probe_driver(void)
{
    HANDLE one, two;
    DWORD n, m, size, unused;
    UINT available;
    char path[MAX_PATH];
    VS_FIXEDFILEINFO *v;
    BOOL ok = FALSE;

    if (!GetSystemDirectoryA(path, sizeof(path) - 32)) return FALSE;
    lstrcatA(path, "\\drivers\\nvmewin.sys");
    size = GetFileVersionInfoSizeA(path, &unused);
    if (size == 0 || size > sizeof(version) ||
        !GetFileVersionInfoA(path, 0, size, version) ||
        !VerQueryValueA(version, "\\", (LPVOID *)&v, &available) ||
        available < sizeof(*v) || v->dwSignature != 0xfeef04bd ||
        v->dwFileVersionMS != 0x00030004 || v->dwFileVersionLS != 0) return FALSE;
    one = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    two = CreateFileA("C:\\NV34\\i386\\nvmewin.sys", GENERIC_READ, FILE_SHARE_READ,
                      NULL, OPEN_EXISTING, 0, NULL);
    if (one != INVALID_HANDLE_VALUE && two != INVALID_HANDLE_VALUE) {
        while (ReadFile(one, install1, sizeof(install1), &n, NULL) &&
               ReadFile(two, install2, sizeof(install2), &m, NULL) &&
               n == m && equal(install1, install2, n)) {
            if (!n) {
                ok = TRUE;
                break;
            }
        }
    }
    if (one != INVALID_HANDLE_VALUE) CloseHandle(one);
    if (two != INVALID_HANDLE_VALUE) CloseHandle(two);
    return ok;
}

static HANDLE find_disk(void)
{
    DWORD i, got;
    char path[40];
    HANDLE disk;
    for (i = 0; i < 12; i++) {
        wsprintfA(path, "\\\\.\\PhysicalDrive%lu", i);
        disk = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING, NULL);
        if (disk == INVALID_HANDLE_VALUE) continue;
        if (ReadFile(disk, data, 512, &got, NULL) && got == 512 &&
            equal((const BYTE *)data, (const BYTE *)marker, sizeof(marker) - 1)) {
            lstrcpyA(disk_path, path);
            return disk;
        }
        CloseHandle(disk);
    }
    return INVALID_HANDLE_VALUE;
}

static char probe_mode(const char *p)
{
    char mode;
    if (*p == '"') {
        for (++p; *p && *p != '"'; ++p) {}
        if (*p == '"') ++p;
    } else {
        while (*p && *p != ' ' && *p != '\t') ++p;
    }
    while (*p == ' ' || *p == '\t') ++p;
    mode = *p;
    if (mode == 0) return 0;
    for (++p; *p == ' ' || *p == '\t'; ++p) {}
    return *p == 0 ? mode : 0;
}

static BOOL configure_hotplug(char mode)
{
    static const char name[] = "SYSTEM\\CurrentControlSet\\Services\\nvmewin\\Parameters\\Device";
    char value[] = "HOTPLUG=2";
    HKEY key;
    LONG result = RegCreateKeyExA(HKEY_LOCAL_MACHINE, name, 0, NULL, 0,
                                  KEY_SET_VALUE, NULL, &key, NULL);
    if (result != ERROR_SUCCESS) return FALSE;
    if (mode == 'n') value[8] = '1';
    result = RegSetValueExA(key, "DriverParameters", 0, REG_SZ, (const BYTE *)value, sizeof(value));
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

static DWORD write_probe(HANDLE disk, DWORD block, DWORD timeout)
{
    SCSI_PASS_THROUGH_DIRECT spt;
    volatile BYTE *p = (volatile BYTE *)&spt;
    DWORD bytes, i, lba = (FIRST + block * CHUNK) / 512;
    for (i = 0; i < sizeof(spt); i++) p[i] = 0;
    spt.Length = sizeof(spt);
    spt.CdbLength = 10;
    spt.DataIn = SCSI_IOCTL_DATA_OUT;
    spt.DataTransferLength = CHUNK;
    spt.TimeOutValue = timeout;
    spt.DataBuffer = data;
    spt.Cdb[0] = 0x2a; /* WRITE(10), with the SCSI FUA bit clear in both modes. */
    spt.Cdb[2] = (BYTE)(lba >> 24);
    spt.Cdb[3] = (BYTE)(lba >> 16);
    spt.Cdb[4] = (BYTE)(lba >> 8);
    spt.Cdb[5] = (BYTE)lba;
    spt.Cdb[8] = CHUNK / 512;
    if (!DeviceIoControl(disk, IOCTL_SCSI_PASS_THROUGH_DIRECT, &spt, sizeof(spt),
                         &spt, sizeof(spt), &bytes, NULL)) return GetLastError();
    return spt.ScsiStatus == 0 && spt.DataTransferLength == CHUNK ? 0 : ERROR_IO_DEVICE;
}

static BOOL transfer(HANDLE disk, DWORD block, BOOL write, BOOL changed, DWORD timeout)
{
    DWORD i, amount, value;
    char message[112];
    value = (block + 1) * 2654435761UL;
    if (changed) value = ~value;
    if (write) {
        DWORD error;
        for (i = 0; i < CHUNK / sizeof(*data); i++) data[i] = value ^ i;
        error = write_probe(disk, block, timeout);
        if (error != 0) {
            wsprintfA(message, "CXH WRITE ERROR %lu BLOCK %lu\r\n", error, block);
            say(message);
            return FALSE;
        }
        return TRUE;
    }
    if (SetFilePointer(disk, FIRST + block * CHUNK, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER)
        return FALSE;
    if (!ReadFile(disk, data, CHUNK, &amount, NULL) || amount != CHUNK) return FALSE;
    for (i = 0; i < CHUNK / sizeof(*data); i++) if (data[i] != (value ^ i)) return FALSE;
    return TRUE;
}

static BOOL write_batch(void)
{
    HANDLE disk;
    OVERLAPPED requests[BATCH_DEPTH];
    DWORD issued = 0, i, j, bytes;
    DWORD *buffers = VirtualAlloc(NULL, BATCH_DEPTH * CHUNK, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    BOOL ok = FALSE;

    if (!buffers) return FALSE;
    disk = CreateFileA(disk_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED, NULL);
    if (disk == INVALID_HANDLE_VALUE) {
        VirtualFree(buffers, 0, MEM_RELEASE);
        return FALSE;
    }

    for (i = 0; i < BATCH_DEPTH; i++) {
        DWORD block = BATCH_START + i;
        DWORD seed = (block + 1) * 2654435761UL;
        DWORD *buffer = buffers + i * (CHUNK / sizeof(*buffers));

        requests[i].Internal = requests[i].InternalHigh = 0;
        requests[i].Offset = FIRST + block * CHUNK;
        requests[i].OffsetHigh = 0;
        requests[i].hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
        if (!requests[i].hEvent) break;
        for (j = 0; j < CHUNK / sizeof(*buffers); j++) buffer[j] = seed ^ j;
        if (!WriteFile(disk, buffer, CHUNK, &bytes, &requests[i]) &&
            GetLastError() != ERROR_IO_PENDING) {
            CloseHandle(requests[i].hEvent);
            break;
        }
        issued++;
    }
    ok = issued == BATCH_DEPTH;
    for (i = 0; i < issued; i++) {
        if (!GetOverlappedResult(disk, &requests[i], &bytes, TRUE) || bytes != CHUNK) ok = FALSE;
        CloseHandle(requests[i].hEvent);
    }
    CloseHandle(disk);
    VirtualFree(buffers, 0, MEM_RELEASE);
    if (ok) say("CXH BATCH VERIFIED 4\r\n");
    return ok;
}

static BOOL flush(HANDLE disk)
{
    SCSI_PASS_THROUGH spt;
    DWORD bytes, i;
    volatile BYTE *p = (volatile BYTE *)&spt;
    for (i = 0; i < sizeof(spt); i++) p[i] = 0;
    spt.Length = sizeof(spt);
    spt.CdbLength = 10;
    spt.DataIn = SCSI_IOCTL_DATA_UNSPECIFIED;
    spt.TimeOutValue = 25;
    spt.Cdb[0] = 0x35; /* SYNCHRONIZE CACHE(10) */
    return DeviceIoControl(disk, IOCTL_SCSI_PASS_THROUGH, &spt, sizeof(spt), &spt,
                           sizeof(spt), &bytes, NULL) && spt.ScsiStatus == 0;
}

static BOOL read_only_during_write(HANDLE disk)
{
    struct {
        SRB_IO_CONTROL io;
        DWORD pt[31]; /* NvmeMini pass-through header, 124 bytes. */
    } request;
    SCSI_ADDRESS address;
    OVERLAPPED write;
    HANDLE port, target;
    DWORD i, bytes;
    char path[40];
    BOOL issued, read_ok = FALSE, write_ok = FALSE;
    volatile BYTE *p = (volatile BYTE *)&request;

    if (!DeviceIoControl(disk, IOCTL_SCSI_GET_ADDRESS, NULL, 0, &address,
                         sizeof(address), &bytes, NULL)) return FALSE;
    wsprintfA(path, "\\\\.\\Scsi%u:", (unsigned)address.PortNumber);
    port = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       NULL, OPEN_EXISTING, 0, NULL);
    if (port == INVALID_HANDLE_VALUE) return FALSE;
    target = CreateFileA(disk_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING | FILE_FLAG_OVERLAPPED, NULL);
    if (target == INVALID_HANDLE_VALUE) {
        CloseHandle(port);
        return FALSE;
    }

    for (i = 0; i < CHUNK / sizeof(*data); i++) data[i] = ~2654435761UL ^ i;
    write.Internal = write.InternalHigh = 0;
    write.Offset = FIRST;
    write.OffsetHigh = 0;
    write.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    issued = write.hEvent != NULL && !WriteFile(target, data, CHUNK, &bytes, &write) &&
             GetLastError() == ERROR_IO_PENDING;
    if (issued) {
        Sleep(250); /* Let the tagged disk request reach the fixture first. */
        for (i = 0; i < sizeof(request); i++) p[i] = 0;
        request.io.HeaderLength = sizeof(request.io);
        for (i = 0; i < 8; i++) request.io.Signature[i] = "NvmeMini"[i];
        request.io.Timeout = 4;
        request.io.Length = sizeof(request.pt);
        request.pt[6] = 0x0a; /* Get Features, volatile write cache. */
        request.pt[16] = 6;
        request.pt[30] = sizeof(request.pt);
        read_ok = DeviceIoControl(port, IOCTL_SCSI_MINIPORT, &request, sizeof(request),
                                  &request, sizeof(request), &bytes, NULL) &&
                  request.io.ReturnCode == 0 && (request.pt[25] >> 17) == 0;
        say(read_ok ? "CXH READONLY IOCTL OK\r\n" : "CXH READONLY IOCTL FAIL\r\n");
        write_ok = GetOverlappedResult(target, &write, &bytes, TRUE) && bytes == CHUNK;
        if (write_ok) say("CXH HELD WRITE OK\r\n");
    }
    if (write.hEvent) CloseHandle(write.hEvent);
    CloseHandle(target);
    CloseHandle(port);
    return read_ok && write_ok && transfer(disk, 0, FALSE, TRUE, 0) &&
           transfer(disk, 0, TRUE, FALSE, 12) && flush(disk);
}

static BOOL check_namespace_slots(HANDLE disk, DWORD expected)
{
    struct {
        SRB_IO_CONTROL io;
        DWORD info[42]; /* NVMEWIN_INFO up to and including queue counts. */
    } request;
    SCSI_ADDRESS address;
    HANDLE port;
    DWORD i, bytes, attempt;
    char path[40];
    BOOL ok = FALSE;
    volatile BYTE *p = (volatile BYTE *)&request;

    if (!DeviceIoControl(disk, IOCTL_SCSI_GET_ADDRESS, NULL, 0, &address,
                         sizeof(address), &bytes, NULL)) return FALSE;
    wsprintfA(path, "\\\\.\\Scsi%u:", (unsigned)address.PortNumber);
    port = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       NULL, OPEN_EXISTING, 0, NULL);
    if (port == INVALID_HANDLE_VALUE) return FALSE;
    for (attempt = 0; attempt < 24; attempt++) {
        for (i = 0; i < sizeof(request); i++) p[i] = 0;
        request.io.HeaderLength = sizeof(request.io);
        for (i = 0; i < 8; i++) request.io.Signature[i] = "NVMEWIN "[i];
        request.io.Timeout = 2;
        request.io.ControlCode = 0x1000; /* QUERY_INFO */
        request.io.Length = sizeof(request.info);
        if (DeviceIoControl(port, IOCTL_SCSI_MINIPORT, &request, sizeof(request),
                            &request, sizeof(request), &bytes, NULL) &&
            request.io.ReturnCode == 0 && request.info[3] == 2 &&
            request.info[8] == 1 && request.info[9] == expected) {
            ok = TRUE;
            break;
        }
        Sleep(250);
    }
    CloseHandle(port);
    if (ok) say(expected ? "CXH LUNS 1 2\r\n" : "CXH LUNS 1 0\r\n");
    return ok;
}

void mainCRTStartup(void)
{
    HANDLE disk;
    DWORD i;
    BOOL ok = TRUE;
    char mode = probe_mode(GetCommandLineA());
    char message[32];
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    if (mode == 'c' || mode == 'n') {
        ok = configure_hotplug(mode);
        if (mode == 'n') say(ok ? "CXH CONFIG HOTPLUG=1 OK\r\n" : "CXH CONFIG HOTPLUG=1 FAIL\r\n");
        else say(ok ? "CXH CONFIG HOTPLUG=2 OK\r\n" : "CXH CONFIG HOTPLUG=2 FAIL\r\n");
        ExitProcess(ok ? 0 : 2);
    }
    if (mode != 's' && mode != 'b' && mode != 'l' && mode != 't' && mode != 'v' &&
        mode != 'x' && mode != 'p' && mode != 'r' && mode != 'a' && mode != 'h') {
        say("CXH INVALID MODE\r\nCXH END FAIL\r\n");
        ExitProcess(2);
    }
    wsprintfA(message, "CXH MODE %c\r\n", mode);
    say(message);
    if (!probe_driver()) {
        say("CXH DRIVER INVALID\r\n");
        ExitProcess(2);
    }
    say("CXH INSTALLED MATCH 3.4.0.0\r\n");
    data = VirtualAlloc(NULL, CHUNK, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!data || (disk = find_disk()) == INVALID_HANDLE_VALUE) {
        say("CXH SCRATCH DISK MISSING\r\n");
        ExitProcess(2);
    }
    say("CXH BEGIN\r\n");
    if (mode == 's' || mode == 'b') {
        for (i = 0; ok && i < CHUNKS; i++) {
            if (mode == 'b' && i == BATCH_START) {
                ok = write_batch();
                i += BATCH_DEPTH - 1;
            } else {
                ok = transfer(disk, i, TRUE, FALSE, 12);
            }
        }
        if (ok) {
            say("CXH WRITES 64\r\n");
            ok = flush(disk);
            if (ok) say("CXH FLUSH OK\r\n");
        }
    } else if (mode == 'r') {
        ok = read_only_during_write(disk);
    } else if (mode == 'l' || mode == 't' || mode == 'x' || mode == 'p') {
        ok = !transfer(disk, 0, TRUE, TRUE, mode == 't' ? 1 : 12);
        if (mode == 'x' || mode == 'p') {
            /* A second write must fail while the adapter remains offline. */
            if (transfer(disk, 1, TRUE, TRUE, 12)) ok = FALSE;
        }
    } else if (mode == 'a' || mode == 'h') {
        ok = check_namespace_slots(disk, mode == 'a' ? 2 : 0);
    } else if (mode != 'v') {
        ok = FALSE;
    }
    if (ok && (mode == 's' || mode == 'b' || mode == 'v')) {
        for (i = 0; ok && i < CHUNKS; i++) ok = transfer(disk, i, FALSE, FALSE, 0);
        if (ok) say("CXH VERIFIED 64\r\n");
    }
    CloseHandle(disk);
    say(ok ? "CXH END OK\r\n" : "CXH END FAIL\r\n");
    ExitProcess(ok ? 0 : 2);
}
