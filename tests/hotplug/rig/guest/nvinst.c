/* PnP install using the unmodified release INF, including 2000 Have Disk. */
#include <windows.h>
#include "nocrt.h"
#include <setupapi.h>

#define NAME "NVMe Storage Controller (RDC)"
#define CLASSGUID "{4D36E97B-E325-11CE-BFC1-08002BE10318}"
typedef BOOL (WINAPI *UPDATE)(HWND, LPCSTR, LPCSTR, DWORD, PBOOL);

static void say(const char *s)
{
    DWORD n;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, lstrlenA(s), &n, NULL);
}
#ifdef NV_XP64_SIGNING
/* English XP x64 SetupAPI Hardware Installation dialog, resource 2314.
   Use its controls even when the console covers the warning. */
#define SIGNING_DEVICE 0x14b6
#define SIGNING_CONTINUE 0x14b7

static BOOL window_text_is(HWND window, const char *expected)
{
    char text[128];
    DWORD_PTR length;
    return window && SendMessageTimeoutA(window, WM_GETTEXT, sizeof(text),
        (LPARAM)text, SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, &length)
        && length && !lstrcmpA(text, expected);
}

static BOOL CALLBACK accept_signing(HWND window, LPARAM context)
{
    HWND *last = (HWND *)context;
    HWND button;
    char kind[16];
    if (window == *last || !IsWindowVisible(window) ||
        !GetClassNameA(window, kind, sizeof(kind)) || lstrcmpA(kind, "#32770") ||
        !window_text_is(window, "Hardware Installation") ||
        !window_text_is(GetDlgItem(window, SIGNING_DEVICE), NAME))
        return TRUE;
    button = GetDlgItem(window, SIGNING_CONTINUE);
    if (!window_text_is(button, "&Continue Anyway") || !IsWindowEnabled(button))
        return TRUE;
    if (PostMessageA(window, WM_COMMAND, MAKEWPARAM(SIGNING_CONTINUE, BN_CLICKED), (LPARAM)button)) {
        *last = window;
        say("XP x64 driver signing: chose Continue Anyway for " NAME "\r\n");
    }
    return TRUE;
}

static DWORD WINAPI signing_worker(LPVOID context)
{
    HANDLE stop = (HANDLE)context;
    HWND last = NULL;
    while (WaitForSingleObject(stop, 250) == WAIT_TIMEOUT)
        EnumWindows(accept_signing, (LPARAM)&last);
    return 0;
}
#endif

static void error(const char *stage)
{
    char hex[13] = " 0x00000000\n";
    DWORD code = GetLastError();
    int i;
    for (i = 10; i >= 3; --i) { hex[i] = "0123456789abcdef"[code & 15]; code >>= 4; }
    say(stage); say(hex);
}
static DWORD find(HDEVINFO h, SP_DEVINFO_DATA *dev)
{
    const char prefix[] = "PCI\\VEN_1B36&DEV_0010";
    DWORD i;
    char id[512];
    for (i = 0; SetupDiEnumDeviceInfo(h, i, dev); ++i) {
        if (!SetupDiGetDeviceInstanceIdA(h, dev, id, sizeof(id), NULL)) continue;
        if (lstrlenA(id) < sizeof(prefix) ||
            (id[sizeof(prefix) - 1] != '\\' && id[sizeof(prefix) - 1] != '&')) continue;
        id[sizeof(prefix) - 1] = 0;
        if (!lstrcmpiA(id, prefix)) return i;
    }
    return (DWORD)-1;
}
static BOOL select_model(HDEVINFO h, SP_DEVINFO_DATA *dev, DWORD kind,
                         SP_DRVINFO_DATA_A *model)
{
    DWORD i;
    if (!SetupDiBuildDriverInfoList(h, dev, kind)) return FALSE;
    for (i = 0; SetupDiEnumDriverInfoA(h, dev, kind, i, model); ++i)
        if (!lstrcmpA(model->Description, NAME)) return TRUE;
    SetupDiDestroyDriverInfoList(h, dev, kind);
    SetLastError(ERROR_NO_MORE_ITEMS);
    return FALSE;
}
static BOOL params(HDEVINFO h, SP_DEVINFO_DATA *dev, const char *inf,
                   SP_DEVINSTALL_PARAMS_A *p)
{
    if (!SetupDiGetDeviceInstallParamsA(h, dev, p)) return FALSE;
    lstrcpynA(p->DriverPath, inf, MAX_PATH);
    p->Flags |= DI_ENUMSINGLEINF | DI_QUIETINSTALL;
    p->FlagsEx |= DI_FLAGSEX_ALLOWEXCLUDEDDRVS;
    return SetupDiSetDeviceInstallParamsA(h, dev, p);
}
static int install(const char *inf, BOOL w2k)
{
    HDEVINFO h;
    SP_DEVINFO_DATA dev;
    SP_DEVINSTALL_PARAMS_A p;
    SP_DRVINFO_DATA_A model;
    HMODULE newdev;
    UPDATE update;
    char hardware[1024];
    BOOL restart = FALSE;
    int rc = 2;
    h = SetupDiGetClassDevsA(NULL, NULL, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (h == INVALID_HANDLE_VALUE) { error("SetupDiGetClassDevs"); return 2; }
    dev.cbSize = sizeof(dev);
    p.cbSize = sizeof(p);
    model.cbSize = sizeof(model);
    if (find(h, &dev) == (DWORD)-1) { error("NVMe PCI instance"); goto done; }
    newdev = LoadLibraryA("newdev.dll");
    update = newdev ? (UPDATE)GetProcAddress(newdev, "UpdateDriverForPlugAndPlayDevicesA") : NULL;
    if (update && !w2k) {
        say("UpdateDriverForPlugAndPlayDevices using PCI\\CC_010802\r\n");
        if (update(NULL, "PCI\\CC_010802", inf, 1, &restart)) {
            rc = restart ? 3 : 0;
            goto done;
        }
        error("NVMe class ID update");
    }
    if (update && SetupDiGetDeviceRegistryPropertyA(h, &dev, SPDRP_HARDWAREID,
            NULL, (BYTE *)hardware, sizeof(hardware), NULL)) {
        say("UpdateDriverForPlugAndPlayDevices using "); say(hardware); say("\n");
        if (update(NULL, hardware, inf, 1, &restart)) {
            rc = restart ? 3 : 0;
            goto done;
        }
        error("Exact hardware ID update");
    }
    if (!params(h, &dev, inf, &p)) { error("Install parameters"); goto done; }
    if (!select_model(h, &dev, SPDIT_COMPATDRIVER, &model)) {
        if (!w2k) { error("Compatible model"); goto done; }
        /* Windows 2000 may lack the unqualified NVMe compatible ID. Select
           the one release model by name in its SCSIAdapter driver class. */
        say("Windows 2000 Have Disk, explicit SCSIAdapter model\n");
        if (!select_model(h, &dev, SPDIT_CLASSDRIVER, &model) &&
            (!SetupDiSetDeviceRegistryPropertyA(h, &dev, SPDRP_CLASSGUID,
                 (const BYTE *)CLASSGUID, sizeof(CLASSGUID)) ||
             !params(h, &dev, inf, &p) ||
             !select_model(h, &dev, SPDIT_CLASSDRIVER, &model))) {
            error("Explicit class model");
            goto done;
        }
    }
    if (!SetupDiSetSelectedDriverA(h, &dev, &model) ||
        !SetupDiCallClassInstaller(DIF_INSTALLDEVICE, h, &dev)) {
        error("DIF_INSTALLDEVICE"); goto done;
    }
    rc = SetupDiGetDeviceInstallParamsA(h, &dev, &p) &&
        (p.Flags & (DI_NEEDREBOOT | DI_NEEDRESTART)) ? 3 : 0;
done:
    SetupDiDestroyDeviceInfoList(h);
    return rc;
}
void mainCRTStartup(void)
{
    static const char inf[] = "C:\\NV34\\NVMEWIN.INF";
#ifdef NV_W2K_PRESTAGE
    /* Windows selects its own best compatible driver on first enumeration. */
    if (!SetupCopyOEMInfA(inf, "C:\\NV34", SPOST_PATH, 0, NULL, 0, NULL, NULL)) {
        error("SetupCopyOEMInf");
        ExitProcess(2);
    }
    say("Published unmodified INF for Found New Hardware\r\n");
    ExitProcess(0);
#else
    char tag[MAX_PATH];
#ifdef NV_XP64_SIGNING
    HANDLE stop, worker;
    int rc;
    stop = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!stop) { error("Driver signing event"); ExitProcess(2); }
    worker = CreateThread(NULL, 0, signing_worker, stop, 0, NULL);
    if (!worker) { error("Driver signing worker"); ExitProcess(2); }
#endif
    GetModuleFileNameA(NULL, tag, sizeof(tag));
    lstrcpyA(tag + 3, "W2K.TAG");
#ifdef NV_XP64_SIGNING
    rc = install(inf, GetFileAttributesA(tag) != INVALID_FILE_ATTRIBUTES);
    SetEvent(stop);
    WaitForSingleObject(worker, INFINITE);
    CloseHandle(worker);
    CloseHandle(stop);
    ExitProcess(rc);
#else
    ExitProcess(install(inf, GetFileAttributesA(tag) != INVALID_FILE_ATTRIBUTES));
#endif
#endif
}
