/* Minimal Win32 guest probe. Build without a CRT for NT 3.51 and Windows 9x. */
#include <windows.h>
#include "nocrt.h"
#include <winver.h>
#include <winioctl.h>

#define NAME "NVMe Storage Controller (RDC)"
#define CHUNK 32768
#define PCIKEY "SYSTEM\\CurrentControlSet\\Enum\\PCI\\"
#define OLDPCI "Enum\\PCI\\"
static BYTE input[CHUNK], expected[CHUNK], version[16384];
static HANDLE output;
static const char *phase;

static void say(const char *s)
{
    DWORD written;
    WriteFile(output, s, lstrlenA(s), &written, NULL);
}
static void line(const char *key, const char *value)
{
    say("NV "); say(phase); say(" "); say(key); say(" "); say(value); say("\r\n");
}
static void append(char *dest, const char *src)
{
    lstrcpyA(dest + lstrlenA(dest), src);
}
static void decimal(char *out, DWORD value)
{
    char reverse[11];
    int i = 0;
    do { reverse[i++] = '0' + value % 10; value /= 10; } while (value);
    while (i) *out++ = reverse[--i];
    *out = 0;
}
static void number(const char *key, DWORD value)
{
    char text[11];
    decimal(text, value);
    line(key, text);
}
static void finish(UINT code)
{
#ifdef NV9_GUI
    if (output != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(output);
        CloseHandle(output);
    }
#endif
    ExitProcess(code);
}
static BOOL value(HKEY key, const char *name, char *out, DWORD cap)
{
    DWORD n = cap - 1, type;
    BOOL ok = RegQueryValueExA(key, name, NULL, &type, (BYTE *)out, &n) == ERROR_SUCCESS
        && (type == REG_SZ || type == REG_EXPAND_SZ);
    out[ok ? n : 0] = 0;
    return ok;
}

static BOOL pnp_facts(BOOL old)
{
    HKEY pci, device, instance, driver;
    char id[256], child[256], key[512], name[256], service[128], text[256], inf[MAX_PATH];
    DWORD i, j;
    BOOL bound = FALSE;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, old ? OLDPCI : PCIKEY, 0, KEY_READ, &pci))
        return FALSE;
    for (i = 0; RegEnumKeyA(pci, i, id, sizeof(id)) == ERROR_SUCCESS; ++i) {
        if (lstrlenA(id) < 17) continue;
        lstrcpynA(key, id, 18);
        if (lstrcmpiA(key, "VEN_1B36&DEV_0010")) continue;
        if (RegOpenKeyExA(pci, id, 0, KEY_READ, &device)) continue;
        for (j = 0; RegEnumKeyA(device, j, child, sizeof(child)) == ERROR_SUCCESS; ++j) {
            if (RegOpenKeyExA(device, child, 0, KEY_READ, &instance)) continue;
            value(instance, "DeviceDesc", name, sizeof(name));
            if (!old && value(instance, "FriendlyName", text, sizeof(text)))
                lstrcpyA(name, text);
            value(instance, old ? "PortDriver" : "Service", service, sizeof(service));
            if (value(instance, "Driver", text, sizeof(text))) {
                lstrcpyA(key, old ? "System\\CurrentControlSet\\Services\\Class\\" :
                    "SYSTEM\\CurrentControlSet\\Control\\Class\\");
                append(key, text);
                if (!RegOpenKeyExA(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &driver)) {
                    if (old && !service[0]) value(driver, "PortDriver", service, sizeof(service));
                    if (old && !name[0]) value(driver, "DriverDesc", name, sizeof(name));
                    if (!lstrcmpiA(service, old ? "NVMEWIN.MPD" : "nvmewin")) {
                        bound = TRUE;
                        line("NAME", name);
                        line("BIND", service);
                        if (value(driver, "DriverVersion", text, sizeof(text))) {
                            line("REGVER", text);
                        } else if (old && value(driver, "InfPath", text, sizeof(text))) {
                            if (text[1] == ':') lstrcpyA(inf, text);
                            else {
                                GetWindowsDirectoryA(inf, sizeof(inf));
                                append(inf, "\\INF\\");
                                append(inf, text);
                            }
                            GetPrivateProfileStringA("Version", "DriverVer", "", text, sizeof(text), inf);
                            if (text[0]) line("INFVER", text);
                        }
                    }
                    RegCloseKey(driver);
                }
            }
            RegCloseKey(instance);
        }
        RegCloseKey(device);
    }
    RegCloseKey(pci);
    return bound;
}

static BOOL legacy_started(void)
{
    SC_HANDLE scm = OpenSCManagerA(NULL, NULL, SC_MANAGER_CONNECT), driver;
    SERVICE_STATUS status;
    BOOL running = FALSE;
    if (scm) {
        driver = OpenServiceA(scm, "nvmewin", SERVICE_QUERY_STATUS);
        if (driver) {
            running = QueryServiceStatus(driver, &status) && status.dwCurrentState == SERVICE_RUNNING;
            CloseServiceHandle(driver);
        }
        CloseServiceHandle(scm);
    }
    return running;
}
static void file_version(const char *path)
{
    DWORD dummy, len = GetFileVersionInfoSizeA((char *)path, &dummy);
    VS_FIXEDFILEINFO *v;
    unsigned int bytes, i;
    DWORD fields[4];
    char text[48], num[11];
    if (!len || len > sizeof(version) || !GetFileVersionInfoA((char *)path, 0, len, version) ||
        !VerQueryValueA(version, "\\", (void **)&v, &bytes) ||
        bytes < sizeof(*v) || v->dwSignature != 0xfeef04bd) return;
    fields[0] = HIWORD(v->dwFileVersionMS);
    fields[1] = LOWORD(v->dwFileVersionMS);
    fields[2] = HIWORD(v->dwFileVersionLS);
    fields[3] = LOWORD(v->dwFileVersionLS);
    text[0] = 0;
    for (i = 0; i < 4; ++i) {
        if (i) append(text, ".");
        decimal(num, fields[i]);
        append(text, num);
    }
    line("FILEVER", text);
}
static BOOL snapshot(BOOL old, BOOL legacy, char tag)
{
    char path[MAX_PATH], dest[] = "A:\\ISYS.BIN", medium[3];
    BOOL bound;
    if (legacy) {
        bound = legacy_started();
        if (bound) line("BIND", "nvmewin");
    } else bound = pnp_facts(old);
    GetWindowsDirectoryA(path, sizeof(path));
    append(path, old ? "\\SYSTEM\\IOSUBSYS\\NVMEWIN.MPD" : "\\SYSTEM32\\DRIVERS\\nvmewin.sys");
    file_version(path);
    if (!old && GetEnvironmentVariableA("NV34_MEDIA", medium, sizeof(medium)) == 2 &&
        medium[0] >= 'A' && medium[0] <= 'Z' && medium[1] == ':') dest[0] = medium[0];
    dest[3] = tag;
    if (!CopyFileA(path, dest, TRUE)) {
        number("IMAGE_ERROR", GetLastError());
        return FALSE;
    }
    if (old) {
        GetWindowsDirectoryA(path, sizeof(path));
        append(path, "\\SYSTEM\\IOSUBSYS\\NVMEWVSD.VXD");
        lstrcpyA(dest + 4, "VSD.BIN");
        if (!CopyFileA(path, dest, TRUE)) {
            number("VSD_ERROR", GetLastError());
            return FALSE;
        }
    }
    return bound;
}

static BOOL pattern(BOOL writing, BOOL old)
{
    char root[] = "C:\\", path[] = "C:\\NV34DATA.BIN", label[32];
    unsigned int disk, matches = 0, i, block, blocks = (old ? 64 : 256) * 32;
    DWORD count, seed = 0x3456f12a;
    HANDLE f;
    BOOL ok = TRUE;
    for (disk = 'C'; disk <= 'Z'; ++disk) {
        root[0] = (char)disk;
        if (GetDriveTypeA(root) == DRIVE_FIXED &&
            GetVolumeInformationA(root, label, sizeof(label), NULL, NULL, NULL, NULL, 0)
            && !lstrcmpiA(label, "NV34DATA")) {
            ++matches;
            path[0] = (char)disk;
        }
    }
    if (matches != 1) { number("VOLUME_COUNT", matches); return FALSE; }
    root[0] = path[0];
    line("VOLUME", root);
    f = CreateFileA(path, writing ? GENERIC_WRITE : GENERIC_READ, 0, NULL,
        writing ? CREATE_NEW : OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE) { number("OPEN_ERROR", GetLastError()); return FALSE; }
    for (block = 0; block < blocks && ok; ++block) {
        for (i = 0; i < CHUNK; ++i) {
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
            expected[i] = (BYTE)seed;
        }
        if (writing) ok = WriteFile(f, expected, CHUNK, &count, NULL) && count == CHUNK;
        else {
            ok = ReadFile(f, input, CHUNK, &count, NULL) && count == CHUNK;
            for (i = 0; ok && i < CHUNK; ++i) ok = expected[i] == input[i];
        }
    }
    if (ok && writing) ok = FlushFileBuffers(f);
    if (ok && !writing) ok = ReadFile(f, input, 1, &count, NULL) && count == 0;
    CloseHandle(f);
    if (ok) number(writing ? "WRITE" : "MATCH", blocks * CHUNK);
    else number("IO_FAILED_BLOCK", block);
    return ok;
}
static BOOL blank_data_disk(void)
{
    char path[] = "\\\\.\\PhysicalDrive0";
    GET_LENGTH_INFORMATION size;
    DWORD got, i, index, match = 0, count = 0;
    if (GetDriveTypeA("R:\\") != DRIVE_NO_ROOT_DIR) return FALSE;
    /* Disk 0 is the system disk. An IDE kit can precede the NVMe data disk. */
    for (index = 1; index <= 9; ++index) {
        HANDLE disk;
        BOOL ok;
        path[sizeof(path) - 2] = (char)('0' + index);
        disk = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0, NULL);
        if (disk == INVALID_HANDLE_VALUE) continue;
        ok = DeviceIoControl(disk, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &size, sizeof(size), &got, NULL) &&
            size.Length.QuadPart == 2147483648I64 &&
            ReadFile(disk, input, 512, &got, NULL) && got == 512;
        for (i = 0; ok && i < 512; ++i) ok = input[i] == 0;
        CloseHandle(disk);
        if (ok) { match = index; ++count; }
    }
    if (count != 1) { number("DISK_COUNT", count); return FALSE; }
    number("DISK", match);
    return TRUE;
}
static int shutdown_os(BOOL old, BOOL reset)
{
    HANDLE token;
    TOKEN_PRIVILEGES p;
    BOOL ok;
    DWORD flags = reset ? EWX_REBOOT : (old ? EWX_SHUTDOWN : EWX_POWEROFF);
    line("BEGIN", reset ? "RESTART" : "SHUTDOWN");
    if (!old) {
        DWORD error;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
            number("SHUTDOWN_ERROR", GetLastError());
            return 2;
        }
        p.PrivilegeCount = 1;
        p.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        ok = LookupPrivilegeValueA(NULL, "SeShutdownPrivilege", &p.Privileges[0].Luid)
          && AdjustTokenPrivileges(token, FALSE, &p, 0, NULL, NULL)
          && GetLastError() != ERROR_NOT_ALL_ASSIGNED;
        error = ok ? 0 : GetLastError();
        CloseHandle(token);
        if (!ok) {
            number("SHUTDOWN_ERROR", error);
            return 2;
        }
    }
    line("REQUEST", reset ? "RESTART" : "SHUTDOWN");
#ifdef NV9_GUI
    /* Release the UART before Windows starts shutting down devices. */
    FlushFileBuffers(output);
    CloseHandle(output);
    output = INVALID_HANDLE_VALUE;
#endif
    /* POWEROFF alone returned to logon on the NT 3.51 and 4.0 bases.
       Ask these guests for a clean halt at the safe-to-turn-off screen. */
    if (!reset && !old) {
        WORD version = LOWORD(GetVersion());
        if (MAKEWORD(3, 51) == version || LOBYTE(version) == 4)
            flags = EWX_SHUTDOWN;
    }
    ok = ExitWindowsEx(flags, 0);
    if (!ok && flags == EWX_POWEROFF) ok = ExitWindowsEx(EWX_SHUTDOWN, 0);
    if (!ok) {
        DWORD code = GetLastError();
#ifdef NV9_GUI
        output = CreateFileA("COM1", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
#endif
        number("SHUTDOWN_ERROR", code);
    }
    return ok ? 0 : 2;
}

static char *word(char **cursor)
{
    char *p = *cursor, *start;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '"') {
        start = ++p;
        while (*p && *p != '"') ++p;
    } else {
        start = p;
        while (*p && *p != ' ' && *p != '\t') ++p;
    }
    if (*p) *p++ = 0;
    *cursor = p;
    return start;
}

#ifdef NV9_GUI
static BOOL stage_9x(void)
{
    static const char *files[] = {"NVMEWIN.INF", "NVMEWIN.MPD", "NVMEWVSD.VXD"};
    char windows[MAX_PATH], from[MAX_PATH], to[MAX_PATH];
    unsigned int i;
    if (!GetWindowsDirectoryA(windows, sizeof(windows))) return FALSE;
    if (!CreateDirectoryA("C:\\NV34", NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
        return FALSE;
    for (i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        wsprintfA(from, "A:\\%s", files[i]);
        wsprintfA(to, "C:\\NV34\\%s", files[i]);
        if (!CopyFileA(from, to, FALSE)) return FALSE;
        wsprintfA(to, "%s\\INF\\%s", windows, files[i]);
        if (!CopyFileA(from, to, FALSE)) return FALSE;
    }
    return TRUE;
}

static BOOL enable_bootlog(void)
{
    static const char path[] = "C:\\MSDOS.SYS";
    DWORD attrs = GetFileAttributesA(path);
    BOOL ok;

    if (attrs == INVALID_FILE_ATTRIBUTES || !SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL))
        return FALSE;
    ok = WritePrivateProfileStringA("Options", "BootMenu", "1", path)
        && WritePrivateProfileStringA("Options", "BootMenuDefault", "2", path)
        && WritePrivateProfileStringA("Options", "BootMenuDelay", "5", path)
        && WritePrivateProfileStringA("Options", "DisableLog", "0", path);
    /* Commit the profile before restoring the read-only/system attributes. */
    WritePrivateProfileStringA(NULL, NULL, NULL, path);
    ok = ok && GetPrivateProfileIntA("Options", "BootMenu", 0, path) == 1
        && GetPrivateProfileIntA("Options", "BootMenuDefault", 0, path) == 2
        && GetPrivateProfileIntA("Options", "BootMenuDelay", 0, path) == 5
        && GetPrivateProfileIntA("Options", "DisableLog", 1, path) == 0;
    if (!SetFileAttributesA(path, attrs) || !ok) return FALSE;

    if (!MoveFileA("C:\\BOOTLOG.TXT", "C:\\NV34\\BOOTBASE.TXT")
        && GetLastError() != ERROR_FILE_NOT_FOUND) return FALSE;
    return DeleteFileA("C:\\BOOTLOG.PRV") || GetLastError() == ERROR_FILE_NOT_FOUND;
}

static HANDLE open_serial(void)
{
    DCB config = {0};
    HANDLE port = CreateFileA("COM1", GENERIC_READ | GENERIC_WRITE, 0, NULL,
                              OPEN_EXISTING, 0, NULL);
    if (port == INVALID_HANDLE_VALUE) return port;
    config.DCBlength = sizeof(config);
    config.BaudRate = CBR_115200;
    config.fBinary = TRUE;
    config.fDtrControl = DTR_CONTROL_ENABLE;
    config.fRtsControl = RTS_CONTROL_ENABLE;
    config.ByteSize = 8;
    config.Parity = NOPARITY;
    config.StopBits = ONESTOPBIT;
    config.XonChar = 0x11;
    config.XoffChar = 0x13;
    if (SetCommState(port, &config)) return port;
    CloseHandle(port);
    return INVALID_HANDLE_VALUE;
}
#endif

void mainCRTStartup(void)
{
    char command[512], *cursor, *family;
    BOOL old, legacy, ok;
#ifdef NV9_GUI
    output = open_serial();
    if (output == INVALID_HANDLE_VALUE) {
        MessageBoxA(NULL, "Could not open or configure COM1.", "NV9RUN", MB_OK | MB_ICONSTOP);
        ExitProcess(2);
    }
#else
    output = GetStdHandle(STD_OUTPUT_HANDLE);
#endif
    lstrcpynA(command, GetCommandLineA(), sizeof(command));
    cursor = command;
    word(&cursor);
    family = word(&cursor);
    phase = word(&cursor);
    old = !lstrcmpiA(family, "9x");
    legacy = !lstrcmpiA(family, "legacy");
#ifdef NV9_GUI
    if (!lstrcmpiA(phase, "stage")) {
        line("BEGIN", family);
        ok = stage_9x();
        if (!ok) number("COPY_ERROR", GetLastError());
        line("END", ok ? "ok" : "fail");
        finish(ok ? 0 : 2);
    }
    if (!lstrcmpiA(phase, "bootlog")) {
        ok = enable_bootlog();
        if (!ok) number("ERROR", GetLastError());
        line("END", ok ? "ok" : "fail");
        finish(ok ? 0 : 2);
    }
#endif
    if (!lstrcmpiA(phase, "ping")) {
        line("END", "ok");
        finish(0);
    }
    if (!lstrcmpiA(phase, "restart") || !lstrcmpiA(phase, "off"))
        finish(shutdown_os(old, !lstrcmpiA(phase, "restart")));
    if (!lstrcmpiA(phase, "guard")) ExitProcess(blank_data_disk() ? 0 : 2);
    if (!lstrcmpiA(phase, "bound")) {
        ok = pnp_facts(old);
        line("END", ok ? "ok" : "fail");
        finish(ok ? 0 : 2);
    }
    if (lstrcmpiA(phase, "write") && lstrcmpiA(phase, "warm") && lstrcmpiA(phase, "cold"))
        ExitProcess(3);
    line("BEGIN", family);
    ok = snapshot(old, legacy, !lstrcmpiA(phase, "write") ? 'I' : phase[0]);
    if (ok && !lstrcmpiA(phase, "write")) ok = pattern(TRUE, old);
    if (ok) ok = pattern(FALSE, old);
    line("END", ok ? "ok" : "fail");
    finish(ok ? 0 : 2);
}
