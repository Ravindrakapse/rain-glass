<p align="center"><img src="docs/icon.png" width="96" alt="Rain Glass icon"></p>

<h1 align="center">Rain Glass</h1>

<p align="center">
Press a key and your whole screen becomes a rainy window.<br>
Your apps stay visible and usable behind fogged glass, with real water drops running down it.<br>
<b>macOS</b> · <b>Windows</b> · <b>Linux (GNOME)</b>
</p>

<p align="center">
  <a href="docs/desk-demo.mp4"><img src="docs/desk-demo.webp" width="540" alt="Rain Glass running on a laptop and an external monitor"></a><br>
  <sub>Recorded on a MacBook and an external monitor, then placed into a desk scene. <a href="docs/desk-demo.mp4">Watch the MP4</a> · <a href="docs/screens-demo.mp4">see both screens up close</a></sub>
</p>

## What it does

Rain Glass puts a click-through pane of "glass" over every display. Behind it, everything keeps running: you can type, click, scroll and watch video as usual.

- **Fogged glass.** What's behind is softly out of focus, with a veiling haze that lifts dark areas to grey and leaves white pages readable.
- **Drops that behave like water.** They land at random and cling to the glass until they're heavy enough to break loose. Then they run down with a stick-slip motion, merging with the drops in their path and speeding up as they grow.
- **Every drop is a tiny lens.** It flips and shrinks what's behind it, has a dark rim where light reflects inside the drop, a bright spot of focused light near the bottom, and a small glint.
- **Wet streaks.** A running drop wipes the fog away, so you see sharp text through the streak it leaves. Streaks thin out and break up as they dry, and small beads are left behind.
- **Condensation.** Fine mist specks cover the glass, and running drops wipe them off.
- **Sound (optional).** Procedural rain on glass and distant thunder, generated live with no audio files. On macOS you can use your own recording instead.

How much it rains is matched to real rain on a window: about 25–30 drops and 25 streaks on a laptop screen, not a storm of particles.

## Download

Ready-made builds are on the [Releases](../../releases) page:

| | |
|---|---|
| **macOS 14+** (Apple Silicon or Intel) | `RainGlass-macOS.zip` → unzip, move **Rain Glass.app** to Applications |
| **Windows 10 (2004+) / 11** | `RainGlass-Windows.zip` → unzip and run **RainGlass.exe** (single file, nothing to install) |
| **Linux, GNOME 45+** (Ubuntu 24.04+, Fedora 39+, Debian 13+) | `RainGlass-Linux-GNOME.zip` → `gnome-extensions install RainGlass-Linux-GNOME.zip`, log out and back in, then `gnome-extensions enable rain-glass@ravindrakapse.github.io` |

Neither build is signed by a registered developer, so the first launch needs one extra step:
- **macOS:** open the app once; macOS blocks it. Then go to **System Settings → Privacy & Security**, scroll down and click **Open Anyway**. Or run `xattr -dr com.apple.quarantine "/Applications/Rain Glass.app"` in Terminal.
- **Windows:** SmartScreen → **More info** → **Run anyway**.

You can also build either app yourself (see [Build from source](#build-from-source)).

## Use

| | macOS | Windows | Linux (GNOME) |
|---|---|---|---|
| Rain on / off | **⌃⌥R** (Control-Option-R) | **Ctrl+Alt+R** | **Ctrl+Alt+R** |
| Settings | cloud icon in the menu bar | rain icon in the tray (double-click toggles) | rain icon in the top bar |
| Other hotkeys | ⌥⌘R, ⌃⌘R, ⌃⌥⌘W, F5 | Ctrl+Alt+W, Ctrl+Shift+R, F9 | any: `gsettings set org.gnome.shell.extensions.rain-glass toggle-rain "['<Super>r']"` |

Both menus have the same settings:
- **Rain:** Drizzle, Rain or Downpour.
- **Glass Fog:** Clear, Light, Medium or Heavy.
- **Sound:** rain and distant thunder, with three volume levels.
- **Performance:** Cool (30 fps, the default) or Smooth (60 fps).
- **Displays:** cover external displays too, or only the main one.
- **Start at login.**

**macOS permission:** the first time you turn the rain on, macOS asks for **Screen Recording** access. Rain Glass needs it to draw your apps behind the glass. The image only goes back to your own display; nothing is saved or sent anywhere. Turn it on under System Settings → Privacy & Security → Screen & System Audio Recording, then reopen the app.

**Windows** needs no permission. The overlay hides itself from screen capture (`WDA_EXCLUDEFROMCAPTURE`), so Rain Glass sees only what's behind it, and screen recorders and screenshots also leave the glass out.

**Linux** needs no permission either. On GNOME, Rain Glass is a Shell extension, so the rain is drawn by the desktop itself, on Wayland and X11, across all monitors.

## How it works

```
 screen capture ──► GPU ──────────────────────────────────────────────► click-through overlay
 (minus the glass)   │                                                    (above all windows)
                     ├─ blurred copy of the screen ─────────┐
 rain simulation ──► ├─ drop height field   (metaballs)     ├─► composite: fog + streaks + lens-shaded drops
 (CPU, ~150 drops)   ├─ condensation field  (wiped by runs) │
                     └─ wet-streak field    (dries slowly) ─┘
```

1. **Capture.** The screen is captured with the overlay itself excluded:
   - macOS uses ScreenCaptureKit, with Rain Glass's own windows left out of the stream.
   - Windows uses Desktop Duplication, with the overlay window marked `WDA_EXCLUDEFROMCAPTURE`.
2. **Simulation** (CPU). Drops are tracked in points, so they're the same physical size on Retina and standard displays.
   - Drops that touch merge, preserving the area of both. A spatial grid finds touching pairs quickly.
   - Running drops lose water to the streaks and beads they leave behind.
   - Resting drops slowly evaporate.
3. **Water fields** (GPU, 16-bit float textures at screen resolution):
   - Each drop is drawn as a metaball shape plus a spherical-cap height, so touching drops blend into one blob.
   - Condensation and wet streaks are kept from frame to frame and fade over time.
4. **Composite.**
   - The drop's surface normal comes from the slope of the height field. Refraction samples the screen at −normal × (base + k·radius), which flips the image the way a real drop does.
   - Rims darken, a caustic forms in the lower half, and a glint is added.
   - Streaks show the sharp screen through a clear film with a darker meniscus along the edges.

The same simulation and shaders exist three times: Swift + Metal for macOS ([macos/Sources](macos/Sources)), C++ + Direct3D 11 + HLSL for Windows ([windows/src](windows/src)), and JavaScript + GLSL for Linux ([linux/](linux/rain-glass@ravindrakapse.github.io)).

**Why Linux is an extension, not an app.** On Wayland, which most Linux desktops now use, an ordinary app can't read the screen behind it or float above every window. A GNOME Shell extension runs inside the compositor instead, which has three effects:
- The rain shader is applied to the desktop as GNOME draws it, so there's no screen capture, no permission prompt and no lag.
- Input is untouched, because the extension only changes how the desktop is drawn.
- Wet streaks are kept as segments rather than a texture; that's the one difference from the macOS and Windows versions.

### Performance

Measured on a MacBook Air (M1) at 2880×1800, with system power read from the battery controller:

| | System power |
|---|---|
| Rain off | ≈ 7.7 W |
| Rain on, 30 fps (default) | ≈ 9.5 W (**+1.9 W**) |
| Rain on, 60 fps | ≈ +3 W |

Three things keep the cost down:
- **Opaque once faded in.** The glass becomes opaque after its fade-in, so the window server doesn't blend everything underneath it.
- **30 fps rain, instant updates.** The rain animates at 30 fps, but the glass redraws immediately when the screen changes, so switching tabs still feels instant.
- **Capture only on change.** When the screen is still, capture drops to about 6 fps.

## Tuning

Every look and rain parameter can be changed without rebuilding. Put a JSON file here:
- macOS: `~/Library/Application Support/RainGlass/tuning.json`
- Windows: `%APPDATA%\RainGlass\tuning.json`
- Linux: `~/.config/rain-glass/tuning.json`

It's read each time the rain turns on:

```json
{ "spawnRate": 2.2, "maxR": 16, "slideChance": 0.03, "trailWidth": 0.6,
  "fog": 0.26, "blurPx": 20, "bodyGain": 0.55, "glow": 1.1, "mistRate": 200, "fps": 30 }
```

All keys are listed in `Tuning.apply` ([macOS](macos/Sources/Settings.swift)) and `ApplyTuning` ([Windows](windows/src/common.cpp)). Logs are written to `~/Library/Logs/RainGlass.log` and `%APPDATA%\RainGlass\RainGlass.log`.

## Build from source

**macOS** needs only the Xcode Command Line Tools (no Xcode). The shaders compile at runtime.

```bash
./macos/build.sh            # -> macos/build/Rain Glass.app
./macos/build.sh install    # also copies it to ~/Applications and launches it
```

The local build is ad-hoc signed, so macOS treats every rebuild as a new app. After rebuilding, reset the permission with `tccutil reset ScreenCapture local.rainglass.RainGlass` and allow it again.

**Windows**, with Visual Studio 2022 or the Build Tools:

```bat
cmake -S windows -B windows/build -A x64
cmake --build windows/build --config Release
```

To cross-compile from macOS or Linux, run `brew install mingw-w64`, then `./windows/build-mingw.sh`.

**Linux (GNOME)** needs no build step:

```bash
./linux/install.sh      # copies the extension to ~/.local/share/gnome-shell/extensions
# log out and back in (Wayland), then:
gnome-extensions enable rain-glass@ravindrakapse.github.io
```

**Offline render test.** Both apps can render the effect onto a still image, with no capture and no permissions. CI uses this to check the Windows renderer with the WARP software rasterizer:

```bash
"macos/build/Rain Glass.app/Contents/MacOS/RainGlass" --render-test tests/test-desktop.png out.png --seconds 15
RainGlass.exe --render-test tests\test-desktop.png out.png --seconds 15 --warp
```

## Project layout

```
macos/     Swift + Metal + ScreenCaptureKit app (menu bar)
windows/   C++17 + Direct3D 11 + Desktop Duplication app (tray)
linux/     GNOME Shell extension (GJS + GLSL), with install script
docs/      demo videos and images used in this README
tests/     test desktop image for the offline renderer
.github/   CI: builds all three, runs the Windows render test and a headless GNOME Shell self-test, publishes releases on v* tags
```

## Notes

- **Protected video shows black.** Video that blocks screen capture (Netflix, Apple TV+ and similar) shows black behind the glass, as it would in any screen recorder.
- **Slight lag.** What you see through the glass is about one frame (≈16–33 ms) behind the real screen. The mouse pointer is always live.
- **Linux: GNOME only for now.** Other desktops (KDE Plasma, Hyprland, Sway, XFCE) would each need their own plugin; KDE is the most likely next one. Full-screen games and video lose GNOME's direct-scanout optimisation while the rain is on.
- **Windows status.** The Windows build compiles in CI, and its renderer is checked there in software. The live overlay hasn't been run on Windows hardware yet. Please [open an issue](../../issues) with your `RainGlass.log` if something looks wrong.
