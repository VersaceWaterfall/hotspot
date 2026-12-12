// Hotspot Overlay - frame rate.
//
// Two engines feed one table of frame times:
//
//   1. Intel PresentMon (MIT licence). The official console program, PresentMon.exe, runs as a child process
//      while the overlay is open and FPS is on, and writes one CSV row per frame to a pipe. It follows every way
//      a game can present: DXGI, Direct3D 9, and Vulkan / OpenGL through the kernel's present path. Preferred.
//   2. A built-in counter on the Windows present events PresentMon itself starts from: Present::Start of
//      Microsoft-Windows-DXGI and -D3D9, plus DxgKrnl Present for programs that use neither. Used when
//      PresentMon.exe is not next to hotspot.exe, is not the pinned official file, or will not start.
//
// Either way a frame is one Present call, counted per swap chain (never per process), and a Present that only
// asks a question (DXGI_PRESENT_TEST) is not a frame. Those are PresentMon's rules.
//
//   FPS     = frames presented in the newest second of the chosen swap chain
//   1% low  = the frame rate of the 99th-percentile frame time over the last 10 seconds
//
// Both engines need administrator rights (ETW). Nothing here runs while the overlay is closed.
#include "app.h"
#include <evntrace.h>
#include <evntcons.h>
#include <bcrypt.h>
#include "presentmon_pin.h"         // written by build.ps1: size and SHA-256 of the pinned official PresentMon.exe

#define SESSION_NAME     L"HotspotOverlayFps"
#define PM_SESSION_NAME  L"HotspotPresentMon"
#define RING        4096            // frame times kept per swap chain: ten seconds at 400 fps
#define STREAMS     24
#define LIVE_MS     2500.0          // ETW hands events over about once a second; older than this is "stopped"
#define FPS_WIN_MS  1000.0f
#define LOW_WIN_MS  10000.0f

static const GUID DXGI_GUID = { 0xCA11C036, 0x0102, 0x4A2D, { 0xA6, 0xAD, 0xF0, 0x3C, 0xFE, 0xD5, 0xD3, 0xC9 } };
static const GUID D3D9_GUID = { 0x783ACA0A, 0x790E, 0x4D7F, { 0x84, 0x51, 0xAA, 0x85, 0x05, 0x11, 0xC6, 0xB9 } };
static const GUID DXGK_GUID = { 0x802EC45A, 0x1E99, 0x4B83, { 0x99, 0x20, 0x87, 0xC9, 0x82, 0x77, 0xBA, 0x9D } };

// One stream = one swap chain of one process (or, for the kernel path, one process).
typedef struct Stream {
    DWORD pid; uint64_t chain; int kernel;
    LONGLONG last_ts;               // built-in engine: time of the previous present
    LONGLONG seen;                  // when the newest frame reached us
    wchar_t app[32];
    int head, count;
    float ms[RING];
} Stream;

typedef struct { EVENT_TRACE_PROPERTIES p; WCHAR name[64]; } Props;
typedef struct { BOOLEAN FilterIn; UCHAR Reserved; USHORT Count; USHORT Events[1]; } IdFilter;
typedef struct { ULONG Version, EnableProperty, ControlFlags; GUID SourceId; PEVENT_FILTER_DESCRIPTOR Desc; ULONG DescCount; } EnableParams2;

static Stream*  s_st;               // STREAMS streams, then RING floats of scratch space; allocated while running
static float*   s_tmp;
static SRWLOCK  s_lock = SRWLOCK_INIT;
static int      s_engine;           // FPSRC_*
static double   s_qpc_ms;
static DWORD    s_sticky;           // the process being reported
static wchar_t  s_only[64], s_ignore[256];
static wchar_t  SESSION[64] = SESSION_NAME, PM_SESSION[64] = PM_SESSION_NAME;

static LONGLONG qpc(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

// ------------------------------------------------------------ the table -----
static void app_name(DWORD pid, wchar_t* out, int cch) {
    out[0] = 0;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return;
    wchar_t path[MAX_PATH]; DWORD n = MAX_PATH;
    if (QueryFullProcessImageNameW(h, 0, path, &n)) {
        const wchar_t* base = path;
        for (const wchar_t* q = path; *q; q++) if (*q == L'\\') base = q + 1;
        lstrcpynW(out, base, cch);
    }
    CloseHandle(h);
}

// Caller holds the lock exclusively.
static Stream* stream_get(DWORD pid, uint64_t chain, int kernel, LONGLONG now) {
    Stream* old = &s_st[0];
    for (int i = 0; i < STREAMS; i++) {
        Stream* st = &s_st[i];
        if (st->pid == pid && st->chain == chain && st->kernel == kernel) return st;
        if (st->seen < old->seen) old = st;
    }
    old->pid = pid; old->chain = chain; old->kernel = kernel;
    old->last_ts = 0; old->seen = now; old->head = old->count = 0; old->app[0] = 0;
    return old;
}
static void stream_push(Stream* st, float ms) {
    if (ms > 0.0f && ms < 5000.0f) {
        st->ms[st->head] = ms; st->head = (st->head + 1) % RING;
        if (st->count < RING) st->count++;
    } else st->count = 0;           // a pause, not a frame time
}

// ------------------------------------------------- engine 2: built-in ETW ---
static TRACEHANDLE s_session, s_trace = (TRACEHANDLE)-1;
static HANDLE      s_thread;

static volatile LONG s_events;
static void WINAPI on_event(PEVENT_RECORD e) {
    InterlockedIncrement(&s_events);
    USHORT id = e->EventHeader.EventDescriptor.Id;
    ULONG  g  = e->EventHeader.ProviderId.Data1;
    int kind = (g == DXGI_GUID.Data1 && id == 42) ? 1 : (g == D3D9_GUID.Data1 && id == 1) ? 2 : (g == DXGK_GUID.Data1 && id == 184) ? 3 : 0;
    if (!kind) return;
    DWORD pid = e->EventHeader.ProcessId;
    uint64_t chain = 0;
    if (kind != 3) {                // Present::Start carries: swap chain pointer, flags, (DXGI only) sync interval
        const BYTE* d = (const BYTE*)e->UserData;
        int ps = (e->EventHeader.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) ? 4 : 8;
        if (!d || e->UserDataLength < ps + 4) return;
        UINT32 flags; memcpy(&flags, d + ps, 4);
        if (kind == 1 && (flags & 1)) return;       // DXGI_PRESENT_TEST: checks for occlusion, shows nothing
        if (ps == 4) { UINT32 p; memcpy(&p, d, 4); chain = p; } else memcpy(&chain, d, 8);
        if (!chain) chain = 1;
    }
    LONGLONG ts = e->EventHeader.TimeStamp.QuadPart, now = qpc();
    AcquireSRWLockExclusive(&s_lock);
    if (s_st) {
        int skip = 0;
        // A DXGI or Direct3D 9 present also reaches the kernel. Count the kernel event only for a program that
        // shows no runtime presents of its own (Vulkan and OpenGL games presenting natively).
        if (kind == 3) for (int i = 0; i < STREAMS && !skip; i++)
            skip = s_st[i].pid == pid && !s_st[i].kernel && (now - s_st[i].seen) * s_qpc_ms < 5000.0;
        if (!skip) {
            Stream* st = stream_get(pid, chain, kind == 3, now);
            if (!st->app[0]) { app_name(pid, st->app, 32); if (!st->app[0]) lstrcpyW(st->app, L"?"); }
            if (st->last_ts) stream_push(st, (float)((ts - st->last_ts) * s_qpc_ms));
            st->last_ts = ts; st->seen = now;
        }
    }
    ReleaseSRWLockExclusive(&s_lock);
}

static DWORD WINAPI pump(LPVOID arg) { (void)arg; ProcessTrace(&s_trace, 1, NULL, NULL); return 0; }

static void init_props(Props* pr) {
    ZeroMemory(pr, sizeof *pr);
    pr->p.Wnode.BufferSize = sizeof *pr;
    pr->p.Wnode.ClientContext = 1;                      // QPC timestamps
    pr->p.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    // Independent: without it Windows drops an event from EVERY session when any one session listening to the same
    // provider cannot take it. One stuck session of another monitoring tool (left behind when that tool was closed
    // or crashed, real-time with nobody reading it) then blinds every frame counter on the PC.
    pr->p.LogFileMode = EVENT_TRACE_REAL_TIME_MODE | EVENT_TRACE_INDEPENDENT_SESSION_MODE;
    pr->p.LoggerNameOffset = offsetof(Props, name);
    pr->p.BufferSize = 64; pr->p.MinimumBuffers = 4; pr->p.MaximumBuffers = 16;
    pr->p.FlushTimer = 1;
}
static void stop_session(const wchar_t* name) {
    Props pr; init_props(&pr);
    ControlTraceW(0, name, &pr.p, EVENT_TRACE_CONTROL_STOP);
}

static int enable(const GUID* g, USHORT event_id, ULONGLONG keywords) {
    IdFilter f = { TRUE, 0, 1, { event_id } };
    EVENT_FILTER_DESCRIPTOR fd; ZeroMemory(&fd, sizeof fd);
    fd.Ptr = (ULONGLONG)(ULONG_PTR)&f; fd.Size = sizeof f; fd.Type = 0x80000200;   // EVENT_FILTER_TYPE_EVENT_ID
    EnableParams2 ep; ZeroMemory(&ep, sizeof ep);
    ep.Version = 2; ep.EnableProperty = 0x10;           // ignore keyword-0 events
    ep.Desc = &fd; ep.DescCount = 1;
    return EnableTraceEx2(s_session, g, EVENT_CONTROL_CODE_ENABLE_PROVIDER, 0,
                          keywords, keywords, 0, (PENABLE_TRACE_PARAMETERS)&ep) == ERROR_SUCCESS;
}

static int etw_start(void) {
    Props pr; init_props(&pr);
    ULONG st = StartTraceW(&s_session, SESSION, &pr.p);
    if (st == ERROR_ALREADY_EXISTS) {                   // left over from a crash
        stop_session(SESSION);
        init_props(&pr); st = StartTraceW(&s_session, SESSION, &pr.p);
    }
    if (st != ERROR_SUCCESS) { logf_(L"fps: cannot start ETW session (err %u)%ls", st, st == ERROR_ACCESS_DENIED ? L" - needs administrator" : L""); return 0; }
    int a = enable(&DXGI_GUID, 42, 0x8000000000000002ull), b = enable(&D3D9_GUID, 1, 0x8000000000000002ull);
    int k = enable(&DXGK_GUID, 184, 0x8000001ull);     // Present_Info: keywords Present | Base
    EVENT_TRACE_LOGFILEW lf; ZeroMemory(&lf, sizeof lf);
    lf.LoggerName = (LPWSTR)SESSION;
    lf.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    lf.EventRecordCallback = on_event;
    s_trace = OpenTraceW(&lf);
    if (!(a || b) || s_trace == (TRACEHANDLE)-1) {
        init_props(&pr); ControlTraceW(s_session, NULL, &pr.p, EVENT_TRACE_CONTROL_STOP);
        s_session = 0; s_trace = (TRACEHANDLE)-1; logf_(L"fps: could not attach to present events"); return 0;
    }
    if (!k) logf_(L"fps: kernel present events unavailable; Vulkan and OpenGL games presenting natively will not be counted");
    s_thread = CreateThread(NULL, 0, pump, NULL, 0, NULL);
    return 1;
}
static void etw_stop(void) {
    if (!s_session) return;
    Props pr; init_props(&pr);
    ControlTraceW(s_session, NULL, &pr.p, EVENT_TRACE_CONTROL_STOP);
    if (s_trace != (TRACEHANDLE)-1) CloseTrace(s_trace);
    if (s_thread) { WaitForSingleObject(s_thread, 2000); CloseHandle(s_thread); }
    s_thread = NULL; s_session = 0; s_trace = (TRACEHANDLE)-1;
}

// ------------------------------------------------ engine 1: PresentMon ------
typedef struct { HANDLE proc, job, pipe, reader, hold; } PmChild;
static PmChild s_pm;
static HANDLE  s_pm_cleanup;        // thread still winding down the previous child
static volatile LONG s_pm_alive, s_pm_header;
static LONGLONG s_pm_t0, s_pm_check;
static ULONG    s_pm_lost;          // the session's lost-event count at the last health check
static LONG     s_pm_rows;          // frames received by then
static int      s_pm_starved, s_pm_blocked;
static int s_col_n, s_col_app, s_col_pid, s_col_chain, s_col_ms;

static int file_is_pinned(HANDLE f) {
    static uint8_t buf[1 << 16];
    LARGE_INTEGER size; uint8_t sum[32];
    if (!GetFileSizeEx(f, &size) || size.QuadPart != (LONGLONG)PRESENTMON_SIZE) return 0;
    BCRYPT_ALG_HANDLE alg = NULL; BCRYPT_HASH_HANDLE h = NULL; int ok = 0;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0) return 0;
    if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) >= 0) {
        DWORD got = 0; ok = 1;
        SetFilePointer(f, 0, NULL, FILE_BEGIN);
        while (ok && ReadFile(f, buf, sizeof buf, &got, NULL) && got) ok = BCryptHashData(h, buf, got, 0) >= 0;
        if (ok) ok = BCryptFinishHash(h, sum, 32, 0) >= 0;
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok && memcmp(sum, k_presentmon_sha256, 32) == 0;
}
// Opens PresentMon.exe next to hotspot.exe so nobody can change it while it is in use, and says whether it is
// byte for byte the pinned official release. It runs with administrator rights, so nothing else is ever started.
static HANDLE pm_open_checked(wchar_t* path, int* same) {
    _snwprintf(path, MAX_PATH, L"%lsPresentMon.exe", g_dir); path[MAX_PATH - 1] = 0;
    *same = 0;
    HANDLE hold = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (hold != INVALID_HANDLE_VALUE) *same = file_is_pinned(hold);
    return hold;
}
int fps_presentmon_ok(void) {
    wchar_t path[MAX_PATH]; int same;
    HANDLE hold = pm_open_checked(path, &same);
    if (hold != INVALID_HANDLE_VALUE) CloseHandle(hold);
    return same;
}

static int ieq(const char* a, const char* b) {
    for (; *a && *b; a++, b++) if ((*a | 32) != (*b | 32)) return 0;
    return !*a && !*b;
}
// One line of PresentMon's CSV. The header names the columns; they are looked up by name, never by position.
static void pm_line(char* line) {
    char* f[96]; int n = 0;
    if ((unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF) line += 3;   // UTF-8 byte order mark
    f[n++] = line;
    for (char* q = line; *q && n < 96; q++) if (*q == ',') { *q = 0; f[n++] = q + 1; }
    if (ieq(f[0], "Application")) {
        s_col_app = 0; s_col_pid = s_col_chain = s_col_ms = -1; s_col_n = n;
        for (int i = 0; i < n; i++) {
            if (ieq(f[i], "ProcessID")) s_col_pid = i;
            else if (ieq(f[i], "SwapChainAddress")) s_col_chain = i;
            else if (ieq(f[i], "MsBetweenPresents")) s_col_ms = i;
        }
        if (s_col_pid > 0 && s_col_ms > 0) InterlockedExchange(&s_pm_header, 1);
        else logf_(L"fps: PresentMon's output has no ProcessID / MsBetweenPresents column");
        return;
    }
    if (!s_pm_header || n < s_col_n) return;
    InterlockedIncrement(&s_events);
    int extra = n - s_col_n;                            // commas inside the program's name
    for (int i = 1; i <= extra; i++) f[i][-1] = ',';
    #define F(i) f[(i) == 0 ? 0 : (i) + extra]
    DWORD pid = (DWORD)strtoul(F(s_col_pid), NULL, 10);
    uint64_t chain = s_col_chain > 0 ? strtoull(F(s_col_chain), NULL, 16) : 0;
    char* end = NULL; double ms = strtod(F(s_col_ms), &end);
    if (!pid || end == F(s_col_ms)) return;             // "NA": the first frame of a swap chain has no interval yet
    if (!chain) chain = 1;
    LONGLONG now = qpc();
    AcquireSRWLockExclusive(&s_lock);
    if (s_st) {
        Stream* st = stream_get(pid, chain, 0, now);
        if (!st->app[0]) {
            if (F(0)[0] && F(0)[0] != '<') MultiByteToWideChar(CP_ACP, 0, F(0), -1, st->app, 32);
            st->app[31] = 0;
            if (!st->app[0]) app_name(pid, st->app, 32);
            if (!st->app[0]) lstrcpyW(st->app, L"?");
        }
        stream_push(st, (float)ms);
        st->seen = now;
    }
    ReleaseSRWLockExclusive(&s_lock);
    #undef F
}

static DWORD WINAPI pm_reader(LPVOID arg) {
    HANDLE pipe = (HANDLE)arg;
    static char buf[1 << 15]; int have = 0;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(pipe, buf + have, (DWORD)(sizeof buf - 1 - have), &got, NULL) || !got) break;
        int end = have;
        for (DWORD i = 0; i < got; i++) if (buf[have + i]) buf[end++] = buf[have + i];   // tolerate UTF-16 output
        have = end;
        int start = 0;
        for (int i = 0; i < have; i++) if (buf[i] == '\n') {
            buf[i] = 0;
            if (i > start && buf[i - 1] == '\r') buf[i - 1] = 0;
            if (i > start) pm_line(buf + start);
            start = i + 1;
        }
        if (start) { memmove(buf, buf + start, have - start); have -= start; }
        else if (have >= (int)sizeof buf - 1) have = 0;                                  // not a CSV line: drop it
    }
    InterlockedExchange(&s_pm_alive, 0);
    return 0;
}

static int pm_start(void) {
    wchar_t path[MAX_PATH], cmd[MAX_PATH + 240]; int same = 0;
    HANDLE hold = pm_open_checked(path, &same);
    if (hold == INVALID_HANDLE_VALUE) return 0;         // not shipped beside this exe: use the built-in counter
    if (!same) {
        logf_(L"fps: PresentMon.exe next to hotspot.exe is not the pinned official file; it will not be run");
        CloseHandle(hold); return 0;
    }
    // Default tracking (frames followed to the display) is what lets PresentMon see Vulkan and OpenGL presents.
    // GPU-work and input tracking are not needed for a frame rate.
    _snwprintf(cmd, MAX_PATH + 240, L"\"%ls\" --output_stdout --no_console_stats --stop_existing_session --session_name %ls --no_track_gpu --no_track_input",
               path, PM_SESSION);
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 1 << 16)) { CloseHandle(hold); return 0; }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    STARTUPINFOEXW si; ZeroMemory(&si, sizeof si);
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul; si.StartupInfo.hStdOutput = wr; si.StartupInfo.hStdError = nul;
    HANDLE inherit[2] = { wr, nul };                    // the child gets these two handles and no others
    SIZE_T asz = 0; InitializeProcThreadAttributeList(NULL, 1, 0, &asz);
    si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)HeapAlloc(GetProcessHeap(), 0, asz);
    int ok = si.lpAttributeList && nul != INVALID_HANDLE_VALUE && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &asz)
             && UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit, NULL, NULL);
    PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof pi);
    HANDLE job = NULL;
    if (ok) ok = CreateProcessW(path, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                                NULL, g_data, &si.StartupInfo, &pi);
    if (!ok) logf_(L"fps: could not start PresentMon (error %lu)", GetLastError());
    if (ok) {                                           // the job ends PresentMon if Hotspot ever dies without stopping it
        job = CreateJobObjectW(NULL, NULL);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li; ZeroMemory(&li, sizeof li);
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (job) { SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li); AssignProcessToJobObject(job, pi.hProcess); }
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
    }
    if (si.lpAttributeList) { DeleteProcThreadAttributeList(si.lpAttributeList); HeapFree(GetProcessHeap(), 0, si.lpAttributeList); }
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) { CloseHandle(rd); CloseHandle(hold); return 0; }
    s_col_n = 0; s_pm_header = 0; s_pm_alive = 1; s_pm_t0 = s_pm_check = qpc();
    s_pm_lost = 0; s_pm_rows = 0; s_pm_starved = 0; s_events = 0;
    s_pm.proc = pi.hProcess; s_pm.job = job; s_pm.pipe = rd; s_pm.hold = hold;
    s_pm.reader = CreateThread(NULL, 0, pm_reader, rd, 0, NULL);
    return 1;
}

// Winds a child down off the guard thread: stopping its ETW session makes PresentMon exit by itself.
static DWORD WINAPI pm_cleanup(LPVOID arg) {
    PmChild* c = (PmChild*)arg;
    stop_session(PM_SESSION);
    if (c->proc && WaitForSingleObject(c->proc, 2000) != WAIT_OBJECT_0) { if (c->job) TerminateJobObject(c->job, 1); else TerminateProcess(c->proc, 1); }
    if (c->proc) { WaitForSingleObject(c->proc, 1000); CloseHandle(c->proc); }
    if (c->job) CloseHandle(c->job);
    if (c->reader) { WaitForSingleObject(c->reader, 2000); CloseHandle(c->reader); }
    if (c->pipe) CloseHandle(c->pipe);
    if (c->hold) CloseHandle(c->hold);
    HeapFree(GetProcessHeap(), 0, c);
    return 0;
}
static void pm_stop(void) {
    if (!s_pm.proc) return;
    PmChild* c = (PmChild*)HeapAlloc(GetProcessHeap(), 0, sizeof *c);
    if (!c) return;
    *c = s_pm; ZeroMemory(&s_pm, sizeof s_pm);
    if (s_pm_cleanup) { WaitForSingleObject(s_pm_cleanup, 4000); CloseHandle(s_pm_cleanup); }
    s_pm_cleanup = CreateThread(NULL, 0, pm_cleanup, c, 0, NULL);
    if (!s_pm_cleanup) pm_cleanup(c);
}

// ---------------------------------------------------------------- watcher ---
// A real-time ETW session outlives the program that started it. If Hotspot were ended from Task Manager, or
// crashed, its session would stay behind with nobody reading it, fill up, and from then on Windows would discard
// the present events for every ordinary frame counter on the PC (PresentMon, HWiNFO, CapFrameX ...) until the next
// restart. So while a session is open a second copy of hotspot.exe sleeps on this process, and stops the sessions
// if this process goes away without doing so itself. It uses no CPU and ends with the session.
static HANDLE s_watch;
static void watch_start(void) {
    wchar_t exe[MAX_PATH], cmd[MAX_PATH + 200];
    if (s_watch || !GetModuleFileNameW(NULL, exe, MAX_PATH)) return;
    _snwprintf(cmd, MAX_PATH + 200, L"\"%ls\" --fps-watch %lu %ls %ls", exe, GetCurrentProcessId(), SESSION, PM_SESSION); cmd[MAX_PATH + 199] = 0;
    STARTUPINFOW si; ZeroMemory(&si, sizeof si); si.cb = sizeof si;
    PROCESS_INFORMATION pi;
    if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) { CloseHandle(pi.hThread); s_watch = pi.hProcess; }
    else logf_(L"fps: could not start the session watcher (error %lu)", GetLastError());
}
static void watch_stop(void) {
    if (!s_watch) return;
    TerminateProcess(s_watch, 0); CloseHandle(s_watch); s_watch = NULL;
}
// hotspot.exe --fps-watch <pid> <session> <session>: the watcher itself. It only ever stops the two sessions it
// is given, and only if their names are Hotspot's own.
int fps_watch(DWORD pid, const wchar_t* a, const wchar_t* b) {
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return 1;
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);      // it only sleeps: give the memory back
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
    if (a && wcsncmp(a, SESSION_NAME, lstrlenW(SESSION_NAME)) == 0) stop_session(a);
    if (b && wcsncmp(b, PM_SESSION_NAME, lstrlenW(PM_SESSION_NAME)) == 0) stop_session(b);
    return 0;
}

// ------------------------------------------------------------------ API -----
static float stream_fps(const Stream* st);
// Returns the FPSRC_* now running, 0 if neither engine could start, -1 if the last one is still winding down.
int fps_start(int engine, const wchar_t* only, const wchar_t* ignore) {
    if (s_engine) return s_engine;
    if (s_pm_cleanup) {
        if (WaitForSingleObject(s_pm_cleanup, 0) != WAIT_OBJECT_0) return -1;
        CloseHandle(s_pm_cleanup); s_pm_cleanup = NULL;
    }
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    s_qpc_ms = 1000.0 / (double)f.QuadPart;
    lstrcpynW(s_only, only ? only : L"", 64);
    lstrcpynW(s_ignore, ignore ? ignore : L"", 256);
    void* mem = VirtualAlloc(NULL, sizeof(Stream) * STREAMS + sizeof(float) * RING, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) return 0;
    AcquireSRWLockExclusive(&s_lock);
    s_st = (Stream*)mem; s_tmp = (float*)(s_st + STREAMS);
    ReleaseSRWLockExclusive(&s_lock);
    s_sticky = 0; s_pm_blocked = 0; s_events = 0;
    if (engine != FPS_BUILTIN && pm_start()) s_engine = FPSRC_PRESENTMON;
    else if (engine != FPS_PRESENTMON && etw_start()) s_engine = FPSRC_BUILTIN;
    if (!s_engine) {
        AcquireSRWLockExclusive(&s_lock); s_st = NULL; s_tmp = NULL; ReleaseSRWLockExclusive(&s_lock);
        VirtualFree(mem, 0, MEM_RELEASE);
        return 0;
    }
    watch_start();
    logf_(L"fps: counting frames with %ls", s_engine == FPSRC_PRESENTMON ? L"Intel PresentMon" : L"the built-in counter");
    return s_engine;
}

void fps_stop(void) {
    if (!s_engine) return;
    if (s_engine == FPSRC_PRESENTMON) pm_stop(); else etw_stop();
    s_engine = 0;
    watch_stop();
    AcquireSRWLockExclusive(&s_lock);
    void* mem = s_st; s_st = NULL; s_tmp = NULL;
    ReleaseSRWLockExclusive(&s_lock);
    if (mem) VirtualFree(mem, 0, MEM_RELEASE);
}

// For process exit: stop, and wait until PresentMon and its ETW session are really gone.
void fps_shutdown(void) {
    fps_stop();
    if (s_pm_cleanup) { WaitForSingleObject(s_pm_cleanup, 6000); CloseHandle(s_pm_cleanup); s_pm_cleanup = NULL; }
}

// Once at start-up, with administrator rights: a session left behind by a crash keeps buffering events.
void fps_cleanup_stale(void) { stop_session(SESSION_NAME); stop_session(PM_SESSION_NAME); }
// For --fps-log: sessions of its own, so a measurement never takes the running overlay's sessions away.
void fps_private_sessions(void) {
    _snwprintf(SESSION, 64, L"%ls-%lu", SESSION_NAME, GetCurrentProcessId());
    _snwprintf(PM_SESSION, 64, L"%ls-%lu", PM_SESSION_NAME, GetCurrentProcessId());
}

int fps_engine(void) { return s_engine; }
// 1 when PresentMon had to be dropped because another program's tracing session is swallowing the present events.
int fps_presentmon_blocked(void) { return s_pm_blocked; }

// For --fps-log: everything the counter currently knows, one line per swap chain, plus the health of the ETW session.
void fps_debug(FILE* f) {
    LONGLONG now = qpc();
    fwprintf(f, L"# engine=%d callbacks=%ld", s_engine, s_events);
    if (s_engine == FPSRC_BUILTIN || s_engine == FPSRC_PRESENTMON) {
        Props pr; init_props(&pr);
        ULONG st = ControlTraceW(0, s_engine == FPSRC_BUILTIN ? SESSION : PM_SESSION, &pr.p, EVENT_TRACE_CONTROL_QUERY);
        if (st == ERROR_SUCCESS) fwprintf(f, L" session: buffers=%lu written=%lu events_lost=%lu rt_buffers_lost=%lu log_buffers_lost=%lu free=%lu",
                                          pr.p.NumberOfBuffers, pr.p.BuffersWritten, pr.p.EventsLost, pr.p.RealTimeBuffersLost, pr.p.LogBuffersLost, pr.p.FreeBuffers);
        else fwprintf(f, L" session query failed (%lu)", st);
    }
    if (s_engine == FPSRC_PRESENTMON) fwprintf(f, L" presentmon: alive=%ld header=%ld", s_pm_alive, s_pm_header);
    fwprintf(f, L"\n");
    AcquireSRWLockShared(&s_lock);
    for (int i = 0; s_st && i < STREAMS; i++) {
        const Stream* st = &s_st[i];
        if (!st->pid) continue;
        fwprintf(f, L"#   pid=%lu app=%ls chain=0x%llX kernel=%d frames=%d fps=%.2f age_ms=%.0f\n", st->pid, st->app, (unsigned long long)st->chain,
                 st->kernel, st->count, stream_fps(st), (now - st->seen) * s_qpc_ms);
    }
    ReleaseSRWLockShared(&s_lock);
}

// Programs that present all the time and are never the game. FpsIgnore in the ini adds to this, FpsApp overrides it.
static const wchar_t* const NOT_GAMES[] = {
    L"dwm.exe", L"explorer.exe", L"hotspot.exe", L"presentmon.exe", L"searchhost.exe", L"startmenuexperiencehost.exe",
    L"shellexperiencehost.exe", L"textinputhost.exe", L"applicationframehost.exe", L"lockapp.exe", L"systemsettings.exe",
    L"widgets.exe", L"widgetboard.exe", L"gamebar.exe", L"gamebarftserver.exe", L"taskmgr.exe", L"snippingtool.exe",
    L"nvidia overlay.exe", L"nvidia app.exe", L"nvidia share.exe", L"nvcontainer.exe",
    L"steam.exe", L"steamwebhelper.exe", L"epicgameslauncher.exe", L"epicwebhelper.exe", L"battle.net.exe", L"eadesktop.exe",
    L"galaxyclient.exe", L"upc.exe", L"ubisoftconnect.exe", L"riotclientux.exe", L"xboxpcapp.exe",
    L"discord.exe", L"slack.exe", L"ms-teams.exe", L"teams.exe", L"spotify.exe", L"claude.exe",
    L"chrome.exe", L"msedge.exe", L"firefox.exe", L"brave.exe", L"opera.exe", L"vivaldi.exe", L"msedgewebview2.exe",
    L"obs64.exe", L"wallpaper32.exe", L"wallpaper64.exe", L"webwallpaper32.exe", L"lively.exe", L"rainmeter.exe",
    L"rtss.exe", L"msiafterburner.exe", L"hwinfo64.exe", L"capframex.exe", L"code.exe", L"devenv.exe",
};
static int in_list(const wchar_t* name, const wchar_t* list) {      // comma or semicolon separated, case-blind
    int n = lstrlenW(name);
    for (const wchar_t* q = list; *q; ) {
        while (*q == L',' || *q == L';' || *q == L' ') q++;
        const wchar_t* e = q;
        while (*e && *e != L',' && *e != L';') e++;
        const wchar_t* t = e;
        while (t > q && t[-1] == L' ') t--;
        if (t - q == n && CompareStringOrdinal(q, n, name, n, TRUE) == CSTR_EQUAL) return 1;
        q = e;
    }
    return 0;
}
static int ignored(const wchar_t* name) {
    for (int i = 0; i < (int)(sizeof NOT_GAMES / sizeof NOT_GAMES[0]); i++) if (lstrcmpiW(name, NOT_GAMES[i]) == 0) return 1;
    return in_list(name, s_ignore);
}

typedef struct { DWORD pid; int idx, full, score; float fps; wchar_t app[32]; } Cand;
typedef struct { Cand* c; int n; } FullCtx;
// Marks every candidate that owns a window covering a whole monitor: a game, fullscreen or borderless.
static BOOL CALLBACK full_cb(HWND w, LPARAM lp) {
    FullCtx* x = (FullCtx*)lp; DWORD pid = 0;
    if (!IsWindowVisible(w) || IsIconic(w)) return TRUE;
    GetWindowThreadProcessId(w, &pid);
    for (int i = 0; i < x->n; i++) if (x->c[i].pid == pid && !x->c[i].full) {
        RECT r; MONITORINFO mi; mi.cbSize = sizeof mi;
        if (GetWindowRect(w, &r) && GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi)
            && r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom)
            x->c[i].full = 1;
    }
    return TRUE;
}

// Frames in the newest second of a stream. Caller holds the lock.
static float stream_fps(const Stream* st) {
    float sum = 0; int k = 0;
    for (; k < st->count && sum < FPS_WIN_MS; k++) sum += st->ms[(st->head - 1 - k + RING * 2) % RING];
    return sum > 0 ? k * 1000.0f / sum : 0;
}

// k-th smallest of a[0..n) (Hoare's selection; reorders a)
static float nth(float* a, int n, int k) {
    int lo = 0, hi = n - 1;
    while (lo < hi) {
        float p = a[(lo + hi) / 2]; int i = lo, j = hi;
        while (i <= j) {
            while (a[i] < p) i++;
            while (a[j] > p) j--;
            if (i <= j) { float t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; }
        }
        if (k <= j) hi = j; else if (k >= i) lo = i; else break;
    }
    return a[k];
}

// Which program is "the game": the one in front, the one that fills a monitor, the one already being shown.
int fps_query(FpsInfo* out) {
    ZeroMemory(out, sizeof *out);
    out->engine = s_engine;
    if (!s_engine) return 0;
    LONGLONG now = qpc();
    if (s_engine == FPSRC_PRESENTMON) {
        const wchar_t* why = NULL;
        double up = (now - s_pm_t0) * s_qpc_ms;
        if (!s_pm_alive) why = L"stopped";
        else if (up > 3000.0 && (now - s_pm_check) * s_qpc_ms >= 2000.0) {
            // Health check, every two seconds. PresentMon's session is an ordinary one: when any other session on
            // the same providers cannot take an event (typically a monitoring tool's session left running with
            // nobody reading it), Windows discards that event for PresentMon too, and counts it as lost. No frames
            // arriving while the lost count climbs means PresentMon is blind; the built-in counter's session is
            // an independent one and is not affected.
            Props pr; init_props(&pr);
            ULONG st = ControlTraceW(0, PM_SESSION, &pr.p, EVENT_TRACE_CONTROL_QUERY);
            LONG rows = s_events;
            s_pm_check = now;
            if (st != ERROR_SUCCESS) { if (up > 10000.0) why = L"never opened its tracing session"; }
            else {
                s_pm_starved = (rows == s_pm_rows && pr.p.EventsLost >= s_pm_lost + 100) ? s_pm_starved + 1 : 0;
                s_pm_lost = pr.p.EventsLost; s_pm_rows = rows;
                if (s_pm_starved >= 2) { why = L"is being starved of present events by another program's stuck tracing session"; s_pm_blocked = 1; }
            }
        }
        if (why) {
            logf_(L"fps: PresentMon %ls; switching to the built-in counter", why);
            pm_stop();
            s_engine = etw_start() ? FPSRC_BUILTIN : 0;
            if (!s_engine) watch_stop();
            out->engine = s_engine;
            return 0;
        }
    }
    Cand cand[STREAMS]; int nc = 0;
    AcquireSRWLockShared(&s_lock);
    for (int i = 0; s_st && i < STREAMS; i++) {
        const Stream* st = &s_st[i];
        if (!st->pid || st->count < 3 || (now - st->seen) * s_qpc_ms > LIVE_MS) continue;
        if (st->kernel) {           // superseded as soon as the program shows DXGI / Direct3D 9 presents
            int runtime = 0;
            for (int j = 0; j < STREAMS && !runtime; j++)
                runtime = s_st[j].pid == st->pid && !s_st[j].kernel && (now - s_st[j].seen) * s_qpc_ms <= LIVE_MS;
            if (runtime) continue;
        }
        if (st->kernel && st->app[0] == L'?') continue;   // a system process that cannot even be named: never the game
        float fps = stream_fps(st);
        if (fps < 1.0f) continue;
        int k = 0;
        while (k < nc && cand[k].pid != st->pid) k++;
        if (k == nc) { cand[k].pid = st->pid; cand[k].fps = 0; cand[k].full = cand[k].score = 0; nc++; }
        if (fps > cand[k].fps) { cand[k].fps = fps; cand[k].idx = i; lstrcpynW(cand[k].app, st->app, 32); }   // its busiest swap chain
    }
    ReleaseSRWLockShared(&s_lock);

    int keep = 0;
    for (int i = 0; i < nc; i++) {
        int want = s_only[0] ? in_list(cand[i].app, s_only) : !ignored(cand[i].app);
        if (want && cand[i].pid != GetCurrentProcessId()) cand[keep++] = cand[i];
    }
    nc = keep;
    if (!nc) { s_sticky = 0; return 0; }
    int pick = 0;
    if (nc > 1) {
        DWORD fg = 0; HWND w = GetForegroundWindow();
        if (w) GetWindowThreadProcessId(w, &fg);
        FullCtx fx = { cand, nc };
        EnumWindows(full_cb, (LPARAM)&fx);
        for (int i = 0; i < nc; i++) {
            cand[i].score = (cand[i].pid == fg ? 3 : 0) + (cand[i].full ? 2 : 0) + (cand[i].pid == s_sticky ? 2 : 0);
            if (cand[i].score > cand[pick].score || (cand[i].score == cand[pick].score && cand[i].fps > cand[pick].fps)) pick = i;
        }
    }
    if (cand[pick].pid != s_sticky) {
        s_sticky = cand[pick].pid;
        logf_(L"fps: measuring %ls (pid %lu)", cand[pick].app, cand[pick].pid);
    }

    int n = 0, k = 0; float sum = 0, sec = 0;
    AcquireSRWLockShared(&s_lock);
    if (s_st && s_st[cand[pick].idx].pid == cand[pick].pid) {
        const Stream* st = &s_st[cand[pick].idx];
        for (; n < st->count && sum < LOW_WIN_MS; n++) {
            float ms = st->ms[(st->head - 1 - n + RING * 2) % RING];
            s_tmp[n] = ms; sum += ms;
            if (sec < FPS_WIN_MS) { sec += ms; k++; }
        }
    }
    ReleaseSRWLockShared(&s_lock);
    if (k < 1 || sec <= 0) return 0;
    out->fps = k * 1000.0f / sec;
    out->frame_ms = sec / k;
    int idx = (n * 99 + 99) / 100 - 1;                   // 99 % of the frames were at least this fast
    if (idx < 0) idx = 0;
    if (idx > n - 1) idx = n - 1;
    float slow = nth(s_tmp, n, idx);
    out->low = slow > 0 ? 1000.0f / slow : 0;
    out->pid = cand[pick].pid;
    lstrcpynW(out->app, cand[pick].app, 32);
    return 1;
}
