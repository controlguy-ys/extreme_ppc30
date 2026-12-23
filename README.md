# ExtremePPC30

Direct-framebuffer custom HMI framework and real-time engineering showcase for the **B&R Power Panel C30 (`4PPC30.101G-23B`)** running **Automation Runtime 6.6.3**.

Instead of relying on heavy VC4 widget trees, `ExtremePPC30` allocates a single `1024×600` 32-bpp BGRA backbuffer in cached DRAM, renders immediate-mode UI widgets alongside DSP, **Edge AI fault classification**, **ARM NEONv1 Q15 3D rasterization**, **2D Navier-Stokes CFD**, **500 Hz RK4 control simulations**, **DOOM**, and **Quake 1**, and pushes only explicitly registered **dirty rectangles** straight to the TI AM335x DMA framebuffer using VFPv3 64-byte burst writes (`vldmia`/`vstmia {d0-d7}`). An embedded **Zero-VNC HTML5 Web Mirror & Remote Touch** server (`AsTCP` `:8080`) streams PackBits-RLE RGB565 frames directly from the backbuffer to any browser. VNC mirroring (`:5900`) runs in a second atomic pass per frame (single union dirty notification) to avoid mid-frame tearing, with automatic fallback to `IGraphicContext::DrawBlitColorToColor` and `VA_BlitBitmap` for ARsim or unsupported targets.

> **Unofficial R&D Project**: This repository is an independent technical demonstration with no affiliation with or endorsement by B&R Industrial Automation GmbH / ABB or id Software LLC. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Screenshots (Live `4PPC30.101G-23B` Captures)

| MONITOR (Dirty-Rect `37–38 FPS`, `:8080 RDY`) | SCOPE (FFT Waterfall + On-PLC Edge AI Classifier) |
| --- | --- |
| ![MONITOR Screen](docs/images/ppcui_monitor.png) | ![SCOPE Screen](docs/images/ppcui_scope.png) |

| 3D TWIN — `ROBOT` (NEON Q15, `90` tris, `9.0 ms`, `18 FPS`) | 3D TWIN — `DUAL` (NEON Q15, `172` tris, `12.0 ms`, `18 FPS`) |
| --- | --- |
| ![3D TWIN ROBOT](docs/images/ppcui_twin3d.png) | ![3D TWIN DUAL](docs/images/ppcui_twin3d_dual.png) |

| 3D TWIN — `CNC` (NEON Q15, `48` tris, `19.0 ms`, `15 FPS`) | CTRL (500 Hz RK4 Double Inverted Pendulum LQR, `38 FPS`) |
| --- | --- |
| ![3D TWIN CNC](docs/images/ppcui_twin3d_cnc.png) | ![CTRL Screen](docs/images/ppcui_ctrl.png) |

| FLUID (Interactive 2D Navier-Stokes CFD, `16 FPS`) | Web Mirror (`http://192.168.10.30:8080`, Zero-VNC HTML5) |
| --- | --- |
| ![FLUID CFD Screen](docs/images/ppcui_fluid.png) | ![HTML5 Web Mirror](docs/images/web_mirror.png) |

| DOOM Tab (On-Screen Touch Controller + `HMI` Pill) | DOOM E1M1 Combat (`320×200` → `960×600` Direct HW FB) |
| --- | --- |
| ![DOOM Touch Overlay](docs/images/doom_touch.png) | ![DOOM E1M1 Combat](docs/images/doom_combat.png) |

| QUAKE (`PrgQuake` Standalone WinQuake 3D, `18 FPS`, Touch Overlay) |
| --- |
| ![Quake 1 3D Live](docs/images/quake_3d.png) |

## Measured Hardware Performance

Tested on physical **B&R `4PPC30.101G-23B`** (TI AM335x ARM Cortex-A8 1 GHz, `1024×600`, 32-bpp BGRA, pitch `4096 B`, AR `6.6.3`, VC `6.5.0`, GCC `11.3.0`, `-O3 -fno-strict-aliasing`):

| Tab / Workload | Render Path | Framebuffer Update / Transport | Measured Performance | Notes |
| --- | --- | --- | --- | --- |
| `MONITOR` | Direct AM335x `pHwFB` (`HW`) | Explicit dirty rects (`DT 27%`, `9.0 ms` blit) | **`37–38 FPS`** | Active VNC mirroring; `:8080 RDY`, `100 Hz` touch polling |
| `SCOPE` (FFT + Edge AI) | Direct AM335x `pHwFB` (`HW`) | Explicit dirty rects (`DT 23%`) | **`26–28 FPS`** | 256-pt Hann Radix-2 FFT + MLP/AE fault classifier (`CHIRP` → `SWEEP/IMB 100%`, `ANOMALY 18%`; `RESON` → `BEARING 100%`) |
| `3D TWIN` — `ROBOT` | Direct AM335x `pHwFB` (`HW`) | ARM NEONv1 + Q15 Z-buffer (`DT 67%`) | **`18 FPS`** | `90` tris, `9.0 ms` rasterizer (down from `21 ms` scalar) |
| `3D TWIN` — `DUAL` | Direct AM335x `pHwFB` (`HW`) | ARM NEONv1 + Q15 Z-buffer | **`18 FPS`** | `172` tris, `12.0 ms` rasterizer, `CLEAR 849 mm SAFE` |
| `3D TWIN` — `CNC` | Direct AM335x `pHwFB` (`HW`) | ARM NEONv1 + Q15 Z-buffer | **`15 FPS`** | `48` tris, `19.0 ms` rasterizer |
| `CTRL` (Inverted Pendulum) | Direct AM335x `pHwFB` (`HW`) | Explicit dirty rects (`DT 47%`) | **`38 FPS`** | `500 Hz` RK4 (`5 × 2 ms` substeps/tick), LQR double + energy swing-up |
| `FLUID` (2D CFD) | Direct AM335x `pHwFB` (`HW`) | Explicit dirty rects (`DT 51%`) | **`16 FPS`** | `80×56` Jos Stam Stable Fluids + Turbo colormap, `18.0 ms` solver, `MAX VEL 2.47` |
| `DOOM` (touch overlay) | Direct AM335x `pHwFB` (`HW`) | 16-px chunk-diff skip + L1 row buffer | **`25–26 FPS`** | `26.6–30 FPS` via `:5901` TCP stream; `doom1.wad` RAM preload |
| `QUAKE` (`PrgQuake`) | Direct AM335x `pHwFB` (`HW`) | 64-byte chunk-diff skip (`320×200` → `960×600`) | **`18 FPS`** | Full 3D WinQuake software engine; `pak0.pak` `18.7 MB` RAM preload, `gQuake.DirectFbActive = 1` |
| Web Mirror (`:8080`) | Backbuffer (`PW56` RLE) | `AsTCP` HTTP/1.1, 4 concurrent slots | **`7 FPS` (`MONITOR`) / `3 FPS` (`FLUID`)** | `512×300` RGB565 PackBits-RLE (~`33 KB`/frame), `/t` remote touch + `/api` JSON |

Both AS6 configurations (`PPC30_101` hardware and `PPC30_Sim` ARsim) build with **`0 errors, 0 warnings`**.

## Architecture

```mermaid
flowchart LR
    Main["Main.c (_INIT / _CYCLIC / _EXIT)"] --> App["PpcUiSampleApp (7-tab scheduler)"]
    App --> Touch["PpcHalTouch (100 Hz VA_GetTouchAction + /t)"]
    App --> Core["PpcUiCore / PpcUiFont / PpcUiWidgets"]
    App --> FFT["PpcDspFft (256-pt Radix-2 + Inferno)"]
    FFT --> AI["PpcAiDiag (MLP + Autoencoder)"]
    App --> Twin["PpcAppTwin3D (NEONv1 Q15 IK + Z-buffer)"]
    App --> Ctrl["PpcAppCtrlLab (500 Hz RK4 + LQR)"]
    App --> Fluid["PpcAppFluid (2D Navier-Stokes CFD)"]
    App --> Doom["DoomPort (doomgeneric + w_file_br)"]
    App -->|"ActiveScreen == 6"| Quake["PrgQuake (WinQuake 3D, static BSS)"]
    Core --> Disp["PpcHalDisplay (1024x600 BGRA + dirty rects)"]
    FFT --> Disp
    Twin --> Disp
    Ctrl --> Disp
    Fluid --> Disp
    Doom --> Disp
    Disp -->|"Pass 1: ARM32 direct"| HwFB["AM335x DMA pHwFB (VFPv3 64B bursts)"]
    Quake -->|"64B chunk-diff"| HwFB
    Disp -->|"Pass 2: atomic union"| VncFB["pVncFB (:5900, 4 clients, 100 ms)"]
    Quake --> VncFB
    Disp -->|"ARsim / fallback"| VA["DrawBlitColorToColor -> VA_BlitBitmap"]
    Disp --> Web["PpcWebMirror (AsTCP :8080, PW56 RLE, 4 slots)"]
    Web --> Touch
    Doom --> Stream["DoomStream4PPC30 (AsTCP :5901)"]
```

### Module Layout

#### `ExtremePPC30/Logical/PrgExtreme/`

- `PpcHalDisplay.h/.c`: Shared `1024×600` 64-byte-aligned backbuffer, explicit dirty-rect queue (`PpcHalDisp_BeginFrame`, `PpcHalDisp_AddDirtyRect`, `PpcHalDisp_PresentDirty`), lazy `VA_Setup(1, "Visu")` handle unwrap, AM335x `pHwFB` / atomic `pVncFB` two-pass flush, VFPv3 `fast_burst_copy64`, and safe `GC`/`VA_BlitBitmap` fallback. Never reads back from write-only DMA `pHwFB`.
- `PpcHalTouch.h/.c`: Unified **100 Hz** `VA_GetTouchAction` poller (`{status, y, x}` struct order) with edge tracking (`down`, `just_pressed`, `just_released`), remote Web Mirror pointer injection (`PpcHalTouch_InjectRemote` with 1.5 s watchdog release), and monotonic `clock_ms()` timers.
- `PpcUiFont.h/.c`: Built-in printable ASCII `0x20–0x7E` `5×7` bitmap font with scaling and centered layout helpers.
- `PpcUiCore.h/.c`: Dark industrial palette, 65-entry Q14 sine/cosine LUT, unrolled 64-bit `PpcUi_Clear`, primitives, 270° ring arcs, and `"B&R PPC30"` brand badge.
- `PpcUiWidgets.h/.c`: Immediate-mode 7-tab `NavBar` + partial `NavBarUpdateStats` (`DT%`, `FPS`, `HW`/`VA`, `WEB`), `Card`, `Button`, `Toggle`, draggable `Slider`, `ArcGauge`, dual-channel `Scope`, and `Spectrum`.
- `PpcDspFft.h/.c`: 256-point Hann-windowed iterative Cooley-Tukey Radix-2 FFT (`100 Hz` sample rate, `0.39 Hz` bin resolution), DC bin suppression, peak-hold detection, 96-row Inferno colormap waterfall spectrogram, and interactive touch frequency cursor.
- `PpcAiDiag.h/.c` & `PpcAiDiagWeights.h`: On-PLC quantized/float Edge AI vibration fault classifier (MLP + Autoencoder anomaly detector) running live on FFT magnitude bins (`NORMAL`, `SWEEP/IMB`, `BEARING`, `NOISE`).
- `PpcAppTwin3D.h/.c`: Pure-C / ARM NEONv1 Q15 integer software triangle rasterizer with 16-bit Z-buffer, analytical 3-DOF geometric IK, 6-DOF FK `mat4` chain, world-space backface culling, Lambert shading, touch-drag camera orbit, and 5 scenes (`ROBOT`, `DUAL` with live clearance readout, `CNC`, `ORBIT`, `MANUAL`).
- `PpcAppCtrlLab.h/.c`: Nonlinear Lagrangian **double inverted pendulum** and **cart-pole** physics integrated at `500 Hz` (5 RK4 substeps per 10 ms tick), LQR stabilization, energy-shaping swing-up catch, phase portrait (`θ` vs `ω`), touch-kick disturbances, and rail setpoint dragging.
- `PpcAppFluid.h/.c`: Interactive `80×56` 2D incompressible Navier-Stokes CFD solver (Jos Stam Stable Fluids with vorticity confinement, Jacobi pressure projection, and Turbo colormap) with `TUNNEL`, `DUAL`, and `TANK` presets plus touch `STIR`/`WALL` tools.
- `PpcWebMirror.h/.c`: Zero-VNC embedded HTTP/1.1 frame mirror & remote touch server (`AsTCP` `:8080`, 4 concurrent slots, synchronous `TcpClose()` cleanup on `_EXIT`): serves minimal HTML5 canvas (`/`), `512×300` RGB565 PackBits-RLE frames (`/f`, `PW56`), remote touch injection (`/t?x=&y=&d=`), and live JSON telemetry (`/api`).
- `PpcUiSampleApp.h/.c`: Seven-tab orchestrator (`MONITOR`, `SCOPE`, `3D TWIN`, `CTRL`, `FLUID`, `DOOM`, `QUAKE`) with accumulator pacing, 20 Hz `LIVE TREND` ring, partial dirty-rect redraws, and a 2.5 s post-boot VC4 startup guard.
- `Doom*4PPC30.*`, `w_file_br.c`, and upstream `doomgeneric`: Optional DOOM tab reusing the shared backbuffer and touch HAL, async 64 KB `FileRead` WAD preloader (`USER/Doom/doom1.wad`), and non-blocking `AsTCP` `:5901` frame streamer.

#### `ExtremePPC30/Logical/PrgQuake/`

- Standalone AR6 task running upstream **id Software Quake 1 (`WinQuake`, GPL-2.0)** software 3D engine with lazy init when `gPpcUi.ActiveScreen == 6`.
- `sys_br.h/.c`: `32 MB` task heap (`bur_heap_size = 0x2000000UL`), async `USER/Quake/id1/pak0.pak` RAM preloader (`18,689,235 B`), independent RAM demo reader (`demo1.dem`–`demo3.dem`), `longjmp`-safe `Sys_Error`/`Sys_Quit`, and monotonic `Sys_FloatTime`.
- `vid_br.c`: `320×200` 8-bit software renderer + `512 KB` surface cache, 3× VFPv3 64-byte chunk-diff blit straight to `pHwFB` + `pVncFB` + `WebActive` backbuffer mirroring, 16-button touch overlay, and `B&R PPC30` badge.
- `in_br.c`: 16-button overlay + center-drag freelook + `HMI` return pill (`ActiveScreen = 0`).
- **Stack-safety adaptation**: 20+ large non-recursive local stack arrays across `common.c`, `r_main.c`, `r_edge.c`, `r_bsp.c`, `d_polyse.c`, `host_cmd.c`, etc. (up to `131 KB` each) were moved to `static` BSS so every object file stays at `≤ 4096 B` stack frame (`arm-eabi-objdump` verified `over_4096=0`, `dyn=0`) on AR6 `Cyclic#8`.

## `PpcUi` Immediate-Mode API Quickstart

```c
#include "PpcHalDisplay.h"
#include "PpcHalTouch.h"
#include "PpcUiCore.h"
#include "PpcUiWidgets.h"

void draw_frame(unsigned char full_redraw, unsigned char web_active)
{
    static unsigned char motor_on = 1U;
    static float target_rpm = 1800.0f;
    ppc_ui_ctx_t ctx;

    PpcHalTouch_Poll();
    PpcUi_InitContext(&ctx, PpcHalDisp_GetBackBuffer(),
        PPC_LCD_W, PPC_LCD_H, PpcHalTouch_GetState());

    PpcHalDisp_BeginFrame();
    if (full_redraw) {
        PpcUi_Clear(&ctx, PPC_COL_BG);
        PpcHalDisp_InvalidateDirty();
        PpcUi_NavBar(&ctx, 0U, gPpcUi.Fps,
            PpcHalDisp_IsDirectFbActive(), PpcHalDisp_GetLastDirtyPct(), web_active);
        PpcUi_Card(&ctx, 12, 68, 332, 248, "SPINDLE SPEED");
        PpcUi_Toggle(&ctx, 732, 110, 264, 52, "MOTOR: RUN", "MOTOR: STOP",
            &motor_on, PPC_COL_GREEN);
    } else {
        PpcUi_NavBarUpdateStats(&ctx, gPpcUi.Fps, PpcHalDisp_GetLastDirtyPct(), web_active);
        PpcUi_FillRect(&ctx, 86, 120, 184, 174, PPC_COL_SURFACE);
        PpcHalDisp_AddDirtyRect(86, 120, 184, 174);
    }
    PpcUi_ArcGauge(&ctx, 178, 206, 78, 16,
        target_rpm, 0.0f, 3000.0f, target_rpm, PPC_COL_CYAN, "1800", "RPM");

    (void)PpcHalDisp_PresentDirty();
}
```

## DOOM / QUAKE On-Screen Touch Controls

| Button | Action |
| --- | --- |
| `MENU` | `ESC` (open/close menu, always visible) |
| `PAD` | Toggle touch overlay visibility (always visible) |
| `HMI` | Return to `MONITOR` screen (always visible) |
| `\`, `^`, `/`, `<`, `>`, `SL`, `v`, `SR` | Diagonals, move, turn, strafe (center drag = freelook in `QUAKE`) |
| `RUN`, `OK`, `WPN` | Sprint, `ENTER`, cycle weapons |
| `USE` / `JUMP` | `USE` in `DOOM`, `JUMP` in `QUAKE` |
| `FIRE` | Primary fire |

If `USER/Doom/doom1.wad` or `USER/Quake/id1/pak0.pak` is absent on the PLC, the corresponding tab renders a status card with a `HMI` / return button instead of crashing.

## Build & Deploy (Automation Studio 6)

1. Open `ExtremePPC30/ExtremePPC30.apj` in **Automation Studio 6** (`AR 6.6.3`, `VC 6.5.0`, `GCC 11.3.0`).
2. Select configuration:
   - `PPC30_101` for physical `4PPC30.101G-23B` (`192.168.10.30`, VNC `:5900` configured for `4` connections / `100 ms` refresh, Web Mirror `:8080`).
   - `PPC30_Sim` for local ARsim (`Simulation=1`, `VA_BlitBitmap` fallback).
3. Build the selected configuration (`0 errors, 0 warnings`).
4. Transfer to the target PLC:
   - Supply your own legally obtained shareware assets (no `.wad` or `.pak` files are included in this repository):
     - `USER/Doom/doom1.wad` (`4,196,020 B`) for `DOOM`
     - `USER/Quake/id1/pak0.pak` (`18,689,235 B`) for `QUAKE`
   - `Hardware.hw` enables `AutomaticTransferOfUserfiles="on"`; temporarily stage both files under `ExtremePPC30/USER/` with `AddToUserPart="True" AdditionalUserDir="\USER"` in `Cpu.pkg` when transferring, then remove `USER/` and revert `Cpu.pkg` before committing.
   - After an online transfer that updates `PpcWebMirror`, perform one warm restart if a previous binary without `TcpClose()` cleanup held `:8080`.
5. Minimal VC4 requirements:
   - `Logical/VCShared/AlarmGroups/` (`AlarmSystem.alcfg`, `SystemAlarms.algrp`) links `vcalarm.br` so `vcrt` registers class `0x000A0001`.
   - `Logical/Visu/Fonts/Default.fninfo` (`Arial 9`) resolves `Source[local].Localizer[en]` cleanly at startup.
   - `PrgExtreme` waits 2.5 s after boot before calling `VA_Setup` / `VA_Saccess` so `VCVisu` finishes creating `ulVisapiCS`.

## Tools (`tools/`)

- `tools/capture_vnc.py`: Pure-Python RFB/VNC screenshot and touch-automation client (`--host`, `--port`, `--tap`, `--keys`, `--out`).
- `tools/stream_record_tcp.py`: Captures the `AsTCP` `:5901` indexed frame stream into an MP4 via `ffmpeg`.

```bash
python3 tools/capture_vnc.py --host 192.168.10.30 --out screen.png
python3 tools/stream_record_tcp.py --host 192.168.10.30 --seconds 20 --out doom.mp4
```

## License

- Original framework, HAL, DSP, Edge AI, NEON 3D rasterizer, control lab, 2D CFD solver, Web Mirror, widgets, sample application, tooling, and docs: **MIT License** — see [LICENSE](LICENSE).
- Upstream `doomgeneric` / id Software files inside `ExtremePPC30/Logical/PrgExtreme/` and `WinQuake` / id Software files inside `ExtremePPC30/Logical/PrgQuake/`: **GNU GPL-2.0** (upstream headers preserved) — see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- No copyrighted `.wad` or `.pak` game data is distributed.
