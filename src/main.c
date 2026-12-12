// Hotspot Overlay - entry point, overlay window, tray, hotkeys, worker thread
#define COBJMACROS
#include "app.h"
#include <objbase.h>
#include <shlobj.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>

#define WM_APP_UPDATE  (WM_APP + 1)
#define WM_APP_TRAY    (WM_APP + 2)
#define WM_APP_SAVECFG (WM_APP + 3)
#define WM_APP_SETTINGS (WM_APP + 4)
#define TIMER_BLINK 1
#define TIMER_TRIM  2
#define TIMER_WATCH 3
#define TIMER_MOVE  4
#define GEAR_TITLE  L"HotspotPlainOptionsButton"
#define TASK_NAME   L"Hotspot Overlay"
#define MUTEX_NAME  L"Local\\HotspotOverlay.Instance"
#define CTRL_TITLE  L"HotspotOverlayControl"
// A second launch with a command (--mode, --theme, --toggle, --exit ...) is forwarded to the running overlay.
// Look-and-feel commands may come from any process of this user; the rest need the overlay's own rights.
enum { RC_TOGGLE = 1, RC_MODE, RC_THEME, RC_POSITION, RC_SETTINGS, RC_OPEN, RC_CLOSE, RC_MOVE, RC_PLAIN_OPTIONS, RC_EXIT = 10, RC_TEST_ALARM, RC_RESET_GUARD, RC_SNAPSHOT, RC_TEST_STALL };
static UINT s_cmd_msg, s_cmd_admin_msg;

wchar_t g_dir[MAX_PATH], g_data[MAX_PATH];
static wchar_t s_exe[MAX_PATH], s_ini[MAX_PATH], s_log[MAX_PATH];
static Config   g_cfg;
static HWND     g_ovl, g_msg;
static HANDLE   g_stop, g_worker, g_mutex;
static SRWLOCK  g_lock = SRWLOCK_INIT;
static Snapshot g_shared, g_view;
static volatile LONG g_cmd_ack, g_cmd_panic, g_cmd_sim, g_cmd_relearn;
static CRITICAL_SECTION s_logcs;
static int      s_elevated, s_task_cached = -1;
static HINSTANCE s_inst;
static HWND     g_set;                          // settings window: exists only while it is open
static HWND     g_popt;                         // Plain options panel: likewise
static HWND     g_gear;                         // click target over the Plain overlay's options button: exists only while that overlay is showing
static HANDLE   g_wake;                         // wakes the worker for an immediate full sample
static volatile LONG64 g_beat_ms;               // guard thread heartbeat (GetTickCount64)
static volatile LONG g_power_live, g_counters_ok = -1, g_settings_open, g_cmd_stall;
static int      s_start_open, s_start_settings; // a shortcut found nothing running and is starting the app itself
static double   s_open_t0, s_boot_t0;           // for logging how fast the overlay opens and the app starts

// ------------------------------------------------------------------ misc ----
double now_s(void) {
    static LARGE_INTEGER f; LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

int is_elevated(void) {
    HANDLE tok; TOKEN_ELEVATION e; DWORD n = 0; int r = 0;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        if (GetTokenInformation(tok, TokenElevation, &e, sizeof e, &n)) r = e.TokenIsElevated != 0;
        CloseHandle(tok);
    }
    return r;
}

void logf_(const wchar_t* fmt, ...) {
    wchar_t msg[600], line[700]; char utf8[2100];
    va_list ap; va_start(ap, fmt);
    _vsnwprintf(msg, 600, fmt, ap); msg[599] = 0;
    va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    _snwprintf(line, 700, L"%04d-%02d-%02d %02d:%02d:%02d  %ls\r\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, msg);
    line[699] = 0;
    int n = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof utf8, NULL, NULL);
    if (n <= 1) return;
    EnterCriticalSection(&s_logcs);
    HANDLE f = CreateFileW(s_log, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    if (f != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(f, utf8, (DWORD)(n - 1), &w, NULL); CloseHandle(f); }
    LeaveCriticalSection(&s_logcs);
}

static void snap_init(Snapshot* s) {
    ZeroMemory(s, sizeof *s);
    s->hotspot = s->core = s->memjn = NA;
    for (int i = 0; i < 6; i++) { s->hs_ch[i] = NA; s->pin_a[i] = NA; }
    s->power_w = s->power_avg_w = s->limit_w = s->limit_min_w = s->limit_max_w = s->limit_def_w = NA;
    s->rail_v = s->slot_v = s->rail_w = s->slot_w = s->rail_a = NA;
    s->util = s->vram_used = s->vram_total = s->fan_rpm = s->fan_pct = s->clock_mhz = s->vcore_mv = NA;
    s->fps = s->fps_low = s->frame_ms = NA;
    s->g_drop = s->g_res = s->g_amps = s->g_conn_w = NA;
    s->hot_min = s->hot_max = s->pw_max = s->v_min = NA;
    for (int i = 0; i < HIST_N; i++) s->h_hot[i] = s->h_pw[i] = s->h_v[i] = NA;
}
static void guard_init(Guard* g) { ZeroMemory(g, sizeof *g); g->drop = g->amps = g->ref_v = g->conn_w = NA; }

static int run_hidden(wchar_t* cmdline) {
    STARTUPINFOW si; PROCESS_INFORMATION pi; DWORD code = 1;
    ZeroMemory(&si, sizeof si); si.cb = sizeof si;
    if (!CreateProcessW(NULL, cmdline, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, 20000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return (int)code;
}

// Start another copy elevated (UAC prompt). wait=1 blocks until it exits.
static int run_elevated(const wchar_t* args, int wait) {
    SHELLEXECUTEINFOW sei; ZeroMemory(&sei, sizeof sei);
    sei.cbSize = sizeof sei; sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpVerb = L"runas"; sei.lpFile = s_exe; sei.lpParameters = args; sei.lpDirectory = g_dir; sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) return 0;
    if (sei.hProcess) { if (wait) WaitForSingleObject(sei.hProcess, 30000); CloseHandle(sei.hProcess); }
    return 1;
}

// ------------------------------------------------------- autostart task -----
static int task_exists(void) {
    if (s_task_cached < 0) {
        HKEY k;                                 // the scheduler's own index: no process to spawn
        LONG rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Schedule\\TaskCache\\Tree\\" TASK_NAME, 0, KEY_QUERY_VALUE, &k);
        if (rc == ERROR_SUCCESS) { RegCloseKey(k); s_task_cached = 1; }
        else if (rc == ERROR_FILE_NOT_FOUND) s_task_cached = 0;
        else {
            wchar_t cmd[200]; _snwprintf(cmd, 200, L"schtasks.exe /Query /TN \"%ls\"", TASK_NAME);
            s_task_cached = run_hidden(cmd) == 0;
        }
    }
    return s_task_cached;
}
static void xml_escape(const wchar_t* in, wchar_t* out, int cch) {
    int n = 0;
    for (; *in && n < cch - 8; in++) {
        const wchar_t* rep = *in == L'&' ? L"&amp;" : *in == L'<' ? L"&lt;" : *in == L'>' ? L"&gt;" : *in == L'"' ? L"&quot;" : NULL;
        if (rep) { lstrcpyW(out + n, rep); n += lstrlenW(rep); } else out[n++] = *in;
    }
    out[n] = 0;
}
// A logon task with "highest privileges" starts the overlay elevated without a UAC prompt.
static int task_install(void) {
    wchar_t user[300] = L"", dom[128] = L"", name[128] = L"", tmp[MAX_PATH], file[MAX_PATH], exe[600], dir[600], xml[3400], cmd[700];
    GetEnvironmentVariableW(L"USERDOMAIN", dom, 128); GetEnvironmentVariableW(L"USERNAME", name, 128);
    _snwprintf(user, 300, L"%ls\\%ls", dom, name);
    wchar_t userx[400]; xml_escape(user, userx, 400); xml_escape(s_exe, exe, 600); xml_escape(g_dir, dir, 600);
    _snwprintf(xml, 3400,
        L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"<RegistrationInfo><Description>Hotspot: 12V cable protection and NVIDIA hotspot overlay. Starts the protection at sign-in.</Description></RegistrationInfo>\r\n"
        L"<Triggers><LogonTrigger><Enabled>true</Enabled><UserId>%ls</UserId></LogonTrigger></Triggers>\r\n"
        L"<Principals><Principal id=\"Author\"><UserId>%ls</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>\r\n"
        L"<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
        L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>4</Priority>"
        L"<RestartOnFailure><Interval>PT1M</Interval><Count>5</Count></RestartOnFailure></Settings>\r\n"
        L"<Actions Context=\"Author\"><Exec><Command>%ls</Command><Arguments>--autostart</Arguments><WorkingDirectory>%ls</WorkingDirectory></Exec></Actions>\r\n"
        L"</Task>\r\n", userx, userx, exe, dir);
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(file, MAX_PATH, L"%lshotspot-overlay-task.xml", tmp);
    HANDLE f = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    DWORD w; WORD bom = 0xFEFF;
    WriteFile(f, &bom, 2, &w, NULL); WriteFile(f, xml, (DWORD)(lstrlenW(xml) * sizeof(wchar_t)), &w, NULL);
    CloseHandle(f);
    _snwprintf(cmd, 700, L"schtasks.exe /Create /TN \"%ls\" /XML \"%ls\" /F", TASK_NAME, file);
    int ok = run_hidden(cmd) == 0;
    DeleteFileW(file);
    return ok;
}
static int task_remove(void) {
    wchar_t cmd[200]; _snwprintf(cmd, 200, L"schtasks.exe /Delete /TN \"%ls\" /F", TASK_NAME);
    return run_hidden(cmd) == 0;
}

// ---------------------------------------------------------------- worker ----
static void fill_guard_view(Snapshot* s, const Guard* g, const GuardCfg* gc, int dry) {
    s->g_state = g->state; s->g_blind = g->blind; s->g_action = gc->action; s->g_enabled = gc->enabled; s->g_dry = dry;
    s->g_drop = g->drop; s->g_res = g->r_init ? g->r_s : NA; s->g_amps = g->amps; s->g_conn_w = g->conn_w; s->g_ref_kind = g->ref_kind;
    s->g_res_base = g->ref_kind == 1 ? gc->r_base_slot : g->ref_kind == 2 ? gc->r_base_idle : 0;
    lstrcpynW(s->g_reason, g->reason, 96);
}

static void handle_events(int ev, Guard* g, const GuardCfg* gc, const Snapshot* s, int dry) {
    KillReport rep;
    const wchar_t* tag = dry ? L"[test] " : L"";
    if (ev & GE_WARN)  logf_(L"%lsguard WARNING: %ls  (board %.0f W, rail %.2f V, slot %.2f V)", tag, g->reason, s->power_w, s->rail_v, s->slot_v);
    if (ev & GE_CLEAR) logf_(L"%lsguard: back to normal", tag);
    if (ev & GE_TRIP) {
        logf_(L"%lsguard TRIP: %ls  (board %.0f W, rail %.2f V, slot %.2f V, drop %.3f V, path %.1f mOhm)", tag, g->reason,
              s->power_w, s->rail_v, s->slot_v, g->drop, g->r_init ? g->r_s : NA);
        if (gc->action != ACT_ALARM) act_kill_gpu_load(10.0f, dry, g_cfg.exclude, &rep);
    }
    if (ev & GE_KILL2) { logf_(L"%lsguard: power still %.0f W after closing apps, second pass", tag, s->power_w); act_kill_gpu_load(3.0f, dry, g_cfg.exclude, &rep); }
    if (ev & GE_FINAL) { logf_(L"%lsguard: load would not stop (%.0f W)", tag, s->power_w); act_final(gc->action, dry); }
    if (ev & GE_SAFE)  logf_(L"%lsguard: load is off (%.0f W). Latched until reset.", tag, s->power_w);
}

static DWORD WINAPI worker(LPVOID arg) {
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);   // tiny, but must never starve behind a game
    Snapshot s; snap_init(&s);
    Guard g, gsim; guard_init(&g); guard_init(&gsim);
    int have = sensors_init(g_cfg.gpu);
    s.elevated = s_elevated;
    if (!have) logf_(L"no NVIDIA GPU / driver interface found");
    double t_slow = 0, sim_t0 = 0, sim_trip = 0; int sim = 0, fps_on = 0, fps_pref = -1, last_state = -1, last_blind = -1;
    if (s_elevated) fps_cleanup_stale();
    uint32_t sim_seq = 0x40000000u;
    float throttle_saved = 0;

    HANDLE waits[2] = { g_stop, g_wake };
    int loops = 0; DWORD tick = 250;
    for (;;) {
        DWORD wr = WaitForMultipleObjects(2, waits, FALSE, tick);
        if (wr == WAIT_OBJECT_0) break;
        int woken = wr == WAIT_OBJECT_0 + 1;                  // overlay or settings just opened: sample now
        if (InterlockedExchange(&g_cmd_stall, 0)) { logf_(L"test: guard thread frozen for 6 s"); Sleep(6000); }
        double t = now_s();
        sensors_fast(&s);
        InterlockedExchange64(&g_beat_ms, (LONG64)GetTickCount64());
        InterlockedExchange(&g_power_live, VALID(s.power_w) ? 1 : 0);
        if (++loops == 12) InterlockedExchange(&g_counters_ok, act_counters_ok());   // one-off check of the kill path, after start-up

        GuardCfg gc = g_cfg.guard;
        GuardIn in; ZeroMemory(&in, sizeof in);
        in.t = t; in.power_w = s.power_w; in.rail_v = s.rail_v; in.slot_v = s.slot_v; in.rail_w = s.rail_w;
        in.rail_seq = s.rail_seq; in.rail_fresh = s.rail_fresh; in.pin_n = s.pin_n;
        for (int i = 0; i < 6; i++) in.pin_a[i] = s.pin_a[i];
        in.brake = s.clk_ok && (s.clk_reasons & 0x80) != 0;

        if (InterlockedExchange(&g_cmd_relearn, 0)) {
            g_cfg.guard.r_base_slot = g_cfg.guard.r_base_idle = 0; gc = g_cfg.guard;
            g.learn_n = 0; g.learn_sum = 0;
            logf_(L"guard: connector baseline cleared, relearning");
            PostMessageW(g_msg, WM_APP_SAVECFG, 0, 0);
        }
        if (InterlockedExchange(&g_cmd_ack, 0)) {
            if (g.state != GS_OK) logf_(L"guard: reset by user");
            guard_ack(&g); sim = 0;
            if (throttle_saved > 0) { sensors_set_power_limit(throttle_saved); logf_(L"guard: power limit restored to %.0f W", throttle_saved); throttle_saved = 0; }
        }

        int ev = guard_step(&g, &gc, &in);
        if (ev & GE_BASELINE) {
            g_cfg.guard.r_base_slot = gc.r_base_slot; g_cfg.guard.r_base_idle = gc.r_base_idle;
            logf_(L"guard: learned healthy connector path: %.2f mOhm (%ls reference)", g.r_kind == 1 ? gc.r_base_slot : gc.r_base_idle, g.r_kind == 1 ? L"slot" : L"idle");
            PostMessageW(g_msg, WM_APP_SAVECFG, 0, 0);
        }
        handle_events(ev, &g, &gc, &s, 0);

        // optional soft step before the kill: pull the power limit down while a warning stands
        if (g_cfg.guard_throttle && (ev & GE_WARN) && throttle_saved == 0 && VALID(s.limit_w) && VALID(s.limit_min_w) && s.limit_min_w < s.limit_w) {
            if (sensors_set_power_limit(s.limit_min_w)) { throttle_saved = s.limit_w; logf_(L"guard: power limit lowered %.0f -> %.0f W", s.limit_w, s.limit_min_w); }
            else logf_(L"guard: could not lower the power limit (needs administrator)");
        }
        if ((ev & GE_CLEAR) && throttle_saved > 0) { sensors_set_power_limit(throttle_saved); logf_(L"guard: power limit restored to %.0f W", throttle_saved); throttle_saved = 0; }

        if (InterlockedExchange(&g_cmd_panic, 0)) {
            KillReport rep;
            logf_(L"PANIC hotkey: closing GPU load now (board %.0f W)", s.power_w);
            act_kill_gpu_load(10.0f, 0, g_cfg.exclude, &rep);
            g.state = GS_LATCHED; g.t_latched = t; g.final_done = 0;
            _snwprintf(g.reason, 96, rep.n ? L"MANUAL KILL: %ls" : L"MANUAL KILL: NOTHING FOUND", rep.n ? rep.name[0] : L"");
            ev |= GE_TRIP;
        }

        // "Test alarm": a scripted voltage sag fed to a second guard in dry-run. The real guard keeps watching.
        if (InterlockedExchange(&g_cmd_sim, 0) && !sim && g.state == GS_OK) { sim = 1; sim_t0 = t; sim_trip = 0; guard_init(&gsim); logf_(L"[test] alarm test started"); }
        if (sim && g.state != GS_OK) sim = 0;
        const Guard* shown = &g; int dry = 0;
        if (sim) {
            double e = t - sim_t0;
            GuardCfg sc = gc; sc.enabled = 1; sc.dry_run = 1; sc.r_base_slot = 4.0f; sc.r_base_idle = 0;
            GuardIn si = in;
            si.rail_fresh = 1; si.rail_seq = ++sim_seq; si.slot_v = 12.05f; si.rail_w = 480.0f; si.pin_n = 0; si.brake = 0;
            si.rail_v = e < 2.0 ? 11.95f : e < 7.0 ? 11.78f : 11.06f;       // healthy, then a warning, then unsafe
            si.power_w = (sim_trip > 0 && t - sim_trip > 2.5) ? 70.0f : 480.0f;
            if (sim_trip > 0 && t - sim_trip > 2.5) { si.rail_w = 70.0f; si.rail_v = 11.99f; }   // "load closed": rail recovers
            int sev = guard_step(&gsim, &sc, &si);
            if (sev & GE_TRIP) sim_trip = t;
            Snapshot fake = s; fake.rail_v = si.rail_v; fake.slot_v = si.slot_v; fake.power_w = si.power_w;
            handle_events(sev, &gsim, &sc, &fake, 1);
            s.rail_fresh = 1; s.rail_src = SRC_NONE; s.rail_v = si.rail_v; s.slot_v = si.slot_v; s.rail_w = si.rail_w; s.rail_a = si.rail_w / si.rail_v;
            shown = &gsim; dry = 1; ev |= sev;
            if ((gsim.state == GS_LATCHED && t - gsim.t_latched > 6.0) || e > 45.0) { sim = 0; logf_(L"[test] alarm test finished"); ev |= GE_CLEAR; shown = &g; dry = 0; }
            else gc = sc;
        }

        int publish = ev != 0 || shown->state != last_state || shown->blind != last_blind;
        // Nobody is looking while the overlay is closed: the guard above keeps its 4 Hz tick, everything else
        // drops to one sample every few seconds (just enough for the tray icon).
        int watched = g_cfg.visible || g_settings_open || shown->state != GS_OK;
        if (woken || t - t_slow >= (watched ? g_cfg.interval_ms / 1000.0 : 5.0) - 0.05) {
            t_slow = t;
            sensors_slow(&s);
            // Frames are counted only while the overlay is open in a mode that shows them: closed costs nothing.
            int want = g_cfg.show_fps && s_elevated && g_cfg.mode != MODE_MICRO && g_cfg.visible
                       && !(g_cfg.mode == MODE_PLAIN && (g_cfg.plain_hide >> PR_FPS & 1) && (g_cfg.plain_hide >> PR_LOW & 1));
            if (fps_on == 1 && (!want || fps_pref != g_cfg.fps_engine)) { fps_stop(); fps_on = 0; }
            if (fps_on == -1 && (!g_cfg.show_fps || fps_pref != g_cfg.fps_engine)) fps_on = 0;      // off and on again, or another engine: retry
            if (want && fps_on == 0) {
                int r = fps_start(g_cfg.fps_engine, g_cfg.fps_app, g_cfg.fps_ignore);
                fps_pref = g_cfg.fps_engine;
                fps_on = r > 0 ? 1 : r < 0 ? 0 : -1;                                                  // r < 0: the last one is still closing
            }
            FpsInfo fi; ZeroMemory(&fi, sizeof fi);
            s.fps_ok = fps_on == 1 && fps_query(&fi);
            s.fps_src = fps_on == 1 ? fps_engine() : FPSRC_NONE;
            if (s.fps_ok) { s.fps = fi.fps; s.fps_low = fi.low; s.frame_ms = fi.frame_ms; lstrcpynW(s.fps_app, fi.app, 32); }
            else s.fps_app[0] = 0;
            if (fps_on == 1 && !fps_engine()) fps_on = -1;                                            // both engines gave up
            float dt = VALID(s.hotspot) ? s.hotspot : s.core;
            s.h_hot[s.h_pos] = dt; s.h_pw[s.h_pos] = s.power_w; s.h_v[s.h_pos] = s.rail_fresh ? s.rail_v : NA;
            s.h_pos = (s.h_pos + 1) % HIST_N; if (s.h_n < HIST_N) s.h_n++;
            if (VALID(dt)) { if (!VALID(s.hot_max) || dt > s.hot_max) s.hot_max = dt; if (!VALID(s.hot_min) || dt < s.hot_min) s.hot_min = dt; }
            if (VALID(s.power_w) && (!VALID(s.pw_max) || s.power_w > s.pw_max)) s.pw_max = s.power_w;
            if (s.rail_fresh && VALID(s.rail_v) && (!VALID(s.v_min) || s.rail_v < s.v_min)) s.v_min = s.rail_v;
            publish = 1;
        }
        if (publish) {
            fill_guard_view(&s, shown, &gc, dry);
            last_state = shown->state; last_blind = shown->blind;
            AcquireSRWLockExclusive(&g_lock); g_shared = s; ReleaseSRWLockExclusive(&g_lock);
            PostMessageW(g_msg, WM_APP_UPDATE, (WPARAM)ev, 0);
        }
        // Every check the guard makes needs real current in the cable. Below the idle mark (120 W) there is nothing
        // to judge, so it looks once a second; with load, a warning or a test running it looks four times a second.
        int quiet = g.state == GS_OK && !sim && !g.blind && VALID(g.conn_w) && g.conn_w < gc.idle_w;
        tick = quiet ? 1000 : 250;
        if (watched && tick > (DWORD)g_cfg.interval_ms && g_cfg.interval_ms >= 100) tick = (DWORD)g_cfg.interval_ms;
    }
    if (throttle_saved > 0) sensors_set_power_limit(throttle_saved);
    fps_shutdown();
    sensors_shutdown();
    return 0;
}

// --------------------------------------------------------------- overlay ----
static HDC s_dc; static HBITMAP s_bmp, s_old; static void* s_bits; static int s_w, s_h;
static int s_blink, s_dragging, s_tray_temp = -9999, s_tray_state = -1;
static float s_scale = 1.0f;                    // the scale the overlay was last drawn at
static POINT s_drag_cur, s_drag_win;            // where the mouse and the overlay's corner were when a drag began
static int s_gear_w, s_gear_h, s_gear_down;
static void settings_refresh(void);
static void plainopt_refresh(void);
static void plainopt_open(void);
static SettingsUI s_ui;
static uint32_t s_hash;
static NOTIFYICONDATAW s_nid; static UINT s_taskbar_created;
static HRESULT (WINAPI *pGetDpiForMonitor)(HMONITOR, int, UINT*, UINT*);
static HMONITOR s_mons[16]; static int s_nmons;

static BOOL CALLBACK mon_cb(HMONITOR m, HDC dc, LPRECT r, LPARAM p) { (void)dc; (void)r; (void)p; if (s_nmons < 16) s_mons[s_nmons++] = m; return TRUE; }

static HMONITOR target_monitor(void) {
    if (g_cfg.corner == POS_CUSTOM) { POINT p = { g_cfg.x + (g_cfg.anchor_r ? -20 : 20), g_cfg.y + (g_cfg.anchor_b ? -20 : 20) }; return MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST); }
    s_nmons = 0; EnumDisplayMonitors(NULL, NULL, mon_cb, 0);
    POINT o = { 0, 0 }; HMONITOR prim = MonitorFromPoint(o, MONITOR_DEFAULTTOPRIMARY);
    for (int i = 1; i < s_nmons; i++) if (s_mons[i] == prim) { s_mons[i] = s_mons[0]; s_mons[0] = prim; }
    if (!s_nmons) return prim;
    return s_mons[g_cfg.monitor % s_nmons];
}

static int ensure_surface(int w, int h) {
    if (s_bits && w == s_w && h == s_h) return 1;
    if (!s_dc) s_dc = CreateCompatibleDC(NULL);
    if (s_bmp) { SelectObject(s_dc, s_old); DeleteObject(s_bmp); s_bmp = NULL; s_bits = NULL; }
    BITMAPINFO bi; ZeroMemory(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    s_bmp = CreateDIBSection(s_dc, &bi, DIB_RGB_COLORS, &s_bits, NULL, 0);
    if (!s_bmp) return 0;
    s_old = (HBITMAP)SelectObject(s_dc, s_bmp);
    s_w = w; s_h = h;
    return 1;
}

static uint32_t fnv(uint32_t h, const void* p, int n) { const uint8_t* b = p; while (n--) { h ^= *b++; h *= 16777619u; } return h; }
static uint32_t view_hash(void) {
    const Snapshot* s = &g_view; uint32_t h = 2166136261u;
    int v[40], n = 0;
#define Q(x, k) v[n++] = VALID(x) ? (int)((x) * (k) + 0.5f) : -77777
    v[n++] = g_cfg.mode; v[n++] = g_cfg.theme; v[n++] = g_cfg.scale_pct; v[n++] = g_cfg.opacity_pct; v[n++] = g_cfg.locked;
    v[n++] = g_cfg.fahrenheit; v[n++] = g_cfg.show_fps; v[n++] = s_blink; v[n++] = s->g_state; v[n++] = s->g_blind;
    v[n++] = s->g_enabled; v[n++] = s->rail_fresh; v[n++] = s->fps_ok; v[n++] = s->prot; v[n++] = s->g_action;
    v[n++] = g_cfg.plain_scale_pct; v[n++] = (int)g_cfg.plain_hide; v[n++] = g_cfg.gear_hot;
    Q(s->hotspot, 1); Q(s->core, 1); Q(s->power_w, 1); Q(s->util, 1);
    if (g_cfg.mode != MODE_MICRO) { Q(s->rail_v, 100); Q(s->fps, 1); }
    if (g_cfg.mode >= MODE_STANDARD) { Q(s->memjn, 1); Q(s->fan_rpm, 0.1f); Q(s->hot_max, 1); Q(s->vram_used, 10); }
    if (g_cfg.mode == MODE_DETAILED || g_cfg.mode == MODE_PLAIN) v[n++] = s->h_pos;
#undef Q
    h = fnv(h, v, n * (int)sizeof(int));
    return fnv(h, s->g_reason, lstrlenW(s->g_reason) * (int)sizeof(wchar_t));
}

// Plain mode has a size of its own, set from its options panel.
static int eff_scale_pct(void) { return g_cfg.mode == MODE_PLAIN ? g_cfg.plain_scale_pct : g_cfg.scale_pct; }

// Plain mode's options button. The overlay itself never takes the mouse (a game gets every click), so the button is
// a second, tiny window laid over the cog the overlay draws: a sheet at alpha 1 of 255, which cannot be seen but is
// enough for Windows to deliver the mouse to it. It exists only while the Plain overlay is on screen.
static void gear_sync(void) {
    if (g_cfg.mode != MODE_PLAIN || !g_cfg.visible || !g_ovl || !IsWindowVisible(g_ovl)) {
        if (g_gear) { HWND g = g_gear; g_gear = NULL; g_cfg.gear_hot = 0; s_gear_down = 0; DestroyWindow(g); }
        return;
    }
    int gx, gy, gw, gh; render_plain_gear(s_scale, &gx, &gy, &gw, &gh);
    RECT r; GetWindowRect(g_ovl, &r);
    if (!g_gear) {
        g_gear = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"HotspotOverlayWnd", GEAR_TITLE,
                                 WS_POPUP, 0, 0, 1, 1, NULL, NULL, s_inst, NULL);
        if (!g_gear) return;
        s_gear_w = s_gear_h = 0;
    }
    if (gw != s_gear_w || gh != s_gear_h) {
        BITMAPINFO bi; ZeroMemory(&bi, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = gw; bi.bmiHeader.biHeight = -gh;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        void* bits = NULL; HDC dc = CreateCompatibleDC(NULL);
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        if (bmp && bits) {
            for (int i = 0; i < gw * gh; i++) ((uint32_t*)bits)[i] = 0x01000000u;
            HBITMAP old = (HBITMAP)SelectObject(dc, bmp);
            POINT src = { 0, 0 }, dst = { r.left + gx, r.top + gy }; SIZE sz = { gw, gh };
            BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
            HDC screen = GetDC(NULL);
            UpdateLayeredWindow(g_gear, screen, &dst, &sz, dc, &src, 0, &bf, ULW_ALPHA);
            ReleaseDC(NULL, screen);
            SelectObject(dc, old);
            s_gear_w = gw; s_gear_h = gh;
        }
        if (bmp) DeleteObject(bmp);
        DeleteDC(dc);
    }
    SetWindowPos(g_gear, HWND_TOPMOST, r.left + gx, r.top + gy, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOSENDCHANGING);
}

static void present(int force) {
    if (!g_ovl) return;
    if (!g_cfg.visible) {
        if (IsWindowVisible(g_ovl)) {
            ShowWindow(g_ovl, SW_HIDE);
            gear_sync();
            // closed means closed: the picture's memory goes back to Windows too (it is rebuilt in a few ms on open)
            if (s_bmp) { SelectObject(s_dc, s_old); DeleteObject(s_bmp); s_bmp = NULL; s_bits = NULL; s_w = s_h = 0; }
            SetTimer(g_msg, TIMER_TRIM, 2500, NULL);
        }
        return;
    }
    uint32_t h = view_hash();
    if (!force && h == s_hash && IsWindowVisible(g_ovl)) return;
    s_hash = h;

    HMONITOR mon = target_monitor();
    MONITORINFO mi; mi.cbSize = sizeof mi; GetMonitorInfoW(mon, &mi);
    UINT dx = 96, dy = 96;
    if (pGetDpiForMonitor) pGetDpiForMonitor(mon, 0, &dx, &dy);
    float scale = eff_scale_pct() / 100.0f * dx / 96.0f;
    s_scale = scale;

    int w, hh; render_measure(&g_cfg, &g_view, scale, &w, &hh);
    if (!ensure_surface(w, hh)) return;
    render_draw(s_bits, w, hh, &g_cfg, &g_view, scale, s_blink);

    int mg = (int)(g_cfg.margin * dx / 96.0f);
    POINT dst;
    switch (g_cfg.corner) {
    case POS_TL: dst.x = mi.rcMonitor.left + mg;                           dst.y = mi.rcMonitor.top + mg; break;
    case POS_BL: dst.x = mi.rcWork.left + mg;                              dst.y = mi.rcWork.bottom - mg - hh; break;
    case POS_BR: dst.x = mi.rcWork.right - mg - w;                         dst.y = mi.rcWork.bottom - mg - hh; break;
    case POS_TC: dst.x = (mi.rcMonitor.left + mi.rcMonitor.right - w) / 2; dst.y = mi.rcMonitor.top + mg; break;
    case POS_CUSTOM:
        // A spot chosen by dragging. The edges nearest the screen's own edges are the ones that stay put, so a change
        // of mode or size grows towards the middle of the screen, and it can never end up off the screen it is on.
        dst.x = g_cfg.anchor_r ? g_cfg.x - w : g_cfg.x;
        dst.y = g_cfg.anchor_b ? g_cfg.y - hh : g_cfg.y;
        if (dst.x + w > mi.rcMonitor.right) dst.x = mi.rcMonitor.right - w;
        if (dst.x < mi.rcMonitor.left) dst.x = mi.rcMonitor.left;
        if (dst.y + hh > mi.rcMonitor.bottom) dst.y = mi.rcMonitor.bottom - hh;
        if (dst.y < mi.rcMonitor.top) dst.y = mi.rcMonitor.top;
        break;
    default:     dst.x = mi.rcMonitor.right - mg - w;                      dst.y = mi.rcMonitor.top + mg; break;
    }
    POINT src = { 0, 0 }; SIZE sz = { w, hh };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, (BYTE)(g_cfg.opacity_pct * 255 / 100), AC_SRC_ALPHA };
    HDC screen = GetDC(NULL);
    UpdateLayeredWindow(g_ovl, screen, s_dragging ? NULL : &dst, &sz, s_dc, &src, 0, &bf, ULW_ALPHA);
    ReleaseDC(NULL, screen);
    if (!IsWindowVisible(g_ovl)) ShowWindow(g_ovl, SW_SHOWNOACTIVATE);
    SetWindowPos(g_ovl, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
    gear_sync();
}

// "Protection enabled" is only claimed while it can be shown to be true right now:
// the guard is switched on, it is set to act (not just beep), its thread has ticked
// within the last 2.6 s (it ticks at least once a second), and that tick had a live power reading from the driver.
static int protection_state(void) {
    if (!g_cfg.guard.enabled) return PROT_OFF;
    ULONGLONG beat = (ULONGLONG)g_beat_ms;
    if (!beat || GetTickCount64() - beat > 2600 || !g_power_live || g_view.g_blind) return PROT_UNVERIFIED;
    if (g_cfg.guard.action == ACT_ALARM) return PROT_ALARM_ONLY;
    return PROT_ON;
}

static int s_prot_lost;
static void prot_refresh(void) {
    int p = protection_state();
    if (s_prot_lost && p != PROT_UNVERIFIED) { s_prot_lost = 0; logf_(L"protection is verified again"); }
    g_view.prot = p;
}

static void balloon(const wchar_t* title, const wchar_t* body, DWORD icon) {
    NOTIFYICONDATAW n = s_nid;
    n.uFlags = NIF_INFO; n.dwInfoFlags = icon;
    lstrcpynW(n.szInfoTitle, title, 64); lstrcpynW(n.szInfo, body, 256);
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

// Move mode: the overlay stops being click-through and can be dragged to any spot on any screen. It ends when the
// overlay is dropped, on a right-click, when the button that started it is pressed again, or by itself after a minute
// (an overlay left in this state would swallow the clicks meant for whatever is under it).
static void move_mode(int on) {
    if (on && !g_cfg.visible) { g_cfg.visible = 1; if (g_wake) SetEvent(g_wake); }
    g_cfg.locked = !on;
    LONG_PTR ex = GetWindowLongPtrW(g_ovl, GWL_EXSTYLE);
    ex = on ? (ex & ~WS_EX_TRANSPARENT) : (ex | WS_EX_TRANSPARENT);
    SetWindowLongPtrW(g_ovl, GWL_EXSTYLE, ex);
    if (on) SetTimer(g_msg, TIMER_MOVE, 60000, NULL); else KillTimer(g_msg, TIMER_MOVE);
    present(1);
    settings_refresh(); plainopt_refresh();
}
static int snap1(int v, int size, int lo, int hi, int sn) {
    if (abs(v - lo) <= sn) return lo;
    if (abs(v + size - hi) <= sn) return hi - size;
    return v;
}
static void drag_begin(LPARAM l) {
    POINT p = { (short)LOWORD(l), (short)HIWORD(l) }; ClientToScreen(g_ovl, &p);
    RECT r; GetWindowRect(g_ovl, &r);
    s_drag_cur = p; s_drag_win.x = r.left; s_drag_win.y = r.top; s_dragging = 1;
    SetCapture(g_ovl);
}
static void drag_move(LPARAM l) {
    POINT p = { (short)LOWORD(l), (short)HIWORD(l) }; ClientToScreen(g_ovl, &p);
    RECT r; GetWindowRect(g_ovl, &r);
    int w = r.right - r.left, hh = r.bottom - r.top;
    int x = s_drag_win.x + p.x - s_drag_cur.x, y = s_drag_win.y + p.y - s_drag_cur.y;
    POINT c = { x + w / 2, y + hh / 2 };
    HMONITOR mon = MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi; mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(mon, &mi)) {                             // clings to a screen edge or the taskbar's edge when brought close
        UINT dx = 96, dy = 96;
        if (pGetDpiForMonitor) pGetDpiForMonitor(mon, 0, &dx, &dy);
        int sn = (int)(10 * dx / 96);
        x = snap1(x, w, mi.rcWork.left, mi.rcWork.right, sn);  x = snap1(x, w, mi.rcMonitor.left, mi.rcMonitor.right, sn);
        y = snap1(y, hh, mi.rcWork.top, mi.rcWork.bottom, sn); y = snap1(y, hh, mi.rcMonitor.top, mi.rcMonitor.bottom, sn);
    }
    SetWindowPos(g_ovl, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    gear_sync();
}
static void drag_end(void) {
    if (!s_dragging) return;
    s_dragging = 0;
    if (GetCapture() == g_ovl) ReleaseCapture();
    RECT r; GetWindowRect(g_ovl, &r);
    if (r.left != s_drag_win.x || r.top != s_drag_win.y) {       // a click that moved nothing changes nothing
        HMONITOR mon = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi; mi.cbSize = sizeof mi;
        g_cfg.anchor_r = g_cfg.anchor_b = 0;
        if (GetMonitorInfoW(mon, &mi)) {
            g_cfg.anchor_r = (r.left + r.right) / 2 > (mi.rcMonitor.left + mi.rcMonitor.right) / 2;
            g_cfg.anchor_b = (r.top + r.bottom) / 2 > (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2;
        }
        g_cfg.x = g_cfg.anchor_r ? r.right : r.left; g_cfg.y = g_cfg.anchor_b ? r.bottom : r.top;
        g_cfg.corner = POS_CUSTOM;
        if (g_set) { lstrcpyW(s_ui.note, L"Position saved. The overlay keeps this spot in every mode."); s_ui.note_ok = 1; }
    }
    int moved = g_cfg.corner == POS_CUSTOM && (r.left != s_drag_win.x || r.top != s_drag_win.y);
    move_mode(0);                                                // redraws, which pulls it back if it was dropped partly off the screen
    if (moved && GetWindowRect(g_ovl, &r)) {                     // so what is kept is where it really ended up
        g_cfg.x = g_cfg.anchor_r ? r.right : r.left; g_cfg.y = g_cfg.anchor_b ? r.bottom : r.top;
        logf_(L"overlay moved by hand: %ls %ls corner at %d,%d", g_cfg.anchor_b ? L"bottom" : L"top", g_cfg.anchor_r ? L"right" : L"left", g_cfg.x, g_cfg.y);
    }
    config_save(&g_cfg, s_ini);
}

// ------------------------------------------------------------------ tray ----
static void tray_update(int force) {
    const Snapshot* s = &g_view;
    float t = VALID(s->hotspot) ? s->hotspot : s->core;
    int ti = VALID(t) ? (int)(t + 0.5f) : -1, st = (s->g_enabled ? s->g_state : -2) * 8 + s->prot;
    wchar_t tip[128], tb[16], pb[16];
    if (VALID(t)) _snwprintf(tb, 16, L"%.0f\xB0" L"C", t); else lstrcpyW(tb, L"n/a");
    if (VALID(s->power_w)) _snwprintf(pb, 16, L"%.0f W", s->power_w); else lstrcpyW(pb, L"n/a");
    static const wchar_t* pn[] = { L"protection OFF", L"alarm only", L"protection NOT VERIFIED", L"protection enabled" };
    const wchar_t* gs = s->g_enabled && s->g_state == GS_WARN ? L"12V WARNING" : s->g_enabled && s->g_state > GS_WARN ? L"12V TRIPPED" : pn[s->prot < 0 || s->prot > PROT_ON ? 0 : s->prot];
    _snwprintf(tip, 128, L"%ls %ls  \x00B7  %ls  \x00B7  %ls", VALID(s->hotspot) ? L"Hotspot" : L"GPU core", tb, pb, gs);
    tip[127] = 0;
    int icon_changed = force || ti != s_tray_temp || st != s_tray_state;
    if (!icon_changed && !lstrcmpW(tip, s_nid.szTip)) return;
    s_nid.uFlags = NIF_TIP | NIF_MESSAGE;
    lstrcpynW(s_nid.szTip, tip, 128);
    HICON old = NULL;
    if (icon_changed) {
        HICON ic = render_tray_icon(&g_cfg, s);
        if (ic) { old = s_nid.hIcon; s_nid.hIcon = ic; }
        s_tray_temp = ti; s_tray_state = st;
    }
    if (s_nid.hIcon) s_nid.uFlags |= NIF_ICON;
    if (!Shell_NotifyIconW(NIM_MODIFY, &s_nid)) Shell_NotifyIconW(NIM_ADD, &s_nid);
    if (old) DestroyIcon(old);
}

static void register_hotkeys(void) {
    for (int i = 0; i < HK_COUNT; i++) {
        UnregisterHotKey(g_msg, 100 + i);
        if (g_cfg.hk_vk[i] && !RegisterHotKey(g_msg, 100 + i, g_cfg.hk_mod[i] | MOD_NOREPEAT, g_cfg.hk_vk[i]))
            logf_(L"hotkey %d could not be registered (already in use)", i);
    }
}

// ------------------------------------------------------------------ menu ----
enum { ID_MODE = 1000, ID_THEME = 1100, ID_POS = 1200, ID_SIZE = 1300, ID_OPAC = 1400, ID_RATE = 1500,
       ID_G_ON = 1600, ID_G_ACT = 1610, ID_G_SOUND = 1620, ID_G_THROTTLE, ID_G_TEST, ID_G_TARGETS, ID_G_RESET, ID_G_RELEARN, ID_G_LOG,
       ID_FPS_ENGINE = 1650,
       ID_VISIBLE = 1700, ID_FPS, ID_FAHR, ID_DRAG, ID_MONITOR, ID_AUTOSTART, ID_ELEVATE, ID_ADMIN_NOW, ID_HELP, ID_EXIT, ID_SETTINGS,
       ID_PLAIN_OPTS, ID_PLAIN_ALL, ID_PLAIN_APPLY, ID_PLAIN_ROW = 1800 };
static const int SIZES[] = { 75, 100, 125, 150, 175, 200 };
static const int OPACS[] = { 40, 55, 70, 85, 100 };
static const int RATES[] = { 500, 1000, 2000, 5000 };

static void add(HMENU m, UINT id, const wchar_t* text, int checked) { AppendMenuW(m, MF_STRING | (checked ? MF_CHECKED : 0), id, text); }

static void show_menu(void) {
    HMENU m = CreatePopupMenu(), sub; wchar_t b[160], hk[64];
    static const wchar_t* pn[] = { L"12V protection: OFF", L"12V protection: ALARM ONLY (closes nothing)", L"12V protection: NOT VERIFIED", L"12V protection: ENABLED" };
    int prot = protection_state();
    _snwprintf(b, 160, L"%ls%ls", pn[prot], prot == PROT_ON ? (task_exists() ? L"  \x2013  on from sign-in" : L"  \x2013  while Hotspot is running") : L"");
    add(m, ID_SETTINGS, b, 0);
    add(m, ID_SETTINGS, L"Settings...", 0);
    SetMenuDefaultItem(m, 1, TRUE);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    config_hotkey_text(g_cfg.hk_mod[HK_TOGGLE], g_cfg.hk_vk[HK_TOGGLE], hk);
    if (g_cfg.hk_vk[HK_TOGGLE]) _snwprintf(b, 160, L"Overlay open\t%ls", hk); else lstrcpyW(b, L"Overlay open");
    add(m, ID_VISIBLE, b, g_cfg.visible);
    sub = CreatePopupMenu();
    for (int i = 0; i < MODE_COUNT; i++) add(sub, ID_MODE + i, render_mode_name(i), g_cfg.mode == i);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, L"Mode");
    if (g_cfg.mode == MODE_PLAIN) add(m, ID_PLAIN_OPTS, L"Plain overlay options\x2026", 0);
    sub = CreatePopupMenu();
    for (int i = 0; i < render_theme_count(); i++) add(sub, ID_THEME + i, render_theme_name(i), g_cfg.theme == i);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, L"Theme");
    sub = CreatePopupMenu();
    static const wchar_t* pos[] = { L"Top left", L"Top right", L"Bottom left", L"Bottom right", L"Top centre" };
    for (int i = 0; i < 5; i++) add(sub, ID_POS + i, pos[i], g_cfg.corner == i);
    AppendMenuW(sub, MF_SEPARATOR, 0, NULL);
    add(sub, ID_MONITOR, L"Next monitor", 0);
    add(sub, ID_DRAG, g_cfg.locked ? L"Drag it to any spot\x2026" : L"Drag it now (right-click it to cancel)", g_cfg.corner == POS_CUSTOM || !g_cfg.locked);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, L"Position");
    sub = CreatePopupMenu();
    for (int i = 0; i < 6; i++) { _snwprintf(b, 96, L"%d%%", SIZES[i]); add(sub, ID_SIZE + i, b, eff_scale_pct() == SIZES[i]); }
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, g_cfg.mode == MODE_PLAIN ? L"Size (Plain overlay)" : L"Size");
    sub = CreatePopupMenu();
    for (int i = 0; i < 5; i++) { _snwprintf(b, 96, L"%d%%", OPACS[i]); add(sub, ID_OPAC + i, b, g_cfg.opacity_pct == OPACS[i]); }
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, L"Opacity");
    sub = CreatePopupMenu();
    for (int i = 0; i < 4; i++) { _snwprintf(b, 96, L"%.1f s", RATES[i] / 1000.0); add(sub, ID_RATE + i, b, g_cfg.interval_ms == RATES[i]); }
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, L"Refresh");
    sub = CreatePopupMenu();
    add(sub, ID_FPS, L"Show FPS (needs administrator)", g_cfg.show_fps);
    AppendMenuW(sub, MF_SEPARATOR, 0, NULL);
    {
        static int pm = -1; if (pm < 0) pm = fps_presentmon_ok();
        add(sub, ID_FPS_ENGINE + FPS_AUTO, pm ? L"Counter: automatic (Intel PresentMon)" : L"Counter: automatic (built-in; PresentMon.exe not found)", g_cfg.fps_engine == FPS_AUTO);
        add(sub, ID_FPS_ENGINE + FPS_PRESENTMON, L"Counter: Intel PresentMon", g_cfg.fps_engine == FPS_PRESENTMON);
        if (!pm) EnableMenuItem(sub, ID_FPS_ENGINE + FPS_PRESENTMON, MF_BYCOMMAND | MF_GRAYED);
        add(sub, ID_FPS_ENGINE + FPS_BUILTIN, L"Counter: built-in (lightest)", g_cfg.fps_engine == FPS_BUILTIN);
        AppendMenuW(sub, MF_SEPARATOR, 0, NULL);
        if (g_view.fps_ok) _snwprintf(b, 160, L"Counting %ls with %ls", g_view.fps_app, g_view.fps_src == FPSRC_PRESENTMON ? L"PresentMon" : L"the built-in counter");
        else lstrcpyW(b, !s_elevated ? L"Needs administrator" : g_view.fps_src ? L"No game is presenting frames" : L"Not counting (overlay closed, Basic mode or FPS off)");
        AppendMenuW(sub, MF_STRING | MF_GRAYED, 0, b);
        if (g_view.fps_src == FPSRC_BUILTIN && fps_presentmon_blocked())
            AppendMenuW(sub, MF_STRING | MF_GRAYED, 0, L"PresentMon is blocked by another program's stuck tracing session");
    }
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, L"FPS");
    add(m, ID_FAHR, L"Fahrenheit", g_cfg.fahrenheit);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);

    sub = CreatePopupMenu();
    add(sub, ID_G_ON, L"Guard enabled", g_cfg.guard.enabled);
    AppendMenuW(sub, MF_SEPARATOR, 0, NULL);
    add(sub, ID_G_ACT + 0, L"When unsafe: alarm only", g_cfg.guard.action == ACT_ALARM);
    add(sub, ID_G_ACT + 1, L"When unsafe: close GPU apps", g_cfg.guard.action == ACT_KILL);
    add(sub, ID_G_ACT + 2, L"When unsafe: close GPU apps, then sleep PC", g_cfg.guard.action == ACT_KILL_SLEEP);
    add(sub, ID_G_ACT + 3, L"When unsafe: close GPU apps, then shut down PC", g_cfg.guard.action == ACT_KILL_SHUTDOWN);
    AppendMenuW(sub, MF_SEPARATOR, 0, NULL);
    add(sub, ID_G_SOUND, L"Alarm sound", g_cfg.guard_sound);
    add(sub, ID_G_THROTTLE, L"Lower power limit while a warning stands (admin)", g_cfg.guard_throttle);
    AppendMenuW(sub, MF_SEPARATOR, 0, NULL);
    add(sub, ID_G_TEST, L"Test alarm (dry run, closes nothing)", 0);
    add(sub, ID_G_TARGETS, L"Show what the kill switch would close...", 0);
    add(sub, ID_G_RESET, L"Reset after a trip", 0);
    add(sub, ID_G_RELEARN, L"Relearn connector baseline (after reseating the cable)", 0);
    add(sub, ID_G_LOG, L"Open log", 0);
    AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, L"12V guard");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    add(m, ID_AUTOSTART, L"Start with Windows (protection from sign-in)", task_exists());
    add(m, ID_ELEVATE, L"Ask for administrator at launch", g_cfg.elevate);
    if (!s_elevated) add(m, ID_ADMIN_NOW, L"Restart as administrator now", 0);
    add(m, ID_HELP, L"Status and hotkeys...", 0);
    add(m, ID_EXIT, L"Exit (turns 12V protection off)", 0);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | MF_DISABLED, 0, APP_CREDIT);

    POINT p; GetCursorPos(&p);
    SetForegroundWindow(g_msg);
    TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, p.x, p.y, 0, g_msg, NULL);
    PostMessageW(g_msg, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static void show_help(void) {
    const Snapshot* s = &g_view; wchar_t t[2200], hk[HK_COUNT][64];
    for (int i = 0; i < HK_COUNT; i++) {
        hk[i][0] = 0;
        if (!g_cfg.hk_vk[i]) { lstrcpyW(hk[i], L"(none)"); continue; }
        if (g_cfg.hk_mod[i] & MOD_CONTROL) lstrcatW(hk[i], L"Ctrl+");
        if (g_cfg.hk_mod[i] & MOD_ALT) lstrcatW(hk[i], L"Alt+");
        if (g_cfg.hk_mod[i] & MOD_SHIFT) lstrcatW(hk[i], L"Shift+");
        if (g_cfg.hk_mod[i] & MOD_WIN) lstrcatW(hk[i], L"Win+");
        wchar_t k[8];
        if (g_cfg.hk_vk[i] >= VK_F1 && g_cfg.hk_vk[i] <= VK_F24) _snwprintf(k, 8, L"F%u", g_cfg.hk_vk[i] - VK_F1 + 1); else { k[0] = (wchar_t)g_cfg.hk_vk[i]; k[1] = 0; }
        lstrcatW(hk[i], k);
    }
    wchar_t hot[160];
    if (VALID(s->hotspot)) _snwprintf(hot, 160, L"%.1f \xB0" L"C, read through %ls", s->hotspot, src_name(s->hot_src));
    else if (s->is_blackwell) _snwprintf(hot, 160, L"not available: %ls (showing core temperature)", pio_text(s->pio_status));
    else lstrcpyW(hot, L"not reported by this card (showing core temperature)");
    wchar_t rail[200];
    if (s->rail_fresh) _snwprintf(rail, 200, L"%.2f V from %ls; healthy-path baseline %.1f m\x3A9", s->rail_v, src_name(s->rail_src), s->g_res_base);
    else lstrcpyW(rail, L"not reported by the card right now; the guard is working from connector power");
    _snwprintf(t, 2200,
        L"%hs\nRunning as administrator: %ls\n\n"
        L"Hotspot: %ls\n"
        L"12V rail: %ls\n"
        L"Board power: %.0f W (limit %.0f W)\n\n"
        L"Guard trips at: rail below %.2f V under load, connector drop over %.2f V, path resistance %.1fx baseline, or more than %.0f W sustained. "
        L"It warns earlier at %.2f V / %.2f V / %.1fx / %.0f W.\n\n"
        L"Hotkeys\n"
        L"  %ls\tshow / hide\n  %ls\tnext mode\n  %ls\tnext theme\n  %ls\tnext position\n"
        L"  %ls\tPANIC: close whatever is loading the GPU\n  %ls\treset the guard after a trip\n\n"
        L"Software cannot see current per pin on most cards, so this is an early warning and a cut-off, not a guarantee. "
        L"Keep the 16-pin plug fully seated and unbent.\n\n"
        APP_CREDIT L"\n"
        L"Open source under the MIT License: github.com/VersaceWaterfall/hotspot\n"
        L"Includes Nvidia.bin from PawnIO.Modules (CapFrameX, Blacktempel; LGPL-2.1-or-later, github.com/namazso/PawnIO.Modules) "
        L"and the unmodified PawnIO driver installer by namazso (pawnio.eu). FPS is measured by Intel PresentMon (MIT), shipped unmodified.",
        s->gpu_name, s_elevated ? L"yes" : L"no", hot, rail, s->power_w, s->limit_w,
        g_cfg.guard.v_trip, g_cfg.guard.drop_trip, g_cfg.guard.r_trip_ratio, g_cfg.guard.pw_trip,
        g_cfg.guard.v_warn, g_cfg.guard.drop_warn, g_cfg.guard.r_warn_ratio, g_cfg.guard.pw_warn,
        hk[0], hk[1], hk[2], hk[3], hk[4], hk[5]);
    t[2199] = 0;
    MessageBoxW(g_msg, t, APP_NAME L" " APP_VERSION, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
}

static void show_targets(void) {
    KillReport rep; wchar_t t[1400]; int n;
    HCURSOR old = SetCursor(LoadCursorW(NULL, IDC_WAIT));
    act_kill_gpu_load(10.0f, 1, g_cfg.exclude, &rep);
    SetCursor(old);
    n = _snwprintf(t, 1400, rep.n ? L"If the guard tripped right now it would close:\n\n" : L"Nothing is loading the GPU enough to be closed right now (threshold: 10 %% GPU).\n");
    for (int i = 0; i < rep.n && n > 0 && n < 1200; i++) {
        if (rep.util[i] >= 0) n += _snwprintf(t + n, 1400 - n, L"    %ls   (pid %u, GPU %.0f %%)\n", rep.name[i], rep.pid[i], rep.util[i]);
        else n += _snwprintf(t + n, 1400 - n, L"    %ls   (pid %u, foreground window: Windows GPU counters unavailable)\n", rep.name[i], rep.pid[i]);
    }
    if (n > 0 && n < 1150) _snwprintf(t + n, 1400 - n, L"\nThe desktop, the NVIDIA driver helpers and this overlay are never closed. Add more names to NeverClose= in hotspot.ini (separate with ;).");
    t[1399] = 0;
    MessageBoxW(g_msg, t, APP_NAME L" - kill switch targets", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
}

static void settings_open(void);

static void on_command(int id) {
    int save = 1;
    if (id >= ID_MODE && id < ID_MODE + MODE_COUNT) g_cfg.mode = id - ID_MODE;
    if (id >= ID_FPS_ENGINE && id < ID_FPS_ENGINE + FPS_ENGINE_COUNT) g_cfg.fps_engine = id - ID_FPS_ENGINE;
    else if (id >= ID_THEME && id < ID_THEME + render_theme_count()) g_cfg.theme = id - ID_THEME;
    else if (id >= ID_POS && id < ID_POS + 5) g_cfg.corner = id - ID_POS;
    else if (id >= ID_SIZE && id < ID_SIZE + 6) { if (g_cfg.mode == MODE_PLAIN) g_cfg.plain_scale_pct = SIZES[id - ID_SIZE]; else g_cfg.scale_pct = SIZES[id - ID_SIZE]; }
    else if (id >= ID_PLAIN_ROW && id < ID_PLAIN_ROW + PR_COUNT) {
        int r = id - ID_PLAIN_ROW;
        // FPS is off for every mode: ticking it here means "I want it", so it comes on
        if ((r == PR_FPS || r == PR_LOW) && !g_cfg.show_fps) { g_cfg.show_fps = 1; g_cfg.plain_hide &= ~(1u << r); }
        else g_cfg.plain_hide ^= 1u << r;
        if (g_wake) SetEvent(g_wake);
    }
    else if (id >= ID_OPAC && id < ID_OPAC + 5) g_cfg.opacity_pct = OPACS[id - ID_OPAC];
    else if (id >= ID_RATE && id < ID_RATE + 4) g_cfg.interval_ms = RATES[id - ID_RATE];
    else if (id >= ID_G_ACT && id < ID_G_ACT + ACT_COUNT) g_cfg.guard.action = id - ID_G_ACT;
    else switch (id) {
    case ID_VISIBLE:
        g_cfg.visible = !g_cfg.visible;
        if (g_cfg.visible) { s_open_t0 = now_s(); if (g_wake) SetEvent(g_wake); }      // draw what we have now, fresh numbers follow
        else if (!g_cfg.tip_hidden) {
            g_cfg.tip_hidden = 1;
            balloon(L"Overlay closed. Protection is still on.", L"The 12V cable guard keeps running in the tray. Use your shortcut or the tray icon to open the overlay again.", NIIF_INFO);
        }
        break;
    case ID_SETTINGS:  settings_open(); save = 0; break;
    case ID_FPS:       g_cfg.show_fps = !g_cfg.show_fps; break;
    case ID_FAHR:      g_cfg.fahrenheit = !g_cfg.fahrenheit; break;
    case ID_DRAG:      if (s_dragging) drag_end(); else move_mode(g_cfg.locked); save = 0; break;
    case ID_PLAIN_OPTS: plainopt_open(); save = 0; break;
    case ID_PLAIN_ALL: g_cfg.plain_hide = 0; if (g_wake) SetEvent(g_wake); break;
    case ID_PLAIN_APPLY: break;
    case ID_MONITOR:
        g_cfg.monitor = (g_cfg.monitor + 1) % (s_nmons > 0 ? s_nmons : 1);
        if (g_cfg.corner == POS_CUSTOM) g_cfg.corner = POS_TR;
        break;
    case ID_G_ON:      g_cfg.guard.enabled = !g_cfg.guard.enabled; logf_(L"protection %ls by user", g_cfg.guard.enabled ? L"enabled" : L"DISABLED"); break;
    case ID_G_SOUND:   g_cfg.guard_sound = !g_cfg.guard_sound; break;
    case ID_G_THROTTLE: g_cfg.guard_throttle = !g_cfg.guard_throttle; break;
    case ID_G_TEST:    InterlockedExchange(&g_cmd_sim, 1); save = 0; break;
    case ID_G_TARGETS: show_targets(); save = 0; break;
    case ID_G_RESET:   InterlockedExchange(&g_cmd_ack, 1); save = 0; break;
    case ID_G_RELEARN: InterlockedExchange(&g_cmd_relearn, 1); save = 0; break;
    case ID_G_LOG:     ShellExecuteW(NULL, L"open", L"notepad.exe", s_log, NULL, SW_SHOWNORMAL); save = 0; break;
    case ID_ELEVATE:   g_cfg.elevate = !g_cfg.elevate; break;
    case ID_AUTOSTART: {
        int want = !task_exists();
        if (s_elevated) { if (want) task_install(); else task_remove(); }
        else run_elevated(want ? L"--install-task" : L"--remove-task", 1);
        s_task_cached = -1; save = 0; break; }
    case ID_ADMIN_NOW:
        config_save(&g_cfg, s_ini);
        if (g_mutex) { CloseHandle(g_mutex); g_mutex = NULL; }
        if (run_elevated(L"--elevated", 0)) { DestroyWindow(g_msg); return; }
        g_mutex = CreateMutexW(NULL, TRUE, MUTEX_NAME); save = 0; break;
    case ID_HELP:      show_help(); save = 0; break;
    case ID_EXIT:      if (g_set) DestroyWindow(g_set); if (g_popt) DestroyWindow(g_popt); DestroyWindow(g_msg); return;
    default: save = 0; break;
    }
    prot_refresh();
    present(1);
    if (s_open_t0 > 0) { logf_(L"overlay opened in %.1f ms", (now_s() - s_open_t0) * 1000.0); s_open_t0 = 0; }
    tray_update(1);
    settings_refresh();
    if (g_popt && g_cfg.mode != MODE_PLAIN) DestroyWindow(g_popt);      // its options belong to Plain mode only
    plainopt_refresh();
    if (save) PostMessageW(g_msg, WM_APP_SAVECFG, 0, 0);      // the screen first, the disk after
}

// -------------------------------------------------------------- settings ----
// A real window only while it is open: nothing is allocated or drawn otherwise.
static HDC s_sdc; static HBITMAP s_sbmp, s_sold; static void* s_sbits; static int s_sw, s_sh;
static float s_sscale = 1.0f;

static void settings_sync(void) {
    wchar_t raw[64]; int n = 0;
    s_ui.autostart = task_exists();
    s_ui.driver_missing = g_view.is_blackwell && g_view.pio_status == PIO_NO_DRIVER;
    s_ui.counters_ok = g_counters_ok;
    if (!g_cfg.hk_vk[HK_TOGGLE]) { lstrcpyW(s_ui.hotkey, L"No shortcut: click to set one"); return; }
    config_hotkey_text(g_cfg.hk_mod[HK_TOGGLE], g_cfg.hk_vk[HK_TOGGLE], raw);
    for (const wchar_t* q = raw; *q && n < 58; q++) {            // "Ctrl+Alt+H" -> "Ctrl + Alt + H"
        if (*q == L'+') { s_ui.hotkey[n++] = L' '; s_ui.hotkey[n++] = L'+'; s_ui.hotkey[n++] = L' '; }
        else s_ui.hotkey[n++] = *q;
    }
    s_ui.hotkey[n] = 0;
}
static void settings_refresh(void) {
    if (!g_set) return;
    settings_sync();
    InvalidateRect(g_set, NULL, FALSE);
}
static void settings_record(int on) {
    s_ui.recording = on;
    if (on) { for (int i = 0; i < HK_COUNT; i++) UnregisterHotKey(g_msg, 100 + i); SetFocus(g_set); }   // so the old combo can be pressed
    else register_hotkeys();
}
static void settings_key(UINT vk) {
    if (vk == VK_ESCAPE) { settings_record(0); return; }
    if (vk == VK_BACK || vk == VK_DELETE) {
        g_cfg.hk_vk[HK_TOGGLE] = 0; g_cfg.hk_mod[HK_TOGGLE] = 0;
        settings_record(0); PostMessageW(g_msg, WM_APP_SAVECFG, 0, 0); return;
    }
    if (vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN || (vk >= VK_LSHIFT && vk <= VK_RMENU)) return;
    UINT mod = 0;
    if (GetKeyState(VK_CONTROL) < 0) mod |= MOD_CONTROL;
    if (GetKeyState(VK_MENU) < 0) mod |= MOD_ALT;
    if (GetKeyState(VK_SHIFT) < 0) mod |= MOD_SHIFT;
    if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) mod |= MOD_WIN;
    int fkey = vk >= VK_F1 && vk <= VK_F24, alnum = (vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9');
    if (!fkey && !alnum) { lstrcpyW(s_ui.note, L"Use a letter, a number or an F-key, with Ctrl, Alt or Win."); return; }
    if (!fkey && !(mod & (MOD_CONTROL | MOD_ALT | MOD_WIN))) { lstrcpyW(s_ui.note, L"Add Ctrl, Alt or Win so ordinary typing cannot trigger it."); return; }
    for (int i = 0; i < HK_COUNT; i++)
        if (i != HK_TOGGLE && g_cfg.hk_vk[i] == vk && g_cfg.hk_mod[i] == mod) { lstrcpyW(s_ui.note, L"Hotspot already uses that combination for something else."); return; }
    if (!RegisterHotKey(g_msg, 100 + HK_TOGGLE, mod | MOD_NOREPEAT, vk)) { lstrcpyW(s_ui.note, L"Another program already owns that shortcut. Try a different one."); return; }
    UnregisterHotKey(g_msg, 100 + HK_TOGGLE);
    g_cfg.hk_mod[HK_TOGGLE] = mod; g_cfg.hk_vk[HK_TOGGLE] = vk;
    s_ui.note[0] = 0;
    settings_record(0);
    PostMessageW(g_msg, WM_APP_SAVECFG, 0, 0);
}
static int settings_hit(int x, int y) {
    for (int i = s_ui.nhits - 1; i >= 0; i--) {
        const HitRect* r = &s_ui.hits[i];
        if (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h) return r->id;
    }
    return 0;
}
// Puts "Hotspot overlay" on the desktop: a double-click (or a key assigned to it in its Properties) opens or closes the overlay.
static int desktop_shortcut(void) {
    wchar_t desk[MAX_PATH], lnk[MAX_PATH];
    if (!SHGetSpecialFolderPathW(NULL, desk, CSIDL_DESKTOPDIRECTORY, FALSE)) return 0;
    _snwprintf(lnk, MAX_PATH, L"%ls\\Hotspot overlay.lnk", desk); lnk[MAX_PATH - 1] = 0;
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    int ok = 0; IShellLinkW* sl = NULL; IPersistFile* pf = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void**)&sl)) && sl) {
        IShellLinkW_SetPath(sl, s_exe);
        IShellLinkW_SetArguments(sl, L"--toggle");
        IShellLinkW_SetWorkingDirectory(sl, g_dir);
        IShellLinkW_SetDescription(sl, L"Open or close the Hotspot overlay");
        if (!LoadIconW(s_inst, MAKEINTRESOURCEW(1))) {          // no icon inside the exe: give the shortcut its own
            wchar_t ico[MAX_PATH]; _snwprintf(ico, MAX_PATH, L"%lshotspot.ico", g_data); ico[MAX_PATH - 1] = 0;
            if (GetFileAttributesW(ico) != INVALID_FILE_ATTRIBUTES || render_save_ico(ico)) IShellLinkW_SetIconLocation(sl, ico, 0);
        }
        if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void**)&pf)) && pf) {
            ok = SUCCEEDED(IPersistFile_Save(pf, lnk, TRUE));
            IPersistFile_Release(pf);
        }
        IShellLinkW_Release(sl);
    }
    if (SUCCEEDED(init)) CoUninitialize();
    logf_(L"desktop shortcut %ls", ok ? L"created" : L"could not be created");
    return ok;
}

static void driver_install(void) {
    HCURSOR old = SetCursor(LoadCursorW(NULL, IDC_WAIT));
    int rc = sensors_driver_install();
    SetCursor(old);
    if (rc > 0) { lstrcpyW(s_ui.note, rc == 2 ? L"Sensor driver installed. Restart Windows to finish." : L"Sensor driver installed."); s_ui.note_ok = 1; if (g_wake) SetEvent(g_wake); }
    else lstrcpyW(s_ui.note, L"The sensor driver was not installed. Details are in hotspot.log.");
}
static void settings_click(int id) {
    if (s_ui.recording && id != SX_HOTKEY) settings_record(0);
    s_ui.note[0] = 0; s_ui.note_ok = 0;
    if (id >= SX_THEME && id < SX_THEME + render_theme_count()) on_command(ID_THEME + id - SX_THEME);
    else if (id >= SX_MODE && id < SX_MODE + MODE_COUNT) on_command(ID_MODE + id - SX_MODE);
    else if (id >= SX_ACT && id < SX_ACT + ACT_COUNT) { if (!g_cfg.guard.enabled) on_command(ID_G_ON); on_command(ID_G_ACT + id - SX_ACT); }
    else switch (id) {
    case SX_AUTOSTART: { HCURSOR old = SetCursor(LoadCursorW(NULL, IDC_WAIT)); on_command(ID_AUTOSTART); SetCursor(old); } break;
    case SX_HOTKEY:    settings_record(!s_ui.recording); break;
    case SX_GUARD:     on_command(ID_G_ON); break;
    case SX_TEST:      on_command(ID_G_TEST); break;
    case SX_TARGETS:   on_command(ID_G_TARGETS); break;
    case SX_SHOW:      on_command(ID_VISIBLE); break;
    case SX_MOVE:
        on_command(ID_DRAG);
        if (!g_cfg.locked) { lstrcpyW(s_ui.note, L"Drag the overlay to any spot on any screen. It locks in place when you let go."); s_ui.note_ok = 1; }
        break;
    case SX_DRIVER:    driver_install(); break;
    case SX_DESKTOP:   lstrcpyW(s_ui.note, desktop_shortcut() ? L"\"Hotspot overlay\" is on your desktop: open it to show or hide the overlay." : L"The desktop shortcut could not be created."); s_ui.note_ok = 1; break;
    }
    settings_refresh();
}
static int settings_surface(int w, int h) {
    if (s_sbits && w == s_sw && h == s_sh) return 1;
    if (!s_sdc) s_sdc = CreateCompatibleDC(NULL);
    if (s_sbmp) { SelectObject(s_sdc, s_sold); DeleteObject(s_sbmp); s_sbmp = NULL; s_sbits = NULL; }
    BITMAPINFO bi; ZeroMemory(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    s_sbmp = CreateDIBSection(s_sdc, &bi, DIB_RGB_COLORS, &s_sbits, NULL, 0);
    if (!s_sbmp) return 0;
    s_sold = (HBITMAP)SelectObject(s_sdc, s_sbmp);
    s_sw = w; s_sh = h;
    return 1;
}
static LRESULT CALLBACK setproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT cr; GetClientRect(h, &cr);
        if (cr.right > 0 && cr.bottom > 0 && settings_surface(cr.right, cr.bottom)) {
            Snapshot v = g_view; v.prot = protection_state();
            render_settings(s_sbits, cr.right, cr.bottom, &g_cfg, &v, &s_ui, s_sscale);
            BitBlt(dc, 0, 0, cr.right, cr.bottom, s_sdc, 0, 0, SRCCOPY);
        }
        EndPaint(h, &ps);
        return 0; }
    case WM_MOUSEMOVE: {
        int id = settings_hit((short)LOWORD(l), (short)HIWORD(l));
        if (id != s_ui.hover) { s_ui.hover = id; InvalidateRect(h, NULL, FALSE); }
        TRACKMOUSEEVENT tme = { sizeof tme, TME_LEAVE, h, 0 }; TrackMouseEvent(&tme);
        return 0; }
    case WM_MOUSELEAVE: if (s_ui.hover) { s_ui.hover = 0; InvalidateRect(h, NULL, FALSE); } return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) { SetCursor(LoadCursorW(NULL, s_ui.hover ? IDC_HAND : IDC_ARROW)); return TRUE; }
        break;
    case WM_LBUTTONDOWN: settings_click(settings_hit((short)LOWORD(l), (short)HIWORD(l))); return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (s_ui.recording) { settings_key((UINT)w); settings_refresh(); return 0; }
        if (w == VK_ESCAPE) { DestroyWindow(h); return 0; }
        break;
    case WM_SYSCHAR: if (s_ui.recording) return 0; break;       // no menu beep while Alt combos are recorded
    case WM_KILLFOCUS: if (s_ui.recording) { settings_record(0); InvalidateRect(h, NULL, FALSE); } break;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY:
        if (s_ui.recording) settings_record(0);
        if (s_sbmp) { SelectObject(s_sdc, s_sold); DeleteObject(s_sbmp); s_sbmp = NULL; s_sbits = NULL; }
        if (s_sdc) { DeleteDC(s_sdc); s_sdc = NULL; }
        ZeroMemory(&s_ui, sizeof s_ui);
        g_set = NULL; InterlockedExchange(&g_settings_open, 0);
        SetTimer(g_msg, TIMER_TRIM, 3000, NULL);                 // hand the window's memory back
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static void settings_open(void) {
    if (g_set) { ShowWindow(g_set, SW_RESTORE); SetForegroundWindow(g_set); return; }
    static int registered;
    if (!registered) {
        WNDCLASSEXW wc; ZeroMemory(&wc, sizeof wc);
        wc.cbSize = sizeof wc; wc.lpfnWndProc = setproc; wc.hInstance = s_inst; wc.lpszClassName = L"HotspotSettingsWnd";
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.hIcon = LoadIconW(s_inst, MAKEINTRESOURCEW(1));       // only the lean build carries an icon resource
        if (wc.hIcon) wc.hIconSm = wc.hIcon;
        else { wc.hIcon = render_app_icon(GetSystemMetrics(SM_CXICON)); wc.hIconSm = render_app_icon(GetSystemMetrics(SM_CXSMICON)); }
        RegisterClassExW(&wc); registered = 1;
    }
    POINT cp; GetCursorPos(&cp);
    HMONITOR mon = MonitorFromPoint(cp, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi; mi.cbSize = sizeof mi; GetMonitorInfoW(mon, &mi);
    UINT dx = 96, dy = 96;
    if (pGetDpiForMonitor) pGetDpiForMonitor(mon, 0, &dx, &dy);
    float sc = dx / 96.0f, room = ((mi.rcWork.bottom - mi.rcWork.top) - 64.0f * sc) / SETTINGS_H;
    if (sc > room) sc = room;                                    // always fits the screen it opens on
    if (sc < 0.6f) sc = 0.6f;
    s_sscale = sc;
    int cw = (int)(SETTINGS_W * sc + 0.5f), ch = (int)(SETTINGS_H * sc + 0.5f);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    g_set = CreateWindowExW(0, L"HotspotSettingsWnd", L"Hotspot settings", style, 0, 0, cw + 16, ch + 40, NULL, NULL, s_inst, NULL);
    if (!g_set) return;
    RECT wr, cr; GetWindowRect(g_set, &wr); GetClientRect(g_set, &cr);
    int ww = (wr.right - wr.left) + (cw - cr.right), wh = (wr.bottom - wr.top) + (ch - cr.bottom);
    SetWindowPos(g_set, NULL, (mi.rcWork.left + mi.rcWork.right - ww) / 2, (mi.rcWork.top + mi.rcWork.bottom - wh) / 2, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
    HMODULE dwm = LoadLibraryExW(L"dwmapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HRESULT (WINAPI *setattr)(HWND, DWORD, const void*, DWORD) = dwm ? (void*)GetProcAddress(dwm, "DwmSetWindowAttribute") : NULL;
    BOOL dark = TRUE;
    if (setattr) setattr(g_set, 20 /* dark title bar */, &dark, sizeof dark);
    settings_sync();
    InterlockedExchange(&g_settings_open, 1);
    if (g_wake) SetEvent(g_wake);
    ShowWindow(g_set, SW_SHOW);
    SetForegroundWindow(g_set);
}

// ------------------------------------------------------- Plain options ------
// The panel behind the cog in the Plain overlay: which readings it shows, and its size. Like the settings window
// it is a real window only while it is open.
static SettingsUI s_pui;
static HDC s_pdc; static HBITMAP s_pbmp, s_pold; static void* s_pbits; static int s_pw, s_ph, s_pslide;
static float s_pscale = 1.0f;

static void plainopt_refresh(void) { if (g_popt) InvalidateRect(g_popt, NULL, FALSE); }
static int plainopt_hit(int x, int y) {
    for (int i = s_pui.nhits - 1; i >= 0; i--) {
        const HitRect* r = &s_pui.hits[i];
        if (x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h) return r->id;
    }
    return 0;
}
static void plainopt_size(int pct) {
    if (pct < PLAIN_SCALE_MIN) pct = PLAIN_SCALE_MIN;
    if (pct > PLAIN_SCALE_MAX) pct = PLAIN_SCALE_MAX;
    if (pct == g_cfg.plain_scale_pct) return;
    g_cfg.plain_scale_pct = pct;
    present(1); plainopt_refresh();                             // the overlay follows the slider as it moves; the file is written on release
}
static void plainopt_slide(int x) {
    if (s_pui.slider_w <= 0) return;
    float f = (x - s_pui.slider_x) / s_pui.slider_w;
    plainopt_size(PLAIN_SCALE_MIN + (int)floorf(f * (PLAIN_SCALE_MAX - PLAIN_SCALE_MIN) / 5.0f + 0.5f) * 5);
}
static void plainopt_click(int id) {
    if (id >= PX_ROW && id < PX_ROW + PR_COUNT) on_command(ID_PLAIN_ROW + id - PX_ROW);
    else switch (id) {
    case PX_ALL:       on_command(ID_PLAIN_ALL); break;
    case PX_SIZE_DOWN: plainopt_size(g_cfg.plain_scale_pct - 5); on_command(ID_PLAIN_APPLY); break;
    case PX_SIZE_UP:   plainopt_size(g_cfg.plain_scale_pct + 5); on_command(ID_PLAIN_APPLY); break;
    case PX_MOVE:      on_command(ID_DRAG); break;
    case PX_SETTINGS:  settings_open(); break;
    }
}
static LRESULT CALLBACK plainproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT cr; GetClientRect(h, &cr);
        if (cr.right > 0 && cr.bottom > 0) {
            if (!s_pbits || cr.right != s_pw || cr.bottom != s_ph) {
                if (!s_pdc) s_pdc = CreateCompatibleDC(NULL);
                if (s_pbmp) { SelectObject(s_pdc, s_pold); DeleteObject(s_pbmp); s_pbmp = NULL; s_pbits = NULL; }
                BITMAPINFO bi; ZeroMemory(&bi, sizeof bi);
                bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = cr.right; bi.bmiHeader.biHeight = -cr.bottom;
                bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
                s_pbmp = CreateDIBSection(s_pdc, &bi, DIB_RGB_COLORS, &s_pbits, NULL, 0);
                if (s_pbmp) { s_pold = (HBITMAP)SelectObject(s_pdc, s_pbmp); s_pw = cr.right; s_ph = cr.bottom; } else s_pbits = NULL;
            }
            if (s_pbits) {
                Snapshot v = g_view; v.prot = protection_state();
                render_plain_options(s_pbits, s_pw, s_ph, &g_cfg, &v, &s_pui, s_pscale);
                BitBlt(dc, 0, 0, s_pw, s_ph, s_pdc, 0, 0, SRCCOPY);
            }
        }
        EndPaint(h, &ps);
        return 0; }
    case WM_MOUSEMOVE: {
        int x = (short)LOWORD(l), y = (short)HIWORD(l);
        if (s_pslide) { plainopt_slide(x); return 0; }
        int id = plainopt_hit(x, y);
        if (id != s_pui.hover) { s_pui.hover = id; InvalidateRect(h, NULL, FALSE); }
        TRACKMOUSEEVENT tme = { sizeof tme, TME_LEAVE, h, 0 }; TrackMouseEvent(&tme);
        return 0; }
    case WM_MOUSELEAVE: if (s_pui.hover && !s_pslide) { s_pui.hover = 0; InvalidateRect(h, NULL, FALSE); } return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) { SetCursor(LoadCursorW(NULL, s_pui.hover ? IDC_HAND : IDC_ARROW)); return TRUE; }
        break;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        int x = (short)LOWORD(l), id = plainopt_hit(x, (short)HIWORD(l));
        if (id == PX_SLIDER) { s_pslide = 1; SetCapture(h); plainopt_slide(x); }
        else plainopt_click(id);
        return 0; }
    case WM_LBUTTONUP: case WM_CAPTURECHANGED:
        if (s_pslide) {
            s_pslide = 0;
            if (m == WM_LBUTTONUP) ReleaseCapture();
            on_command(ID_PLAIN_APPLY);
        }
        return 0;
    case WM_MOUSEWHEEL: plainopt_size(g_cfg.plain_scale_pct + ((short)HIWORD(w) > 0 ? 5 : -5)); on_command(ID_PLAIN_APPLY); return 0;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { DestroyWindow(h); return 0; }
        break;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY:
        if (s_pbmp) { SelectObject(s_pdc, s_pold); DeleteObject(s_pbmp); s_pbmp = NULL; s_pbits = NULL; }
        if (s_pdc) { DeleteDC(s_pdc); s_pdc = NULL; }
        ZeroMemory(&s_pui, sizeof s_pui); s_pslide = 0;
        g_popt = NULL;
        SetTimer(g_msg, TIMER_TRIM, 3000, NULL);                 // hand the window's memory back
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
// The cog opens it; pressing the cog again while it is in front closes it.
static void plainopt_open(void) {
    if (g_popt) {
        if (GetForegroundWindow() == g_popt) DestroyWindow(g_popt);
        else { ShowWindow(g_popt, SW_RESTORE); SetForegroundWindow(g_popt); }
        return;
    }
    if (g_cfg.mode != MODE_PLAIN) return;
    static int registered;
    if (!registered) {
        WNDCLASSEXW wc; ZeroMemory(&wc, sizeof wc);
        wc.cbSize = sizeof wc; wc.lpfnWndProc = plainproc; wc.hInstance = s_inst; wc.lpszClassName = L"HotspotPlainOptionsWnd";
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW); wc.style = CS_DBLCLKS;
        wc.hIcon = LoadIconW(s_inst, MAKEINTRESOURCEW(1));       // only the lean build carries an icon resource
        if (wc.hIcon) wc.hIconSm = wc.hIcon;
        else { wc.hIcon = render_app_icon(GetSystemMetrics(SM_CXICON)); wc.hIconSm = render_app_icon(GetSystemMetrics(SM_CXSMICON)); }
        RegisterClassExW(&wc); registered = 1;
    }
    RECT o; POINT cp; GetCursorPos(&cp);
    if (!g_ovl || !IsWindowVisible(g_ovl) || !GetWindowRect(g_ovl, &o)) { o.left = o.right = cp.x; o.top = o.bottom = cp.y; }
    HMONITOR mon = MonitorFromRect(&o, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi; mi.cbSize = sizeof mi; GetMonitorInfoW(mon, &mi);
    UINT dx = 96, dy = 96;
    if (pGetDpiForMonitor) pGetDpiForMonitor(mon, 0, &dx, &dy);
    float sc = dx / 96.0f, room = ((mi.rcWork.bottom - mi.rcWork.top) - 64.0f * sc) / PLAINOPT_H;
    if (sc > room) sc = room;                                    // always fits the screen it opens on
    if (sc < 0.6f) sc = 0.6f;
    s_pscale = sc;
    int cw = (int)(PLAINOPT_W * sc + 0.5f), ch = (int)(PLAINOPT_H * sc + 0.5f);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    g_popt = CreateWindowExW(0, L"HotspotPlainOptionsWnd", L"Hotspot \x2013 Plain overlay", style, 0, 0, cw + 16, ch + 40, NULL, NULL, s_inst, NULL);
    if (!g_popt) return;
    RECT wr, cr; GetWindowRect(g_popt, &wr); GetClientRect(g_popt, &cr);
    int ww = (wr.right - wr.left) + (cw - cr.right), wh = (wr.bottom - wr.top) + (ch - cr.bottom), gap = (int)(14 * sc);
    // beside the overlay, on the side that has the room, never on top of it
    int x = (o.left + o.right) / 2 > (mi.rcWork.left + mi.rcWork.right) / 2 ? o.left - gap - ww : o.right + gap, y = o.top;
    if (x + ww > mi.rcWork.right) x = mi.rcWork.right - ww;
    if (x < mi.rcWork.left) x = mi.rcWork.left;
    if (y + wh > mi.rcWork.bottom) y = mi.rcWork.bottom - wh;
    if (y < mi.rcWork.top) y = mi.rcWork.top;
    SetWindowPos(g_popt, NULL, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
    HMODULE dwm = LoadLibraryExW(L"dwmapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HRESULT (WINAPI *setattr)(HWND, DWORD, const void*, DWORD) = dwm ? (void*)GetProcAddress(dwm, "DwmSetWindowAttribute") : NULL;
    BOOL dark = TRUE;
    if (setattr) setattr(g_popt, 20 /* dark title bar */, &dark, sizeof dark);
    ShowWindow(g_popt, SW_SHOW);
    SetForegroundWindow(g_popt);
}

// ------------------------------------------------------------ window proc ---
static void alarm_tick(void) {
    static int n;
    const Snapshot* s = &g_view;
    s_blink = !s_blink; n++;
    if (g_cfg.guard_sound && s->g_enabled) {
        if (s->g_state == GS_WARN && n % 8 == 0) Beep(1150, 90);
        else if ((s->g_state == GS_VERIFY1 || s->g_state == GS_VERIFY2) && n % 2 == 0) Beep(2300, 130);
        else if (s->g_state == GS_LATCHED && n % 10 == 0 && n < 150) Beep(1700, 160);
    }
    if (s->g_state == GS_OK) n = 0;
    present(1);
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_APP_UPDATE: {
        AcquireSRWLockShared(&g_lock); g_view = g_shared; ReleaseSRWLockShared(&g_lock);
        int alarm = g_view.g_enabled && g_view.g_state != GS_OK;
        static int timer_on;
        if (alarm && !timer_on) { SetTimer(g_msg, TIMER_BLINK, 400, NULL); timer_on = 1; }
        if (!alarm && timer_on) { KillTimer(g_msg, TIMER_BLINK); timer_on = 0; s_blink = 0; }
        if (alarm && !g_cfg.visible) { g_cfg.visible = 1; }          // an alarm always shows itself
        if (g_cfg.gear_hot) {                                        // the cog's highlight never outlives the mouse being on it
            POINT cp; RECT gr;
            if (!g_gear || !GetCursorPos(&cp) || !GetWindowRect(g_gear, &gr) || !PtInRect(&gr, cp)) { g_cfg.gear_hot = 0; s_gear_down = 0; }
        }
        prot_refresh();
        present(0); tray_update(0);
        if (g_set) InvalidateRect(g_set, NULL, FALSE);
        return 0; }
    case WM_APP_SAVECFG: config_save(&g_cfg, s_ini); return 0;
    case WM_APP_SETTINGS: settings_open(); return 0;
    case WM_TIMER:
        if (w == TIMER_BLINK) alarm_tick();
        else if (w == TIMER_MOVE) { if (!s_dragging) move_mode(0); }           // nobody dragged it: back to click-through
        else if (w == TIMER_TRIM) { KillTimer(h, TIMER_TRIM); SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1); }
        else if (w == TIMER_WATCH) {                 // independent of the guard thread: notices if that thread stops
            int p = protection_state();
            if (p != g_view.prot) {
                int lost = p == PROT_UNVERIFIED && g_view.prot != PROT_UNVERIFIED;
                if (lost) s_prot_lost = 1;
                prot_refresh();
                present(1); tray_update(1);
                if (g_set) InvalidateRect(g_set, NULL, FALSE);
                if (lost) { logf_(L"protection can no longer be verified (guard thread or power reading stopped)"); balloon(L"12V protection is not verified", L"Hotspot cannot confirm the cable guard is running. Restart Hotspot.", NIIF_WARNING); }
            }
        }
        return 0;
    case WM_HOTKEY:
        switch ((int)w - 100) {
        case HK_TOGGLE: on_command(ID_VISIBLE); break;
        case HK_MODE:   on_command(ID_MODE + (g_cfg.mode + 1) % MODE_COUNT); break;
        case HK_THEME:  on_command(ID_THEME + (g_cfg.theme + 1) % render_theme_count()); break;
        case HK_POS:    on_command(ID_POS + (g_cfg.corner >= 4 ? 0 : g_cfg.corner + 1)); break;
        case HK_PANIC:  InterlockedExchange(&g_cmd_panic, 1); Beep(2300, 120); break;
        case HK_RESET:  InterlockedExchange(&g_cmd_ack, 1); break;
        }
        return 0;
    case WM_APP_TRAY:
        if (LOWORD(l) == WM_LBUTTONDBLCLK) settings_open();
        else if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_LBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) show_menu();
        return 0;
    case WM_COMMAND: on_command(LOWORD(w)); return 0;
    // The overlay takes the mouse only in move mode; the Plain options button is a window of its own (see gear_sync).
    case WM_MOUSEACTIVATE: if (h != g_msg) return MA_NOACTIVATE; break;
    case WM_LBUTTONDOWN:
        if (h == g_ovl && !g_cfg.locked) { drag_begin(l); return 0; }
        if (g_gear && h == g_gear) { s_gear_down = 1; return 0; }
        break;
    case WM_MOUSEMOVE:
        if (h == g_ovl && s_dragging) { drag_move(l); return 0; }
        if (g_gear && h == g_gear && !g_cfg.gear_hot) {
            g_cfg.gear_hot = 1;
            TRACKMOUSEEVENT tme = { sizeof tme, TME_LEAVE, h, 0 }; TrackMouseEvent(&tme);
            present(1);
        }
        break;
    case WM_MOUSELEAVE: if (g_gear && h == g_gear) { s_gear_down = 0; if (g_cfg.gear_hot) { g_cfg.gear_hot = 0; present(1); } } break;
    case WM_LBUTTONUP:
        if (h == g_ovl && s_dragging) { drag_end(); return 0; }
        if (g_gear && h == g_gear && s_gear_down) { s_gear_down = 0; plainopt_open(); return 0; }
        break;
    case WM_RBUTTONUP: if (h == g_ovl && !g_cfg.locked && !s_dragging) { move_mode(0); return 0; } break;   // "leave it where it is"
    case WM_CAPTURECHANGED: if (h == g_ovl && s_dragging) drag_end(); break;
    case WM_SETCURSOR: if (g_gear && h == g_gear) { SetCursor(LoadCursorW(NULL, IDC_HAND)); return TRUE; } break;
    case WM_DISPLAYCHANGE: case WM_DPICHANGED: case WM_SETTINGCHANGE:
        if (h == g_msg) present(1);
        break;
    case WM_ENDSESSION: if (w) config_save(&g_cfg, s_ini); break;
    case WM_CLOSE: if (g_set) DestroyWindow(g_set); if (g_popt) DestroyWindow(g_popt); DestroyWindow(g_msg); return 0;   // either window closing ends the app cleanly
    case WM_DESTROY:
        if (h == g_msg) { Shell_NotifyIconW(NIM_DELETE, &s_nid); PostQuitMessage(0); }
        return 0;
    default:
        if (m == s_taskbar_created && s_taskbar_created) { Shell_NotifyIconW(NIM_ADD, &s_nid); tray_update(1); }
        else if (m == s_cmd_msg && s_cmd_msg && h == g_msg) {
            int v = (int)l;
            switch ((int)w) {
            case RC_TOGGLE:   on_command(ID_VISIBLE); break;
            case RC_MODE:     on_command(ID_MODE + (v < 0 || v >= MODE_COUNT ? (g_cfg.mode + 1) % MODE_COUNT : v)); break;
            case RC_THEME:    on_command(ID_THEME + (v < 0 || v >= render_theme_count() ? (g_cfg.theme + 1) % render_theme_count() : v)); break;
            case RC_POSITION: on_command(ID_POS + (g_cfg.corner >= 4 ? 0 : g_cfg.corner + 1)); break;
            case RC_SETTINGS: settings_open(); break;
            case RC_OPEN:     if (!g_cfg.visible) on_command(ID_VISIBLE); break;
            case RC_CLOSE:    if (g_cfg.visible) on_command(ID_VISIBLE); break;
            case RC_MOVE:     on_command(ID_DRAG); break;
            case RC_PLAIN_OPTIONS:
                if (g_cfg.mode != MODE_PLAIN) on_command(ID_MODE + MODE_PLAIN);
                if (!g_cfg.visible) on_command(ID_VISIBLE);
                if (!g_popt) plainopt_open();
                break;
            }
            return 0;
        }
        else if (m == s_cmd_admin_msg && s_cmd_admin_msg && h == g_msg) {
            switch ((int)w) {
            case RC_EXIT:        if (g_set) DestroyWindow(g_set); if (g_popt) DestroyWindow(g_popt); DestroyWindow(g_msg); break;
            case RC_TEST_ALARM:  InterlockedExchange(&g_cmd_sim, 1); break;
            case RC_RESET_GUARD: InterlockedExchange(&g_cmd_ack, 1); break;
            case RC_TEST_STALL:  InterlockedExchange(&g_cmd_stall, 1); break;      // freezes the guard thread for 6 s to prove the watchdog notices
            case RC_SNAPSHOT: {  // pictures of exactly what the app is drawing, for support and testing
                wchar_t p[MAX_PATH];
                _snwprintf(p, MAX_PATH, L"%lshotspot_overlay.png", g_data);
                if (g_cfg.visible && s_bits) { present(1); render_save_png(p, s_bits, s_w, s_h); } else DeleteFileW(p);
                _snwprintf(p, MAX_PATH, L"%lshotspot_settings.png", g_data);
                if (g_set) { InvalidateRect(g_set, NULL, FALSE); UpdateWindow(g_set); }
                if (g_set && s_sbits) { render_save_png(p, s_sbits, s_sw, s_sh); } else DeleteFileW(p);
                _snwprintf(p, MAX_PATH, L"%lshotspot_plain_options.png", g_data);
                if (g_popt) { InvalidateRect(g_popt, NULL, FALSE); UpdateWindow(g_popt); }
                if (g_popt && s_pbits) { render_save_png(p, s_pbits, s_pw, s_ph); } else DeleteFileW(p);
                {   RECT o = { 0, 0, 0, 0 }, gr = { 0, 0, 0, 0 }, pr = { 0, 0, 0, 0 };
                    if (g_ovl && IsWindowVisible(g_ovl)) GetWindowRect(g_ovl, &o);
                    if (g_gear) GetWindowRect(g_gear, &gr);
                    if (g_popt) GetWindowRect(g_popt, &pr);
                    logf_(L"snapshot: overlay at %ld,%ld size %ldx%ld, position %d (x %d y %d, right %d bottom %d), move mode %d, mode %d, Plain size %d%% hidden 0x%X, "
                          L"options button at %ld,%ld size %ldx%ld, options panel at %ld,%ld size %ldx%ld",
                          o.left, o.top, o.right - o.left, o.bottom - o.top, g_cfg.corner, g_cfg.x, g_cfg.y, g_cfg.anchor_r, g_cfg.anchor_b, !g_cfg.locked, g_cfg.mode,
                          g_cfg.plain_scale_pct, g_cfg.plain_hide, gr.left, gr.top, gr.right - gr.left, gr.bottom - gr.top, pr.left, pr.top, pr.right - pr.left, pr.bottom - pr.top);
                }
                logf_(L"snapshot: overlay %ls, settings %ls, protection state %d, shortcut vk 0x%02X mod 0x%X, start with Windows %d",
                      g_cfg.visible ? L"open" : L"closed", g_set ? L"open" : L"closed", protection_state(), g_cfg.hk_vk[HK_TOGGLE], g_cfg.hk_mod[HK_TOGGLE], task_exists());
                break; }
            }
            return 0;
        }
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

// ------------------------------------------------------------ CLI tools -----
static FILE* out_open(const wchar_t* path) { return _wfopen(path, L"w, ccs=UTF-8"); }

static int cli_dump(const wchar_t* path) {
    FILE* f = out_open(path); if (!f) return 2;
    Snapshot s; snap_init(&s);
    int ok = sensors_init(g_cfg.gpu);
    fwprintf(f, L"sensors_init=%d elevated=%d\n", ok, is_elevated());
    for (int i = 0; i < 3; i++) {
        sensors_fast(&s); sensors_slow(&s);
        fwprintf(f, L"\n-- sample %d --\n", i + 1);
        fwprintf(f, L"gpu            %hs (blackwell=%d nvapi=%d nvml=%d)\n", s.gpu_name, s.is_blackwell, s.nvapi_ok, s.nvml_ok);
        fwprintf(f, L"hotspot        %.2f C  source=%ls\n", s.hotspot, src_name(s.hot_src));
        fwprintf(f, L"pawnio         %ls   channels: %.2f %.2f %.2f %.2f %.2f %.2f\n", pio_text(s.pio_status), s.hs_ch[0], s.hs_ch[1], s.hs_ch[2], s.hs_ch[3], s.hs_ch[4], s.hs_ch[5]);
        fwprintf(f, L"core / memory  %.2f C / %.2f C\n", s.core, s.memjn);
        fwprintf(f, L"power          %.1f W inst, %.1f W avg; limit %.0f (min %.0f max %.0f default %.0f)\n", s.power_w, s.power_avg_w, s.limit_w, s.limit_min_w, s.limit_max_w, s.limit_def_w);
        fwprintf(f, L"rail           src=%ls fresh=%d  16-pin %.3f V %.1f W %.2f A   slot %.3f V %.1f W  pins=%d seq=%u\n", src_name(s.rail_src), s.rail_fresh, s.rail_v, s.rail_w, s.rail_a, s.slot_v, s.slot_w, s.pin_n, s.rail_seq);
        fwprintf(f, L"load %.0f %%   vram %.2f / %.1f GB   fan %.0f rpm %.0f %%   clock %.0f MHz   vcore %.1f mV\n", s.util, s.vram_used, s.vram_total, s.fan_rpm, s.fan_pct, s.clock_mhz, s.vcore_mv);
        fwprintf(f, L"clock reasons  ok=%d 0x%llx\n", s.clk_ok, (unsigned long long)s.clk_reasons);
        Sleep(700);
    }
    double t0 = now_s();
    for (int i = 0; i < 200; i++) sensors_fast(&s);
    double t1 = now_s();
    for (int i = 0; i < 50; i++) sensors_slow(&s);
    double t2 = now_s();
    fwprintf(f, L"\ncost: fast sample %.1f us, slow sample %.1f us\n", (t1 - t0) / 200 * 1e6, (t2 - t1) / 50 * 1e6);
    sensors_shutdown(); fclose(f);
    return 0;
}

// --rail-log <file> [--seconds N]: four times a second, everything the 12V guard works from, plus HWiNFO's own
// figures for the same rails when it is running. For checking the rail readings under a stepped GPU load.
static int cli_rail_log(const wchar_t* path, int seconds) {
    FILE* f = out_open(path); if (!f) return 2;
    Snapshot s; snap_init(&s);
    int ok = sensors_init(g_cfg.gpu);
    fwprintf(f, L"# sensors_init=%d elevated=%d\n", ok, is_elevated());
    fwprintf(f, L"unix_ms,board_w,rail_src,pin16_v,pin16_w,pin16_a,slot_v,slot_w,load_pct,core_c,hwinfo_pin16_v,hwinfo_slot_v,hwinfo_pin16_w,hwinfo_slot_w,hwinfo_pin16_a,guard_state,guard_drop_v,guard_path_mohm,guard_base_mohm,guard_events\n");
    if (seconds < 1) seconds = 30;
    // The same guard the overlay runs, fed the same readings, but with nothing wired to its events: this shows
    // what it would have concluded without being able to close anything.
    Guard g; guard_init(&g);
    GuardCfg gc; guard_defaults(&gc); gc.dry_run = 1;
    for (int i = 0; i < seconds * 4; i++) {
        sensors_fast(&s);
        if (i % 4 == 0) sensors_slow(&s);
        float h[5]; sensors_hwinfo_rail(h);
        FILETIME ft; GetSystemTimeAsFileTime(&ft);
        unsigned long long ms = (((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000ull - 11644473600000ull;
        GuardIn in; ZeroMemory(&in, sizeof in);
        in.t = now_s(); in.power_w = s.power_w; in.rail_v = s.rail_v; in.slot_v = s.slot_v; in.rail_w = s.rail_w;
        in.rail_seq = s.rail_seq; in.rail_fresh = s.rail_fresh; in.pin_n = s.pin_n;
        for (int k = 0; k < 6; k++) in.pin_a[k] = s.pin_a[k];
        int ev = guard_step(&g, &gc, &in);
        fwprintf(f, L"%llu,%.1f,%ls,%.4f,%.2f,%.3f,%.4f,%.2f,%.0f,%.1f,%.4f,%.4f,%.2f,%.2f,%.3f,%d,%.4f,%.3f,%.3f,%d\n", ms, s.power_avg_w, src_name(s.rail_src),   // board_w: NVML's own average, not the sum of the rails
                 s.rail_v, s.rail_w, s.rail_a, s.slot_v, s.slot_w, s.util, s.core, h[0], h[1], h[2], h[3], h[4],
                 (int)g.state, g.drop, g.r_init ? g.r_s : 0.0f, gc.r_base_slot > 0 ? gc.r_base_slot : gc.r_base_idle, ev);
        if (i % 8 == 0) fflush(f);
        Sleep(250);
    }
    sensors_shutdown(); fclose(f);
    return 0;
}

// --kill-targets <file>                 list what the kill switch would close (closes nothing)
// --kill-targets <file> --kill-only X   really close X, and only X, if it is loading the GPU (end-to-end test)
static int cli_targets(const wchar_t* path, const wchar_t* only) {
    FILE* f = out_open(path); if (!f) return 2;
    KillReport rep;
    if (only) { act_enable_privileges(); act_test_only(only); }
    act_kill_gpu_load(only ? 10.0f : 1.0f, only ? 0 : 1, g_cfg.exclude, &rep);
    fwprintf(f, only ? L"kill switch, restricted to %ls: %d target(s)\n" : L"kill-switch candidates (dry run, >= 1 %% GPU)%ls: %d\n", only ? only : L"", rep.n);
    for (int i = 0; i < rep.n; i++) {
        if (rep.util[i] >= 0) fwprintf(f, L"  %-40ls pid %-6u GPU %5.1f %%", rep.name[i], rep.pid[i], rep.util[i]);
        else fwprintf(f, L"  %-40ls pid %-6u foreground window (GPU counters unavailable)", rep.name[i], rep.pid[i]);
        fwprintf(f, only ? (rep.killed[i] ? L"  CLOSED\n" : L"  FAILED TO CLOSE\n") : L"\n");
    }
    fclose(f);
    return 0;
}

static void fake_snapshot(Snapshot* s, int variant) {
    snap_init(s);
    lstrcpyA(s->gpu_name, "NVIDIA GeForce RTX 5090");
    s->is_blackwell = 1; s->elevated = 1;
    s->hotspot = 78.4f; s->hot_src = SRC_PAWNIO; s->core = 66.2f; s->memjn = 72.0f;
    s->power_w = 512; s->power_avg_w = 505; s->limit_w = 575; s->limit_min_w = 400; s->limit_max_w = 600; s->limit_def_w = 575;
    s->rail_src = SRC_NVAPI; s->rail_fresh = 1; s->rail_v = 11.93f; s->slot_v = 12.06f; s->rail_w = 498; s->rail_a = 41.7f;
    s->util = 97; s->vram_used = 14.2f; s->vram_total = 32; s->fan_rpm = 1480; s->fan_pct = 52; s->clock_mhz = 2810; s->vcore_mv = 1015;
    s->fps = 142; s->fps_low = 97; s->frame_ms = 7.0f; s->fps_ok = 1; s->fps_src = FPSRC_PRESENTMON; lstrcpyW(s->fps_app, L"game.exe");
    s->prot = PROT_ON;
    s->g_enabled = 1; s->g_action = ACT_KILL_SLEEP; s->g_state = GS_OK; s->g_drop = 0.128f; s->g_res = 3.1f; s->g_res_base = 3.0f; s->g_amps = 41.7f; s->g_conn_w = 498;
    s->hot_min = 41; s->hot_max = 81.6f; s->pw_max = 566; s->v_min = 11.88f;
    for (int i = 0; i < HIST_N; i++) {
        float x = i / (float)HIST_N;
        s->h_hot[i] = 52.0f + 26.0f * (1.0f - expf(-x * 5.0f)) + 1.4f * sinf(i * 0.45f);
        s->h_pw[i]  = 150.0f + 360.0f * (x > 0.18f ? 1.0f : x / 0.18f) + 40.0f * sinf(i * 0.9f) + 22.0f * sinf(i * 2.3f);
        s->h_v[i]   = 12.04f - 0.11f * (x > 0.18f ? 1.0f : x / 0.18f) + 0.012f * sinf(i * 1.3f);
    }
    s->h_n = HIST_N; s->h_pos = 0;
    if (variant == 1) {              // power-only, no hotspot source
        s->hotspot = NA; s->hot_src = SRC_NONE; s->rail_fresh = 0; s->rail_src = SRC_NONE; s->rail_v = s->slot_v = s->rail_w = NA;
        s->g_drop = s->g_res = NA; s->g_conn_w = 512; s->fps_ok = 0; s->elevated = 0;
        for (int i = 0; i < HIST_N; i++) { s->h_v[i] = NA; s->h_hot[i] -= 12.0f; }
        s->hot_max = 69.0f;
    } else if (variant == 2) {       // warning
        s->g_state = GS_WARN; s->rail_v = 11.52f; s->g_drop = 0.47f; s->g_res = 6.4f; lstrcpyW(s->g_reason, L"16-PIN RAIL SAGGING 11.52 V");
    } else if (variant == 3) {       // tripping
        s->g_state = GS_VERIFY1; s->rail_v = 11.08f; s->g_drop = 0.91f; s->g_res = 11.8f; s->hotspot = 96.5f; lstrcpyW(s->g_reason, L"16-PIN RAIL AT 11.08 V UNDER LOAD");
    } else if (variant == 4) {       // latched
        s->g_state = GS_LATCHED; s->power_w = 64; s->util = 3; s->rail_v = 12.03f; s->hotspot = 58; lstrcpyW(s->g_reason, L"CONNECTOR RESISTANCE x2.3");
    } else if (variant == 5) {       // protection switched off
        s->g_enabled = 0; s->prot = PROT_OFF; s->hotspot = 83.2f; s->hot_max = 84.1f;
    } else if (variant == 6) {       // alarm only
        s->g_action = ACT_ALARM; s->prot = PROT_ALARM_ONLY; s->hotspot = 71.0f;
    } else if (variant == 7) {       // the widest values each field can show, to check nothing overflows
        s->hotspot = 104.6f; s->core = 100.4f; s->memjn = 110.0f; s->hot_max = 108.8f;
        s->power_w = 1024; s->rail_v = 12.48f; s->slot_v = 12.44f; s->rail_w = 988; s->rail_a = 79.2f; s->g_amps = 79.2f; s->g_conn_w = 988;
        s->g_drop = 1.284f; s->g_res = 16.2f; s->g_res_base = 12.4f;
        s->util = 100; s->vram_used = 31.8f; s->vram_total = 32; s->fan_rpm = 4250; s->fan_pct = 100; s->clock_mhz = 3105; s->vcore_mv = 1125; s->limit_w = 600;
        s->fps = 1240; s->fps_low = 1186; s->prot = PROT_UNVERIFIED; s->g_action = ACT_KILL_SHUTDOWN;
    }
}

static void blit(uint32_t* dst, int dw, int dh, const uint32_t* src, int sw, int sh, int ox, int oy) {
    for (int y = 0; y < sh; y++) {
        if (y + oy < 0 || y + oy >= dh) continue;
        for (int x = 0; x < sw; x++) {
            if (x + ox < 0 || x + ox >= dw) continue;
            uint32_t s = src[y * sw + x], *d = &dst[(y + oy) * dw + x + ox], a = s >> 24, r = 0;
            if (!a) continue;
            for (int sh8 = 0; sh8 < 24; sh8 += 8) {
                uint32_t sc = (s >> sh8) & 255, dc = (*d >> sh8) & 255, v = sc + dc * (255 - a) / 255;
                r |= (v > 255 ? 255 : v) << sh8;
            }
            *d = r | 0xFF000000u;
        }
    }
}

// Renders every theme in every mode onto a mock game backdrop so the look can be reviewed without a GPU.
static int cli_render_test(const wchar_t* dir, float scale, int stress) {
    CreateDirectoryW(dir, NULL);
    Config c = g_cfg; c.locked = 1; c.show_fps = 1; c.fahrenheit = stress;      // stress: widest values, in Fahrenheit
    int SW = (int)(2020 * scale), SH = (int)(890 * scale);
    uint32_t* sheet = (uint32_t*)malloc((size_t)SW * SH * 4);
    uint32_t* tmp = (uint32_t*)malloc((size_t)1000 * 1400 * 4 * (size_t)(scale * scale + 1));
    if (!sheet || !tmp) return 3;
    for (int th = 0; th < render_theme_count(); th++) {
        for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) {     // bright-to-dark "scene" with some texture
            float d = (x / (float)SW) * 0.62f + (y / (float)SH) * 0.38f;
            float n = 0.05f * sinf(x * 0.021f) * cosf(y * 0.017f) + 0.03f * sinf((x + y) * 0.05f);
            float v = 1.0f - d + n; if (v < 0) v = 0; if (v > 1) v = 1;
            int r = (int)(18 + v * 190), g = (int)(24 + v * 196), b = (int)(34 + v * 205);
            sheet[y * SW + x] = 0xFF000000u | (uint32_t)(r << 16) | (uint32_t)(g << 8) | (uint32_t)b;
        }
        struct { int mode, variant, x, y; } cells[] = {
            { MODE_MICRO, 0, 24, 24 }, { MODE_COMPACT, 0, 24, 90 }, { MODE_STANDARD, 0, 24, 160 }, { MODE_STANDARD, 5, 290, 160 },
            { MODE_MICRO, 1, 24, 520 }, { MODE_MICRO, 6, 216, 520 }, { MODE_COMPACT, 1, 24, 586 }, { MODE_COMPACT, 5, 24, 652 },
            { MODE_DETAILED, 0, 560, 24 }, { MODE_DETAILED, 1, 908, 24 }, { MODE_COMPACT, 4, 560, 660 },
            { MODE_STANDARD, 2, 1256, 24 }, { MODE_MICRO, 3, 1256, 440 },
            { MODE_PLAIN, 0, 1530, 24 }, { MODE_PLAIN, 2, 1756, 24 }, { MODE_PLAIN, 1, 1530, 456 }, { MODE_PLAIN, 4, 1756, 456 } };
        c.theme = th;
        for (int i = 0; i < (int)(sizeof cells / sizeof cells[0]); i++) {
            Snapshot s; fake_snapshot(&s, stress && cells[i].variant == 0 ? 7 : cells[i].variant);
            c.mode = cells[i].mode;
            int w, h; render_measure(&c, &s, scale, &w, &h);
            render_draw(tmp, w, h, &c, &s, scale, 1);
            blit(sheet, SW, SH, tmp, w, h, (int)(cells[i].x * scale), (int)(cells[i].y * scale));
        }
        wchar_t p[MAX_PATH]; _snwprintf(p, MAX_PATH, L"%ls\\theme_%d_%ls.png", dir, th, render_theme_name(th));
        render_save_png(p, sheet, SW, SH);

        // the settings window in this theme: startup off on the left half of the themes, on for the rest
        SettingsUI ui; ZeroMemory(&ui, sizeof ui);
        Snapshot ss; fake_snapshot(&ss, 0);
        ui.autostart = th % 2; ui.hover = th == 2 ? SX_AUTOSTART : 0; ui.recording = th == 3;
        lstrcpyW(ui.hotkey, L"Ctrl + Alt + Shift + H");
        c.mode = MODE_STANDARD;
        int sw = (int)(SETTINGS_W * scale), sh = (int)(SETTINGS_H * scale);
        render_settings(tmp, sw, sh, &c, &ss, &ui, scale);
        _snwprintf(p, MAX_PATH, L"%ls\\settings_%d_%ls.png", dir, th, render_theme_name(th));
        render_save_png(p, tmp, sw, sh);

        // the Plain options panel in this theme, with a few rows off, a hover and (odd themes) move mode
        Config pc = c; pc.mode = MODE_PLAIN; pc.plain_scale_pct = 50 + th * 25; pc.locked = !(th % 2);
        pc.plain_hide = th == 0 ? 0 : (0x15555u << (th % 2)) & ((1u << PR_COUNT) - 1);
        ZeroMemory(&ui, sizeof ui); ui.hover = th == 1 ? PX_ROW + PR_FAN : th == 2 ? PX_SLIDER : th == 3 ? PX_ALL : 0;
        int pw = (int)(PLAINOPT_W * scale), ph = (int)(PLAINOPT_H * scale);
        render_plain_options(tmp, pw, ph, &pc, &ss, &ui, scale);
        _snwprintf(p, MAX_PATH, L"%ls\\plainopt_%d_%ls.png", dir, th, render_theme_name(th));
        render_save_png(p, tmp, pw, ph);
    }
    free(sheet); free(tmp);
    return 0;
}

// Single pictures on a transparent background, drawn by the same code as the real overlay from example readings:
// each mode, the alarm states, every theme and the settings window. For the web page and store listings.
static int cli_render_shots(const wchar_t* dir, float scale) {
    CreateDirectoryW(dir, NULL);
    Config c; config_defaults(&c); c.locked = 1; c.show_fps = 1; c.fahrenheit = 0;
    uint32_t* tmp = (uint32_t*)malloc((size_t)1000 * 1400 * 4 * (size_t)(scale * scale + 1));
    if (!tmp) return 3;
    static const struct { const wchar_t* name; int mode, variant; } shots[] = {
        { L"basic", MODE_MICRO, 0 }, { L"compact", MODE_COMPACT, 0 }, { L"standard", MODE_STANDARD, 0 }, { L"detailed", MODE_DETAILED, 0 },
        { L"plain", MODE_PLAIN, 0 }, { L"plain_ghost", MODE_PLAIN, 0 },
        { L"state_warning", MODE_STANDARD, 2 }, { L"state_closing", MODE_MICRO, 3 }, { L"state_tripped", MODE_COMPACT, 4 },
        { L"state_off", MODE_STANDARD, 5 } };
    wchar_t p[MAX_PATH]; Snapshot s; int w, h, bad = 0;
    for (int i = 0; i < (int)(sizeof shots / sizeof shots[0]); i++) {
        fake_snapshot(&s, shots[i].variant);
        c.theme = lstrcmpW(shots[i].name, L"plain_ghost") == 0 ? 6 : 0; c.mode = shots[i].mode;
        render_measure(&c, &s, scale, &w, &h);
        ZeroMemory(tmp, (size_t)w * h * 4);
        render_draw(tmp, w, h, &c, &s, scale, 1);
        _snwprintf(p, MAX_PATH, L"%ls\\%ls.png", dir, shots[i].name); p[MAX_PATH - 1] = 0;
        bad += !render_save_png(p, tmp, w, h);
    }
    for (int th = 0; th < render_theme_count(); th++) {
        fake_snapshot(&s, 0);
        c.theme = th; c.mode = MODE_STANDARD;
        render_measure(&c, &s, scale, &w, &h);
        ZeroMemory(tmp, (size_t)w * h * 4);
        render_draw(tmp, w, h, &c, &s, scale, 1);
        _snwprintf(p, MAX_PATH, L"%ls\\theme_%ls.png", dir, render_theme_name(th)); p[MAX_PATH - 1] = 0;
        bad += !render_save_png(p, tmp, w, h);
    }
    SettingsUI ui; ZeroMemory(&ui, sizeof ui);
    fake_snapshot(&s, 0);
    // Plain with some readings switched off, and the panel that does it
    c.theme = 0; c.mode = MODE_PLAIN; c.plain_scale_pct = 115;
    c.plain_hide = 1u << PR_MEMORY | 1u << PR_SLOT | 1u << PR_DROP | 1u << PR_PATHR | 1u << PR_CLOCK | 1u << PR_VCORE | 1u << PR_LIMIT | 1u << PR_LOW | 1u << PR_ACTION;
    render_measure(&c, &s, scale, &w, &h);
    ZeroMemory(tmp, (size_t)w * h * 4);
    render_draw(tmp, w, h, &c, &s, scale, 1);
    _snwprintf(p, MAX_PATH, L"%ls\\plain_custom.png", dir); p[MAX_PATH - 1] = 0;
    bad += !render_save_png(p, tmp, w, h);
    w = (int)(PLAINOPT_W * scale); h = (int)(PLAINOPT_H * scale);
    ZeroMemory(tmp, (size_t)w * h * 4);
    render_plain_options(tmp, w, h, &c, &s, &ui, scale);
    _snwprintf(p, MAX_PATH, L"%ls\\plain_options.png", dir); p[MAX_PATH - 1] = 0;
    bad += !render_save_png(p, tmp, w, h);
    c.plain_hide = 0; c.plain_scale_pct = 100;
    ui.autostart = 1; lstrcpyW(ui.hotkey, L"Ctrl + Alt + Shift + H");
    c.theme = 0; c.mode = MODE_STANDARD;
    w = (int)(SETTINGS_W * scale); h = (int)(SETTINGS_H * scale);
    ZeroMemory(tmp, (size_t)w * h * 4);
    render_settings(tmp, w, h, &c, &s, &ui, scale);
    _snwprintf(p, MAX_PATH, L"%ls\\settings.png", dir); p[MAX_PATH - 1] = 0;
    bad += !render_save_png(p, tmp, w, h);
    free(tmp);
    return bad ? 1 : 0;
}

// Writes what the FPS counter reads, twice a second, so it can be checked against a program whose frame rate is
// known (test\fpstest.c) or against PresentMon itself:  hotspot.exe --fps-log out.csv [--fps-engine auto|presentmon|builtin] [--seconds 30]
static int cli_fps_log(const wchar_t* path, const wchar_t* engine, int seconds, int verbose, const wchar_t* app) {
    FILE* f = out_open(path); if (!f) return 2;
    if (app && app[0]) lstrcpynW(g_cfg.fps_app, app, 64);
    fps_private_sessions();
    int pref = engine && lstrcmpiW(engine, L"presentmon") == 0 ? FPS_PRESENTMON : engine && lstrcmpiW(engine, L"builtin") == 0 ? FPS_BUILTIN : g_cfg.fps_engine;
    int r = 0;
    for (int i = 0; i < 40 && (r = fps_start(pref, g_cfg.fps_app, g_cfg.fps_ignore)) < 0; i++) Sleep(100);
    fwprintf(f, L"# engine=%ls elevated=%d presentmon_ok=%d\n", r == FPSRC_PRESENTMON ? L"presentmon" : r == FPSRC_BUILTIN ? L"builtin" : L"none", is_elevated(), fps_presentmon_ok());
    fwprintf(f, L"unix_ms,ok,fps,low,frame_ms,pid,app,engine\n");
    if (r <= 0) { fclose(f); return 3; }
    if (seconds < 1) seconds = 30;
    for (int i = 0; i < seconds * 2; i++) {
        Sleep(500);
        FpsInfo fi; int ok = fps_query(&fi);
        FILETIME ft; GetSystemTimeAsFileTime(&ft);
        unsigned long long ms = (((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000ull - 11644473600000ull;
        fwprintf(f, L"%llu,%d,%.2f,%.2f,%.3f,%lu,%ls,%d\n", ms, ok, fi.fps, fi.low, fi.frame_ms, fi.pid, fi.app, fi.engine);
        if (verbose && i % 4 == 3) fps_debug(f);
        fflush(f);
    }
    fps_shutdown();
    fclose(f);
    return 0;
}

// Feeds scripted readings through the guard and prints what it decides.
typedef struct { const wchar_t* name; int action; } Scenario;
static void st_log(FILE* f, double t, int ev, const Guard* g) {
    static const wchar_t* st[] = { L"OK", L"WARN", L"VERIFY1", L"VERIFY2", L"LATCHED" };
    fwprintf(f, L"   t=%6.2fs  ->%-8ls ev=%ls%ls%ls%ls%ls%ls%ls  %ls\n", t, st[g->state],
        ev & GE_WARN ? L"WARN " : L"", ev & GE_CLEAR ? L"CLEAR " : L"", ev & GE_TRIP ? L"TRIP " : L"", ev & GE_KILL2 ? L"KILL2 " : L"",
        ev & GE_FINAL ? L"FINAL " : L"", ev & GE_SAFE ? L"SAFE " : L"", ev & GE_BASELINE ? L"BASELINE " : L"", g->reason);
}
static int cli_guard_selftest(const wchar_t* path) {
    FILE* f = out_open(path); if (!f) return 2;
    static const wchar_t* names[] = {
        L"1 healthy session: idle, then 520 W gaming (expect only BASELINE)",
        L"2 rail sags to 11.5 V then 11.1 V, apps close (expect WARN, TRIP, SAFE)",
        L"3 690 W sustained, load will not stop (expect TRIP, KILL2, FINAL)",
        L"4 single-poll glitches: 0.0 V and 10.4 V for one reading (expect nothing)",
        L"5 path resistance doubles at normal voltage (expect WARN, TRIP x2.x)",
        L"6 power-only, hovering 590-612 W at a 598 W limit (expect nothing)",
        L"7 power sensor lost for 10 s under load (expect nothing, blind=1)",
        L"8 alarm-only action with a deep sag (expect TRIP straight to LATCHED)",
        L"9 no slot rail: idle-referenced drop grows to 0.8 V (expect WARN, TRIP)",
        L"10 one pin at 11 A on a card that reports pins (expect WARN, TRIP)",
        L"11 driver rail at 4 readings/s: sag to 11.5 V then 11.1 V (expect WARN, TRIP, SAFE)",
        L"12 driver rail at 4 readings/s: 0.75 s dip to 11.0 V, a load transient (expect nothing)",
        L"13 uneven pins at full load: path resistance x1.45, 0.19 V lost (expect WARN only)",
        L"14 long thin cable, healthy: 0.33 V lost at full load from the first minute (expect only BASELINE)",
        L"15 healthy 6 mOhm cable: baseline learned at 350 W, then 600 W and warming up 15 % (expect only BASELINE)",
        L"16 four of six pins carrying the load: path resistance x1.75, 0.23 V lost (expect WARN, TRIP x1.7)",
        L"17 the same x1.7 path at 260 W: 0.11 V lost, every pin still inside its rating (expect only BASELINE)" };
    int fails = 0;
    for (int sc = 0; sc < 17; sc++) {
        Guard g; guard_init(&g);
        GuardCfg c; guard_defaults(&c);
        if (sc == 7) c.action = ACT_ALARM;
        uint32_t seq = 0; int seen = 0, killed = 0, max_blind = 0;
        fwprintf(f, L"\n%ls\n", names[sc]);
        for (int i = 0; i < 4 * 200; i++) {
            double t = 1.0 + i * 0.25;
            GuardIn in; ZeroMemory(&in, sizeof in);
            in.t = t; in.rail_fresh = 1; in.slot_v = 12.05f; in.pin_n = 0;
            int gaming = t > 20.0;
            float p = gaming ? 520.0f + 20.0f * sinf((float)t * 1.7f) : 60.0f;
            float v = gaming ? 11.90f : 12.03f;                  // ~0.13 V drop at ~44 A = ~3 mOhm, 0.02 V sensor offset
            switch (sc) {
            case 1: if (t > 100) v = 11.50f; if (t > 110) v = 11.10f; break;
            case 2: if (t > 100) p = 690.0f; break;
            case 3: if (t > 100 && t < 100.9) v = 0.0f; if (t > 120 && t < 120.9) v = 10.4f; break;
            case 4: if (t > 100) v = 11.74f; if (t > 115) v = 11.62f; break;
            case 5: in.rail_fresh = 0; p = gaming ? 601.0f + 11.0f * sinf((float)t * 2.1f) : 60.0f; break;
            case 6: if (t > 100 && t < 110) p = NA; in.rail_fresh = 0; break;
            case 7: if (t > 100) v = 11.00f; break;
            case 8: in.slot_v = NA; if (t > 100) v = 12.03f - 0.80f; break;
            case 10: if (t > 100) v = 11.50f; if (t > 110) v = 11.10f; break;
            case 11: if (t > 100 && t < 100.74) v = 11.00f; break;
            case 12: if (t > 100) v = 11.84f; break;             // 0.13 V -> 0.19 V at the same current
            case 13: if (gaming) v = 11.70f; break;
            case 14: {                                           // real physics: volts = supply - sensor offset - R x current
                float R = 0.006f * (t > 100 ? 1.0f + 0.15f * (float)fmin((t - 100) / 60.0, 1.0) : 1.0f);
                p = !gaming ? 110.0f : t > 100 ? 600.0f : 350.0f;
                float a = p * 0.97f / 11.9f;
                for (int k = 0; k < 3; k++) { v = 12.05f - 0.010f - R * a; a = p * 0.97f / v; }
                break; }
            case 15: if (t > 100) v = 11.80f; break;             // 0.13 V -> 0.23 V at the same current
            case 16: if (t > 100) {                              // the load drops to 260 W while the path is at x1.7
                float a = 21.0f; p = 260.0f;
                for (int k = 0; k < 3; k++) { v = 12.047f - 0.00346f * 1.7f * a; a = p * 0.97f / v; }
                }
                break;
            case 9: in.pin_n = 6; for (int k = 0; k < 6; k++) in.pin_a[k] = gaming ? 7.2f : 1.0f; if (t > 100 && !killed) in.pin_a[2] = 9.6f; if (t > 110 && !killed) in.pin_a[2] = 11.0f; break;
            }
            if (killed && sc != 2) p = 70.0f;                    // scenario 3: the load refuses to die
            in.power_w = p; in.rail_v = v; in.rail_w = in.rail_fresh && VALID(p) ? p * 0.97f : NA;
            if (i % 4 == 0 || sc >= 10) seq++;                   // a bridge delivers one rail poll per second, the driver one per step
            in.rail_seq = seq;
            int ev = guard_step(&g, &c, &in);
            if (g.blind) max_blind = 1;
            if (ev) { st_log(f, t, ev, &g); seen |= ev; }
            if (ev & GE_TRIP) killed = 1;
        }
        static const int expect[17] = { GE_BASELINE, GE_BASELINE | GE_WARN | GE_TRIP | GE_SAFE, GE_BASELINE | GE_TRIP | GE_KILL2 | GE_FINAL, GE_BASELINE,
            GE_BASELINE | GE_WARN | GE_TRIP | GE_SAFE, 0, 0, GE_BASELINE | GE_WARN | GE_TRIP, GE_BASELINE | GE_WARN | GE_TRIP | GE_SAFE, GE_BASELINE | GE_WARN | GE_TRIP | GE_SAFE,
            GE_BASELINE | GE_WARN | GE_TRIP | GE_SAFE, GE_BASELINE, GE_BASELINE | GE_WARN, GE_BASELINE, GE_BASELINE,
            GE_BASELINE | GE_WARN | GE_TRIP | GE_SAFE, GE_BASELINE };
        int mask = GE_WARN | GE_TRIP | GE_KILL2 | GE_FINAL | GE_SAFE | GE_BASELINE;
        int ok = ((seen & mask) == expect[sc]) && (sc != 6 || max_blind);
        if (sc == 2) ok = ((seen & mask) & ~GE_WARN) == expect[sc];   // a warning on the way up is acceptable
        if (!ok) fails++;
        fwprintf(f, L"   %ls  (baseline slot %.2f mOhm, idle %.2f mOhm, final path %.2f mOhm, blind seen %d)\n", ok ? L"PASS" : L"*** FAIL ***", c.r_base_slot, c.r_base_idle, g.r_s, max_blind);
    }
    fwprintf(f, L"\n%d scenario(s) failed\n", fails);
    fclose(f);
    return fails;
}

// ------------------------------------------------------------------ main ----
static const wchar_t* arg_value(int argc, wchar_t** argv, const wchar_t* name) {
    for (int i = 1; i < argc; i++) if (!lstrcmpiW(argv[i], name)) return i + 1 < argc ? argv[i + 1] : L"";
    return NULL;
}

static int name_index(const wchar_t* a, const wchar_t* (*name)(int), int count) {
    if (!a || !a[0] || !lstrcmpiW(a, L"next")) return -1;
    if (a[0] >= L'0' && a[0] <= L'9') return _wtoi(a);
    for (int i = 0; i < count; i++) if (!lstrcmpiW(a, name(i))) return i;
    return -1;
}

// Returns -1 when the command line holds no command for a running overlay, else the exit code.
static int remote_command(int argc, wchar_t** argv) {
    int kind = 0; LPARAM val = -1; const wchar_t* a;
    if (arg_value(argc, argv, L"--exit")) kind = RC_EXIT;
    else if (arg_value(argc, argv, L"--test-alarm")) kind = RC_TEST_ALARM;
    else if (arg_value(argc, argv, L"--reset-guard")) kind = RC_RESET_GUARD;
    else if (arg_value(argc, argv, L"--snapshot")) kind = RC_SNAPSHOT;
    else if (arg_value(argc, argv, L"--test-stall")) kind = RC_TEST_STALL;
    else if (arg_value(argc, argv, L"--toggle")) kind = RC_TOGGLE;
    else if (arg_value(argc, argv, L"--open")) kind = RC_OPEN;
    else if (arg_value(argc, argv, L"--close")) kind = RC_CLOSE;
    else if (arg_value(argc, argv, L"--settings")) kind = RC_SETTINGS;
    else if (arg_value(argc, argv, L"--next-position")) kind = RC_POSITION;
    else if (arg_value(argc, argv, L"--move")) kind = RC_MOVE;
    else if (arg_value(argc, argv, L"--plain-options")) kind = RC_PLAIN_OPTIONS;
    else if ((a = arg_value(argc, argv, L"--mode")))  { kind = RC_MODE;  val = name_index(a, render_mode_name, MODE_COUNT); }
    else if ((a = arg_value(argc, argv, L"--theme"))) { kind = RC_THEME; val = name_index(a, render_theme_name, render_theme_count()); }
    if (!kind) return -1;
    HWND h = FindWindowW(L"HotspotOverlayWnd", CTRL_TITLE);
    if (!h) {                                                   // Hotspot is not running
        if (kind == RC_OPEN || kind == RC_TOGGLE) { s_start_open = 1; return -1; }      // the shortcut starts it, overlay showing
        if (kind == RC_SETTINGS) { s_start_settings = 1; return -1; }
        return kind == RC_CLOSE ? 0 : 3;
    }
    if (PostMessageW(h, kind >= RC_EXIT ? s_cmd_admin_msg : s_cmd_msg, (WPARAM)kind, val)) return 0;
    if (GetLastError() == ERROR_ACCESS_DENIED && !s_elevated && !arg_value(argc, argv, L"--elevated")) {
        wchar_t args[600] = L""; int n = 0;                     // the overlay runs as administrator: repeat with the same rights
        for (int i = 1; i < argc && n < 560; i++) n += _snwprintf(args + n, 600 - n, L"\"%ls\" ", argv[i]);
        if (n > 0 && n < 580) { lstrcpyW(args + n, L"--elevated"); return run_elevated(args, 1) ? 0 : 4; }
    }
    return 4;
}

// Where settings, the log and snapshots go. A copy that was unzipped somewhere keeps them next to the exe.
// A copy installed by Setup (its uninstaller sits next to the exe) keeps them in %LOCALAPPDATA%\Hotspot,
// because the program folder is not a place for files that change.
static void data_dir_init(void) {
    lstrcpyW(g_data, g_dir);
    wchar_t probe[MAX_PATH]; WIN32_FIND_DATAW fd;
    _snwprintf(probe, MAX_PATH, L"%lsunins*.exe", g_dir); probe[MAX_PATH - 1] = 0;
    HANDLE h = FindFirstFileW(probe, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    FindClose(h);
    wchar_t base[MAX_PATH], d[MAX_PATH];
    if (!SHGetSpecialFolderPathW(NULL, base, CSIDL_LOCAL_APPDATA, TRUE)) return;
    if (_snwprintf(d, MAX_PATH, L"%ls\\Hotspot\\", base) < 0) return;
    d[MAX_PATH - 1] = 0;
    if (!CreateDirectoryW(d, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return;
    lstrcpyW(g_data, d);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmdline, int show) {
    (void)prev; (void)cmdline; (void)show;
    s_inst = inst;
    GetModuleFileNameW(NULL, s_exe, MAX_PATH);
    lstrcpyW(g_dir, s_exe);
    for (int i = lstrlenW(g_dir) - 1; i >= 0; i--) if (g_dir[i] == L'\\') { g_dir[i + 1] = 0; break; }
    data_dir_init();
    _snwprintf(s_ini, MAX_PATH, L"%lshotspot.ini", g_data);
    _snwprintf(s_log, MAX_PATH, L"%lshotspot.log", g_data);
    InitializeCriticalSection(&s_logcs);
    s_boot_t0 = now_s();
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(s_log, GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 512 * 1024) DeleteFileW(s_log);

    int argc = 0; wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    // The FPS session watcher (see fps.c): waits for its parent and cleans up after it. Loads nothing else.
    if (argc >= 5 && !lstrcmpiW(argv[1], L"--fps-watch")) return fps_watch((DWORD)wcstoul(argv[2], NULL, 10), argv[3], argv[4]);
    HMODULE user = GetModuleHandleW(L"user32.dll");
    BOOL (WINAPI *setctx)(HANDLE) = (void*)GetProcAddress(user, "SetProcessDpiAwarenessContext");
    if (setctx) setctx((HANDLE)(LONG_PTR)-4);            // per-monitor v2
    HMODULE shcore = LoadLibraryExW(L"shcore.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (shcore) pGetDpiForMonitor = (void*)GetProcAddress(shcore, "GetDpiForMonitor");

    // A shortcut or command aimed at the running copy: hand it over and leave, before loading anything else.
    s_elevated = is_elevated();
    s_cmd_msg = RegisterWindowMessageW(L"HotspotOverlayCommand");
    s_cmd_admin_msg = RegisterWindowMessageW(L"HotspotOverlayAdminCommand");
    { int rc = remote_command(argc, argv); if (rc >= 0) return rc; }

    if (!render_init()) return 1;
    config_load(&g_cfg, s_ini);
    if (s_start_open) g_cfg.visible = 1;

    const wchar_t* a;
    if ((a = arg_value(argc, argv, L"--dump")))           return cli_dump(a);
    if ((a = arg_value(argc, argv, L"--kill-targets")))   return cli_targets(a, arg_value(argc, argv, L"--kill-only"));
    if ((a = arg_value(argc, argv, L"--guard-selftest"))) return cli_guard_selftest(a);
    if ((a = arg_value(argc, argv, L"--rail-log")))       { const wchar_t* n = arg_value(argc, argv, L"--seconds"); return cli_rail_log(a, n && n[0] ? _wtoi(n) : 30); }
    if ((a = arg_value(argc, argv, L"--fps-log")))        { const wchar_t* n = arg_value(argc, argv, L"--seconds"); return cli_fps_log(a, arg_value(argc, argv, L"--fps-engine"), n && n[0] ? _wtoi(n) : 30, arg_value(argc, argv, L"--verbose") != NULL, arg_value(argc, argv, L"--fps-app")); }
    if ((a = arg_value(argc, argv, L"--render-test")))    { const wchar_t* sc = arg_value(argc, argv, L"--scale"); return cli_render_test(a, sc && sc[0] ? (float)wcstod(sc, NULL) : 1.0f, arg_value(argc, argv, L"--stress") != NULL); }
    if ((a = arg_value(argc, argv, L"--render-shots")))   { const wchar_t* sc = arg_value(argc, argv, L"--scale"); return cli_render_shots(a, sc && sc[0] ? (float)wcstod(sc, NULL) : 2.0f); }
    if (arg_value(argc, argv, L"--install-task"))         return task_install() ? 0 : 1;
    if (arg_value(argc, argv, L"--remove-task"))          return task_remove() ? 0 : 1;
    if ((a = arg_value(argc, argv, L"--make-icon")))      return render_save_ico(a) ? 0 : 1;
    if ((a = arg_value(argc, argv, L"--extract-driver-setup"))) return sensors_driver_extract(a) ? 0 : 1;
    if (arg_value(argc, argv, L"--verify-driver-setup"))  return sensors_driver_verify() ? 0 : 1;

    // one instance; an elevated restart may briefly overlap the copy it replaces
    for (int tries = 0; tries < 30; tries++) {
        g_mutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);
        if (g_mutex && GetLastError() != ERROR_ALREADY_EXISTS) break;
        if (g_mutex) { CloseHandle(g_mutex); g_mutex = NULL; }
        if (!arg_value(argc, argv, L"--elevated")) {
            // Already running: opening the app again brings up its settings (the sign-in start stays silent).
            HWND run = FindWindowW(L"HotspotOverlayWnd", CTRL_TITLE);
            if (run && !arg_value(argc, argv, L"--autostart")) PostMessageW(run, s_cmd_msg, RC_SETTINGS, -1);
            return 0;
        }
        Sleep(100);
    }
    if (!g_mutex) return 0;

    if (!s_elevated && g_cfg.elevate && !arg_value(argc, argv, L"--no-elevate") && !arg_value(argc, argv, L"--elevated")) {
        CloseHandle(g_mutex); g_mutex = NULL;
        const wchar_t* again = s_start_open ? L"--open --elevated" : s_start_settings ? L"--settings --elevated" : L"--elevated";
        if (run_elevated(again, 0)) return 0;            // the elevated copy takes over
        g_mutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);  // UAC declined: carry on without admin
    }
    act_enable_privileges();
    logf_(L"started %ls (%ls)", APP_VERSION, s_elevated ? L"administrator" : L"standard user");

    WNDCLASSEXW wc; ZeroMemory(&wc, sizeof wc);
    wc.cbSize = sizeof wc; wc.lpfnWndProc = wndproc; wc.hInstance = inst; wc.lpszClassName = L"HotspotOverlayWnd";
    wc.hCursor = LoadCursorW(NULL, IDC_SIZEALL);
    RegisterClassExW(&wc);
    g_msg = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, CTRL_TITLE, WS_POPUP, 0, 0, 0, 0, NULL, NULL, inst, NULL);
    g_ovl = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            wc.lpszClassName, APP_NAME, WS_POPUP, 0, 0, 1, 1, NULL, NULL, inst, NULL);
    if (!g_msg || !g_ovl) return 1;
    {   // let look-and-feel commands through from non-elevated launches; everything else stays blocked by Windows
        BOOL (WINAPI *allow)(HWND, UINT, DWORD, void*) = (void*)GetProcAddress(user, "ChangeWindowMessageFilterEx");
        if (allow && s_cmd_msg) allow(g_msg, s_cmd_msg, 1 /* MSGFLT_ALLOW */, NULL);
    }

    snap_init(&g_view); snap_init(&g_shared);
    g_view.g_enabled = g_cfg.guard.enabled; g_view.g_action = g_cfg.guard.action;
    s_taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    ZeroMemory(&s_nid, sizeof s_nid);
    s_nid.cbSize = sizeof s_nid; s_nid.hWnd = g_msg; s_nid.uID = 1; s_nid.uCallbackMessage = WM_APP_TRAY;
    s_nid.uFlags = NIF_MESSAGE | NIF_TIP; lstrcpyW(s_nid.szTip, APP_NAME);
    s_nid.hIcon = render_tray_icon(&g_cfg, &g_view);
    if (s_nid.hIcon) s_nid.uFlags |= NIF_ICON;
    Shell_NotifyIconW(NIM_ADD, &s_nid);
    register_hotkeys();

    g_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_worker = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (arg_value(argc, argv, L"--simulate")) InterlockedExchange(&g_cmd_sim, 1);
    SetTimer(g_msg, TIMER_TRIM, 6000, NULL);
    SetTimer(g_msg, TIMER_WATCH, 2000, NULL);
    logf_(L"ready in %.0f ms", (now_s() - s_boot_t0) * 1000.0);
    if ((g_cfg.first_run || s_start_settings) && !arg_value(argc, argv, L"--autostart")) {
        PostMessageW(g_msg, WM_APP_SETTINGS, 0, 0);              // first launch: show where the startup switch and shortcut live
        config_save(&g_cfg, s_ini);
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }

    SetEvent(g_stop);
    WaitForSingleObject(g_worker, 4000);
    config_save(&g_cfg, s_ini);
    logf_(L"stopped");
    render_shutdown();
    if (g_mutex) CloseHandle(g_mutex);
    return 0;
}
