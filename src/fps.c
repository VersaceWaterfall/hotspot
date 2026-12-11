// Hotspot Overlay - frame rate from ETW present events.
// Same event source Intel PresentMon (MIT) starts from: Present::Start of the
// Microsoft-Windows-DXGI and Microsoft-Windows-D3D9 providers. Needs admin.
#include "app.h"
#include <evntrace.h>
#include <evntcons.h>

#define SESSION L"HotspotOverlayFps"
#define RING 256
#define PIDS 32

static const GUID DXGI_GUID = { 0xCA11C036, 0x0102, 0x4A2D, { 0xA6, 0xAD, 0xF0, 0x3C, 0xFE, 0xD5, 0xD3, 0xC9 } };
static const GUID D3D9_GUID = { 0x783ACA0A, 0x790E, 0x4D7F, { 0x84, 0x51, 0xAA, 0x85, 0x05, 0x11, 0xC6, 0xB9 } };

typedef struct { DWORD pid; LONGLONG last; float ms[RING]; int head, count; } PidStat;
typedef struct { EVENT_TRACE_PROPERTIES p; WCHAR name[64]; } Props;
typedef struct { BOOLEAN FilterIn; UCHAR Reserved; USHORT Count; USHORT Events[1]; } IdFilter;
typedef struct { ULONG Version, EnableProperty, ControlFlags; GUID SourceId; PEVENT_FILTER_DESCRIPTOR Desc; ULONG DescCount; } EnableParams2;

static PidStat     s_pid[PIDS];
static SRWLOCK     s_lock = SRWLOCK_INIT;
static TRACEHANDLE s_session, s_trace = (TRACEHANDLE)-1;
static HANDLE      s_thread;
static double      s_qpc_ms;
static int         s_running;

static void WINAPI on_event(PEVENT_RECORD e) {
    USHORT id = e->EventHeader.EventDescriptor.Id;
    ULONG  g  = e->EventHeader.ProviderId.Data1;
    if (!((g == DXGI_GUID.Data1 && id == 42) || (g == D3D9_GUID.Data1 && id == 1))) return;
    DWORD pid = e->EventHeader.ProcessId;
    LONGLONG ts = e->EventHeader.TimeStamp.QuadPart;
    AcquireSRWLockExclusive(&s_lock);
    PidStat* st = NULL; PidStat* oldest = &s_pid[0];
    for (int i = 0; i < PIDS; i++) {
        if (s_pid[i].pid == pid) { st = &s_pid[i]; break; }
        if (s_pid[i].last < oldest->last) oldest = &s_pid[i];
    }
    if (!st) { st = oldest; st->pid = pid; st->last = 0; st->head = st->count = 0; }
    if (st->last) {
        float ms = (float)((ts - st->last) * s_qpc_ms);
        if (ms > 0.0f && ms < 2000.0f) {
            st->ms[st->head] = ms; st->head = (st->head + 1) % RING;
            if (st->count < RING) st->count++;
        } else st->count = 0;
    }
    st->last = ts;
    ReleaseSRWLockExclusive(&s_lock);
}

static DWORD WINAPI pump(LPVOID arg) { (void)arg; ProcessTrace(&s_trace, 1, NULL, NULL); return 0; }

static void init_props(Props* pr) {
    ZeroMemory(pr, sizeof *pr);
    pr->p.Wnode.BufferSize = sizeof *pr;
    pr->p.Wnode.ClientContext = 1;                      // QPC timestamps
    pr->p.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    pr->p.LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    pr->p.LoggerNameOffset = offsetof(Props, name);
    pr->p.BufferSize = 64; pr->p.MinimumBuffers = 4; pr->p.MaximumBuffers = 16;
    pr->p.FlushTimer = 1;
}

static int enable(const GUID* g, USHORT event_id) {
    IdFilter f = { TRUE, 0, 1, { event_id } };
    EVENT_FILTER_DESCRIPTOR fd; ZeroMemory(&fd, sizeof fd);
    fd.Ptr = (ULONGLONG)(ULONG_PTR)&f; fd.Size = sizeof f; fd.Type = 0x80000200;   // EVENT_FILTER_TYPE_EVENT_ID
    EnableParams2 ep; ZeroMemory(&ep, sizeof ep);
    ep.Version = 2; ep.EnableProperty = 0x10;           // ignore keyword-0 events
    ep.Desc = &fd; ep.DescCount = 1;
    return EnableTraceEx2(s_session, g, EVENT_CONTROL_CODE_ENABLE_PROVIDER, 0,
                          0x8000000000000002ull, 0x8000000000000002ull, 0, (PENABLE_TRACE_PARAMETERS)&ep) == ERROR_SUCCESS;
}

int fps_start(void) {
    if (s_running) return 1;
    LARGE_INTEGER f; QueryPerformanceFrequency(&f);
    s_qpc_ms = 1000.0 / (double)f.QuadPart;
    Props pr; init_props(&pr);
    ULONG st = StartTraceW(&s_session, SESSION, &pr.p);
    if (st == ERROR_ALREADY_EXISTS) {                   // left over from a crash
        init_props(&pr); ControlTraceW(0, SESSION, &pr.p, EVENT_TRACE_CONTROL_STOP);
        init_props(&pr); st = StartTraceW(&s_session, SESSION, &pr.p);
    }
    if (st != ERROR_SUCCESS) { logf_(L"fps: cannot start ETW session (err %u)%ls", st, st == ERROR_ACCESS_DENIED ? L" - needs administrator" : L""); return 0; }
    int a = enable(&DXGI_GUID, 42), b = enable(&D3D9_GUID, 1);
    EVENT_TRACE_LOGFILEW lf; ZeroMemory(&lf, sizeof lf);
    lf.LoggerName = (LPWSTR)SESSION;
    lf.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    lf.EventRecordCallback = on_event;
    s_trace = OpenTraceW(&lf);
    if (!(a || b) || s_trace == (TRACEHANDLE)-1) {
        init_props(&pr); ControlTraceW(s_session, NULL, &pr.p, EVENT_TRACE_CONTROL_STOP);
        s_session = 0; logf_(L"fps: could not attach to present events"); return 0;
    }
    s_thread = CreateThread(NULL, 0, pump, NULL, 0, NULL);
    s_running = 1;
    return 1;
}

void fps_stop(void) {
    if (!s_running) return;
    Props pr; init_props(&pr);
    ControlTraceW(s_session, NULL, &pr.p, EVENT_TRACE_CONTROL_STOP);
    if (s_trace != (TRACEHANDLE)-1) CloseTrace(s_trace);
    if (s_thread) { WaitForSingleObject(s_thread, 2000); CloseHandle(s_thread); }
    s_thread = NULL; s_session = 0; s_trace = (TRACEHANDLE)-1; s_running = 0;
    ZeroMemory(s_pid, sizeof s_pid);
}

// Reports the foreground app if it is presenting, otherwise the busiest presenter.
int fps_query(float* fps, float* low, float* frame_ms) {
    if (!s_running) return 0;
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    DWORD fg = 0; HWND w = GetForegroundWindow();
    if (w) GetWindowThreadProcessId(w, &fg);
    float ms[RING]; int n = 0;
    AcquireSRWLockShared(&s_lock);
    PidStat* pick = NULL; float best = 0;
    for (int i = 0; i < PIDS; i++) {
        PidStat* st = &s_pid[i];
        if (!st->pid || st->count < 8) continue;
        if ((now.QuadPart - st->last) * s_qpc_ms > 1500.0) continue;      // gone quiet
        float sum = 0; int k = 0;
        for (int j = 0; j < st->count && sum < 1000.0f; j++, k++) sum += st->ms[(st->head - 1 - j + RING * 2) % RING];
        float rate = sum > 0 ? k * 1000.0f / sum : 0;
        if (st->pid == fg) { pick = st; break; }
        if (rate > best) { best = rate; pick = st; }
    }
    if (pick) { n = pick->count; for (int j = 0; j < n; j++) ms[j] = pick->ms[(pick->head - 1 - j + RING * 2) % RING]; }
    ReleaseSRWLockShared(&s_lock);
    if (n < 8) return 0;
    float sum = 0; int k = 0;
    for (; k < n && sum < 1000.0f; k++) sum += ms[k];                      // newest ~1 s
    if (sum <= 0) return 0;
    *fps = k * 1000.0f / sum; *frame_ms = sum / k;
    for (int i = 1; i < n; i++) { float x = ms[i]; int j = i - 1; while (j >= 0 && ms[j] < x) { ms[j + 1] = ms[j]; j--; } ms[j + 1] = x; }
    int idx = n / 100; if (idx < 1) idx = 1;                               // slowest ~1 % of recent frames
    if (idx >= n) idx = n - 1;
    *low = ms[idx] > 0 ? 1000.0f / ms[idx] : 0;
    return 1;
}
