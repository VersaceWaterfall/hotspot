// Hotspot Overlay - settings (plain INI next to the exe)
#include "app.h"
#include <stdio.h>
#include <stdlib.h>

static const wchar_t* HK_NAMES[HK_COUNT] = { L"Toggle", L"NextMode", L"NextTheme", L"NextPosition", L"PanicKill", L"ResetGuard" };

void config_defaults(Config* c) {
    static const UINT keys[HK_COUNT] = { 'H', 'M', 'T', 'P', 'K', 'R' };
    ZeroMemory(c, sizeof *c);
    c->mode = MODE_STANDARD; c->theme = 0; c->corner = POS_TR; c->monitor = 0; c->margin = 18;
    c->scale_pct = 100; c->opacity_pct = 100; c->interval_ms = 1000;
    c->plain_scale_pct = 100; c->plain_hide = 0;
    c->visible = 1; c->show_fps = 1; c->fahrenheit = 0; c->locked = 1;
    c->guard_sound = 1; c->guard_throttle = 0; c->elevate = 1; c->gpu = 0;
    c->red_c = 80; c->gauge_max_c = 85;
    guard_defaults(&c->guard);
    for (int i = 0; i < HK_COUNT; i++) { c->hk_mod[i] = MOD_CONTROL | MOD_ALT | MOD_SHIFT; c->hk_vk[i] = keys[i]; }
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static int geti(const wchar_t* path, const wchar_t* sec, const wchar_t* key, int def) { return (int)GetPrivateProfileIntW(sec, key, def, path); }
static float getf(const wchar_t* path, const wchar_t* sec, const wchar_t* key, float def, float lo, float hi) {
    wchar_t b[48];
    if (!GetPrivateProfileStringW(sec, key, L"", b, 48, path) || !b[0]) return def;
    float v = (float)wcstod(b, NULL);
    return (v < lo || v > hi || isnan(v)) ? def : v;
}
static void seti(const wchar_t* path, const wchar_t* sec, const wchar_t* key, int v) {
    wchar_t b[24]; _snwprintf(b, 24, L"%d", v); WritePrivateProfileStringW(sec, key, b, path);
}
static void setf(const wchar_t* path, const wchar_t* sec, const wchar_t* key, float v) {
    wchar_t b[32]; _snwprintf(b, 32, L"%.3f", v); WritePrivateProfileStringW(sec, key, b, path);
}

// "Ctrl+Alt+Shift+K", "Win+F9", "none"
static void parse_hotkey(const wchar_t* str, UINT* mod, UINT* vk) {
    UINT m = 0, k = 0; wchar_t tok[16]; int n = 0;
    for (const wchar_t* p = str;; p++) {
        if (*p == L'+' || *p == 0) {
            tok[n] = 0; n = 0;
            if (!lstrcmpiW(tok, L"ctrl")) m |= MOD_CONTROL;
            else if (!lstrcmpiW(tok, L"alt")) m |= MOD_ALT;
            else if (!lstrcmpiW(tok, L"shift")) m |= MOD_SHIFT;
            else if (!lstrcmpiW(tok, L"win")) m |= MOD_WIN;
            else if ((tok[0] == L'F' || tok[0] == L'f') && tok[1] >= L'1' && tok[1] <= L'9') { int f = _wtoi(tok + 1); if (f >= 1 && f <= 24) k = VK_F1 + f - 1; }
            else if (tok[0] && !tok[1]) { wchar_t ch = tok[0]; if (ch >= L'a' && ch <= L'z') ch -= 32; if ((ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9')) k = ch; }
            if (!*p) break;
        } else if (*p != L' ' && n < 15) tok[n++] = *p;
    }
    *mod = k ? m : 0; *vk = k;
}
void config_hotkey_text(UINT mod, UINT vk, wchar_t* out) {
    out[0] = 0;
    if (!vk) { lstrcpyW(out, L"none"); return; }
    if (mod & MOD_CONTROL) lstrcatW(out, L"Ctrl+");
    if (mod & MOD_ALT) lstrcatW(out, L"Alt+");
    if (mod & MOD_SHIFT) lstrcatW(out, L"Shift+");
    if (mod & MOD_WIN) lstrcatW(out, L"Win+");
    wchar_t k[8];
    if (vk >= VK_F1 && vk <= VK_F24) _snwprintf(k, 8, L"F%u", vk - VK_F1 + 1); else { k[0] = (wchar_t)vk; k[1] = 0; }
    lstrcatW(out, k);
}

void config_load(Config* c, const wchar_t* path) {
    config_defaults(c);
    c->mode        = clampi(geti(path, L"Overlay", L"Mode", c->mode), 0, MODE_COUNT - 1);
    c->theme       = clampi(geti(path, L"Overlay", L"Theme", c->theme), 0, render_theme_count() - 1);
    c->corner      = clampi(geti(path, L"Overlay", L"Position", c->corner), 0, POS_COUNT - 1);
    c->monitor     = clampi(geti(path, L"Overlay", L"Monitor", c->monitor), 0, 15);
    c->x           = geti(path, L"Overlay", L"X", 0);
    c->y           = geti(path, L"Overlay", L"Y", 0);
    c->anchor_r    = geti(path, L"Overlay", L"AnchorRight", 0) != 0;      // X is the right edge / Y the bottom edge of a dragged overlay
    c->anchor_b    = geti(path, L"Overlay", L"AnchorBottom", 0) != 0;
    c->margin      = clampi(geti(path, L"Overlay", L"Margin", c->margin), 0, 400);
    c->scale_pct   = clampi(geti(path, L"Overlay", L"ScalePercent", c->scale_pct), 50, 300);
    c->opacity_pct = clampi(geti(path, L"Overlay", L"OpacityPercent", c->opacity_pct), 20, 100);
    c->interval_ms = clampi(geti(path, L"Overlay", L"RefreshMs", c->interval_ms), 250, 10000);
    // Plain mode: its own size (a copy from before 1.3 keeps the size it had) and the readings switched off, by name
    c->plain_scale_pct = clampi(geti(path, L"Plain", L"ScalePercent", c->scale_pct), PLAIN_SCALE_MIN, PLAIN_SCALE_MAX);
    {   wchar_t b[256], tok[24]; int n = 0;
        GetPrivateProfileStringW(L"Plain", L"Hide", L"", b, 256, path);
        for (const wchar_t* p = b;; p++) {
            if (*p == L',' || *p == L' ' || *p == L';' || *p == 0) {
                tok[n] = 0; n = 0;
                for (int i = 0; tok[0] && i < PR_COUNT; i++) if (!lstrcmpiW(tok, render_plain_row_key(i))) c->plain_hide |= 1u << i;
                if (!*p) break;
            } else if (n < 23) tok[n++] = *p;
        }
    }
    c->visible     = geti(path, L"Overlay", L"Visible", 1) != 0;
    c->show_fps    = geti(path, L"Overlay", L"ShowFps", 1) != 0;
    c->fps_engine  = clampi(geti(path, L"Overlay", L"FpsEngine", FPS_AUTO), 0, FPS_ENGINE_COUNT - 1);   // 0 auto, 1 PresentMon, 2 built-in
    GetPrivateProfileStringW(L"Overlay", L"FpsApp", L"", c->fps_app, 64, path);           // count only this program, e.g. game.exe
    GetPrivateProfileStringW(L"Overlay", L"FpsIgnore", L"", c->fps_ignore, 256, path);    // never count these, comma separated
    c->fahrenheit  = geti(path, L"Overlay", L"Fahrenheit", 0) != 0;
    c->elevate     = geti(path, L"Overlay", L"RunElevated", 1) != 0;
    c->gpu         = clampi(geti(path, L"Overlay", L"GpuIndex", 0), 0, 15);
    c->gauge_max_c = clampi(geti(path, L"Overlay", L"GaugeMaxC", c->gauge_max_c), 60, 85);     // never above 85
    c->red_c       = clampi(geti(path, L"Overlay", L"RedZoneC", c->red_c), 50, c->gauge_max_c - 1);
    c->first_run   = GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES;
    c->tip_hidden  = geti(path, L"Overlay", L"ClosedTipShown", 0) != 0;

    GuardCfg* g = &c->guard;
    g->enabled      = geti(path, L"Guard", L"Enabled", 1) != 0;
    g->action       = clampi(geti(path, L"Guard", L"Action", g->action), 0, ACT_COUNT - 1);
    c->guard_sound  = geti(path, L"Guard", L"Sound", 1) != 0;
    c->guard_throttle = geti(path, L"Guard", L"ThrottleOnWarning", 0) != 0;
    g->pw_warn      = getf(path, L"Guard", L"PowerWarnW", g->pw_warn, 100, 1500);
    g->pw_trip      = getf(path, L"Guard", L"PowerTripW", g->pw_trip, 100, 1500);
    g->v_warn       = getf(path, L"Guard", L"RailWarnV", g->v_warn, 10, 12.5f);
    g->v_trip       = getf(path, L"Guard", L"RailTripV", g->v_trip, 10, 12.5f);
    g->drop_warn    = getf(path, L"Guard", L"DropWarnV", g->drop_warn, 0.05f, 3);
    g->drop_trip    = getf(path, L"Guard", L"DropTripV", g->drop_trip, 0.05f, 3);
    g->r_warn_ratio = getf(path, L"Guard", L"ResistanceWarnRatio", g->r_warn_ratio, 1.05f, 10);
    g->r_trip_ratio = getf(path, L"Guard", L"ResistanceTripRatio", g->r_trip_ratio, 1.05f, 10);
    g->pin_warn     = getf(path, L"Guard", L"PinWarnA", g->pin_warn, 1, 30);
    g->pin_trip     = getf(path, L"Guard", L"PinTripA", g->pin_trip, 1, 30);
    g->safe_w       = getf(path, L"Guard", L"SafePowerW", g->safe_w, 30, 600);
    g->load_min_w   = getf(path, L"Guard", L"LoadMinW", g->load_min_w, 20, 600);
    g->idle_w       = getf(path, L"Guard", L"IdleBelowW", g->idle_w, 10, 400);
    // 1.3 tightened the cut-off ratio from x2.0 to x1.6. Every earlier version wrote its default into the file,
    // so a saved 2.000 is that old default, not a choice: move it once. Any other saved value is the user's own.
    if (geti(path, L"Guard", L"LimitsVersion", 1) < 2) {
        if (fabsf(g->r_trip_ratio - 2.0f) < 0.0005f) g->r_trip_ratio = 1.6f;
        if (!c->first_run) { setf(path, L"Guard", L"ResistanceTripRatio", g->r_trip_ratio); seti(path, L"Guard", L"LimitsVersion", 2); }
    }
    if (g->r_trip_ratio < g->r_warn_ratio) g->r_trip_ratio = g->r_warn_ratio;
    g->r_base_slot  = getf(path, L"Guard", L"PathSlotMilliohm", 0, 0, 200);
    g->r_base_idle  = getf(path, L"Guard", L"PathIdleMilliohm", 0, 0, 200);
    if (g->pw_trip < g->pw_warn) g->pw_trip = g->pw_warn;
    if (g->v_trip > g->v_warn) g->v_trip = g->v_warn;
    GetPrivateProfileStringW(L"Guard", L"NeverClose", L"", c->exclude, 512, path);

    for (int i = 0; i < HK_COUNT; i++) {
        wchar_t b[64];
        if (GetPrivateProfileStringW(L"Hotkeys", HK_NAMES[i], L"", b, 64, path) && b[0]) parse_hotkey(b, &c->hk_mod[i], &c->hk_vk[i]);
    }
}

void config_save(const Config* c, const wchar_t* path) {
    seti(path, L"Overlay", L"Mode", c->mode);
    seti(path, L"Overlay", L"Theme", c->theme);
    seti(path, L"Overlay", L"Position", c->corner);
    seti(path, L"Overlay", L"Monitor", c->monitor);
    seti(path, L"Overlay", L"X", c->x);
    seti(path, L"Overlay", L"Y", c->y);
    seti(path, L"Overlay", L"AnchorRight", c->anchor_r);
    seti(path, L"Overlay", L"AnchorBottom", c->anchor_b);
    seti(path, L"Overlay", L"Margin", c->margin);
    seti(path, L"Overlay", L"ScalePercent", c->scale_pct);
    seti(path, L"Overlay", L"OpacityPercent", c->opacity_pct);
    seti(path, L"Overlay", L"RefreshMs", c->interval_ms);
    seti(path, L"Overlay", L"Visible", c->visible);
    seti(path, L"Overlay", L"ShowFps", c->show_fps);
    seti(path, L"Overlay", L"FpsEngine", c->fps_engine);
    WritePrivateProfileStringW(L"Overlay", L"FpsApp", c->fps_app, path);
    WritePrivateProfileStringW(L"Overlay", L"FpsIgnore", c->fps_ignore, path);
    seti(path, L"Overlay", L"Fahrenheit", c->fahrenheit);
    seti(path, L"Overlay", L"RunElevated", c->elevate);
    seti(path, L"Overlay", L"GpuIndex", c->gpu);
    seti(path, L"Overlay", L"RedZoneC", c->red_c);
    seti(path, L"Overlay", L"GaugeMaxC", c->gauge_max_c);
    seti(path, L"Overlay", L"ClosedTipShown", c->tip_hidden);
    seti(path, L"Plain", L"ScalePercent", c->plain_scale_pct);
    {   wchar_t b[256]; b[0] = 0;                                  // e.g. Hide=clock,vcore,limit
        for (int i = 0; i < PR_COUNT; i++) if (c->plain_hide >> i & 1) { if (b[0]) lstrcatW(b, L","); lstrcatW(b, render_plain_row_key(i)); }
        WritePrivateProfileStringW(L"Plain", L"Hide", b, path);
    }

    const GuardCfg* g = &c->guard;
    seti(path, L"Guard", L"Enabled", g->enabled);
    seti(path, L"Guard", L"Action", g->action);
    seti(path, L"Guard", L"Sound", c->guard_sound);
    seti(path, L"Guard", L"ThrottleOnWarning", c->guard_throttle);
    setf(path, L"Guard", L"PowerWarnW", g->pw_warn);
    setf(path, L"Guard", L"PowerTripW", g->pw_trip);
    setf(path, L"Guard", L"RailWarnV", g->v_warn);
    setf(path, L"Guard", L"RailTripV", g->v_trip);
    setf(path, L"Guard", L"DropWarnV", g->drop_warn);
    setf(path, L"Guard", L"DropTripV", g->drop_trip);
    setf(path, L"Guard", L"ResistanceWarnRatio", g->r_warn_ratio);
    setf(path, L"Guard", L"ResistanceTripRatio", g->r_trip_ratio);
    seti(path, L"Guard", L"LimitsVersion", 2);
    setf(path, L"Guard", L"PinWarnA", g->pin_warn);
    setf(path, L"Guard", L"PinTripA", g->pin_trip);
    setf(path, L"Guard", L"SafePowerW", g->safe_w);
    setf(path, L"Guard", L"LoadMinW", g->load_min_w);
    setf(path, L"Guard", L"IdleBelowW", g->idle_w);
    setf(path, L"Guard", L"PathSlotMilliohm", g->r_base_slot);     // renamed in 1.2: the estimate changed, so an older baseline is not reused
    setf(path, L"Guard", L"PathIdleMilliohm", g->r_base_idle);
    WritePrivateProfileStringW(L"Guard", L"NeverClose", c->exclude, path);

    for (int i = 0; i < HK_COUNT; i++) {
        wchar_t b[64]; config_hotkey_text(c->hk_mod[i], c->hk_vk[i], b);
        WritePrivateProfileStringW(L"Hotkeys", HK_NAMES[i], b, path);
    }
}
