# Sonanta

**An ultra-light MP3 player for Windows and Linux. One small native
binary per platform — about 1.3 MB on Windows — with a UI that doesn't look
like 2005.**

No account. No internet. No telemetry. No Electron, no WebView, no
framework runtime. Sonanta is native C++ on
[raylib](https://www.raylib.com) (OpenGL + miniaudio MP3 streaming).
On Windows, pick the portable single `.exe` or the small installer;
either way, drop in a folder of music and you're done.

> The name comes from Latin *sonus* — sound.

![Sonanta playing a playlist](assets/screenshot.png)

## Why another music player?

Most "lightweight" players are either tiny with a dated interface, or
pretty and hundreds of megabytes. Sonanta refuses that trade:

| | Sonanta |
|---|---|
| Download | **one file: ~1.3 MB Windows portable, ~1.9 MB Linux** |
| Memory | **under 50 MB RAM** measured on a Dell Latitude 7490 (Windows 11, 124-song library) — a real measurement on that machine, not a promise for every system |
| Install | optional on Windows (portable `.exe` or per-user installer, no admin); none on Linux |
| Platforms | Windows 10/11 and Linux (same app, same look) |
| Formats | MP3 only, on purpose |
| Internet | never |
| UI | flat black-and-bone, English interface; cover + controls left, playlist tabs + songs right |

Shrink the window and the playlist disappears, leaving a mini player.

## Features

- Drag & drop MP3 files or a whole folder (scanned recursively)
- Title, artist and cover art read from ID3 tags
- **Multiple playlists** as tabs above the song list: hit **+ New** to
  create one, right-click a tab to rename or delete it. Playlists are
  standard `.m3u8` files in the config folder's `playlists` subfolder,
  so other players can open them too. **All songs** (from
  your last folder), **Favorites** and **Recently played** are always
  there, before your own playlists
- **Favorites**: tap the heart on a song row to favorite it (filled
  heart = favorite). Favorites keep the order you added them and can
  be drag-reordered like any playlist
- **Recently played**: the last 50 songs you actually played, newest
  first, remembered between sessions. Its order is chronological —
  no dragging or sorting — and right-clicking its tab clears it
- Add a song to a playlist with the **+** button on its row (or
  right-click); drop MP3 files onto a playlist tab's song list to add
  them there. Duplicates are refused
- **Reorder songs** by dragging a song row anywhere (a plain click
  still plays it), or select a song and use
  `Alt+↑`/`Alt+↓`. The order is saved automatically — including for
  All songs. `Delete` removes the selected song from a playlist
  (never from disk); songs whose files have vanished are dimmed and
  skipped
- **Sort the playlist** with the **Sort** button: title, artist,
  duration, file date (newest/oldest), file size, or **Shuffle
  order** (shuffle the order itself, permanently). Sorting rewrites and saves the playlist order, just like dragging;
  you can still drag songs around afterwards
- **Play queue**: right-click a song (or use its **+** menu)
  and pick **Play next** to queue it next — duplicates allowed.
  The **Queue** button shows the queue: reorder with the up/down
  arrows, remove songs, or clear it. Queued songs play in order before
  playback continues with the playlist (from the last queued song if it
  is in the playlist, otherwise from where you were before the queue).
  Repeat-one never consumes the queue; shuffle resumes after it. The
  queue is session-only and empties when Sonanta closes
- Search/filter the playlist as you type
- Play/pause, next/previous, seek by click or drag, volume
- **5-band equalizer** (60 Hz – 14 kHz, ±12 dB per band) behind the
  **EQ** button, with Flat / Bass / Rock / Vocal / Treble presets —
  drag a slider and it becomes Custom. Presets are gentle and partly
  cut-based so switching preset changes the character, not the
  volume; a soft limiter catches peaks instead of a heavy preamp.
  Settings are remembered; Flat is the
  default and changes nothing
- Shuffle (the shuffle icon beside Previous — bright with a dot under
  it means on, dim means off) and repeat (off / all / one)
- Keyboard: `Space` play-pause, `←`/`→` seek ±5s, `↑`/`↓` volume,
  `N`/`P` next/previous, `Ctrl+O` open folder, `Ctrl+F` search
- Media keys on Windows, even when Sonanta isn't focused
- **Resumes where you left off**: reopen Sonanta and your last song is
  sitting there paused at the exact position (cover, seek bar and all)
  — press Play to continue. The position is saved every few seconds
  while playing, so even a crash loses almost nothing. Opening an MP3
  or folder from your file manager takes over instead, as you'd expect
- Remembers your last folder, playlist, volume, shuffle and repeat in
  the per-OS
  config folder (`%APPDATA%\Sonanta` on Windows, `~/.config/sonanta`
  on Linux) — or in a `sonanta.ini` beside
  the executable if you put one there (portable mode)
- Opening an MP3 with Sonanta from your file manager just works
- DPI-aware rendering, embedded font, no assets to ship alongside

Deliberately **not** included, to stay this small: streaming, online
lyrics, skins, visualizer, library database, accounts.

## Download

Grab your platform's file from the [Releases](../../releases) page:

- **Windows, portable:** `sonanta.exe` — one file, no install, run it
  from anywhere. No shortcuts, no file association, nothing to
  uninstall (delete the file and it's gone).
- **Windows, installer:** `Sonanta-Setup.exe` — installs per-user to
  `%LOCALAPPDATA%\Programs\Sonanta` (no administrator rights needed),
  adds a Start Menu shortcut (Desktop shortcut optional), an
  uninstaller in *Settings → Apps*, and registers Sonanta for `.mp3`
  files so it shows up in **Open with** and **Default apps**.

  The installer cannot make Sonanta your default MP3 player for you —
  Windows 11 deliberately reserves that choice for the user. To pick
  it yourself: **Settings → Apps → Default apps → Sonanta → `.mp3` →
  Sonanta**, or right-click any MP3 → **Open with → Choose another
  app → Sonanta → Always**.

  Both Windows files are unsigned, so SmartScreen may warn about an
  unknown publisher on first run: **More info → Run anyway** if you
  trust the source, or build it yourself below. Uninstalling keeps
  your settings (`%APPDATA%\Sonanta`) unless you tell it not to.
- **Linux:** `sonanta-linux` — `chmod +x sonanta-linux && ./sonanta-linux`.
  Needs X11 and
  OpenGL 3.3, present on any normal desktop.

## Build from source

Requires CMake 3.20+ and a C/C++ compiler. raylib is fetched pinned at
configure time; everything else is in this repo.

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
```

On Linux you also need the usual X11/OpenGL/ALSA development packages
(see `.github/workflows/build.yml` for the exact list). GitHub Actions
builds both platforms on every push and publishes them to Releases
for `v*` tags.

The Windows installer is an [NSIS](https://nsis.sourceforge.io) script
at `packaging/windows/sonanta.nsi`. With NSIS installed, build it from
the repository root after building `sonanta.exe`:

```powershell
makensis -NOCD /DEXE_PATH=build/Release/sonanta.exe /DOUTFILE=build/Sonanta-Setup.exe packaging/windows/sonanta.nsi
```

## Design

Flat colours only, no gradients. **Hitam × Tulang** (black × bone):
black `#0A0A0A` background, charcoal `#141414`/`#1E1E1E` panels, and
bone `#EDE6DA` for text, the play button, the seek bar, and the active
playlist tab and song. Nothing else gets colour — your album covers
provide it.

## Licence

MIT — see [LICENSE](LICENSE). Bundled/fetched components are credited in
[NOTICE](NOTICE).

*Sonanta by DCY.*
