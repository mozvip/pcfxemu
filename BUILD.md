# Building PCFXemu

## Quick Start

```sh
# SDL3 (recommended for Linux desktop)
make -f Makefile.sdl3

# SDL1 (legacy Linux)
make
```

## Build Targets

| Platform | Command | Output |
|---|---|---|
| Linux desktop (SDL3) | `make -f Makefile.sdl3` | `pcfx-sdl3-ui` |
| Linux desktop (SDL1) | `make` | `pcfx.elf` |
| Headless (no display) | `make -f Makefile.headless` | `pcfx-headless` |
| libretro core | `make -f Makefile.libretro` | `pcfx_libretro.so` |
| Windows (cross-compile) | `make -f Makefile.win32` | `pcfx.exe` + `pcfx-winxp.exe` |
| FunKey S | `make -f Makefile.funkey` | `pcfx.elf` |
| RetroStone | `make -f Makefile.retrostone` | `pcfx.elf` |
| GCW0 | `make -f Makefile.gcw0` | `pcfx.elf` |

## Build Options

These can be passed on the command line (e.g. `make -f Makefile.sdl3 CHD=NO`):

| Option | Default | Description |
|---|---|---|
| `CHD` | `YES` | Enable CHD disc image support (requires libchdr/lzma deps) |
| `FAST_VIDEO` | `NO` | Enable faster, less accurate video rendering |
| `SOUND_ENGINE` | `sdl` | Audio backend: `sdl`, `alsa`, `oss`, `portaudio`, `pulse` |
| `VIDEO_FORMAT` | `RGBA8888` (SDL3/headless) | Pixel format: `RGB565`, `ARGB8888`, `RGBA8888` |
| `BPP` | `32` (win32) | Bit depth for Windows builds: `16` or `32` |

## Dependencies

### SDL3 / Headless builds
- `gcc`
- `libz`
- SDL3 (detected via `pkg-config sdl3`, or bundled headers in `deps/SDL3/include/`)

### SDL1 (legacy) build
- `gcc`
- `libSDL` (SDL 1.x)
- `libz`

### Windows cross-compile
- `x86_64-w64-mingw32-gcc` (64-bit target)
- `i686-w64-mingw32-gcc` (32-bit/XP target)
- `windres` variants for each target
- Bundled zlib in `deps/zlib-1.2.11/` (used automatically when `CHD=YES`)

### Embedded / handheld targets
- FunKey S: toolchain at `/opt/funkey-toolchain/usr/bin/arm-linux-gcc`
- RetroStone: toolchain at `/opt/retrostone-toolchain/usr/bin/arm-linux-gcc`

## Windows Build Targets

```sh
make -f Makefile.win32          # both pcfx.exe (64-bit) and pcfx-winxp.exe (32-bit/XP)
make -f Makefile.win32 win64    # 64-bit only
make -f Makefile.win32 win32    # 32-bit/XP only
```

The 64-bit build enables D3D11 video and WASAPI audio. The 32-bit build uses GDI + WaveOut for Windows XP compatibility.

## libretro Core

The libretro core (`pcfx_libretro.so` / `.dylib` / `.dll`) is a thin frontend in
[libretro/](libretro/) that wraps the same standalone emulator core used by the
headless and SDL3 frontends. Load it in RetroArch or any libretro frontend.

```sh
make -f Makefile.libretro                 # native build (Linux .so)
make -f Makefile.libretro platform=osx    # macOS .dylib
make -f Makefile.libretro platform=win    # Windows .dll (MinGW)
make -f Makefile.libretro CHD=NO          # disable CHD support
make -f Makefile.libretro DEBUG=1         # unoptimized debug build
make -f Makefile.libretro clean
```

Objects build into `obj_libretro/` and do not collide with the other Makefiles.

Runtime notes:
- Place the PC-FX BIOS (`pcfx.rom`) in the frontend's **system** directory.
- Backup RAM is exposed as libretro SAVE_RAM (the frontend persists it as `.srm`).
- Supports `.cue`/`.ccd`/`.toc`/`.chd` images, `.m3u` playlists (multi-disc via
  the disc-control interface), and PC-FXGA `.ex`/`.exe` homebrew.
- Starting with no content boots the PC-FX BIOS (CD player / settings).
- Core options expose system mode, the HuC6273 3D chip, the fast video backend,
  CD-ROM speed, and the English BIOS patch.

Pad mapping (RetroPad → PC-FX, matching the SDL3 frontend's physical layout):

| RetroPad | PC-FX |
|---|---|
| B / A / Y / X | I / II / III / IV |
| L / R | V / VI |
| Start / Select | Run / Select |
| D-Pad | D-Pad |

## Cleaning

```sh
make clean                  # SDL1
make -f Makefile.sdl3 clean
make -f Makefile.headless clean
make -f Makefile.libretro clean # removes obj_libretro/ and the shared object
make -f Makefile.win32 clean    # removes build/ directory and both .exe files
```
