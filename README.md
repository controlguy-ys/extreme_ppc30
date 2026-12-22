# ExtremePPC30

Direct-framebuffer custom HMI framework and live sample applications for the **B&R Power Panel C30 (`4PPC30.101G-23B`)** running **Automation Runtime 6.6.3**.

Instead of relying on heavy VC4 widget trees, `ExtremePPC30` allocates a single `1024×600` 32-bpp BGRA backbuffer in cached DRAM, renders immediate-mode UI widgets (arc gauges, sliders, toggles, dual-channel oscilloscope, 16-bin integer DFT spectrum), and pushes pixels straight to the TI AM335x DMA framebuffer using VFPv3 64-byte burst writes (`vldmia`/`vstmia {d0-d7}`), with automatic fallback to `IGraphicContext::DrawBlitColorToColor` and `VA_BlitBitmap` for ARsim or unsupported targets.

> **Unofficial R&D Project**: This repository is an independent technical demonstration with no affiliation with or endorsement by B&R Industrial Automation GmbH / ABB or id Software LLC. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Screenshots (Live `4PPC30.101G-23B` Captures)

| MONITOR (Arc Gauges, Trend, Touch Sliders) | SCOPE (Dual-Ch Oscilloscope + 16-Bin DFT) |
| --- | --- |
| ![MONITOR Screen](docs/images/ppcui_monitor.png) | ![SCOPE Screen](docs/images/ppcui_scope.png) |

| DOOM Tab (On-Screen Touch Controller + `HMI` Return Pill) | DOOM E1M1 Combat (`320×200` → `960×600` Direct HW FB) |
| --- | --- |
| ![DOOM Touch Overlay](docs/images/doom_touch.png) | ![DOOM E1M1 Combat](docs/images/doom_combat.png) |

## Measured Hardware Performance

Tested on physical **B&R `4PPC30.101G-23B`** (TI AM335x ARM Cortex-A8 1 GHz, `1024×600`, 32-bpp BGRA, pitch `4096 B`, AR `6.6.3`, VC `6.5.0`, GCC `11.3.0`, `-O3 -fno-strict-aliasing`):

| Workload | Render Path | Framebuffer Update | Measured FPS | Notes |
| --- | --- | --- | --- | --- |
| `MONITOR` / `SCOPE` | Direct AM335x `pHwFB` (`HW`) | Full `1024×600` (`2.46 MB`) burst (`33.0 ms` blit) | `17 FPS` | Un-diffed full redraw + active VNC mirroring |
| `DOOM` (touch overlay) | Direct AM335x `pHwFB` (`HW`) | 16-px chunk-diff skip + L1 row buffer | `25–26 FPS` | `gDoom.DirectFbActive = 1`, `gDoom.RuntimeState = 30` |
| `DOOM` (TCP `:5901` stream) | Direct AM335x `pHwFB` (`HW`) | 16-px chunk-diff skip, on-demand VNC sync | `26.6 FPS` avg (up to `30 FPS`) | Shareware `doom1.wad` preloaded in DRAM |

Both AS6 configurations (`PPC30_101` hardware and `PPC30_Sim` ARsim) build with **`0 errors, 0 warnings`**.

## Architecture

```mermaid
flowchart LR
    Main["Main.c (_INIT / _CYCLIC / _EXIT)"] --> App["PpcUiSampleApp"]
    App --> Touch["PpcHalTouch (50 Hz VA_GetTouchAction)"]
    App --> Core["PpcUiCore / PpcUiFont / PpcUiWidgets"]
    App --> Doom["DoomPort (doomgeneric + w_file_br)"]
    Core --> Disp["PpcHalDisplay (1024x600 BGRA backbuffer)"]
    Doom --> Disp
    Disp -->|"ARM32 direct path"| HwFB["AM335x DMA pHwFB (VFPv3 64B bursts)"]
    Disp -->|"On-demand VNC"| VncFB["pVncFB (:5900)"]
    Disp -->|"ARsim / fallback"| VA["DrawBlitColorToColor -> VA_BlitBitmap"]
    Doom --> Stream["DoomStream4PPC30 (AsTCP :5901)"]
```

### Module Layout (`ExtremePPC30/Logical/PrgExtreme/`)

- `PpcHalDisplay.h/.c`: Shared `1024×600` 64-byte-aligned backbuffer, lazy `VA_Setup(1, "Visu")` handle unwrap, AM335x `pHwFB` / `pVncFB` discovery, VFPv3 `fast_burst_copy64`, and safe `GC`/`VA_BlitBitmap` fallback. Never reads back from write-only DMA `pHwFB`.
- `PpcHalTouch.h/.c`: Unified 50 Hz `VA_GetTouchAction` poller (`{status, y, x}` struct order) with edge tracking (`down`, `just_pressed`, `just_released`) and monotonic `clock_ms()` timers.
- `PpcUiFont.h/.c`: Built-in printable ASCII `0x20–0x7E` `5×7` bitmap font with scaling and centered layout helpers.
- `PpcUiCore.h/.c`: Dark industrial palette, 65-entry Q14 sine/cosine LUT, rectangles, rounded rects, alpha blend, lines, circles, 270° ring arcs, and `"B&R PPC30"` brand badge.
- `PpcUiWidgets.h/.c`: Immediate-mode `NavBar`, `Card`, `Button`, `Toggle`, draggable `Slider`, `ArcGauge`, dual-channel `Scope`, and 16-bin `Spectrum` with peak-hold markers.
- `PpcUiSampleApp.h/.c`: Three-screen sample app (`MONITOR`, `SCOPE`, `DOOM`) driven by a 2nd-order spindle/thermal/PID simulation and 16-bin integer DFT, with a 2.5 s post-boot VC4 startup guard so `ulVisapiCS` and VNC finish initializing cleanly.
- `Doom*4PPC30.*`, `w_file_br.c`, and upstream `doomgeneric`: Optional game tab reusing the shared backbuffer and touch HAL, async 64 KB `FileRead` WAD preloader (`USER/Doom/doom1.wad`, avoiding `FileReadEx`), and non-blocking `AsTCP` `:5901` frame streamer.

## `PpcUi` Immediate-Mode API Quickstart

```c
#include "PpcHalDisplay.h"
#include "PpcHalTouch.h"
#include "PpcUiCore.h"
#include "PpcUiWidgets.h"

void draw_frame(void)
{
    static unsigned char motor_on = 1U;
    static float target_rpm = 1800.0f;
    ppc_ui_ctx_t ctx;

    PpcHalTouch_Poll();
    PpcUi_InitContext(&ctx, PpcHalDisp_GetBackBuffer(),
        PPC_LCD_W, PPC_LCD_H, PpcHalTouch_GetState());

    PpcUi_Clear(&ctx, PPC_COL_BG);
    PpcUi_NavBar(&ctx, 0U, gPpcUi.Fps, PpcHalDisp_IsDirectFbActive());
    PpcUi_Card(&ctx, 12, 68, 332, 248, "SPINDLE SPEED");
    PpcUi_ArcGauge(&ctx, 178, 206, 78, 16,
        target_rpm, 0.0f, 3000.0f, target_rpm, PPC_COL_CYAN, "1800", "RPM");
    PpcUi_Toggle(&ctx, 360, 68, 260, 52, "MOTOR: RUN", "MOTOR: STOP",
        &motor_on, PPC_COL_GREEN);
    PpcUi_Slider(&ctx, 1, 360, 140, 260, 56, "TARGET",
        &target_rpm, 0.0f, 3000.0f, "1800 RPM", PPC_COL_CYAN);

    (void)PpcHalDisp_PresentFull();
}
```

## DOOM On-Screen Touch Controls

| Button | Position (`x, y, w, h`) | Action |
| --- | --- | --- |
| `MENU` | `12, 9, 88, 39` | `ESC` (open/close menu, always visible) |
| `PAD` | `108, 9, 76, 39` | Toggle touch overlay visibility (always visible) |
| `HMI` | `192, 9, 72, 39` | Return to `MONITOR` screen (always visible) |
| `\`, `^`, `/`, `<`, `>`, `SL`, `v`, `SR` | Left `3×3` pad | Diagonals, move, turn, strafe |
| `RUN` | `780, 268, 88, 72` | Latch sprint (`RSHIFT`) |
| `OK` | `780, 346, 88, 72` | `ENTER` (also tapping center screen) |
| `WPN` | `780, 424, 88, 72` | Cycle weapons (`2 -> 3 -> 4 -> 1`) |
| `USE` | `876, 268, 132, 96` | Doors/switches (`USE`) |
| `FIRE` | `876, 372, 132, 124` | Primary fire (`FIRE`) |

If `USER/Doom/doom1.wad` is not present on the PLC, the `DOOM` tab displays a status card with a `BACK TO MONITOR` button instead of crashing.

## Build & Deploy (Automation Studio 6)

1. Open `ExtremePPC30/ExtremePPC30.apj` in **Automation Studio 6** (`AR 6.6.3`, `VC 6.5.0`, `GCC 11.3.0`).
2. Select configuration:
   - `PPC30_101` for physical `4PPC30.101G-23B` (`192.168.10.30`, VNC `:5900`).
   - `PPC30_Sim` for local ARsim (`Simulation=1`, `VA_BlitBitmap` fallback).
3. Build the selected configuration (`0 errors, 0 warnings`).
4. Transfer to the target PLC.
   - To enable the **DOOM** sample tab, supply your own legally obtained shareware `doom1.wad` at `USER/Doom/doom1.wad` on the target's `USER` partition (no `.wad` files are included in this repository).
5. Note on minimal VC4 requirements:
   - `Logical/VCShared/AlarmGroups/` (`AlarmSystem.alcfg`, `SystemAlarms.algrp`) ensures `vcalarm.br` is linked so `vcrt` registers class `0x000A0001`.
   - `Logical/Visu/Fonts/Default.fninfo` (`Arial 9`) ensures `Source[local].Localizer[en]` resolves cleanly at startup.
   - `PrgExtreme` waits 2.5 s after boot before calling `VA_Setup` / `VA_Saccess` so `VCVisu` finishes creating `ulVisapiCS`.

## Tools (`tools/`)

- `tools/capture_vnc.py`: Pure-Python RFB/VNC screenshot and touch-automation client (`--host`, `--port`, `--tap`, `--keys`, `--out`).
- `tools/stream_record_tcp.py`: Captures the `AsTCP` `:5901` indexed frame stream into an MP4 via `ffmpeg`.

```bash
python3 tools/capture_vnc.py --host 192.168.10.30 --out screen.png
python3 tools/stream_record_tcp.py --host 192.168.10.30 --seconds 20 --out doom.mp4
```

## License

- Original framework, HAL, widgets, sample application, tooling, and docs: **MIT License** — see [LICENSE](LICENSE).
- Upstream `doomgeneric` / id Software files inside `ExtremePPC30/Logical/PrgExtreme/`: **GNU GPL-2.0** (upstream headers preserved) — see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- No copyrighted `.wad` game data is distributed.
