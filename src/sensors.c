// Hotspot Overlay - NVIDIA sensor layer
//
//  * NVAPI  (nvapi64.dll, nvapi_QueryInterface): thermal sensors incl. hotspot
//    on RTX 40 and older, fans, load, clocks, core voltage.
//  * NVML   (nvml.dll): instantaneous board power, power limits, VRAM,
//    clock-event (throttle / power-brake) reasons.
//  * PawnIO (needs admin): RTX 50 "Blackwell" hides the hotspot from NVAPI, so
//    it is read from the GPU's thermal registers through the signed PawnIO
//    module Nvidia.bin (PawnIO.Modules, LGPL-2.1-or-later), the same way
//    LibreHardwareMonitor does. The module and the official PawnIO installer
//    are compiled into this exe; the driver is spoken to directly over
//    DeviceIoControl, so nothing else has to be on disk.
//  * HWiNFO / GPU-Z shared memory: never required. If one of them happens to
//    be running, its readings are used as a silent extra.
#include "app.h"
#include <shellapi.h>
#ifdef HOTSPOT_NO_BUNDLED_SETUP
#include <bcrypt.h>
#include "pawnio_pin.h"             // written by build.ps1: SHA-256 and size of the pinned official PawnIO installer
#endif

// ---------------------------------------------------------------- NVAPI -----
typedef void* (__cdecl *nvapi_qi_t)(unsigned int id);

#pragma pack(push, 8)
typedef struct { uint32_t version, mask; uint32_t reserved[8]; int32_t temp[32]; } NvThermalEx;
typedef struct { uint32_t version, count; struct { int32_t controller, defMin, defMax, cur, target; } s[3]; } NvThermalSettings;
typedef struct { uint32_t version, count; uint64_t r[4];
                 struct { uint32_t id, rpm, minLevel, maxLevel, level; uint32_t r[8]; } c[32]; } NvFanStatus;
typedef struct { uint32_t version, flags; struct { uint32_t present, pct; } u[8]; } NvDynPstates;
typedef struct { uint32_t version, clockType; struct { uint32_t present, khz; } d[32]; } NvClocks;
typedef struct { uint32_t version; uint32_t r[9]; uint32_t uv, uvHigh; uint32_t r2[7]; } NvVoltRails;
#pragma pack(pop)

// Power monitor: the card's own per-rail voltage, current and power (INA3221-class sensors on the board).
// NVIDIA does not document these two calls; the layouts are the ones RTSS, CapFrameX and GPU-Z use, and were
// checked on an RTX 5090 against HWiNFO (12VHPWR 12.16 V / 93.7 W here, 12.15 V / 93.3 W there).
#pragma pack(push, 1)
typedef struct { uint32_t dev_mask; int32_t offset_mw; uint32_t limit_mw, type, rail, volt_fixed_uv, pwr_slope, cur_slope;
                 int32_t cur_offset_ma; uint8_t rsvd[8], data[16]; } NvPwrChInfo;                          // 60 bytes
typedef struct { uint32_t version, supported, period_ms, samples, mask, rel_mask, total_mask; uint8_t total_idx, rsvd[11];
                 NvPwrChInfo ch[32]; uint8_t rels[32 * 40]; } NvPwrInfo;                                   // 3240 bytes
typedef struct { uint32_t avg_mw, min_mw, max_mw, cur_ma, volt_uv; uint64_t energy_mj; uint8_t rsvd[16]; } NvPwrChStatus;   // 44 bytes
typedef struct { uint32_t version, mask, total_mw; uint8_t rsvd[16]; NvPwrChStatus ch[32]; } NvPwrStatus;  // 1436 bytes
#pragma pack(pop)
_Static_assert(sizeof(NvPwrInfo) == 3240 && sizeof(NvPwrStatus) == 1436, "power monitor layouts");
#define PWR_RAIL_AUX_CONNECTOR 0xDA      // the auxiliary power connector input: the 16-pin on RTX 50
#define PWR_RAIL_PEX12V        0xFF      // PCIe slot 12 V
#define NV_VER(type, v) ((uint32_t)(sizeof(type) | ((v) << 16)))

static HMODULE s_nvapi;
static void*   s_gpu;
static uint32_t s_bus, s_slot, s_thermal_mask;
static int     s_blackwell, s_rtx40, s_gpu_index;
static char    s_name[64];

static int (__cdecl *nv_Initialize)(void);
static int (__cdecl *nv_Unload)(void);
static int (__cdecl *nv_EnumPhysicalGPUs)(void** handles, uint32_t* count);
static int (__cdecl *nv_GetFullName)(void* h, char* name);
static int (__cdecl *nv_GetBusId)(void* h, uint32_t* v);
static int (__cdecl *nv_GetBusSlotId)(void* h, uint32_t* v);
static int (__cdecl *nv_GetThermalSensors)(void* h, NvThermalEx* t);
static int (__cdecl *nv_GetThermalSettings)(void* h, uint32_t idx, NvThermalSettings* t);
static int (__cdecl *nv_FanCoolersGetStatus)(void* h, NvFanStatus* f);
static int (__cdecl *nv_GetDynPstates)(void* h, NvDynPstates* p);
static int (__cdecl *nv_GetClocks)(void* h, NvClocks* c);
static int (__cdecl *nv_VoltRails)(void* h, NvVoltRails* v);
static int (__cdecl *nv_PwrMonInfo)(void* h, NvPwrInfo* p);
static int (__cdecl *nv_PwrMonStatus)(void* h, NvPwrStatus* p);
static int      s_ch_conn = -1, s_ch_slot = -1;      // power-monitor channels of the connector and slot rails
static uint32_t s_pm_mask, s_pm_sig; static double s_pm_t_change, s_pm_t_try; static int s_pm_live;
static int      s_pm_whole;                           // connector + slot add up to the whole board (one connector)

// ----------------------------------------------------------------- NVML -----
typedef struct { unsigned fieldId, scopeId; long long timestamp, latencyUsec; int valueType, nvmlReturn;
                 union { double d; unsigned ui; unsigned long ul; unsigned long long ull; long long sll; int si; unsigned short us; } v; } NvmlField;
typedef struct { unsigned long long total, free, used; } NvmlMem;
typedef struct { char busIdLegacy[16]; unsigned domain, bus, device, pciDeviceId, pciSubSystemId; char busId[32]; } NvmlPci;

static HMODULE s_nvml;
static void*   s_dev;
static int (*ml_Init)(void);
static int (*ml_Shutdown)(void);
static int (*ml_GetCount)(unsigned*);
static int (*ml_GetHandleByIndex)(unsigned, void**);
static int (*ml_GetPciInfo)(void*, NvmlPci*);
static int (*ml_GetFieldValues)(void*, int, NvmlField*);
static int (*ml_GetPowerUsage)(void*, unsigned*);
static int (*ml_GetMemoryInfo)(void*, NvmlMem*);
static int (*ml_GetTemperature)(void*, int, unsigned*);
static int (*ml_GetClockReasons)(void*, unsigned long long*);
static int (*ml_SetPowerLimit)(void*, unsigned);

// --------------------------------------------------------------- PawnIO -----
// Driver interface from PawnIO's pawnio_um.h: device type 41394, METHOD_BUFFERED.
#define PIO_DEVICE       L"\\\\?\\GLOBALROOT\\Device\\PawnIO"
#define PIO_LOAD_BINARY  0xA1B22084u     // CTL_CODE(41394, 0x821, 0, 0): in = the whole signed module
#define PIO_EXECUTE_FN   0xA1B22104u     // CTL_CODE(41394, 0x841, 0, 0): in = char name[32] + ULONG64 args, out = ULONG64 results
static HANDLE  s_pio, s_pci_mutex;
static int     s_pio_status;
static volatile LONG s_pio_retry;        // set after the driver was installed: reconnect on the next slow sample
static double  s_pio_t_try;

// Signed module from PawnIO.Modules 0.2.12 (LGPL-2.1-or-later, source: github.com/namazso/PawnIO.Modules).
static const unsigned char k_nvidia_bin[] = {
#embed "../modules/Nvidia.bin"
};
// Official PawnIO 2.2.0 installer, unmodified (c) namazso, "This installer can be redistributed unmodified."
// Only touched when the user clicks "Install the hotspot sensor driver", so it costs disk space, not memory.
#ifndef HOTSPOT_NO_BUNDLED_SETUP
static const unsigned char k_pawnio_setup[] = {
#embed "../third_party/PawnIO_setup.exe"
};
#endif

// -------------------------------------------------------- shared memory -----
#pragma pack(push, 1)
typedef struct { uint32_t sig, ver, rev; int64_t poll_time; uint32_t offSensor, sizeSensor, numSensor,
                 offReading, sizeReading, numReading, pollPeriod; } HwiHdr;
typedef struct { uint32_t type, sensorIndex, readingId; char labelOrig[128]; char labelUser[128]; char unit[16];
                 double value, vmin, vmax, vavg; } HwiReading;
typedef struct { uint32_t id, inst; char nameOrig[128]; char nameUser[128]; } HwiSensor;
typedef struct { WCHAR name[256]; WCHAR unit[8]; uint32_t digits; double value; } GpuzSensor;
typedef struct { uint32_t version; volatile LONG busy; uint32_t lastUpdate;
                 struct { WCHAR key[256]; WCHAR value[256]; } data[128]; GpuzSensor sensors[128]; } GpuzShm;
#pragma pack(pop)
#define HWI_SIG 0x53695748u     // "HWiS"
enum { HWI_TEMP = 1, HWI_VOLT = 2, HWI_FAN = 3, HWI_CURRENT = 4, HWI_POWER = 5 };

typedef struct {
    HANDLE map; const uint8_t* view; SIZE_T size; double t_retry;
    // cached reading indices (-1 = absent)
    int i_hot, i_rail_v, i_slot_v, i_rail_w, i_slot_w, i_rail_a, i_pin[6];
    uint32_t sig_num, sig_off, sig_size; double t_scan; int64_t last_poll;
} HwiState;
static HwiState s_hwi;
static struct { HANDLE map; const GpuzShm* view; double t_retry; uint32_t last_update; } s_gpuz;
static uint32_t s_rail_seq;

// ----------------------------------------------------------------- utils ----
static int ihas(const char* s, const char* sub) {
    for (; *s; s++) {
        const char *a = s, *b = sub;
        while (*a && *b && (((*a) | 32) == ((*b) | 32) || *a == *b)) { a++; b++; }
        if (!*b) return 1;
    }
    return 0;
}
static int whas(const WCHAR* s, const WCHAR* sub) {
    for (; *s; s++) {
        const WCHAR *a = s, *b = sub;
        while (*a && *b && (((*a) | 32) == ((*b) | 32) || *a == *b)) { a++; b++; }
        if (!*b) return 1;
    }
    return 0;
}
static int64_t unix_now(void) {
    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (int64_t)(t / 10000000ull) - 11644473600ll;
}

const wchar_t* src_name(int src) {
    static const wchar_t* n[] = { L"none", L"driver", L"PawnIO", L"HWiNFO", L"GPU-Z", L"driver" };
    return n[src < 0 || src > SRC_NVML ? 0 : src];
}
const wchar_t* pio_text(int st) {
    static const wchar_t* n[] = { L"not needed", L"sensor driver not installed", L"needs administrator",
        L"sensor module missing", L"sensor module refused by the driver", L"register read failed", L"ok" };
    return n[st < 0 || st > PIO_OK ? 0 : st];
}

// ----------------------------------------------------------------- init -----
static void* qi(nvapi_qi_t q, unsigned id) { return q ? q(id) : NULL; }

// Finds which power-monitor channels are the connector and the slot. Channel numbers differ per board, so they
// are looked up by rail id; a channel with a fixed (assumed) voltage is not a measurement and is skipped.
static void rail_open(void) {
    static NvPwrInfo info;
    s_ch_conn = s_ch_slot = -1; s_pm_mask = 0; s_pm_whole = 1; s_pm_t_try = now_s();
    if (!nv_PwrMonInfo || !nv_PwrMonStatus || !s_gpu) return;
    ZeroMemory(&info, sizeof info);
    info.version = NV_VER(NvPwrInfo, 3);
    if (nv_PwrMonInfo(s_gpu, &info) != 0 || !info.supported) return;
    for (int i = 0; i < 32; i++) {
        if (!((info.mask >> i) & 1) || info.ch[i].volt_fixed_uv) continue;
        if (info.ch[i].rail == PWR_RAIL_AUX_CONNECTOR && s_ch_conn < 0) s_ch_conn = i;
        else if (info.ch[i].rail == PWR_RAIL_PEX12V && s_ch_slot < 0) s_ch_slot = i;
        else if (info.ch[i].rail == 0xDB || info.ch[i].rail == 0xDC) s_pm_whole = 0;   // further power inputs (dual-connector boards)
    }
    if (s_ch_conn < 0) return;
    s_pm_mask = (1u << s_ch_conn) | (s_ch_slot >= 0 ? 1u << s_ch_slot : 0);
}

// The 16-pin rail straight from the driver. Returns 1 with the snapshot filled when the reading is live.
static int rail_read(Snapshot* o) {
    static NvPwrStatus st;
    double t = now_s();
    if (s_ch_conn < 0) {                                       // not found (yet): look again now and then
        if (!s_gpu || !nv_PwrMonInfo || t - s_pm_t_try < 30.0) return 0;
        rail_open();
        if (s_ch_conn < 0) return 0;
    }
    ZeroMemory(&st, sizeof st);
    st.version = NV_VER(NvPwrStatus, 1); st.mask = s_pm_mask;
    int ok = nv_PwrMonStatus(s_gpu, &st) == 0;
    const NvPwrChStatus* c = &st.ch[s_ch_conn];
    float v = ok ? c->volt_uv / 1e6f : NA;
    if (ok && (v < 5.0f || v > 16.0f)) ok = 0;                 // not a 12 V measurement
    if (ok) {
        // The driver refreshes these about every 100 ms. Numbers that stop moving altogether are a stuck
        // reading (seen on some drivers after sleep), and a stuck "12.1 V" must never pass as a healthy rail.
        uint32_t sig = c->volt_uv * 31u + c->cur_ma * 17u + c->avg_mw * 7u + (uint32_t)c->energy_mj;
        if (sig != s_pm_sig) { s_pm_sig = sig; s_pm_t_change = t; s_rail_seq++; }
        else if (!s_pm_live || t - s_pm_t_change > 5.0) ok = 0;   // frozen, or still the same frozen numbers as before
    }
    if (ok != s_pm_live) {
        s_pm_live = ok;
        if (ok) logf_(L"12V rail: %.2f V, %.1f A on the 16-pin, read from the driver (slot rail %ls)", v, c->cur_ma / 1000.0f, s_ch_slot >= 0 ? L"available" : L"not reported");
        else { logf_(L"12V rail: the driver's reading stopped or froze; guarding on connector power until it returns"); s_pm_t_try = t; s_ch_conn = -1; }
    }
    if (!ok) return 0;
    o->rail_src = SRC_NVAPI; o->rail_fresh = 1; o->pin_n = 0;
    o->rail_v = v; o->rail_w = c->avg_mw / 1000.0f; o->rail_a = c->cur_ma / 1000.0f;
    if (s_ch_slot >= 0 && st.ch[s_ch_slot].volt_uv > 5000000u && st.ch[s_ch_slot].volt_uv < 16000000u) {
        o->slot_v = st.ch[s_ch_slot].volt_uv / 1e6f; o->slot_w = st.ch[s_ch_slot].avg_mw / 1000.0f;
    }
    return 1;
}

static int nvapi_open(void) {
    s_gpu = NULL;
    if (!s_nvapi) s_nvapi = LoadLibraryExW(L"nvapi64.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!s_nvapi) return 0;
    nvapi_qi_t q = (nvapi_qi_t)(void*)GetProcAddress(s_nvapi, "nvapi_QueryInterface");
    if (!q) return 0;
    nv_Initialize          = qi(q, 0x0150E828);
    nv_Unload              = qi(q, 0xD22BDD7E);
    nv_EnumPhysicalGPUs    = qi(q, 0xE5AC921F);
    nv_GetFullName         = qi(q, 0xCEEE8E9F);
    nv_GetBusId            = qi(q, 0x1BE0B8E5);
    nv_GetBusSlotId        = qi(q, 0x2A0A350F);
    nv_GetThermalSensors   = qi(q, 0x65FE3AAD);
    nv_GetThermalSettings  = qi(q, 0xE3640A56);
    nv_FanCoolersGetStatus = qi(q, 0x35AED5E8);
    nv_GetDynPstates       = qi(q, 0x60DED2ED);
    nv_GetClocks           = qi(q, 0xDCB616C3);
    nv_VoltRails           = qi(q, 0x465F9BCF);
    nv_PwrMonInfo          = qi(q, 0xC12EB19E);
    nv_PwrMonStatus        = qi(q, 0xF40238EF);
    if (!nv_Initialize || !nv_EnumPhysicalGPUs || nv_Initialize() != 0) return 0;

    void* handles[64] = { 0 }; uint32_t count = 0;
    if (nv_EnumPhysicalGPUs(handles, &count) != 0 || count == 0) return 0;
    s_gpu = handles[(uint32_t)s_gpu_index < count ? s_gpu_index : 0];

    s_name[0] = 0;
    if (nv_GetFullName) nv_GetFullName(s_gpu, s_name);
    s_name[63] = 0;
    s_blackwell = (strncmp(s_name, "NVIDIA GeForce RTX 50", 21) == 0) || ihas(s_name, "Blackwell");
    s_rtx40     = (strncmp(s_name, "NVIDIA GeForce RTX 40", 21) == 0);
    s_bus = s_slot = 0;
    if (nv_GetBusId)     nv_GetBusId(s_gpu, &s_bus);
    if (nv_GetBusSlotId) nv_GetBusSlotId(s_gpu, &s_slot);

    // Find how many thermal channels the driver accepts (same probe LibreHardwareMonitor uses).
    s_thermal_mask = 0;
    if (nv_GetThermalSensors) {
        int bit;
        for (bit = 0; bit < 32; bit++) {
            NvThermalEx t; ZeroMemory(&t, sizeof t);
            t.version = NV_VER(NvThermalEx, 2); t.mask = 1u << bit;
            if (nv_GetThermalSensors(s_gpu, &t) != 0) break;
        }
        s_thermal_mask = bit >= 32 ? 0xFFFFFFFFu : ((1u << bit) - 1);
    }
    rail_open();
    return 1;
}

static int nvml_open(void) {
    s_dev = NULL;
    if (!s_nvml) s_nvml = LoadLibraryExW(L"nvml.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!s_nvml) {
        wchar_t p[MAX_PATH];
        if (ExpandEnvironmentStringsW(L"%ProgramW6432%\\NVIDIA Corporation\\NVSMI\\nvml.dll", p, MAX_PATH))
            s_nvml = LoadLibraryExW(p, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    }
    if (!s_nvml) return 0;
#define ML(name) (void*)GetProcAddress(s_nvml, name)
    ml_Init             = ML("nvmlInit_v2");
    ml_Shutdown         = ML("nvmlShutdown");
    ml_GetCount         = ML("nvmlDeviceGetCount_v2");
    ml_GetHandleByIndex = ML("nvmlDeviceGetHandleByIndex_v2");
    ml_GetPciInfo       = ML("nvmlDeviceGetPciInfo_v3");
    ml_GetFieldValues   = ML("nvmlDeviceGetFieldValues");
    ml_GetPowerUsage    = ML("nvmlDeviceGetPowerUsage");
    ml_GetMemoryInfo    = ML("nvmlDeviceGetMemoryInfo");
    ml_GetTemperature   = ML("nvmlDeviceGetTemperature");
    ml_GetClockReasons  = ML("nvmlDeviceGetCurrentClocksEventReasons");
    if (!ml_GetClockReasons) ml_GetClockReasons = ML("nvmlDeviceGetCurrentClocksThrottleReasons");
    ml_SetPowerLimit    = ML("nvmlDeviceSetPowerManagementLimit");
#undef ML
    if (!ml_Init || !ml_GetHandleByIndex || ml_Init() != 0) return 0;

    unsigned n = 0, pick = 0;
    if (ml_GetCount && ml_GetCount(&n) == 0 && n > 1 && ml_GetPciInfo && s_gpu) {
        for (unsigned i = 0; i < n; i++) {                    // match NVAPI's GPU by PCI bus
            void* d; NvmlPci pci;
            if (ml_GetHandleByIndex(i, &d) == 0 && ml_GetPciInfo(d, &pci) == 0 && pci.bus == s_bus) { pick = i; break; }
        }
    }
    return ml_GetHandleByIndex(pick, &s_dev) == 0 && s_dev;
}

static int read_file(const wchar_t* path, uint8_t** data, DWORD* size) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD n = GetFileSize(f, NULL), got = 0;
    int ok = 0;
    if (n > 0 && n < (4u << 20)) {
        *data = (uint8_t*)HeapAlloc(GetProcessHeap(), 0, n);
        ok = *data && ReadFile(f, *data, n, &got, NULL) && got == n;
        if (!ok && *data) HeapFree(GetProcessHeap(), 0, *data);
        *size = n;
    }
    CloseHandle(f);
    return ok;
}

static void pawnio_close(void) {
    if (s_pio) { CloseHandle(s_pio); s_pio = NULL; }           // closing the handle unloads the module
}

static void pawnio_open(void) {
    s_pio_status = PIO_UNUSED;
    s_pio_t_try = now_s();
    if (!s_blackwell) return;                                 // older cards expose hotspot through NVAPI
    pawnio_close();

    HANDLE h = CreateFileW(PIO_DEVICE, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();                             // the device only admits SYSTEM and Administrators
        s_pio_status = e == ERROR_ACCESS_DENIED ? PIO_NEED_ADMIN : PIO_NO_DRIVER;
        return;
    }
    // A module next to the exe wins (lets a newer signed module be dropped in for a future card); the built-in one otherwise.
    wchar_t path[MAX_PATH]; uint8_t* blob = NULL; DWORD size = 0, ret = 0;
    wsprintfW(path, L"%sNvidia.bin", g_dir);
    int from_file = read_file(path, &blob, &size);
    BOOL ok = DeviceIoControl(h, PIO_LOAD_BINARY, from_file ? (void*)blob : (void*)k_nvidia_bin, from_file ? size : (DWORD)sizeof k_nvidia_bin, NULL, 0, &ret, NULL);
    DWORD e = ok ? 0 : GetLastError();
    if (from_file) HeapFree(GetProcessHeap(), 0, blob);
    if (!ok && from_file) {                                   // a stale or damaged file must not cost the hotspot
        logf_(L"Nvidia.bin next to the exe was refused (error %lu), using the built-in module", e);
        CloseHandle(h);
        h = CreateFileW(PIO_DEVICE, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) { s_pio_status = PIO_NO_DRIVER; return; }
        ok = DeviceIoControl(h, PIO_LOAD_BINARY, (void*)k_nvidia_bin, (DWORD)sizeof k_nvidia_bin, NULL, 0, &ret, NULL);
        e = ok ? 0 : GetLastError();
    }
    if (!ok) { CloseHandle(h); s_pio_status = PIO_LOAD_FAIL; logf_(L"PawnIO refused the sensor module (error %lu)", e); return; }
    s_pio = h;

    // Monitoring tools share this mutex to serialise PCI access.
    if (!s_pci_mutex) s_pci_mutex = CreateMutexW(NULL, FALSE, L"Global\\Access_PCI");
    s_pio_status = PIO_OK;
}

// Blackwell thermal channels: BAR0+0xAD0A90.., bit 30 = valid, low 16 bits = 1/256 C.
static int pawnio_hotspot(float ch[6], float* hottest) {
    for (int i = 0; i < 6; i++) ch[i] = NA;
    *hottest = NA;
    if (!s_pio) return 0;
    struct { char name[32]; ULONG64 arg[3]; } in;
    ULONG64 out[6] = { 0 }; DWORD got = 0;
    ZeroMemory(&in, sizeof in);
    lstrcpyA(in.name, "ioctl_read_thermal_registers");
    in.arg[0] = s_bus; in.arg[1] = s_slot; in.arg[2] = 0;
    if (s_pci_mutex) {
        DWORD w = WaitForSingleObject(s_pci_mutex, 10);
        if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) return 0;     // busy: keep last value
    }
    BOOL ok = DeviceIoControl(s_pio, PIO_EXECUTE_FN, &in, sizeof in, out, sizeof out, &got, NULL);
    if (s_pci_mutex) ReleaseMutex(s_pci_mutex);
    if (!ok) { s_pio_status = PIO_EXEC_FAIL; return -1; }
    s_pio_status = PIO_OK;
    float best = NA;
    for (DWORD i = 0; i < got / sizeof(ULONG64) && i < 6; i++) {
        uint32_t raw = (uint32_t)out[i];
        if (!(raw & (1u << 30))) continue;
        float t = (raw & 0xFFFF) / 256.0f;
        if (t <= 0.0f || t >= 150.0f) continue;
        ch[i] = t;
        if (!VALID(best) || t > best) best = t;
    }
    *hottest = best;
    return VALID(best);
}

// Installs the PawnIO driver from the copy inside this exe. Runs on the UI thread, only on the user's click.
// Returns 1 installed, 2 installed but Windows must restart, 0 failed or cancelled.
#ifndef HOTSPOT_NO_BUNDLED_SETUP
int sensors_driver_install(void) {
    wchar_t tmp[MAX_PATH], path[MAX_PATH], args[] = L"-install -silent";
    if (!GetTempPathW(MAX_PATH - 40, tmp)) return 0;
    wsprintfW(path, L"%sPawnIO_setup_%lu_%lu.exe", tmp, GetCurrentProcessId(), GetTickCount());
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) { logf_(L"driver install: cannot write the installer (error %lu)", GetLastError()); return 0; }
    DWORD wr = 0; BOOL ok = WriteFile(f, k_pawnio_setup, (DWORD)sizeof k_pawnio_setup, &wr, NULL) && wr == sizeof k_pawnio_setup;
    CloseHandle(f);
    // Reopen denying writers, and check what is on disk is still exactly our copy before anything runs it.
    HANDLE hold = ok ? CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    int same = 0;
    if (hold != INVALID_HANDLE_VALUE) {
        uint8_t* buf = (uint8_t*)HeapAlloc(GetProcessHeap(), 0, sizeof k_pawnio_setup);
        DWORD got = 0;
        same = buf && GetFileSize(hold, NULL) == sizeof k_pawnio_setup && ReadFile(hold, buf, (DWORD)sizeof k_pawnio_setup, &got, NULL)
               && got == sizeof k_pawnio_setup && memcmp(buf, k_pawnio_setup, sizeof k_pawnio_setup) == 0;
        if (buf) HeapFree(GetProcessHeap(), 0, buf);
    }
    int result = 0;
    if (same) {
        SHELLEXECUTEINFOW se; ZeroMemory(&se, sizeof se);       // the installer asks for administrator itself
        se.cbSize = sizeof se; se.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC; se.lpFile = path; se.lpParameters = args; se.nShow = SW_HIDE;
        if (ShellExecuteExW(&se) && se.hProcess) {
            DWORD code = 1;
            if (WaitForSingleObject(se.hProcess, 120000) == WAIT_OBJECT_0) GetExitCodeProcess(se.hProcess, &code);
            CloseHandle(se.hProcess);
            result = code == 0 ? 1 : code == ERROR_SUCCESS_REBOOT_REQUIRED ? 2 : 0;
            logf_(L"driver install: PawnIO setup finished with code 0x%08lX", code);
        } else logf_(L"driver install: setup did not start (error %lu)", GetLastError());
    } else logf_(L"driver install: installer copy failed its check");
    if (hold != INVALID_HANDLE_VALUE) CloseHandle(hold);
    DeleteFileW(path);
    if (result) InterlockedExchange(&s_pio_retry, 1);
    return result;
}
int sensors_driver_verify(void) { return 1; }               // the installer is inside this exe
// Writes the bundled installer out unchanged, so its signature can be checked or it can be run by hand.
int sensors_driver_extract(const wchar_t* path) {
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD wr = 0; BOOL ok = WriteFile(f, k_pawnio_setup, (DWORD)sizeof k_pawnio_setup, &wr, NULL) && wr == sizeof k_pawnio_setup;
    CloseHandle(f);
    return ok;
}
#else
int sensors_driver_extract(const wchar_t* path) { (void)path; return 0; }
static int file_sha256(HANDLE f, uint8_t out[32]) {
    static uint8_t buf[1 << 16];
    BCRYPT_ALG_HANDLE alg = NULL; BCRYPT_HASH_HANDLE h = NULL; int ok = 0;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0) return 0;
    if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) >= 0) {
        DWORD got = 0; ok = 1;
        while (ok && ReadFile(f, buf, sizeof buf, &got, NULL) && got) ok = BCryptHashData(h, buf, got, 0) >= 0;
        if (ok) ok = BCryptFinishHash(h, out, 32, 0) >= 0;
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}
// Lean build: the official installer ships beside the exe instead of inside it. It is run with administrator
// rights, so it only runs if it is byte for byte the pinned official file, and it is held read-only meanwhile.
// Opens PawnIO_setup.exe next to the exe so nobody can change it, and says whether it is the pinned official file.
static HANDLE setup_open_checked(wchar_t* path, int* same) {
    wsprintfW(path, L"%sPawnIO_setup.exe", g_dir);
    *same = 0;
    HANDLE hold = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (hold == INVALID_HANDLE_VALUE) return hold;
    uint8_t sum[32]; LARGE_INTEGER size; size.QuadPart = 0;
    *same = GetFileSizeEx(hold, &size) && size.QuadPart == (LONGLONG)PAWNIO_SETUP_SIZE && file_sha256(hold, sum)
            && memcmp(sum, k_pawnio_setup_sha256, 32) == 0;
    return hold;
}
int sensors_driver_verify(void) {
    wchar_t path[MAX_PATH]; int same;
    HANDLE hold = setup_open_checked(path, &same);
    if (hold != INVALID_HANDLE_VALUE) CloseHandle(hold);
    return same;
}
int sensors_driver_install(void) {
    wchar_t path[MAX_PATH], args[] = L"-install -silent";
    int same;
    HANDLE hold = setup_open_checked(path, &same);
    if (hold == INVALID_HANDLE_VALUE) { logf_(L"driver install: PawnIO_setup.exe is not next to hotspot.exe (error %lu)", GetLastError()); return 0; }
    int result = 0;
    if (same) {
        SHELLEXECUTEINFOW se; ZeroMemory(&se, sizeof se);
        se.cbSize = sizeof se; se.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC; se.lpFile = path; se.lpParameters = args; se.nShow = SW_HIDE;
        if (ShellExecuteExW(&se) && se.hProcess) {
            DWORD code = 1;
            if (WaitForSingleObject(se.hProcess, 120000) == WAIT_OBJECT_0) GetExitCodeProcess(se.hProcess, &code);
            CloseHandle(se.hProcess);
            logf_(L"driver install: PawnIO setup finished with code 0x%08lX", code);
            result = code == 0 ? 1 : code == ERROR_SUCCESS_REBOOT_REQUIRED ? 2 : 0;
        } else logf_(L"driver install: setup did not start (error %lu)", GetLastError());
    } else logf_(L"driver install: PawnIO_setup.exe next to hotspot.exe is not the official installer this build expects, not running it");
    CloseHandle(hold);
    if (result) InterlockedExchange(&s_pio_retry, 1);
    return result;
}
#endif

int sensors_init(int gpu_index) {
    s_gpu_index = gpu_index;
    int a = nvapi_open();
    int b = nvml_open();
    if (a) pawnio_open();
    s_hwi.i_hot = -1;
    return a || b;
}

void sensors_shutdown(void) {
    pawnio_close();
    if (s_pci_mutex) { CloseHandle(s_pci_mutex); s_pci_mutex = NULL; }
    if (s_hwi.view) UnmapViewOfFile(s_hwi.view);
    if (s_hwi.map) CloseHandle(s_hwi.map);
    if (s_gpuz.view) UnmapViewOfFile(s_gpuz.view);
    if (s_gpuz.map) CloseHandle(s_gpuz.map);
    ZeroMemory(&s_hwi, sizeof s_hwi); ZeroMemory(&s_gpuz, sizeof s_gpuz);
    if (s_dev && ml_Shutdown) ml_Shutdown();
    s_dev = NULL;
    if (s_gpu && nv_Unload) nv_Unload();
    s_gpu = NULL;
}

// Driver resets (TDR, driver update) invalidate handles; reconnect quietly.
static int s_fail_streak; static double s_t_reinit;
static void maybe_reinit(int ok) {
    if (ok) { s_fail_streak = 0; return; }
    if (++s_fail_streak < 8) return;
    double t = now_s();
    if (t - s_t_reinit < 10.0) return;
    s_t_reinit = t; s_fail_streak = 0;
    logf_(L"sensor calls failing, reconnecting to the driver");
    if (s_dev && ml_Shutdown) ml_Shutdown();
    s_dev = NULL;
    if (s_gpu && nv_Unload) nv_Unload();
    s_gpu = NULL;
    nvapi_open(); nvml_open();
}

// ------------------------------------------------------- HWiNFO bridge ------
static void hwi_close(void) {
    if (s_hwi.view) UnmapViewOfFile(s_hwi.view);
    if (s_hwi.map) CloseHandle(s_hwi.map);
    s_hwi.view = NULL; s_hwi.map = NULL; s_hwi.size = 0; s_hwi.sig_num = 0;
}
static const HwiReading* hwi_reading(const HwiHdr* h, int i) {
    if (i < 0 || (uint32_t)i >= h->numReading) return NULL;
    SIZE_T off = (SIZE_T)h->offReading + (SIZE_T)i * h->sizeReading;
    if (off + sizeof(HwiReading) > s_hwi.size) return NULL;
    return (const HwiReading*)(s_hwi.view + off);
}
static int is_16pin(const char* l) {
    return ihas(l, "16-pin") || ihas(l, "16 pin") || ihas(l, "hvpwr") || ihas(l, "12vhpwr") || ihas(l, "12v-2x6") || ihas(l, "12v2x6");
}
static int pin_number(const char* l) {        // "... Pin 3 ..." / "Pin#3" / "Pin3" on a 16-pin rail -> 1..6
    if (ihas(l, "8-pin") || ihas(l, "6-pin")) return 0;
    for (const char* p = l; *p; p++) {
        if (((p[0] | 32) == 'p') && ((p[1] | 32) == 'i') && ((p[2] | 32) == 'n')) {
            if (p > l && p[-1] == '-') continue;                 // the "pin" of "16-pin"
            const char* q = p + 3;
            while (*q == ' ' || *q == '#') q++;
            if (*q >= '1' && *q <= '6' && !(q[1] >= '0' && q[1] <= '9')) return *q - '0';
        }
    }
    return 0;
}
static void hwi_scan(const HwiHdr* h) {
    HwiState* s = &s_hwi;
    s->i_hot = s->i_rail_v = s->i_slot_v = s->i_rail_w = s->i_slot_w = s->i_rail_a = -1;
    for (int k = 0; k < 6; k++) s->i_pin[k] = -1;
    int gpu_sensor = -1;
    for (uint32_t i = 0; i < h->numReading; i++) {
        const HwiReading* r = hwi_reading(h, (int)i);
        if (!r) break;
        // only readings that belong to an NVIDIA GPU sensor group
        SIZE_T so = (SIZE_T)h->offSensor + (SIZE_T)r->sensorIndex * h->sizeSensor;
        if (r->sensorIndex >= h->numSensor || so + sizeof(HwiSensor) > s->size) continue;
        const HwiSensor* sn = (const HwiSensor*)(s->view + so);
        char name[129]; memcpy(name, sn->nameOrig, 128); name[128] = 0;
        if (!ihas(name, "GPU") || !(ihas(name, "NVIDIA") || ihas(name, "GeForce") || ihas(name, "RTX") || ihas(name, "GTX"))) continue;
        if (gpu_sensor < 0) gpu_sensor = (int)r->sensorIndex;
        if ((int)r->sensorIndex != gpu_sensor) continue;         // first NVIDIA GPU only
        char l[129]; memcpy(l, r->labelOrig, 128); l[128] = 0;
        switch (r->type) {
        case HWI_TEMP:    if (s->i_hot < 0 && (ihas(l, "hot spot") || ihas(l, "hotspot"))) s->i_hot = (int)i; break;
        case HWI_VOLT:    if (s->i_rail_v < 0 && is_16pin(l)) s->i_rail_v = (int)i;
                          else if (s->i_slot_v < 0 && ihas(l, "pcie") && ihas(l, "12v")) s->i_slot_v = (int)i; break;
        case HWI_POWER:   if (s->i_rail_w < 0 && is_16pin(l)) s->i_rail_w = (int)i;
                          else if (s->i_slot_w < 0 && ihas(l, "pcie") && ihas(l, "12v")) s->i_slot_w = (int)i; break;
        case HWI_CURRENT: { int p = pin_number(l);
                          if (p && s->i_pin[p - 1] < 0) s->i_pin[p - 1] = (int)i;
                          else if (!p && s->i_rail_a < 0 && is_16pin(l)) s->i_rail_a = (int)i; } break;
        }
    }
    s->sig_num = h->numReading; s->sig_off = h->offReading; s->sig_size = h->sizeReading; s->t_scan = now_s();
}
static float hwi_val(const HwiHdr* h, int i) {
    const HwiReading* r = hwi_reading(h, i);
    return r ? (float)r->value : NA;
}
// returns 1 when HWiNFO data is live
static int hwi_read(Snapshot* o, float* hot) {
    HwiState* s = &s_hwi; double t = now_s();
    *hot = NA;
    if (!s->view) {
        if (t < s->t_retry) return 0;
        s->t_retry = t + 5.0;
        s->map = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Global\\HWiNFO_SENS_SM2");
        if (!s->map) return 0;
        s->view = (const uint8_t*)MapViewOfFile(s->map, FILE_MAP_READ, 0, 0, 0);
        if (!s->view) { hwi_close(); return 0; }
        MEMORY_BASIC_INFORMATION mbi;
        s->size = VirtualQuery(s->view, &mbi, sizeof mbi) ? mbi.RegionSize : 0;
        s->last_poll = 0;
    }
    const HwiHdr* h = (const HwiHdr*)s->view;
    if (s->size < sizeof(HwiHdr) || h->sig != HWI_SIG || h->sizeReading < sizeof(HwiReading) || h->sizeSensor < sizeof(HwiSensor)) {
        hwi_close(); return 0;                                    // HWiNFO closed or shared memory switched off
    }
    int64_t age = unix_now() - h->poll_time;
    int64_t limit = 6;
    if (h->ver >= 2 && h->pollPeriod >= 500 && h->pollPeriod <= 60000) limit = 3 * (int64_t)h->pollPeriod / 1000 + 3;
    if (age > limit || age < -5) {                                // stale: e.g. the free version's 12 h cut-off
        if (age > 30) hwi_close();
        return 0;
    }
    if (s->sig_num != h->numReading || s->sig_off != h->offReading || s->sig_size != h->sizeReading || t - s->t_scan > 30.0)
        hwi_scan(h);
    if (h->poll_time != s->last_poll) { s->last_poll = h->poll_time; if (o->rail_src == SRC_NONE) s_rail_seq++; }
    *hot = hwi_val(h, s->i_hot);
    float v = hwi_val(h, s->i_rail_v);
    if (VALID(v) && o->rail_src == SRC_NONE) {                    // only when the driver itself gave no rail reading
        o->rail_src = SRC_HWINFO; o->rail_fresh = 1;
        o->rail_v = v; o->slot_v = hwi_val(h, s->i_slot_v);
        o->rail_w = hwi_val(h, s->i_rail_w); o->slot_w = hwi_val(h, s->i_slot_w);
        o->rail_a = hwi_val(h, s->i_rail_a);
    }
    // Per-pin currents exist on a few cards only (ASUS Astral) and only through HWiNFO: a bonus when it is running.
    o->pin_n = 0;
    if (o->rail_fresh) for (int k = 0; k < 6; k++) { o->pin_a[k] = hwi_val(h, s->i_pin[k]); if (VALID(o->pin_a[k])) o->pin_n = k + 1; }
    return 1;
}

// For --rail-log: HWiNFO's own figures for the same rails (16-pin V, slot V, 16-pin W, slot W, 16-pin A), when it
// is running with Shared Memory Support on. Never used for guarding while the driver reports the rail itself.
int sensors_hwinfo_rail(float out[5]) {
    for (int i = 0; i < 5; i++) out[i] = NA;
    if (!s_hwi.view) return 0;
    const HwiHdr* h = (const HwiHdr*)s_hwi.view;
    out[0] = hwi_val(h, s_hwi.i_rail_v); out[1] = hwi_val(h, s_hwi.i_slot_v);
    out[2] = hwi_val(h, s_hwi.i_rail_w); out[3] = hwi_val(h, s_hwi.i_slot_w); out[4] = hwi_val(h, s_hwi.i_rail_a);
    return VALID(out[0]);
}

// -------------------------------------------------------- GPU-Z bridge ------
static int gpuz_read(Snapshot* o, float* hot) {
    double t = now_s();
    *hot = NA;
    if (!s_gpuz.view) {
        if (t < s_gpuz.t_retry) return 0;
        s_gpuz.t_retry = t + 5.0;
        s_gpuz.map = OpenFileMappingW(FILE_MAP_READ, FALSE, L"GPUZShMem");
        if (!s_gpuz.map) return 0;
        s_gpuz.view = (const GpuzShm*)MapViewOfFile(s_gpuz.map, FILE_MAP_READ, 0, 0, sizeof(GpuzShm));
        if (!s_gpuz.view) { CloseHandle(s_gpuz.map); s_gpuz.map = NULL; return 0; }
    }
    const GpuzShm* g = s_gpuz.view;
    uint32_t age = GetTickCount() - g->lastUpdate;
    if (age > 8000) {
        if (age > 30000) { UnmapViewOfFile(s_gpuz.view); CloseHandle(s_gpuz.map); s_gpuz.view = NULL; s_gpuz.map = NULL; }
        return 0;
    }
    float rail_v = NA, slot_v = NA, rail_w = NA, slot_w = NA;
    for (int i = 0; i < 128; i++) {
        const GpuzSensor* s = &g->sensors[i];
        if (!s->name[0]) continue;
        WCHAR n[64]; lstrcpynW(n, s->name, 64);
        int volt = (s->unit[0] == L'V' && !s->unit[1]), watt = (s->unit[0] == L'W' && !s->unit[1]);
        int p16 = whas(n, L"16-pin") || whas(n, L"12vhpwr") || whas(n, L"12v-2x6");
        if (!VALID(*hot) && (whas(n, L"hot spot") || whas(n, L"hotspot"))) *hot = (float)s->value;
        else if (volt && p16 && !VALID(rail_v)) rail_v = (float)s->value;
        else if (watt && p16 && !VALID(rail_w)) rail_w = (float)s->value;
        else if (volt && whas(n, L"pcie slot") && !VALID(slot_v)) slot_v = (float)s->value;
        else if (watt && whas(n, L"pcie slot") && !VALID(slot_w)) slot_w = (float)s->value;
    }
    if (g->lastUpdate != s_gpuz.last_update) { s_gpuz.last_update = g->lastUpdate; if (o->rail_src == SRC_NONE) s_rail_seq++; }
    if (VALID(rail_v) && o->rail_src == SRC_NONE) {
        o->rail_src = SRC_GPUZ; o->rail_fresh = 1;
        o->rail_v = rail_v; o->slot_v = slot_v; o->rail_w = rail_w; o->slot_w = slot_w; o->rail_a = NA; o->pin_n = 0;
    }
    return 1;
}

// --------------------------------------------------------------- sampling ---
static float s_bridge_hot = NAN; static int s_bridge_hot_src;
static double s_t_reasons;

void sensors_fast(Snapshot* s) {
    // 12V rail and board power from the driver's power monitor: one call covers what the guard needs.
    // A running HWiNFO or GPU-Z only fills in what the driver could not.
    static int ml_skip;
    s->rail_src = SRC_NONE; s->rail_fresh = 0; s->pin_n = 0;
    s->rail_v = s->slot_v = s->rail_w = s->slot_w = s->rail_a = NA;
    int whole = rail_read(s) && s_pm_whole && VALID(s->slot_w);
    // NVML's board power: every reading when the power monitor cannot supply it, otherwise once in four as a
    // cross-check and to keep the power limits current.
    int ask_ml = !whole || ++ml_skip >= 4;
    int ok = 0;
    s->power_w = NA;
    if (ask_ml) ml_skip = 0;
    if (ask_ml && s_dev && ml_GetFieldValues) {
        NvmlField f[6]; ZeroMemory(f, sizeof f);
        f[0].fieldId = 186; f[1].fieldId = 185; f[2].fieldId = 190; f[3].fieldId = 187; f[4].fieldId = 188; f[5].fieldId = 189;
        if (ml_GetFieldValues(s_dev, 6, f) == 0) {
            if (f[0].nvmlReturn == 0) { s->power_w = f[0].v.ui / 1000.0f; ok = 1; }
            s->power_avg_w = f[1].nvmlReturn == 0 ? f[1].v.ui / 1000.0f : NA;
            if (f[2].nvmlReturn == 0) s->limit_w     = f[2].v.ui / 1000.0f;
            if (f[3].nvmlReturn == 0) s->limit_min_w = f[3].v.ui / 1000.0f;
            if (f[4].nvmlReturn == 0) s->limit_max_w = f[4].v.ui / 1000.0f;
            if (f[5].nvmlReturn == 0) s->limit_def_w = f[5].v.ui / 1000.0f;
        }
    }
    if (ask_ml && !ok && s_dev && ml_GetPowerUsage) {
        unsigned mw = 0;
        if (ml_GetPowerUsage(s_dev, &mw) == 0) { s->power_w = mw / 1000.0f; ok = 1; }
    }
    if (whole) s->power_w = s->rail_w + s->slot_w;             // measured at the two inputs, refreshed every 100 ms
    if (!VALID(s->power_avg_w)) s->power_avg_w = s->power_w;

    // driver's own reason for holding clocks back (bit 0x80 = external power brake)
    double t = now_s();
    if (s_dev && ml_GetClockReasons && t - s_t_reasons >= 1.0) {
        unsigned long long r = 0;
        s_t_reasons = t;
        s->clk_ok = ml_GetClockReasons(s_dev, &r) == 0;
        s->clk_reasons = s->clk_ok ? r : 0;
    }

    float h1 = NA, h2 = NA;
    hwi_read(s, &h1);
    gpuz_read(s, &h2);
    if (VALID(h1) && h1 > 0 && h1 < 150)      { s_bridge_hot = h1; s_bridge_hot_src = SRC_HWINFO; }
    else if (VALID(h2) && h2 > 0 && h2 < 150) { s_bridge_hot = h2; s_bridge_hot_src = SRC_GPUZ; }
    else                                      { s_bridge_hot = NA; s_bridge_hot_src = SRC_NONE; }
    s->rail_seq = s_rail_seq;
    if (s->rail_fresh && !VALID(s->rail_a) && VALID(s->rail_w) && s->rail_v > 1.0f) s->rail_a = s->rail_w / s->rail_v;
    if (s_dev && ask_ml) maybe_reinit(ok);
}

static int tvalid(float t) { return t > 0.0f && t < 150.0f; }

void sensors_slow(Snapshot* s) {
    lstrcpynA(s->gpu_name, s_name[0] ? s_name : "NVIDIA GPU", sizeof s->gpu_name);
    s->is_blackwell = s_blackwell; s->nvapi_ok = s_gpu != NULL; s->nvml_ok = s_dev != NULL;
    s->core = s->memjn = s->hotspot = NA; s->hot_src = SRC_NONE;
    for (int i = 0; i < 6; i++) s->hs_ch[i] = NA;

    // --- temperatures ---
    float nv_hot = NA;
    if (s_gpu && nv_GetThermalSensors && s_thermal_mask) {
        NvThermalEx t; ZeroMemory(&t, sizeof t);
        t.version = NV_VER(NvThermalEx, 2); t.mask = s_thermal_mask;
        if (nv_GetThermalSensors(s_gpu, &t) == 0) {
#define TS(i) (((s_thermal_mask >> (i)) & 1) ? t.temp[i] / 256.0f : NA)
            if (s_blackwell) {                       // Blackwell: [1] core, [2] memory junction, hotspot withheld
                float c = TS(1), m = TS(2);
                if (tvalid(c)) s->core = c;
                if (tvalid(m)) s->memjn = m;
            } else {                                 // [1] hotspot, memory junction at [7] (RTX 40) or [9]
                float h = TS(1), m = TS(s_rtx40 ? 7 : 9), c = TS(0);
                if (tvalid(h)) nv_hot = h;
                if (tvalid(m)) s->memjn = m;
                if (tvalid(c)) s->core = c;
            }
#undef TS
        }
    }
    if (!VALID(s->core) && s_gpu && nv_GetThermalSettings) {
        NvThermalSettings ts; ZeroMemory(&ts, sizeof ts);
        ts.version = NV_VER(NvThermalSettings, 2);
        if (nv_GetThermalSettings(s_gpu, 15, &ts) == 0 && ts.count > 0 && tvalid((float)ts.s[0].cur)) s->core = (float)ts.s[0].cur;
    }
    if (!VALID(s->core) && s_dev && ml_GetTemperature) {
        unsigned tc = 0;
        if (ml_GetTemperature(s_dev, 0, &tc) == 0 && tvalid((float)tc)) s->core = (float)tc;
    }
    s->pio_status = s_pio_status;
    if (VALID(nv_hot)) { s->hotspot = nv_hot; s->hot_src = SRC_NVAPI; }
    else {
        float h = NA;
        // reconnect after the driver was installed from Settings, and look again once a minute in case something else installed it
        if (s_blackwell && !s_pio && (InterlockedExchange(&s_pio_retry, 0) || (s_pio_status == PIO_NO_DRIVER && now_s() - s_pio_t_try > 60.0))) pawnio_open();
        int r = pawnio_hotspot(s->hs_ch, &h);
        s->pio_status = s_pio_status;
        if (r > 0) { s->hotspot = h; s->hot_src = SRC_PAWNIO; }
        else if (VALID(s_bridge_hot)) { s->hotspot = s_bridge_hot; s->hot_src = s_bridge_hot_src; }
    }
    {   // note in the log whenever the hotspot source changes (once, not per sample)
        static int last_src = -1, last_pio = -1;
        int src = VALID(s->hotspot) ? s->hot_src : SRC_NONE;
        if (src != last_src || s->pio_status != last_pio) {
            last_src = src; last_pio = s->pio_status;
            if (src != SRC_NONE) logf_(L"hotspot: %.1f C via %ls (core %.1f C; PawnIO: %ls)", s->hotspot, src_name(src), s->core, pio_text(s->pio_status));
            else logf_(L"hotspot: not available, showing GPU core %.1f C (PawnIO: %ls)", s->core, pio_text(s->pio_status));
        }
    }

    // --- fans ---
    s->fan_rpm = s->fan_pct = NA;
    if (s_gpu && nv_FanCoolersGetStatus) {
        static NvFanStatus f;
        ZeroMemory(&f, sizeof f); f.version = NV_VER(NvFanStatus, 1);
        if (nv_FanCoolersGetStatus(s_gpu, &f) == 0 && f.count > 0) {
            uint32_t n = f.count > 32 ? 32 : f.count, rpm = 0, lvl = 0;
            for (uint32_t i = 0; i < n; i++) { if (f.c[i].rpm > rpm) rpm = f.c[i].rpm; if (f.c[i].level > lvl) lvl = f.c[i].level; }
            s->fan_rpm = (float)rpm; s->fan_pct = (float)lvl;
        }
    }
    // --- load ---
    s->util = NA;
    if (s_gpu && nv_GetDynPstates) {
        NvDynPstates p; ZeroMemory(&p, sizeof p); p.version = NV_VER(NvDynPstates, 1);
        if (nv_GetDynPstates(s_gpu, &p) == 0 && (p.u[0].present & 1)) s->util = (float)p.u[0].pct;
    }
    // --- clock ---
    s->clock_mhz = NA;
    if (s_gpu && nv_GetClocks) {
        for (int v = 3; v >= 1 && !VALID(s->clock_mhz); v--) {
            NvClocks c; ZeroMemory(&c, sizeof c); c.version = NV_VER(NvClocks, v);
            if (nv_GetClocks(s_gpu, &c) == 0 && (c.d[0].present & 1)) s->clock_mhz = c.d[0].khz / 1000.0f;
        }
    }
    // --- core voltage ---
    s->vcore_mv = NA;
    if (s_gpu && nv_VoltRails) {
        NvVoltRails v; ZeroMemory(&v, sizeof v); v.version = NV_VER(NvVoltRails, 1);
        if (nv_VoltRails(s_gpu, &v) == 0 && v.uv > 0 && v.uv < 2500000u) s->vcore_mv = v.uv / 1000.0f;
    }
    // --- VRAM ---
    s->vram_used = s->vram_total = NA;
    if (s_dev && ml_GetMemoryInfo) {
        NvmlMem m;
        if (ml_GetMemoryInfo(s_dev, &m) == 0 && m.total) {
            s->vram_used = (float)(m.used / 1048576.0 / 1024.0); s->vram_total = (float)(m.total / 1048576.0 / 1024.0);
        }
    }
}

int sensors_set_power_limit(float watts) {
    if (!s_dev || !ml_SetPowerLimit || !(watts > 0)) return 0;
    return ml_SetPowerLimit(s_dev, (unsigned)(watts * 1000.0f)) == 0;
}
