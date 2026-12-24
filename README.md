# Clipline

Save the last moments of your screen with one key. Clipline records quietly in the background, keeps the last minutes in memory and writes a clip only when you press the hotkey – like a replay buffer, but small, fast and free.

- **Runs in the background.** Starts with your computer, sits in the tray and uses the graphics card to record (NVIDIA, AMD, Intel, Apple). Each graphics encoder has to pass a short test encode first; if none works, the processor records. About 5 % of one CPU core at 1080p60 on a typical PC.
- **Works on weak PCs too.** *Economy* records at most 720p with 30 fps and a low bitrate, for laptops with integrated graphics and older PCs. Clipline measures what your PC can do on first start and suggests Economy when it is needed; if recording can't keep up, it tells you instead of saving choppy clips.
- **Clips from memory.** The last 10 s to 10 min are kept in RAM, nothing touches your disk until you save. The setup shows you the estimated RAM use before you start.
- **One key.** `F9` (configurable, also works while you hold Shift, Ctrl or Alt) saves the clip as an MP4 in your folder, with system sound and optionally your microphone.
- **As many clip buttons as you like.** Add more under the first one ("+"): each has its own key, clip length, resolution, frame rate and quality – e.g. 30 s in full quality on one key and 5 min in 720p on another.
- **Clip gallery.** Open Clipline to see all clips with previews – one click plays a clip. Right-click → *Shrink for Discord* converts a clip to 10, 50 or 500 MB and puts it on the clipboard.
- **Updates.** Settings → General: check for updates, or let them install automatically.
- **Looks like your system.** On Windows like a Windows 11 app (Qt style windows11, Segoe UI Variable, Windows 11 shapes), on Linux like a GNOME app (libadwaita colours, flat buttons, cards). Settings → Look → Style: Automatic, Windows 11, GNOME, **Classic (old design)**, Minimal or Acrylic – switches instantly.
- **12 languages**: Deutsch, English, Español, Français, Italiano, Português, Nederlands, Polski, Türkçe, Русский, 日本語, 中文.
- **Your way.** Clips folder anywhere, clip length slider with live RAM estimate, resolution from native down to 360p with a pixel preview, frame rate, quality, your own hotkey, accent colour, dark or light – all set on first start and changeable later.

## Download

Get the latest build from the [Releases page](../../releases/latest):

| Platform | File |
| --- | --- |
| Windows installer | `Clipline-windows-x64-setup.exe` |
| Windows portable | `Clipline-windows-x64.zip` |
| Linux (Debian / Ubuntu) | `clipline_amd64.deb` – `sudo apt install ./clipline_amd64.deb` |
| Linux (Arch) | `clipline-x86_64.pkg.tar.zst` – `sudo pacman -U clipline-x86_64.pkg.tar.zst` |
| Linux (any, tar.gz) | `clipline-linux-x86_64.tar.gz` – needs Qt 6 and ffmpeg |
| macOS Apple Silicon | `Clipline-macos-apple-silicon.dmg` |
| macOS Intel | `Clipline-macos-intel.dmg` |

### Platform notes

- **Windows:** full support – screen via Desktop Duplication, system sound via WASAPI loopback.
- **Linux:** X11 and Wayland, works with ffmpeg 9. System sound via PulseAudio/PipeWire. On Wayland the screen is captured through the desktop portal (asks once), and the clip keys work everywhere: on Hyprland and Sway Clipline registers them itself, on KDE Plasma and GNOME 48+ through the desktop's shortcut portal (asks once). On other compositors bind `clipline --save` (or `clipline --save 2` for clip button 2) to a key – or, in KDE/GNOME, the *Save clip* action of Clipline (System Settings → Shortcuts → Add Application → Clipline). The tar.gz version creates its own menu entry (`~/.local/share/applications/win.mert.Clipline.desktop`) on first start, the desktop needs it to know Clipline. If something doesn't work, the log is in `~/.local/share/WSoftware/Clipline/clipline.log`. Notifications and sounds use the desktop's notification service, so they also work without a tray.
- **macOS:** allow *Screen Recording* in System Settings → Privacy on first start. macOS does not allow recording system sound without a virtual audio device (e.g. BlackHole, selectable as microphone). Builds are not notarized: right-click → Open the first time.

## Weak PC or integrated graphics

If Clipline doesn't record properly (choppy clips, "can't keep up", clips missing):

1. Settings → Clip keys → **Performance: Economy** (720p, 30 fps). Clipline suggests this itself on weak PCs.
2. Settings → Clip keys → **Encoder**: try *Graphics card*, then *Processor*. The line below shows what is in use.
3. Lower the clip length or the resolution of a clip button if it still isn't enough.

If it still doesn't work, send the log (`%LOCALAPPDATA%\WSoftware\Clipline\clipline.log` on Windows, `~/.local/share/WSoftware/Clipline/clipline.log` on Linux) together with the CPU and graphics model. The lines starting with `encoders:` and `record:` show which encoders were tested, why one failed and how many frames per second actually arrive.

## Command line

| Command | Effect |
| --- | --- |
| `clipline` | Start, or show the gallery if already running |
| `clipline --background` | Start in the tray only (used by autostart) |
| `clipline --save` | Save a clip in the running instance |
| `clipline --save 2` | Save a clip with clip button 2 (3, 4, …) |

## Build from source

Requires Qt 6.4+ (Widgets, Network), CMake 3.21+, a C++17 compiler and `ffmpeg` (next to the executable or on `PATH`). On Linux also libX11.

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

On Windows, `build.bat` builds and creates the portable zip. Release packages for all platforms are built by GitHub Actions when a `v*` tag is pushed.

## Credits

Linux fixes in 1.11 (ffmpeg 9, KDE shortcuts, 75/90/100 fps, `tools/selftest.sh`) come from the fork [Linclip](https://github.com/DerGamer1313/linclip) by DerGamer1313, thanks. Details in `NOTICE`.

## Photo credits

Quality preview photos (bundled in the app, from Wikimedia Commons): *Baltimore Oriole chicks in NY* – Juliancolton, public domain · *Eisvogel kingfisher* – Frank-2.0, CC0 · *Erinaceus roumanicus* – George Chernilevsky, public domain.

## License

Apache License 2.0 for the Clipline source code. Release packages bundle [FFmpeg](https://ffmpeg.org) (GPL build) and [Qt](https://www.qt.io) (LGPLv3), which keep their own licenses.
