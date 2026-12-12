// Hotspot Overlay - software renderer (GDI+ flat API into a premultiplied ARGB DIB).
// No D3D device, no VRAM, nothing running between updates: one small CPU-side
// redraw per refresh, handed to the compositor with UpdateLayeredWindow.
#include "app.h"
#include <stdio.h>

// ---------------------------------------------------------------- GDI+ ------
typedef float REAL;
typedef DWORD ARGB;
typedef struct { REAL X, Y, Width, Height; } RectF;
typedef struct { REAL X, Y; } PointF;
typedef struct { UINT32 GdiplusVersion; void* DebugEventCallback; BOOL SuppressBackgroundThread; BOOL SuppressExternalCodecs; } GdipStartupInput;

int  WINAPI GdiplusStartup(ULONG_PTR*, const GdipStartupInput*, void*);
void WINAPI GdiplusShutdown(ULONG_PTR);
int  WINAPI GdipCreateBitmapFromScan0(INT, INT, INT, INT, BYTE*, void**);
int  WINAPI GdipGetImageGraphicsContext(void*, void**);
int  WINAPI GdipDeleteGraphics(void*);
int  WINAPI GdipDisposeImage(void*);
int  WINAPI GdipSetSmoothingMode(void*, int);
int  WINAPI GdipSetTextRenderingHint(void*, int);
int  WINAPI GdipSetPixelOffsetMode(void*, int);
int  WINAPI GdipGraphicsClear(void*, ARGB);
int  WINAPI GdipCreateSolidFill(ARGB, void**);
int  WINAPI GdipSetSolidFillColor(void*, ARGB);
int  WINAPI GdipDeleteBrush(void*);
int  WINAPI GdipCreateLineBrushFromRect(const RectF*, ARGB, ARGB, int, int, void**);
int  WINAPI GdipCreatePen1(ARGB, REAL, int, void**);
int  WINAPI GdipDeletePen(void*);
int  WINAPI GdipSetPenStartCap(void*, int);
int  WINAPI GdipSetPenEndCap(void*, int);
int  WINAPI GdipSetPenLineJoin(void*, int);
int  WINAPI GdipCreatePath(int, void**);
int  WINAPI GdipDeletePath(void*);
int  WINAPI GdipAddPathArc(void*, REAL, REAL, REAL, REAL, REAL, REAL);
int  WINAPI GdipAddPathLine2(void*, const PointF*, INT);
int  WINAPI GdipClosePathFigure(void*);
int  WINAPI GdipAddPathString(void*, const WCHAR*, INT, const void*, INT, REAL, const RectF*, const void*);
int  WINAPI GdipFillPath(void*, void*, void*);
int  WINAPI GdipDrawPath(void*, void*, void*);
int  WINAPI GdipFillRectangle(void*, void*, REAL, REAL, REAL, REAL);
int  WINAPI GdipFillEllipse(void*, void*, REAL, REAL, REAL, REAL);
int  WINAPI GdipDrawArc(void*, void*, REAL, REAL, REAL, REAL, REAL, REAL);
int  WINAPI GdipDrawLine(void*, void*, REAL, REAL, REAL, REAL);
int  WINAPI GdipDrawLines(void*, void*, const PointF*, INT);
int  WINAPI GdipCreateFontFamilyFromName(const WCHAR*, void*, void**);
int  WINAPI GdipDeleteFontFamily(void*);
int  WINAPI GdipCreateFont(const void*, REAL, INT, int, void**);
int  WINAPI GdipDeleteFont(void*);
int  WINAPI GdipStringFormatGetGenericTypographic(void**);
int  WINAPI GdipCloneStringFormat(const void*, void**);
int  WINAPI GdipSetStringFormatFlags(void*, INT);
int  WINAPI GdipDeleteStringFormat(void*);
int  WINAPI GdipDrawString(void*, const WCHAR*, INT, const void*, const RectF*, const void*, const void*);
int  WINAPI GdipMeasureString(void*, const WCHAR*, INT, const void*, const RectF*, const void*, RectF*, INT*, INT*);
int  WINAPI GdipGetCellAscent(const void*, INT, UINT16*);
int  WINAPI GdipGetEmHeight(const void*, INT, UINT16*);
int  WINAPI GdipSaveImageToFile(void*, const WCHAR*, const CLSID*, const void*);
int  WINAPI GdipSetClipPath(void*, void*, int);
int  WINAPI GdipResetClip(void*);

#define PF_32PARGB 0x000E200B
#define RGBA(r, g, b, a) (((ARGB)(a) << 24) | ((ARGB)(r) << 16) | ((ARGB)(g) << 8) | (ARGB)(b))

// --------------------------------------------------------------- themes -----
enum { TF_NOBG = 1, TF_OUTLINE = 2, TF_SCANLINES = 4, TF_GLOW = 8, TF_MONO = 16 };

typedef struct Theme {
    const wchar_t* name;
    ARGB bg0, bg1, border;
    ARGB text, text2, dim;
    ARGB accent, track;
    ARGB cool, warm, hot;
    ARGB ok, warn, bad;
    const wchar_t* font_ui; const wchar_t* font_num;
    float radius; int flags;
} Theme;

static const Theme THEMES[] = {
    { L"Carbon",    0xF514171A, 0xF8090A0C, 0x24FFFFFF, 0xFFF4F6F7, 0xFFB4BCC2, 0xFF7B858D, 0xFF76B900, 0x1EFFFFFF,
                    0xFF76B900, 0xFFFFB300, 0xFFFF3D2E, 0xFF76B900, 0xFFFFB020, 0xFFFF3B3B, L"Segoe UI", L"Bahnschrift", 14, TF_GLOW },
    { L"Aurora",    0xF50C1230, 0xF81B0B33, 0x40A5B4FC, 0xFFFFFFFF, 0xFFC3CAFF, 0xFF8088D0, 0xFF22D3EE, 0x22A5B4FC,
                    0xFF22D3EE, 0xFFA78BFA, 0xFFFF4D8D, 0xFF34D399, 0xFFFBBF24, 0xFFFF4D6D, L"Segoe UI", L"Bahnschrift", 16, TF_GLOW },
    { L"Ember",     0xF51A130F, 0xF80C0806, 0x38FFB37A, 0xFFFFF4EA, 0xFFDDBBA2, 0xFF9A7E6C, 0xFFFF7A1A, 0x24FFB37A,
                    0xFFFFD166, 0xFFFF8C1A, 0xFFFF2E2E, 0xFFFFD166, 0xFFFF8C1A, 0xFFFF2E2E, L"Segoe UI", L"Bahnschrift", 12, TF_GLOW },
    { L"Arctic",    0xF8FAFCFE, 0xF8E8EEF4, 0x30101828, 0xFF111827, 0xFF4B5563, 0xFF7D8896, 0xFF2563EB, 0x1E101828,
                    0xFF0EA5E9, 0xFFF59E0B, 0xFFDC2626, 0xFF059669, 0xFFD97706, 0xFFDC2626, L"Segoe UI", L"Bahnschrift", 14, 0 },
    { L"Phosphor",  0xF6030C05, 0xF8010602, 0x5A33FF66, 0xFF8BFFA6, 0xFF4EDB74, 0xFF2F9A4E, 0xFF33FF66, 0x2433FF66,
                    0xFF33FF66, 0xFFD4FF33, 0xFFFF5533, 0xFF33FF66, 0xFFFFD633, 0xFFFF5533, L"Consolas", L"Consolas", 4, TF_SCANLINES | TF_GLOW | TF_MONO },
    { L"Synthwave", 0xF51B0B30, 0xF82C0A3F, 0x50FF4ECD, 0xFFFFEAFB, 0xFFE5ABFF, 0xFFA275CC, 0xFFFF4ECD, 0x26FF4ECD,
                    0xFF00E5FF, 0xFFFFD319, 0xFFFF2975, 0xFF00E5FF, 0xFFFFD319, 0xFFFF2975, L"Segoe UI", L"Bahnschrift", 10, TF_GLOW },
    { L"Ghost",     0x00000000, 0x00000000, 0x00000000, 0xFFFFFFFF, 0xFFF0F0F0, 0xFFDCDCDC, 0xFFFFFFFF, 0x50FFFFFF,
                    0xFF7CFFB2, 0xFFFFD666, 0xFFFF6B6B, 0xFF7CFFB2, 0xFFFFD666, 0xFFFF6B6B, L"Segoe UI", L"Bahnschrift", 12, TF_NOBG | TF_OUTLINE },
    { L"OLED",      0xFF000000, 0xFF000000, 0x48FFFFFF, 0xFFFFFFFF, 0xFFC4C4C4, 0xFF808080, 0xFFFFFFFF, 0x2AFFFFFF,
                    0xFFFFFFFF, 0xFFFFC233, 0xFFFF3B30, 0xFFFFFFFF, 0xFFFFC233, 0xFFFF3B30, L"Segoe UI", L"Bahnschrift", 6, 0 },
};
#define THEME_N ((int)(sizeof THEMES / sizeof THEMES[0]))

int render_theme_count(void) { return THEME_N; }
const wchar_t* render_theme_name(int i) { return THEMES[i < 0 || i >= THEME_N ? 0 : i].name; }
const wchar_t* render_mode_name(int i) {
    static const wchar_t* n[] = { L"Basic", L"Compact", L"Standard", L"Detailed", L"Plain" };
    return n[i < 0 || i >= MODE_COUNT ? 0 : i];
}

// ------------------------------------------------------------- context ------
typedef struct { int fam, size4, style; void* font; } FontSlot;
typedef struct RC {
    void* g; const Theme* th; float s; int blink;
    void* fam[2]; float ascent[2][2];           // [family][bold] ascent as a fraction of em
    FontSlot fc[28]; int nfc;
    void* fmt; void* brush;
} RC;
#define S(v) ((float)(v) * rc->s)

static ULONG_PTR s_token;

int render_init(void) {
    GdipStartupInput in = { 1, NULL, FALSE, TRUE };
    return GdiplusStartup(&s_token, &in, NULL) == 0;
}
void render_shutdown(void) { if (s_token) GdiplusShutdown(s_token); s_token = 0; }

static ARGB alpha(ARGB c, float a) {
    float base = (float)(c >> 24) * a;
    if (base < 0) base = 0;
    if (base > 255) base = 255;
    return (c & 0x00FFFFFF) | ((ARGB)(base + 0.5f) << 24);
}
static ARGB mix(ARGB a, ARGB b, float t) {
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    ARGB r = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        float x = (float)((a >> sh) & 255), y = (float)((b >> sh) & 255);
        r |= (ARGB)(x + (y - x) * t + 0.5f) << sh;
    }
    return r;
}
// Gauge scale: 30 C to s_gmax (85 C at most). Everything from s_red (80 C) up is the red zone.
static float s_red = 80.0f, s_gmax = 85.0f;     // refreshed from the config on every draw
static ARGB temp_color(const Theme* th, float t) {
    if (!VALID(t)) return th->dim;
    if (t >= s_red) return th->hot;
    float a = s_red - 28.0f, b = s_red - 4.0f;   // cool below a, fully amber from b up to the red line
    if (t <= a) return th->cool;
    if (t < b)  return mix(th->cool, th->warm, (t - a) / (b - a));
    return th->warm;
}
static float temp_frac(float t) {
    if (!VALID(t)) return 0;
    float f = (t - 30.0f) / (s_gmax - 30.0f);
    return f < 0.02f ? 0.02f : (f > 1 ? 1 : f);
}
static ARGB num_color(const Theme* th, float t) { return VALID(t) && t >= s_red ? th->hot : th->text; }

static void* family(const wchar_t* name) {
    void* f = NULL;
    if (GdipCreateFontFamilyFromName(name, NULL, &f) == 0 && f) return f;
    if (GdipCreateFontFamilyFromName(L"Segoe UI", NULL, &f) == 0 && f) return f;
    GdipCreateFontFamilyFromName(L"Arial", NULL, &f);
    return f;
}

static void rc_begin(RC* rc, void* g, const Theme* th, float scale, int blink) {
    ZeroMemory(rc, sizeof *rc);
    rc->g = g; rc->th = th; rc->s = scale; rc->blink = blink;
    rc->fam[0] = family(th->font_ui); rc->fam[1] = family(th->font_num);
    for (int f = 0; f < 2; f++) for (int b = 0; b < 2; b++) {
        UINT16 asc = 0, em = 0;
        rc->ascent[f][b] = 0.8f;
        if (rc->fam[f] && GdipGetCellAscent(rc->fam[f], b, &asc) == 0 && GdipGetEmHeight(rc->fam[f], b, &em) == 0 && em) rc->ascent[f][b] = (float)asc / em;
    }
    void* generic = NULL;
    GdipStringFormatGetGenericTypographic(&generic);
    GdipCloneStringFormat(generic, &rc->fmt);
    GdipSetStringFormatFlags(rc->fmt, 0x0004 | 0x0800 | 0x1000 | 0x4000);   // NoFitBlackBox | MeasureTrailingSpaces | NoWrap | NoClip
    GdipCreateSolidFill(0xFFFFFFFF, &rc->brush);
    GdipSetSmoothingMode(g, 4);         // anti-alias
    GdipSetPixelOffsetMode(g, 4);       // half-pixel offset: crisp hairlines
    GdipSetTextRenderingHint(g, 4);     // grayscale AA (ClearType cannot blend onto transparency)
}
static void rc_end(RC* rc) {
    for (int i = 0; i < rc->nfc; i++) GdipDeleteFont(rc->fc[i].font);
    if (rc->fmt) GdipDeleteStringFormat(rc->fmt);
    if (rc->brush) GdipDeleteBrush(rc->brush);
    for (int f = 0; f < 2; f++) if (rc->fam[f]) GdipDeleteFontFamily(rc->fam[f]);
}
static void* font(RC* rc, int fam, float size, int bold) {
    int size4 = (int)(size * 4.0f + 0.5f);
    for (int i = 0; i < rc->nfc; i++) if (rc->fc[i].fam == fam && rc->fc[i].size4 == size4 && rc->fc[i].style == bold) return rc->fc[i].font;
    void* f = NULL;
    if (GdipCreateFont(rc->fam[fam], size4 / 4.0f, bold ? 1 : 0, 2, &f) != 0 || !f) GdipCreateFont(rc->fam[fam], size4 / 4.0f, 0, 2, &f);
    if (f && rc->nfc < 28) { rc->fc[rc->nfc].fam = fam; rc->fc[rc->nfc].size4 = size4; rc->fc[rc->nfc].style = bold; rc->fc[rc->nfc].font = f; rc->nfc++; }
    return f;
}
static void* solid(RC* rc, ARGB c) { GdipSetSolidFillColor(rc->brush, c); return rc->brush; }

// ---------------------------------------------------------------- text ------
static float text_w(RC* rc, const wchar_t* str, float size, int fam, int bold, float track) {
    void* f = font(rc, fam, size, bold);
    int n = lstrlenW(str);
    if (!f || !n) return 0;
    RectF lay = { 0, 0, 0, 0 }, box = { 0, 0, 0, 0 };
    if (track == 0) { GdipMeasureString(rc->g, str, n, f, &lay, rc->fmt, &box, NULL, NULL); return box.Width; }
    float w = 0;
    for (int i = 0; i < n; i++) { GdipMeasureString(rc->g, str + i, 1, f, &lay, rc->fmt, &box, NULL, NULL); w += box.Width + (i < n - 1 ? track : 0); }
    return w;
}

// Draws on a baseline. align: 0 left, 1 centre, 2 right. Returns the advance width.
static float text(RC* rc, const wchar_t* str, float x, float base, float size, int fam, int bold, ARGB col, int align, float track) {
    int n = lstrlenW(str);
    if (!n) return 0;
    float w = text_w(rc, str, size, fam, bold, track);
    if (align == 1) x -= w / 2; else if (align == 2) x -= w;
    float top = base - size * rc->ascent[fam][bold ? 1 : 0];
    void* f = font(rc, fam, size, bold);
    int outline = (rc->th->flags & TF_OUTLINE) != 0;
    // No backdrop: the whole run goes into one outline, which gets a dark halo and then the fill, so text stays
    // readable over any scene. Winding fill (1), not the default alternate fill: Bahnschrift draws digits such as
    // "4" from strokes that cross, and alternate fill punches a hole wherever two of them overlap. One outline per
    // run, not per letter, so the halo of one letter never paints over its neighbour.
    void* path = NULL;
    if (outline && (GdipCreatePath(1, &path) != 0 || !path)) outline = 0;
    void* brush = solid(rc, col);
    RectF zero = { 0, 0, 0, 0 }, box;
    float cx = x;
    for (int i = 0; i < n; i += (track == 0 ? n : 1)) {
        int len = track == 0 ? n : 1;
        RectF lay = { cx, top, 0, 0 };
        if (outline) GdipAddPathString(path, str + i, len, rc->fam[fam], bold ? 1 : 0, size, &lay, rc->fmt);
        else GdipDrawString(rc->g, str + i, len, f, &lay, rc->fmt, brush);
        if (track != 0) { GdipMeasureString(rc->g, str + i, 1, f, &zero, rc->fmt, &box, NULL, NULL); cx += box.Width + track; }
    }
    if (path) {
        void* pen = NULL;
        if (outline) {
            GdipCreatePen1(0xB0000000, size < 12 * rc->s ? S(2.2f) : S(3.0f), 2, &pen);
            GdipSetPenLineJoin(pen, 2);
            GdipDrawPath(rc->g, pen, path);
            GdipFillPath(rc->g, brush, path);
            GdipDeletePen(pen);
        }
        GdipDeletePath(path);
    }
    return w;
}
// small caps-style label
static float label(RC* rc, const wchar_t* str, float x, float base, int align) {
    int mono = rc->th->flags & TF_MONO;
    return text(rc, str, x, base, S(mono ? 8.5f : 7.8f), 0, 1, rc->th->dim, align, S(mono ? 0.4f : 1.15f));
}
// value with a smaller unit suffix, left aligned
static float value_unit(RC* rc, const wchar_t* v, const wchar_t* unit, float x, float base, float size, ARGB col) {
    float w = text(rc, v, x, base, size, 1, 0, col, 0, 0);
    if (unit && unit[0]) w += S(2) + text(rc, unit, x + w + S(2), base, size * 0.56f, 0, 1, rc->th->dim, 0, 0);
    return w;
}

// -------------------------------------------------------------- shapes ------
static void* rrect(float x, float y, float w, float h, float r) {
    void* p = NULL;
    GdipCreatePath(0, &p);
    if (r > h / 2) r = h / 2;
    if (r > w / 2) r = w / 2;
    if (r < 0.5f) r = 0.5f;
    float d = r * 2;
    GdipAddPathArc(p, x, y, d, d, 180, 90);
    GdipAddPathArc(p, x + w - d, y, d, d, 270, 90);
    GdipAddPathArc(p, x + w - d, y + h - d, d, d, 0, 90);
    GdipAddPathArc(p, x, y + h - d, d, d, 90, 90);
    GdipClosePathFigure(p);
    return p;
}
static void fill_rr(RC* rc, float x, float y, float w, float h, float r, ARGB c) {
    void* p = rrect(x, y, w, h, r);
    GdipFillPath(rc->g, solid(rc, c), p);
    GdipDeletePath(p);
}
static void stroke_rr(RC* rc, float x, float y, float w, float h, float r, ARGB c, float width) {
    void* p = rrect(x, y, w, h, r); void* pen = NULL;
    GdipCreatePen1(c, width, 2, &pen);
    GdipDrawPath(rc->g, pen, p);
    GdipDeletePen(pen); GdipDeletePath(p);
}
static void line(RC* rc, float x0, float y0, float x1, float y1, ARGB c, float width) {
    void* pen = NULL;
    GdipCreatePen1(c, width, 2, &pen);
    GdipDrawLine(rc->g, pen, x0, y0, x1, y1);
    GdipDeletePen(pen);
}
static void dot(RC* rc, float cx, float cy, float r, ARGB c) {
    if (rc->th->flags & TF_OUTLINE) GdipFillEllipse(rc->g, solid(rc, 0xA0000000), cx - r - S(1.2f), cy - r - S(1.2f), (r + S(1.2f)) * 2, (r + S(1.2f)) * 2);
    GdipFillEllipse(rc->g, solid(rc, c), cx - r, cy - r, r * 2, r * 2);
}

static void card(RC* rc, float x, float y, float w, float h, float radius, ARGB edge) {
    const Theme* th = rc->th;
    if (th->flags & TF_NOBG) return;
    void* p = rrect(x + 0.5f, y + 0.5f, w - 1, h - 1, radius);
    RectF r = { x, y - 1, w, h + 2 }; void* lg = NULL;
    GdipCreateLineBrushFromRect(&r, th->bg0, th->bg1, 1, 3, &lg);
    GdipFillPath(rc->g, lg, p);
    GdipDeleteBrush(lg);
    if (th->flags & TF_SCANLINES) {
        GdipSetClipPath(rc->g, p, 0);
        void* b = solid(rc, alpha(th->accent, 0.055f));
        for (float yy = y + S(2); yy < y + h; yy += S(3)) GdipFillRectangle(rc->g, b, x, yy, w, S(1));
        GdipResetClip(rc->g);
    }
    void* pen = NULL;
    GdipCreatePen1(edge, edge == th->border ? 1.0f : S(1.6f), 2, &pen);
    GdipDrawPath(rc->g, pen, p);
    GdipDeletePen(pen); GdipDeletePath(p);
    if (edge == th->border && !(th->flags & TF_MONO)) {      // faint accent sheen along the top edge
        RectF tr = { x + radius, y, w - radius * 2, 1 }; void* tb = NULL;
        GdipCreateLineBrushFromRect(&tr, alpha(th->accent, 0.0f), alpha(th->accent, 0.55f), 0, 3, &tb);
        GdipFillRectangle(rc->g, tb, x + radius, y + 0.5f, (w - radius * 2) / 2, 1);
        GdipDeleteBrush(tb);
        GdipCreateLineBrushFromRect(&tr, alpha(th->accent, 0.55f), alpha(th->accent, 0.0f), 0, 3, &tb);
        GdipFillRectangle(rc->g, tb, x + w / 2, y + 0.5f, (w - radius * 2) / 2, 1);
        GdipDeleteBrush(tb);
    }
}

// 270 degree gauge. The lit part runs through the theme's cool-to-hot ramp.
static void ring(RC* rc, float cx, float cy, float r, float thick, float temp) {
    const Theme* th = rc->th;
    float frac = temp_frac(temp);
    void* pen = NULL;
    if (th->flags & TF_OUTLINE) {
        GdipCreatePen1(0x70000000, thick + S(2.4f), 2, &pen);
        GdipSetPenStartCap(pen, 2); GdipSetPenEndCap(pen, 2);
        GdipDrawArc(rc->g, pen, cx - r, cy - r, r * 2, r * 2, 135, 270);
        GdipDeletePen(pen);
    }
    GdipCreatePen1(th->track, thick, 2, &pen);
    GdipSetPenStartCap(pen, 2); GdipSetPenEndCap(pen, 2);
    GdipDrawArc(rc->g, pen, cx - r, cy - r, r * 2, r * 2, 135, 270);
    GdipDeletePen(pen);
    float fr = (s_red - 30.0f) / (s_gmax - 30.0f);          // the red zone is painted onto the track itself
    if (fr > 0.05f && fr < 0.995f) {
        GdipCreatePen1(alpha(th->hot, 0.62f), thick, 2, &pen);
        GdipSetPenEndCap(pen, 2);
        GdipDrawArc(rc->g, pen, cx - r, cy - r, r * 2, r * 2, 135 + 270 * fr, 270 * (1 - fr));
        GdipDeletePen(pen);
    }
    if (!VALID(temp)) return;
    ARGB tip = temp_color(th, temp);
    float sweep = 270.0f * frac;
    if (th->flags & TF_GLOW) {
        for (int k = 0; k < 2; k++) {
            GdipCreatePen1(alpha(tip, k ? 0.20f : 0.10f), thick * (k ? 1.8f : 2.9f), 2, &pen);
            GdipSetPenStartCap(pen, 2); GdipSetPenEndCap(pen, 2);
            GdipDrawArc(rc->g, pen, cx - r, cy - r, r * 2, r * 2, 135, sweep);
            GdipDeletePen(pen);
        }
    }
    int n = (int)(frac * 40) + 1;
    float step = sweep / n;
    for (int i = 0; i < n; i++) {
        float f0 = frac * i / n;
        ARGB c = temp_color(th, 30.0f + (f0 + frac / n) * (s_gmax - 30.0f));
        GdipCreatePen1(c, thick, 2, &pen);
        GdipDrawArc(rc->g, pen, cx - r, cy - r, r * 2, r * 2, 135 + step * i, step + (i < n - 1 ? 0.8f : 0));
        GdipDeletePen(pen);
    }
    float a0 = 135.0f * 3.14159265f / 180.0f, a1 = (135.0f + sweep) * 3.14159265f / 180.0f;
    GdipFillEllipse(rc->g, solid(rc, temp_color(th, 30.0f)), cx + cosf(a0) * r - thick / 2, cy + sinf(a0) * r - thick / 2, thick, thick);
    GdipFillEllipse(rc->g, solid(rc, tip), cx + cosf(a1) * r - thick / 2, cy + sinf(a1) * r - thick / 2, thick, thick);
}

static void bar(RC* rc, float x, float y, float w, float h, float frac, ARGB c) {
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    fill_rr(rc, x, y, w, h, h / 2, rc->th->track);
    if (frac > 0.005f) fill_rr(rc, x, y, w * frac < h ? h : w * frac, h, h / 2, c);
}

// history sparkline with a soft fill underneath
static void spark(RC* rc, float x, float y, float w, float h, const float* data, int n, int pos, float lo, float hi, ARGB c) {
    PointF pts[HIST_N + 2]; int k = 0;
    if (n < 2 || hi <= lo) { line(rc, x, y + h - 0.5f, x + w, y + h - 0.5f, rc->th->track, 1); return; }
    float last = NA;
    for (int i = 0; i < n; i++) {
        float v = data[(pos - n + i + HIST_N * 2) % HIST_N];
        if (!VALID(v)) { if (!VALID(last)) continue; v = last; }
        last = v;
        float f = (v - lo) / (hi - lo);
        if (f < 0) f = 0;
        if (f > 1) f = 1;
        pts[k].X = x + w * (HIST_N - n + i) / (float)(HIST_N - 1);
        pts[k].Y = y + h - 1 - f * (h - 2);
        k++;
    }
    line(rc, x, y + h - 0.5f, x + w, y + h - 0.5f, rc->th->track, 1);
    if (k < 2) return;
    if (!(rc->th->flags & TF_OUTLINE)) {
        PointF poly[HIST_N + 2];
        memcpy(poly, pts, sizeof(PointF) * k);
        poly[k].X = pts[k - 1].X; poly[k].Y = y + h; poly[k + 1].X = pts[0].X; poly[k + 1].Y = y + h;
        void* p = NULL; void* lg = NULL; RectF r = { x, y - 1, w, h + 2 };
        GdipCreatePath(0, &p);
        GdipAddPathLine2(p, poly, k + 2);
        GdipClosePathFigure(p);
        GdipCreateLineBrushFromRect(&r, alpha(c, 0.34f), alpha(c, 0.02f), 1, 3, &lg);
        GdipFillPath(rc->g, lg, p);
        GdipDeleteBrush(lg); GdipDeletePath(p);
    }
    void* pen = NULL;
    if (rc->th->flags & TF_OUTLINE) {
        GdipCreatePen1(0x90000000, S(3.4f), 2, &pen); GdipSetPenLineJoin(pen, 2);
        GdipDrawLines(rc->g, pen, pts, k); GdipDeletePen(pen);
    }
    GdipCreatePen1(c, S(1.5f), 2, &pen); GdipSetPenLineJoin(pen, 2);
    GdipDrawLines(rc->g, pen, pts, k);
    GdipDeletePen(pen);
    dot(rc, pts[k - 1].X, pts[k - 1].Y, S(2.2f), c);
}

// ---------------------------------------------------------- formatting ------
static const wchar_t DASH[] = L"\x2013";

static void fmt_temp(wchar_t* b, float t, const Config* c, int decimals) {
    if (!VALID(t)) { lstrcpyW(b, DASH); return; }
    if (c->fahrenheit) t = t * 9.0f / 5.0f + 32.0f;
    _snwprintf(b, 16, decimals ? L"%.1f\xB0" : L"%.0f\xB0", t);
}
static void fmt_f(wchar_t* b, const wchar_t* f, float v) { if (VALID(v)) _snwprintf(b, 24, f, v); else lstrcpyW(b, DASH); }

static float disp_temp(const Snapshot* s) { return VALID(s->hotspot) ? s->hotspot : s->core; }
static const wchar_t* temp_label(const Snapshot* s) { return VALID(s->hotspot) ? L"HOTSPOT" : L"GPU CORE"; }

static ARGB state_color(const Theme* th, const Snapshot* s) {
    if (!s->g_enabled) return th->dim;
    switch (s->g_state) {
    case GS_OK:   return s->g_blind ? th->dim : th->ok;
    case GS_WARN: return th->warn;
    default:      return th->bad;
    }
}
static const wchar_t* state_text(const Snapshot* s) {
    if (!s->g_enabled) return L"12V OFF";
    switch (s->g_state) {
    case GS_OK:      return (s->g_blind || s->prot == PROT_UNVERIFIED) ? L"12V ?" : (s->rail_fresh ? L"12V OK" : L"PWR OK");
    case GS_WARN:    return L"12V WARN";
    case GS_LATCHED: return L"TRIPPED";
    default:         return L"12V TRIP";
    }
}

static void short_name(const Snapshot* s, wchar_t* out, int cch) {
    const char* n = s->gpu_name;
    if (strncmp(n, "NVIDIA ", 7) == 0) n += 7;
    if (strncmp(n, "GeForce ", 8) == 0) n += 8;
    int i = 0;
    for (; n[i] && i < cch - 1; i++) out[i] = (wchar_t)(unsigned char)(n[i] >= 'a' && n[i] <= 'z' ? n[i] - 32 : n[i]);
    out[i] = 0;
}

static void chip(RC* rc, float xr, float y, float h, const Snapshot* s) {
    const Theme* th = rc->th;
    ARGB c = state_color(th, s);
    const wchar_t* t = state_text(s);
    float fs = S(8.2f), tw = text_w(rc, t, fs, 0, 1, S(0.6f));
    float w = tw + S(23), x = xr - w;
    int hot = s->g_enabled && s->g_state >= GS_VERIFY1 && rc->blink;
    if (!(th->flags & TF_NOBG)) {
        fill_rr(rc, x, y, w, h, h / 2, alpha(c, hot ? 0.42f : 0.16f));
        stroke_rr(rc, x + 0.5f, y + 0.5f, w - 1, h - 1, h / 2, alpha(c, 0.55f), 1);
    }
    dot(rc, x + S(9.5f), y + h / 2, S(2.8f), c);
    text(rc, t, x + S(16), y + h / 2 + fs * 0.36f, fs, 0, 1, (th->flags & TF_NOBG) ? c : mix(c, th->text, 0.35f), 0, S(0.6f));
}

// ---- protection module: the kill switch's own status, separate from the connector reading ----
static ARGB prot_color(const Theme* th, const Snapshot* s) {
    switch (s->prot) { case PROT_ON: return th->ok; case PROT_OFF: return th->bad; default: return th->warn; }
}
static const wchar_t* prot_text(const Snapshot* s) {
    switch (s->prot) {
    case PROT_ON:         return L"PROTECTION ENABLED";
    case PROT_ALARM_ONLY: return L"ALARM ONLY";
    case PROT_UNVERIFIED: return L"PROTECTION NOT VERIFIED";
    default:              return L"PROTECTION OFF";
    }
}
// small shield: an active alarm wins over the armed state
static ARGB shield_color(const Theme* th, const Snapshot* s) {
    if (s->g_enabled && s->g_state != GS_OK) return state_color(th, s);
    return prot_color(th, s);
}
// shield glyph centred on (cx, cy). mark: 1 tick, 0 bar
static void shield(RC* rc, float cx, float cy, float sz, ARGB c, int mark) {
    static const float P[8][2] = { { 0, -0.56f }, { 0.46f, -0.38f }, { 0.46f, 0.06f }, { 0.30f, 0.36f },
                                   { 0, 0.58f }, { -0.30f, 0.36f }, { -0.46f, 0.06f }, { -0.46f, -0.38f } };
    PointF pts[8];
    for (int i = 0; i < 8; i++) { pts[i].X = cx + P[i][0] * sz; pts[i].Y = cy + P[i][1] * sz; }
    void* p = NULL; void* pen = NULL;
    GdipCreatePath(0, &p);
    GdipAddPathLine2(p, pts, 8);
    GdipClosePathFigure(p);
    if (rc->th->flags & TF_OUTLINE) {
        GdipCreatePen1(0xA0000000, sz * 0.30f, 2, &pen); GdipSetPenLineJoin(pen, 2);
        GdipDrawPath(rc->g, pen, p); GdipDeletePen(pen);
    }
    GdipFillPath(rc->g, solid(rc, alpha(c, 0.26f)), p);
    GdipCreatePen1(c, sz * 0.10f < 1.0f ? 1.0f : sz * 0.10f, 2, &pen); GdipSetPenLineJoin(pen, 2);
    GdipDrawPath(rc->g, pen, p);
    GdipDeletePen(pen); GdipDeletePath(p);
    GdipCreatePen1(c, sz * 0.13f < 1.2f ? 1.2f : sz * 0.13f, 2, &pen);
    GdipSetPenStartCap(pen, 2); GdipSetPenEndCap(pen, 2); GdipSetPenLineJoin(pen, 2);
    if (mark > 0) {
        PointF t[3] = { { cx - 0.20f * sz, cy + 0.02f * sz }, { cx - 0.04f * sz, cy + 0.19f * sz }, { cx + 0.23f * sz, cy - 0.15f * sz } };
        GdipDrawLines(rc->g, pen, t, 3);
    } else GdipDrawLine(rc->g, pen, cx - 0.17f * sz, cy + 0.02f * sz, cx + 0.17f * sz, cy + 0.02f * sz);
    GdipDeletePen(pen);
}
static void prot_bar(RC* rc, float x, float y, float w, float h, const Snapshot* s) {
    const Theme* th = rc->th;
    ARGB c = prot_color(th, s);
    static const wchar_t* acts[] = { L"ALARM", L"CLOSES GPU APPS", L"CLOSE + SLEEP", L"CLOSE + SHUT DOWN" };
    if (!(th->flags & TF_NOBG)) {
        fill_rr(rc, x, y, w, h, h / 2, alpha(c, 0.14f));
        stroke_rr(rc, x + 0.5f, y + 0.5f, w - 1, h - 1, h / 2, alpha(c, 0.50f), 1);
    }
    float fs = S(8.4f), as = S(7.4f);
    float tw = text_w(rc, prot_text(s), fs, 0, 1, S(0.9f));
    const wchar_t* a = s->prot == PROT_ON ? acts[s->g_action < 0 || s->g_action >= ACT_COUNT ? 0 : s->g_action] : NULL;
    if (a && h * 1.12f + tw + S(14) + text_w(rc, a, as, 0, 1, S(0.6f)) >= w - S(10)) a = NULL;      // no room for what happens on a trip
    // With the action on the right the label sits on the left; alone, shield and label are centred so that
    // half the pill is not left empty.
    float x0 = a ? x : x + (w - (h * 1.12f + tw + h * 0.38f)) / 2;
    if (x0 < x) x0 = x;
    shield(rc, x0 + h * 0.62f, y + h / 2, h * 0.62f, c, s->prot == PROT_ON);
    ARGB tc = (th->flags & TF_NOBG) ? c : mix(c, th->text, 0.40f);
    text(rc, prot_text(s), x0 + h * 1.12f, y + h / 2 + fs * 0.36f, fs, 0, 1, tc, 0, S(0.9f));
    if (a) text(rc, a, x + w - S(11), y + h / 2 + as * 0.36f, as, 0, 1, th->dim, 2, S(0.6f));
}

// label over value, the building block of every grid
static void cell(RC* rc, float x, float y, const wchar_t* lab, const wchar_t* val, const wchar_t* unit, float size, ARGB col) {
    label(rc, lab, x, y + S(9), 0);
    value_unit(rc, val, unit, x, y + S(9) + size * 0.98f + S(4), size, col);
}

// ---------------------------------------------------------------- modes -----
#define MICRO_W 174
#define MICRO_H 46
#define COMPACT_H 46
#define COMPACT_CELL 63
#define STD_W 238
#define STD_H 334
#define DET_W 324

static int compact_cells(const Config* c, const Snapshot* s) { return 4 + (s->rail_fresh ? 1 : 0) + (c->show_fps && s->fps_ok ? 1 : 0); }
static int detail_h(const Snapshot* s) { return 422 + (s->rail_fresh ? 50 : 0) + 108; }

static void draw_micro(RC* rc, const Config* c, const Snapshot* s, ARGB edge) {
    const Theme* th = rc->th; wchar_t b[24];
    float t = disp_temp(s);
    card(rc, 0, 0, S(MICRO_W), S(MICRO_H), S(th->radius * 1.7f), edge);
    ring(rc, S(24), S(23.5f), S(12.5f), S(3.4f), t);
    fmt_temp(b, t, c, 0);
    text(rc, b, S(45), S(32), S(25), 1, 0, num_color(th, t), 0, 0);
    label(rc, temp_label(s), S(100), S(20), 0);
    ARGB sc = state_color(th, s);
    dot(rc, S(103), S(31), S(2.8f), sc);
    text(rc, state_text(s), S(110), S(34), S(8.6f), 0, 1, th->text2, 0, S(0.3f));
    shield(rc, S(MICRO_W - 15), S(23), S(17), shield_color(th, s), s->prot == PROT_ON && s->g_state == GS_OK);
}

static void draw_compact(RC* rc, const Config* c, const Snapshot* s, ARGB edge) {
    const Theme* th = rc->th; wchar_t b[24];
    int n = compact_cells(c, s), i = 0;
    float w = S(18 + n * COMPACT_CELL + 24), t = disp_temp(s);
    card(rc, 0, 0, w, S(COMPACT_H), S(th->radius), edge);
#define CELLX (S(18 + i * COMPACT_CELL))
#define SEP if (i) line(rc, CELLX - S(9), S(12), CELLX - S(9), S(35), alpha(th->dim, 0.35f), 1)
    fmt_temp(b, t, c, 0);
    label(rc, temp_label(s), CELLX, S(17), 0);
    text(rc, b, CELLX, S(37), S(19), 1, 0, num_color(th, t), 0, 0);
    fill_rr(rc, CELLX, S(40), S(30), S(2.2f), S(1.1f), temp_color(th, t)); i++;
    SEP; fmt_temp(b, s->core, c, 0);            cell(rc, CELLX, S(8), L"CORE", b, L"", S(17), th->text2); i++;
    SEP; fmt_f(b, L"%.0f", s->power_w);         cell(rc, CELLX, S(8), L"POWER", b, L"W", S(17), th->text2); i++;
    if (s->rail_fresh) { SEP; fmt_f(b, L"%.2f", s->rail_v); cell(rc, CELLX, S(8), L"16-PIN", b, L"V", S(17), th->text2); i++; }
    SEP; fmt_f(b, L"%.0f", s->util);            cell(rc, CELLX, S(8), L"LOAD", b, L"%", S(17), th->text2); i++;
    if (c->show_fps && s->fps_ok) { SEP; fmt_f(b, L"%.0f", s->fps); cell(rc, CELLX, S(8), L"FPS", b, L"", S(17), th->text2); i++; }
#undef CELLX
#undef SEP
    shield(rc, w - S(17), S(23), S(17), shield_color(th, s), s->prot == PROT_ON && s->g_state == GS_OK);
}

static void big_temp(RC* rc, const Config* c, const Snapshot* s, float cx, float base, float size) {
    const Theme* th = rc->th; wchar_t b[24];
    float t = disp_temp(s);
    if (!VALID(t)) { text(rc, DASH, cx, base, size, 1, 0, th->dim, 1, 0); return; }
    _snwprintf(b, 24, L"%.0f", c->fahrenheit ? t * 9.0f / 5.0f + 32.0f : t);
    float w = text_w(rc, b, size, 1, 0, 0);
    text(rc, b, cx - w / 2, base, size, 1, 0, num_color(th, t), 0, 0);
    text(rc, L"\xB0", cx + w / 2 + S(1), base - size * 0.30f, size * 0.46f, 1, 0, temp_color(th, t), 0, 0);
}

static void draw_standard(RC* rc, const Config* c, const Snapshot* s, ARGB edge) {
    const Theme* th = rc->th; wchar_t b[32], n[40];
    float W = S(STD_W), cx = W / 2, cy = S(122), t = disp_temp(s);
    card(rc, 0, 0, W, S(STD_H), S(th->radius), edge);
    short_name(s, n, 40);
    label(rc, n, S(16), S(25), 0);
    chip(rc, W - S(13), S(12), S(19), s);

    ring(rc, cx, cy, S(64), S(9), t);
    big_temp(rc, c, s, cx, cy + S(18), S(58));
    label(rc, temp_label(s), cx, cy + S(38), 1);
    if (VALID(s->hot_max)) {
        wchar_t p[32]; fmt_temp(b, s->hot_max, c, 0); _snwprintf(p, 32, L"PEAK %ls", b);
        text(rc, p, cx, cy + S(61), S(8), 0, 1, th->dim, 1, S(0.8f));
    }

    float x0 = S(17), cw = (W - S(34)) / 3, y = S(208);
    fmt_temp(b, s->core, c, 0);              cell(rc, x0, y, L"CORE", b, L"", S(18), th->text);
    fmt_temp(b, s->memjn, c, 0);             cell(rc, x0 + cw, y, L"MEMORY", b, L"", S(18), th->text);
    fmt_f(b, L"%.0f", s->fan_rpm);           cell(rc, x0 + cw * 2, y, L"FAN", b, L"RPM", S(18), th->text);
    y += S(42);
    fmt_f(b, L"%.0f", s->power_w);           cell(rc, x0, y, L"POWER", b, L"W", S(18), th->text);
    if (s->rail_fresh) { fmt_f(b, L"%.2f", s->rail_v); cell(rc, x0 + cw, y, L"16-PIN", b, L"V", S(18), th->text); }
    else { fmt_f(b, L"%.1f", s->vram_used); cell(rc, x0 + cw, y, L"VRAM", b, L"GB", S(18), th->text); }
    // While a game is being counted its frame rate takes the load cell (load sits near 100 % in a game anyway).
    // FPS used to share the 16-pin cell, so it never appeared once the rail reading was there.
    if (c->show_fps && s->fps_ok) { fmt_f(b, L"%.0f", s->fps); cell(rc, x0 + cw * 2, y, L"FPS", b, L"", S(18), th->text); }
    else { fmt_f(b, L"%.0f", s->util);       cell(rc, x0 + cw * 2, y, L"LOAD", b, L"%", S(18), th->text); }

    prot_bar(rc, S(13), S(291), W - S(26), S(24), s);

    float cap = VALID(s->limit_max_w) && s->limit_max_w > 600 ? s->limit_max_w : 600.0f;
    bar(rc, S(17), S(STD_H - 11), W - S(34), S(3), VALID(s->power_w) ? s->power_w / cap : 0,
        VALID(s->power_w) && s->power_w > c->guard.pw_warn ? th->warn : th->accent);
}

static void row(RC* rc, float x0, float x1, float base, const wchar_t* lab, const wchar_t* val, ARGB col) {
    label(rc, lab, x0, base - S(1), 0);
    text(rc, val, x1, base, S(16.5f), 1, 0, col, 2, 0);
}

static void draw_detailed(RC* rc, const Config* c, const Snapshot* s, ARGB edge) {
    const Theme* th = rc->th; wchar_t b[40], b2[40], n[40];
    float W = S(DET_W), H = S(detail_h(s)), L = S(17), R = W - S(17), t = disp_temp(s);
    card(rc, 0, 0, W, H, S(th->radius), edge);

    // header
    short_name(s, n, 40);
    label(rc, n, L, S(26), 0);
    if (c->show_fps && s->fps_ok) {
        float wu = text(rc, L"FPS", R, S(26), S(7.8f), 0, 1, th->dim, 2, S(1.0f));
        _snwprintf(b, 40, L"%.0f", s->fps);
        float wv = text(rc, b, R - wu - S(5), S(27), S(17), 1, 0, th->text, 2, 0);
        _snwprintf(b, 40, L"1%% LOW %.0f", s->fps_low);
        text(rc, b, R - wu - wv - S(14), S(26), S(7.8f), 0, 1, th->dim, 2, S(0.6f));
    } else if (c->show_fps) {
        text(rc, s->elevated ? L"NO FRAMES" : L"FPS NEEDS ADMIN", R, S(26), S(7.8f), 0, 1, th->dim, 2, S(0.8f));
    }

    // gauge + temperature column
    float cx = S(74), cy = S(98);
    ring(rc, cx, cy, S(49), S(7.5f), t);
    big_temp(rc, c, s, cx, cy + S(13), S(42));
    label(rc, temp_label(s), cx, cy + S(30), 1);
    float cxl = S(150);
    fmt_temp(b, s->core, c, 1);   row(rc, cxl, R, S(68), L"CORE", b, th->text);
    line(rc, cxl, S(77.5f), R, S(77.5f), alpha(th->dim, 0.22f), 1);
    fmt_temp(b, s->memjn, c, 0);  row(rc, cxl, R, S(98), L"MEMORY", b, th->text);
    line(rc, cxl, S(107.5f), R, S(107.5f), alpha(th->dim, 0.22f), 1);
    fmt_temp(b, s->hot_max, c, 0); row(rc, cxl, R, S(128), L"PEAK", b, temp_color(th, s->hot_max));

    // history
    float y = S(164);
    {
        float lo = 1e9f, hi = -1e9f;
        for (int i = 0; i < s->h_n; i++) { float v = s->h_hot[(s->h_pos - 1 - i + HIST_N * 2) % HIST_N]; if (VALID(v)) { if (v < lo) lo = v; if (v > hi) hi = v; } }
        if (hi < lo) { lo = 30; hi = 60; }
        if (hi - lo < 12) { float m = (hi + lo) / 2; lo = m - 6; hi = m + 6; }
        label(rc, temp_label(s), L, y + S(9), 0);
        fmt_temp(b, t, c, 1); text(rc, b, R, y + S(10), S(13.5f), 1, 0, th->text, 2, 0);
        spark(rc, L, y + S(16), R - L, S(26), s->h_hot, s->h_n, s->h_pos, lo - 2, hi + 2, temp_color(th, t));
        y += S(50);
    }
    {
        float hi = 300;
        for (int i = 0; i < s->h_n; i++) { float v = s->h_pw[(s->h_pos - 1 - i + HIST_N * 2) % HIST_N]; if (VALID(v) && v > hi) hi = v; }
        label(rc, L"BOARD POWER", L, y + S(9), 0);
        if (VALID(s->power_w)) _snwprintf(b, 40, L"%.0f W", s->power_w); else lstrcpyW(b, DASH);
        text(rc, b, R, y + S(10), S(13.5f), 1, 0, th->text, 2, 0);
        spark(rc, L, y + S(16), R - L, S(26), s->h_pw, s->h_n, s->h_pos, 0, hi * 1.08f, th->accent);
        y += S(50);
    }
    if (s->rail_fresh) {
        float lo = 1e9f, hi = -1e9f;
        for (int i = 0; i < s->h_n; i++) { float v = s->h_v[(s->h_pos - 1 - i + HIST_N * 2) % HIST_N]; if (VALID(v)) { if (v < lo) lo = v; if (v > hi) hi = v; } }
        if (hi < lo) { lo = 11.8f; hi = 12.2f; }
        if (hi - lo < 0.3f) { float m = (hi + lo) / 2; lo = m - 0.15f; hi = m + 0.15f; }
        label(rc, L"16-PIN RAIL", L, y + S(9), 0);
        fmt_f(b, L"%.3f V", s->rail_v); text(rc, b, R, y + S(10), S(13.5f), 1, 0, th->text, 2, 0);
        spark(rc, L, y + S(16), R - L, S(26), s->h_v, s->h_n, s->h_pos, lo - 0.03f, hi + 0.03f, state_color(th, s));
        y += S(50);
    }

    // stats grid
    float cw = (R - L) / 3;
    y += S(6);
    fmt_f(b, L"%.0f", s->util);          cell(rc, L, y, L"LOAD", b, L"%", S(17), th->text);
    if (VALID(s->vram_used)) _snwprintf(b, 40, L"%.1f", s->vram_used); else lstrcpyW(b, DASH);
    if (VALID(s->vram_total)) _snwprintf(b2, 40, L"/ %.0f GB", s->vram_total); else b2[0] = 0;
    cell(rc, L + cw, y, L"VRAM", b, b2, S(17), th->text);
    fmt_f(b, L"%.0f", s->fan_rpm);
    if (VALID(s->fan_pct)) _snwprintf(b2, 40, L"RPM %.0f%%", s->fan_pct); else lstrcpyW(b2, L"RPM");
    cell(rc, L + cw * 2, y, L"FAN", b, b2, S(17), th->text);
    y += S(40);
    fmt_f(b, L"%.0f", s->clock_mhz);     cell(rc, L, y, L"CLOCK", b, L"MHz", S(17), th->text);
    fmt_f(b, L"%.0f", s->vcore_mv);      cell(rc, L + cw, y, L"VCORE", b, L"mV", S(17), th->text);
    fmt_f(b, L"%.0f", s->limit_w);       cell(rc, L + cw * 2, y, L"LIMIT", b, L"W", S(17), th->text);
    y += S(46);

    // connector panel
    float ph = S(100), px = S(9), pw = W - S(18);
    if (!(th->flags & TF_NOBG)) {
        fill_rr(rc, px, y, pw, ph, S(th->radius * 0.7f), alpha(th->text, 0.045f));
        stroke_rr(rc, px + 0.5f, y + 0.5f, pw - 1, ph - 1, S(th->radius * 0.7f), alpha(state_color(th, s), s->g_state == GS_OK ? 0.22f : 0.7f), 1);
    }
    label(rc, L"12V CONNECTOR", L, y + S(19), 0);
    chip(rc, W - S(16), y + S(7), S(18), s);
    float gy = y + S(27);
    ARGB vc = s->g_state == GS_OK ? th->text : state_color(th, s);
    if (s->rail_fresh) {
        fmt_f(b, L"%.2f", s->rail_v);    cell(rc, L, gy, L"RAIL", b, L"V", S(16), vc);
        fmt_f(b, L"%.2f", s->slot_v);    cell(rc, L + cw, gy, L"SLOT", b, L"V", S(16), th->text);
        if (VALID(s->g_drop)) _snwprintf(b, 40, L"%.0f", fabsf(s->g_drop) < 0.0005f ? 0.0f : s->g_drop * 1000.0f); else lstrcpyW(b, DASH);
        cell(rc, L + cw * 2, gy, L"DROP", b, L"mV", S(16), vc);
        gy += S(35);
        fmt_f(b, L"%.1f", VALID(s->rail_a) ? s->rail_a : s->g_amps); cell(rc, L, gy, L"CURRENT", b, L"A", S(16), th->text);
        fmt_f(b, L"%.1f", s->g_res);
        if (s->g_res_base > 0) _snwprintf(b2, 40, L"m\x3A9 / %.1f", s->g_res_base); else lstrcpyW(b2, L"m\x3A9");
        cell(rc, L + cw, gy, L"PATH R", b, b2, S(16), vc);
        cell(rc, L + cw * 2, gy, L"SOURCE", src_name(s->rail_src), L"", S(13.5f), th->text2);
    } else {
        fmt_f(b, L"%.0f", s->g_conn_w);  cell(rc, L, gy, L"POWER", b, L"W", S(16), vc);
        if (VALID(s->g_conn_w)) _snwprintf(b, 40, L"%.1f", s->g_conn_w / 12.0f); else lstrcpyW(b, DASH);
        cell(rc, L + cw, gy, L"EST. CURRENT", b, L"A", S(16), th->text);
        cell(rc, L + cw * 2, gy, L"RAIL VOLTS", L"n/a", L"", S(13.5f), th->dim);
        text(rc, L"Guarding on connector power: the card does not report", L, gy + S(50), S(8.4f), 0, 0, th->dim, 0, 0);
        text(rc, L"its 12V rail voltage right now.", L, gy + S(61), S(8.4f), 0, 0, th->dim, 0, 0);
    }
    y += ph + S(8);
    prot_bar(rc, px, y, pw, S(24), s);
    y += S(24);

    // footer
    _snwprintf(b, 40, L"%ls via %ls", VALID(s->hotspot) ? L"hotspot" : L"core temp", VALID(s->hotspot) ? src_name(s->hot_src) : L"driver");
    text(rc, b, L, y + S(17), S(8.2f), 0, 0, th->dim, 0, 0);
    if (s->rail_fresh) _snwprintf(b, 40, L"12V rail via %ls", src_name(s->rail_src)); else lstrcpyW(b, L"watching connector power");
    text(rc, b, R, y + S(17), S(8.2f), 0, 0, th->dim, 2, 0);
}

// ---- plain: every reading as a line of text. No gauge, no graphs, no panels, no glow. ----
#define PLAIN_W 200
#define PLAIN_ROW 15
#define PLAIN_GAP 6
#define PLAIN_MAX 24
#define PLAIN_GEAR_CX (PLAIN_W - 19)    // the options button: a small cog at the right end of the name line
#define PLAIN_GEAR_CY 18
#define PLAIN_GEAR_HIT 10               // half the side of the square that takes its click
typedef struct { const wchar_t* lab; wchar_t val[32], unit[24]; ARGB col; int gap, word; } PlainRow;
typedef struct { PlainRow* r; int n, group; unsigned hide; PlainRow spare; } PlainList;

// The readings that can be switched off, in PR_* order: the word used in hotspot.ini, and the name in the options panel.
static const struct { const wchar_t* key; const wchar_t* name; } PLAIN_ROWS[PR_COUNT] = {
    { L"core", L"Core" }, { L"memory", L"Memory" }, { L"peak", L"Peak" }, { L"power", L"Board power" }, { L"rail", L"16-pin rail" },
    { L"slot", L"Slot rail" }, { L"drop", L"Drop" }, { L"current", L"Current" }, { L"resistance", L"Path resistance" },
    { L"load", L"Load" }, { L"vram", L"VRAM" }, { L"fan", L"Fan" }, { L"clock", L"Clock" }, { L"vcore", L"Vcore" }, { L"limit", L"Power limit" },
    { L"fps", L"FPS" }, { L"low", L"1% low" }, { L"guard", L"Cable guard" }, { L"protection", L"Protection" }, { L"action", L"If unsafe" } };
const wchar_t* render_plain_row_key(int row) { return PLAIN_ROWS[row < 0 || row >= PR_COUNT ? 0 : row].key; }

// id < 0: a row that cannot be switched off. A switched-off row is still filled in, into a spare slot that is never drawn.
static PlainRow* prow(PlainList* l, int id, int group, const wchar_t* lab, const wchar_t* unit, ARGB col) {
    PlainRow* p = &l->spare;
    if (id < 0 || !(l->hide >> id & 1)) {
        p = &l->r[l->n < PLAIN_MAX - 1 ? l->n : PLAIN_MAX - 1];
        p->gap = l->n > 0 && group != l->group;                  // a little air where one group of readings ends and the next begins
        if (l->n < PLAIN_MAX - 1) l->n++;
        l->group = group;
    }
    p->lab = lab; p->col = col; p->word = 0; p->val[0] = 0; lstrcpynW(p->unit, unit, 24);
    return p;
}
// The same readings Detailed shows, in the same order of importance, less the ones switched off. Returns the number of rows.
static int plain_rows(const Config* c, const Snapshot* s, const Theme* th, PlainRow* r) {
    PlainList l; l.r = r; l.n = 0; l.group = 0; l.hide = c->plain_hide;
    // The two guard rows may be hidden while all is well, never while they have something to say:
    // a warning or a trip, or protection that is not fully on.
    if (s->g_enabled && s->g_state != GS_OK) l.hide &= ~(1u << PR_GUARD);
    if (s->prot != PROT_ON) l.hide &= ~(1u << PR_PROT);
    float t = disp_temp(s); PlainRow* p;
    static const wchar_t* acts[] = { L"ALARM", L"CLOSE GPU APPS", L"CLOSE + SLEEP", L"CLOSE + SHUT DOWN" };
    p = prow(&l, -1, 0, temp_label(s), L"", num_color(th, t));                        fmt_temp(p->val, t, c, 0);
    if (VALID(s->hotspot)) { p = prow(&l, PR_CORE, 0, L"CORE", L"", th->text);        fmt_temp(p->val, s->core, c, 1); }
    p = prow(&l, PR_MEMORY, 0, L"MEMORY", L"", th->text);                             fmt_temp(p->val, s->memjn, c, 0);
    p = prow(&l, PR_PEAK, 0, L"PEAK", L"", temp_color(th, s->hot_max));               fmt_temp(p->val, s->hot_max, c, 0);

    ARGB vc = s->g_state == GS_OK ? th->text : state_color(th, s);
    p = prow(&l, PR_POWER, 1, L"BOARD POWER", L"W", th->text);                        fmt_f(p->val, L"%.0f", s->power_w);
    if (s->rail_fresh) {
        p = prow(&l, PR_RAIL, 1, L"16-PIN RAIL", L"V", vc);                           fmt_f(p->val, L"%.2f", s->rail_v);
        p = prow(&l, PR_SLOT, 1, L"SLOT RAIL", L"V", th->text);                       fmt_f(p->val, L"%.2f", s->slot_v);
        p = prow(&l, PR_DROP, 1, L"DROP", L"mV", vc);
        if (VALID(s->g_drop)) _snwprintf(p->val, 32, L"%.0f", fabsf(s->g_drop) < 0.0005f ? 0.0f : s->g_drop * 1000.0f); else lstrcpyW(p->val, DASH);
        p = prow(&l, PR_CURRENT, 1, L"CURRENT", L"A", th->text);                      fmt_f(p->val, L"%.1f", VALID(s->rail_a) ? s->rail_a : s->g_amps);
        p = prow(&l, PR_PATHR, 1, L"PATH R", L"m\x3A9", vc);                          fmt_f(p->val, L"%.1f", s->g_res);
    } else {
        p = prow(&l, PR_RAIL, 1, L"CONNECTOR", L"W", vc);                             fmt_f(p->val, L"%.0f", s->g_conn_w);
        p = prow(&l, PR_CURRENT, 1, L"EST. CURRENT", L"A", th->text);
        if (VALID(s->g_conn_w)) _snwprintf(p->val, 32, L"%.1f", s->g_conn_w / 12.0f); else lstrcpyW(p->val, DASH);
        p = prow(&l, PR_RAIL, 1, L"RAIL VOLTS", L"", th->dim);                        lstrcpyW(p->val, L"N/A"); p->word = 1;
    }

    p = prow(&l, PR_LOAD, 2, L"LOAD", L"%", th->text);                                fmt_f(p->val, L"%.0f", s->util);
    p = prow(&l, PR_VRAM, 2, L"VRAM", L"GB", th->text);
    if (VALID(s->vram_used) && VALID(s->vram_total)) _snwprintf(p->val, 32, L"%.1f / %.0f", s->vram_used, s->vram_total); else fmt_f(p->val, L"%.1f", s->vram_used);
    p = prow(&l, PR_FAN, 2, L"FAN", L"RPM", th->text);
    if (VALID(s->fan_rpm) && VALID(s->fan_pct)) _snwprintf(p->val, 32, L"%.0f%%  %.0f", s->fan_pct, s->fan_rpm); else fmt_f(p->val, L"%.0f", s->fan_rpm);
    p = prow(&l, PR_CLOCK, 2, L"CLOCK", L"MHz", th->text);                            fmt_f(p->val, L"%.0f", s->clock_mhz);
    p = prow(&l, PR_VCORE, 2, L"VCORE", L"mV", th->text);                             fmt_f(p->val, L"%.0f", s->vcore_mv);
    p = prow(&l, PR_LIMIT, 2, L"POWER LIMIT", L"W", th->text);                        fmt_f(p->val, L"%.0f", s->limit_w);

    if (c->show_fps && s->fps_ok) {
        p = prow(&l, PR_FPS, 3, L"FPS", L"", th->text);                               fmt_f(p->val, L"%.0f", s->fps);
        p = prow(&l, PR_LOW, 3, L"1% LOW", L"", th->text);                            fmt_f(p->val, L"%.0f", s->fps_low);
    } else if (c->show_fps) {
        p = prow(&l, PR_FPS, 3, L"FPS", L"", th->dim);                                lstrcpyW(p->val, s->elevated ? L"NO FRAMES" : L"NEEDS ADMIN"); p->word = 1;
    }

    p = prow(&l, PR_GUARD, 4, L"CABLE GUARD", L"", state_color(th, s));               lstrcpynW(p->val, state_text(s), 32); p->word = 1;
    p = prow(&l, PR_PROT, 4, L"PROTECTION", L"", prot_color(th, s));                  p->word = 1;
    lstrcpyW(p->val, s->prot == PROT_ON ? L"ENABLED" : s->prot == PROT_ALARM_ONLY ? L"ALARM ONLY" : s->prot == PROT_UNVERIFIED ? L"NOT VERIFIED" : L"OFF");
    if (s->prot == PROT_ON) { p = prow(&l, PR_ACTION, 4, L"IF UNSAFE", L"", th->text2); p->word = 1; lstrcpynW(p->val, acts[s->g_action < 0 || s->g_action >= ACT_COUNT ? 0 : s->g_action], 32); }
    return l.n;
}
static int plain_h(const PlainRow* r, int n) {
    int h = 26 + 11;                                         // name line above, breathing room below
    for (int i = 0; i < n; i++) h += PLAIN_ROW + (r[i].gap ? PLAIN_GAP : 0);
    return h;
}
void render_plain_gear(float scale, int* x, int* y, int* w, int* h) {
    *x = (int)floorf((PLAIN_GEAR_CX - PLAIN_GEAR_HIT) * scale); *y = (int)floorf((PLAIN_GEAR_CY - PLAIN_GEAR_HIT) * scale);
    *w = *h = (int)ceilf(PLAIN_GEAR_HIT * 2 * scale);
}
// A small cog: eight teeth round a ring. hot: the mouse is over it.
static void cog(RC* rc, float cx, float cy, float r, ARGB col, int hot) {
    const Theme* th = rc->th; void* p = NULL;
    if (hot) fill_rr(rc, cx - r - S(3.5f), cy - r - S(3.5f), (r + S(3.5f)) * 2, (r + S(3.5f)) * 2, S(4), alpha(th->text, (th->flags & TF_NOBG) ? 0.30f : 0.16f));
    if (GdipCreatePath(0, &p) != 0 || !p) return;            // alternate fill, so the circle added last becomes the hole
    PointF pt[32]; int n = 0; float ri = r * 0.76f, rh = r * 0.36f;
    for (int k = 0; k < 8; k++) {
        float a = k * 0.78539816f, tip = 0.19f, root = 0.27f;                // a tooth is narrower at its tip than at its root
        pt[n].X = cx + ri * cosf(a - root); pt[n++].Y = cy + ri * sinf(a - root);
        pt[n].X = cx + r * cosf(a - tip);   pt[n++].Y = cy + r * sinf(a - tip);
        pt[n].X = cx + r * cosf(a + tip);   pt[n++].Y = cy + r * sinf(a + tip);
        pt[n].X = cx + ri * cosf(a + root); pt[n++].Y = cy + ri * sinf(a + root);
    }
    GdipAddPathLine2(p, pt, n); GdipClosePathFigure(p);
    GdipAddPathArc(p, cx - rh, cy - rh, rh * 2, rh * 2, 0, 360); GdipClosePathFigure(p);
    if (th->flags & TF_OUTLINE) {                            // no backdrop: the same dark halo the text gets
        void* pen = NULL;
        GdipCreatePen1(0xB0000000, S(2.2f), 2, &pen); GdipSetPenLineJoin(pen, 2);
        GdipDrawPath(rc->g, pen, p); GdipDeletePen(pen);
    }
    GdipFillPath(rc->g, solid(rc, col), p);
    GdipDeletePath(p);
}
static void draw_plain(RC* rc, const Config* c, const Snapshot* s, ARGB edge) {
    const Theme* th = rc->th; PlainRow r[PLAIN_MAX]; wchar_t nm[40];
    int n = plain_rows(c, s, th, r);
    float W = S(PLAIN_W), H = S(plain_h(r, n)), L = S(13), R = W - S(13);
    if (!(th->flags & TF_NOBG)) {                            // one flat box: no gradient, sheen or scan lines
        fill_rr(rc, 0.5f, 0.5f, W - 1, H - 1, S(5), th->bg1);
        stroke_rr(rc, 0.5f, 0.5f, W - 1, H - 1, S(5), edge, edge == th->border ? 1.0f : S(1.6f));
    }
    short_name(s, nm, 40);
    float y = S(22);
    label(rc, nm, L, y, 0);
    cog(rc, S(PLAIN_GEAR_CX), S(PLAIN_GEAR_CY), S(6.2f), c->gear_hot ? th->text : th->dim, c->gear_hot);   // opens this mode's own options
    for (int i = 0; i < n; i++) {
        y += S(PLAIN_ROW) + (r[i].gap ? S(PLAIN_GAP) : 0);
        float lw = label(rc, r[i].lab, L, y - S(0.5f), 0), x = R;
        if (r[i].unit[0]) x -= text(rc, r[i].unit, x, y - S(0.5f), S(7.8f), 0, 1, th->dim, 2, 0) + S(3);
        float room = x - L - lw - S(8);                      // a long value shrinks before it can touch its label
        if (r[i].word) {
            float size = S(9.0f), tr = S(0.7f);
            while (size > S(6.5f) && text_w(rc, r[i].val, size, 0, 1, tr) > room) size -= 0.25f;
            text(rc, r[i].val, x, y - S(0.5f), size, 0, 1, r[i].col, 2, tr);
        } else {
            float size = S(12.5f);
            while (size > S(8) && text_w(rc, r[i].val, size, 1, 0, 0) > room) size -= 0.25f;
            text(rc, r[i].val, x, y, size, 1, 0, r[i].col, 2, 0);
        }
    }
}

// -------------------------------------------------------------- banner ------
static int banner_on(const Snapshot* s) { return s->g_enabled && s->g_state != GS_OK; }

static void draw_banner(RC* rc, const Snapshot* s, float y, float w) {
    const Theme* th = rc->th;
    wchar_t head[64], sub[160];
    ARGB bg, fg = 0xFFFFFFFF, edge;
    const wchar_t* tag = s->g_dry ? L"TEST  " : L"";
    switch (s->g_state) {
    case GS_WARN:    _snwprintf(head, 64, L"%ls12V WARNING", tag); bg = alpha(th->warn, 0.93f); fg = 0xFF1A1200; edge = th->warn; break;
    case GS_VERIFY1: _snwprintf(head, 64, L"%ls12V UNSAFE  \x2013  CLOSING GPU APPS", tag); bg = rc->blink ? 0xF2FF2222 : 0xF2B00E0E; edge = 0xFFFF6B6B; break;
    case GS_VERIFY2: _snwprintf(head, 64, L"%ls12V UNSAFE  \x2013  LOAD STILL ON", tag); bg = rc->blink ? 0xF2FF2222 : 0xF2B00E0E; edge = 0xFFFF6B6B; break;
    default:         _snwprintf(head, 64, L"%ls12V %ls", tag, s->g_action == ACT_ALARM ? L"ALARM" : L"TRIPPED"); bg = rc->blink ? 0xF2C01515 : 0xF2700C0C; edge = 0xFFFF6B6B; break;
    }
    if (s->g_state == GS_LATCHED) _snwprintf(sub, 160, L"%ls  \x00B7  reset: Ctrl+Alt+Shift+R", s->g_reason);
    else lstrcpynW(sub, s->g_reason, 160);
    float h = S(42);
    fill_rr(rc, 0.5f, y + 0.5f, w - 1, h - 1, S(8), bg);
    stroke_rr(rc, 0.5f, y + 0.5f, w - 1, h - 1, S(8), edge, 1);
    const Theme* keep = rc->th; Theme plain = *keep; plain.flags &= ~TF_OUTLINE; rc->th = &plain;
    float fs = S(10.5f);
    while (fs > S(7) && text_w(rc, head, fs, 0, 1, S(0.7f)) > w - S(20)) fs -= 0.5f;
    text(rc, head, w / 2, y + S(18), fs, 0, 1, fg, 1, S(0.7f));
    fs = S(9);
    while (fs > S(6.5f) && text_w(rc, sub, fs, 0, 0, 0) > w - S(18)) fs -= 0.5f;
    text(rc, sub, w / 2, y + S(33), fs, 0, 0, alpha(fg, 0.92f), 1, 0);
    rc->th = keep;
}

// ----------------------------------------------------------------- API ------
static void card_size(const Config* c, const Snapshot* s, int* w, int* h) {
    switch (c->mode) {
    case MODE_MICRO:    *w = MICRO_W; *h = MICRO_H; break;
    case MODE_COMPACT:  *w = 18 + compact_cells(c, s) * COMPACT_CELL + 24; *h = COMPACT_H; break;
    case MODE_STANDARD: *w = STD_W; *h = STD_H; break;
    case MODE_PLAIN: {
        PlainRow r[PLAIN_MAX];
        *w = PLAIN_W; *h = plain_h(r, plain_rows(c, s, &THEMES[c->theme < 0 || c->theme >= THEME_N ? 0 : c->theme], r));
        break;
    }
    default:            *w = DET_W; *h = detail_h(s); break;
    }
}

void render_measure(const Config* c, const Snapshot* s, float scale, int* w, int* h) {
    int cw, ch; card_size(c, s, &cw, &ch);
    float fw = cw * scale, fh = ch * scale;
    if (banner_on(s)) { if (fw < 250 * scale) fw = 250 * scale; fh += 48 * scale; }
    *w = (int)ceilf(fw); *h = (int)ceilf(fh);
}

void render_draw(void* bits, int w, int h, const Config* c, const Snapshot* s, float scale, int blink) {
    void* bmp = NULL; void* g = NULL;
    if (GdipCreateBitmapFromScan0(w, h, w * 4, PF_32PARGB, (BYTE*)bits, &bmp) != 0) return;
    if (GdipGetImageGraphicsContext(bmp, &g) != 0) { GdipDisposeImage(bmp); return; }
    GdipGraphicsClear(g, 0x00000000);
    const Theme* th = &THEMES[c->theme < 0 || c->theme >= THEME_N ? 0 : c->theme];
    RC rcx; RC* rc = &rcx;
    s_red = (float)c->red_c; s_gmax = (float)c->gauge_max_c;
    rc_begin(rc, g, th, scale, blink);

    ARGB edge = th->border;
    if (s->g_enabled && s->g_state == GS_WARN) edge = th->warn;
    else if (s->g_enabled && s->g_state > GS_WARN) edge = blink ? th->bad : alpha(th->bad, 0.55f);
    if (!c->locked) edge = th->accent;

    int cw, ch; card_size(c, s, &cw, &ch);
    switch (c->mode) {
    case MODE_MICRO:    draw_micro(rc, c, s, edge); break;
    case MODE_COMPACT:  draw_compact(rc, c, s, edge); break;
    case MODE_STANDARD: draw_standard(rc, c, s, edge); break;
    case MODE_PLAIN:    draw_plain(rc, c, s, edge); break;
    default:            draw_detailed(rc, c, s, edge); break;
    }
    if (!c->locked) {
        const Theme* keep = rc->th; Theme plain = *keep; plain.flags &= ~TF_OUTLINE; rc->th = &plain;
        float tw = text_w(rc, L"DRAG TO MOVE", S(8), 0, 1, S(1)) + S(14);
        fill_rr(rc, (S(cw) - tw) / 2, S(ch) - S(15), tw, S(14), S(7), th->accent);
        text(rc, L"DRAG TO MOVE", S(cw) / 2, S(ch) - S(5), S(8), 0, 1, 0xFF000000, 1, S(1));
        rc->th = keep;
    }
    if (banner_on(s)) draw_banner(rc, s, S(ch) + S(6), (float)w);

    rc_end(rc);
    GdipDeleteGraphics(g);
    GdipDisposeImage(bmp);
}

int render_save_png(const wchar_t* path, void* bits, int w, int h) {
    static const CLSID png = { 0x557CF406, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };
    void* bmp = NULL;
    if (GdipCreateBitmapFromScan0(w, h, w * 4, PF_32PARGB, (BYTE*)bits, &bmp) != 0) return 0;
    int ok = GdipSaveImageToFile(bmp, path, &png, NULL) == 0;
    GdipDisposeImage(bmp);
    return ok;
}

// Tray icon: the temperature itself, on a chip in the gauge colour.
HICON render_tray_icon(const Config* c, const Snapshot* s) {
    int n = GetSystemMetrics(SM_CXSMICON);
    if (n < 16) n = 16;
    BITMAPINFO bi; ZeroMemory(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = n; bi.bmiHeader.biHeight = -n;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = NULL;
    HBITMAP color = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!color) return NULL;
    void* bmp = NULL; void* g = NULL;
    if (GdipCreateBitmapFromScan0(n, n, n * 4, PF_32PARGB, (BYTE*)bits, &bmp) == 0 && GdipGetImageGraphicsContext(bmp, &g) == 0) {
        const Theme* th = &THEMES[0];
        RC rcx; RC* rc = &rcx;
        s_red = (float)c->red_c; s_gmax = (float)c->gauge_max_c;
        rc_begin(rc, g, th, n / 16.0f, 0);
        GdipGraphicsClear(g, 0);
        float t = disp_temp(s);
        ARGB bg = (s->g_enabled && s->g_state > GS_WARN) ? th->bad : (s->g_enabled && s->g_state == GS_WARN) ? th->warn : temp_color(th, t);
        fill_rr(rc, 0, 0, (float)n, (float)n, S(3.5f), bg);
        wchar_t b[8];
        if (VALID(t)) { float v = c->fahrenheit ? t * 9.0f / 5.0f + 32.0f : t; _snwprintf(b, 8, L"%.0f", v > 999 ? 999 : v); } else lstrcpyW(b, L"?");
        float fs = lstrlenW(b) >= 3 ? S(9.0f) : S(11.5f);
        text(rc, b, n / 2.0f, n / 2.0f + fs * 0.37f, fs, 0, 1, 0xFF0A0A0A, 1, 0);
        rc_end(rc);
    }
    if (g) GdipDeleteGraphics(g);
    if (bmp) GdipDisposeImage(bmp);
    HBITMAP mask = CreateBitmap(n, n, 1, 1, NULL);
    ICONINFO ii; ZeroMemory(&ii, sizeof ii);
    ii.fIcon = TRUE; ii.hbmColor = color; ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color); DeleteObject(mask);
    return icon;
}

// ------------------------------------------------------ settings window -----
// Drawn with the same primitives as the overlay. Every clickable area is
// recorded in ui->hits (device pixels) for main.c to hit-test.
static void hit(SettingsUI* ui, int id, float x, float y, float w, float h) {
    if (ui->nhits >= 40) return;
    HitRect* r = &ui->hits[ui->nhits++];
    r->id = id; r->x = x; r->y = y; r->w = w; r->h = h;
}
// text that shrinks a little rather than overflow its column
static void fit(RC* rc, const wchar_t* str, float x, float base, float maxw, float size, int bold, ARGB col, int align) {
    while (size > S(6.5f) && text_w(rc, str, size, 0, bold, 0) > maxw) size -= 0.25f;
    text(rc, str, x, base, size, 0, bold, col, align, 0);
}
static void button(RC* rc, SettingsUI* ui, int id, float x, float y, float w, float h, const wchar_t* lab, int selected, ARGB accent) {
    const Theme* th = rc->th; int hov = ui->hover == id;
    fill_rr(rc, x, y, w, h, S(7), selected ? alpha(accent, hov ? 0.30f : 0.22f) : alpha(th->text, hov ? 0.11f : 0.05f));
    stroke_rr(rc, x + 0.5f, y + 0.5f, w - 1, h - 1, S(7), selected ? alpha(accent, 0.85f) : alpha(th->text, hov ? 0.32f : 0.14f), 1);
    fit(rc, lab, x + w / 2, y + h / 2 + S(9.2f) * 0.36f, w - S(10), S(9.2f), 1, selected ? th->text : th->text2, 1);
    hit(ui, id, x, y, w, h);
}
static void toggle(RC* rc, float x, float y, float w, float h, int on, ARGB accent) {
    fill_rr(rc, x, y, w, h, h / 2, on ? accent : alpha(rc->th->text, 0.20f));
    float k = h - S(6);
    GdipFillEllipse(rc->g, solid(rc, on ? 0xFFFFFFFF : alpha(rc->th->text, 0.80f)), on ? x + w - k - S(3) : x + S(3), y + S(3), k, k);
}

void render_settings(void* bits, int w, int h, const Config* c, const Snapshot* s, SettingsUI* ui, float scale) {
    void* bmp = NULL; void* g = NULL;
    ui->nhits = 0;
    if (GdipCreateBitmapFromScan0(w, h, w * 4, PF_32PARGB, (BYTE*)bits, &bmp) != 0) return;
    if (GdipGetImageGraphicsContext(bmp, &g) != 0) { GdipDisposeImage(bmp); return; }
    const Theme* th = &THEMES[c->theme < 0 || c->theme >= THEME_N ? 0 : c->theme];
    if (th->flags & TF_NOBG) th = &THEMES[0];                    // Ghost has no backdrop of its own
    RC rcx; RC* rc = &rcx;
    s_red = (float)c->red_c; s_gmax = (float)c->gauge_max_c;
    rc_begin(rc, g, th, scale, 0);
    {   RectF r = { 0, -1, (float)w, (float)h + 2 }; void* lg = NULL;
        GdipGraphicsClear(g, th->bg1 | 0xFF000000);
        GdipCreateLineBrushFromRect(&r, th->bg0 | 0xFF000000, th->bg1 | 0xFF000000, 1, 3, &lg);
        GdipFillRectangle(g, lg, 0, 0, (float)w, (float)h);
        GdipDeleteBrush(lg);
    }
    wchar_t b[96];
    float W = S(SETTINGS_W), L = S(24), R = W - S(24), CW = R - L;
    ARGB rule = alpha(th->dim, 0.26f);

    // ---- header ----
    shield(rc, S(45), S(41), S(42), th->accent, 1);
    text(rc, L"HOTSPOT", S(76), S(43), S(25), 1, 1, th->text, 0, S(1.6f));
    text(rc, APP_CREDIT, S(77), S(61), S(8.8f), 0, 1, th->accent, 0, S(2.3f));
    text(rc, L"v" APP_VERSION, R, S(33), S(9.5f), 0, 0, th->dim, 2, 0);
    text(rc, L"NVIDIA RTX  \x00B7  12V CABLE GUARD", R, S(52), S(7.6f), 0, 1, th->dim, 2, S(1.0f));
    line(rc, L, S(78.5f), R, S(78.5f), rule, 1);

    // ---- 12V cable protection: the product inside the product ----
    float y = S(78);
    label(rc, L"12V CABLE PROTECTION", L, y + S(27), 0);
    prot_bar(rc, R - S(206), y + S(11), S(206), S(24), s);
    fit(rc, L"Checks the 16-pin power connector up to four times a second. If it turns unsafe,", L, y + S(53), CW, S(9.6f), 0, th->text2, 0);
    fit(rc, L"the GPU load is closed before the cable can overheat.", L, y + S(67), CW, S(9.6f), 0, th->text2, 0);
    {
        float cw = CW / 4, cy = y + S(80);
        ARGB vc = s->g_enabled && s->g_state != GS_OK ? state_color(th, s) : th->text;
        if (s->rail_fresh) { fmt_f(b, L"%.2f", s->rail_v); cell(rc, L, cy, L"16-PIN RAIL", b, L"V", S(16), vc); }
        else cell(rc, L, cy, L"16-PIN RAIL", L"n/a", L"", S(13.5f), th->dim);
        if (s->rail_fresh && VALID(s->slot_v)) { fmt_f(b, L"%.2f", s->slot_v); cell(rc, L + cw, cy, L"SLOT RAIL", b, L"V", S(16), th->text); }
        else cell(rc, L + cw, cy, L"SLOT RAIL", L"n/a", L"", S(13.5f), th->dim);
        fmt_f(b, L"%.0f", VALID(s->g_conn_w) ? s->g_conn_w : s->power_w); cell(rc, L + cw * 2, cy, L"CONNECTOR", b, L"W", S(16), vc);
        if (VALID(s->g_drop)) _snwprintf(b, 96, L"%.0f", fabsf(s->g_drop) < 0.0005f ? 0.0f : s->g_drop * 1000.0f); else lstrcpyW(b, DASH);
        cell(rc, L + cw * 3, cy, L"DROP", b, L"mV", S(16), vc);
    }
    label(rc, L"WHEN THE CONNECTOR TURNS UNSAFE", L, y + S(135), 0);
    {
        static const wchar_t* acts[] = { L"Alarm only", L"Close GPU apps", L"Close + sleep PC", L"Close + shut down" };
        float bw = (CW - S(18)) / 4;
        for (int i = 0; i < ACT_COUNT; i++) button(rc, ui, SX_ACT + i, L + i * (bw + S(6)), y + S(143), bw, S(28), acts[i], c->guard.enabled && c->guard.action == i, th->accent);
        float tw = (CW - S(12)) / 3, by = y + S(179);
        button(rc, ui, SX_GUARD, L, by, tw, S(28), L"", 0, th->accent);
        text(rc, L"Protection", L + S(12), by + S(14) + S(9.2f) * 0.36f, S(9.2f), 0, 1, th->text, 0, 0);
        toggle(rc, L + tw - S(46), by + S(5), S(36), S(18), c->guard.enabled, th->ok);
        button(rc, ui, SX_TEST, L + tw + S(6), by, tw, S(28), L"Test the alarm", 0, th->accent);
        button(rc, ui, SX_TARGETS, L + (tw + S(6)) * 2, by, tw, S(28), L"What would close?", 0, th->accent);
    }
    {   // the service notice: when the protection is actually running
        ARGB nc = ui->autostart ? th->ok : th->warn;
        float ny = y + S(217), nh = S(46);
        fill_rr(rc, L, ny, CW, nh, S(8), alpha(nc, 0.10f));
        stroke_rr(rc, L + 0.5f, ny + 0.5f, CW - 1, nh - 1, S(8), alpha(nc, 0.42f), 1);
        shield(rc, L + S(20), ny + nh / 2, S(20), nc, ui->autostart);
        fit(rc, L"Protection runs whenever Hotspot is running, even while the overlay is closed.", L + S(40), ny + S(19), CW - S(50), S(9.3f), 1, th->text, 0);
        fit(rc, ui->autostart ? L"Start with Windows is on: it is active from the moment you sign in."
                              : L"After a restart it stays off until Hotspot is opened. Turn on Start with Windows.",
            L + S(40), ny + S(34), CW - S(50), S(9.3f), 0, th->text2, 0);
    }
    line(rc, L, y + S(274.5f), R, y + S(274.5f), rule, 1);

    // ---- startup ----
    y += S(274);
    label(rc, L"STARTUP", L, y + S(27), 0);
    {
        float by = y + S(37), bh = S(48); int hov = ui->hover == SX_AUTOSTART;
        ARGB ac = ui->autostart ? th->ok : th->accent;
        fill_rr(rc, L, by, CW, bh, S(10), ui->autostart ? alpha(ac, hov ? 0.24f : 0.17f) : alpha(th->text, hov ? 0.12f : 0.06f));
        stroke_rr(rc, L + 0.5f, by + 0.5f, CW - 1, bh - 1, S(10), ui->autostart ? alpha(ac, 0.80f) : alpha(th->text, hov ? 0.36f : 0.18f), 1);
        text(rc, L"START WITH WINDOWS", L + S(16), by + S(21), S(11.5f), 0, 1, th->text, 0, S(1.2f));
        fit(rc, L"Opens silently in the tray at sign-in. No prompt, no splash, protection on.", L + S(16), by + S(37), CW - S(96), S(9.0f), 0, th->text2, 0);
        toggle(rc, R - S(64), by + S(12), S(48), S(24), ui->autostart, th->ok);
        hit(ui, SX_AUTOSTART, L, by, CW, bh);
    }
    line(rc, L, y + S(96.5f), R, y + S(96.5f), rule, 1);

    // ---- overlay ----
    y += S(96);
    label(rc, L"OVERLAY", L, y + S(27), 0);
    button(rc, ui, SX_MOVE, R - S(276), y + S(11), S(138), S(24), c->locked ? L"Move the overlay" : L"Drag it, then let go", !c->locked, th->accent);
    button(rc, ui, SX_SHOW, R - S(132), y + S(11), S(132), S(24), c->visible ? L"Overlay is open" : L"Overlay is closed", c->visible, th->accent);
    text(rc, L"Open / close shortcut", L, y + S(62), S(10.5f), 0, 0, th->text, 0, 0);
    {
        float kw = S(212), kx = R - kw, ky = y + S(43), kh = S(30); int hov = ui->hover == SX_HOTKEY;
        fill_rr(rc, kx, ky, kw, kh, S(7), alpha(th->text, ui->recording ? 0.14f : hov ? 0.11f : 0.06f));
        stroke_rr(rc, kx + 0.5f, ky + 0.5f, kw - 1, kh - 1, S(7), ui->recording ? th->accent : alpha(th->text, hov ? 0.36f : 0.18f), ui->recording ? S(1.6f) : 1);
        text(rc, ui->recording ? L"Press the keys\x2026" : ui->hotkey, kx + kw / 2, ky + kh / 2 + S(12) * 0.36f, S(12), 1, 0,
             ui->recording ? th->accent : th->text, 1, 0);
        hit(ui, SX_HOTKEY, kx, ky, kw, kh);
    }
    text(rc, L"Desktop shortcut", L, y + S(97), S(10.5f), 0, 0, th->text, 0, 0);
    button(rc, ui, SX_DESKTOP, R - S(212), y + S(79), S(212), S(28), L"Put an open / close icon on the desktop", 0, th->accent);
    fit(rc, ui->note[0] ? ui->note : L"Click the box, then press your keys. Opens instantly, and costs nothing while closed.",
        L, y + S(124), CW, S(9.0f), 0, ui->note[0] ? (ui->note_ok ? th->ok : th->warn) : th->dim, 0);
    y += S(34);
    label(rc, L"MODE", L, y + S(114), 0);
    {
        float bw = (CW - S(6) * (MODE_COUNT - 1)) / MODE_COUNT;
        for (int i = 0; i < MODE_COUNT; i++) button(rc, ui, SX_MODE + i, L + i * (bw + S(6)), y + S(121), bw, S(26), render_mode_name(i), c->mode == i, th->accent);
    }
    _snwprintf(b, 96, L"THEME  \x00B7  %ls", THEMES[c->theme < 0 || c->theme >= THEME_N ? 0 : c->theme].name);
    for (wchar_t* q = b; *q; q++) if (*q >= L'a' && *q <= L'z') *q -= 32;
    label(rc, b, L, y + S(167), 0);
    {
        float bw = (CW - S(6) * (THEME_N - 1)) / THEME_N;
        for (int i = 0; i < THEME_N; i++) {
            const Theme* t = &THEMES[i];
            float bx = L + i * (bw + S(6)), by = y + S(174), bh = S(26); int sel = c->theme == i, hov = ui->hover == SX_THEME + i;
            fill_rr(rc, bx, by, bw, bh, S(7), (t->flags & TF_NOBG) ? 0xFF4A515A : (t->bg0 | 0xFF000000));
            stroke_rr(rc, bx + 0.5f, by + 0.5f, bw - 1, bh - 1, S(7), sel ? th->text : alpha(th->text, hov ? 0.55f : 0.22f), sel ? S(1.8f) : 1);
            GdipFillEllipse(rc->g, solid(rc, t->cool), bx + bw / 2 - S(11), by + bh / 2 - S(4), S(8), S(8));
            GdipFillEllipse(rc->g, solid(rc, t->warm), bx + bw / 2 - S(4), by + bh / 2 - S(4), S(8), S(8));
            GdipFillEllipse(rc->g, solid(rc, t->hot),  bx + bw / 2 + S(3), by + bh / 2 - S(4), S(8), S(8));
            hit(ui, SX_THEME + i, bx, by, bw, bh);
        }
    }
    line(rc, L, y + S(214.5f), R, y + S(214.5f), rule, 1);

    // ---- footer ----
    y += S(214);
    if (ui->driver_missing) button(rc, ui, SX_DRIVER, L, y + S(9), S(236), S(24), L"Install the hotspot sensor driver", 1, th->warn);
    else {
        _snwprintf(b, 96, L"%ls via %ls  \x00B7  %ls", VALID(s->hotspot) ? L"hotspot" : L"core temp", VALID(s->hotspot) ? src_name(s->hot_src) : L"driver",
                   s->rail_fresh ? L"12V rail live" : L"connector power live");
        text(rc, b, L, y + S(25), S(8.6f), 0, 0, th->dim, 0, 0);
    }
    text(rc, APP_CREDIT, R, y + S(25), S(8.2f), 0, 1, th->text2, 2, S(2.0f));

    rc_end(rc);
    GdipDeleteGraphics(g);
    GdipDisposeImage(bmp);
}

// ------------------------------------------------- Plain options panel -----
// Opened from the cog inside the Plain overlay: which readings it shows, and its size. Plain mode only.
static ARGB ink_on(ARGB bg) {                                    // dark or white, whichever reads on that colour
    float lum = (0.299f * ((bg >> 16) & 255) + 0.587f * ((bg >> 8) & 255) + 0.114f * (bg & 255)) / 255.0f;
    return lum > 0.58f ? 0xFF0B0D10 : 0xFFFFFFFF;
}
// id 0: shown ticked and cannot be changed
static void checkbox(RC* rc, SettingsUI* ui, int id, float x, float y, float w, const wchar_t* lab, int on, const wchar_t* tail) {
    const Theme* th = rc->th; int hov = id && ui->hover == id;
    float bs = S(13), bx = x + S(5), by = y + (S(21) - bs) / 2;
    if (hov) fill_rr(rc, x, y + S(1), w, S(19), S(5), alpha(th->text, 0.07f));
    if (on) {
        ARGB fill = id ? th->accent : mix(th->bg1 | 0xFF000000, th->accent, 0.45f);
        fill_rr(rc, bx, by, bs, bs, S(3.5f), fill);
        PointF v[3] = { { bx + S(3.1f), by + S(6.8f) }, { bx + S(5.6f), by + S(9.3f) }, { bx + S(10.0f), by + S(4.1f) } };
        void* pen = NULL;
        GdipCreatePen1(ink_on(fill), S(1.7f), 2, &pen);
        GdipSetPenStartCap(pen, 2); GdipSetPenEndCap(pen, 2); GdipSetPenLineJoin(pen, 2);
        GdipDrawLines(rc->g, pen, v, 3); GdipDeletePen(pen);
    } else stroke_rr(rc, bx + 0.5f, by + 0.5f, bs - 1, bs - 1, S(3.5f), alpha(th->text, hov ? 0.60f : 0.36f), 1);
    float tw = text(rc, lab, bx + bs + S(8), y + S(14.3f), S(10.0f), 0, 0, on ? th->text : th->dim, 0, 0);
    if (tail) text(rc, tail, bx + bs + S(8) + tw + S(6), y + S(14.3f), S(8.4f), 0, 0, th->dim, 0, 0);
    if (id) hit(ui, id, x, y, w, S(21));
}

void render_plain_options(void* bits, int w, int h, const Config* c, const Snapshot* s, SettingsUI* ui, float scale) {
    void* bmp = NULL; void* g = NULL;
    ui->nhits = 0;
    if (GdipCreateBitmapFromScan0(w, h, w * 4, PF_32PARGB, (BYTE*)bits, &bmp) != 0) return;
    if (GdipGetImageGraphicsContext(bmp, &g) != 0) { GdipDisposeImage(bmp); return; }
    const Theme* th = &THEMES[c->theme < 0 || c->theme >= THEME_N ? 0 : c->theme];
    if (th->flags & TF_NOBG) th = &THEMES[0];                    // Ghost has no backdrop of its own
    RC rcx; RC* rc = &rcx;
    s_red = (float)c->red_c; s_gmax = (float)c->gauge_max_c;
    rc_begin(rc, g, th, scale, 0);
    {   RectF r = { 0, -1, (float)w, (float)h + 2 }; void* lg = NULL;
        GdipGraphicsClear(g, th->bg1 | 0xFF000000);
        GdipCreateLineBrushFromRect(&r, th->bg0 | 0xFF000000, th->bg1 | 0xFF000000, 1, 3, &lg);
        GdipFillRectangle(g, lg, 0, 0, (float)w, (float)h);
        GdipDeleteBrush(lg);
    }
    wchar_t b[64];
    float W = S(PLAINOPT_W), L = S(20), R = W - S(20), CW = R - L;
    ARGB rule = alpha(th->dim, 0.26f);

    // ---- header ----
    cog(rc, L + S(10), S(31), S(10), th->accent, 0);
    text(rc, L"PLAIN OVERLAY", L + S(29), S(37), S(17), 1, 1, th->text, 0, S(1.4f));
    fit(rc, L"Tick the readings it shows. Changes appear at once.", L, S(59), CW, S(9.6f), 0, th->text2, 0);
    line(rc, L, S(72.5f), R, S(72.5f), rule, 1);

    // ---- readings ----
    float y = S(72);
    label(rc, L"READINGS", L, y + S(25), 0);
    button(rc, ui, PX_ALL, R - S(84), y + S(10), S(84), S(22), L"Show all", 0, th->accent);
    {
        static const signed char left[]  = { -1, PR_CORE, PR_MEMORY, PR_PEAK, PR_POWER, PR_RAIL, PR_SLOT, PR_DROP, PR_CURRENT, PR_PATHR };
        static const signed char right[] = { PR_LOAD, PR_VRAM, PR_FAN, PR_CLOCK, PR_VCORE, PR_LIMIT, PR_FPS, PR_LOW, PR_GUARD, PR_PROT, PR_ACTION };
        float colw = CW / 2, gy = y + S(40);
        for (int i = 0; i < (int)sizeof left; i++) {
            int id = left[i];
            if (id < 0) checkbox(rc, ui, 0, L - S(5), gy + i * S(21), colw, VALID(s->hotspot) || !VALID(s->core) ? L"Hotspot" : L"GPU core", 1, L"always shown");
            else checkbox(rc, ui, PX_ROW + id, L - S(5), gy + i * S(21), colw, PLAIN_ROWS[id].name, !(c->plain_hide >> id & 1), NULL);
        }
        for (int i = 0; i < (int)sizeof right; i++) {
            int id = right[i], on = !(c->plain_hide >> id & 1);
            if ((id == PR_FPS || id == PR_LOW) && !c->show_fps) on = 0;        // FPS is switched off for every mode
            checkbox(rc, ui, PX_ROW + id, L + colw + S(3), gy + i * S(21), colw - S(3), PLAIN_ROWS[id].name, on, NULL);
        }
    }
    fit(rc, L"Cable guard and Protection return by themselves if protection is not fully on.", L, y + S(286), CW, S(8.8f), 0, th->dim, 0);
    line(rc, L, y + S(298.5f), R, y + S(298.5f), rule, 1);

    // ---- size ----
    y += S(298);
    label(rc, L"SIZE", L, y + S(25), 0);
    _snwprintf(b, 64, L"%d%%", c->plain_scale_pct);
    text(rc, b, R, y + S(26), S(13.5f), 1, 0, th->text, 2, 0);
    {
        float by = y + S(36), tx = L + S(38), tw = CW - S(76), cy = by + S(12);
        float f = (c->plain_scale_pct - PLAIN_SCALE_MIN) / (float)(PLAIN_SCALE_MAX - PLAIN_SCALE_MIN);
        float m = tx + tw * (100 - PLAIN_SCALE_MIN) / (float)(PLAIN_SCALE_MAX - PLAIN_SCALE_MIN);
        if (f < 0) f = 0; if (f > 1) f = 1;
        button(rc, ui, PX_SIZE_DOWN, L, by, S(26), S(24), L"\x2212", 0, th->accent);
        button(rc, ui, PX_SIZE_UP, R - S(26), by, S(26), S(24), L"+", 0, th->accent);
        line(rc, m, cy - S(8), m, cy - S(4), alpha(th->text, 0.40f), 1);              // where 100 % is
        fill_rr(rc, tx, cy - S(2), tw, S(4), S(2), alpha(th->text, 0.16f));
        if (tw * f >= S(4)) fill_rr(rc, tx, cy - S(2), tw * f, S(4), S(2), th->accent);
        float kr = ui->hover == PX_SLIDER ? S(7.5f) : S(6.5f), kx = tx + tw * f;
        GdipFillEllipse(rc->g, solid(rc, th->bg1 | 0xFF000000), kx - kr - S(1.5f), cy - kr - S(1.5f), (kr + S(1.5f)) * 2, (kr + S(1.5f)) * 2);
        GdipFillEllipse(rc->g, solid(rc, th->accent), kx - kr, cy - kr, kr * 2, kr * 2);
        ui->slider_x = tx; ui->slider_w = tw;
        hit(ui, PX_SLIDER, tx - S(9), cy - S(12), tw + S(18), S(24));
    }
    line(rc, L, y + S(74.5f), R, y + S(74.5f), rule, 1);

    // ---- place it, and the way to everything else ----
    y += S(74);
    {
        float bw = (CW - S(6)) / 2;
        button(rc, ui, PX_MOVE, L, y + S(13), bw, S(28), c->locked ? L"Move the overlay" : L"Drag it, then let go", !c->locked, th->accent);
        button(rc, ui, PX_SETTINGS, L + bw + S(6), y + S(13), bw, S(28), L"All settings\x2026", 0, th->accent);
    }

    rc_end(rc);
    GdipDeleteGraphics(g);
    GdipDisposeImage(bmp);
}

// ------------------------------------------------------------- app icon -----
// The shield on a dark tile, at the sizes Windows asks for, packed as a PNG-entry .ico.
static void draw_app_icon(void* bits, int n) {
    void* bmp = NULL; void* g = NULL;
    if (GdipCreateBitmapFromScan0(n, n, n * 4, PF_32PARGB, (BYTE*)bits, &bmp) != 0) return;
    if (GdipGetImageGraphicsContext(bmp, &g) != 0) { GdipDisposeImage(bmp); return; }
    const Theme* th = &THEMES[0];
    RC rcx; RC* rc = &rcx;
    rc_begin(rc, g, th, n / 64.0f, 0);
    GdipGraphicsClear(g, 0);
    fill_rr(rc, S(2), S(2), S(60), S(60), S(14), 0xFF14171C);
    stroke_rr(rc, S(2.5f), S(2.5f), S(59), S(59), S(14), 0x40FFFFFF, n >= 48 ? S(1) : 1);
    shield(rc, S(32), S(32), S(n >= 32 ? 46 : 52), th->ok, 1);
    rc_end(rc);
    GdipDeleteGraphics(g);
    GdipDisposeImage(bmp);
}
// The same picture as a live icon, for the settings window's title bar and taskbar button.
HICON render_app_icon(int n) {
    if (n < 16) n = 16;
    BITMAPINFO bi; ZeroMemory(&bi, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = n; bi.bmiHeader.biHeight = -n;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = NULL;
    HBITMAP color = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!color) return NULL;
    draw_app_icon(bits, n);
    HBITMAP mask = CreateBitmap(n, n, 1, 1, NULL);
    ICONINFO ii; ZeroMemory(&ii, sizeof ii);
    ii.fIcon = TRUE; ii.hbmColor = color; ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color); DeleteObject(mask);
    return icon;
}
int render_save_ico(const wchar_t* path) {
    static const int sizes[] = { 16, 20, 24, 32, 40, 48, 64, 256 };
    enum { N = 8 };
    uint8_t* png[N] = { 0 }; DWORD len[N] = { 0 }; int ok = 1;
    wchar_t tmp[MAX_PATH];
    for (int i = 0; i < N && ok; i++) {
        int n = sizes[i];
        uint32_t* px = (uint32_t*)calloc((size_t)n * n, 4);
        if (!px) { ok = 0; break; }
        draw_app_icon(px, n);
        _snwprintf(tmp, MAX_PATH, L"%ls.%d.png", path, n);
        render_save_png(tmp, px, n, n);
        free(px);
        HANDLE f = CreateFileW(tmp, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (f == INVALID_HANDLE_VALUE) { ok = 0; break; }
        DWORD got = 0; len[i] = GetFileSize(f, NULL);
        png[i] = (uint8_t*)malloc(len[i]);
        ok = png[i] && ReadFile(f, png[i], len[i], &got, NULL) && got == len[i];
        CloseHandle(f); DeleteFileW(tmp);
    }
    if (ok) {
        HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (f == INVALID_HANDLE_VALUE) ok = 0;
        else {
            DWORD wr, off = 6 + 16 * N;
            uint8_t hdr[6] = { 0, 0, 1, 0, N, 0 };
            WriteFile(f, hdr, 6, &wr, NULL);
            for (int i = 0; i < N; i++) {
                uint8_t e[16] = { (uint8_t)(sizes[i] & 255), (uint8_t)(sizes[i] & 255), 0, 0, 1, 0, 32, 0 };
                memcpy(e + 8, &len[i], 4); memcpy(e + 12, &off, 4);
                WriteFile(f, e, 16, &wr, NULL);
                off += len[i];
            }
            for (int i = 0; i < N; i++) WriteFile(f, png[i], len[i], &wr, NULL);
            CloseHandle(f);
        }
    }
    for (int i = 0; i < N; i++) free(png[i]);
    return ok;
}
