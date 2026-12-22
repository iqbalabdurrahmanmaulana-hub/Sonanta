// Sonanta - an ultra-light native MP3 player for Windows and Linux.
// One small binary per platform, no installer, no account, no internet,
// no telemetry. UI/audio/input: raylib (OpenGL). Folder dialog:
// tinyfiledialogs. Everything else (ID3, playlist, layout) is this file.
//
// Stack choice, briefly: raylib bundles MP3 streaming (miniaudio), text,
// image loading and drag-and-drop in one static C library, which keeps
// this file small and the build identical on all three OSes. SDL3 would
// need SDL_ttf/SDL_image plus hand-rolled text layout for the same result.

#include "raylib.h"
#include "tinyfiledialogs.h"
#include "font_data.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include "win_media.h"
#endif

namespace fs = std::filesystem;

// ---------------------------------------------------------------------------
// Identity
// ---------------------------------------------------------------------------
static const char* APP_NAME = "Sonanta";
static const char* APP_VERSION = "1.0.0";

// ---------------------------------------------------------------------------
// Locked palette v1.1: black x bone - flat colours only, no gradients.
// Bone is reserved for text, the play button, seek progress and the
// active tab/row; everything else is black and charcoal panels.
// ---------------------------------------------------------------------------
static const Color COL_BG     = { 0x0A, 0x0A, 0x0A, 255 }; // black background
static const Color COL_PANEL  = { 0x14, 0x14, 0x14, 255 }; // panels / chips
static const Color COL_PANEL2 = { 0x1E, 0x1E, 0x1E, 255 }; // raised / active row
static const Color COL_BONE   = { 0xED, 0xE6, 0xDA, 255 }; // bone
static const Color COL_MUTED  = { 0xA7, 0x9F, 0x92, 255 }; // secondary text
static const Color COL_FAINT  = { 0x6E, 0x67, 0x5C, 255 }; // dim text / grips

struct Track {
    std::string path;   // UTF-8
    std::string title;
    std::string artist;
    double durationSec = 0;
    long long fileTime = 0;   // file modification time (seconds, for sorting)
    unsigned long long fileSize = 0;
    bool missing = false;
};
enum PlaylistKind { PL_ALL = 0, PL_FAVORITES = 1, PL_RECENT = 2, PL_USER = 3 };
struct Playlist {
    std::string name;
    bool builtin = false;          // All/Favorites/Recent: no rename/delete
    std::vector<Track> tracks;
    std::string file;              // .m3u8 path (user playlists)
    int kind = PL_USER;
};
enum RepeatMode { REPEAT_OFF = 0, REPEAT_ALL = 1, REPEAT_ONE = 2 };
enum DragMode { DRAG_NONE, DRAG_SEEK, DRAG_VOLUME, DRAG_ROW };

static std::vector<Playlist> g_playlists = {
    Playlist{ "All songs", true, {}, "", PL_ALL },
    Playlist{ "Favorites", true, {}, "", PL_FAVORITES },
    Playlist{ "Recently played", true, {}, "", PL_RECENT },
};
static int PlaylistIndexByKind(int kind) {
    for (int i = 0; i < (int)g_playlists.size(); i++)
        if (g_playlists[i].kind == kind) return i;
    return -1;
}
static int FavoritesIdx() { return PlaylistIndexByKind(PL_FAVORITES); }
static int RecentIdx() { return PlaylistIndexByKind(PL_RECENT); }
static bool IsFavoritePath(const std::string& path) {
    int fi = FavoritesIdx();
    if (fi < 0) return false;
    for (auto& t : g_playlists[fi].tracks)
        if (t.path == path) return true;
    return false;
}
static bool PlaylistContainsPath(int plIdx, const std::string& path) {
    if (plIdx < 0 || plIdx >= (int)g_playlists.size()) return false;
    for (auto& t : g_playlists[plIdx].tracks)
        if (t.path == path) return true;
    return false;
}
static int g_active = 0;       // playlist shown in the list
static int g_playingPl = -1;   // playlist the playing track belongs to
static int g_selected = -1;    // selected track index in active playlist
#define g_tracks (g_playlists[g_active].tracks)
static std::vector<int> g_view;
static int g_current = -1;
static int g_scroll = 0;
static bool g_playing = false;
static bool g_paused = false;
static bool g_shuffle = false;
static RepeatMode g_repeat = REPEAT_OFF;
static float g_volume = 0.8f;
static DragMode g_drag = DRAG_NONE;
static std::string g_folder;
static std::string g_query;
static std::string g_savedPlaylist;
// Last played song, restored paused on the next launch (resume).
// Persisted in sonanta.ini; updated periodically while playing and on
// pause / seek / track change / normal close, so a crash loses at
// most a few seconds of position.
struct ResumeState {
    std::string playlist;  // context playlist name ("" = standalone)
    std::string path;      // MP3 path ("" = nothing to resume)
    double position = 0;   // seconds into the song
    bool paused = true;
};
static ResumeState g_resume;
static bool g_searchFocus = false;
static float g_tabScroll = 0;
// Context menu (track row / playlist tab) and modal dialogs.
enum MenuAction { MENU_ADD_TO, MENU_REMOVE_TRACK, MENU_RENAME_PL, MENU_DELETE_PL, MENU_SORT, MENU_QUEUE_ADD, MENU_TOGGLE_FAVORITE, MENU_CLEAR_RECENT, MENU_NONE };
struct MenuItem { std::string label; MenuAction action; int arg; bool separator = false; bool disabled = false; };
static bool g_menuOpen = false;
static Vector2 g_menuPos{};
static std::vector<MenuItem> g_menuItems;
static int g_menuTrack = -1;
enum ModalKind { MODAL_NONE, MODAL_CREATE, MODAL_RENAME, MODAL_CONFIRM_DELETE };
static ModalKind g_modal = MODAL_NONE;
static std::string g_modalText;
static int g_modalTarget = -1;
// Row drag-reorder state.
static int g_dragRow = -1;      // track index being dragged
static float g_dragRowY = 0;    // mouse y while dragging
static int g_dropPos = -1;      // insertion index in view coordinates
// Press candidate: a row press becomes a drag only after the pointer
// moves past the threshold; releasing before that is a plain click (play).
static int g_pressRow = -1;     // track index pressed, not yet dragging
static int g_pressView = -1;    // its index in view coordinates
static Vector2 g_pressPos{};    // where the press started
static bool DragThresholdExceeded(float dx, float dy, float threshold) {
    return dx * dx + dy * dy > threshold * threshold;
}
// Play queue: songs to play next, in order, before playback
// continues with the playlist. Session-only, duplicates allowed.
struct QueueItem { Track track; int plIdx; };
static std::vector<QueueItem> g_queue;
static bool g_queueOpen = false;
static int g_queueScroll = 0;
// A queued song removed from its playlist still plays standalone; when
// the queue runs out, playback resumes after the pre-queue position.
static Track g_nowStandalone;
static bool g_nowStandaloneActive = false;
static int g_resumePl = -1;
static int g_resumeIdx = -1;
static bool g_lastWasQueue = false;

static Music g_music{};
static bool g_musicLoaded = false;
// When no audio device is available raylib still decodes the MP3 but
// the stream buffer is null and SeekMusicStream would crash; the
// restored position is then held here so the UI still shows it.
static double g_cursorOverride = -1;

// End-of-track detection. The old check required the stream to report
// "not playing" AND the cursor to sit within 0.25s of the reported
// length at the same moment; on Windows/miniaudio that conjunction can
// never happen (the cursor may reset to 0 when the stream ends, the
// reported length may overshoot the last cursor value, or the stream
// may keep reporting "playing" with the cursor pinned at the end), so
// playback just stopped at the end of a song. This detector instead
// watches the cursor's history and fires once when any end signature
// appears. Seeks notify it (EndSeek) so a manual jump back from near
// the end is not mistaken for a cursor wrap.
struct EndDetector {
    bool active = false;     // a track is loaded and may end
    bool fired = false;      // already fired for this track (latch)
    bool sawPlaying = false; // stream was seen playing (or seeked into)
    double prevCursor = 0;   // cursor at the previous poll
    double stoppedFor = 0;   // seconds the stream has reported stopped
};
static EndDetector g_end;
static void EndArm(double cursor, bool assumePlayed) {
    g_end = EndDetector{};
    g_end.active = true;
    g_end.prevCursor = cursor;
    g_end.sawPlaying = assumePlayed;
}
static void EndDisarm() { g_end.active = false; }
static void EndSeek(EndDetector& d, double cursor) {
    if (!d.active) return;
    d.prevCursor = cursor;
    d.stoppedFor = 0;
    if (cursor > 0.5) d.sawPlaying = true;
}
static bool EndPoll(EndDetector& d, bool playing, bool paused,
                    bool streamPlaying, double cursor, double length,
                    double dt) {
    if (!d.active || d.fired) return false;
    if (!playing || paused || length <= 0) {
        d.stoppedFor = 0;
        d.prevCursor = cursor;
        return false;
    }
    if (streamPlaying) {
        d.sawPlaying = true;
        d.stoppedFor = 0;
    } else if (d.sawPlaying) {
        d.stoppedFor += dt;
    }
    bool fire = false;
    if (d.sawPlaying) {
        // Cursor wrapped/reset after being near the end.
        if (d.prevCursor >= length - 1.5 && cursor < d.prevCursor - 1.0)
            fire = true;
        // Cursor pinned at the end while the stream still claims to play.
        if (cursor >= length - 0.05) fire = true;
        // Stream stopped near the end (length may overshoot the cursor).
        if (!streamPlaying && d.stoppedFor >= 0.249 && cursor >= length - 2.0)
            fire = true;
        // Stream stopped for good mid-song (bad length estimate or a
        // dead stream): skip on instead of sitting in silence.
        if (!streamPlaying && d.stoppedFor >= 0.999 && cursor > 2.0)
            fire = true;
    }
    d.prevCursor = cursor;
    if (fire) d.fired = true;
    return fire;
}
// ---------------------------------------------------------------------------
// 5-band equalizer: RBJ peaking biquads in the raylib stream processor.
// The processor receives float stereo frames at the device sample rate,
// pinned to 48 kHz (AUDIO_DEVICE_SAMPLE_RATE in CMakeLists / the zig
// build), so coefficients computed for 48 kHz are exact. Gains live in
// atomics written by the UI; coefficients and filter state are only
// touched by the audio callback (and the DSP selftest).
// ---------------------------------------------------------------------------
static const double EQ_SAMPLE_RATE = 48000.0;
static const double EQ_FREQS[5] = { 60, 230, 910, 3600, 14000 };
static const char* EQ_FREQ_LABELS[5] = { "60", "230", "910", "3.6k", "14k" };
struct EqPreset { const char* name; float gains[5]; };
// Presets are deliberately gentle and partly cut-based: the v1.1.4
// presets boosted up to +8 dB and the old preamp pulled the whole
// signal down by that much, so switching preset mostly made the song
// quieter and duller ("mendelep"). These keep broadband loudness
// close to Flat while changing the character.
static const EqPreset EQ_PRESETS[5] = {
    { "Flat",   { 0, 0, 0, 0, 0 } },
    { "Bass",   { 5, 3, 0, -1, -1 } },
    { "Rock",   { 4, 2, -1, 2, 4 } },
    { "Vocal",  { -2, -1, 3, 3, 1 } },
    { "Treble", { -1, -1, 0, 3, 5 } },
};
static const int EQ_PRESET_CUSTOM = 5;
static std::atomic<int> g_eqGainTenths[5] = { 0, 0, 0, 0, 0 };
static int g_eqPreset = 0; // index into EQ_PRESETS, or EQ_PRESET_CUSTOM
static bool g_eqOpen = false;
static int g_eqDragBand = -1;
static std::atomic<int> g_eqVersion{ 0 };
static std::atomic<bool> g_eqResetPending{ false };
static float EqGainDb(int band) {
    return std::clamp(g_eqGainTenths[band].load(), -120, 120) / 10.0f;
}
static void EqSetGainDb(int band, float db) {
    g_eqGainTenths[band].store(
        (int)std::lround(std::clamp(db, -12.0f, 12.0f) * 10.0f));
    g_eqVersion.fetch_add(1);
}
static void EqApplyPreset(int preset) {
    if (preset < 0 || preset >= 5) return;
    g_eqPreset = preset;
    for (int b = 0; b < 5; b++) EqSetGainDb(b, EQ_PRESETS[preset].gains[b]);
}
static bool EqIsFlat() {
    for (int b = 0; b < 5; b++) if (g_eqGainTenths[b].load() != 0) return false;
    return true;
}
struct EqBiquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
    double x1[2] = {}, x2[2] = {}, y1[2] = {}, y2[2] = {};
};
static EqBiquad g_eqFilters[5];
static int g_eqAppliedVersion = -1;
static double g_eqPreamp = 1.0;
static bool g_eqBypass = true;
static void EqResetState() {
    for (auto& f : g_eqFilters) {
        f.x1[0] = f.x1[1] = f.x2[0] = f.x2[1] = 0;
        f.y1[0] = f.y1[1] = f.y2[0] = f.y2[1] = 0;
    }
}
static void EqRecompute() {
    double maxBoostDb = 0;
    g_eqBypass = true;
    for (int b = 0; b < 5; b++) {
        double db = EqGainDb(b);
        if (db != 0) g_eqBypass = false;
        maxBoostDb = std::max(maxBoostDb, db);
        // RBJ peaking EQ, Q = 1.4: bands sit ~2 octaves apart, and a
        // slightly narrower bell than Q=1 keeps neighbouring bands
        // from stacking into mud.
        double A = std::pow(10.0, db / 40.0);
        double w = 2.0 * 3.14159265358979323846 * EQ_FREQS[b] / EQ_SAMPLE_RATE;
        double alpha = std::sin(w) / (2.0 * 1.4);
        double cosw = std::cos(w);
        double a0 = 1.0 + alpha / A;
        EqBiquad& f = g_eqFilters[b];
        f.b0 = (1.0 + alpha * A) / a0;
        f.b1 = (-2.0 * cosw) / a0;
        f.b2 = (1.0 - alpha * A) / a0;
        f.a1 = (-2.0 * cosw) / a0;
        f.a2 = (1.0 - alpha / A) / a0;
    }
    // Gentle headroom only: the first 3 dB of boost is free, beyond
    // that pull down half the excess. The old full-compensation
    // preamp (-maxBoost dB) dropped preset loudness to 48-76% of Flat
    // on broadband material, which reads as muffled; the soft limiter
    // in EqProcess catches the remaining peaks instead.
    double preampDb = -std::max(0.0, maxBoostDb - 3.0) * 0.5;
    g_eqPreamp = std::pow(10.0, preampDb / 20.0);
}
static void EqProcess(float* interleaved, unsigned int frames) {
    int version = g_eqVersion.load();
    if (version != g_eqAppliedVersion) {
        EqRecompute();
        g_eqAppliedVersion = version;
    }
    if (g_eqResetPending.exchange(false)) EqResetState();
    if (g_eqBypass) return; // Flat: bit-identical passthrough
    for (unsigned int i = 0; i < frames; i++) {
        for (int ch = 0; ch < 2; ch++) {
            double x = interleaved[i * 2 + ch] * g_eqPreamp;
            for (int b = 0; b < 5; b++) {
                EqBiquad& f = g_eqFilters[b];
                double y = f.b0 * x + f.b1 * f.x1[ch] + f.b2 * f.x2[ch]
                         - f.a1 * f.y1[ch] - f.a2 * f.y2[ch];
                f.x2[ch] = f.x1[ch]; f.x1[ch] = x;
                f.y2[ch] = f.y1[ch]; f.y1[ch] = y;
                x = y;
            }
            // Soft limiter above 0.85: smooth tanh knee, output stays
            // under full scale without the harshness of a hard clamp.
            const double knee = 0.85;
            if (x > knee)
                x = knee + (1.0 - knee) * std::tanh((x - knee) / (1.0 - knee));
            else if (x < -knee)
                x = -knee - (1.0 - knee) * std::tanh((-x - knee) / (1.0 - knee));
            interleaved[i * 2 + ch] = (float)x;
        }
    }
}
static void EqAudioCallback(void* buffer, unsigned int frames) {
    EqProcess((float*)buffer, frames);
}
// Attach the EQ to a freshly loaded stream (each track gets a new
// buffer). No audio device = null buffer = nothing to attach to.
static void AttachEq() {
    if (g_musicLoaded && g_music.stream.buffer) {
        AttachAudioStreamProcessor(g_music.stream, EqAudioCallback);
        g_eqResetPending.store(true);
    }
}
static Texture2D g_cover{};
static bool g_coverLoaded = false;
static Font g_fontReg{}, g_fontBold{};
static float g_scale = 1.0f;
static float S(float v) { return v * g_scale; }

// ---------------------------------------------------------------------------
// Small string helpers (UTF-8 throughout)
// ---------------------------------------------------------------------------
static std::string LowerAscii(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c += 32;
    return s;
}
static bool EndsWithMp3(const std::string& p) {
    return p.size() >= 4 && LowerAscii(p.substr(p.size() - 4)) == ".mp3";
}
static std::string FileStem(const std::string& p) {
    size_t slash = p.find_last_of("/\\");
    std::string name = slash == std::string::npos ? p : p.substr(slash + 1);
    size_t dot = name.find_last_of('.');
    if (dot != std::string::npos) name = name.substr(0, dot);
    return name;
}
static std::string FmtTime(double sec) {
    if (sec < 0 || !std::isfinite(sec)) sec = 0;
    int t = (int)sec;
    char buf[32];
    if (t >= 3600) snprintf(buf, sizeof(buf), "%d:%02d:%02d", t / 3600, (t / 60) % 60, t % 60);
    else snprintf(buf, sizeof(buf), "%d:%02d", t / 60, t % 60);
    return buf;
}
static void AppendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) out += (char)cp;
    else if (cp < 0x800) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

// Text-input helpers. The typed text is ALWAYS drawn as-is; only the
// caret blinks, as a separate bar. (The old code appended "|" to the
// string on blink frames, so placeholder/text alternated and the
// measured width oscillated - the typed name visibly flickered.)
struct InputDisplay { bool placeholder; bool caret; };
static InputDisplay InputDisplayState(const std::string& text, bool blinkOn) {
    return { text.empty(), blinkOn };
}
static void AppendInputChar(std::string& buf, int ch) {
    if (ch >= 32 && ch != 127 && buf.size() < 80) AppendUtf8(buf, (unsigned)ch);
}
static void BackspaceUtf8(std::string& buf) {
    if (buf.empty()) return;
    size_t n = buf.size() - 1;
    while (n > 0 && ((unsigned char)buf[n] & 0xC0) == 0x80) n--;
    buf = buf.substr(0, n);
}
static int g_forceCaret = -1; // screenshot tests: -1 blink, 0 off, 1 on
static bool CaretBlinkOn() {
    return g_forceCaret >= 0 ? g_forceCaret == 1 : ((int)(GetTime() * 2) % 2 == 0);
}

// ---------------------------------------------------------------------------
// ID3v2 parsing (title / artist / cover), hand-rolled and small on purpose.
// ---------------------------------------------------------------------------
static std::string DecodeId3Text(const unsigned char* p, size_t n) {
    if (n == 0) return {};
    unsigned enc = p[0];
    p++; n--;
    std::string out;
    if (enc == 3) { // UTF-8
        out.assign((const char*)p, n);
        size_t nul = out.find('\0');
        if (nul != std::string::npos) out = out.substr(0, nul);
    } else if (enc == 1 || enc == 2) { // UTF-16
        bool be = (enc == 2);
        if (n >= 2 && p[0] == 0xFF && p[1] == 0xFE) { be = false; p += 2; n -= 2; }
        else if (n >= 2 && p[0] == 0xFE && p[1] == 0xFF) { be = true; p += 2; n -= 2; }
        for (size_t i = 0; i + 1 < n; i += 2) {
            unsigned c = be ? (p[i] << 8) | p[i + 1] : (p[i + 1] << 8) | p[i];
            if (c == 0) break;
            if (c >= 0xD800 && c <= 0xDBFF && i + 3 < n) { // surrogate pair
                unsigned c2 = be ? (p[i + 2] << 8) | p[i + 3] : (p[i + 3] << 8) | p[i + 2];
                if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
                    AppendUtf8(out, 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00));
                    i += 2;
                    continue;
                }
            }
            AppendUtf8(out, c);
        }
    } else { // ISO-8859-1
        for (size_t i = 0; i < n && p[i]; i++) AppendUtf8(out, p[i]);
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '\0')) out.pop_back();
    return out;
}

static bool ReadId3(const std::string& path, std::string* title,
                    std::string* artist, std::vector<unsigned char>* cover) {
    std::ifstream f(fs::u8path(path), std::ios::binary);
    if (!f) return false;
    auto readAt = [&](std::streamoff off, unsigned char* buf, size_t len) -> size_t {
        f.clear();
        f.seekg(off, std::ios::beg);
        f.read((char*)buf, (std::streamsize)len);
        return (size_t)f.gcount();
    };
    unsigned char hdr[10];
    if (readAt(0, hdr, 10) == 10 && memcmp(hdr, "ID3", 3) == 0) {
        int major = hdr[3];
        long long tagSize = ((hdr[6] & 0x7F) << 21) | ((hdr[7] & 0x7F) << 14) |
                            ((hdr[8] & 0x7F) << 7) | (hdr[9] & 0x7F);
        long long pos = 10, end = 10 + tagSize;
        while (pos + 10 <= end) {
            unsigned char fh[10];
            if (readAt(pos, fh, 10) != 10 || fh[0] == 0) break;
            char id[5] = { (char)fh[0], (char)fh[1], (char)fh[2], (char)fh[3], 0 };
            long long fsize;
            if (major >= 4)
                fsize = ((fh[4] & 0x7F) << 21) | ((fh[5] & 0x7F) << 14) |
                        ((fh[6] & 0x7F) << 7) | (fh[7] & 0x7F);
            else
                fsize = (fh[4] << 24) | (fh[5] << 16) | (fh[6] << 8) | fh[7];
            if (fsize <= 0 || pos + 10 + fsize > end + 10) break;
            bool wantText = (strcmp(id, "TIT2") == 0 && title && title->empty()) ||
                            (strcmp(id, "TPE1") == 0 && artist && artist->empty());
            bool wantCover = (strcmp(id, "APIC") == 0 && cover && cover->empty());
            if ((wantText && fsize < 65536) || (wantCover && fsize < 8 * 1024 * 1024)) {
                std::vector<unsigned char> buf((size_t)fsize);
                if (readAt(pos + 10, buf.data(), buf.size()) == buf.size()) {
                    if (wantText) {
                        std::string v = DecodeId3Text(buf.data(), buf.size());
                        if (strcmp(id, "TIT2") == 0) *title = v; else *artist = v;
                    } else if (wantCover && buf.size() > 4) {
                        unsigned enc = buf[0];
                        size_t i = 1;
                        while (i < buf.size() && buf[i]) i++;
                        i += 2; // mime NUL + picture type
                        if (enc == 1 || enc == 2) {
                            while (i + 1 < buf.size() && !(buf[i] == 0 && buf[i + 1] == 0)) i += 2;
                            i += 2;
                        } else {
                            while (i < buf.size() && buf[i]) i++;
                            i += 1;
                        }
                        if (i < buf.size()) cover->assign(buf.begin() + i, buf.end());
                    }
                }
            }
            pos += 10 + fsize;
            if (title && artist && !title->empty() && !artist->empty() &&
                (!cover || !cover->empty()))
                break;
        }
    }
    return true;
}

// Rough duration from the first MPEG frame's bitrate; exact once playing.
static double EstimateDuration(const std::string& path) {
    std::error_code ec;
    auto size = fs::file_size(fs::u8path(path), ec);
    if (ec) return 0;
    std::ifstream f(fs::u8path(path), std::ios::binary);
    if (!f) return 0;
    unsigned char hdr[10];
    f.read((char*)hdr, sizeof(hdr));
    long long audioStart = 0;
    if (f.gcount() == 10 && memcmp(hdr, "ID3", 3) == 0)
        audioStart = 10 + (((hdr[6] & 0x7F) << 21) | ((hdr[7] & 0x7F) << 14) |
                           ((hdr[8] & 0x7F) << 7) | (hdr[9] & 0x7F));
    unsigned char buf[4096];
    f.clear();
    f.seekg(audioStart, std::ios::beg);
    f.read((char*)buf, sizeof(buf));
    size_t got = (size_t)f.gcount();
    static const int kBrV1[16] = {0,32,40,48,56,64,80,96,112,128,160,192,224,256,320,0};
    static const int kBrV2[16] = {0,8,16,24,32,40,48,56,64,80,96,112,128,144,160,0};
    for (size_t i = 0; i + 4 <= got; i++) {
        if (buf[i] == 0xFF && (buf[i + 1] & 0xE0) == 0xE0) {
            int version = (buf[i + 1] >> 3) & 3;
            int layer = (buf[i + 1] >> 1) & 3;
            int brIdx = (buf[i + 2] >> 4) & 0xF;
            if (layer != 1 || version == 1 || brIdx == 0 || brIdx == 15) continue;
            int kbps = (version == 3) ? kBrV1[brIdx] : kBrV2[brIdx];
            if (kbps <= 0) continue;
            long long audioBytes = (long long)size - audioStart;
            if (audioBytes <= 0) return 0;
            return (double)audioBytes * 8.0 / (kbps * 1000.0);
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Config: per-OS config dir; a sonanta.ini beside the exe wins (portable).
// ---------------------------------------------------------------------------
static std::string ExeDir(const char* argv0) {
    std::error_code ec;
    fs::path p = fs::canonical(fs::u8path(argv0 ? argv0 : ""), ec);
    if (ec || p.empty()) return ".";
    return p.parent_path().u8string();
}
static std::string ConfigPath(const char* argv0) {
    std::string beside = ExeDir(argv0) + "/sonanta.ini";
    std::error_code ec;
    if (fs::exists(fs::u8path(beside), ec)) return beside;
    fs::path dir;
#if defined(_WIN32)
    const char* appdata = getenv("APPDATA");
    dir = fs::u8path(appdata ? appdata : ".") / APP_NAME;
#elif defined(__APPLE__)
    const char* home = getenv("HOME");
    dir = fs::u8path(home ? home : ".") / "Library" / "Application Support" / APP_NAME;
#else
    const char* xdg = getenv("XDG_CONFIG_HOME");
    const char* home = getenv("HOME");
    dir = (xdg && *xdg) ? fs::u8path(xdg) / "sonanta"
                        : fs::u8path(home ? home : ".") / ".config" / "sonanta";
#endif
    fs::create_directories(dir, ec);
    return (dir / "sonanta.ini").u8string();
}
static std::string g_iniPath;
static void LoadSettings() {
    std::ifstream f(fs::u8path(g_iniPath));
    std::string line;
    while (std::getline(f, line)) {
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (!v.empty() && v.back() == '\r') v.pop_back();
        if (k == "folder") g_folder = v;
        else if (k == "playlist") g_savedPlaylist = (v == "Semua lagu") ? "" : v; // pre-1.1.3 name
        else if (k == "volume") g_volume = std::clamp(std::atoi(v.c_str()), 0, 100) / 100.0f;
        else if (k == "shuffle") g_shuffle = v == "1";
        else if (k == "repeat") {
            int r = std::atoi(v.c_str());
            g_repeat = (r >= 0 && r <= 2) ? (RepeatMode)r : REPEAT_OFF;
        }
        else if (k == "last_playlist") g_resume.playlist = v;
        else if (k == "last_path") g_resume.path = v;
        else if (k == "last_position_ms")
            g_resume.position = std::max(0LL, std::atoll(v.c_str())) / 1000.0;
        else if (k == "last_paused") g_resume.paused = v != "0";
        else if (k == "eq_preset") {
            g_eqPreset = EQ_PRESET_CUSTOM;
            for (int p = 0; p < 5; p++)
                if (v == EQ_PRESETS[p].name) g_eqPreset = p;
        }
        else if (k == "eq_gains") {
            int band = 0;
            size_t pos = 0;
            while (band < 5 && pos <= v.size()) {
                size_t comma = v.find(',', pos);
                std::string part = v.substr(pos, comma == std::string::npos
                                                     ? std::string::npos
                                                     : comma - pos);
                if (!part.empty())
                    g_eqGainTenths[band].store(
                        std::clamp(std::atoi(part.c_str()), -120, 120));
                band++;
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
            g_eqVersion.fetch_add(1);
        }
    }
}
static void SaveSettings() {
    if (g_iniPath.empty()) return;
    std::ofstream f(fs::u8path(g_iniPath), std::ios::trunc);
    if (!f) return;
    f << "folder=" << g_folder << "\n";
    f << "playlist=" << g_playlists[g_active].name << "\n";
    f << "volume=" << (int)std::lround(g_volume * 100) << "\n";
    f << "shuffle=" << (g_shuffle ? 1 : 0) << "\n";
    f << "repeat=" << (int)g_repeat << "\n";
    f << "last_playlist=" << g_resume.playlist << "\n";
    f << "last_path=" << g_resume.path << "\n";
    f << "last_position_ms=" << (long long)std::llround(
             std::max(0.0, g_resume.position) * 1000.0) << "\n";
    f << "last_paused=" << (g_resume.paused ? 1 : 0) << "\n";
    f << "eq_preset=" << (g_eqPreset >= 0 && g_eqPreset < 5
                              ? EQ_PRESETS[g_eqPreset].name : "Custom") << "\n";
    f << "eq_gains=";
    for (int b = 0; b < 5; b++)
        f << (b ? "," : "") << g_eqGainTenths[b].load();
    f << "\n";
}
static void SavePlaybackState(); // defined with the playback code

// ---------------------------------------------------------------------------
// Library
// ---------------------------------------------------------------------------
static void ScanFolderRec(const fs::path& dir, std::vector<std::string>& out, int depth) {
    if (depth > 12) return;
    std::error_code ec;
    for (auto it = fs::directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const auto& e = *it;
        std::error_code ec2;
        if (e.is_directory(ec2) && !e.is_symlink(ec2))
            ScanFolderRec(e.path(), out, depth + 1);
        else if (e.is_regular_file(ec2) && EndsWithMp3(e.path().u8string()))
            out.push_back(e.path().u8string());
    }
}
static void RebuildView() {
    g_view.clear();
    std::string q = LowerAscii(g_query);
    for (int i = 0; i < (int)g_tracks.size(); i++) {
        if (q.empty() ||
            LowerAscii(g_tracks[i].title).find(q) != std::string::npos ||
            LowerAscii(g_tracks[i].artist).find(q) != std::string::npos)
            g_view.push_back(i);
    }
    g_scroll = std::clamp(g_scroll, 0, std::max(0, (int)g_view.size() - 1));
}
static Track MakeTrack(const std::string& p) {
    Track t;
    t.path = p;
    std::error_code ec;
    t.missing = !fs::is_regular_file(fs::u8path(p), ec);
    if (!t.missing) {
        ReadId3(p, &t.title, &t.artist, nullptr);
        t.durationSec = EstimateDuration(p);
        std::error_code ec2;
        auto wt = fs::last_write_time(fs::u8path(p), ec2);
        if (!ec2)
            t.fileTime = (long long)std::chrono::duration_cast<std::chrono::seconds>(
                             wt.time_since_epoch()).count();
        t.fileSize = (unsigned long long)fs::file_size(fs::u8path(p), ec2);
        if (ec2) t.fileSize = 0;
    }
    if (t.title.empty()) t.title = FileStem(p);
    if (t.artist.empty()) t.artist = "Unknown artist";
    return t;
}

// Playlists live as standard .m3u8 files in a "playlists" folder next to
// sonanta.ini, so they work in other players too and survive uninstall.
static fs::path PlaylistsDir() {
    fs::path dir = fs::u8path(g_iniPath).parent_path() / "playlists";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}
static std::string SanitizeFileName(const std::string& name) {
    std::string out;
    for (char c : name) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|' || (unsigned char)c < 32)
            out += '-';
        else out += c;
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    if (out.empty()) out = "Playlist";
    return out;
}
static void SaveSemuaOrder(); // defined below
static void SavePlaylistFile(const Playlist& pl) {
    if (pl.kind == PL_ALL) { SaveSemuaOrder(); return; }
    fs::path file;
    if (pl.kind == PL_FAVORITES) file = PlaylistsDir() / ".favorites.m3u8";
    else if (pl.kind == PL_RECENT) file = PlaylistsDir() / ".recently-played.m3u8";
    else {
        if (pl.file.empty()) return;
        file = fs::u8path(pl.file);
    }
    std::ofstream f(file, std::ios::trunc);
    if (!f) return;
    f << "#EXTM3U\n#PLAYLIST:" << pl.name << "\n";
    for (auto& t : pl.tracks) {
        f << "#EXTINF:" << (int)t.durationSec << "," << t.artist << " - " << t.title << "\n";
        f << t.path << "\n";
    }
}
static std::vector<Track> LoadTrackListFile(const fs::path& file) {
    std::vector<Track> tracks;
    std::ifstream f(file);
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] != '#') tracks.push_back(MakeTrack(line));
    }
    return tracks;
}
static void SaveSemuaOrder() {
    std::ofstream f(PlaylistsDir() / ".semua-lagu.order.m3u8", std::ios::trunc);
    if (!f) return;
    f << "#EXTM3U\n#SONANTA-FOLDER:" << g_folder << "\n";
    for (auto& t : g_playlists[0].tracks) f << t.path << "\n";
}
static std::vector<std::string> LoadSemuaOrder(const std::string& folder) {
    std::vector<std::string> order;
    std::ifstream f(PlaylistsDir() / ".semua-lagu.order.m3u8");
    std::string line;
    bool folderOk = false;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("#SONANTA-FOLDER:", 0) == 0)
            folderOk = (line.substr(16) == folder);
        else if (!line.empty() && line[0] != '#')
            order.push_back(line);
    }
    if (!folderOk) order.clear();
    return order;
}
static void LoadPlaylists() {
    // Keep All songs tracks, reload Favorites/Recent/user playlists.
    Playlist semua = g_playlists[0];
    g_playlists.clear();
    g_playlists.push_back(std::move(semua));
    Playlist fav{ "Favorites", true, {}, "", PL_FAVORITES };
    fav.tracks = LoadTrackListFile(PlaylistsDir() / ".favorites.m3u8");
    g_playlists.push_back(std::move(fav));
    Playlist recent{ "Recently played", true, {}, "", PL_RECENT };
    recent.tracks = LoadTrackListFile(PlaylistsDir() / ".recently-played.m3u8");
    if (recent.tracks.size() > 50) recent.tracks.resize(50);
    g_playlists.push_back(std::move(recent));
    std::error_code ec;
    std::vector<fs::path> files;
    for (auto it = fs::directory_iterator(PlaylistsDir(),
             fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::string name = it->path().filename().u8string();
        if (name.size() > 5 && LowerAscii(name.substr(name.size() - 5)) == ".m3u8" &&
            name[0] != '.')
            files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    for (auto& file : files) {
        Playlist pl;
        pl.builtin = false;
        pl.kind = PL_USER;
        pl.file = file.u8string();
        pl.name = file.stem().u8string();
        std::ifstream f(file);
        std::string line;
        while (std::getline(f, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("#PLAYLIST:", 0) == 0 && line.size() > 10)
                pl.name = line.substr(10);
            else if (!line.empty() && line[0] != '#')
                pl.tracks.push_back(MakeTrack(line));
        }
        g_playlists.push_back(std::move(pl));
    }
    if (g_active >= (int)g_playlists.size()) g_active = 0;
}
static int FindPlaylist(const std::string& name) {
    if (name == "Semua lagu") return 0; // pre-1.1.3 builtin name
    for (int i = 0; i < (int)g_playlists.size(); i++)
        if (g_playlists[i].name == name) return i;
    return -1;
}
static int CreatePlaylist(const std::string& rawName) {
    std::string name = rawName;
    while (!name.empty() && name.front() == ' ') name.erase(name.begin());
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (name.empty()) name = "New playlist";
    std::string base = name;
    for (int n = 2; FindPlaylist(name) >= 0; n++)
        name = base + " " + std::to_string(n);
    Playlist pl;
    pl.name = name;
    pl.builtin = false;
    pl.kind = PL_USER;
    fs::path file = PlaylistsDir() / (SanitizeFileName(name) + ".m3u8");
    for (int n = 2; fs::exists(file); n++)
        file = PlaylistsDir() / (SanitizeFileName(name) + " (" + std::to_string(n) + ").m3u8");
    pl.file = file.u8string();
    g_playlists.push_back(std::move(pl));
    SavePlaylistFile(g_playlists.back());
    return (int)g_playlists.size() - 1;
}
static bool RenamePlaylist(int idx, const std::string& rawName) {
    if (idx < 0 || idx >= (int)g_playlists.size() ||
        g_playlists[idx].kind != PL_USER) return false;
    std::string name = rawName;
    while (!name.empty() && name.front() == ' ') name.erase(name.begin());
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (name.empty()) return false;
    int clash = FindPlaylist(name);
    if (clash >= 0 && clash != idx) return false;
    Playlist& pl = g_playlists[idx];
    fs::path newFile = PlaylistsDir() / (SanitizeFileName(name) + ".m3u8");
    std::error_code ec;
    if (newFile.u8string() != pl.file) {
        if (fs::exists(newFile, ec)) return false;
        fs::rename(fs::u8path(pl.file), newFile, ec);
        if (ec) return false;
        pl.file = newFile.u8string();
    }
    if (g_resume.playlist == pl.name) g_resume.playlist = name;
    pl.name = name;
    SavePlaylistFile(pl);
    SaveSettings();
    return true;
}
static void DeletePlaylist(int idx) {
    if (idx < 0 || idx >= (int)g_playlists.size() ||
        g_playlists[idx].kind != PL_USER) return;
    std::error_code ec;
    fs::remove(fs::u8path(g_playlists[idx].file), ec);
    g_playlists.erase(g_playlists.begin() + idx);
    if (g_playingPl == idx) g_playingPl = -1;
    else if (g_playingPl > idx) g_playingPl--;
    if (g_active == idx) g_active = 0;
    else if (g_active > idx) g_active--;
    g_selected = -1;
    SaveSettings();
}
static bool AddTrackToPlaylist(int plIdx, const Track& t) {
    if (plIdx < 0 || plIdx >= (int)g_playlists.size()) return false;
    Playlist& pl = g_playlists[plIdx];
    if (pl.kind == PL_RECENT) return false; // filled automatically
    for (auto& e : pl.tracks)
        if (e.path == t.path) return false; // no duplicates
    pl.tracks.push_back(t);
    SavePlaylistFile(pl);
    return true;
}
static void RemoveTrackFromPlaylist(int plIdx, int trackIdx) {
    if (plIdx < 0 || plIdx >= (int)g_playlists.size()) return;
    Playlist& pl = g_playlists[plIdx];
    if (trackIdx < 0 || trackIdx >= (int)pl.tracks.size()) return;
    pl.tracks.erase(pl.tracks.begin() + trackIdx);
    if (g_playingPl == plIdx) {
        if (g_current == trackIdx) g_current = -1;
        else if (g_current > trackIdx) g_current--;
    }
    SavePlaylistFile(pl);
}
static void MoveTrack(int plIdx, int from, int to) {
    if (plIdx < 0 || plIdx >= (int)g_playlists.size()) return;
    if (g_playlists[plIdx].kind == PL_RECENT) return; // chronological
    Playlist& pl = g_playlists[plIdx];
    int n = (int)pl.tracks.size();
    if (from < 0 || from >= n) return;
    to = std::clamp(to, 0, n - 1);
    if (from == to) return;
    Track t = pl.tracks[from];
    pl.tracks.erase(pl.tracks.begin() + from);
    pl.tracks.insert(pl.tracks.begin() + to, std::move(t));
    if (g_playingPl == plIdx && g_current >= 0) {
        if (g_current == from) g_current = to;
        else if (from < g_current && to >= g_current) g_current--;
        else if (from > g_current && to <= g_current) g_current++;
    }
    SavePlaylistFile(pl);
}
// Favorites: heart toggle, stored in playlists/.favorites.m3u8 in the
// order songs were added; drag reorder works and is saved.
static bool ToggleFavorite(const Track& t) {
    int fi = FavoritesIdx();
    if (fi < 0) return false;
    for (int i = 0; i < (int)g_playlists[fi].tracks.size(); i++) {
        if (g_playlists[fi].tracks[i].path == t.path) {
            RemoveTrackFromPlaylist(fi, i);
            if (g_active == fi) RebuildView();
            return false;
        }
    }
    AddTrackToPlaylist(fi, t);
    if (g_active == fi) RebuildView();
    return true;
}
// Recently played: every song that actually starts playing goes to the
// top (unique by path, newest first, capped at 50), persisted in
// playlists/.recently-played.m3u8. Order is chronological: no drag/sort.
static void RecordRecentPlay(const Track& t) {
    int ri = RecentIdx();
    if (ri < 0 || t.path.empty()) return;
    std::string playingPath, selectedPath;
    if (g_playingPl == ri && g_current >= 0 &&
        g_current < (int)g_playlists[ri].tracks.size())
        playingPath = g_playlists[ri].tracks[g_current].path;
    if (g_active == ri && g_selected >= 0 &&
        g_selected < (int)g_playlists[ri].tracks.size())
        selectedPath = g_playlists[ri].tracks[g_selected].path;
    auto& tracks = g_playlists[ri].tracks;
    for (int i = 0; i < (int)tracks.size(); i++)
        if (tracks[i].path == t.path) { tracks.erase(tracks.begin() + i); break; }
    tracks.insert(tracks.begin(), t);
    if (tracks.size() > 50) tracks.resize(50);
    SavePlaylistFile(g_playlists[ri]);
    if (!playingPath.empty()) {
        g_current = -1;
        for (int i = 0; i < (int)tracks.size(); i++)
            if (tracks[i].path == playingPath) g_current = i;
    }
    if (g_active == ri) {
        if (!selectedPath.empty()) {
            g_selected = -1;
            for (int i = 0; i < (int)tracks.size(); i++)
                if (tracks[i].path == selectedPath) g_selected = i;
        }
        RebuildView();
    }
}
static void ClearRecent() {
    int ri = RecentIdx();
    if (ri < 0) return;
    if (g_playingPl == ri && g_current >= 0 &&
        g_current < (int)g_playlists[ri].tracks.size()) {
        // Keep the song playing as a standalone track.
        g_nowStandalone = g_playlists[ri].tracks[g_current];
        g_nowStandaloneActive = true;
        g_playingPl = -1;
        g_current = -1;
    }
    g_playlists[ri].tracks.clear();
    SavePlaylistFile(g_playlists[ri]);
    if (g_active == ri) { g_selected = -1; g_scroll = 0; RebuildView(); }
}
// Sort criteria for the Sort menu. Sorting rewrites the playlist
// order permanently (saved like a manual drag); manual drag still works
// afterwards. Date = the MP3 file's modification time on disk.
enum SortMode {
    SORT_TITLE_ASC, SORT_TITLE_DESC, SORT_ARTIST_ASC, SORT_ARTIST_DESC,
    SORT_DURATION_ASC, SORT_DURATION_DESC, SORT_DATE_DESC, SORT_DATE_ASC,
    SORT_SIZE_ASC, SORT_SIZE_DESC, SORT_RANDOM
};
static int CmpText(const std::string& a, const std::string& b) {
    std::string la = LowerAscii(a), lb = LowerAscii(b);
    if (la < lb) return -1;
    if (la > lb) return 1;
    return 0;
}
static bool TrackLess(const Track& a, const Track& b, SortMode mode) {
    if (a.missing != b.missing) return b.missing; // missing files last
    int primary = 0;
    switch (mode) {
        case SORT_TITLE_ASC:  primary = CmpText(a.title, b.title); break;
        case SORT_TITLE_DESC: primary = CmpText(b.title, a.title); break;
        case SORT_ARTIST_ASC:  primary = CmpText(a.artist, b.artist); break;
        case SORT_ARTIST_DESC: primary = CmpText(b.artist, a.artist); break;
        case SORT_DURATION_ASC:
            primary = a.durationSec < b.durationSec ? -1
                    : a.durationSec > b.durationSec ? 1 : 0; break;
        case SORT_DURATION_DESC:
            primary = a.durationSec > b.durationSec ? -1
                    : a.durationSec < b.durationSec ? 1 : 0; break;
        case SORT_DATE_DESC: // newest first
            primary = a.fileTime > b.fileTime ? -1
                    : a.fileTime < b.fileTime ? 1 : 0; break;
        case SORT_DATE_ASC:  // oldest first
            primary = a.fileTime < b.fileTime ? -1
                    : a.fileTime > b.fileTime ? 1 : 0; break;
        case SORT_SIZE_ASC:
            primary = a.fileSize < b.fileSize ? -1
                    : a.fileSize > b.fileSize ? 1 : 0; break;
        case SORT_SIZE_DESC:
            primary = a.fileSize > b.fileSize ? -1
                    : a.fileSize < b.fileSize ? 1 : 0; break;
        case SORT_RANDOM: primary = 0; break; // handled in SortTracks
    }
    if (primary != 0) return primary < 0;
    int byTitle = CmpText(a.title, b.title);
    if (byTitle != 0) return byTitle < 0;
    return CmpText(a.path, b.path) < 0;
}
static void SortTracks(int plIdx, SortMode mode) {
    if (plIdx < 0 || plIdx >= (int)g_playlists.size()) return;
    if (g_playlists[plIdx].kind == PL_RECENT) return; // chronological
    Playlist& pl = g_playlists[plIdx];
    int n = (int)pl.tracks.size();
    if (n < 2) return;
    // Sort an index permutation so the playing/selected track can be
    // remapped exactly, even if a hand-edited .m3u8 has duplicates.
    std::vector<int> order(n);
    for (int i = 0; i < n; i++) order[i] = i;
    if (mode == SORT_RANDOM) {
        // Permanently shuffle the playlist order itself (unlike the
        // playback shuffle button, which only picks the next song).
        // xorshift64: enough for shuffling, keeps the binary small.
        unsigned long long rng =
            (unsigned long long)std::chrono::steady_clock::now()
                .time_since_epoch().count() ^ 0x9E3779B97F4A7C15ULL;
        auto nextRand = [&]() {
            rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
            return rng;
        };
        for (int tries = 0; tries < 8; tries++) {
            for (int i = n - 1; i > 0; i--)
                std::swap(order[i], order[(int)(nextRand() % (unsigned)(i + 1))]);
            bool same = true;
            for (int i = 0; i < n; i++) if (order[i] != i) same = false;
            if (!same || n < 3) break; // every click = a new order
        }
    } else {
        std::stable_sort(order.begin(), order.end(), [&](int x, int y) {
            return TrackLess(pl.tracks[x], pl.tracks[y], mode);
        });
    }
    std::vector<Track> sorted;
    sorted.reserve(n);
    std::vector<int> newPos(n);
    for (int i = 0; i < n; i++) {
        sorted.push_back(pl.tracks[order[i]]);
        newPos[order[i]] = i;
    }
    pl.tracks = std::move(sorted);
    if (g_playingPl == plIdx && g_current >= 0 && g_current < n)
        g_current = newPos[g_current];
    if (g_active == plIdx && g_selected >= 0 && g_selected < n)
        g_selected = newPos[g_selected];
    g_pressRow = -1;
    g_dragRow = -1;
    SavePlaylistFile(pl);
    if (g_active == plIdx) {
        RebuildView();
        // Back to the top so the new order is what the user sees.
        // Following the playing song instead made Shuffle order look
        // like the list merely slid to a random depth (Iqbal,
        // 2026-12-22: "ga beneran ke short, kaya di slide doang") —
        // the order had changed, but the viewport hid the proof.
        // Playing/selected indexes are already remapped above, so
        // playback continues with the same song wherever it landed.
        g_scroll = 0;
    }
}
static void SetSemuaTracks(std::vector<std::string> paths) {
    std::sort(paths.begin(), paths.end(),
              [](const std::string& a, const std::string& b) { return LowerAscii(a) < LowerAscii(b); });
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    // Saved manual order first (paths still present), new songs appended.
    std::vector<std::string> ordered;
    for (auto& p : LoadSemuaOrder(g_folder))
        if (std::find(paths.begin(), paths.end(), p) != paths.end() &&
            std::find(ordered.begin(), ordered.end(), p) == ordered.end())
            ordered.push_back(p);
    for (auto& p : paths)
        if (std::find(ordered.begin(), ordered.end(), p) == ordered.end())
            ordered.push_back(p);
    g_playlists[0].tracks.clear();
    for (auto& p : ordered) g_playlists[0].tracks.push_back(MakeTrack(p));
    if (g_active == 0) { g_scroll = 0; }
}
static bool LoadFolder(const std::string& folder) {
    std::vector<std::string> paths;
    ScanFolderRec(fs::u8path(folder), paths, 0);
    if (paths.empty()) return false;
    g_folder = folder;
    SetSemuaTracks(std::move(paths));
    SaveSettings();
    return true;
}

// ---------------------------------------------------------------------------
// Play queue helpers
// ---------------------------------------------------------------------------
static void QueueAdd(const Track& t, int plIdx) {
    g_queue.push_back(QueueItem{ t, plIdx });
}
static void QueueRemove(int pos) {
    if (pos >= 0 && pos < (int)g_queue.size())
        g_queue.erase(g_queue.begin() + pos);
}
static void QueueMove(int from, int to) {
    int n = (int)g_queue.size();
    if (from < 0 || from >= n) return;
    to = std::clamp(to, 0, n - 1);
    if (from == to) return;
    QueueItem item = g_queue[from];
    g_queue.erase(g_queue.begin() + from);
    g_queue.insert(g_queue.begin() + to, std::move(item));
}
static bool QueueItemMissing(const QueueItem& item) {
    if (item.track.missing) return true;
    std::error_code ec;
    return !fs::is_regular_file(fs::u8path(item.track.path), ec);
}
static int NextQueuePos() {
    for (int i = 0; i < (int)g_queue.size(); i++)
        if (!QueueItemMissing(g_queue[i])) return i;
    return -1;
}
// Pop the next playable queued song, dropping missing files on the way.
static bool PopNextQueueItem(QueueItem* out) {
    while (!g_queue.empty()) {
        QueueItem item = g_queue.front();
        g_queue.erase(g_queue.begin());
        if (!QueueItemMissing(item)) { *out = item; return true; }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Playback (raylib music stream = miniaudio under the hood, streamed)
// ---------------------------------------------------------------------------
static void FreeCover() {
    if (g_coverLoaded) { UnloadTexture(g_cover); g_coverLoaded = false; }
}
static void LoadCoverFor(const Track& t) {
    FreeCover();
    std::vector<unsigned char> bytes;
    std::string title, artist;
    ReadId3(t.path, &title, &artist, &bytes);
    if (bytes.size() < 4) return;
    const char* ext = nullptr;
    if (bytes[0] == 0xFF && bytes[1] == 0xD8) ext = ".jpg";
    else if (bytes[0] == 0x89 && bytes[1] == 'P') ext = ".png";
    else return;
    Image img = LoadImageFromMemory(ext, bytes.data(), (int)bytes.size());
    if (img.data) {
        g_cover = LoadTextureFromImage(img);
        SetTextureFilter(g_cover, TEXTURE_FILTER_BILINEAR);
        g_coverLoaded = true;
        UnloadImage(img);
    }
}
static bool PlayIndexIn(int plIdx, int idx) {
    if (plIdx < 0 || plIdx >= (int)g_playlists.size()) return false;
    g_nowStandaloneActive = false;
    auto& tracks = g_playlists[plIdx].tracks;
    if (idx < 0 || idx >= (int)tracks.size() || tracks[idx].missing) return false;
    if (g_musicLoaded) { StopMusicStream(g_music); UnloadMusicStream(g_music); g_musicLoaded = false; }
    g_cursorOverride = -1;
    g_music = LoadMusicStream(tracks[idx].path.c_str());
    g_current = idx;
    g_playingPl = plIdx;
    if (g_music.ctxData == nullptr) {
        g_playing = false; g_paused = false;
        EndDisarm();
        LoadCoverFor(tracks[idx]);
        return false;
    }
    g_musicLoaded = true;
    AttachEq();
    g_music.looping = false;
    float len = GetMusicTimeLength(g_music);
    if (len > 0) tracks[idx].durationSec = len;
    SetMusicVolume(g_music, g_volume);
    PlayMusicStream(g_music);
    g_playing = true;
    g_paused = false;
    EndArm(0, false);
    LoadCoverFor(tracks[idx]);
    for (int i = 0; plIdx == g_active && i < (int)g_view.size(); i++) {
        if (g_view[i] == idx) {
            int rowsVisible = std::max(1, (GetScreenHeight() - (int)S(160)) / (int)S(52));
            if (i < g_scroll || i >= g_scroll + rowsVisible)
                g_scroll = std::max(0, i - rowsVisible / 2);
            break;
        }
    }
    SetWindowTitle(TextFormat("%s - %s - %s", tracks[idx].title.c_str(),
                              tracks[idx].artist.c_str(), APP_NAME));
    RecordRecentPlay(tracks[g_current >= 0 ? g_current : idx]);
    SavePlaybackState();
    return true;
}
static bool PlayIndex(int idx) { g_lastWasQueue = false; return PlayIndexIn(g_active, idx); }
// Play a queued song that no longer lives in any playlist.
static bool PlayStandaloneTrack(const Track& t) {
    if (t.missing) return false;
    if (g_musicLoaded) { StopMusicStream(g_music); UnloadMusicStream(g_music); g_musicLoaded = false; }
    g_cursorOverride = -1;
    g_music = LoadMusicStream(t.path.c_str());
    g_nowStandalone = t;
    g_nowStandaloneActive = true;
    g_playingPl = -1;
    g_current = -1;
    if (g_music.ctxData == nullptr) {
        g_playing = false; g_paused = false;
        EndDisarm();
        LoadCoverFor(t);
        return false;
    }
    g_musicLoaded = true;
    AttachEq();
    g_music.looping = false;
    float len = GetMusicTimeLength(g_music);
    if (len > 0) g_nowStandalone.durationSec = len;
    SetMusicVolume(g_music, g_volume);
    PlayMusicStream(g_music);
    g_playing = true;
    g_paused = false;
    EndArm(0, false);
    LoadCoverFor(t);
    SetWindowTitle(TextFormat("%s - %s - %s", t.title.c_str(),
                              t.artist.c_str(), APP_NAME));
    RecordRecentPlay(t);
    SavePlaybackState();
    return true;
}
static double CursorSec();
static double LengthSec();
static void TogglePlay() {
    if (!g_musicLoaded) {
        if (g_playingPl == g_active && g_current >= 0) PlayIndex(g_current);
        else for (int vi : g_view) if (!g_tracks[vi].missing) { PlayIndex(vi); break; }
        return;
    }
    if (g_playing && !g_paused) {
        PauseMusicStream(g_music);
        g_paused = true;
        SavePlaybackState();
    } else {
        ResumeMusicStream(g_music);
        g_playing = true;
        g_paused = false;
        // Re-arm: resuming at (or near) the end must still advance.
        double cur = CursorSec(), len = LengthSec();
        if (cur < 2.0) {
            if (g_nowStandaloneActive) RecordRecentPlay(g_nowStandalone);
            else if (g_playingPl >= 0 && g_current >= 0 &&
                     g_current < (int)g_playlists[g_playingPl].tracks.size())
                RecordRecentPlay(g_playlists[g_playingPl].tracks[g_current]);
        }
        EndArm(cur, len > 0 && cur >= len - 2.0);
        SavePlaybackState();
    }
}
static int PlayingCount() {
    return (g_playingPl >= 0 && g_playingPl < (int)g_playlists.size())
               ? (int)g_playlists[g_playingPl].tracks.size() : 0;
}
static bool TrackMissing(int plIdx, int idx) {
    return plIdx < 0 || plIdx >= (int)g_playlists.size() || idx < 0 ||
           idx >= (int)g_playlists[plIdx].tracks.size() ||
           g_playlists[plIdx].tracks[idx].missing;
}
enum NextAction { NEXTACT_NONE, NEXTACT_REPEAT, NEXTACT_QUEUE, NEXTACT_PLAYLIST };
// What plays next: repeat-one (auto only, never consumes the queue),
// then the queue in order, then the playlist (shuffle applies there).
static NextAction DecideNext(bool manual) {
    if (g_repeat == REPEAT_ONE && !manual &&
        (g_nowStandaloneActive || !TrackMissing(g_playingPl, g_current)))
        return NEXTACT_REPEAT;
    if (NextQueuePos() >= 0) return NEXTACT_QUEUE;
    if (PlayingCount() > 0 || g_resumePl >= 0 ||
        (g_active >= 0 && !g_tracks.empty()))
        return NEXTACT_PLAYLIST;
    return NEXTACT_NONE;
}
static void PlayNext(bool manual) {
    NextAction action = DecideNext(manual);
    if (action == NEXTACT_REPEAT) {
        if (g_nowStandaloneActive) PlayStandaloneTrack(g_nowStandalone);
        else PlayIndexIn(g_playingPl, g_current);
        return;
    }
    if (action == NEXTACT_QUEUE) {
        if (!g_lastWasQueue && g_playingPl >= 0) {
            g_resumePl = g_playingPl;
            g_resumeIdx = g_current;
        }
        QueueItem item;
        while (PopNextQueueItem(&item)) {
            // Prefer playing it in its source playlist so playback
            // continues from that song once the queue is empty.
            int found = -1;
            if (item.plIdx >= 0 && item.plIdx < (int)g_playlists.size())
                for (int i = 0; i < (int)g_playlists[item.plIdx].tracks.size(); i++)
                    if (g_playlists[item.plIdx].tracks[i].path == item.track.path &&
                        !g_playlists[item.plIdx].tracks[i].missing) { found = i; break; }
            bool played = found >= 0 ? PlayIndexIn(item.plIdx, found)
                                     : PlayStandaloneTrack(item.track);
            if (played) { g_lastWasQueue = true; return; }
        }
        // Every queued file failed to load: fall through to playlist.
    }
    g_lastWasQueue = false;
    if (g_nowStandaloneActive) {
        // Queue exhausted after a standalone song: resume the playlist
        // position from before the queue (or the active playlist start).
        g_nowStandaloneActive = false;
        if (g_resumePl >= 0 && g_resumePl < (int)g_playlists.size()) {
            g_playingPl = g_resumePl;
            g_current = g_resumeIdx;
        } else {
            g_playingPl = g_active;
            g_current = -1;
        }
        g_resumePl = -1;
        g_resumeIdx = -1;
    }
    int n = PlayingCount();
    if (n == 0) { g_playing = false; return; }
    if (g_shuffle && n > 1) {
        for (int tries = 0; tries < n * 2; tries++) {
            int cand = rand() % n;
            if (cand != g_current && !TrackMissing(g_playingPl, cand)) {
                PlayIndexIn(g_playingPl, cand);
                return;
            }
        }
    }
    // Walk forward, skipping files that no longer exist.
    for (int step = 1; step <= n; step++) {
        int cand = g_current + step;
        if (cand >= n) {
            if (g_repeat == REPEAT_ALL || manual) cand -= n;
            else break;
        }
        if (!TrackMissing(g_playingPl, cand)) {
            PlayIndexIn(g_playingPl, cand);
            return;
        }
    }
    g_playing = false;
}
static void PlayPrev() {
    int n = PlayingCount();
    if (n == 0) return;
    if (g_musicLoaded && CursorSec() > 3.0) {
        if (g_music.stream.buffer) SeekMusicStream(g_music, 0);
        else g_cursorOverride = 0;
        EndSeek(g_end, 0);
        if (g_paused) TogglePlay();
        else SavePlaybackState();
        return;
    }
    for (int step = 1; step <= n; step++) {
        int cand = g_current - step;
        if (cand < 0) cand += n;
        if (!TrackMissing(g_playingPl, cand)) {
            PlayIndexIn(g_playingPl, cand);
            return;
        }
    }
}
static double CursorSec() {
    if (g_cursorOverride >= 0) return g_cursorOverride;
    return g_musicLoaded ? GetMusicTimePlayed(g_music) : 0;
}
static double LengthSec() {
    if (g_musicLoaded) {
        float l = GetMusicTimeLength(g_music);
        if (l > 0) return l;
    }
    if (g_nowStandaloneActive) return g_nowStandalone.durationSec;
    return (g_playingPl >= 0 && g_current >= 0 &&
            g_current < PlayingCount())
               ? g_playlists[g_playingPl].tracks[g_current].durationSec : 0;
}
static void SeekFraction(double frac, bool save = true) {
    if (!g_musicLoaded || LengthSec() <= 0) return;
    double target = std::clamp(frac, 0.0, 1.0) * LengthSec();
    if (g_music.stream.buffer) {
        SeekMusicStream(g_music, (float)target);
        g_cursorOverride = -1;
    } else {
        g_cursorOverride = target; // no audio device: hold position only
    }
    EndSeek(g_end, target);
    // While the seek bar is dragged this runs every frame; the caller
    // passes save=false then and saves once on release instead.
    if (save) SavePlaybackState();
}
// Capture the current song + position into the resume state and write
// the config. Called periodically while playing and on pause, seek,
// track change and normal close.
static void SavePlaybackState() {
    if (g_musicLoaded) {
        if (g_nowStandaloneActive) {
            g_resume.playlist.clear();
            g_resume.path = g_nowStandalone.path;
        } else if (g_playingPl >= 0 && g_playingPl < (int)g_playlists.size() &&
                   g_current >= 0 &&
                   g_current < (int)g_playlists[g_playingPl].tracks.size()) {
            g_resume.playlist = g_playlists[g_playingPl].name;
            g_resume.path = g_playlists[g_playingPl].tracks[g_current].path;
        } else {
            SaveSettings();
            return;
        }
        g_resume.position = std::max(0.0, CursorSec());
        g_resume.paused = g_paused || !g_playing;
    }
    SaveSettings();
}
static void SetVolume(float v) {
    g_volume = std::clamp(v, 0.0f, 1.0f);
    if (g_musicLoaded) SetMusicVolume(g_music, g_volume);
}
static void SwitchPlaylist(int idx) {
    if (idx < 0 || idx >= (int)g_playlists.size()) return;
    g_active = idx;
    g_scroll = 0;
    g_selected = -1;
    g_query.clear();
    g_searchFocus = false;
    RebuildView();
    SaveSettings();
}

// ---------------------------------------------------------------------------
// Resume: reopen with the last song prepared paused at its last position.
// ---------------------------------------------------------------------------
// A saved position with under 2s left restarts the song instead, so
// pressing Play does not instantly auto-next past it.
static double ResumeStartPosition(double position, double length) {
    if (position <= 0 || !std::isfinite(position)) return 0;
    if (length > 0 && length - position < 2.0) return 0;
    return position;
}
struct ResumeTarget { int plIdx = -1; int idx = -1; bool standalone = false; };
// Where the saved song lives now: its context playlist first, then
// All songs, then any other playlist, else standalone (file exists but
// no playlist holds it). Missing file: no target, resume is skipped.
static ResumeTarget FindResumeTarget(const std::string& playlistName,
                                     const std::string& path) {
    ResumeTarget target;
    if (path.empty()) return target;
    std::error_code ec;
    if (!fs::is_regular_file(fs::u8path(path), ec)) return target;
    std::vector<int> order;
    int ctx = playlistName.empty() ? -1 : FindPlaylist(playlistName);
    if (ctx >= 0) order.push_back(ctx);
    if (ctx != 0 && !g_playlists.empty()) order.push_back(0);
    for (int i = 1; i < (int)g_playlists.size(); i++)
        if (i != ctx) order.push_back(i);
    for (int plIdx : order) {
        if (plIdx < 0 || plIdx >= (int)g_playlists.size()) continue;
        auto& tracks = g_playlists[plIdx].tracks;
        for (int i = 0; i < (int)tracks.size(); i++)
            if (tracks[i].path == path) {
                target.plIdx = plIdx;
                target.idx = i;
                return target;
            }
    }
    target.standalone = true;
    return target;
}
// Load a song's stream and park it paused at the saved position.
// Play-then-seek-then-pause: raylib's cursor reflects the seek while
// paused, and the buffers refill from there on resume.
static bool LoadStreamPaused(Track& track, double position) {
    if (g_musicLoaded) { StopMusicStream(g_music); UnloadMusicStream(g_music); g_musicLoaded = false; }
    g_cursorOverride = -1;
    g_music = LoadMusicStream(track.path.c_str());
    if (g_music.ctxData == nullptr) {
        g_playing = false;
        g_paused = false;
        EndDisarm();
        return false;
    }
    g_musicLoaded = true;
    AttachEq();
    g_music.looping = false;
    float len = GetMusicTimeLength(g_music);
    if (len > 0) track.durationSec = len;
    double start = ResumeStartPosition(position, LengthSec() > 0 ? LengthSec()
                                                                 : track.durationSec);
    SetMusicVolume(g_music, g_volume);
    if (g_music.stream.buffer) {
        g_cursorOverride = -1;
        PlayMusicStream(g_music);
        if (start > 0) SeekMusicStream(g_music, (float)start);
        PauseMusicStream(g_music);
    } else {
        // No audio device: SeekMusicStream would dereference the null
        // buffer. Hold the position for the UI instead.
        g_cursorOverride = start;
    }
    g_playing = true;   // a song is loaded; Play resumes it
    g_paused = true;    // ...but nothing autoplays on launch
    EndArm(start, false);
    LoadCoverFor(track);
    if (IsWindowReady())
        SetWindowTitle(TextFormat("%s - %s - %s", track.title.c_str(),
                                  track.artist.c_str(), APP_NAME));
    return true;
}
static bool RestoreLastTrack() {
    ResumeTarget target = FindResumeTarget(g_resume.playlist, g_resume.path);
    if (target.plIdx < 0 && !target.standalone) return false;
    if (target.standalone) {
        Track track = MakeTrack(g_resume.path);
        if (track.missing) return false;
        g_nowStandalone = track;
        g_nowStandaloneActive = true;
        g_playingPl = -1;
        g_current = -1;
        g_lastWasQueue = false;
        if (!LoadStreamPaused(g_nowStandalone, g_resume.position)) {
            g_nowStandaloneActive = false;
            return false;
        }
        return true;
    }
    Track& track = g_playlists[target.plIdx].tracks[target.idx];
    if (track.missing) track = MakeTrack(track.path); // file came back
    if (track.missing) return false;
    g_nowStandaloneActive = false;
    g_playingPl = target.plIdx;
    g_current = target.idx;
    g_lastWasQueue = false;
    if (!LoadStreamPaused(track, g_resume.position)) {
        g_playingPl = -1;
        g_current = -1;
        return false;
    }
    // Show the song: switch to its playlist, select it, scroll to it.
    if (g_active != target.plIdx) SwitchPlaylist(target.plIdx);
    g_selected = target.idx;
    RebuildView();
    for (int vi = 0; vi < (int)g_view.size(); vi++)
        if (g_view[vi] == target.idx) {
            int rowsVisible = std::max(1, (int)((GetScreenHeight() - S(156)) / S(52)));
            if (vi >= rowsVisible) g_scroll = vi - rowsVisible / 2;
            break;
        }
    g_scroll = std::clamp(g_scroll, 0, std::max(0, (int)g_view.size() - 1));
    return true;
}
static void HandleDroppedPaths(const std::vector<std::string>& paths, bool autoplay) {
    std::vector<std::string> mp3s;
    std::string folder;
    bool droppedFolder = false;
    for (auto& p : paths) {
        std::error_code ec;
        fs::path fp = fs::u8path(p);
        if (fs::is_directory(fp, ec)) {
            folder = p;
            droppedFolder = true;
            ScanFolderRec(fp, mp3s, 0);
        } else if (fs::is_regular_file(fp, ec) && EndsWithMp3(p)) {
            mp3s.push_back(p);
            if (folder.empty()) folder = fp.parent_path().u8string();
        }
    }
    if (mp3s.empty()) return;
    if (!droppedFolder && (g_playlists[g_active].kind == PL_USER ||
                           g_playlists[g_active].kind == PL_FAVORITES)) {
        // Files dropped onto a user playlist or Favorites join it.
        int firstAdded = -1;
        for (auto& p : mp3s) {
            if (AddTrackToPlaylist(g_active, MakeTrack(p)) && firstAdded < 0)
                firstAdded = (int)g_tracks.size() - 1;
        }
        RebuildView();
        if (autoplay && firstAdded >= 0) PlayIndex(firstAdded);
        return;
    }
    // Folder (or files while on All songs): becomes the All songs list.
    if (!folder.empty()) g_folder = folder;
    SetSemuaTracks(mp3s);
    SwitchPlaylist(0);
    SaveSettings();
    if (autoplay) {
        for (int i = 0; i < (int)g_tracks.size(); i++)
            if (!g_tracks[i].missing) { PlayIndex(i); break; }
    }
}
static void OpenFolderDialog() {
    const char* picked = tinyfd_selectFolderDialog("Choose a folder with MP3 files",
                                                   g_folder.empty() ? nullptr : g_folder.c_str());
    if (picked && LoadFolder(picked)) {
        SwitchPlaylist(0);
        for (int i = 0; i < (int)g_tracks.size(); i++)
            if (!g_tracks[i].missing) { PlayIndex(i); break; }
    }
}

// ---------------------------------------------------------------------------
// Layout (logical units, scaled by DPI)
// ---------------------------------------------------------------------------
struct Layout {
    float W = 0, H = 0;
    bool mini = false;
    Rectangle cover{}, title{}, artist{}, seek{}, timeCur{}, timeTot{};
    Rectangle btnShuffle{}, btnPrev{}, btnPlay{}, btnNext{}, btnRepeat{};
    Rectangle volIcon{}, volBar{}, eqBtn{}, openBtn{};
    Rectangle tabs{}, newBtn{}, search{}, sortBtn{}, queueBtn{}, list{}, count{};
};
static Layout ComputeLayout() {
    Layout L;
    L.W = (float)GetScreenWidth();
    L.H = (float)GetScreenHeight();
    L.mini = (L.W / g_scale) < 640;
    float pad = S(20);
    float leftW = L.mini ? (L.W - pad * 2) : S(300);
    float coverSize = std::max(S(120), std::min(leftW, L.H - S(320)));
    float cx = pad + (leftW - coverSize) / 2;
    L.cover = { cx, S(26), coverSize, coverSize };
    float y = L.cover.y + L.cover.height + S(22);
    L.title = { pad, y, leftW, S(30) }; y += S(36);
    L.artist = { pad, y, leftW, S(22) }; y += S(40);
    L.seek = { pad, y, leftW, S(18) }; y += S(24);
    L.timeCur = { pad, y, S(60), S(18) };
    L.timeTot = { pad + leftW - S(60), y, S(60), S(18) };
    y += S(32);
    float playD = S(56), btnD = S(40), gap = S(14);
    float rowW = btnD * 4 + playD + gap * 4;
    float x = pad + (leftW - rowW) / 2;
    float cy = y + playD / 2;
    auto btn = [&](float d) {
        Rectangle r{ x, cy - d / 2, d, d };
        x += d + gap;
        return r;
    };
    L.btnShuffle = btn(btnD);
    L.btnPrev = btn(btnD);
    L.btnPlay = btn(playD);
    L.btnNext = btn(btnD);
    L.btnRepeat = btn(btnD);
    y += playD + S(22);
    L.volIcon = { pad, y, S(22), S(22) };
    L.volBar = { pad + S(30), y, leftW - S(186), S(22) };
    L.eqBtn = { pad + leftW - S(148), y - S(4), S(44), S(30) };
    L.openBtn = { pad + leftW - S(96), y - S(4), S(96), S(30) };
    if (!L.mini) {
        float rx = pad + leftW + S(24);
        float rw = L.W - rx - pad;
        L.newBtn = { rx + rw - S(82), S(18), S(82), S(36) };
        L.tabs = { rx, S(18), rw - S(92), S(36) };
        L.search = { rx, S(64), rw - S(224), S(40) };
        L.queueBtn = { rx + rw - S(214), S(64), S(112), S(40) };
        L.sortBtn = { rx + rw - S(92), S(64), S(92), S(40) };
        L.count = { rx, L.H - S(32), rw, S(20) };
        L.list = { rx, S(116), rw, L.H - S(156) };
    }
    return L;
}

// ---------------------------------------------------------------------------
// Drawing helpers - flat, hand-drawn vector icons, no emoji
// ---------------------------------------------------------------------------
static float CenterX(Rectangle r) { return r.x + r.width / 2; }
static float CenterY(Rectangle r) { return r.y + r.height / 2; }
static std::string Ellipsize(Font font, const std::string& s, float size, float maxW) {
    if (MeasureTextEx(font, s.c_str(), size, 0).x <= maxW) return s;
    std::string t = s;
    while (!t.empty()) {
        // Trim one UTF-8 codepoint.
        size_t n = t.size() - 1;
        while (n > 0 && ((unsigned char)t[n] & 0xC0) == 0x80) n--;
        t = t.substr(0, n);
        if (MeasureTextEx(font, (t + "...").c_str(), size, 0).x <= maxW)
            return t + "...";
    }
    return "...";
}
static void DrawTextFit(Font font, const std::string& s, Rectangle r, float size,
                        Color color, int align) { // 0 left, 1 centre, 2 right
    std::string t = Ellipsize(font, s, size, r.width);
    Vector2 m = MeasureTextEx(font, t.c_str(), size, 0);
    float x = (align == 1) ? r.x + (r.width - m.x) / 2
            : (align == 2) ? r.x + r.width - m.x : r.x;
    float y = r.y + (r.height - m.y) / 2;
    DrawTextEx(font, t.c_str(), { x, y }, size, 0, color);
}
static void IconPlay(Rectangle r, Color c) {
    float cx = CenterX(r), cy = CenterY(r), s = S(11);
    DrawTriangle({ cx - s + S(3), cy - s }, { cx - s + S(3), cy + s },
                 { cx + s + S(2), cy }, c);
}
static void IconPause(Rectangle r, Color c) {
    float cx = CenterX(r), cy = CenterY(r);
    DrawRectangleRec({ cx - S(9), cy - S(11), S(6), S(22) }, c);
    DrawRectangleRec({ cx + S(3), cy - S(11), S(6), S(22) }, c);
}
static void IconNext(Rectangle r, Color c, bool flip) {
    float cx = CenterX(r), cy = CenterY(r), s = S(9);
    float dir = flip ? -1 : 1;
    if (flip)
        DrawTriangle({ cx + s, cy - s }, { cx - (s - S(2)), cy }, { cx + s, cy + s }, c);
    else
        DrawTriangle({ cx - s, cy - s }, { cx - s, cy + s }, { cx + (s - S(2)), cy }, c);
    DrawRectangleRec({ cx + dir * (s - S(1)) - (flip ? S(4) : 0), cy - s, S(4), s * 2 }, c);
}
static void ArrowHead(float x, float y, float dirX, float dirY, Color c) {
    float s = S(5);
    DrawTriangle({ x + dirX * s, y + dirY * s },
                 { x - dirY * s, y - dirX * s },
                 { x + dirY * s, y + dirX * s }, c);
}
static void IconShuffle(Rectangle r, Color c) {
    float cx = CenterX(r), cy = CenterY(r), w = S(11), h = S(7), lw = std::max(2.0f, S(2));
    DrawLineEx({ cx - w, cy - h }, { cx - S(3), cy - h }, lw, c);
    DrawLineEx({ cx - S(3), cy - h }, { cx + S(4), cy + h }, lw, c);
    DrawLineEx({ cx + S(4), cy + h }, { cx + w - S(3), cy + h }, lw, c);
    ArrowHead(cx + w - S(2), cy + h, 1, 0, c);
    DrawLineEx({ cx - w, cy + h }, { cx - S(3), cy + h }, lw, c);
    DrawLineEx({ cx - S(3), cy + h }, { cx + S(4), cy - h }, lw, c);
    DrawLineEx({ cx + S(4), cy - h }, { cx + w - S(3), cy - h }, lw, c);
    ArrowHead(cx + w - S(2), cy - h, 1, 0, c);
}
static void IconRepeat(Rectangle r, Color c) {
    float cx = CenterX(r), cy = CenterY(r), w = S(11), h = S(8), lw = std::max(2.0f, S(2));
    DrawLineEx({ cx - w + S(4), cy - h }, { cx + w - S(4), cy - h }, lw, c);
    DrawLineEx({ cx + w - S(4), cy - h }, { cx + w - S(4), cy + S(1) }, lw, c);
    ArrowHead(cx + w - S(4), cy + S(3), 0, 1, c);
    DrawLineEx({ cx + w - S(4), cy + h }, { cx - w + S(4), cy + h }, lw, c);
    DrawLineEx({ cx - w + S(4), cy + h }, { cx - w + S(4), cy - S(1) }, lw, c);
    ArrowHead(cx - w + S(4), cy - S(3), 0, -1, c);
}
static void IconVolume(Rectangle r, Color c) {
    float cx = CenterX(r), cy = CenterY(r);
    // Speaker body as two quads (raylib triangles need CCW winding).
    DrawRectangleRec({ cx - S(9), cy - S(3), S(5), S(6) }, c);
    DrawTriangle({ cx - S(4), cy - S(3) }, { cx - S(4), cy + S(3) },
                 { cx + S(3), cy + S(9) }, c);
    DrawTriangle({ cx - S(4), cy - S(3) }, { cx + S(3), cy + S(9) },
                 { cx + S(3), cy - S(9) }, c);
    if (g_volume > 0.01f)
        DrawRing({ cx + S(2), cy }, S(6), S(8), -50, 50, 16, c);
}
static void DrawCover(Rectangle r) {
    if (g_coverLoaded) {
        float side = (float)std::min(g_cover.width, g_cover.height);
        Rectangle src{ (g_cover.width - side) / 2, (g_cover.height - side) / 2, side, side };
        DrawTexturePro(g_cover, src, r, { 0, 0 }, 0, WHITE);
        // Thin bone border just outside the art so dark covers (e.g.
        // the Black Album) do not melt into the black background.
        float bw = std::max(1.0f, S(1.5f));
        DrawRectangleLinesEx({ r.x - bw, r.y - bw, r.width + bw * 2, r.height + bw * 2 },
                             bw, COL_BONE);
        return;
    }
    // Placeholder: bone block, black disc, bone equaliser bars.
    DrawRectangleRounded(r, 0.06f, 8, COL_BONE);
    {
        float bw = std::max(1.0f, S(1.5f));
        DrawRectangleRoundedLinesEx(
            { r.x - bw, r.y - bw, r.width + bw * 2, r.height + bw * 2 },
            0.06f, 8, bw, COL_BONE);
    }
    float cx = CenterX(r), cy = CenterY(r);
    float discR = r.width * 0.19f;
    DrawCircle((int)cx, (int)cy, discR, COL_BG);
    static const float heights[5] = { 0.42f, 0.72f, 1.0f, 0.62f, 0.33f };
    float barW = discR * 0.20f, gap = discR * 0.15f;
    float x = cx - (barW * 5 + gap * 4) / 2;
    for (float h : heights) {
        float bh = discR * 1.35f * h;
        DrawRectangleRounded({ x, cy - bh / 2, barW, bh }, 0.5f, 6, COL_BONE);
        x += barW + gap;
    }
}

static float MenuHeight() {
    float h = S(12);
    for (auto& it : g_menuItems) h += it.separator ? S(12) : S(36);
    return h;
}
// Equalizer popup geometry, shared by drawing and input.
static Rectangle EqPanelRect(const Layout& L) {
    float pw = std::min(S(380), L.W - S(32));
    float ph = S(356);
    return { (L.W - pw) / 2, (L.H - ph) / 2, pw, ph };
}
static Rectangle EqPresetRect(Rectangle panel, int preset) {
    float bw = (panel.width - S(32) - S(8) * 4) / 5;
    return { panel.x + S(16) + preset * (bw + S(8)), panel.y + S(52), bw, S(32) };
}
static Rectangle EqSliderRect(Rectangle panel, int band) {
    float colW = (panel.width - S(32)) / 5;
    return { panel.x + S(16) + band * colW, panel.y + S(118),
             colW, S(150) };
}
static Rectangle EqResetRect(Rectangle panel) {
    return { panel.x + panel.width - S(116), panel.y + panel.height - S(48),
             S(100), S(34) };
}
// Vector heart (never emoji): one smooth parametric heart outline,
// filled bone = favorite, outline only = not. (The v1.1.4 version
// drew two circle outlines plus lines, which read as overlapping
// circles instead of a heart.)
static void DrawHeart(float cx, float cy, float size, bool filled, Color col) {
    const int N = 48;
    Vector2 pts[N + 1];
    for (int i = 0; i <= N; i++) {
        double t = 2.0 * 3.14159265358979323846 * i / N;
        // Classic heart curve: x in [-16,16], y in about [-17,12].
        double hx = 16.0 * std::pow(std::sin(t), 3);
        double hy = 13.0 * std::cos(t) - 5.0 * std::cos(2 * t)
                  - 2.0 * std::cos(3 * t) - std::cos(4 * t);
        pts[i] = { cx + (float)(hx / 34.0) * size,
                   cy - (float)((hy + 2.5) / 34.0) * size };
    }
    if (filled) {
        Vector2 fan[N + 2];
        fan[0] = { cx, cy };
        // Reversed winding: the parametric order is clockwise in
        // screen space and raylib culls back faces.
        for (int i = 0; i <= N; i++) fan[i + 1] = pts[N - i];
        DrawTriangleFan(fan, N + 2, col);
    } else {
        DrawSplineLinear(pts, N + 1, std::max(1.4f, S(1.4f)), col);
    }
}
// Fixed right-hand columns of a track row, shared by drawing and
// input so they can never drift apart: [heart 30][gap 18][+ 30]
// [gap 18][duration 48][pad 12], all scaled. The title ends before
// the heart column.
struct RowColumns { Rectangle heart, plus, duration; float titleWidth; };
static RowColumns TrackRowColumns(Rectangle r) {
    float cy = CenterY(r);
    RowColumns c;
    c.duration = { r.x + r.width - S(60), r.y, S(48), r.height };
    c.plus = { r.x + r.width - S(108), cy - S(15), S(30), S(30) };
    c.heart = { r.x + r.width - S(156), cy - S(15), S(30), S(30) };
    c.titleWidth = r.width - S(66) - S(168);
    return c;
}
static void DrawFrame() {
    Layout L = ComputeLayout();
    ClearBackground(COL_BG);

    DrawCover(L.cover);
    std::string title = APP_NAME, artist = "Drop MP3 files or a folder here to start";
    if (g_nowStandaloneActive) {
        title = g_nowStandalone.title;
        artist = g_nowStandalone.artist;
    } else if (g_playingPl >= 0 && g_current >= 0 && g_current < PlayingCount()) {
        title = g_playlists[g_playingPl].tracks[g_current].title;
        artist = g_playlists[g_playingPl].tracks[g_current].artist;
    }
    DrawTextFit(g_fontBold, title, L.title, S(22), COL_BONE, 1);
    DrawTextFit(g_fontReg, artist, L.artist, S(15), COL_MUTED, 1);

    // Seek: charcoal track, bone progress.
    double len = LengthSec(), cur = CursorSec();
    double frac = len > 0 ? std::clamp(cur / len, 0.0, 1.0) : 0;
    float seekY = CenterY(L.seek);
    DrawRectangleRounded({ L.seek.x, seekY - S(3), L.seek.width, S(6) }, 0.5f, 6, COL_PANEL2);
    if (frac > 0)
        DrawRectangleRounded({ L.seek.x, seekY - S(3), (float)(L.seek.width * frac), S(6) },
                             0.5f, 6, COL_BONE);
    DrawCircle((int)std::clamp(L.seek.x + L.seek.width * (float)frac,
                               L.seek.x + S(7), L.seek.x + L.seek.width - S(7)),
               (int)seekY, S(7), COL_BONE);
    DrawTextFit(g_fontReg, FmtTime(cur), L.timeCur, S(13), COL_MUTED, 0);
    DrawTextFit(g_fontReg, FmtTime(len), L.timeTot, S(13), COL_MUTED, 2);

    IconShuffle(L.btnShuffle, g_shuffle ? COL_BONE : COL_FAINT);
    if (g_shuffle)
        DrawCircle((int)CenterX(L.btnShuffle), (int)(L.btnShuffle.y + L.btnShuffle.height - S(2)),
                   S(2.5f), COL_BONE);
    IconNext(L.btnPrev, COL_BONE, true);
    DrawCircle((int)CenterX(L.btnPlay), (int)CenterY(L.btnPlay), L.btnPlay.width / 2, COL_BONE);
    if (g_playing && !g_paused) IconPause(L.btnPlay, COL_BG);
    else IconPlay(L.btnPlay, COL_BG);
    IconNext(L.btnNext, COL_BONE, false);
    IconRepeat(L.btnRepeat, g_repeat != REPEAT_OFF ? COL_BONE : COL_FAINT);
    if (g_repeat != REPEAT_OFF) {
        DrawCircle((int)CenterX(L.btnRepeat), (int)(L.btnRepeat.y + L.btnRepeat.height - S(2)),
                   S(2.5f), COL_BONE);
        if (g_repeat == REPEAT_ONE)
            DrawTextFit(g_fontBold, "1",
                        { L.btnRepeat.x + L.btnRepeat.width - S(12), L.btnRepeat.y - S(6), S(16), S(16) },
                        S(13), COL_BONE, 1);
    }

    IconVolume(L.volIcon, COL_MUTED);
    float volY = CenterY(L.volBar);
    DrawRectangleRounded({ L.volBar.x, volY - S(3), L.volBar.width, S(6) }, 0.5f, 6, COL_PANEL2);
    if (g_volume > 0)
        DrawRectangleRounded({ L.volBar.x, volY - S(3), L.volBar.width * g_volume, S(6) },
                             0.5f, 6, COL_BONE);
    DrawCircle((int)(L.volBar.x + L.volBar.width * g_volume), (int)volY, S(6), COL_BONE);
    DrawRectangleRounded(L.eqBtn, 0.35f, 8, g_eqOpen ? COL_BONE : COL_PANEL2);
    DrawTextFit(g_fontBold, "EQ", L.eqBtn, S(13),
                g_eqOpen ? COL_BG : (EqIsFlat() ? COL_MUTED : COL_BONE), 1);
    DrawRectangleRounded(L.openBtn, 0.35f, 8, COL_PANEL2);
    DrawTextFit(g_fontReg, "Open folder", L.openBtn, S(13), COL_BONE, 1);

    if (!L.mini) {
        // Playlist tabs (chips), horizontally scrollable; + New pinned right.
        BeginScissorMode((int)L.tabs.x, (int)L.tabs.y, (int)L.tabs.width, (int)L.tabs.height);
        {
            float tx = L.tabs.x - g_tabScroll;
            for (int i = 0; i < (int)g_playlists.size(); i++) {
                float tw = MeasureTextEx(g_fontReg, g_playlists[i].name.c_str(), S(14), 0).x + S(28);
                Rectangle chip{ tx, L.tabs.y, tw, L.tabs.height };
                bool act = (i == g_active);
                DrawRectangleRounded(chip, 0.5f, 8, act ? COL_BONE : COL_PANEL);
                DrawTextFit(g_fontReg, g_playlists[i].name, chip, S(14),
                            act ? COL_BG : COL_BONE, 1);
                tx += tw + S(8);
            }
        }
        EndScissorMode();
        DrawRectangleRounded(L.newBtn, 0.5f, 8, COL_BONE);
        DrawTextFit(g_fontBold, "+ New", L.newBtn, S(14), COL_BG, 1);

        DrawRectangleRounded(L.search, 0.3f, 8, COL_PANEL);
        DrawRectangleRoundedLinesEx(L.search, 0.3f, 8,
                                    std::max(1.0f, S(g_searchFocus ? 2 : 1)), COL_FAINT);
        Rectangle searchText{ L.search.x + S(14), L.search.y, L.search.width - S(28), L.search.height };
        {
            InputDisplay disp = InputDisplayState(g_query, g_searchFocus && CaretBlinkOn());
            if (disp.placeholder)
                DrawTextFit(g_fontReg, "Search songs...", searchText, S(15), COL_MUTED, 0);
            else
                DrawTextFit(g_fontReg, g_query, searchText, S(15), COL_BONE, 0);
            if (g_searchFocus && disp.caret) {
                float tw = g_query.empty() ? 0
                    : MeasureTextEx(g_fontReg, Ellipsize(g_fontReg, g_query, S(15),
                                                         searchText.width).c_str(),
                                    S(15), 0).x;
                float cx = std::min(searchText.x + tw + S(2),
                                    searchText.x + searchText.width - S(2));
                DrawRectangleRec({ cx, CenterY(searchText) - S(9), S(2), S(18) }, COL_BONE);
            }
        }

        DrawRectangleRounded(L.queueBtn, 0.3f, 8,
                             g_queue.empty() ? COL_PANEL : COL_PANEL2);
        DrawTextFit(g_fontReg,
                    g_queue.empty() ? "Queue"
                                    : "Queue (" + std::to_string(g_queue.size()) + ")",
                    L.queueBtn, S(14), g_queue.empty() ? COL_MUTED : COL_BONE, 1);
        DrawRectangleRounded(L.sortBtn, 0.3f, 8, COL_PANEL2);
        {
            Rectangle sortText = L.sortBtn;
            sortText.width -= S(16);
            DrawTextFit(g_fontReg, "Sort", sortText, S(14), COL_BONE, 1);
            float ax = L.sortBtn.x + L.sortBtn.width - S(16);
            float ay = CenterY(L.sortBtn);
            DrawTriangle({ ax - S(5), ay - S(3) }, { ax + S(5), ay - S(3) },
                         { ax, ay + S(4) }, COL_MUTED);
        }

        Rectangle panel{ L.list.x - S(8), L.list.y - S(8),
                         L.list.width + S(16), L.list.height + S(16) };
        DrawRectangleRounded(panel, 0.04f, 8, COL_PANEL);
        float rowH = S(52);
        int rowsVisible = std::max(1, (int)(L.list.height / rowH));
        if (g_view.empty()) {
            Rectangle empty = L.list;
            empty.y += S(40); empty.height = S(26);
            int kind = g_playlists[g_active].kind;
            std::string head, sub;
            if (!g_tracks.empty()) { head = "No matches"; sub = "Try a different search"; }
            else if (kind == PL_FAVORITES) {
                head = "No favorites yet";
                sub = "Tap the heart on a song to add it here";
            } else if (kind == PL_RECENT) {
                head = "Nothing played yet";
                sub = "Songs you play will show up here";
            } else {
                head = "No songs yet";
                sub = "Drop MP3 files or a folder here, or use Open folder";
            }
            DrawTextFit(g_fontReg, head, empty, S(16), COL_MUTED, 1);
            empty.y += S(30);
            DrawTextFit(g_fontReg, sub, empty, S(13), COL_FAINT, 1);
        }
        BeginScissorMode((int)L.list.x, (int)L.list.y, (int)L.list.width, (int)L.list.height);
        for (int row = 0; row < rowsVisible; row++) {
            int vi = g_scroll + row;
            if (vi >= (int)g_view.size()) break;
            int ti = g_view[vi];
            const Track& t = g_tracks[ti];
            Rectangle r{ L.list.x, L.list.y + row * rowH, L.list.width, rowH };
            bool active = (g_playingPl == g_active && ti == g_current);
            bool dragging = (ti == g_dragRow);
            if (dragging) r.y = g_dragRowY - rowH / 2;
            if (active || dragging) {
                DrawRectangleRounded(r, 0.18f, 8, COL_PANEL2);
                if (active) DrawRectangleRec({ r.x, r.y + S(8), S(4), rowH - S(16) }, COL_BONE);
            }
            Color titleCol = t.missing ? COL_FAINT : COL_BONE;
            Color subCol = t.missing ? COL_FAINT : COL_MUTED;
            // Drag grip: six dots.
            for (int gy = 0; gy < 3; gy++)
                for (int gx = 0; gx < 2; gx++)
                    DrawCircle((int)(r.x + S(13) + gx * S(6)),
                               (int)(CenterY(r) - S(8) + gy * S(8)), S(1.8f), COL_FAINT);
            if (active) {
                float bx = r.x + S(30), by = CenterY(r);
                DrawRectangleRec({ bx, by - S(5), S(4), S(10) }, COL_BONE);
                DrawRectangleRec({ bx + S(7), by - S(9), S(4), S(18) }, COL_BONE);
                DrawRectangleRec({ bx + S(14), by - S(3), S(4), S(6) }, COL_BONE);
            } else {
                DrawTextFit(g_fontReg, std::to_string(vi + 1),
                            { r.x + S(28), r.y, S(34), r.height }, S(13), COL_FAINT, 0);
            }
            // Heart (favorite toggle), "+" menu button, and duration
            // in fixed, roomy columns (see TrackRowColumns).
            RowColumns cols = TrackRowColumns(r);
            bool fav = IsFavoritePath(t.path);
            DrawHeart(CenterX(cols.heart), CenterY(cols.heart), S(20), fav,
                      fav ? COL_BONE : COL_MUTED);
            DrawCircleLines((int)CenterX(cols.plus), (int)CenterY(cols.plus), S(11), COL_FAINT);
            DrawLineEx({ CenterX(cols.plus) - S(5), CenterY(cols.plus) },
                       { CenterX(cols.plus) + S(5), CenterY(cols.plus) }, std::max(1.5f, S(1.5f)), COL_MUTED);
            DrawLineEx({ CenterX(cols.plus), CenterY(cols.plus) - S(5) },
                       { CenterX(cols.plus), CenterY(cols.plus) + S(5) }, std::max(1.5f, S(1.5f)), COL_MUTED);
            DrawTextFit(g_fontReg, t.missing ? "--:--" : FmtTime(t.durationSec),
                        cols.duration, S(13), subCol, 2);
            DrawTextFit(g_fontBold, t.title,
                        { r.x + S(66), r.y + S(5), cols.titleWidth, S(24) },
                        S(15), titleCol, 0);
            DrawTextFit(g_fontReg, t.missing ? "File not found" : t.artist,
                        { r.x + S(66), r.y + S(27), cols.titleWidth, S(20) },
                        S(13), subCol, 0);
        }
        // Insertion line while dragging a row.
        if (g_dragRow >= 0 && g_dropPos >= 0) {
            float ly = L.list.y + (g_dropPos - g_scroll) * rowH;
            if (ly >= L.list.y - S(2) && ly <= L.list.y + L.list.height + S(2))
                DrawRectangleRec({ L.list.x + S(6), ly - S(1.5f), L.list.width - S(12), S(3) },
                                 COL_BONE);
        }
        EndScissorMode();
        if ((int)g_view.size() > rowsVisible) {
            float trackH = L.list.height;
            float thumbH = std::max(S(28), trackH * rowsVisible / (float)g_view.size());
            int maxScroll = (int)g_view.size() - rowsVisible;
            float thumbY = L.list.y + (trackH - thumbH) * g_scroll / std::max(1, maxScroll);
            DrawRectangleRounded({ L.list.x + L.list.width + S(2), thumbY, S(4), thumbH },
                                 0.5f, 6, COL_PANEL2);
        }
        Rectangle countLeft{ L.count.x, L.count.y, L.count.width * 0.38f, L.count.height };
        Rectangle countHint{ L.count.x + L.count.width * 0.38f, L.count.y,
                             L.count.width * 0.62f, L.count.height };
        DrawTextFit(g_fontReg,
                    g_playlists[g_active].name + " \u00b7 " +
                        std::to_string(g_view.size()) + (g_view.size() == 1 ? " song" : " songs"),
                    countLeft, S(13), COL_FAINT, 0);
        DrawTextFit(g_fontReg,
                    g_playlists[g_active].kind == PL_RECENT
                        ? "Newest first \u00b7 right-click tab to clear"
                        : g_query.empty()
                            ? "Drag songs to reorder \u00b7 Alt+Up/Down"
                            : "Clear the search to reorder",
                    countHint, S(13), COL_FAINT, 2);
    }
    // Equalizer popup overlay.
    if (g_eqOpen) {
        DrawRectangleRec({ 0, 0, L.W, L.H }, { 0, 0, 0, 160 });
        Rectangle panel = EqPanelRect(L);
        DrawRectangleRounded(panel, 0.05f, 8, COL_PANEL2);
        DrawRectangleRoundedLinesEx(panel, 0.05f, 8, 1, COL_FAINT);
        std::string eqTitle = "Equalizer";
        if (g_eqPreset == EQ_PRESET_CUSTOM) eqTitle += " \u00b7 Custom";
        DrawTextFit(g_fontBold, eqTitle,
                    { panel.x + S(16), panel.y + S(12), panel.width - S(32), S(28) },
                    S(17), COL_BONE, 0);
        for (int p = 0; p < 5; p++) {
            Rectangle chip = EqPresetRect(panel, p);
            bool act = (g_eqPreset == p);
            DrawRectangleRounded(chip, 0.4f, 8, act ? COL_BONE : COL_PANEL);
            DrawTextFit(g_fontReg, EQ_PRESETS[p].name, chip, S(13),
                        act ? COL_BG : COL_BONE, 1);
        }
        for (int b = 0; b < 5; b++) {
            Rectangle col = EqSliderRect(panel, b);
            float cx = CenterX(col);
            float top = col.y, bottom = col.y + col.height;
            float gain = EqGainDb(b);
            float frac = (gain + 12.0f) / 24.0f; // -12..+12 dB
            float knobY = bottom - frac * col.height;
            // Gain label above, frequency below.
            char gainBuf[16];
            snprintf(gainBuf, sizeof(gainBuf), "%+.0f", gain);
            DrawTextFit(g_fontReg, gain == 0 ? "0" : gainBuf,
                        { col.x, panel.y + S(92), col.width, S(20) },
                        S(13), gain == 0 ? COL_MUTED : COL_BONE, 1);
            DrawTextFit(g_fontReg, EQ_FREQ_LABELS[b],
                        { col.x, bottom + S(6), col.width, S(20) },
                        S(13), COL_MUTED, 1);
            // Track with a centre (0 dB) tick, bone fill to the knob.
            DrawRectangleRounded({ cx - S(3), top, S(6), col.height }, 0.5f, 6, COL_PANEL);
            float midY = (top + bottom) / 2;
            DrawRectangleRec({ cx - S(9), midY - S(1), S(18), S(2) }, COL_FAINT);
            float fillTop = std::min(knobY, midY);
            float fillH = std::fabs(midY - knobY);
            if (fillH > 1)
                DrawRectangleRounded({ cx - S(3), fillTop, S(6), fillH }, 0.5f, 6, COL_BONE);
            DrawCircle((int)cx, (int)knobY, S(10), COL_BONE);
            DrawCircle((int)cx, (int)knobY, S(4), COL_BG);
        }
        DrawTextFit(g_fontReg, "Hz",
                    { panel.x + S(16), panel.y + panel.height - S(44), S(60), S(26) },
                    S(12), COL_FAINT, 0);
        Rectangle reset = EqResetRect(panel);
        DrawRectangleRounded(reset, 0.35f, 8, COL_PANEL);
        DrawTextFit(g_fontReg, "Reset", reset, S(13), COL_BONE, 1);
    }
    // Queue panel overlay (over the song list).
    if (g_queueOpen && !L.mini) {
        float pw = std::min(S(440), L.list.width + S(16));
        Rectangle panel{ L.list.x + L.list.width + S(8) - pw, L.list.y - S(8),
                         pw, L.count.y - L.list.y + S(2) };
        DrawRectangleRounded(panel, 0.05f, 8, COL_PANEL2);
        DrawRectangleRoundedLinesEx(panel, 0.05f, 8, 1, COL_FAINT);
        DrawTextFit(g_fontBold, "Play queue",
                    { panel.x + S(16), panel.y + S(10), S(180), S(26) },
                    S(16), COL_BONE, 0);
        Rectangle clearBtn{ panel.x + pw - S(150), panel.y + S(8), S(96), S(30) };
        Rectangle closeBtn{ panel.x + pw - S(44), panel.y + S(8), S(30), S(30) };
        if (!g_queue.empty()) {
            DrawRectangleRounded(clearBtn, 0.3f, 8, COL_PANEL);
            DrawTextFit(g_fontReg, "Clear", clearBtn, S(13), COL_BONE, 1);
        }
        DrawLineEx({ CenterX(closeBtn) - S(6), CenterY(closeBtn) - S(6) },
                   { CenterX(closeBtn) + S(6), CenterY(closeBtn) + S(6) },
                   std::max(1.5f, S(2)), COL_MUTED);
        DrawLineEx({ CenterX(closeBtn) + S(6), CenterY(closeBtn) - S(6) },
                   { CenterX(closeBtn) - S(6), CenterY(closeBtn) + S(6) },
                   std::max(1.5f, S(2)), COL_MUTED);
        Rectangle qlist{ panel.x + S(8), panel.y + S(48),
                         pw - S(16), panel.height - S(58) };
        if (g_queue.empty()) {
            DrawTextFit(g_fontReg, "Queue is empty",
                        { qlist.x, qlist.y + S(30), qlist.width, S(24) },
                        S(15), COL_MUTED, 1);
            DrawTextFit(g_fontReg,
                        "Right-click a song, then choose Play next",
                        { qlist.x, qlist.y + S(60), qlist.width, S(20) },
                        S(13), COL_FAINT, 1);
        }
        float qrowH = S(46);
        int qVisible = std::max(1, (int)(qlist.height / qrowH));
        g_queueScroll = std::clamp(g_queueScroll, 0,
                                   std::max(0, (int)g_queue.size() - qVisible));
        BeginScissorMode((int)qlist.x, (int)qlist.y,
                         (int)qlist.width, (int)qlist.height);
        for (int row = 0; row < qVisible; row++) {
            int qi = g_queueScroll + row;
            if (qi >= (int)g_queue.size()) break;
            const Track& t = g_queue[qi].track;
            Rectangle r{ qlist.x, qlist.y + row * qrowH, qlist.width, qrowH };
            if (qi == 0) DrawRectangleRounded(r, 0.18f, 8, COL_PANEL);
            Color titleCol = t.missing ? COL_FAINT : COL_BONE;
            DrawTextFit(g_fontReg, std::to_string(qi + 1),
                        { r.x + S(8), r.y, S(30), r.height }, S(13), COL_FAINT, 0);
            DrawTextFit(g_fontBold, t.title,
                        { r.x + S(40), r.y + S(4), r.width - S(170), S(22) },
                        S(14), titleCol, 0);
            DrawTextFit(g_fontReg,
                        t.missing ? "File not found" : t.artist,
                        { r.x + S(40), r.y + S(24), r.width - S(170), S(18) },
                        S(12), COL_MUTED, 0);
            DrawTextFit(g_fontReg, t.missing ? "--:--" : FmtTime(t.durationSec),
                        { r.x + r.width - S(128), r.y, S(42), r.height },
                        S(12), COL_MUTED, 2);
            // Up / down / remove buttons.
            float bx = r.x + r.width - S(80);
            for (int b = 0; b < 3; b++) {
                Rectangle btn{ bx + b * S(26), CenterY(r) - S(11), S(22), S(22) };
                Color c = COL_MUTED;
                if (b == 0) {
                    DrawTriangle({ CenterX(btn) - S(5), CenterY(btn) + S(3) },
                                 { CenterX(btn) + S(5), CenterY(btn) + S(3) },
                                 { CenterX(btn), CenterY(btn) - S(4) }, c);
                } else if (b == 1) {
                    DrawTriangle({ CenterX(btn) - S(5), CenterY(btn) - S(3) },
                                 { CenterX(btn), CenterY(btn) + S(4) },
                                 { CenterX(btn) + S(5), CenterY(btn) - S(3) }, c);
                } else {
                    DrawLineEx({ CenterX(btn) - S(5), CenterY(btn) - S(5) },
                               { CenterX(btn) + S(5), CenterY(btn) + S(5) },
                               std::max(1.5f, S(2)), c);
                    DrawLineEx({ CenterX(btn) + S(5), CenterY(btn) - S(5) },
                               { CenterX(btn) - S(5), CenterY(btn) + S(5) },
                               std::max(1.5f, S(2)), c);
                }
            }
        }
        EndScissorMode();
    }
    // Context menu overlay.
    if (g_menuOpen && !g_menuItems.empty()) {
        float mw = S(240), mh = MenuHeight();
        float mx = std::min(g_menuPos.x, L.W - mw - S(10));
        float my = std::min(g_menuPos.y, L.H - mh - S(10));
        DrawRectangleRounded({ mx, my, mw, mh }, 0.08f, 8, COL_PANEL2);
        DrawRectangleRoundedLinesEx({ mx, my, mw, mh }, 0.08f, 8, 1, COL_FAINT);
        Vector2 mouse = GetMousePosition();
        float iy = my + S(6);
        for (int i = 0; i < (int)g_menuItems.size(); i++) {
            float ih = g_menuItems[i].separator ? S(12) : S(36);
            Rectangle r{ mx + S(6), iy, mw - S(12), ih };
            if (g_menuItems[i].separator) {
                DrawRectangleRec({ r.x + S(6), CenterY(r), r.width - S(12), 1 },
                                 COL_FAINT);
            } else {
                // Disabled items (song already in that playlist):
                // dimmed, no hover highlight.
                if (!g_menuItems[i].disabled && CheckCollisionPointRec(mouse, r))
                    DrawRectangleRounded(r, 0.25f, 8, COL_PANEL);
                Rectangle tr = r; tr.x += S(12); tr.width -= S(24);
                DrawTextFit(g_fontReg, g_menuItems[i].label, tr, S(14),
                            g_menuItems[i].disabled ? COL_FAINT : COL_BONE, 0);
            }
            iy += ih;
        }
    }
    // Modal dialog overlay (create / rename / confirm delete).
    if (g_modal != MODAL_NONE) {
        DrawRectangleRec({ 0, 0, L.W, L.H }, Color{ 0, 0, 0, 170 });
        float dw = S(380), dh = S(190);
        Rectangle d{ (L.W - dw) / 2, (L.H - dh) / 2, dw, dh };
        DrawRectangleRounded(d, 0.07f, 8, COL_PANEL2);
        DrawRectangleRoundedLinesEx(d, 0.07f, 8, 1, COL_FAINT);
        std::string heading = g_modal == MODAL_CREATE ? "New playlist"
                            : g_modal == MODAL_RENAME ? "Rename playlist"
                                                      : "Delete playlist?";
        DrawTextFit(g_fontBold, heading,
                    { d.x + S(22), d.y + S(16), dw - S(44), S(28) }, S(18), COL_BONE, 0);
        if (g_modal == MODAL_CONFIRM_DELETE) {
            std::string q = "\"" + g_playlists[g_modalTarget].name +
                            "\" will be deleted. The song files are kept.";
            DrawTextFit(g_fontReg, q, { d.x + S(22), d.y + S(56), dw - S(44), S(44) },
                        S(14), COL_MUTED, 0);
        } else {
            Rectangle input{ d.x + S(22), d.y + S(58), dw - S(44), S(42) };
            DrawRectangleRounded(input, 0.25f, 8, COL_PANEL);
            DrawRectangleRoundedLinesEx(input, 0.25f, 8, 1, COL_BONE);
            Rectangle tr = input; tr.x += S(12); tr.width -= S(24);
            InputDisplay disp = InputDisplayState(g_modalText, CaretBlinkOn());
            if (disp.placeholder)
                DrawTextFit(g_fontReg, "Playlist name", tr, S(15), COL_FAINT, 0);
            else
                DrawTextFit(g_fontReg, g_modalText, tr, S(15), COL_BONE, 0);
            if (disp.caret) {
                float tw = g_modalText.empty() ? 0
                    : MeasureTextEx(g_fontReg, Ellipsize(g_fontReg, g_modalText, S(15),
                                                         tr.width).c_str(),
                                    S(15), 0).x;
                float cx = std::min(tr.x + tw + S(2), tr.x + tr.width - S(2));
                DrawRectangleRec({ cx, CenterY(tr) - S(9), S(2), S(18) }, COL_BONE);
            }
        }
        Rectangle cancel{ d.x + dw - S(196), d.y + dh - S(56), S(82), S(38) };
        Rectangle ok{ d.x + dw - S(104), d.y + dh - S(56), S(82), S(38) };
        DrawRectangleRounded(cancel, 0.3f, 8, COL_PANEL);
        DrawTextFit(g_fontReg, "Cancel", cancel, S(14), COL_BONE, 1);
        DrawRectangleRounded(ok, 0.3f, 8, COL_BONE);
        DrawTextFit(g_fontBold, g_modal == MODAL_CONFIRM_DELETE ? "Delete" : "Save",
                    ok, S(14), COL_BG, 1);
    }
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

static std::vector<Rectangle> TabRects(const Layout& L) {
    std::vector<Rectangle> out;
    float tx = L.tabs.x - g_tabScroll;
    for (auto& pl : g_playlists) {
        float tw = MeasureTextEx(g_fontReg, pl.name.c_str(), S(14), 0).x + S(28);
        out.push_back({ tx, L.tabs.y, tw, L.tabs.height });
        tx += tw + S(8);
    }
    return out;
}
static float TabsTotalWidth(const Layout& L) {
    float total = 0;
    for (auto& pl : g_playlists)
        total += MeasureTextEx(g_fontReg, pl.name.c_str(), S(14), 0).x + S(28) + S(8);
    return total > 0 ? total - S(8) : 0;
}
static void OpenTrackMenu(int trackIdx, Vector2 pos) {
    g_menuItems.clear();
    g_menuTrack = trackIdx;
    bool valid = trackIdx >= 0 && trackIdx < (int)g_tracks.size();
    if (valid && !g_tracks[trackIdx].missing)
        g_menuItems.push_back({ "Play next", MENU_QUEUE_ADD, g_active });
    if (valid)
        g_menuItems.push_back({
            IsFavoritePath(g_tracks[trackIdx].path)
                ? "Remove from Favorites" : "Add to Favorites",
            MENU_TOGGLE_FAVORITE, 0 });
    bool anyUser = false;
    for (int i = 0; i < (int)g_playlists.size(); i++) {
        if (g_playlists[i].kind != PL_USER) continue;
        anyUser = true;
        // Already in that playlist: shown dimmed and unclickable
        // instead of silently doing nothing (or vanishing).
        bool already = valid &&
            PlaylistContainsPath(i, g_tracks[trackIdx].path);
        g_menuItems.push_back({ "Add to \"" + g_playlists[i].name + "\"",
                                MENU_ADD_TO, i, false, already });
    }
    if (!anyUser)
        g_menuItems.push_back({ "New playlist from this song", MENU_ADD_TO, -1 });
    int activeKind = g_playlists[g_active].kind;
    if (activeKind == PL_FAVORITES || activeKind == PL_RECENT)
        g_menuItems.push_back({ "Remove from " + g_playlists[g_active].name,
                                MENU_REMOVE_TRACK, g_active });
    else if (activeKind == PL_USER)
        g_menuItems.push_back({ "Remove from this playlist", MENU_REMOVE_TRACK, g_active });
    g_menuPos = pos;
    g_menuOpen = true;
}
static void OpenTabMenu(int plIdx, Vector2 pos) {
    if (plIdx < 0 || plIdx >= (int)g_playlists.size()) return;
    if (g_playlists[plIdx].kind == PL_RECENT) {
        g_menuItems = { { "Clear recently played", MENU_CLEAR_RECENT, plIdx } };
    } else if (g_playlists[plIdx].kind == PL_USER) {
        g_menuItems = {
            { "Rename playlist", MENU_RENAME_PL, plIdx },
            { "Delete playlist", MENU_DELETE_PL, plIdx },
        };
    } else return;
    g_menuTrack = -1;
    g_menuPos = pos;
    g_menuOpen = true;
}
static void OpenSortMenu(const Layout& L) {
    // Sorts the whole active playlist (not just search results) and
    // saves the new order, exactly like dragging rows by hand.
    // Playback shuffle lives only on the shuffle icon in the control
    // row (bright bone + dot = on), never in this menu.
    if (g_playlists[g_active].kind == PL_RECENT) {
        g_menuItems = {
            { "Recently played keeps its order", MENU_NONE, 0, false, true },
        };
        g_menuTrack = -1;
        g_menuPos = { L.sortBtn.x + L.sortBtn.width - S(240),
                      L.sortBtn.y + L.sortBtn.height + S(6) };
        g_menuOpen = true;
        return;
    }
    g_menuItems = {
        { "Shuffle order", MENU_SORT, SORT_RANDOM },
        { "Title A-Z", MENU_SORT, SORT_TITLE_ASC },
        { "Title Z-A", MENU_SORT, SORT_TITLE_DESC },
        { "Artist A-Z", MENU_SORT, SORT_ARTIST_ASC },
        { "Artist Z-A", MENU_SORT, SORT_ARTIST_DESC },
        { "Duration: shortest first", MENU_SORT, SORT_DURATION_ASC },
        { "Duration: longest first", MENU_SORT, SORT_DURATION_DESC },
        { "File date: newest first", MENU_SORT, SORT_DATE_DESC },
        { "File date: oldest first", MENU_SORT, SORT_DATE_ASC },
        { "File size: smallest first", MENU_SORT, SORT_SIZE_ASC },
        { "File size: largest first", MENU_SORT, SORT_SIZE_DESC },
    };
    g_menuTrack = -1;
    g_menuPos = { L.sortBtn.x + L.sortBtn.width - S(240),
                  L.sortBtn.y + L.sortBtn.height + S(6) };
    g_menuOpen = true;
}
static void ModalConfirm() {
    if (g_modal == MODAL_CREATE) {
        int idx = CreatePlaylist(g_modalText);
        if (g_menuTrack >= 0 && g_menuTrack < (int)g_tracks.size())
            AddTrackToPlaylist(idx, g_tracks[g_menuTrack]);
        g_menuTrack = -1;
        SwitchPlaylist(idx);
    } else if (g_modal == MODAL_RENAME) {
        RenamePlaylist(g_modalTarget, g_modalText);
    } else if (g_modal == MODAL_CONFIRM_DELETE) {
        DeletePlaylist(g_modalTarget);
        RebuildView();
    }
    g_modal = MODAL_NONE;
    g_modalText.clear();
    g_modalTarget = -1;
}
static void HandleInput() {
    Layout L = ComputeLayout();
    Vector2 mouse = GetMousePosition();

    if (IsFileDropped()) {
        FilePathList dropped = LoadDroppedFiles();
        std::vector<std::string> paths;
        for (unsigned i = 0; i < dropped.count; i++) paths.push_back(dropped.paths[i]);
        UnloadDroppedFiles(dropped);
        HandleDroppedPaths(paths, true);
    }

    if (g_modal != MODAL_NONE) {
        if (g_modal != MODAL_CONFIRM_DELETE) {
            int ch;
            while ((ch = GetCharPressed()) != 0) AppendInputChar(g_modalText, ch);
            if (IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE))
                BackspaceUtf8(g_modalText);
        }
        if (IsKeyPressed(KEY_ENTER)) ModalConfirm();
        else if (IsKeyPressed(KEY_ESCAPE)) { g_modal = MODAL_NONE; g_modalText.clear(); }
        else if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            float dw = S(380), dh = S(190);
            Rectangle d{ (L.W - dw) / 2, (L.H - dh) / 2, dw, dh };
            Rectangle cancel{ d.x + dw - S(196), d.y + dh - S(56), S(82), S(38) };
            Rectangle ok{ d.x + dw - S(104), d.y + dh - S(56), S(82), S(38) };
            if (CheckCollisionPointRec(mouse, ok)) ModalConfirm();
            else if (CheckCollisionPointRec(mouse, cancel)) {
                g_modal = MODAL_NONE; g_modalText.clear();
            }
        }
        return;
    }
    if (g_menuOpen) {
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            float mw = S(240), mh = MenuHeight();
            float mx = std::min(g_menuPos.x, L.W - mw - S(10));
            float my = std::min(g_menuPos.y, L.H - mh - S(10));
            int hit = -1;
            float iy = my + S(6);
            for (int i = 0; i < (int)g_menuItems.size(); i++) {
                float ih = g_menuItems[i].separator ? S(12) : S(36);
                Rectangle r{ mx + S(6), iy, mw - S(12), ih };
                if (!g_menuItems[i].separator &&
                    CheckCollisionPointRec(mouse, r)) hit = i;
                iy += ih;
            }
            if (hit >= 0 && g_menuItems[hit].disabled) {
                return; // dimmed item: no action, menu stays open
            }
            if (hit >= 0) {
                MenuItem item = g_menuItems[hit];
                g_menuOpen = false;
                if (item.action == MENU_ADD_TO) {
                    if (item.arg < 0) {
                        g_modal = MODAL_CREATE;
                        g_modalText.clear();
                    } else if (g_menuTrack >= 0 && g_menuTrack < (int)g_tracks.size()) {
                        AddTrackToPlaylist(item.arg, g_tracks[g_menuTrack]);
                        g_menuTrack = -1;
                    }
                } else if (item.action == MENU_REMOVE_TRACK) {
                    RemoveTrackFromPlaylist(g_active, g_menuTrack);
                    g_menuTrack = -1;
                    RebuildView();
                } else if (item.action == MENU_RENAME_PL) {
                    g_modal = MODAL_RENAME;
                    g_modalTarget = item.arg;
                    g_modalText = g_playlists[item.arg].name;
                } else if (item.action == MENU_QUEUE_ADD) {
                    if (g_menuTrack >= 0 && g_menuTrack < (int)g_tracks.size())
                        QueueAdd(g_tracks[g_menuTrack], g_active);
                    g_menuTrack = -1;
                } else if (item.action == MENU_TOGGLE_FAVORITE) {
                    if (g_menuTrack >= 0 && g_menuTrack < (int)g_tracks.size())
                        ToggleFavorite(g_tracks[g_menuTrack]);
                    g_menuTrack = -1;
                } else if (item.action == MENU_CLEAR_RECENT) {
                    ClearRecent();
                } else if (item.action == MENU_SORT) {
                    SortTracks(g_active, (SortMode)item.arg);
                } else if (item.action == MENU_DELETE_PL) {
                    g_modal = MODAL_CONFIRM_DELETE;
                    g_modalTarget = item.arg;
                }
            } else {
                g_menuOpen = false;
            }
            return;
        }
        if (IsKeyPressed(KEY_ESCAPE)) g_menuOpen = false;
        return;
    }

    if (g_eqOpen) {
        if (IsKeyPressed(KEY_ESCAPE)) { g_eqOpen = false; g_eqDragBand = -1; return; }
        Rectangle panel = EqPanelRect(L);
        auto sliderFromMouse = [&](int band) {
            Rectangle col = EqSliderRect(panel, band);
            float frac = std::clamp((col.y + col.height - mouse.y) / col.height,
                                    0.0f, 1.0f);
            float gain = std::round((frac * 24.0f - 12.0f) * 2.0f) / 2.0f;
            if (EqGainDb(band) != gain) {
                EqSetGainDb(band, gain);
                g_eqPreset = EQ_PRESET_CUSTOM;
            }
        };
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            if (!CheckCollisionPointRec(mouse, panel)) {
                g_eqOpen = false;
                return;
            }
            for (int p = 0; p < 5; p++)
                if (CheckCollisionPointRec(mouse, EqPresetRect(panel, p))) {
                    EqApplyPreset(p);
                    SaveSettings();
                    return;
                }
            if (CheckCollisionPointRec(mouse, EqResetRect(panel))) {
                EqApplyPreset(0);
                SaveSettings();
                return;
            }
            for (int b = 0; b < 5; b++) {
                Rectangle col = EqSliderRect(panel, b);
                Rectangle hit{ col.x, col.y - S(14), col.width, col.height + S(28) };
                if (CheckCollisionPointRec(mouse, hit)) {
                    g_eqDragBand = b;
                    sliderFromMouse(b);
                    break;
                }
            }
            return;
        }
        if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) && g_eqDragBand >= 0) {
            sliderFromMouse(g_eqDragBand);
            return;
        }
        if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT) && g_eqDragBand >= 0) {
            g_eqDragBand = -1;
            SaveSettings();
            return;
        }
        return;
    }

    if (g_queueOpen && !L.mini) {
        if (IsKeyPressed(KEY_ESCAPE)) { g_queueOpen = false; return; }
        float wheelQ = GetMouseWheelMove();
        if (wheelQ != 0) g_queueScroll -= (int)(wheelQ * 3);
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            float pw = std::min(S(440), L.list.width + S(16));
            Rectangle panel{ L.list.x + L.list.width + S(8) - pw, L.list.y - S(8),
                         pw, L.count.y - L.list.y + S(2) };
            Rectangle clearBtn{ panel.x + pw - S(150), panel.y + S(8), S(96), S(30) };
            Rectangle closeBtn{ panel.x + pw - S(44), panel.y + S(8), S(30), S(30) };
            Rectangle qlist{ panel.x + S(8), panel.y + S(48),
                             pw - S(16), panel.height - S(58) };
            if (CheckCollisionPointRec(mouse, closeBtn) ||
                !CheckCollisionPointRec(mouse, panel)) {
                g_queueOpen = false;
            } else if (!g_queue.empty() &&
                       CheckCollisionPointRec(mouse, clearBtn)) {
                g_queue.clear();
                g_queueScroll = 0;
            } else if (CheckCollisionPointRec(mouse, qlist)) {
                float qrowH = S(46);
                int row = (int)((mouse.y - qlist.y) / qrowH);
                int qi = g_queueScroll + row;
                if (qi >= 0 && qi < (int)g_queue.size()) {
                    float bx = qlist.x + qlist.width - S(80);
                    float cy = qlist.y + row * qrowH + qrowH / 2;
                    for (int b = 0; b < 3; b++) {
                        Rectangle btn{ bx + b * S(26), cy - S(11), S(22), S(22) };
                        if (!CheckCollisionPointRec(mouse, btn)) continue;
                        if (b == 0) QueueMove(qi, qi - 1);
                        else if (b == 1) QueueMove(qi, qi + 1);
                        else QueueRemove(qi);
                    }
                }
            }
            return;
        }
        return;
    }
    if (IsMouseButtonPressed(MOUSE_BUTTON_RIGHT) && !L.mini) {
        auto tabs = TabRects(L);
        for (int i = 0; i < (int)tabs.size(); i++)
            if (CheckCollisionPointRec(mouse, L.tabs) &&
                CheckCollisionPointRec(mouse, tabs[i])) {
                OpenTabMenu(i, mouse);
                return;
            }
        if (CheckCollisionPointRec(mouse, L.list)) {
            int row = (int)((mouse.y - L.list.y) / S(52));
            int vi = g_scroll + row;
            if (vi >= 0 && vi < (int)g_view.size()) {
                g_selected = g_view[vi];
                OpenTrackMenu(g_view[vi], mouse);
                return;
            }
        }
    }

    if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        if (!L.mini && CheckCollisionPointRec(mouse, L.queueBtn)) {
            g_searchFocus = false;
            g_queueOpen = !g_queueOpen;
            g_queueScroll = 0;
        }
        else if (!L.mini && CheckCollisionPointRec(mouse, L.sortBtn)) {
            g_searchFocus = false;
            OpenSortMenu(L);
        }
        else if (!L.mini && CheckCollisionPointRec(mouse, L.newBtn)) {
            g_modal = MODAL_CREATE;
            g_modalText.clear();
            g_menuTrack = -1;
        }
        else if (!L.mini && CheckCollisionPointRec(mouse, L.tabs)) {
            auto tabs = TabRects(L);
            for (int i = 0; i < (int)tabs.size(); i++)
                if (CheckCollisionPointRec(mouse, tabs[i])) SwitchPlaylist(i);
        }
        else if (CheckCollisionPointRec(mouse, L.eqBtn)) {
            g_searchFocus = false;
            g_queueOpen = false;
            g_eqOpen = !g_eqOpen;
        }
        else if (CheckCollisionPointRec(mouse, L.btnPlay)) TogglePlay();
        else if (CheckCollisionPointRec(mouse, L.btnNext)) PlayNext(true);
        else if (CheckCollisionPointRec(mouse, L.btnPrev)) PlayPrev();
        else if (CheckCollisionPointRec(mouse, L.btnShuffle)) { g_shuffle = !g_shuffle; SaveSettings(); }
        else if (CheckCollisionPointRec(mouse, L.btnRepeat)) {
            g_repeat = (RepeatMode)((g_repeat + 1) % 3); SaveSettings();
        }
        else if (CheckCollisionPointRec(mouse, L.openBtn)) OpenFolderDialog();
        else if (CheckCollisionPointRec(mouse, L.seek)) {
            g_drag = DRAG_SEEK;
            SeekFraction((mouse.x - L.seek.x) / L.seek.width, false);
        } else if (CheckCollisionPointRec(mouse, L.volBar) ||
                   CheckCollisionPointRec(mouse, L.volIcon)) {
            g_drag = DRAG_VOLUME;
            SetVolume((mouse.x - L.volBar.x) / L.volBar.width);
        } else if (!L.mini && CheckCollisionPointRec(mouse, L.search)) {
            g_searchFocus = true;
        } else if (!L.mini && CheckCollisionPointRec(mouse, L.list)) {
            g_searchFocus = false;
            int row = (int)((mouse.y - L.list.y) / S(52));
            int vi = g_scroll + row;
            if (vi >= 0 && vi < (int)g_view.size()) {
                int ti = g_view[vi];
                g_selected = ti;
                RowColumns cols = TrackRowColumns(
                    { L.list.x, L.list.y + row * S(52), L.list.width, S(52) });
                Rectangle heart = cols.heart;
                Rectangle plus = cols.plus;
                if (CheckCollisionPointRec(mouse, heart)) {
                    ToggleFavorite(g_tracks[ti]);
                    if (g_playlists[g_active].kind == PL_FAVORITES) {
                        g_selected = -1;
                        RebuildView();
                    }
                } else if (CheckCollisionPointRec(mouse, plus)) {
                    OpenTrackMenu(ti, mouse);
                } else if (g_query.empty() &&
                           g_playlists[g_active].kind != PL_RECENT) {
                    // Whole row is draggable; play waits for release so a
                    // press that turns into a drag does not start the song.
                    g_pressRow = ti;
                    g_pressView = vi;
                    g_pressPos = mouse;
                } else if (!g_tracks[ti].missing) {
                    PlayIndex(ti);
                }
            }
        } else {
            g_searchFocus = false;
            if (g_tracks.empty() && CheckCollisionPointRec(mouse, L.cover))
                OpenFolderDialog();
        }
    }
    if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) && g_pressRow >= 0 &&
        DragThresholdExceeded(mouse.x - g_pressPos.x, mouse.y - g_pressPos.y, S(6))) {
        g_drag = DRAG_ROW;
        g_dragRow = g_pressRow;
        g_dragRowY = mouse.y;
        g_dropPos = g_pressView;
        g_pressRow = -1;
        g_pressView = -1;
    }
    if (IsMouseButtonDown(MOUSE_BUTTON_LEFT) && g_drag != DRAG_NONE) {
        if (g_drag == DRAG_SEEK) SeekFraction((mouse.x - L.seek.x) / L.seek.width, false);
        else if (g_drag == DRAG_VOLUME) SetVolume((mouse.x - L.volBar.x) / L.volBar.width);
        else if (g_drag == DRAG_ROW) {
            g_dragRowY = mouse.y;
            int vi = g_scroll + (int)std::floor((mouse.y - L.list.y) / S(52) + 0.5f);
            g_dropPos = std::clamp(vi, 0, (int)g_view.size());
            if (mouse.y < L.list.y + S(30) && g_scroll > 0) g_scroll--;
            int rowsVisible = std::max(1, (int)(L.list.height / S(52)));
            if (mouse.y > L.list.y + L.list.height - S(30) &&
                g_scroll < (int)g_view.size() - rowsVisible) g_scroll++;
        }
    }
    if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT) && g_pressRow >= 0) {
        // Released without crossing the drag threshold: plain click = play.
        if (g_pressRow < (int)g_tracks.size() && !g_tracks[g_pressRow].missing)
            PlayIndex(g_pressRow);
        g_pressRow = -1;
        g_pressView = -1;
    }
    if (IsMouseButtonReleased(MOUSE_BUTTON_LEFT) && g_drag != DRAG_NONE) {
        if (g_drag == DRAG_VOLUME) SaveSettings();
        if (g_drag == DRAG_SEEK) SavePlaybackState();
        if (g_drag == DRAG_ROW && g_dragRow >= 0 && g_query.empty()) {
            int from = -1;
            for (int i = 0; i < (int)g_view.size(); i++)
                if (g_view[i] == g_dragRow) from = i;
            int to = g_dropPos;
            if (from >= 0 && to > from) to--;
            if (from >= 0) {
                MoveTrack(g_active, g_dragRow,
                          std::clamp(to, 0, (int)g_tracks.size() - 1));
                g_selected = std::clamp(to, 0, (int)g_tracks.size() - 1);
                RebuildView();
            }
        }
        g_drag = DRAG_NONE;
        g_dragRow = -1;
        g_dropPos = -1;
    }
    float wheel = GetMouseWheelMove();
    if (wheel != 0 && !L.mini && CheckCollisionPointRec(mouse, L.tabs)) {
        float maxScroll = std::max(0.0f, TabsTotalWidth(L) - L.tabs.width);
        g_tabScroll = std::clamp(g_tabScroll - wheel * S(60), 0.0f, maxScroll);
    } else if (wheel != 0 && !L.mini) {
        int rowsVisible = std::max(1, (int)(L.list.height / S(52)));
        int maxScroll = std::max(0, (int)g_view.size() - rowsVisible);
        g_scroll = std::clamp(g_scroll - (int)(wheel * 3), 0, maxScroll);
    }

    bool ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL) ||
                IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER);
    if (ctrl && IsKeyPressed(KEY_O)) OpenFolderDialog();
    if (ctrl && IsKeyPressed(KEY_F) && !L.mini) g_searchFocus = true;

    if (g_searchFocus) {
        int ch;
        bool changed = false;
        while ((ch = GetCharPressed()) != 0) {
            size_t before = g_query.size();
            AppendInputChar(g_query, ch);
            if (g_query.size() != before) changed = true;
        }
        if ((IsKeyPressed(KEY_BACKSPACE) || IsKeyPressedRepeat(KEY_BACKSPACE)) &&
            !g_query.empty()) {
            BackspaceUtf8(g_query); changed = true;
        }
        if (IsKeyPressed(KEY_ESCAPE)) {
            if (!g_query.empty()) { g_query.clear(); changed = true; }
            g_searchFocus = false;
        }
        if (IsKeyPressed(KEY_ENTER)) g_searchFocus = false;
        if (changed) { g_scroll = 0; RebuildView(); }
    } else {
        if (IsKeyPressed(KEY_SPACE)) TogglePlay();
        if (IsKeyPressed(KEY_RIGHT) && g_musicLoaded)
            SeekFraction((CursorSec() + 5) / std::max(1.0, LengthSec()));
        if (IsKeyPressed(KEY_LEFT) && g_musicLoaded)
            SeekFraction((CursorSec() - 5) / std::max(1.0, LengthSec()));
        if (IsKeyPressed(KEY_UP)) { SetVolume(g_volume + 0.05f); SaveSettings(); }
        if (IsKeyPressed(KEY_DOWN)) { SetVolume(g_volume - 0.05f); SaveSettings(); }
        bool alt = IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT);
        if (alt && g_query.empty() && g_selected >= 0 &&
            g_playlists[g_active].kind != PL_RECENT) {
            if (IsKeyPressed(KEY_UP) && g_selected > 0) {
                MoveTrack(g_active, g_selected, g_selected - 1);
                g_selected--;
                RebuildView();
            }
            if (IsKeyPressed(KEY_DOWN) && g_selected + 1 < (int)g_tracks.size()) {
                MoveTrack(g_active, g_selected, g_selected + 1);
                g_selected++;
                RebuildView();
            }
        }
        if (IsKeyPressed(KEY_DELETE) && g_playlists[g_active].kind != PL_ALL && g_selected >= 0) {
            RemoveTrackFromPlaylist(g_active, g_selected);
            g_selected = -1;
            RebuildView();
        }
        if (IsKeyPressed(KEY_N)) PlayNext(true);
        if (IsKeyPressed(KEY_P)) PlayPrev();
    }
}


static Font LoadEmbeddedFont(const unsigned char* data, int size) {
    std::vector<int> codepoints;
    for (int c = 32; c <= 255; c++) codepoints.push_back(c);
    for (int c = 0x2010; c <= 0x2027; c++) codepoints.push_back(c);
    codepoints.push_back(0x20AC);
    for (int c = 0x2190; c <= 0x2193; c++) codepoints.push_back(c); // arrows for hints
    Font f = LoadFontFromMemory(".ttf", data, size, 64,
                                codepoints.data(), (int)codepoints.size());
    SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
    return f;
}
static void SetAppIcon() {
    Image img = GenImageColor(256, 256, COL_BONE);
    ImageDrawCircle(&img, 128, 128, 92, COL_BG);
    static const int heights[5] = { 66, 112, 158, 97, 51 };
    int barW = 20, gap = 14;
    int x = 128 - (barW * 5 + gap * 4) / 2;
    for (int h : heights) {
        ImageDrawRectangle(&img, x, 128 - h / 2, barW, h, COL_BONE);
        x += barW + gap;
    }
    SetWindowIcon(img);
    UnloadImage(img);
}

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    // Headless helpers (also used to smoke-test builds in CI/VMs).
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == "--version") {
            printf("%s %s\n", APP_NAME, APP_VERSION);
            return 0;
        }
        if (args[i] == "--selftest-input") {
            bool ok = true;
            auto check = [&](bool cond, const char* what) {
                printf("%s=%d\n", what, cond ? 1 : 0);
                if (!cond) ok = false;
            };
            // Fast typing into the create dialog, then backspaces.
            std::string buf;
            for (char c : std::string("Rock malam!")) AppendInputChar(buf, c);
            check(buf == "Rock malam!", "typed");
            BackspaceUtf8(buf); BackspaceUtf8(buf);
            check(buf == "Rock mala", "backspace");
            // Rename dialog: preset name edited.
            std::string ren = "Santai";
            BackspaceUtf8(ren);
            for (char c : std::string("i banget")) AppendInputChar(ren, c);
            check(ren == "Santai banget", "rename_edit");
            // Display invariant: text/placeholder never alternate with blink.
            for (bool blink : { false, true }) {
                InputDisplay d1 = InputDisplayState(buf, blink);
                check(!d1.placeholder && d1.caret == blink, "text_stable");
                InputDisplay d2 = InputDisplayState("", blink);
                check(d2.placeholder && d2.caret == blink, "placeholder_stable");
            }
            printf("selftest-input=%s\n", ok ? "OK" : "FAIL");
            return ok ? 0 : 1;
        }
        if (args[i] == "--selftest-drag") {
            // Click-vs-drag threshold: <=6px stays a click, >6px drags.
            struct { float dx, dy; bool drag; } cases[] = {
                { 0, 0, false }, { 3, 0, false }, { 6, 0, false },
                { 0, -6, false }, { 7, 0, true }, { 0, 12, true },
                { 5, 5, true }, { -20, 4, true },
            };
            bool ok = true;
            for (auto& c : cases) {
                bool got = DragThresholdExceeded(c.dx, c.dy, 6.0f);
                printf("dx=%.0f dy=%.0f -> %s (expect %s)\n", c.dx, c.dy,
                       got ? "drag" : "click", c.drag ? "drag" : "click");
                if (got != c.drag) ok = false;
            }
            printf("selftest-drag=%s\n", ok ? "OK" : "FAIL");
            return ok ? 0 : 1;
        }
        if (args[i] == "--selftest-autonext") {
            // Simulate cursor/stream sequences the old end check missed.
            bool ok = true;
            auto check = [&](bool cond, const char* what) {
                printf("%s=%d\n", what, cond ? 1 : 0);
                if (!cond) ok = false;
            };
            const double LEN = 300.0, DT = 0.1;
            auto fresh = [&](double cursor, bool assume) {
                EndDetector d;
                d.active = true;
                d.prevCursor = cursor;
                d.sawPlaying = assume;
                return d;
            };
            auto poll = [&](EndDetector& d, bool stream, double cursor) {
                return EndPoll(d, true, false, stream, cursor, LEN, DT);
            };
            {   // Normal end: stream stops at the last cursor value.
                EndDetector d = fresh(0, false);
                bool early = poll(d, true, 0) || poll(d, true, 100) ||
                             poll(d, true, 299.0) || poll(d, false, 299.9) ||
                             poll(d, false, 299.9);
                check(!early && poll(d, false, 299.9) &&
                      !poll(d, false, 299.9), "normal_end_fires_once");
            }
            {   // Cursor resets to 0 when the stream ends.
                EndDetector d = fresh(0, false);
                poll(d, true, 298.0); poll(d, true, 299.5);
                check(poll(d, false, 0.0), "cursor_reset_fires");
            }
            {   // Stream never reports stopped; cursor pins at the end.
                EndDetector d = fresh(0, false);
                poll(d, true, 299.0);
                check(poll(d, true, 299.99), "pinned_end_fires");
            }
            {   // Pausing at the end must not fire; resuming must.
                EndDetector d = fresh(0, false);
                poll(d, true, 299.5);
                bool pausedFired = false;
                for (int k = 0; k < 5; k++)
                    pausedFired |= EndPoll(d, true, true, false, 299.5, LEN, DT);
                bool resumed = poll(d, false, 299.5) || poll(d, false, 299.5) ||
                               poll(d, false, 299.5);
                check(!pausedFired && resumed, "pause_at_end_then_resume");
            }
            {   // Seeking to the very end fires exactly once.
                EndDetector d = fresh(0, false);
                poll(d, true, 100.0);
                EndSeek(d, LEN);
                check(poll(d, true, LEN) && !poll(d, true, LEN),
                      "seek_to_end_fires_once");
            }
            {   // Seeking back from near the end is not a wrap.
                EndDetector d = fresh(0, false);
                poll(d, true, 299.0);
                EndSeek(d, 0);
                check(!poll(d, true, 0.1) && !poll(d, true, 1.0),
                      "seek_back_no_fire");
            }
            {   // Stream not started yet at track start: no false fire.
                EndDetector d = fresh(0, false);
                bool fired = false;
                for (int k = 0; k < 20; k++) fired |= poll(d, false, 0.0);
                check(!fired && !poll(d, true, 0.1), "track_start_no_fire");
            }
            {   // Reported length overshoots the final cursor by >1s.
                EndDetector d = fresh(0, false);
                poll(d, true, 298.8);
                bool fired = poll(d, false, 298.8) || poll(d, false, 298.8) ||
                             poll(d, false, 298.8);
                check(fired, "length_overshoot_fires");
            }
            {   // Stream dies mid-song: skip after a grace period.
                EndDetector d = fresh(0, false);
                poll(d, true, 30.0);
                bool early = false;
                for (int k = 0; k < 9; k++) early |= poll(d, false, 30.0);
                check(!early && poll(d, false, 30.0), "dead_stream_skips");
            }
            {   // Load failure / not playing: never fires.
                EndDetector d = fresh(0, false);
                check(!EndPoll(d, false, false, false, LEN, LEN, DT),
                      "not_playing_no_fire");
            }
            {   // Resume armed near the end with a stopped stream.
                EndDetector d = fresh(299.8, true);
                bool fired = poll(d, false, 299.8) || poll(d, false, 299.8) ||
                             poll(d, false, 299.8);
                check(fired, "resume_at_end_fires");
            }
            printf("selftest-autonext=%s\n", ok ? "OK" : "FAIL");
            return ok ? 0 : 1;
        }
        if (args[i] == "--selftest" && i + 1 < args.size()) {
            std::string title, artist;
            std::vector<unsigned char> cover;
            bool ok = ReadId3(args[i + 1], &title, &artist, &cover);
            printf("file=%s\ntitle=%s\nartist=%s\ncover_bytes=%zu\nduration_est=%.1f\n",
                   args[i + 1].c_str(), title.c_str(), artist.c_str(),
                   cover.size(), EstimateDuration(args[i + 1]));
            return ok ? 0 : 1;
        }
    }
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == "--selftest-queue" && i + 1 < args.size()) {
            std::error_code ec;
            fs::create_directories(fs::u8path(args[i + 1]), ec);
            auto mk = [&](const char* file, const char* title) {
                fs::path fp = fs::u8path(args[i + 1]) / file;
                { std::ofstream f(fp); f << "dummy"; }
                Track t = MakeTrack(fp.u8string());
                t.title = title;
                return t;
            };
            Track a = mk("qa.mp3", "Lagu A"), b = mk("qb.mp3", "Lagu B"),
                  c = mk("qc.mp3", "Lagu C"), d = mk("qd.mp3", "Lagu D");
            Track hilang;
            hilang.path = args[i + 1] + "/tidak-ada.mp3";
            hilang.title = "Hilang"; hilang.missing = true;
            g_playlists.clear();
            g_playlists.push_back(Playlist{ "All songs", true,
                                            { a, b, c, d }, "" });
            g_active = 0; g_playingPl = 0; g_current = 0;
            g_nowStandaloneActive = false;
            bool ok = true;
            auto check = [&](bool cond, const char* what) {
                printf("%s=%d\n", what, cond ? 1 : 0);
                if (!cond) ok = false;
            };
            // Queue consumed in order before playlist-next; duplicates ok.
            QueueAdd(c, 0); QueueAdd(hilang, 0); QueueAdd(b, 0); QueueAdd(c, 0);
            check(g_queue.size() == 4, "queue_size");
            check(DecideNext(false) == NEXTACT_QUEUE, "decide_queue_first");
            QueueItem item;
            check(PopNextQueueItem(&item) && item.track.title == "Lagu C",
                  "pop_first");
            check(PopNextQueueItem(&item) && item.track.title == "Lagu B",
                  "pop_skips_missing");
            check(PopNextQueueItem(&item) && item.track.title == "Lagu C",
                  "pop_duplicate");
            check(g_queue.empty() && DecideNext(false) == NEXTACT_PLAYLIST,
                  "queue_empty_back_to_playlist");
            // Repeat-one never consumes the queue on auto-next.
            QueueAdd(d, 0); QueueAdd(b, 0);
            g_repeat = REPEAT_ONE;
            check(DecideNext(false) == NEXTACT_REPEAT && g_queue.size() == 2,
                  "repeat_one_keeps_queue");
            check(DecideNext(true) == NEXTACT_QUEUE, "manual_next_uses_queue");
            g_repeat = REPEAT_OFF;
            // Remove / move / clear.
            QueueAdd(a, 0);              // D, B, A
            QueueMove(2, 0);             // A, D, B
            check(g_queue[0].track.title == "Lagu A" &&
                  g_queue[1].track.title == "Lagu D", "queue_move");
            QueueRemove(1);              // A, B
            check(g_queue.size() == 2 &&
                  g_queue[1].track.title == "Lagu B", "queue_remove");
            g_queue.clear();
            check(g_queue.empty(), "queue_clear");
            printf("selftest-queue=%s\n", ok ? "OK" : "FAIL");
            return ok ? 0 : 1;
        }
    }
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == "--selftest-sort" && i + 1 < args.size()) {
            // Four dummy MP3s with controlled mtimes; metadata overridden
            // after MakeTrack so every criterion has a known order.
            g_iniPath = args[i + 1] + "/sonanta.ini";
            std::error_code ec;
            fs::create_directories(fs::u8path(args[i + 1]), ec);
            struct Spec { const char* file; const char* title; const char* artist;
                          double dur; int ageHours; unsigned long long size; };
            Spec specs[4] = {
                { "a.mp3", "banana", "Zedd", 300, 10, 5000 },
                { "b.mp3", "Apple", "queen", 120, 100, 9000 },
                { "c.mp3", "cherry", "ABBA", 120, 1, 1000 },
                { "d.mp3", "Banana", "abba", 60, 50, 3000 },
            };
            auto now = fs::file_time_type::clock::now();
            std::vector<Track> tracks;
            for (auto& sp : specs) {
                fs::path fp = fs::u8path(args[i + 1]) / sp.file;
                { std::ofstream f(fp); f << "dummy"; }
                fs::last_write_time(fp, now - std::chrono::hours(sp.ageHours), ec);
                Track t = MakeTrack(fp.u8string());
                t.title = sp.title; t.artist = sp.artist;
                t.durationSec = sp.dur; t.fileSize = sp.size;
                tracks.push_back(t);
            }
            Track missing;
            missing.path = args[i + 1] + "/hilang.mp3";
            missing.title = "aaa hilang"; missing.artist = "aaa";
            missing.durationSec = 1; missing.missing = true;
            tracks.push_back(missing);
            g_playlists.clear();
            g_playlists.push_back(Playlist{ "All songs", true, {}, "", PL_ALL });
            g_active = 0;
            int idx = CreatePlaylist("Tes Urutan");
            g_playlists[idx].tracks = tracks;
            g_active = idx;
            g_playingPl = idx;
            bool ok = true;
            auto titles = [&]() {
                std::string out;
                for (auto& t : g_playlists[idx].tracks)
                    out += (out.empty() ? "" : ",") + t.title;
                return out;
            };
            auto viewTitles = [&]() {
                // What the list actually displays, in display order.
                std::string out;
                for (int vi : g_view)
                    out += (out.empty() ? "" : ",") + g_tracks[vi].title;
                return out;
            };
            auto check = [&](SortMode mode, const char* what, const char* expect) {
                // Playing/selected track must follow its song.
                g_current = 0; g_selected = 0; g_scroll = 2;
                std::string playingTitle = g_playlists[idx].tracks[0].title;
                SortTracks(idx, mode);
                // Display must match the sorted playlist exactly and
                // start at the top (no sliding to the playing song).
                bool good = titles() == expect &&
                    viewTitles() == expect && g_scroll == 0 &&
                    g_playlists[idx].tracks[g_current].title == playingTitle &&
                    g_playlists[idx].tracks[g_selected].title == playingTitle;
                printf("%s: %s (expect %s) %s\n", what, titles().c_str(),
                       expect, good ? "OK" : "FAIL");
                if (!good) ok = false;
            };
            check(SORT_TITLE_ASC, "judul_az",
                  "Apple,banana,Banana,cherry,aaa hilang");
            check(SORT_TITLE_DESC, "judul_za",
                  "cherry,banana,Banana,Apple,aaa hilang");
            check(SORT_ARTIST_ASC, "artis_az",
                  "Banana,cherry,Apple,banana,aaa hilang");
            check(SORT_ARTIST_DESC, "artis_za",
                  "banana,Apple,Banana,cherry,aaa hilang");
            check(SORT_DURATION_ASC, "durasi_pendek",
                  "Banana,Apple,cherry,banana,aaa hilang");
            check(SORT_DURATION_DESC, "durasi_panjang",
                  "banana,Apple,cherry,Banana,aaa hilang");
            check(SORT_DATE_DESC, "tanggal_terbaru",
                  "cherry,banana,Banana,Apple,aaa hilang");
            check(SORT_DATE_ASC, "tanggal_terlama",
                  "Apple,Banana,banana,cherry,aaa hilang");
            check(SORT_SIZE_ASC, "ukuran_kecil",
                  "cherry,Banana,banana,Apple,aaa hilang");
            check(SORT_SIZE_DESC, "ukuran_besar",
                  "Apple,banana,Banana,cherry,aaa hilang");
            // Persistence: last sort (size desc) survives reload from .m3u8.
            LoadPlaylists();
            int found = FindPlaylist("Tes Urutan");
            std::string reloaded;
            if (found >= 0)
                for (auto& t : g_playlists[found].tracks)
                    reloaded += (reloaded.empty() ? "" : ",") + FileStem(t.path);
            bool persisted = reloaded == "b,a,d,c,hilang"; // size-desc order by filename
            printf("persisted: %s %s\n", reloaded.c_str(),
                   persisted ? "OK" : "FAIL");
            if (!persisted) ok = false;
            // Acak: complete permutation, playing song follows, persisted.
            found = FindPlaylist("Tes Urutan");
            g_active = found; g_playingPl = found;
            g_current = 0; g_selected = 0;
            std::string playingBefore = g_playlists[found].tracks[0].path;
            std::vector<std::string> beforePaths;
            for (auto& t : g_playlists[found].tracks) beforePaths.push_back(t.path);
            SortTracks(found, SORT_RANDOM);
            std::vector<std::string> afterPaths;
            for (auto& t : g_playlists[found].tracks) afterPaths.push_back(t.path);
            std::vector<std::string> sortedBefore = beforePaths, sortedAfter = afterPaths;
            std::sort(sortedBefore.begin(), sortedBefore.end());
            std::sort(sortedAfter.begin(), sortedAfter.end());
            bool permOk = sortedBefore == sortedAfter &&
                          afterPaths != beforePaths &&
                          g_playlists[found].tracks[g_current].path == playingBefore &&
                          g_playlists[found].tracks[g_selected].path == playingBefore;
            // Displayed order must be the shuffled order, from the top.
            std::vector<std::string> viewPaths;
            for (int vi : g_view) viewPaths.push_back(g_tracks[vi].path);
            permOk = permOk && viewPaths == afterPaths && g_scroll == 0;
            LoadPlaylists();
            int found2 = FindPlaylist("Tes Urutan");
            bool randomPersisted = found2 >= 0 &&
                g_playlists[found2].tracks.size() == afterPaths.size();
            if (randomPersisted)
                for (size_t k = 0; k < afterPaths.size(); k++)
                    if (g_playlists[found2].tracks[k].path != afterPaths[k])
                        randomPersisted = false;
            printf("acak_permutation=%d acak_persisted=%d %s\n",
                   permOk ? 1 : 0, randomPersisted ? 1 : 0,
                   (permOk && randomPersisted) ? "OK" : "FAIL");
            if (!permOk || !randomPersisted) ok = false;
            // All songs: sort saves to the order file.
            g_folder = args[i + 1];
            g_playlists[0].tracks = tracks;
            g_active = 0; g_playingPl = -1; g_current = -1; g_selected = -1;
            SortTracks(0, SORT_TITLE_ASC);
            auto order = LoadSemuaOrder(g_folder);
            bool semuaOk = order.size() == tracks.size() &&
                           order[0] == tracks[1].path && order[4] == missing.path;
            // All songs display must show the sorted order from #1 too.
            std::vector<std::string> semuaView;
            for (int vi : g_view) semuaView.push_back(g_tracks[vi].path);
            semuaOk = semuaOk && semuaView == order && g_scroll == 0;
            printf("all_songs_order_saved=%d %s\n", semuaOk ? 1 : 0,
                   semuaOk ? "OK" : "FAIL");
            if (!semuaOk) ok = false;
            printf("selftest-sort=%s\n", ok ? "OK" : "FAIL");
            return ok ? 0 : 1;
        }
    }
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == "--selftest-eq") {
            bool ok = true;
            auto check = [&](bool cond, const char* what) {
                printf("%s=%d\n", what, cond ? 1 : 0);
                if (!cond) ok = false;
            };
            const int frames = 48000; // 1 second at the device rate
            auto sine = [&](double freq, double amp) {
                std::vector<float> buf(frames * 2);
                for (int n = 0; n < frames; n++) {
                    float v = (float)(amp * std::sin(
                        2.0 * 3.14159265358979323846 * freq * n / EQ_SAMPLE_RATE));
                    buf[n * 2] = v;
                    buf[n * 2 + 1] = v;
                }
                return buf;
            };
            auto rmsTail = [&](const std::vector<float>& buf) {
                double sum = 0;
                int count = 0;
                for (int n = frames / 2; n < frames; n++) {
                    sum += (double)buf[n * 2] * buf[n * 2];
                    count++;
                }
                return std::sqrt(sum / count);
            };
            // Flat is a bit-identical passthrough.
            EqApplyPreset(0);
            EqResetState();
            std::vector<float> in = sine(910, 0.5), out = in;
            EqProcess(out.data(), frames);
            check(out == in, "flat_identical");
            // Bass preset: low band energy dominates the high band
            // (the anti-clip preamp keeps the peak level, so compare
            // the two frequencies against each other).
            EqApplyPreset(1);
            EqResetState();
            std::vector<float> low = sine(60, 0.5);
            EqProcess(low.data(), frames);
            EqResetState();
            std::vector<float> high = sine(14000, 0.5);
            EqProcess(high.data(), frames);
            printf("bass_rms_low=%.4f bass_rms_high=%.4f\n",
                   rmsTail(low), rmsTail(high));
            check(rmsTail(low) > rmsTail(high) * 2.0, "bass_boosts_low");
            // Treble preset: the reverse.
            EqApplyPreset(4);
            EqResetState();
            low = sine(60, 0.5);
            EqProcess(low.data(), frames);
            EqResetState();
            high = sine(14000, 0.5);
            EqProcess(high.data(), frames);
            printf("treble_rms_low=%.4f treble_rms_high=%.4f\n",
                   rmsTail(low), rmsTail(high));
            check(rmsTail(high) > rmsTail(low) * 2.0, "treble_boosts_high");
            // Broadband loudness: every preset must stay close to
            // Flat on multi-sine material (the v1.1.4 presets fell to
            // 48-76% of Flat RMS, which is what sounded muffled).
            auto broadband = [&]() {
                const double freqs[10] = { 40, 60, 120, 230, 450, 910,
                                           1800, 3600, 7000, 14000 };
                const double amps[10] = { .16, .16, .14, .13, .12, .11,
                                          .10, .09, .08, .07 };
                std::vector<float> buf(frames * 2);
                for (int n = 0; n < frames; n++) {
                    double v = 0;
                    for (int k = 0; k < 10; k++)
                        v += amps[k] * std::sin(2.0 * 3.14159265358979323846 *
                                                freqs[k] * n / EQ_SAMPLE_RATE + k * 1.7);
                    buf[n * 2] = buf[n * 2 + 1] = (float)v;
                }
                return buf;
            };
            std::vector<float> bbIn = broadband();
            double flatRms = rmsTail(bbIn);
            for (int preset = 1; preset < 5; preset++) {
                EqApplyPreset(preset);
                EqResetState();
                std::vector<float> bb = bbIn;
                EqProcess(bb.data(), frames);
                double ratio = rmsTail(bb) / flatRms;
                float pk = 0;
                for (float v : bb) pk = std::max(pk, std::fabs(v));
                printf("preset_%s_broadband_rms_ratio=%.3f peak=%.3f\n",
                       EQ_PRESETS[preset].name, ratio, pk);
                check(ratio > 0.80 && ratio < 1.30 && pk <= 1.0f,
                      (std::string("preset_") + EQ_PRESETS[preset].name +
                       "_loudness_kept").c_str());
            }
            // Each band alone at +6 dB lifts its centre frequency
            // clearly more than a far-away frequency; -6 dB cuts it.
            for (int band = 0; band < 5; band++) {
                double far = band < 2 ? 14000 : 60;
                for (int b = 0; b < 5; b++) EqSetGainDb(b, b == band ? 6.0f : 0.0f);
                EqResetState();
                std::vector<float> centre = sine(EQ_FREQS[band], 0.25);
                EqProcess(centre.data(), frames);
                EqResetState();
                std::vector<float> farBuf = sine(far, 0.25);
                EqProcess(farBuf.data(), frames);
                double centreRatio = rmsTail(centre) / (0.25 / std::sqrt(2.0));
                double farRatio = rmsTail(farBuf) / (0.25 / std::sqrt(2.0));
                printf("band_%s_plus6_centre=%.3f far=%.3f\n",
                       EQ_FREQ_LABELS[band], centreRatio, farRatio);
                check(centreRatio > 1.5 && centreRatio > farRatio * 1.4,
                      (std::string("band_") + EQ_FREQ_LABELS[band] + "_boosts_centre").c_str());
                for (int b = 0; b < 5; b++) EqSetGainDb(b, b == band ? -6.0f : 0.0f);
                EqResetState();
                centre = sine(EQ_FREQS[band], 0.25);
                EqProcess(centre.data(), frames);
                double cutRatio = rmsTail(centre) / (0.25 / std::sqrt(2.0));
                printf("band_%s_minus6_centre=%.3f\n", EQ_FREQ_LABELS[band], cutRatio);
                check(cutRatio < 0.65,
                      (std::string("band_") + EQ_FREQ_LABELS[band] + "_cuts_centre").c_str());
            }
            // Every band at +12 dB on a full-scale tone: no clipping
            // past full scale (preamp + safety clamp).
            for (int b = 0; b < 5; b++) EqSetGainDb(b, 12.0f);
            EqResetState();
            std::vector<float> loud = sine(910, 1.0);
            EqProcess(loud.data(), frames);
            float peak = 0;
            for (float v : loud) peak = std::max(peak, std::fabs(v));
            printf("max_gain_peak=%.4f\n", peak);
            check(peak <= 1.0f && peak > 0.5f, "limiter_prevents_clipping");
            // Manual gain after a preset means Custom (UI does this;
            // here just verify preset gains land as documented).
            EqApplyPreset(2);
            check(g_eqPreset == 2 && EqGainDb(0) == 4.0f &&
                  EqGainDb(2) == -1.0f && EqGainDb(4) == 4.0f,
                  "preset_gains");
            EqApplyPreset(0);
            EqResetState();
            printf("selftest-eq=%s\n", ok ? "OK" : "FAIL");
            return ok ? 0 : 1;
        }
    }
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == "--selftest-resume" && i + 1 < args.size()) {
            // Crafted silent MP3s (valid MPEG frames, zeroed payload) so
            // the real stream load/seek/pause path runs headless.
            std::error_code ec;
            fs::create_directories(fs::u8path(args[i + 1]), ec);
            g_iniPath = args[i + 1] + "/sonanta.ini";
            auto mkMp3 = [&](const char* file) {
                fs::path fp = fs::u8path(args[i + 1]) / file;
                std::ofstream f(fp, std::ios::binary);
                for (int frame = 0; frame < 3000; frame++) {
                    unsigned char hdr[4] = { 0xFF, 0xFB, 0x90, 0x00 };
                    f.write((const char*)hdr, 4);
                    char zeros[413] = {};
                    f.write(zeros, sizeof(zeros));
                }
                return MakeTrack(fp.u8string());
            };
            Track a = mkMp3("ra.mp3"), b = mkMp3("rb.mp3"),
                  c = mkMp3("rc.mp3"), d = mkMp3("rd.mp3");
            g_playlists.clear();
            g_playlists.push_back(Playlist{ "All songs", true, { a, b }, "", PL_ALL });
            g_playlists.push_back(Playlist{ "Night rock", false, { b, c }, "", PL_USER });
            g_active = 1; g_playingPl = -1; g_current = -1; g_selected = -1;
            bool ok = true;
            auto check = [&](bool cond, const char* what) {
                printf("%s=%d\n", what, cond ? 1 : 0);
                if (!cond) ok = false;
            };
            // Save state, wipe it, load it back from the ini.
            g_resume = ResumeState{ "Night rock", b.path, 41.25, true };
            SaveSettings();
            g_resume = ResumeState{};
            LoadSettings();
            check(g_resume.playlist == "Night rock" && g_resume.path == b.path &&
                  std::fabs(g_resume.position - 41.25) < 0.001 && g_resume.paused,
                  "state_saved_and_loaded");
            // Position rules: near the end restarts, mid-song resumes.
            check(ResumeStartPosition(41.25, 78.0) == 41.25, "mid_position_kept");
            check(ResumeStartPosition(77.0, 78.0) == 0, "near_end_restarts");
            check(ResumeStartPosition(90.0, 78.0) == 0, "past_end_restarts");
            // Target resolution: context, All songs fallback, standalone,
            // and a vanished file resolves to nothing.
            ResumeTarget t1 = FindResumeTarget("Night rock", b.path);
            check(t1.plIdx == 1 && t1.idx == 0, "target_context_playlist");
            ResumeTarget t2 = FindResumeTarget("Gone", a.path);
            check(t2.plIdx == 0 && t2.idx == 0, "target_all_songs_fallback");
            ResumeTarget t3 = FindResumeTarget("Night rock", d.path);
            check(t3.standalone, "target_standalone");
            ResumeTarget t4 = FindResumeTarget("Night rock",
                                               args[i + 1] + "/nope.mp3");
            check(t4.plIdx < 0 && !t4.standalone, "target_missing_file_none");
            // Full restore: song prepared paused at the saved position.
            InitAudioDevice();
            bool restored = RestoreLastTrack();
            printf("restored=%d cursor=%.2f length=%.2f paused=%d\n",
                   restored ? 1 : 0, CursorSec(), LengthSec(),
                   g_paused ? 1 : 0);
            check(restored && g_playingPl == 1 && g_current == 0 &&
                  g_selected == 0 && g_active == 1, "restore_context");
            check(g_musicLoaded && g_playing && g_paused, "restore_paused");
            check(std::fabs(CursorSec() - 41.25) < 1.0, "restore_position");
            // Saved position near the end: restore from the start.
            g_resume.position = LengthSec() - 1.0;
            check(RestoreLastTrack() && CursorSec() < 1.0 && g_paused,
                  "restore_near_end_from_start");
            // Song only in All songs now: falls back there.
            g_resume = ResumeState{ "Gone", a.path, 10.0, true };
            check(RestoreLastTrack() && g_playingPl == 0 && g_current == 0 &&
                  std::fabs(CursorSec() - 10.0) < 1.0 && g_paused,
                  "restore_all_songs_fallback");
            // Song in no playlist: standalone, still paused at position.
            g_resume = ResumeState{ "Night rock", d.path, 12.0, true };
            check(RestoreLastTrack() && g_nowStandaloneActive && g_paused &&
                  std::fabs(CursorSec() - 12.0) < 1.0,
                  "restore_standalone");
            // Vanished file: silently no resume.
            g_resume = ResumeState{ "Night rock",
                                    args[i + 1] + "/nope.mp3", 5.0, true };
            check(!RestoreLastTrack(), "restore_missing_file_skipped");
            if (g_musicLoaded) { UnloadMusicStream(g_music); g_musicLoaded = false; }
            CloseAudioDevice();
            printf("selftest-resume=%s\n", ok ? "OK" : "FAIL");
            return ok ? 0 : 1;
        }
    }
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == "--selftest-playlists" && i + 2 < args.size()) {
            g_iniPath = args[i + 1] + "/sonanta.ini";
            std::error_code ec;
            fs::create_directories(fs::u8path(args[i + 1]), ec);
            g_playlists.clear();
            g_playlists.push_back(Playlist{ "All songs", true, {}, "", PL_ALL });
            g_active = 0;
            int idx = CreatePlaylist("Tes: Playlist/Baru?");
            printf("created=%s file=%s\n", g_playlists[idx].name.c_str(),
                   g_playlists[idx].file.c_str());
            for (size_t j = i + 2; j < args.size(); j++)
                AddTrackToPlaylist(idx, MakeTrack(args[j]));
            bool dup = AddTrackToPlaylist(idx, MakeTrack(args[i + 2]));
            printf("tracks=%zu duplicate_added=%d\n",
                   g_playlists[idx].tracks.size(), dup ? 1 : 0);
            if (g_playlists[idx].tracks.size() >= 2)
                MoveTrack(idx, (int)g_playlists[idx].tracks.size() - 1, 0);
            std::string expectFirst = g_playlists[idx].tracks.empty()
                                          ? "" : g_playlists[idx].tracks[0].path;
            LoadPlaylists();
            int found = FindPlaylist("Tes: Playlist/Baru?");
            printf("reloaded=%d tracks=%zu first=%s order_persisted=%d\n",
                   found, found >= 0 ? g_playlists[found].tracks.size() : 0,
                   found >= 0 && !g_playlists[found].tracks.empty()
                       ? g_playlists[found].tracks[0].path.c_str() : "",
                   (found >= 0 && !g_playlists[found].tracks.empty() &&
                    g_playlists[found].tracks[0].path == expectFirst) ? 1 : 0);
            bool ok = found >= 0 && !dup &&
                      g_playlists[found].tracks.size() == args.size() - (i + 2) &&
                      !g_playlists[found].tracks.empty() &&
                      g_playlists[found].tracks[0].path == expectFirst;
            printf("selftest-playlists=%s\n", ok ? "OK" : "FAIL");
            return ok ? 0 : 1;
        }
        if (args[i] == "--selftest-library" && i + 1 < args.size()) {
            // Favorites + Recently played: toggle, order, cap, clear,
            // persistence across a reload from disk.
            g_iniPath = args[i + 1] + "/sonanta.ini";
            std::error_code ec;
            fs::create_directories(fs::u8path(args[i + 1]), ec);
            g_playlists = {
                Playlist{ "All songs", true, {}, "", PL_ALL },
                Playlist{ "Favorites", true, {}, "", PL_FAVORITES },
                Playlist{ "Recently played", true, {}, "", PL_RECENT },
            };
            g_active = 0;
            bool ok = true;
            auto check = [&](bool cond, const char* what) {
                printf("%s=%d\n", what, cond ? 1 : 0);
                if (!cond) ok = false;
            };
            Track a = MakeTrack(args[i + 1] + "/a.mp3");
            Track b = MakeTrack(args[i + 1] + "/b.mp3");
            Track c = MakeTrack(args[i + 1] + "/c.mp3");
            check(ToggleFavorite(a) && ToggleFavorite(b), "fav_add");
            check(!ToggleFavorite(a), "fav_toggle_off");
            check(ToggleFavorite(a), "fav_toggle_on_again");
            int fi = FavoritesIdx();
            check(g_playlists[fi].tracks.size() == 2 &&
                  g_playlists[fi].tracks[0].path == b.path &&
                  g_playlists[fi].tracks[1].path == a.path, "fav_order");
            check(!AddTrackToPlaylist(fi, a), "fav_no_duplicate");
            RecordRecentPlay(a);
            RecordRecentPlay(b);
            RecordRecentPlay(a); // replay: back to top, still unique
            int ri = RecentIdx();
            check(g_playlists[ri].tracks.size() == 2 &&
                  g_playlists[ri].tracks[0].path == a.path &&
                  g_playlists[ri].tracks[1].path == b.path, "recent_unique_order");
            for (int n = 0; n < 55; n++)
                RecordRecentPlay(MakeTrack(args[i + 1] + "/song" +
                                           std::to_string(n) + ".mp3"));
            check(g_playlists[ri].tracks.size() == 50 &&
                  g_playlists[ri].tracks[0].path.find("song54") != std::string::npos,
                  "recent_cap_50");
            std::string beforeSort = g_playlists[ri].tracks[0].path;
            SortTracks(ri, SORT_TITLE_ASC);
            MoveTrack(ri, 0, 3);
            check(g_playlists[ri].tracks[0].path == beforeSort,
                  "recent_order_locked");
            LoadPlaylists(); // reload from disk
            fi = FavoritesIdx(); ri = RecentIdx();
            check(fi == 1 && ri == 2, "builtin_tab_order");
            check(g_playlists[fi].tracks.size() == 2 &&
                  g_playlists[fi].tracks[0].path == b.path, "fav_persisted");
            check(g_playlists[ri].tracks.size() == 50, "recent_persisted");
            check(FindPlaylist("Favorites") == fi &&
                  FindPlaylist("Recently played") == ri, "builtin_findable");
            ClearRecent();
            check(g_playlists[RecentIdx()].tracks.empty(), "recent_cleared");
            LoadPlaylists();
            check(g_playlists[RecentIdx()].tracks.empty(), "recent_clear_persisted");
            (void)c;
            printf("selftest-library=%s\n", ok ? "OK" : "FAIL");
            return ok ? 0 : 1;
        }
    }
    std::string screenshotPath;
    for (size_t i = 0; i + 1 < args.size(); i++)
        if (args[i] == "--screenshot") screenshotPath = args[i + 1];

    srand((unsigned)time(nullptr));
    g_iniPath = ConfigPath(argc > 0 ? argv[0] : "");
    LoadSettings();

    int winW = 960, winH = 640;
    for (size_t i = 0; i + 1 < args.size(); i++)
        if (args[i] == "--size") sscanf(args[i + 1].c_str(), "%dx%d", &winW, &winH);
    // FLAG_WINDOW_ALWAYS_RUN: keep the frame loop alive while minimized so
    // UpdateMusicStream keeps feeding the audio stream (without it, raylib
    // parks the loop on minimize and playback stalls).
    SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_HIGHDPI | FLAG_MSAA_4X_HINT |
                   FLAG_WINDOW_ALWAYS_RUN);
    InitWindow(winW, winH, APP_NAME);
    SetWindowMinSize(340, 560);
    SetTargetFPS(60);
    Vector2 dpi = GetWindowScaleDPI();
    g_scale = std::max(1.0f, dpi.x);
    SetAppIcon();
    InitAudioDevice();
    SetMasterVolume(1.0f);
    g_fontReg = LoadEmbeddedFont(FONT_REGULAR, (int)sizeof(FONT_REGULAR));
    g_fontBold = LoadEmbeddedFont(FONT_BOLD, (int)sizeof(FONT_BOLD));
#ifdef _WIN32
    // Media keys on Windows via a subclassed window proc (win_media.cpp).
    // Linux would need MPRIS - a lot of machinery for v1; keyboard
    // controls cover it there.
    InstallMediaKeys(GetWindowHandle(),
                     { [] { TogglePlay(); }, [] { PlayNext(true); }, [] { PlayPrev(); } });
#endif

    LoadPlaylists();
    std::vector<std::string> paths;
    for (auto& a : args)
        if (a.rfind("--", 0) != 0) paths.push_back(a);
    if (!paths.empty()) HandleDroppedPaths(paths, screenshotPath.empty());
    else {
        if (!g_folder.empty()) LoadFolder(g_folder);
        int saved = g_savedPlaylist.empty() ? 0 : FindPlaylist(g_savedPlaylist);
        SwitchPlaylist(saved >= 0 ? saved : 0);
        // Command-line files/folders above win over resume; with no
        // arguments, prepare the last song paused at its position.
        RestoreLastTrack();
    }
    bool demo = false;
    for (auto& a : args) if (a == "--demo-playlists") demo = true;
    if (demo && g_playlists[0].tracks.size() >= 3) {
        auto& all = g_playlists[0].tracks;
        Playlist rock{ "Night rock", false, {}, "" };
        Playlist pes{ "For PES", false, {}, "" };
        Playlist santai{ "Chill", false, {}, "" };
        for (size_t i = 0; i < all.size(); i++) {
            if (i < 5) rock.tracks.push_back(all[i]);
            if (i >= 2) pes.tracks.push_back(all[i]);
            if (i % 2 == 0) santai.tracks.push_back(all[i]);
        }
        g_playlists.push_back(rock);
        g_playlists.push_back(pes);
        g_playlists.push_back(santai);
        g_active = (int)g_playlists.size() - 3;
        RebuildView();
    }
    for (size_t i = 0; i + 1 < args.size(); i++) {
        if (args[i] == "--demo-modal") {
            g_modal = MODAL_CREATE;
            g_modalText = args[i + 1];
            g_menuTrack = -1;
        }
        if (args[i] == "--demo-caret") g_forceCaret = std::atoi(args[i + 1].c_str());
    }
    for (auto& a : args)
        if (a == "--demo-sort-menu") OpenSortMenu(ComputeLayout());
    for (auto& a : args)
        if (a == "--demo-shuffle-order") SortTracks(g_active, SORT_RANDOM);
    for (auto& a : args)
        if (a == "--demo-eq") g_eqOpen = true;
    for (auto& a : args)
        if ((a == "--demo-favorites" || a == "--demo-recent") &&
            g_playlists[0].tracks.size() >= 5) {
            auto& all = g_playlists[0].tracks;
            if (a == "--demo-favorites") {
                g_playlists[FavoritesIdx()].tracks = { all[0], all[2], all[4] };
                g_active = FavoritesIdx();
            } else {
                g_playlists[RecentIdx()].tracks = { all[1], all[0], all[3] };
                g_active = RecentIdx();
            }
            g_selected = -1;
            RebuildView();
        }
    for (auto& a : args)
        if (a == "--demo-track-menu" && g_playlists[0].tracks.size() >= 3) {
            // Screenshot proof: song already in "jfaijf" shows its
            // Add item dimmed; "Night rock" stays clickable.
            auto& all = g_playlists[0].tracks;
            Playlist jf{ "jfaijf", false, { all[0], all[1] }, "", PL_USER };
            Playlist rock{ "Night rock", false, { all[2] }, "", PL_USER };
            g_playlists.push_back(jf);
            g_playlists.push_back(rock);
            g_active = 0;
            RebuildView();
            OpenTrackMenu(0, { 560, 200 });
        }
    for (auto& a : args)
        if (a == "--demo-queue" && g_tracks.size() >= 3) {
            QueueAdd(g_tracks[1], g_active);
            QueueAdd(g_tracks[2], g_active);
            QueueAdd(g_tracks[0], g_active);
            g_queueOpen = true;
        }
    if (!screenshotPath.empty() && !g_tracks.empty() && !g_musicLoaded) {
        g_current = 0;
        g_playingPl = g_active;
        g_selected = 0;
        LoadCoverFor(g_tracks[0]);
        g_playing = true;
    }

    int frames = 0;
    double lastResumeSave = GetTime();
    while (!WindowShouldClose()) {
        // Persist the resume position every ~5s while playing (also
        // while minimized), so a crash/kill loses only a few seconds.
        if (g_musicLoaded && g_playing && !g_paused &&
            GetTime() - lastResumeSave >= 5.0) {
            lastResumeSave = GetTime();
            SavePlaybackState();
        }
        if (g_musicLoaded) {
            UpdateMusicStream(g_music);
            // Auto-next via the end detector (see EndPoll). Not while
            // the seek bar is being dragged: releasing it at the end
            // advances once instead of skipping track after track.
            double dt = std::clamp((double)GetFrameTime(), 0.001, 0.1);
            if (g_drag != DRAG_SEEK &&
                EndPoll(g_end, g_playing, g_paused,
                        IsMusicStreamPlaying(g_music), CursorSec(),
                        LengthSec(), dt))
                PlayNext(false);
        }
        if (IsWindowMinimized()) {
            // Music update + auto-next above already ran. Pump events so
            // media keys / restore / close still arrive, skip drawing, and
            // nap briefly so the minimized loop does not spin the CPU.
            // 10 ms keeps UpdateMusicStream fed well ahead of the buffer.
            PollInputEvents();
            WaitTime(0.01);
            continue;
        }
        HandleInput();
        BeginDrawing();
        DrawFrame();
        EndDrawing();
        if (!screenshotPath.empty() && ++frames >= 10) {
            TakeScreenshot(screenshotPath.c_str());
            break;
        }
    }

    SavePlaybackState();
    if (g_musicLoaded) UnloadMusicStream(g_music);
    FreeCover();
    UnloadFont(g_fontReg);
    UnloadFont(g_fontBold);
    CloseAudioDevice();
    CloseWindow();
    return 0;
}
