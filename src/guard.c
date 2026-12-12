// Hotspot Overlay - 12V connector guard (pure decision logic, no side effects)
//
// What software can and cannot see
// --------------------------------
// The card measures total power, and (through the driver's power monitor) the voltage that
// arrives at its 16-pin input. Per-pin current is invisible on almost every
// card, so the guard watches the things a failing connection changes:
//
//   1. Power above the connector rating        (always available, from the driver)
//   2. Rail voltage sagging under load         (read from the driver, four times a second)
//   3. Voltage lost across cable + connector, expressed as path resistance and
//      compared with a baseline learned while the connection was healthy
//   4. Per-pin current, on the few cards that report it
//   5. The driver's own "power brake" flag
//
// Fewer conducting pins means higher path resistance, so (3) is the closest a
// software-only tool gets to noticing an uneven connector before it overheats.
// It is an early warning and a cut-off, not a substitute for a seated cable.
#include "app.h"
#include <stdio.h>

void guard_defaults(GuardCfg* c) {
    c->enabled = 1; c->action = ACT_KILL_SLEEP; c->dry_run = 0;
    // Where the limits come from (Intel ATX 3.0 / 3.1 design guide, PCI-SIG CEM 5.x):
    //   power    the 12V-2x6 / 12VHPWR connector is rated 600 W sustained and 55 A; 55 A x 12 V = 660 W.
    //   voltage  the power supply must hold +12 V between 11.20 V and 12.60 V at the connector (+5 % / -7 %,
    //            with 11.20 V printed as the minimum); the card itself must tolerate down to 11.04 V (-8 %).
    //            A healthy RTX 5090 reads about 11.8-11.9 V at full load, so 11.60 V is already unusual, and
    //            11.20 V means the supply is out of specification at the card.
    //   drop     volts lost between the slot's 12 V and the 16-pin's 12 V. A short, healthy cable loses about
    //            0.1 V at 50 A; a long thin one that is still within specification can lose about 0.3 V. These
    //            two limits need no history, so they sit above that.
    //   ratio    path resistance against the baseline learned on this PC while healthy. Six pins share the
    //            current: with four of them doing the work the path reads about x1.5, with three about x2.0.
    //            The cut-off sits at x1.6 (it was x2.0 until 1.3): at 600 W four pins already carry 12.5 A
    //            each against a 9.2 A rating, so waiting for the third pin to go was waiting too long.
    //   pin      each pin is rated 9.2 A (9.5 A is the contact maker's own figure). Only a few cards report pins.
    c->pw_warn = 615.0f;  c->pw_trip = 660.0f;
    c->v_warn = 11.60f;   c->v_trip = 11.20f;
    c->drop_warn = 0.45f; c->drop_trip = 0.70f;
    c->r_warn_ratio = 1.4f; c->r_trip_ratio = 1.6f;
    c->pin_warn = 9.2f;   c->pin_trip = 10.5f;
    c->safe_w = 250.0f;   c->load_min_w = 150.0f; c->idle_w = 120.0f;
    c->r_base_slot = 0; c->r_base_idle = 0;
}

#define R_WARN_MIN_DROP 0.12f       // volts that must really be lost before "resistance rising" may warn ...
#define R_TRIP_MIN_DROP 0.20f       // ... and before "resistance over the cut-off ratio" may trip. On a short, low-resistance
                                    // cable (about 2.7 mOhm) x1.6 reaches 0.20 V near 46 A, which is where four pins sharing
                                    // the load go past their rating; at lighter loads the same ratio leaves every pin inside it.

static void clear_rail_counters(Guard* g) {
    g->n_vwarn = g->n_vtrip = g->n_dwarn = g->n_dtrip = g->n_rwarn = g->n_rtrip = g->n_pwarn = g->n_ptrip = 0;
}

void guard_ack(Guard* g) {
    g->state = GS_OK; g->final_done = 0; g->reason_code = 0; g->reason[0] = 0;
    g->t_over_trip = 0; g->t_brake = 0; g->t_safe_since = 0;
    clear_rail_counters(g);
}

static void count(int cond, int* n) { if (cond) { if (*n < 1000) (*n)++; } else *n = 0; }
// How many readings in a row a fault must last. The driver delivers four a second, a bridge like HWiNFO one
// every second or two, so the rule is a duration (never fewer than min_n readings), not a fixed count.
static int need(float seconds, int min_n, float poll_dt) {
    int n = (int)ceilf(seconds / (poll_dt > 0.05f ? poll_dt : 1.0f) - 0.01f);
    return n < min_n ? min_n : n;
}

int guard_step(Guard* g, GuardCfg* c, const GuardIn* in) {
    int ev = 0;
    double dt = g->t_prev > 0 ? in->t - g->t_prev : 0;
    g->t_prev = in->t;
    if (dt < 0) dt = 0;
    if (dt > 5.0) {                       // resume from sleep, debugger, stalled driver: start timing afresh
        dt = 0; g->t_over_trip = 0; g->t_brake = 0; g->ema_init = 0; clear_rail_counters(g);
    }

    int pw_ok   = VALID(in->power_w) && in->power_w >= 0 && in->power_w < 2000;
    int rail_ok = in->rail_fresh && VALID(in->rail_v) && in->rail_v > 9.0f && in->rail_v < 14.5f;
    int railw_ok = in->rail_fresh && VALID(in->rail_w) && in->rail_w >= 0 && in->rail_w < 2000;
    // Power through the connector: the rail's own reading when present, otherwise
    // board power (an upper bound, since the slot supplies part of it).
    float conn_w = railw_ok ? in->rail_w : (pw_ok ? in->power_w : NA);
    g->conn_w = conn_w;

    if (!VALID(conn_w)) { if (g->t_blind == 0) g->t_blind = in->t; g->blind = (in->t - g->t_blind) > 3.0; }
    else { g->t_blind = 0; g->blind = 0; }

    int warn = 0, trip = 0, code = 0;
    wchar_t why[96]; why[0] = 0;
#define WARN(k, ...) do { if (!trip && !warn) { warn = 1; code = (k); _snwprintf(why, 96, __VA_ARGS__); } } while (0)
#define TRIP(k, ...) do { if (!trip) { trip = 1; code = (k); _snwprintf(why, 96, __VA_ARGS__); } } while (0)

    // ---- 1. connector power -------------------------------------------------
    if (VALID(conn_w)) {
        if (!g->ema_init) { g->ema_w = conn_w; g->ema_init = 1; }
        else g->ema_w += (1.0f - expf(-(float)dt / 2.0f)) * (conn_w - g->ema_w);
        if (g->ema_w > c->pw_trip) g->t_over_trip += dt; else g->t_over_trip = 0;
    }

    // ---- 2-4. rail voltage, path resistance, pins: once per fresh rail poll --
    if (!rail_ok) {
        clear_rail_counters(g);
        g->drop = g->amps = g->ref_v = NA; g->ref_kind = 0;
    } else if (in->rail_seq != g->last_seq) {
        g->last_seq = in->rail_seq;
        double gap = in->t - g->t_poll;
        g->t_poll = in->t;
        // follows a faster cadence at once and a slower one gradually, so a fault is never judged on too few readings
        if (gap > 0.05 && gap < 10.0) g->poll_dt = (g->poll_dt <= 0 || gap < g->poll_dt) ? (float)gap : g->poll_dt + 0.3f * ((float)gap - g->poll_dt);
        int loaded = VALID(conn_w) && conn_w >= c->load_min_w;
        count(loaded && in->rail_v < c->v_warn, &g->n_vwarn);
        count(loaded && in->rail_v < c->v_trip, &g->n_vtrip);

        // d = how far the rail sits below its reference. With a slot-rail reading the
        // reference is the PCIe slot 12 V (same PSU, almost no current, so it cancels
        // PSU regulation); otherwise it is the rail's own idle level.
        int slot_ok = VALID(in->slot_v) && in->slot_v > 10.5f && in->slot_v < 14.0f;
        int kind = slot_ok ? 1 : 2;
        float d = (slot_ok ? in->slot_v : 0.0f) - in->rail_v;
        float amps = (VALID(conn_w) && in->rail_v > 1.0f) ? conn_w / in->rail_v : NA;
        if (g->idle_kind != kind) { g->idle_kind = kind; g->idle_n = 0; g->idle_d = 0; g->idle_a = 0; }
        if (VALID(conn_w) && conn_w < c->idle_w) {               // learn the no-load offset between the two sensors
            if (g->idle_n < 100000) g->idle_n++;
            float a = g->idle_n < 10 ? 1.0f / g->idle_n : 0.05f;
            g->idle_d += a * (d - g->idle_d);
            g->idle_a += a * ((VALID(amps) ? amps : 0.0f) - g->idle_a);          // ... and the current that was flowing while it was learned
        }
        float drop = NA;
        if (g->idle_n >= 5) drop = d - g->idle_d;
        else if (kind == 1) drop = d;                            // no idle seen yet: raw slot - rail
        g->amps = amps; g->drop = drop; g->ref_kind = VALID(drop) ? kind : 0;
        g->ref_v = VALID(drop) ? in->rail_v + drop : NA;

        if (VALID(drop) && VALID(amps) && amps >= 20.0f) {
            // Milliohm, as the slope between the idle point and now. An idle card still draws 6-10 A, so the
            // idle offset already contains some real loss; dividing by the full current would read low at
            // light load and climb with load, which looks like a rising resistance when nothing has changed.
            float da = g->idle_n >= 5 ? amps - g->idle_a : amps;
            float r = (drop > 0 && da >= 8.0f) ? drop / da * 1000.0f : 0.0f;
            if (!g->r_init || g->r_kind != kind) { g->r_s = r; g->r_init = 1; g->r_kind = kind; }
            else g->r_s += 0.35f * (r - g->r_s);
            float* base = kind == 1 ? &c->r_base_slot : &c->r_base_idle;
            if (*base <= 0 && g->state == GS_OK && amps >= 25.0f && g->idle_n >= 5) {
                if (g->learn_kind != kind) { g->learn_kind = kind; g->learn_sum = 0; g->learn_n = 0; }
                g->learn_sum += r;
                if (++g->learn_n >= need(30.0f, 60, g->poll_dt)) {
                    float b = g->learn_sum / g->learn_n;
                    *base = b < 2.0f ? 2.0f : b;                 // floor keeps the ratio test from going hair-trigger
                    g->learn_sum = 0; g->learn_n = 0; ev |= GE_BASELINE;
                }
            }
            count(drop > c->drop_warn, &g->n_dwarn);
            count(drop > c->drop_trip, &g->n_dtrip);
            // The ratio alone would be hair-trigger at light load, where a few millivolts of sensor noise move
            // it a lot, so each test also needs a real loss in volts. Measured on an RTX 5090: the drop reading
            // is steady to about 4 mV, and a healthy cable shows roughly 0.04 V at 22 A.
            // The smoothed value and the latest reading must both be over, so a short voltage dip cannot leave
            // the smoothed value counting on by itself after the dip has passed.
            count(*base > 0 && g->r_s > *base * c->r_warn_ratio && r > *base * c->r_warn_ratio && drop > R_WARN_MIN_DROP, &g->n_rwarn);
            count(*base > 0 && g->r_s > *base * c->r_trip_ratio && r > *base * c->r_trip_ratio && drop > R_TRIP_MIN_DROP, &g->n_rtrip);
        } else {
            g->n_dwarn = g->n_dtrip = g->n_rwarn = g->n_rtrip = 0;
        }

        float pmax = NA;
        for (int i = 0; i < in->pin_n && i < 6; i++)
            if (VALID(in->pin_a[i]) && in->pin_a[i] >= 0 && in->pin_a[i] < 60 && (!VALID(pmax) || in->pin_a[i] > pmax)) pmax = in->pin_a[i];
        count(VALID(pmax) && pmax > c->pin_warn, &g->n_pwarn);
        count(VALID(pmax) && pmax > c->pin_trip, &g->n_ptrip);
    }

    // ---- 5. driver power brake ------------------------------------------------
    if (in->brake && VALID(conn_w) && conn_w >= c->load_min_w) g->t_brake += dt; else g->t_brake = 0;

    // ---- verdict (most severe first) -------------------------------------------
    int n_trip = need(2.0f, 3, g->poll_dt), n_warn = need(1.0f, 2, g->poll_dt);     // sustained 2 s to act, 1 s to warn
    int n_rtrip = need(2.5f, 4, g->poll_dt), n_rwarn = need(1.5f, 3, g->poll_dt);
    if (g->n_ptrip >= n_trip)       TRIP(11, L"PIN CURRENT OVER %.1f A", c->pin_trip);
    if (g->n_vtrip >= n_trip)       TRIP(12, L"16-PIN RAIL AT %.2f V UNDER LOAD", in->rail_v);
    if (g->n_dtrip >= n_trip)       TRIP(13, L"CONNECTOR LOSING %.2f V", g->drop);
    if (g->n_rtrip >= n_rtrip)      TRIP(14, L"CONNECTOR RESISTANCE x%.1f", g->r_s / (g->r_kind == 1 ? c->r_base_slot : c->r_base_idle));
    if (g->t_over_trip >= 2.0)      TRIP(15, L"%.0f W THROUGH CONNECTOR", g->ema_w);
    if (g->n_pwarn >= n_warn)       WARN(1, L"PIN CURRENT ABOVE %.1f A", c->pin_warn);
    if (g->n_vwarn >= n_warn)       WARN(2, L"16-PIN RAIL SAGGING %.2f V", in->rail_v);
    if (g->n_dwarn >= n_warn)       WARN(3, L"CONNECTOR DROP %.2f V", g->drop);
    if (g->n_rwarn >= n_rwarn)      WARN(4, L"CONNECTOR RESISTANCE RISING");
    if (g->ema_init && VALID(conn_w) && g->ema_w > c->pw_warn) WARN(5, L"%.0f W EXCEEDS 600 W RATING", g->ema_w);
    if (g->t_brake >= 2.0)          WARN(6, L"GPU REPORTS POWER BRAKE");
#undef WARN
#undef TRIP

    if (!c->enabled) {
        if (g->state != GS_OK) { guard_ack(g); ev |= GE_CLEAR; }
        return ev;
    }

    switch (g->state) {
    case GS_OK:
    case GS_WARN:
        if (trip) goto begin_trip;
        if (warn) {
            if (g->state == GS_OK) { g->state = GS_WARN; ev |= GE_WARN; }
            g->t_warn_seen = in->t; g->reason_code = code; lstrcpynW(g->reason, why, 96);
        } else if (g->state == GS_WARN && in->t - g->t_warn_seen > 5.0) {
            g->state = GS_OK; g->reason[0] = 0; g->reason_code = 0; ev |= GE_CLEAR;
        }
        break;

    case GS_VERIFY1:
    case GS_VERIFY2: {
        // The load has to actually come off. Board power is the fast direct sensor.
        int safe = pw_ok && in->power_w < c->safe_w;
        if (safe) {
            if (g->t_safe_since == 0) g->t_safe_since = in->t;
            if (in->t - g->t_safe_since >= 1.0) { g->state = GS_LATCHED; g->t_latched = in->t; ev |= GE_SAFE; break; }
        } else g->t_safe_since = 0;
        if (in->t >= g->t_deadline) {
            if (g->state == GS_VERIFY1) { g->state = GS_VERIFY2; g->t_deadline = in->t + 4.0; ev |= GE_KILL2; }
            else { g->state = GS_LATCHED; g->t_latched = in->t; g->final_done = 1; ev |= GE_FINAL; }
        }
        break; }

    case GS_LATCHED:
        // Stay latched until acknowledged, but if the unsafe condition comes back
        // under load (game restarted, resume from sleep) cut it again.
        if (trip && c->action != ACT_ALARM && in->t - g->t_latched > 20.0) goto begin_trip;
        break;
    }
    return ev;

begin_trip:
    g->reason_code = code; lstrcpynW(g->reason, why, 96);
    g->trip_w = conn_w; g->t_safe_since = 0; g->final_done = 0;
    ev |= GE_TRIP;
    if (c->action == ACT_ALARM) { g->state = GS_LATCHED; g->t_latched = in->t; }
    else { g->state = GS_VERIFY1; g->t_deadline = in->t + 6.0; }
    g->t_over_trip = 0; clear_rail_counters(g);
    return ev;
}
