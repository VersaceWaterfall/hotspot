// Hotspot Overlay - shared declarations
#ifndef APP_H
#define APP_H

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <stdint.h>
#include <stdarg.h>
#include <math.h>
#include <string.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define APP_NAME    L"Hotspot Overlay"
#define APP_VERSION L"1.3"
#define APP_CREDIT  L"BY VERSACE WATERFALL"
#define HIST_N      120

#define NA          ((float)NAN)
#define VALID(x)    (!isnan(x))

enum { SRC_NONE = 0, SRC_NVAPI, SRC_PAWNIO, SRC_HWINFO, SRC_GPUZ, SRC_NVML };
enum { PIO_UNUSED = 0, PIO_NO_DRIVER, PIO_NEED_ADMIN, PIO_NO_MODULE, PIO_LOAD_FAIL, PIO_EXEC_FAIL, PIO_OK };
enum { MODE_MICRO = 0, MODE_COMPACT, MODE_STANDARD, MODE_DETAILED, MODE_PLAIN, MODE_COUNT };   // Plain: every reading as text
enum { ACT_ALARM = 0, ACT_KILL, ACT_KILL_SLEEP, ACT_KILL_SHUTDOWN, ACT_COUNT };
enum { POS_TL = 0, POS_TR, POS_BL, POS_BR, POS_TC, POS_CUSTOM, POS_COUNT };
// Plain mode: the readings its owner may switch off (bit numbers in Config.plain_hide). The hotspot is not
// among them: it is the reading this overlay exists for, so it is always shown.
enum { PR_CORE = 0, PR_MEMORY, PR_PEAK, PR_POWER, PR_RAIL, PR_SLOT, PR_DROP, PR_CURRENT, PR_PATHR,
       PR_LOAD, PR_VRAM, PR_FAN, PR_CLOCK, PR_VCORE, PR_LIMIT, PR_FPS, PR_LOW, PR_GUARD, PR_PROT, PR_ACTION, PR_COUNT };
#define PLAIN_SCALE_MIN 50
#define PLAIN_SCALE_MAX 250
// Kill-switch status as verified live by the UI thread (see protection_state in main.c)
enum { PROT_OFF = 0, PROT_ALARM_ONLY, PROT_UNVERIFIED, PROT_ON };

// ---- 12V guard -------------------------------------------------------------
enum { GS_OK = 0, GS_WARN, GS_VERIFY1, GS_VERIFY2, GS_LATCHED };
enum { GE_WARN = 1, GE_CLEAR = 2, GE_TRIP = 4, GE_KILL2 = 8, GE_FINAL = 16, GE_SAFE = 32, GE_BASELINE = 64 };

typedef struct GuardCfg {
    int   enabled, action, dry_run;
    float pw_warn, pw_trip;         // W on the connector (EMA)
    float v_warn, v_trip;           // V at the card, under load
    float drop_warn, drop_trip;     // V lost between reference and card
    float r_warn_ratio, r_trip_ratio; // path resistance vs learned baseline
    float pin_warn, pin_trip;       // A per pin (cards that report it)
    float safe_w, load_min_w, idle_w;
    float r_base_slot, r_base_idle; // learned baselines in milliohm, 0 = none
} GuardCfg;

typedef struct GuardIn {
    double   t;                     // monotonic seconds
    float    power_w;               // board power from the driver
    float    rail_v, slot_v, rail_w;// 16-pin and slot rails from the driver, NA when absent
    uint32_t rail_seq;              // changes on every new rail poll
    int      rail_fresh;
    float    pin_a[6];
    int      pin_n;
    int      brake;                 // driver reports power-brake slowdown
} GuardIn;

typedef struct Guard {
    int      state, blind, final_done, reason_code;
    double   t_prev, t_deadline, t_safe_since, t_latched, t_warn_seen, t_blind, t_over_trip, t_brake;
    float    ema_w; int ema_init;
    uint32_t last_seq;
    double   t_poll; float poll_dt;                     // measured time between fresh rail readings
    int      n_vwarn, n_vtrip, n_dwarn, n_dtrip, n_rwarn, n_rtrip, n_pwarn, n_ptrip;
    float    idle_d, idle_a; int idle_n; int idle_kind;
    float    r_s; int r_init, r_kind;
    float    drop, amps, ref_v, conn_w; int ref_kind;   // 0 none, 1 slot rail, 2 idle baseline
    float    learn_sum; int learn_n, learn_kind;
    float    trip_w;
    wchar_t  reason[96];
} Guard;

void guard_defaults(GuardCfg* c);
int  guard_step(Guard* g, GuardCfg* c, const GuardIn* in);   // returns GE_* flags
void guard_ack(Guard* g);

// kill switch actions (guard_act.c)
typedef struct KillReport { int n; DWORD pid[12]; float util[12]; int killed[12]; wchar_t name[12][64]; } KillReport;
void act_kill_gpu_load(float min_util, int dry_run, const wchar_t* extra_exclude, KillReport* rep);
int  act_final(int action, int dry_run);
void act_test_only(const wchar_t* name);
void act_enable_privileges(void);
int  act_counters_ok(void);          // 1 when Windows' per-process GPU counters can be read (takes ~350 ms)

// ---- sensors ---------------------------------------------------------------
typedef struct Snapshot {
    char    gpu_name[64];
    int     is_blackwell, elevated, nvapi_ok, nvml_ok;
    float   hotspot, core, memjn;
    int     hot_src, pio_status;
    float   hs_ch[6];
    float   power_w, power_avg_w, limit_w, limit_min_w, limit_max_w, limit_def_w;
    int     rail_src, rail_fresh, pin_n;
    uint32_t rail_seq;
    float   rail_v, slot_v, rail_w, slot_w, rail_a, pin_a[6];
    float   util, vram_used, vram_total, fan_rpm, fan_pct, clock_mhz, vcore_mv;
    uint64_t clk_reasons; int clk_ok;
    float   fps, fps_low, frame_ms; int fps_ok, fps_src;   // fps_src: FPSRC_*
    wchar_t fps_app[32];            // the program whose frames are being counted
    // guard view
    int     g_state, g_blind, g_action, g_enabled, g_dry, g_ref_kind;
    int     prot;                   // PROT_*: filled in on the UI thread right before drawing
    float   g_drop, g_res, g_res_base, g_amps, g_conn_w;
    wchar_t g_reason[96];
    // stats + history (ring, newest at h_pos-1)
    float   hot_min, hot_max, pw_max, v_min;
    float   h_hot[HIST_N], h_pw[HIST_N], h_v[HIST_N];
    int     h_n, h_pos;
} Snapshot;

int  sensors_init(int gpu_index);
void sensors_shutdown(void);
void sensors_fast(Snapshot* s);     // power + rail + brake: cheap, guard rate
void sensors_slow(Snapshot* s);     // temps, fans, load, vram, clocks
int  sensors_hwinfo_rail(float out[5]);     // --rail-log: HWiNFO's own 16-pin V, slot V, 16-pin W, slot W, 16-pin A
int  sensors_set_power_limit(float watts);
int  sensors_driver_extract(const wchar_t* path);   // writes the bundled PawnIO installer to a file, unchanged
int  sensors_driver_verify(void);                    // 1 when the driver installer this build would run is the official one
int  sensors_driver_install(void);  // installs the bundled PawnIO driver: 1 ok, 2 ok after reboot, 0 failed, -1 needs admin
const wchar_t* src_name(int src);
const wchar_t* pio_text(int status);

// ---- fps (Intel PresentMon, or the built-in present counter) -----------------
enum { FPS_AUTO = 0, FPS_PRESENTMON, FPS_BUILTIN, FPS_ENGINE_COUNT };    // the setting: Auto = PresentMon when it is there
enum { FPSRC_NONE = 0, FPSRC_PRESENTMON, FPSRC_BUILTIN };                // what is running
typedef struct FpsInfo { float fps, low, frame_ms; DWORD pid; int engine; wchar_t app[32]; } FpsInfo;
int  fps_start(int engine, const wchar_t* only, const wchar_t* ignore);  // FPSRC_* now running, 0 failed, -1 try again shortly
void fps_stop(void);                // returns at once; PresentMon winds down on its own thread
void fps_shutdown(void);            // for process exit: stop and wait until nothing is left running
void fps_cleanup_stale(void);       // stops ETW sessions a crash left behind
int  fps_engine(void);              // FPSRC_*
int  fps_presentmon_ok(void);       // 1 when the official PresentMon.exe is next to hotspot.exe
int  fps_query(FpsInfo* out);       // 1 when a game's frame rate is known
int  fps_presentmon_blocked(void);  // PresentMon was dropped: another program's tracing session swallows the present events
int  fps_watch(DWORD pid, const wchar_t* session, const wchar_t* pm_session);   // --fps-watch: stops them if that copy of Hotspot dies without doing so
void fps_private_sessions(void);    // --fps-log: session names of its own
void fps_debug(FILE* f);            // --fps-log --verbose: every swap chain being followed, and the ETW session's health

// ---- config ----------------------------------------------------------------
enum { HK_TOGGLE = 0, HK_MODE, HK_THEME, HK_POS, HK_PANIC, HK_RESET, HK_COUNT };

typedef struct Config {
    int   mode, theme, corner, monitor, x, y, margin;
    int   anchor_r, anchor_b;       // a dragged position: x / y are the overlay's right / bottom edge, so it grows away from the screen edge it sits by
    int   scale_pct, opacity_pct, interval_ms;
    int   plain_scale_pct;          // Plain mode has a size of its own ...
    unsigned plain_hide;            // ... and a list of readings switched off (PR_* bits)
    int   visible, show_fps, fahrenheit, locked;
    int   gear_hot;                 // not saved: the mouse is over the Plain options button
    int   red_c, gauge_max_c;       // hotspot red zone starts here; gauge is full here
    int   first_run, tip_hidden;    // onboarding state
    int   guard_sound, guard_throttle;
    int   elevate, gpu;
    int   fps_engine;               // FPS_*
    wchar_t fps_app[64], fps_ignore[256];   // count only these programs / never these (exe names, comma separated)
    GuardCfg guard;
    wchar_t exclude[512];
    UINT  hk_mod[HK_COUNT], hk_vk[HK_COUNT];
} Config;

void config_defaults(Config* c);
void config_load(Config* c, const wchar_t* path);
void config_save(const Config* c, const wchar_t* path);
void config_hotkey_text(UINT mod, UINT vk, wchar_t* out);   // "Ctrl+Alt+Shift+H", needs 64 wchar

// ---- rendering -------------------------------------------------------------
int  render_init(void);
void render_shutdown(void);
int  render_theme_count(void);
const wchar_t* render_theme_name(int i);
const wchar_t* render_mode_name(int i);
void render_measure(const Config* c, const Snapshot* s, float scale, int* w, int* h);
void render_plain_gear(float scale, int* x, int* y, int* w, int* h);   // the options button inside the Plain card, in pixels from its top-left corner
const wchar_t* render_plain_row_key(int row);                          // PR_* -> the word used in hotspot.ini
void render_draw(void* bits, int w, int h, const Config* c, const Snapshot* s, float scale, int blink);
int  render_save_png(const wchar_t* path, void* bits, int w, int h);
HICON render_tray_icon(const Config* c, const Snapshot* s);

// settings window (drawn by render.c, driven by main.c)
#define SETTINGS_W 480
#define SETTINGS_H 738
enum { SX_NONE = 0, SX_AUTOSTART, SX_HOTKEY, SX_GUARD, SX_TEST, SX_TARGETS, SX_SHOW, SX_DRIVER, SX_DESKTOP, SX_MOVE,
       SX_ACT = 20, SX_MODE = 30, SX_THEME = 40,
       PX_SIZE_DOWN = 60, PX_SIZE_UP, PX_SLIDER, PX_MOVE, PX_ALL, PX_SETTINGS, PX_ROW = 100 };   // PX_*: the Plain options panel
typedef struct HitRect { int id; float x, y, w, h; } HitRect;
typedef struct SettingsUI {
    int hover, recording, autostart, driver_missing, counters_ok, note_ok;
    wchar_t hotkey[64], note[96];
    HitRect hits[40]; int nhits;    // filled in by render_settings
    float slider_x, slider_w;       // Plain options: where the size slider's track runs (pixels)
} SettingsUI;
// Plain options panel: opened from the small button inside the Plain overlay
#define PLAINOPT_W 372
#define PLAINOPT_H 500
void render_plain_options(void* bits, int w, int h, const Config* c, const Snapshot* s, SettingsUI* ui, float scale);
int  render_save_ico(const wchar_t* path);    // writes the app icon as an .ico file
HICON render_app_icon(int size);
void render_settings(void* bits, int w, int h, const Config* c, const Snapshot* s, SettingsUI* ui, float scale);

// ---- misc ------------------------------------------------------------------
void   logf_(const wchar_t* fmt, ...);
double now_s(void);
int    is_elevated(void);
extern wchar_t g_dir[MAX_PATH];     // folder of the exe, with trailing backslash
extern wchar_t g_data[MAX_PATH];    // folder for settings, log and snapshots, with trailing backslash (see data_dir_init)

#endif
