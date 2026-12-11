// Hotspot Overlay - kill switch actions: find what is loading the GPU, end it,
// and as a last resort put the machine to sleep.
#include "app.h"
#include <stdio.h>

// ---- PDH (loaded on demand; per-process GPU load as Task Manager shows it) ----
typedef struct { DWORD CStatus; union { LONG l; double d; LONGLONG ll; const void* p; } v; } PdhValue;
typedef struct { LPWSTR szName; PdhValue FmtValue; } PdhItem;
#define PDH_FMT_DOUBLE 0x00000200
#define PDH_MORE_DATA  ((LONG)0x800007D2)

static LONG (WINAPI *pdhOpenQuery)(LPCWSTR, DWORD_PTR, HANDLE*);
static LONG (WINAPI *pdhAddEnglishCounter)(HANDLE, LPCWSTR, DWORD_PTR, HANDLE*);
static LONG (WINAPI *pdhCollect)(HANDLE);
static LONG (WINAPI *pdhGetArray)(HANDLE, DWORD, LPDWORD, LPDWORD, PdhItem*);
static LONG (WINAPI *pdhClose)(HANDLE);

static int pdh_load(void) {
    static int state;                       // 0 untried, 1 ok, -1 failed
    if (state) return state > 0;
    HMODULE m = LoadLibraryExW(L"pdh.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (m) {
        pdhOpenQuery         = (void*)GetProcAddress(m, "PdhOpenQueryW");
        pdhAddEnglishCounter = (void*)GetProcAddress(m, "PdhAddEnglishCounterW");
        pdhCollect           = (void*)GetProcAddress(m, "PdhCollectQueryData");
        pdhGetArray          = (void*)GetProcAddress(m, "PdhGetFormattedCounterArrayW");
        pdhClose             = (void*)GetProcAddress(m, "PdhCloseQuery");
    }
    state = (pdhOpenQuery && pdhAddEnglishCounter && pdhCollect && pdhGetArray && pdhClose) ? 1 : -1;
    return state > 0;
}

typedef struct { DWORD pid; float util; } PidLoad;

// Sum "GPU Engine" utilisation per process over ~350 ms. Returns entries found;
// *ok says whether Windows' per-process GPU counters could be read at all.
static int gpu_load_by_process(PidLoad* out, int max, int* ok) {
    int n = 0;
    *ok = 0;
    if (!pdh_load()) return 0;
    HANDLE q = NULL, ctr = NULL;
    if (pdhOpenQuery(NULL, 0, &q) != 0) return 0;
    if (pdhAddEnglishCounter(q, L"\\GPU Engine(*)\\Utilization Percentage", 0, &ctr) == 0 && pdhCollect(q) == 0) {
        Sleep(350);
        if (pdhCollect(q) == 0) {
            DWORD size = 0, count = 0;
            if (pdhGetArray(ctr, PDH_FMT_DOUBLE, &size, &count, NULL) == PDH_MORE_DATA && size) {
                PdhItem* items = (PdhItem*)HeapAlloc(GetProcessHeap(), 0, size);
                if (items && pdhGetArray(ctr, PDH_FMT_DOUBLE, &size, &count, items) == 0) {
                    *ok = count > 0;
                    for (DWORD i = 0; i < count; i++) {
                        const wchar_t* nm = items[i].szName;           // "pid_1234_luid_..._engtype_3D"
                        if (!nm || nm[0] != L'p' || nm[1] != L'i' || nm[2] != L'd' || nm[3] != L'_') continue;
                        DWORD pid = 0;
                        for (const wchar_t* p = nm + 4; *p >= L'0' && *p <= L'9'; p++) pid = pid * 10 + (DWORD)(*p - L'0');
                        double v = items[i].FmtValue.v.d;
                        if (!pid || !(v > 0.0)) continue;
                        int k;
                        for (k = 0; k < n; k++) if (out[k].pid == pid) break;
                        if (k == n) { if (n >= max) continue; out[n].pid = pid; out[n].util = 0; n++; }
                        out[k].util += (float)v;
                    }
                }
                if (items) HeapFree(GetProcessHeap(), 0, items);
            }
        }
    }
    pdhClose(q);
    for (int i = 1; i < n; i++) {           // sort, heaviest first
        PidLoad x = out[i]; int j = i - 1;
        while (j >= 0 && out[j].util < x.util) { out[j + 1] = out[j]; j--; }
        out[j + 1] = x;
    }
    return n;
}

int act_counters_ok(void) {
    PidLoad tmp[8]; int ok = 0;
    gpu_load_by_process(tmp, 8, &ok);
    return ok;
}

static void process_name(DWORD pid, wchar_t* name, int cch) {
    name[0] = 0;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return;
    wchar_t path[MAX_PATH]; DWORD n = MAX_PATH;
    if (QueryFullProcessImageNameW(h, 0, path, &n)) {
        const wchar_t* base = path;
        for (const wchar_t* p = path; *p; p++) if (*p == L'\\') base = p + 1;
        lstrcpynW(name, base, cch);
    }
    CloseHandle(h);
}

// Processes the kill switch must never touch: the desktop itself, the driver's
// helpers and this overlay. Killing these would not unload the GPU anyway.
static const wchar_t* s_only;                // test hook: when set, every other process is off limits
void act_test_only(const wchar_t* name) { s_only = name; }

static int is_protected(DWORD pid, const wchar_t* name, const wchar_t* extra) {
    static const wchar_t* keep[] = {
        L"dwm.exe", L"csrss.exe", L"explorer.exe", L"winlogon.exe", L"wininit.exe", L"services.exe", L"lsass.exe",
        L"smss.exe", L"svchost.exe", L"sihost.exe", L"fontdrvhost.exe", L"audiodg.exe", L"LockApp.exe", L"LogonUI.exe",
        L"ShellExperienceHost.exe", L"StartMenuExperienceHost.exe", L"SearchHost.exe", L"TextInputHost.exe",
        L"ApplicationFrameHost.exe", L"SystemSettings.exe", L"taskmgr.exe", L"MsMpEng.exe", L"System", L"Registry",
        L"nvcontainer.exe", L"NVDisplay.Container.exe", L"NVIDIA Overlay.exe", L"NVIDIA app.exe", L"nvsphelper64.exe",
        L"HWiNFO64.EXE", L"GPU-Z.exe", L"FanControl.exe", L"hotspot.exe" };
    if (pid <= 4 || pid == GetCurrentProcessId()) return 1;
    if (!name[0]) return 1;                 // cannot even be queried: a protected system process
    if (s_only && lstrcmpiW(name, s_only) != 0) return 1;
    for (int i = 0; i < (int)(sizeof keep / sizeof keep[0]); i++) if (lstrcmpiW(name, keep[i]) == 0) return 1;
    if (extra && extra[0]) {                // user list: "a.exe;b.exe"
        wchar_t item[64]; int k = 0;
        for (const wchar_t* p = extra;; p++) {
            if (*p == L';' || *p == L',' || *p == 0) {
                item[k] = 0;
                while (k > 0 && item[k - 1] == L' ') item[--k] = 0;
                if (k && lstrcmpiW(name, item) == 0) return 1;
                k = 0;
                if (!*p) break;
            } else if (k < 63 && !(k == 0 && *p == L' ')) item[k++] = *p;
        }
    }
    return 0;
}

void act_kill_gpu_load(float min_util, int dry_run, const wchar_t* extra_exclude, KillReport* rep) {
    PidLoad load[96];
    int counters_ok = 0;
    int n = gpu_load_by_process(load, 96, &counters_ok);
    rep->n = 0;
    for (int i = 0; i < n && rep->n < 12; i++) {
        if (load[i].util < min_util) break;
        wchar_t name[64]; process_name(load[i].pid, name, 64);
        if (is_protected(load[i].pid, name, extra_exclude)) continue;
        int k = rep->n++;
        rep->pid[k] = load[i].pid; rep->util[k] = load[i].util; rep->killed[k] = 0; lstrcpynW(rep->name[k], name, 64);
    }
    if (rep->n == 0 && !counters_ok) {
        // Windows' per-process GPU counters could not be read: fall back to whatever
        // owns the foreground window, which is normally the game. (When the counters
        // work and nothing is over the threshold, there is nothing to close.)
        HWND fg = GetForegroundWindow(); DWORD pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &pid);
        wchar_t name[64] = L"";
        if (pid) process_name(pid, name, 64);
        if (pid && !is_protected(pid, name, extra_exclude)) {
            rep->n = 1; rep->pid[0] = pid; rep->util[0] = -1; rep->killed[0] = 0; lstrcpynW(rep->name[0], name, 64);
        }
    }
    for (int k = 0; k < rep->n; k++) {
        wchar_t why[48];
        if (rep->util[k] < 0) lstrcpyW(why, L"foreground window, GPU counters unavailable");
        else _snwprintf(why, 48, L"GPU %.0f%%", rep->util[k]);
        if (dry_run) { logf_(L"kill switch (dry run): would close %ls pid %u, %ls", rep->name[k], rep->pid[k], why); continue; }
        HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, rep->pid[k]);
        DWORD err = 0;
        if (h) { rep->killed[k] = TerminateProcess(h, 0xDEAD12) != 0; if (!rep->killed[k]) err = GetLastError(); CloseHandle(h); }
        else err = GetLastError();
        logf_(L"kill switch: %ls %ls pid %u, %ls (err %u)", rep->killed[k] ? L"closed" : L"FAILED to close",
              rep->name[k], rep->pid[k], why, err);
    }
    if (rep->n == 0) logf_(L"kill switch%ls: no process is loading the GPU above %.0f%%, nothing to close", dry_run ? L" (dry run)" : L"", min_util);
}

static int enable_privilege(const wchar_t* name) {
    HANDLE tok; int ok = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) return 0;
    TOKEN_PRIVILEGES tp; tp.PrivilegeCount = 1; tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(NULL, name, &tp.Privileges[0].Luid))
        ok = AdjustTokenPrivileges(tok, FALSE, &tp, 0, NULL, NULL) && GetLastError() == ERROR_SUCCESS;
    CloseHandle(tok);
    return ok;
}

void act_enable_privileges(void) {
    enable_privilege(L"SeDebugPrivilege");      // only granted when elevated: lets us end elevated games
    enable_privilege(L"SeShutdownPrivilege");
}

// Last resort when the load would not come off: remove power from the GPU.
int act_final(int action, int dry_run) {
    if (action != ACT_KILL_SLEEP && action != ACT_KILL_SHUTDOWN) return 0;
    if (dry_run) { logf_(L"kill switch (dry run): would %ls the PC", action == ACT_KILL_SLEEP ? L"sleep" : L"shut down"); return 1; }
    enable_privilege(L"SeShutdownPrivilege");
    if (action == ACT_KILL_SLEEP) {
        HMODULE m = LoadLibraryExW(L"powrprof.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        BOOLEAN (WINAPI *suspend)(BOOLEAN, BOOLEAN, BOOLEAN) = m ? (void*)GetProcAddress(m, "SetSuspendState") : NULL;
        logf_(L"kill switch: power still high, putting the PC to sleep");
        if (suspend && suspend(FALSE, FALSE, FALSE)) return 1;
        logf_(L"kill switch: sleep failed (err %u)", GetLastError());
        return 0;
    }
    logf_(L"kill switch: power still high, shutting the PC down");
    return InitiateSystemShutdownExW(NULL, L"Hotspot Overlay: 12V connector unsafe and GPU load could not be stopped.",
                                     10, TRUE, FALSE, 0x00060000 /* hardware: power supply */) != 0;
}
