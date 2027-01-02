// SPDX-License-Identifier: GPL-3.0-only
// 1.1.2 overlay mode (see overlay.h).
// Checked on the RTX 5080 PC (12-04 night, a test program): a window with WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
// fully opaque, keeps a flip-model swap chain with tearing (no present failed); WindowFromPoint over it finds the window below
// (clicks go there); the window in front stays in front; with WDA_EXCLUDEFROMCAPTURE a screen grab sees what is below it. The
// picture's own child window (its swap chain made for the program window) moved into such a window with SetParent kept working.
// So the picture window is only moved, the presenting code stays as it is.
#include "overlay.h"
#include "app.h"
#include "base.h"
#include "video.h"
#include "rec.h"

static HWND ovl;
static bool active, shown;
static volatile LONG resting;
bool overlay_resting() { return resting != 0; }
static bool nothing_on()
{
    static const bool off = GetEnvironmentVariableW(L"PKAPP_NO_REST", nullptr, 0) > 0; // tests
    return !off && app.device.rfind(L"window:", 0) == 0 && !tune.on && !tune.nr && !tune.sharpen && !tune.vivid && !tune.noise && !tune.edges && !tune.c_light && !tune.c_contrast &&
           !tune.c_color && !tune.c_warm && !tune.c_tint && !tune.c_shade && !rec_on();
}
static RECT at;

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m)
    {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_ERASEBKGND: return 1;
    }
    return DefWindowProcW(h, m, w, l);
}
static bool make()
{
    if (ovl) return true;
    WNDCLASSW c{};
    c.lpfnWndProc = proc;
    c.hInstance = GetModuleHandleW(nullptr);
    c.lpszClassName = L"PeussokOverlay";
    c.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RegisterClassW(&c);
    ovl = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, c.lpszClassName, L"PEUSSOK overlay",
                          WS_POPUP | WS_CLIPCHILDREN, 0, 0, 16, 16, nullptr, nullptr, c.hInstance, nullptr);
    if (!ovl) { logf("overlay: window failed %lu", GetLastError()); return false; }
    SetLayeredWindowAttributes(ovl, 0, 255, LWA_ALPHA);
    if (GetEnvironmentVariableW(L"PKAPP_NO_EXCLUDE", nullptr, 0)) {} // tests: screenshots of the overlay
    else if (!SetWindowDisplayAffinity(ovl, 0x11 /* WDA_EXCLUDEFROMCAPTURE */)) logf("overlay: cannot be left out of captures (%lu)", GetLastError());
    return true;
}
HWND overlay_window() { return ovl; }
bool overlay_active() { return active; }
// The game in front: anything but the program's own windows (its settings window over the game hides the overlay, so it can be used).
static bool game_in_front()
{
    HWND f = GetForegroundWindow();
    if (!f) return true;
    HWND root = GetAncestor(f, GA_ROOTOWNER);
    if (IsIconic(app.window)) return true; // minimized: Windows may still call it the window in front
    return root != app.window && f != app.window;
}
void overlay_tick(bool want, const RECT &area)
{
    static ULONGLONG idle_since, woke;
    const ULONGLONG now = GetTickCount64();
    // the overlay off and the program's window minimized: nobody sees the picture (5080, Forza: 92 fps instead of 121 for nothing)
    const bool unseen = !want && !active && app.device.rfind(L"window:", 0) == 0 && IsIconic(app.window) && !rec_on();
    if (!unseen && (!want || !nothing_on())) { idle_since = 0; if (InterlockedExchange(&resting, 0)) { woke = now; logf("overlay: works again"); } }
    else if (!idle_since) idle_since = now;
    else if (now - idle_since > 1000 && !InterlockedExchange(&resting, 1)) logf("overlay: %s, rests", want ? "nothing is on" : "nobody sees the picture");
    const bool can = want && area.right > area.left && area.bottom > area.top && app.view;
    if (can && !active)
    {
        if (!make()) return;
        if (app.fullscreen) app_fullscreen(false);
        SetParent(app.view, ovl);
        active = true;
        at = RECT{};
        logf("overlay: on");
    }
    else if (!can && active)
    {
        ShowWindow(ovl, SW_HIDE);
        SetParent(app.view, app.window);
        active = shown = false;
        logf("overlay: off");
        app_screen_changed(); // the picture back into the program window
        return;
    }
    if (!active) return;
    if (!EqualRect(&at, &area))
    {
        at = area;
        const int w = area.right - area.left, h = area.bottom - area.top;
        SetWindowPos(ovl, HWND_TOPMOST, area.left, area.top, w, h, SWP_NOACTIVATE);
        MoveWindow(app.view, 0, 0, w, h, TRUE);
        ShowWindow(app.view, SW_SHOWNA);
        logf("overlay: over %ld,%ld %dx%d", area.left, area.top, w, h);
    }
    const bool show = game_in_front() && !resting && (!woke || now - woke > 300); // after a rest: with the first new picture
    if (show != shown)
    {
        shown = show;
        if (show) SetWindowPos(ovl, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        else ShowWindow(ovl, SW_HIDE);
    }
}
