#include "win_media.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

static WNDPROC g_origProc = nullptr;
static MediaKeyCallbacks g_cb{};

static LRESULT CALLBACK MediaKeyProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_HOTKEY) {
        if (wp == 1 && g_cb.togglePlay) g_cb.togglePlay();
        else if (wp == 2 && g_cb.next) g_cb.next();
        else if (wp == 3 && g_cb.prev) g_cb.prev();
        return 0;
    }
    if (msg == WM_APPCOMMAND) {
        int cmd = GET_APPCOMMAND_LPARAM(lp);
        if (cmd == APPCOMMAND_MEDIA_PLAY_PAUSE && g_cb.togglePlay) { g_cb.togglePlay(); return TRUE; }
        if (cmd == APPCOMMAND_MEDIA_NEXTTRACK && g_cb.next) { g_cb.next(); return TRUE; }
        if (cmd == APPCOMMAND_MEDIA_PREVIOUSTRACK && g_cb.prev) { g_cb.prev(); return TRUE; }
    }
    return CallWindowProcW(g_origProc, hwnd, msg, wp, lp);
}

void InstallMediaKeys(void* windowHandle, MediaKeyCallbacks callbacks) {
    HWND hwnd = (HWND)windowHandle;
    if (!hwnd) return;
    g_cb = callbacks;
    g_origProc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)MediaKeyProc);
    RegisterHotKey(hwnd, 1, 0, VK_MEDIA_PLAY_PAUSE);
    RegisterHotKey(hwnd, 2, 0, VK_MEDIA_NEXT_TRACK);
    RegisterHotKey(hwnd, 3, 0, VK_MEDIA_PREV_TRACK);
}
