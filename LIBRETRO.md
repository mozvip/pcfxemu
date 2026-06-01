# PCFXemu libretro Core

The libretro core (`pcfx_libretro.so` / `.dylib` / `.dll`) lets PCFXemu run inside
RetroArch or any other libretro frontend. It is a thin frontend in
[libretro/](libretro/) that wraps the same standalone emulator core used by the
headless and SDL3 frontends, so it shares all of their emulation accuracy and
disc-format support.

## Building

```sh
make -f Makefile.libretro                 # native build (Linux .so)
make -f Makefile.libretro platform=osx    # macOS .dylib
make -f Makefile.libretro platform=win    # Windows .dll (MinGW)
make -f Makefile.libretro CHD=NO          # disable CHD support
make -f Makefile.libretro DEBUG=1         # unoptimized debug build
make -f Makefile.libretro clean           # removes obj_libretro/ and the shared object
```

Objects build into `obj_libretro/` and do not collide with the other Makefiles.

| Option | Default | Description |
|---|---|---|
| `platform` | autodetected | `unix`, `osx`, or `win` |
| `CHD` | `YES` | Enable CHD disc image support (requires libchdr/lzma deps) |
| `FAST_VIDEO` | `NO` | Default to the faster, less accurate video backend |
| `DEBUG` | `0` | `1` for an unoptimized build with symbols |

## Installation

1. Build `pcfx_libretro.so` (or `.dylib`/`.dll`).
2. Copy it into your frontend's cores directory
   (e.g. `~/.config/retroarch/cores/`).
3. Place the PC-FX BIOS, named `pcfx.rom`, in the frontend's **system**
   directory (e.g. `~/.config/retroarch/system/`).

## Supported Content

- CD images: `.cue`, `.ccd`, `.toc`, `.chd`
- Multi-disc playlists: `.m3u` (disc swapping via the libretro disc-control
  interface)
- PC-FXGA homebrew executables: `.ex`, `.exe`
- Starting with **no content** boots the PC-FX BIOS (CD player / settings).

## Features

- **Video** — RGB565 output, presenting the active display rectangle
  (256 or 512 × 240). Aspect ratio 4:3, 59.94 Hz.
- **Audio** — 44100 Hz stereo, forwarded live during each frame.
- **Save states** — in-memory serialization (no temporary files).
- **Memory regions** — exposes `SYSTEM_RAM` (2 MB) and `SAVE_RAM`
  (64 KB backup RAM). The frontend persists backup RAM as a `.srm` file.
- **Disc control** — `.m3u` playlists are parsed and exposed through the
  libretro disc-control interface for in-game disc swapping.

## Core Options

| Option | Values | Notes |
|---|---|---|
| System | `Auto`, `PC-FX`, `PC-FXGA` | Requires restart |
| HuC6273 3D hardware | `enabled`, `disabled` | Requires restart |
| Fast video backend | `disabled`, `enabled` | Requires restart |
| CD-ROM speed | `2x`, `1x`, `4x`, `8x`, `16x` | Applied live |
| Patch BIOS to English | `disabled`, `enabled` | Applied live |

## Controls

RetroPad → PC-FX mapping (matching the SDL3 frontend's physical layout):

| RetroPad | PC-FX |
|---|---|
| B / A / Y / X | I / II / III / IV |
| L / R | V / VI |
| Start / Select | Run / Select |
| D-Pad | D-Pad |

A PC-FX mouse is also supported on port 1 when the controller port device is set
to Mouse.

## Implementation Notes

The core lives in [libretro/libretro_pcfx.c](libretro/libretro_pcfx.c) and
implements the libretro API by translating to the headless C API declared in
[headless/pcfx_headless.h](headless/pcfx_headless.h):

- Video via `pcfx_headless_get_rgb565` + `pcfx_headless_get_display_rect`.
- Audio via the headless audio callback, forwarded to `audio_batch_cb`.
- Input via `pcfx_headless_set_pad` / `pcfx_headless_set_mouse`.
- Save states via `PCFX_StateSerialize*` (in `shell/emu/core.c`).
- Memory regions via `PCFX_Headless_CoreRAM` / `PCFX_Headless_CoreSaveRAM`.

[libretro/libretro.h](libretro/libretro.h) is the canonical upstream header, and
[libretro/link.T](libretro/link.T) is the version script that exports only the
`retro_*` symbols.
