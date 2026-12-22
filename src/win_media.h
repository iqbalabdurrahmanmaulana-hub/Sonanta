#pragma once
// Windows media keys, isolated in their own translation unit because
// windows.h and raylib.h declare colliding names (Rectangle, CloseWindow).
struct MediaKeyCallbacks {
    void (*togglePlay)();
    void (*next)();
    void (*prev)();
};
// Call after the raylib window exists. No-op if registration fails.
void InstallMediaKeys(void* windowHandle, MediaKeyCallbacks callbacks);
