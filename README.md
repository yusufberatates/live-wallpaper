# Live Wallpaper

A small native app that plays a looping, muted video behind your desktop icons on Windows 10 and 11.

- **Single file.** `LiveWallpaper.exe` runs on its own: nothing to install, no runtimes or extra DLLs.
- **Seamless loop.** Frames are decoded on the GPU and shown in time with your display's refresh rate, so the loop from the last frame back to the first has no visible jump.
- **Uses almost no CPU or GPU when you can't see it.** Playback pauses automatically when a maximized or fullscreen app covers the screen, when the PC is locked, or when the display is off.
- **Light on memory.** A video larger than your screen (for example 4K on a 1080p monitor) is converted once to screen size and cached. This cuts RAM use by about 4×.

## Requirements

- Windows 10 version 1703 (Creators Update) or later, or Windows 11, 64-bit (x64)
- A GPU with Direct3D 11 support (feature level 10.0 or higher). Any GPU from the last ~12 years qualifies.
- On **"N" editions** of Windows (common in Europe), install Microsoft's free **Media Feature Pack** first, or video won't play.

## Getting started

1. Run `LiveWallpaper.exe`.
2. Windows may show **"Windows protected your PC"**, because the app isn't code-signed. Click **More info → Run anyway**.
3. Pick a video. It starts playing behind your desktop icons.

The app runs from the system tray. Your chosen video is remembered the next time you start it.

## Tray menu

Left- or right-click the tray icon:

| Item | What it does |
|---|---|
| **Choose video...** | Pick a different video |
| **Pause / Resume** | Stop or restart playback manually |
| **Pause when an app is maximized / fullscreen** | Auto-pause while you work or game (on by default) |
| **Start with Windows** | Launch automatically when you sign in |
| **Exit** | Close the app and restore your normal wallpaper |

You can also open a video directly: drag it onto `LiveWallpaper.exe`, or run `LiveWallpaper.exe "C:\path\to\video.mp4"`. If the app is already running, the running copy switches to the new video.

## Supported videos

Accepted files: `.mp4`, `.m4v`, `.mov`, `.wmv`, `.avi`, `.mkv`, `.webm`. Playback uses Windows' built-in Media Foundation decoders:

- **H.264 MP4** works on every PC. Use this format for the best compatibility.
- **HEVC (H.265), VP9 and AV1** may need the matching free or paid extension from the Microsoft Store.

If Windows can't decode a file, the app tells you and you can choose another one.

## Limitations

### Video length
- **There is no length limit.** The video is streamed from disk and only a few frames (about 0.1 s) are kept in memory, so a 1-hour video uses the same RAM as a 5-second one.
- **Long videos only cost more when they need converting**, which happens when they're larger than your screen or use a codec your GPU can't decode. Conversion time grows with the length, and so does the size of the cached copy:

  | Screen | Approx. cache size per minute of video |
  |---|---|
  | 1080p, 30 fps | ~70 MB |
  | 1080p, 60 fps | ~140 MB |
  | 1440p, 60 fps | ~250 MB |
  | 4K, 30 fps | ~280 MB |

- **The loop is only as seamless as the clip.** The app jumps from the last frame to the first without a pause, but if the first and last frames don't match you'll still see a cut. Use a clip made to loop.

### Resolution
- **The maximum resolution depends on your GPU's hardware decoder.** Most GPUs from the last several years decode H.264 up to 4K, and HEVC/VP9/AV1 up to 4K or 8K. If the GPU can't decode a file, the app tries to convert it. If that also fails, you get the "couldn't play that video" message.
- **Videos larger than your screen are scaled down automatically** with a one-time conversion: for example 4K on a 1080p screen, or anything with about 25% or more pixels than the screen.
- **Conversion produces H.264.** Windows' H.264 encoder generally tops out around 4096×2304, so on screens above 4K (5K or 8K monitors), a video that *needs* converting may fail. Use an H.264 or HEVC video your GPU can play directly.
- **Videos smaller than your screen are stretched up**, not converted, so a 720p video on a 1440p screen looks soft. For a sharp result, use a video at least as large as your screen.

### Aspect ratio and orientation
- **The video always fills the whole screen without black bars.** If the shape doesn't match your screen, the edges get cropped. A 21:9 video on a 16:9 screen loses its sides, and a portrait (phone) video loses most of its top and bottom.
- **Rotation metadata is ignored.** Phone videos that are stored sideways with a "rotate" flag may show up sideways. Rotate the video with an editor first, for example: `ffmpeg -i in.mp4 -c:v libx264 -an out.mp4`. A re-encode like this applies the rotation.

### Frame rate
- **The original frame rate is kept**, including variable frame rate. Frames are shown in time with your display's refresh, so a 60 fps video on a 60 Hz screen is perfectly smooth.
- **A video with more fps than your refresh rate** (for example 120 fps on a 60 Hz screen) can't show every frame, and it costs extra decoding work for nothing. 30 fps is a good balance between smoothness and power use.

### Color and picture
- **HDR videos aren't supported.** They're shown as standard dynamic range, so HDR (BT.2020 / PQ / HLG) clips look washed out or dull. Use an SDR version.
- **Transparency isn't supported.** Alpha channels in WebM, MOV or ProRes 4444 are ignored.

### Everything else
- **One video, one monitor.** The app plays only on the **primary monitor**, and the auto-pause check also looks only at that monitor. There are no playlists, slideshows or per-monitor videos.
- **No sound.** Audio is always muted, and it's dropped from converted copies.
- **A real GPU is required.** The app uses hardware Direct3D 11 (feature level 10.0 or higher). It may not work in virtual machines or over Remote Desktop sessions without GPU acceleration.
- **Unsigned.** Windows SmartScreen will warn on first run, and some antivirus programs may flag the app, because it is unsigned and can add itself to startup.

## Compatibility

### Windows versions
| Version | Status |
|---|---|
| Windows 11 (including 24H2 and later) | ✅ Supported. The app handles both the older and the new 24H2 desktop layouts. |
| Windows 10, 1703 or later | ✅ Supported |
| Windows 10 before 1703, Windows 8.1, 7 | ❌ Won't start: the app needs system features added in Windows 10 1703. |
| 32-bit Windows | ❌ The exe is 64-bit only. |
| Windows 11 on ARM (Snapdragon) | ⚠️ Should run through Windows' built-in x64 emulation. Not tested. |
| Windows 10 on ARM | ❌ Can't run 64-bit x86 apps. |
| Windows "N" editions | ⚠️ Install the Media Feature Pack first. |
| Windows Server, virtual machines, Remote Desktop | ⚠️ Needs hardware GPU acceleration. Without it the app won't start playback, and over RDP playback may be choppy. |

### Hardware
- **GPUs: NVIDIA, AMD and Intel all work.** Decoding and scaling run on the GPU through standard Windows APIs, with no vendor-specific code. Keep your graphics driver up to date. If the driver crashes or updates while the app is running, playback restarts by itself after about 2 seconds.
- **Laptops with two GPUs** (integrated plus dedicated): the app uses the GPU Windows picks by default, usually the power-saving one. You can change this under Settings → System → Display → Graphics → add `LiveWallpaper.exe` → choose *Power saving* or *High performance*.
- **High refresh-rate monitors (120/144/240 Hz):** supported. The app measures the real refresh rate and times frames to it. G-Sync and FreeSync don't apply, because the desktop isn't a fullscreen game, but playback stays smooth.
- **DPI scaling (125%, 150% and so on):** supported. The video always uses the monitor's real pixel resolution.
- **Portrait (rotated) monitors:** work, but a landscape video gets heavily cropped. Use a portrait video for a rotated primary monitor.
- **Multiple monitors:** the video plays only on the **primary** monitor, and other monitors keep their normal wallpaper. The app follows changes to resolution or primary monitor and adding or removing monitors automatically.
- **Windows HDR turned on:** works, but the video is shown as SDR inside the HDR desktop. Its brightness follows the *SDR content brightness* slider in Settings → Display → HDR.
- **Sleep, hibernate, lock and screen off:** playback pauses during these and resumes on its own.

### Conflicts with other apps

| Software | What happens | What to do |
|---|---|---|
| **Other live-wallpaper apps** (Wallpaper Engine, Lively Wallpaper, RainWallpaper, DisplayFusion animated wallpapers, …) | They use the same hidden desktop layer, so only one wins. You may see the wrong wallpaper, flicker, or a black desktop. | Run only one live-wallpaper app at a time. |
| **Desktop organizers** (Stardock Fences and similar) | Usually fine, because they sit on top of the icons. Some modes can cover or replace the desktop background. | If the video disappears, turn off the organizer's background or "desktop page" features. |
| **Rainmeter and desktop widgets** | Work. Widgets set to "On desktop" appear on top of the video. | — |
| **Taskbar or Start menu mods** (ExplorerPatcher, StartAllBack, Start11, Windhawk, …) | Usually fine, because Explorer still runs the desktop. Mods that change how the desktop window works may break embedding. | If the video disappears after installing a mod, disable that mod's desktop-related options. |
| **Shell replacements** (Cairo Desktop, BB4Win, …) | ❌ Not supported. The app needs Windows Explorer's desktop. | — |
| **Windows wallpaper slideshow / Windows Spotlight** | The video covers it. Your normal wallpaper comes back when you exit the app. | You may want to turn the slideshow off so it doesn't keep working in the background. |
| **Explorer restarts** (crash, "Restart Explorer", some installers) | The app detects this and reattaches by itself. | If it doesn't, choose **Exit** from the tray menu and start the app again. |
| **Games** | Exclusive and borderless fullscreen games pause the video automatically, so no performance impact. **Windowed** games that don't cover the screen don't pause it. | Pause from the tray menu while gaming in a window, or maximize the game window. |
| **Maximized windows on a secondary monitor** | Don't pause the video. Only the focused window on the primary monitor counts. | — |
| **Screen recording / streaming** (OBS, Xbox Game Bar, Snipping Tool) | Display capture records the moving wallpaper too. | Use window capture, or pause the wallpaper while recording. |
| **Other apps using the GPU video engine** (OBS recording with NVENC, video editors, browsers playing video) | Playback shares the GPU decoder and works normally. A one-time conversion may be slower or fail while the encoder is busy. | Let the conversion finish before starting heavy encoding, or try again later. |
| **OneDrive / cloud folders** | If the video is "online-only", it has to download first. Offline, it can't play, and the file picker appears. | Right-click the video → **Always keep on this device**. |
| **Antivirus / SmartScreen** | May warn about or quarantine the unsigned exe. | Allow it, or build it yourself from source. |
| **Several Windows users on one PC** | Each user has their own settings and can run their own copy. | — |
| **Windows Energy Saver / Battery Saver** | The app doesn't react to it. It keeps playing unless something covers the desktop. | Pause from the tray on battery if you need maximum battery life. |

## Troubleshooting

### "Windows protected your PC" when starting the app
This happens because the app isn't code-signed. Click **More info → Run anyway**. If you downloaded the file, you can also right-click `LiveWallpaper.exe` → **Properties** → tick **Unblock** → **OK**.

### Antivirus blocks or deletes the exe
Unsigned apps that add themselves to startup sometimes trigger warnings. Restore the file from quarantine and add it as an exception in your antivirus. If you'd rather check it yourself, build it from source (see below).

### "Windows couldn't play that video. Try an .mp4 (H.264 or HEVC) file."
Windows has no decoder for this video. The app opens the file picker so you can choose another one.
- Convert the video to **H.264 MP4**, for example with HandBrake ("Fast 1080p30" preset) or ffmpeg: `ffmpeg -i input.mkv -c:v libx264 -an output.mp4`
- For **HEVC/H.265**, install the *HEVC Video Extensions* from the Microsoft Store. For **VP9** or **AV1**, install the *VP9 Video Extensions* or *AV1 Video Extension*.
- On a **Windows "N" edition**, install the **Media Feature Pack** (Settings → Apps → Optional features → Add a feature → "Media Feature Pack"), then restart.
- Make sure the file isn't damaged: does it play in the Windows *Media Player* / *Films & TV* app?

### Tray tip says "optimizing video for your screen..."
This is normal, not an error. The video is larger than your screen, or your GPU can't decode it directly, so the app is making a smaller copy once. Depending on the video's length this can take from a few seconds to a few minutes. The copy is saved in `%LOCALAPPDATA%\LiveWallpaper\cache`, so later starts are instant.

### The file picker opens every time the app starts
The video you chose earlier was moved, renamed or deleted, or is on a drive that isn't connected (USB stick, network share). Choose the video again, or keep it in a permanent location such as your *Videos* folder.

### The wallpaper is black, frozen or not showing
- **Auto-pause may be active.** The video pauses while a maximized or fullscreen window is focused on the primary monitor. Minimize it or click the desktop. To keep the video playing all the time, untick **Pause when an app is maximized / fullscreen** in the tray menu.
- Check that you didn't choose **Pause** in the tray menu. If you did, choose **Resume**.
- **After a graphics driver update or GPU reset**, the app restarts playback by itself within a couple of seconds.
- **After Explorer crashes or restarts**, the app reattaches by itself. If it doesn't, choose **Exit** from the tray menu and start the app again.
- **Third-party desktop tools** (other wallpaper engines, desktop customizers, "Fences"-style apps) can cover or replace the desktop layer. Close them and try again.

### The video only shows on one monitor
This is expected. The app only plays on the **primary monitor**. To change which screen is primary, go to Settings → System → Display, select the monitor and tick **Make this my main display**.

### Nothing happens when I start the exe a second time
Only one copy runs at a time. Starting it again opens **Choose video...** in the copy that's already running. Look for its icon in the tray, which may be hidden under the **^** arrow next to the clock.

### The tray icon is missing
Click the **^** arrow next to the clock. To keep the icon visible, go to Settings → Personalization → Taskbar → *Other system tray icons* and turn **Live Wallpaper** on.

### It no longer starts with Windows
The startup entry points to where the exe was when you enabled it. If you moved `LiveWallpaper.exe`, open the tray menu and turn **Start with Windows** off and back on. Also check Task Manager → **Startup apps**, where it may have been disabled.

### High CPU, GPU or battery use
- Use a video at or below your screen's resolution and frame rate. A 30 fps video uses about half the power of a 60 fps one.
- Keep **Pause when an app is maximized / fullscreen** turned on.
- On laptops, make sure Windows uses your dedicated GPU for the app if you prefer smoothness, or the integrated GPU if you prefer battery life: Settings → System → Display → Graphics.

### The cache folder is taking up space
Copies of earlier videos are removed automatically once a new video plays. You can safely delete `%LOCALAPPDATA%\LiveWallpaper\cache` at any time while the app is closed.

### Build error: "Visual Studio C++ tools not found"
Install **Visual Studio** or the **Build Tools for Visual Studio** with the **Desktop development with C++** workload, then run `build.bat` again.

## Where things are stored

- Settings: `HKEY_CURRENT_USER\Software\LiveWallpaper`
- Startup entry, only when "Start with Windows" is on: `HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run`
- Resized-video cache: `%LOCALAPPDATA%\LiveWallpaper\cache`

### Uninstall

1. Turn off **Start with Windows** in the tray menu, then choose **Exit**.
2. Delete `LiveWallpaper.exe` and the `%LOCALAPPDATA%\LiveWallpaper` folder.
3. Optional: delete the `HKEY_CURRENT_USER\Software\LiveWallpaper` registry key.

## Building from source

You need Visual Studio, or the Visual Studio Build Tools, with the **Desktop development with C++** workload. Then run:

```
build.bat
```

This compiles `LiveWallpaper.cpp`, plus the icon from `app.rc` / `app.ico`, into `LiveWallpaper.exe`. The C runtime is linked statically (`/MT`), so the result is a single file you can share.

For debugging, build with `/DLW_TRACE` to log playback timing to `%TEMP%\LiveWallpaper.log`.
