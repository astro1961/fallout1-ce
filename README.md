# Fallout Community Edition

> **Modification Notice (Sustainable Use License 1.0):** This repository is a modified, non-commercial fork of [alexbatalov/fallout1-ce](https://github.com/alexbatalov/fallout1-ce). All original licensing and copyright notices remain intact in [LICENSE.md](LICENSE.md). No copyrighted Fallout game data or assets are included — you must supply your own legally owned copy of Fallout.

Fallout Community Edition is a fully working re-implementation of Fallout, with the same original gameplay, engine bugfixes, and modern quality-of-life, rendering, and performance improvements across desktop and mobile platforms.

There is also [Fallout 2 Community Edition](https://github.com/alexbatalov/fallout2-ce).

## Fork Changes & Fixes (vs. Upstream)

### Graphics, Lighting & GPU Shaders
- **Zero-dependency OpenGL 3.3 Core GPU shader backend** (`GPU_SHADERS=1`) loaded dynamically via `SDL_GL_GetProcAddress` (no GLEW/GLAD/libGL link dependency) with transparent automatic fallback to `SDL_Renderer`:
  - Native display-resolution edge-directed sub-pixel upscaling + clamped **AMD FidelityFX CAS** sharpening (auto-faded in smooth shadows to prevent banding).
  - Pixel-class alpha isolation keeping UI, text, outlines, and cursors razor-sharp with zero bleed from map pixels.
  - **4-pass separable GPU Gaussian Bloom** for emissive lights (fire, monitors, plasma, alarms), fade-aware via `uFadeScale`.
  - Subtle **ACES Filmic tone mapping** (`FILMIC_TONEMAP=1`), atmospheric map vignette (`VIGNETTE=1`), and triangular-PDF sub-LSB dithering to eliminate 8-bit panel banding in dark caves.
  - Optional **band-limited CRT scanlines + subtle aperture grille** (`CRT_EFFECT=1`), analytically anti-aliased across non-integer display scales (zero moiré) with beam bloom and cohesive map/UI/menu shading.
  - Native 2K/4K GPU HD backdrop compositing with LRU texture caching.
- **32-bit TrueColor map lighting & atmospheric effects**:
  - TrueColor per-pixel map lighting (`TRUECOLOR_LIGHTING=1`) with 24-bit fades, smooth gamma, and fixed-point floor lighting.
  - Per-tile **colored dynamic lighting** (`COLORED_LIGHTING=1`) for fires, lamps, energy sources, and terminals, tuned to complement Fallout's warm palette.
  - **Soft contact shadows** under characters and objects (`CONTACT_SHADOWS=1`).
  - CPU **emissive bloom** (`EMISSIVE_BLOOM=1`) and **2× edge-aware CAS detail enhancer** (`DETAIL_ENHANCE=1`) when running on the `SDL_Renderer` fallback.
- **HD texture & backdrop overrides (`HD_TEXTURES=1`)**:
  - Cross-platform 32-bit PNG override loader (`DATA/hd/...`) for tiles, walls, scenery, items, and UI backdrops, preserving live animated/emissive palette indices.
  - Included optional local generator tool [`tools/hd_texture_pipeline.py`](tools/hd_texture_pipeline.py) to synthesize HD PNG overrides directly from your own legally owned `master.dat` / `critter.dat`.
- **High-resolution display & UI presentation**:
  - Automatic HiDPI scale detection (`SCALE_FACTOR=auto`), borderless fullscreen toggle (`Alt+Enter`), sharp-bilinear filtering (`SCALE_FILTER=sharp`), wide HUD support, smooth movie scaling, and 8-bit VGA DAC palette precision.
  - Proper 4:3 presentation crop for classic `640×480` screens (main menu, splash, Pip-Boy, dialogues, load/save) alongside full-bleed map rendering, eliminating UI stretching and size jumps during transitions.

### Performance, Memory & Power Efficiency
- **CPU & Frame Pacing**: High-resolution `FpsLimiter`, removal of busy-spin loops, VSync + limiter conflict fix, and optional CMake LTO (`-DENABLE_LTO=ON`).
- **Memory & Archive I/O**: `O(log N)` sorted `cache_find`, expanded cache floors (64 MB / 16 MB), `max_align_t` allocator alignment, and 64 KB buffered DAT / LZSS decoding.
- **Fast Loading & Map Transitions**: Wall-clock `fadeSystemPalette`, removal of the 60-frame startup benchmark delay, and rate-limited wait-cursor VSync refreshes during map/DAT I/O (~100× faster area transitions).
- **Idle GPU & Battery Savings**:
  - Differential palette dirty-rect updates eliminating the 30 Hz full-screen redraw storm caused by animated palette indices.
  - Zero-GPU idle present skip (`SDL_WaitEventTimeout`) when the screen is unchanged or unfocused, with instant wakeup on input.
  - Persistent sleeping worker pool for CPU 2× enhancement (zero per-frame thread churn).

### Audio
- Expanded software mixer to **32 simultaneous channels** and **48 kHz** native output.
- Fixed audio engine streaming edge cases and SFX cache handling.

### Quality of Life & Input
- **Mouse wheel scrolling** in Pip-Boy, dialogue review, and message log.
- **Loot highlight**: hold `Left Shift` to highlight ground items.
- Normalized mouse sensitivity across logical/HiDPI resolutions and fixed button buffering / drag behavior.
- Fixed **Wayland** mouse capture and HiDPI splash scaling when the pointer starts outside the game window during startup.

### Engine Bugfixes & Verification
- Fixed `.INT` script `staticStrings` layout bug that broke NPC dialogue and object/enemy interactions.
- Fixed script interpreter bounds checking, timers, `doEvents` environment corruption, UB, and `intlib`/`intextra` bugs.
- Fixed barter custom quantity confirmation button clamping when transferring specific item/ammo counts.
- Fixed Cyrillic / non-ASCII text width calculation, word-wrapping layout overflow, and sequence-point UB.
- Fixed 3D interface cursor visibility (hex, arrow, crosshair, menu, grid) under TrueColor rendering.
- Fixed startup splash screen TrueColor fade palette and 4:3 crop persistence across menu/movie transitions.
- Fixed x64 UB across object, tile, art, combat, editor, memory allocator, pointer registry, and MVE video decoding (unaligned loads, error exits, color tables).
- Added 15 automated CTest unit & regression suites (`memory`, `pointer_registry`, `platform_compat`, `db`, `audio_engine`, `sound`, `color`, `movie`, `input`, `interpreter`, `game_compat`, `text_wrap`, `cache_modern`, `video_modern`, `truecolor_hd`) verified under AddressSanitizer and UndefinedBehaviorSanitizer.

## Installation

You must own the game to play. Purchase your copy on [GOG](https://www.gog.com/game/fallout) or [Steam](https://store.steampowered.com/app/38400). Download latest [release](https://github.com/alexbatalov/fallout1-ce/releases) or build from source. You can also check latest [debug](https://github.com/alexbatalov/fallout1-ce/actions) build intended for testers.

### Windows

Download and copy `fallout-ce.exe` to your `Fallout` folder. It serves as a drop-in replacement for `falloutw.exe`.

### Linux

- Use Windows installation as a base - it contains data assets needed to play. Copy `Fallout` folder somewhere, for example `/home/john/Desktop/Fallout`.

- Alternatively you can extract the needed files from the GoG installer:

```console
$ sudo apt install innoextract
$ innoextract ~/Downloads/setup_fallout_2.1.0.18.exe -I app
$ mv app Fallout
```

- Download and copy `fallout-ce` to this folder.

- Install [SDL2](https://libsdl.org/download-2.0.php):

```console
$ sudo apt install libsdl2-2.0-0
```

- Run `./fallout-ce`.

### macOS

> **NOTE**: macOS 10.11 (El Capitan) or higher is required. Runs natively on Intel-based Macs and Apple Silicon.

- Use Windows installation as a base - it contains data assets needed to play. Copy `Fallout` folder somewhere, for example `/Applications/Fallout`.

- Alternatively you can use Fallout from MacPlay/The Omni Group as a base - you need to extract game assets from the original bundle. Mount CD/DMG, right click `Fallout` -> `Show Package Contents`, navigate to `Contents/Resources`. Copy `GameData` folder somewhere, for example `/Applications/Fallout`.

- Or if you're a Terminal user and have Homebrew installed you can extract the needed files from the GoG installer:

```console
$ brew install innoextract
$ innoextract ~/Downloads/setup_fallout_2.1.0.18.exe -I app
$ mv app /Applications/Fallout
```

- Download and copy `fallout-ce.app` to this folder.

- Run `fallout-ce.app`.

### Android

> **NOTE**: Fallout was designed with mouse in mind. There are many controls that require precise cursor positioning, which is not possible with fingers. Current control scheme resembles trackpad usage:
> - One finger moves mouse cursor around.
> - Tap one finger for left mouse click.
> - Tap two fingers for right mouse click (switches mouse cursor mode).
> - Move two fingers to scroll current view (map view, worldmap view, inventory scrollers).

> **NOTE**: From Android standpoint release and debug builds are different apps. Both apps require their own copy of game assets and have their own savegames. This is intentional. As a gamer just stick with release version and check for updates.

- Use Windows installation as a base - it contains data assets needed to play. Copy `Fallout` folder to your device, for example to `Downloads`. You need `master.dat`, `critter.dat`, and `data` folder. Watch for file names - keep (or make) them lowercased (see [Configuration](#configuration)).

- Download `fallout-ce.apk` and copy it to your device. Open it with file explorer, follow instructions (install from unknown source).

- When you run the game for the first time it will immediately present file picker. Select the folder from the first step. Wait until this data is copied. A loading dialog will appear, just wait for about 30 seconds. The game will start automatically.

### iOS

> **NOTE**: See Android note on controls.

- Download `fallout-ce.ipa`. Use sideloading applications ([AltStore](https://altstore.io/) or [Sideloadly](https://sideloadly.io/)) to install it to your device. Alternatively you can always build from source with your own signing certificate.

- Run the game once. You'll see error message saying "Could not find the master datafile...". This step is needed for iOS to expose the game via File Sharing feature.

- Use Finder (macOS Catalina and later) or iTunes (Windows and macOS Mojave or earlier) to copy `master.dat`, `critter.dat`, and `data` folder to "Fallout" app ([how-to](https://support.apple.com/HT210598)). Watch for file names - keep (or make) them lowercased (see [Configuration](#configuration)).

## Configuration

The main configuration file is `fallout.cfg`. There are several important settings you might need to adjust for your installation. Depending on your Fallout distribution main game assets `master.dat`, `critter.dat`, and `data` folder might be either all lowercased, or all uppercased. You can either update `master_dat`, `critter_dat`, `master_patches` and `critter_patches` settings to match your file names, or rename files to match entries in your `fallout.cfg`.

The `sound` folder (with `music` folder inside) might be located either in `data` folder, or be in the Fallout folder. Update `music_path1` setting to match your hierarchy, usually it's `data/sound/music/` or `sound/music/`. Make sure it match your path exactly (so it might be `SOUND/MUSIC/` if you've installed Fallout from CD). Music files themselves (with `ACM` extension) should be all uppercased, regardless of `sound` and `music` folders.

The second configuration file is `f1_res.ini`. Use it to configure display scaling, GPU shaders, TrueColor lighting, and visual options:

```ini
[MAIN]
WINDOWED=0
SCR_WIDTH=0            ; 0 = automatic logical width based on display & SCALE_FACTOR
SCR_HEIGHT=0           ; 0 = automatic logical height based on display & SCALE_FACTOR
SCALE_FACTOR=auto      ; auto, 1, 2, 3...
SCALE_FILTER=sharp     ; sharp, linear, nearest, integer
VSYNC=1
TRUECOLOR_LIGHTING=1   ; 32-bit TrueColor map lighting, smooth gamma & 24-bit fades
COLORED_LIGHTING=1     ; Colored dynamic lights (fires, lamps, terminals, energy)
CONTACT_SHADOWS=1      ; Soft contact shadows under characters and scenery
EMISSIVE_BLOOM=1       ; Multi-pass GPU bloom (or CPU bloom in SDL_Renderer fallback)
GPU_SHADERS=1          ; OpenGL 3.3 Core shaders (automatic fallback to SDL_Renderer)
FILMIC_TONEMAP=1       ; Subtle ACES filmic tone mapping
VIGNETTE=1             ; Subtle atmospheric map vignette
CRT_EFFECT=0           ; 1 = band-limited CRT scanlines + subtle aperture grille
HD_TEXTURES=1          ; Load optional 32-bit PNG overrides from DATA/hd/
DETAIL_ENHANCE=1       ; CPU 2x edge-aware CAS enhancer (used when GPU_SHADERS=0)
SHARPEN_STRENGTH=72    ; AMD FidelityFX CAS sharpening strength (0..100)
```

Recommendations:
- **Desktops**: Leave `SCR_WIDTH=0`, `SCR_HEIGHT=0`, and `SCALE_FACTOR=auto` for automatic HiDPI scaling, or set an explicit logical resolution (e.g. `1280x720`). Press `Alt+Enter` to toggle borderless fullscreen.
- **Tablets**: Set these values to logical resolution of your device, for example iPad Pro 11 is 1668x2388 (pixels), but it's logical resolution is 834x1194 (points).
- **Mobile phones**: Set height to 480, calculate width according to your device screen (aspect) ratio, for example Samsung S21 is 20:9 device, so the width should be 480 * 20 / 9 = 1067.

### Building from Source

```console
$ cmake -B build -DCMAKE_BUILD_TYPE=Release -DENABLE_LTO=ON
$ cmake --build build -j
$ ctest --test-dir build --output-on-failure
```

### Optional Local HD Texture Generation

This repository does **not** ship original or derived Fallout artwork. If you want optional 32-bit PNG overrides in `DATA/hd/`, you can generate them locally from your own legally owned `master.dat` / `critter.dat` using [`tools/hd_texture_pipeline.py`](tools/hd_texture_pipeline.py).

In time this stuff will receive in-game interface, right now you have to do it manually.

## Contributing

Here is a couple of current goals. Open up an issue if you have suggestion or feature request.

- **Update to v1.2**. This project is based on Reference Edition which implements v1.1 released in November 1997. There is a newer v1.2 released in March 1998 which at least contains important multilingual support.

- **Backport some Fallout 2 features**. Fallout 2 (with some Sfall additions) added many great improvements and quality of life enhancements to the original Fallout engine. Many deserve to be backported to Fallout 1. Keep in mind this is a different game, with slightly different gameplay balance (which is a fragile thing on its own).

## License

The source code is this repository is available under the [Sustainable Use License](LICENSE.md).
