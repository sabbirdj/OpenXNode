// A window drawn with GDI and GDI+, which need no graphics driver (that alone costs about 90 MB).
// The window has its own thread, so it can be moved or resized while Blood draws.
//
// Nodes are drawn once into a "card" and then only copied, so a frame of moving wires is cheap.
// Sizes are in 96-dpi units, moved and zoomed by wn_view; this file scales them to the screen.
#include "engine.h"
#include <math.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>

// Setup uses this file too, with a class of its own and a window that keeps its size.
#ifndef WN_CLASS
#define WN_CLASS L"OpenXNode"
#define WN_STYLE WS_OVERLAPPEDWINDOW
#endif

typedef struct { int32_t kind, x, y, w, h, amount; } Event; // Blood's `Event`
enum { EV_CLOSE = 1, EV_SIZE, EV_DOWN, EV_MOVE, EV_UP, EV_WHEEL, EV_TICK, EV_EDITED, EV_LEAVE, EV_RIGHT, EV_DOUBLE, EV_KEY, EV_ZOOM, EV_TRAY };
enum { TRAY_OPEN = 1, TRAY_DISCONNECT, TRAY_SETTINGS, TRAY_QUIT }; // what an EV_TRAY asks for
enum { ASK_EDIT = WM_APP + 2, FROM_TRAY };

// GDI+'s C functions; Microsoft's header for them is C++ only.
typedef float REAL;
typedef struct { UINT32 version; void *debug; BOOL no_thread, no_codecs; } GdipInput;
int WINAPI GdiplusStartup(ULONG_PTR *, const GdipInput *, void *);
int WINAPI GdipCreateFromHDC(HDC, void **);
int WINAPI GdipDeleteGraphics(void *);
int WINAPI GdipSetSmoothingMode(void *, int);
int WINAPI GdipSetPixelOffsetMode(void *, int);
int WINAPI GdipFlush(void *, int);
int WINAPI GdipCreateSolidFill(UINT32, void **);
int WINAPI GdipDeleteBrush(void *);
int WINAPI GdipCreatePen1(UINT32, REAL, int, void **);
int WINAPI GdipSetPenDashArray(void *, const REAL *, int);
int WINAPI GdipSetPenDashOffset(void *, REAL);
int WINAPI GdipSetPenLineCap197819(void *, int, int, int);
int WINAPI GdipDeletePen(void *);
int WINAPI GdipCreatePath(int, void **);
int WINAPI GdipDeletePath(void *);
int WINAPI GdipAddPathArc(void *, REAL, REAL, REAL, REAL, REAL, REAL);
int WINAPI GdipClosePathFigure(void *);
int WINAPI GdipFillPath(void *, void *, void *);
int WINAPI GdipDrawPath(void *, void *, void *);
int WINAPI GdipDrawCurve(void *, void *, const REAL *, int);
int WINAPI GdipFillEllipse(void *, void *, REAL, REAL, REAL, REAL);

static HWND win, edit;
static WNDPROC edit_proc;
static double scale = 1;
static CRITICAL_SECTION lock; // guards the queue, the picture and the edited text
static HANDLE arrived, frame_timer;
static Event queue[256];
static int queued;
static wchar_t edited[256];
static volatile LONG cursor;
static HBRUSH back_brush, edit_brush;
static HFONT edit_font;

typedef struct { HDC dc; HBITMAP bmp; int w, h; } Picture;
static Picture back, next; // on the screen, and being drawn
static Picture card;       // the card being drawn, sharing one DC
static HDC dc;             // where drawing goes: `next` or `card`
static void *gfx;
static double view_x, view_y, view_z = 1, kept_x, kept_y, kept_z;

typedef struct { uint64_t id, sig; HBITMAP bmp; int w, h; uint64_t used; } Card;
static Card cards[160];
static uint64_t frame;
static struct { int px, weight; HFONT font; uint64_t used; } fonts[48];
static struct { wchar_t *path; int px; HICON icon; } icons[128];

static double X(double v) { return (view_x + v * view_z) * scale; }
static double Y(double v) { return (view_y + v * view_z) * scale; }
static double S(double v) { return v * view_z * scale; }
static int near_px(double v) { return (int)floor(v + 0.5); }
static int unit(int v) { return (int)(v / scale); }
static COLORREF gdi(uint32_t c) { return RGB(c >> 16 & 255, c >> 8 & 255, c & 255); }
static UINT32 argb(uint32_t c) { return c >> 24 ? c : c | 0xFF000000u; } // 0xRRGGBB is solid; 0xAARRGGBB is see-through

static void push(Event e) {
    EnterCriticalSection(&lock);
    Event *last = queued ? &queue[queued - 1] : NULL;
    if (last && last->kind == e.kind && (e.kind == EV_MOVE || e.kind == EV_SIZE)) *last = e;
    else if (last && last->kind == e.kind && (e.kind == EV_WHEEL || e.kind == EV_ZOOM)) { e.amount += last->amount; *last = e; }
    else if (queued < 256) queue[queued++] = e;
    LeaveCriticalSection(&lock);
    SetEvent(arrived);
}

// ---- the window's own thread ----

static HFONT make_font(int px, int weight) {
    // Semibold is its own family; asking Segoe UI for 600 gives full bold.
    return CreateFontW(-px, 0, 0, 0, weight == 600 ? 400 : weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, weight == 600 ? L"Segoe UI Semibold" : L"Segoe UI");
}

static void end_edit(int keep) {
    HWND e = edit;
    if (!e) return;
    edit = NULL; // destroying it sends WM_KILLFOCUS, which would come back here
    if (keep) { EnterCriticalSection(&lock); GetWindowTextW(e, edited, 256); LeaveCriticalSection(&lock); }
    DestroyWindow(e);
    push((Event){ .kind = EV_EDITED, .amount = keep });
}
static LRESULT CALLBACK on_edit(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_KEYDOWN && (w == VK_RETURN || w == VK_ESCAPE)) { end_edit(w == VK_RETURN); return 0; }
    if (m == WM_CHAR && (w == '\r' || w == 27)) return 0; // no beep
    if (m == WM_KILLFOCUS) { LRESULT r = CallWindowProcW(edit_proc, h, m, w, l); end_edit(1); return r; }
    return CallWindowProcW(edit_proc, h, m, w, l);
}

typedef struct { int x, y, w, h, px; const wchar_t *text; } Ask;

// ---- the tray icon ----

static NOTIFYICONDATAW tray = { .cbSize = sizeof tray, .uID = 1, .uCallbackMessage = FROM_TRAY, .uVersion = NOTIFYICON_VERSION_4 };
static volatile LONG can_disconnect;
static UINT asked_quit, asked_show, new_taskbar;

static void add_tray(void) {
    tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    Shell_NotifyIconW(NIM_ADD, &tray);
    Shell_NotifyIconW(NIM_SETVERSION, &tray);
}
static void tray_menu(HWND h, int x, int y) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, TRAY_OPEN, L"Open OpenXNode");
    AppendMenuW(m, MF_STRING | (can_disconnect ? 0 : MF_GRAYED), TRAY_DISCONNECT, L"Disconnect all");
    AppendMenuW(m, MF_STRING, TRAY_SETTINGS, L"Settings");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, TRAY_QUIT, L"Quit");
    SetMenuDefaultItem(m, TRAY_OPEN, FALSE);
    SetForegroundWindow(h); // so that a click elsewhere closes the menu
    int pick = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, h, NULL);
    PostMessageW(h, WM_NULL, 0, 0);
    DestroyMenu(m);
    if (pick) push((Event){ .kind = EV_TRAY, .amount = pick });
}

static LRESULT CALLBACK on_message(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m >= 0xC000) { // registered by name
        if (m == asked_quit) push((Event){ .kind = EV_TRAY, .amount = TRAY_QUIT });
        if (m == asked_show) push((Event){ .kind = EV_TRAY, .amount = TRAY_OPEN });
        if (m == new_taskbar && tray.hWnd) add_tray(); // Explorer restarted
    }
    switch (m) {
        case FROM_TRAY:
            if (LOWORD(l) == NIN_SELECT || LOWORD(l) == NIN_KEYSELECT || LOWORD(l) == NIN_BALLOONUSERCLICK) push((Event){ .kind = EV_TRAY, .amount = TRAY_OPEN });
            if (LOWORD(l) == WM_CONTEXTMENU) tray_menu(h, GET_X_LPARAM(w), GET_Y_LPARAM(w));
            return 0;
        case WM_CLOSE: push((Event){ .kind = EV_CLOSE }); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_SIZE: if (w != SIZE_MINIMIZED) push((Event){ .kind = EV_SIZE, .w = unit(LOWORD(l)), .h = unit(HIWORD(l)) }); return 0;
        case WM_GETMINMAXINFO: if (WN_STYLE & WS_THICKFRAME) ((MINMAXINFO *)l)->ptMinTrackSize = (POINT){ (int)(460 * scale), (int)(340 * scale) }; return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC to = BeginPaint(h, &ps);
            RECT r;
            GetClientRect(h, &r);
            EnterCriticalSection(&lock);
            if (back.dc) BitBlt(to, 0, 0, back.w, back.h, back.dc, 0, 0, SRCCOPY);
            RECT right = { back.w, 0, r.right, r.bottom }, under = { 0, back.h, r.right, r.bottom };
            LeaveCriticalSection(&lock);
            if (right.left < right.right) FillRect(to, &right, back_brush);
            if (under.top < under.bottom) FillRect(to, &under, back_brush);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_MOUSEMOVE: {
            int kind = m == WM_LBUTTONDOWN ? EV_DOWN : m == WM_LBUTTONDBLCLK ? EV_DOUBLE : m == WM_LBUTTONUP ? EV_UP : m == WM_RBUTTONDOWN ? EV_RIGHT : EV_MOVE;
            if (kind == EV_DOWN || kind == EV_DOUBLE) { SetFocus(h); SetCapture(h); }
            if (kind == EV_RIGHT) SetFocus(h);
            if (kind == EV_UP) ReleaseCapture();
            if (kind == EV_MOVE) TrackMouseEvent(&(TRACKMOUSEEVENT){ sizeof(TRACKMOUSEEVENT), TME_LEAVE, h, 0 });
            push((Event){ .kind = kind, .x = unit(GET_X_LPARAM(l)), .y = unit(GET_Y_LPARAM(l)) });
            return 0;
        }
        case WM_CAPTURECHANGED: if ((HWND)l != h) push((Event){ .kind = EV_UP, .amount = 1 }); return 0;
        case WM_MOUSELEAVE: push((Event){ .kind = EV_LEAVE }); return 0;
        case WM_MOUSEWHEEL: {
            POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
            ScreenToClient(h, &p);
            SetFocus(h);
            push((Event){ .kind = GET_KEYSTATE_WPARAM(w) & MK_CONTROL ? EV_ZOOM : EV_WHEEL, .x = unit(p.x), .y = unit(p.y),
                .w = !!(GET_KEYSTATE_WPARAM(w) & MK_SHIFT), .amount = GET_WHEEL_DELTA_WPARAM(w) });
            return 0;
        }
        case WM_KEYDOWN: push((Event){ .kind = EV_KEY, .amount = (int)w, .w = GetKeyState(VK_CONTROL) < 0 }); return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) != HTCLIENT || (HWND)w != h) break;
            SetCursor(LoadCursorW(NULL, cursor == 1 ? (LPCWSTR)IDC_HAND : cursor == 2 ? (LPCWSTR)IDC_SIZEALL : (LPCWSTR)IDC_ARROW));
            return TRUE;
        case WM_DPICHANGED: {
            const RECT *r = (const RECT *)l;
            scale = LOWORD(w) / 96.0;
            SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_CTLCOLOREDIT: SetTextColor((HDC)w, RGB(240, 240, 242)); SetBkColor((HDC)w, RGB(39, 39, 44)); return (LRESULT)edit_brush;
        case ASK_EDIT: {
            const Ask *a = (const Ask *)l;
            end_edit(1);
            edit = CreateWindowExW(0, L"EDIT", a->text, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, a->x, a->y, a->w, a->h, h, NULL, NULL, NULL);
            if (!edit) return 0;
            edit_proc = (WNDPROC)SetWindowLongPtrW(edit, GWLP_WNDPROC, (LONG_PTR)on_edit);
            if (edit_font) DeleteObject(edit_font);
            edit_font = make_font(a->px, 600);
            SendMessageW(edit, WM_SETFONT, (WPARAM)edit_font, 0);
            SendMessageW(edit, EM_LIMITTEXT, 40, 0);
            SendMessageW(edit, EM_SETSEL, 0, -1);
            SetFocus(edit);
            return 1;
        }
    }
    return DefWindowProcW(h, m, w, l);
}

typedef struct { const wchar_t *title; int w, h; HANDLE ready; } Opening;
static DWORD WINAPI window_main(void *arg) {
    Opening *o = arg;
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HINSTANCE me = GetModuleHandleW(NULL);
    WNDCLASSW c = { .style = CS_DBLCLKS, .lpfnWndProc = on_message, .hInstance = me, .lpszClassName = WN_CLASS, .hIcon = LoadIconW(me, (LPCWSTR)MAKEINTRESOURCEW(1)) };
    if (!c.hIcon) c.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    RegisterClassW(&c);
    scale = GetDpiForSystem() / 96.0;
    RECT r = { 0, 0, (int)(o->w * scale), (int)(o->h * scale) };
    AdjustWindowRectExForDpi(&r, WN_STYLE, FALSE, 0, GetDpiForSystem());
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (!(WN_STYLE & WS_THICKFRAME)) { x = (GetSystemMetrics(SM_CXSCREEN) - r.right + r.left) / 2; y = (GetSystemMetrics(SM_CYSCREEN) - r.bottom + r.top) / 2; }
    win = CreateWindowExW(0, WN_CLASS, o->title, WN_STYLE | WS_CLIPCHILDREN, x, y, r.right - r.left, r.bottom - r.top, NULL, NULL, me, NULL);
    if (win) {
        BOOL dark = TRUE;
        COLORREF bar = RGB(17, 17, 19);
        HMODULE dwm = LoadLibraryExW(L"dwmapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        HRESULT(WINAPI *set)(HWND, DWORD, const void *, DWORD) = dwm ? (void *)GetProcAddress(dwm, "DwmSetWindowAttribute") : NULL;
        if (set) { set(win, 20 /* dark title bar */, &dark, sizeof dark); set(win, 35 /* its color, on Windows 11 */, &bar, sizeof bar); }
        scale = GetDpiForWindow(win) / 96.0;
    }
    SetEvent(o->ready);
    MSG m;
    while (win && GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    return 0;
}

// ---- called from Blood ----

uint32_t wn_open(const uint8_t *title, size_t n, int32_t w, int32_t h) {
    wchar_t t[100];
    t[MultiByteToWideChar(CP_UTF8, 0, (const char *)title, (int)n, t, 99)] = 0;
    ULONG_PTR token;
    InitializeCriticalSection(&lock);
    arrived = CreateEventW(NULL, FALSE, FALSE, NULL);
    frame_timer = CreateWaitableTimerExW(NULL, NULL, 2 /* high resolution */, TIMER_ALL_ACCESS);
    if (!frame_timer) frame_timer = CreateWaitableTimerW(NULL, FALSE, NULL);
    back_brush = CreateSolidBrush(RGB(17, 17, 19));
    edit_brush = CreateSolidBrush(RGB(39, 39, 44));
    Opening o = { t, w, h, CreateEventW(NULL, TRUE, FALSE, NULL) };
    if (GdiplusStartup(&token, &(GdipInput){ .version = 1 }, NULL) || !CreateThread(NULL, 0, window_main, &o, 0, NULL)) return 0;
    WaitForSingleObject(o.ready, INFINITE);
    CloseHandle(o.ready);
    return win != NULL;
}
void wn_show(void) {
    if (IsWindowVisible(win) || IsZoomed(win)) ShowWindow(win, IsIconic(win) ? SW_RESTORE : SW_SHOW); // keeps a maximized window that way
    else ShowWindow(win, SW_SHOWNORMAL);
    SetForegroundWindow(win);
}
void wn_hide(void) { ShowWindow(win, SW_HIDE); }
double wn_now(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return (double)t.QuadPart / (double)f.QuadPart; }
uint32_t wn_hidden(void) { return IsIconic(win) || !IsWindowVisible(win); }
// Windows' "Animation effects" setting.
uint32_t wn_motion(void) { BOOL on = TRUE; SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0); return on != 0; }

// The next thing that happened, or EV_TICK once `ms` have passed.
void wn_next(Event *e, double ms) {
    for (int tries = 0; tries < 2; tries++) {
        EnterCriticalSection(&lock);
        int have = queued > 0;
        if (have) { *e = queue[0]; memmove(queue, queue + 1, (size_t)--queued * sizeof *queue); }
        if (queued) SetEvent(arrived);
        LeaveCriticalSection(&lock);
        if (have) return;
        if (tries || ms <= 0) break;
        LARGE_INTEGER due = { .QuadPart = -(LONGLONG)(ms * 10000) };
        SetWaitableTimer(frame_timer, &due, 0, NULL, NULL, FALSE);
        HANDLE both[2] = { arrived, frame_timer };
        if (WaitForMultipleObjects(2, both, FALSE, INFINITE) != WAIT_OBJECT_0) break;
    }
    *e = (Event){ .kind = EV_TICK };
}

// ---- drawing ----

static void start_gfx(HDC to) {
    dc = to;
    SetBkMode(dc, TRANSPARENT);
    GdipCreateFromHDC(dc, &gfx);
    GdipSetSmoothingMode(gfx, 4);
    GdipSetPixelOffsetMode(gfx, 4);
}
static int size_picture(Picture *p, int w, int h) {
    if (p->dc && p->w == w && p->h == h) return 1;
    HDC screen = GetDC(win);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    if (!p->dc) p->dc = CreateCompatibleDC(screen);
    ReleaseDC(win, screen);
    if (!bmp) return 0;
    SelectObject(p->dc, bmp);
    if (p->bmp) DeleteObject(p->bmp);
    *p = (Picture){ p->dc, bmp, w, h };
    return 1;
}

// Starts a picture; 0 while there is nothing to draw on, such as when minimized.
uint32_t wn_begin(uint32_t color) {
    RECT r;
    GetClientRect(win, &r);
    if (r.right <= 0 || r.bottom <= 0 || !size_picture(&next, r.right, r.bottom)) return 0;
    frame++;
    view_x = view_y = 0;
    view_z = 1;
    SetDCBrushColor(next.dc, gdi(color));
    FillRect(next.dc, &r, GetStockObject(DC_BRUSH));
    start_gfx(next.dc);
    return 1;
}
void wn_end(void) {
    GdipDeleteGraphics(gfx);
    gfx = NULL;
    EnterCriticalSection(&lock);
    Picture p = back; back = next; next = p;
    LeaveCriticalSection(&lock);
    InvalidateRect(win, NULL, FALSE);
    UpdateWindow(win);
}
// Everything after this is moved by x, y and zoomed by z.
void wn_view(float x, float y, float z) { view_x = x; view_y = y; view_z = z; }

static void *round_path(double x, double y, double w, double h, double radius) {
    void *path;
    REAL l = (REAL)x, t = (REAL)y, r = (REAL)(x + w), b = (REAL)(y + h), d = (REAL)max(radius * 2, 1);
    if (d > w) d = (REAL)w;
    if (d > h) d = (REAL)h;
    GdipCreatePath(0, &path);
    GdipAddPathArc(path, l, t, d, d, 180, 90);
    GdipAddPathArc(path, r - d, t, d, d, 270, 90);
    GdipAddPathArc(path, r - d, b - d, d, d, 0, 90);
    GdipAddPathArc(path, l, b - d, d, d, 90, 90);
    GdipClosePathFigure(path);
    return path;
}
void wn_box(float x, float y, float w, float h, float radius, uint32_t fill, uint32_t border, float border_w) {
    void *brush, *pen;
    if (w <= 0 || h <= 0) return;
    double in = border_w > 0 ? 0.5 * S(border_w) : 0;
    void *path = round_path(X(x) + in, Y(y) + in, S(w) - in * 2, S(h) - in * 2, S(radius));
    GdipCreateSolidFill(argb(fill), &brush);
    GdipFillPath(gfx, brush, path);
    GdipDeleteBrush(brush);
    if (border_w > 0) {
        GdipCreatePen1(argb(border), (REAL)S(border_w), 2, &pen);
        GdipDrawPath(gfx, pen, path);
        GdipDeletePen(pen);
    }
    GdipDeletePath(path);
}
void wn_dot(float x, float y, float r, uint32_t color) {
    void *brush;
    GdipCreateSolidFill(argb(color), &brush);
    GdipFillEllipse(gfx, brush, (REAL)(X(x) - S(r)), (REAL)(Y(y) - S(r)), (REAL)S(r * 2), (REAL)S(r * 2));
    GdipDeleteBrush(brush);
}
// A smooth curve through x, y pairs. dash 0 is solid; otherwise dashes this long flow along by `phase`.
void wn_wire(const float *xy, size_t n, uint32_t color, float width, float dash, float phase) {
    REAL p[128];
    void *pen;
    int count = (int)min(n / 2, 64);
    if (count < 2) return;
    for (int i = 0; i < count; i++) { p[i * 2] = (REAL)X(xy[i * 2]); p[i * 2 + 1] = (REAL)Y(xy[i * 2 + 1]); }
    GdipCreatePen1(argb(color), (REAL)S(width), 2, &pen);
    if (dash > 0) { // dashes are measured in pen widths
        REAL on = dash / width, pair[2] = { on, on };
        GdipSetPenDashArray(pen, pair, 2);
        GdipSetPenDashOffset(pen, -phase / width);
    } else GdipSetPenLineCap197819(pen, 2, 2, 2); // round ends
    GdipDrawCurve(gfx, pen, p, count);
    GdipDeletePen(pen);
}
// The canvas's dotted background, moving with it.
void wn_dots(float step, uint32_t color, uint32_t behind) {
    static HBITMAP tile;
    static HBRUSH brush;
    static int tile_px;
    double want = S(step);
    while (want < 14 * scale) want *= 2;
    int px = near_px(want);
    if (px != tile_px || !brush) {
        HDC mem = CreateCompatibleDC(next.dc);
        if (brush) DeleteObject(brush);
        if (tile) DeleteObject(tile);
        tile = CreateCompatibleBitmap(next.dc, px, px);
        HGDIOBJ old = SelectObject(mem, tile);
        RECT all = { 0, 0, px, px }, dot = { 0, 0, max(1, near_px(1.5 * scale)), max(1, near_px(1.5 * scale)) };
        SetDCBrushColor(mem, gdi(behind));
        FillRect(mem, &all, GetStockObject(DC_BRUSH));
        SetDCBrushColor(mem, gdi(color));
        FillRect(mem, &dot, GetStockObject(DC_BRUSH));
        SelectObject(mem, old);
        DeleteDC(mem);
        brush = CreatePatternBrush(tile);
        tile_px = px;
    }
    RECT r = { 0, 0, next.w, next.h };
    SetBrushOrgEx(next.dc, ((near_px(X(0)) % px) + px) % px, ((near_px(Y(0)) % px) + px) % px, NULL);
    FillRect(next.dc, &r, brush);
}

static HFONT font(int px, int weight) {
    int at = 0;
    for (int i = 0; i < 48; i++) {
        if (fonts[i].font && fonts[i].px == px && fonts[i].weight == weight) { fonts[i].used = frame; return fonts[i].font; }
        if (fonts[i].used < fonts[at].used) at = i;
    }
    if (fonts[at].font) { SelectObject(dc, GetStockObject(SYSTEM_FONT)); DeleteObject(fonts[at].font); }
    fonts[at].px = px;
    fonts[at].weight = weight;
    fonts[at].used = frame;
    return fonts[at].font = make_font(px, weight);
}
// style: 0 left, 1 centered, 4 right; plus 2 to wrap from the top instead of one line that ends in "..."
void wn_text(float x, float y, float w, float h, const uint8_t *s, size_t n, float size, int32_t weight, uint32_t color, uint32_t style) {
    wchar_t t[600];
    int k = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)min(n, 590), t, 600) : 0;
    int px = near_px(S(size));
    if (!k || px < 3) return;
    RECT r = { near_px(X(x)), near_px(Y(y)), near_px(X(x + w)), near_px(Y(y + h)) };
    GdipFlush(gfx, 1);
    SelectObject(dc, font(px, weight));
    SetTextColor(dc, gdi(color));
    DrawTextW(dc, t, k, &r, DT_NOPREFIX | DT_END_ELLIPSIS | (style & 1 ? DT_CENTER : style & 4 ? DT_RIGHT : DT_LEFT) | (style & 2 ? DT_WORDBREAK | DT_EDITCONTROL : DT_SINGLELINE | DT_VCENTER));
}
// A program's own icon. Returns 0 if it has none.
uint32_t wn_icon(float x, float y, float size, const uint8_t *path, size_t n) {
    wchar_t p[1024];
    int px = near_px(S(size)), at = -1;
    p[n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)path, (int)min(n, 1000), p, 1023) : 0] = 0;
    for (int i = 0; i < 128 && at < 0; i++) if (!icons[i].path || (icons[i].px == px && !wcscmp(icons[i].path, p))) at = i;
    if (at < 0) { // full: start again
        for (int i = 0; i < 128; i++) { free(icons[i].path); if (icons[i].icon) DestroyIcon(icons[i].icon); }
        memset(icons, 0, sizeof icons);
        at = 0;
    }
    if (!icons[at].path) {
        icons[at].path = _wcsdup(p);
        icons[at].px = px;
        if (SHDefExtractIconW(p, 0, 0, &icons[at].icon, NULL, (UINT)px) != S_OK) icons[at].icon = NULL;
    }
    if (!icons[at].icon) return 0;
    GdipFlush(gfx, 1);
    DrawIconEx(dc, near_px(X(x)), near_px(Y(y)), icons[at].icon, px, px, 0, NULL, DI_NORMAL);
    return 1;
}

static uint64_t hash(const uint8_t *s, size_t n) {
    uint64_t h = 14695981039346656037u;
    for (size_t i = 0; i < n; i++) h = (h ^ s[i]) * 1099511628211u;
    return h ? h : 1;
}
static Card *find_card(uint64_t id) {
    for (int i = 0; i < 160; i++) if (cards[i].bmp && cards[i].id == id) return &cards[i];
    return NULL;
}
// Returns 1 if the card has to be drawn: `look` describes everything on it, so an unchanged one is kept.
// Drawing then goes to the card, from its own top left corner, until wn_card_end.
uint32_t wn_card(uint64_t id, const uint8_t *look, size_t n, float w, float h, uint32_t fill) {
    uint64_t sig = hash(look, n);
    int pw = near_px(S(w)), ph = near_px(S(h));
    Card *c = find_card(id);
    if (c) c->used = frame;
    if (pw < 1 || ph < 1 || (c && c->sig == sig && c->w == pw && c->h == ph)) return 0;
    if (!c) {
        c = &cards[0];
        for (int i = 0; i < 160; i++) { if (!cards[i].bmp) { c = &cards[i]; break; } if (cards[i].used < c->used) c = &cards[i]; }
    }
    if (!c->bmp || c->w != pw || c->h != ph) {
        if (c->bmp) DeleteObject(c->bmp);
        c->bmp = CreateCompatibleBitmap(next.dc, pw, ph);
        if (!c->bmp) return 0;
    }
    c->id = id; c->sig = sig; c->w = pw; c->h = ph; c->used = frame;
    if (!card.dc) card.dc = CreateCompatibleDC(next.dc);
    GdipDeleteGraphics(gfx);
    SelectObject(card.dc, c->bmp);
    RECT r = { 0, 0, pw, ph };
    SetDCBrushColor(card.dc, gdi(fill));
    FillRect(card.dc, &r, GetStockObject(DC_BRUSH));
    kept_x = view_x; kept_y = view_y; kept_z = view_z;
    view_x = view_y = 0;
    start_gfx(card.dc);
    return 1;
}
void wn_card_end(void) {
    static HBITMAP none;
    GdipDeleteGraphics(gfx);
    if (!none) none = CreateBitmap(1, 1, 1, 1, NULL);
    SelectObject(card.dc, none);
    view_x = kept_x; view_y = kept_y; view_z = kept_z;
    start_gfx(next.dc);
}
// Copies a card to the picture. alpha runs from 0 to 1.
void wn_put(uint64_t id, float x, float y, float radius, float alpha, uint32_t border, float border_w) {
    Card *c = find_card(id);
    if (!c || alpha <= 0) return;
    c->used = frame;
    int l = near_px(X(x)), t = near_px(Y(y)), round = near_px(S(radius) * 2);
    if (!card.dc) return;
    GdipFlush(gfx, 1);
    HGDIOBJ old = SelectObject(card.dc, c->bmp);
    HRGN shape = CreateRoundRectRgn(l, t, l + c->w + 1, t + c->h + 1, round, round);
    SelectClipRgn(next.dc, shape);
    if (alpha >= 1) BitBlt(next.dc, l, t, c->w, c->h, card.dc, 0, 0, SRCCOPY);
    else AlphaBlend(next.dc, l, t, c->w, c->h, card.dc, 0, 0, c->w, c->h, (BLENDFUNCTION){ AC_SRC_OVER, 0, (BYTE)(alpha * 255), 0 });
    SelectClipRgn(next.dc, NULL);
    DeleteObject(shape);
    SelectObject(card.dc, old);
    if (border_w > 0) {
        void *pen;
        double in = 0.5 * S(border_w);
        void *path = round_path(l + in, t + in, c->w - in * 2, c->h - in * 2, S(radius));
        GdipCreatePen1((argb(border) & 0xFFFFFFu) | (UINT32)(min(alpha, 1.0f) * 255) << 24, (REAL)S(border_w), 2, &pen);
        GdipDrawPath(gfx, pen, path);
        GdipDeletePen(pen);
        GdipDeletePath(path);
    }
}

void wn_cursor(uint32_t kind) { InterlockedExchange(&cursor, (LONG)kind); }

// Lets the user edit a text in place. An EV_EDITED event follows; its amount is 0 if they pressed Esc.
void wn_edit(float x, float y, float w, float h, const uint8_t *text, size_t n, float size) {
    wchar_t t[256];
    t[n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)min(n, 250), t, 255) : 0] = 0;
    SendMessageW(win, ASK_EDIT, 0, (LPARAM)&(Ask){ near_px(X(x)), near_px(Y(y)), near_px(S(w)), near_px(S(h)), near_px(S(size)), t });
}
uint64_t wn_edited(uint8_t *out, size_t cap) {
    EnterCriticalSection(&lock);
    int n = WideCharToMultiByte(CP_UTF8, 0, edited, (int)wcslen(edited), (char *)out, (int)cap, NULL, NULL);
    LeaveCriticalSection(&lock);
    return (uint64_t)max(n, 0);
}

static void copy_text(wchar_t *to, int cap, const uint8_t *s, size_t n) {
    to[n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)min(n, (size_t)cap - 1), to, cap - 1) : 0] = 0;
}
// Puts the icon in the tray, or changes its tip.
void wn_tray(const uint8_t *tip, size_t n, uint32_t vpns_on) {
    can_disconnect = vpns_on != 0;
    copy_text(tray.szTip, 128, tip, n);
    if (tray.hWnd) { tray.uFlags = NIF_TIP | NIF_SHOWTIP; Shell_NotifyIconW(NIM_MODIFY, &tray); return; }
    asked_quit = RegisterWindowMessageW(L"OpenXNode.quit"); // from Setup, which has to close the app for real
    asked_show = RegisterWindowMessageW(L"OpenXNode.show"); // from a second copy
    new_taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    ChangeWindowMessageFilterEx(win, new_taskbar, MSGFLT_ALLOW, NULL); // Explorer has fewer rights than this window
    ChangeWindowMessageFilterEx(win, FROM_TRAY, MSGFLT_ALLOW, NULL);
    tray.hIcon = LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    tray.hWnd = win;
    add_tray();
}
void wn_tray_end(void) { if (tray.hWnd) Shell_NotifyIconW(NIM_DELETE, &tray); }
// A Windows notification, unless the user is looking at the window already.
void wn_notify(const uint8_t *title, size_t title_n, const uint8_t *text, size_t n) {
    if (!tray.hWnd || GetForegroundWindow() == win) return;
    copy_text(tray.szInfoTitle, 64, title, title_n);
    copy_text(tray.szInfo, 256, text, n);
    tray.uFlags = NIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &tray);
}
