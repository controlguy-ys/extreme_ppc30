# ExtremePPC30

Direct-framebuffer custom HMI framework and real-time engineering showcase for the **B&R Power Panel C30 (`4PPC30.101G-23B`)** running **Automation Runtime 6.6.3**.

Instead of relying on heavy VC4 widget trees, `ExtremePPC30` allocates a single `1024×600` 32-bpp BGRA backbuffer in cached DRAM, renders **10 tabs** of immediate-mode UI widgets alongside DSP, **Edge AI fault classification**, **ARM NEONv1 Q15 3D rasterization**, **500 Hz RK4 control**, **2D Navier-Stokes CFD**, **ARM NEONv1 4-ray SIMD ray tracing & 3D SDF raymarching**, a **bootable RISC-V 32-bit Linux 6.1.14 + BusyBox VM**, an **x86 PC XT emulator (`8086tiny` + FreeDOS + CGA/Hercules graphics)**, **DOOM**, and **Quake 1**, and pushes only explicitly registered **dirty rectangles** straight to the TI AM335x DMA framebuffer using VFPv3 64-byte burst writes (`vldmia`/`vstmia {d0-d7}`). An embedded **Zero-VNC HTML5 Web Mirror, Remote Touch & Serialized Keyboard** server (`AsTCP` `:8080`) streams PackBits-RLE RGB565 frames directly from the backbuffer to any browser. VNC mirroring (`:5900`) runs in a second atomic pass per frame (single union dirty notification) to avoid mid-frame tearing, with automatic fallback to `IGraphicContext::DrawBlitColorToColor` and `VA_BlitBitmap` for ARsim or unsupported targets.

> **Unofficial R&D Project**: This repository is an independent technical demonstration with no affiliation with or endorsement by B&R Industrial Automation GmbH / ABB or id Software LLC. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Screenshots (Live `4PPC30.101G-23B` Captures)

| MONITOR (`35–38 FPS`, 10-Tab Bar, `:8080 ON`) | SCOPE (FFT Waterfall + On-PLC Edge AI Classifier) |
| --- | --- |
| ![MONITOR Screen](docs/images/ppcui_monitor.png) | ![SCOPE Screen](docs/images/ppcui_scope.png) |

| TWIN — `ROBOT` (NEON Q15, `90` tris, `9.0 ms`, `18 FPS`) | TWIN — `DUAL` (NEON Q15, `172` tris, `12.0 ms`, `18 FPS`) |
| --- | --- |
| ![3D TWIN ROBOT](docs/images/ppcui_twin3d.png) | ![3D TWIN DUAL](docs/images/ppcui_twin3d_dual.png) |

| TWIN — `CNC` (NEON Q15, `48` tris, `19.0 ms`, `15 FPS`) | CTRL (500 Hz RK4 Double Inverted Pendulum LQR, `38 FPS`) |
| --- | --- |
| ![3D TWIN CNC](docs/images/ppcui_twin3d_cnc.png) | ![CTRL Screen](docs/images/ppcui_ctrl.png) |

| FLUID (Interactive 2D Navier-Stokes CFD, `16 FPS`) | RAY — `WHITTED` (NEON 4-Wide, `66 ms`, `9 FPS`) |
| --- | --- |
| ![FLUID CFD Screen](docs/images/ppcui_fluid.png) | ![NEON Whitted Ray Tracer](docs/images/ppcui_ray_whitted.png) |

| RAY — `METABALL` (3D SDF Liquid Chrome, `86 ms`, `7–8 FPS`) | RAY — `MANDEL` (Power-8 Mandelbulb 3D Fractal, `2 FPS`) |
| --- | --- |
| ![3D SDF Metaballs](docs/images/ppcui_ray_metaball.png) | ![3D Mandelbulb Fractal](docs/images/ppcui_ray_mandel.png) |

| LINUX (RISC-V `rv32ima` Linux 6.1.14 Boot, `~6.3 s`) | LINUX Shell (`root`, `uname -a`, `free`, `54–59 FPS` UI) |
| --- | --- |
| ![RISC-V Linux Boot](docs/images/ppcui_linux.png) | ![RISC-V Linux Root Shell](docs/images/ppcui_linux_shell.png) |

| DOS (`8086tiny` FreeDOS `VER`/`DIR`, `1,664 KIPS`, `56 FPS`) | DOS CGA (`ALLEYCAT.EXE` `320×200` 2×, `697 KIPS`, `27 FPS`) |
| --- | --- |
| ![FreeDOS 80x25 Text Console](docs/images/ppcui_dos.png) | ![Alley Cat CGA 2x Graphics](docs/images/ppcui_dos_gfx.png) |

| Web Mirror (`http://192.168.10.30:8080`, Zero-VNC HTML5) | DOOM Tab (On-Screen Touch Controller + `HMI` Pill) |
| --- | --- |
| ![HTML5 Web Mirror](docs/images/web_mirror.png) | ![DOOM Touch Overlay](docs/images/doom_touch.png) |

| DOOM E1M1 Combat (`320×200` → `960×600` Direct HW FB) | QUAKE (`PrgQuake` WinQuake 3D, `18 FPS`, Touch Overlay) |
| --- | --- |
| ![DOOM E1M1 Combat](docs/images/doom_combat.png) | ![Quake 1 3D Live](docs/images/quake_3d.png) |

## Measured Hardware Performance

Tested on physical **B&R `4PPC30.101G-23B`** (TI AM335x ARM Cortex-A8 1 GHz, `1024×600`, 32-bpp BGRA, pitch `4096 B`, AR `6.6.3`, VC `6.5.0`, GCC `11.3.0`, `-O3 -fno-strict-aliasing -mfpu=neon`):

| Tab / Workload | Render Path | Framebuffer Update / Transport | Measured Performance | Notes |
| --- | --- | --- | --- | --- |
| `MONITOR` | Direct AM335x `pHwFB` (`HW`) | Explicit dirty rects (`DT 27%`, `9–10 ms` blit) | **`35–38 FPS`** | Active VNC + `:8080 ON`, `100 Hz` touch polling |
| `SCOPE` (FFT + Edge AI) | Direct AM335x `pHwFB` (`HW`) | Explicit dirty rects (`DT 23%`) | **`26–28 FPS`** | 256-pt Hann Radix-2 FFT + MLP/AE (`CHIRP` → `SWEEP/IMB 100%`, `RESON` → `BEARING 100%`) |
| `TWIN` — `ROBOT` | Direct AM335x `pHwFB` (`HW`) | ARM NEONv1 + Q15 Z-buffer (`DT 67%`) | **`18 FPS`** | `90` tris, `9.0 ms` rasterizer (down from `21 ms` scalar) |
| `TWIN` — `DUAL` | Direct AM335x `pHwFB` (`HW`) | ARM NEONv1 + Q15 Z-buffer | **`18 FPS`** | `172` tris, `12.0 ms` rasterizer, `CLEAR 849 mm SAFE` |
| `TWIN` — `CNC` | Direct AM335x `pHwFB` (`HW`) | ARM NEONv1 + Q15 Z-buffer | **`15 FPS`** | `48` tris, `19.0 ms` rasterizer |
| `CTRL` (Inverted Pendulum) | Direct AM335x `pHwFB` (`HW`) | Explicit dirty rects (`DT 47%`) | **`38 FPS`** | `500 Hz` RK4 (`5 × 2 ms` substeps/tick), LQR double + energy swing-up |
| `FLUID` (2D CFD) | Direct AM335x `pHwFB` (`HW`) | Explicit dirty rects (`DT 51%`) | **`16 FPS`** | `80×56` Jos Stam Stable Fluids + Turbo colormap, `18.0 ms` solver, `MAX VEL 2.47` |
| `RAY` — `WHITTED` | Direct AM335x `pHwFB` (`HW`) | ARM NEONv1 4-ray SIMD (`160×116` ×4) | **`9 FPS`** | `41,628 rays/f`, `66.0 ms` trace, `0.63 MR/s` (`320×232` opt-in: `3 FPS`, `177K rays/f`) |
| `RAY` — `METABALL` | Direct AM335x `pHwFB` (`HW`) | 3D SDF raymarch (`160×116` ×4) | **`7–8 FPS`** | `18,560 rays/f`, `86.0 ms` trace, 5 smooth-min liquid chrome blobs |
| `RAY` — `MANDEL` | Direct AM335x `pHwFB` (`HW`) | Power-8 Mandelbulb DE (`160×116` ×4) | **`2 FPS`** | `18,560 rays/f`, `569–572 ms` trace, finite-difference normals + glow |
| `LINUX` (`rv32ima`) | Direct AM335x `pHwFB` (`HW`) | VT100 dirty-rect (`DT 1–4%`) | **`54–59 FPS` UI** | Real Linux `6.1.14` + BusyBox, `~6.3 s` boot, `4.78 MIPS` peak, `20 MB` guest RAM |
| `DOS` (`8086tiny`) | Direct AM335x `pHwFB` (`HW`) | 80×25 CRT (`DT 1%`) / CGA 2× (`DT 43%`) | **`56–59 FPS` / `27 FPS`** | FreeDOS (`1,664–1,668 KIPS`), `ALLEYCAT.EXE` CGA `320×200` 2× (`697 KIPS`), `~2.7 MB` RAM |
| `DOOM` | Direct AM335x `pHwFB` (`HW`) | 16-px chunk-diff skip + L1 row buffer | **`25–26 FPS`** | `26.6–30 FPS` via `:5901` TCP stream; `doom1.wad` RAM preload |
| `QUAKE` (`PrgQuake`) | Direct AM335x `pHwFB` (`HW`) | 64-byte chunk-diff skip (`320×200` → `960×600`) | **`18 FPS`** | Full 3D WinQuake software engine; `pak0.pak` `18.7 MB` RAM preload |
| `PPC30-BareOS v1.0` | Bare-metal ARMv7-A (`0x8E000000`, zero RTOS) | Direct LCDC DMA + VFPv3 64B burst + CPSW UDP `:4444` | **`74 FPS` (`~81 FPS` wall)** | `893` frames in `11.0 s` wall (`11,940` timer ticks), `49` UDP beacons |
| Web Mirror (`:8080`) | Backbuffer (`PW56` RLE) | `AsTCP` HTTP/1.1, 4 slots, `/t`, `/k`, `/api` | **`7–9 FPS`** (`MONITOR`/`LINUX`/`DOS`) | `512×300` RGB565 PackBits-RLE (~`33 KB`/frame), FIFO-queued keyboard → `LINUX` / `DOS` |

Both AS6 configurations (`PPC30_101` hardware and `PPC30_Sim` ARsim) build with **`0 errors, 0 warnings`**.

## Architecture

```mermaid
flowchart LR
    Main["Main.c (_INIT / _CYCLIC / _EXIT)"] --> App["PpcUiSampleApp (10-tab scheduler)"]
    App --> Touch["PpcHalTouch (100 Hz VA_GetTouchAction + /t)"]
    App --> Core["PpcUiCore / PpcUiFont / PpcUiWidgets"]
    App --> FFT["PpcDspFft (256-pt Radix-2 + Inferno)"]
    FFT --> AI["PpcAiDiag (MLP + Autoencoder)"]
    App --> Twin["PpcAppTwin3D (NEONv1 Q15 IK + Z-buffer)"]
    App --> Ctrl["PpcAppCtrlLab (500 Hz RK4 + LQR)"]
    App --> Fluid["PpcAppFluid (2D Navier-Stokes CFD)"]
    App --> Ray["PpcAppRay (NEONv1 4-ray Whitted + SDF + Mandelbulb)"]
    App --> Linux["PpcAppLinux (mini-rv32ima Linux 6.1.14 + VT100)"]
    App --> Dos["PpcAppDos (8086tiny FreeDOS + CGA/Hercules)"]
    App --> Doom["DoomPort (doomgeneric + w_file_br)"]
    App -->|"ActiveScreen == 9"| Quake["PrgQuake (WinQuake 3D, static BSS)"]
    Core --> Disp["PpcHalDisplay (1024x600 BGRA + dirty rects)"]
    FFT --> Disp
    Twin --> Disp
    Ctrl --> Disp
    Fluid --> Disp
    Ray --> Disp
    Linux --> Disp
    Dos --> Disp
    Doom --> Disp
    Disp -->|"Pass 1: ARM32 direct"| HwFB["AM335x DMA pHwFB (VFPv3 64B bursts)"]
    Quake -->|"64B chunk-diff"| HwFB
    Disp -->|"Pass 2: atomic union"| VncFB["pVncFB (:5900, 4 clients, 100 ms)"]
    Quake --> VncFB
    Disp -->|"ARsim / fallback"| VA["DrawBlitColorToColor -> VA_BlitBitmap"]
    Disp --> Web["PpcWebMirror (AsTCP :8080, PW56 RLE, /t /k /api)"]
    Web --> Touch
    Web --> Linux
    Web --> Dos
    Doom --> Stream["DoomStream4PPC30 (AsTCP :5901)"]
```

### Module Layout

#### `ExtremePPC30/Logical/PrgExtreme/` (`bur_heap_size = 36 MB`)

- `PpcHalDisplay.h/.c`: Shared `1024×600` 64-byte-aligned backbuffer, explicit dirty-rect queue, lazy `VA_Setup(1, "Visu")` handle unwrap, AM335x `pHwFB` / atomic `pVncFB` two-pass flush, VFPv3 `fast_burst_copy64`, and safe `GC`/`VA_BlitBitmap` fallback.
- `PpcHalTouch.h/.c`: Unified **100 Hz** `VA_GetTouchAction` poller (`{status, y, x}` struct order) with edge tracking and remote Web Mirror pointer injection (`1.5 s` watchdog release).
- `PpcUiFont.h/.c`: Built-in printable ASCII `0x20–0x7E` `5×7` bitmap font with scaling and centered layout helpers.
- `PpcUiCore.h/.c`: Dark industrial palette, 65-entry Q14 sine/cosine LUT, unrolled 64-bit `PpcUi_Clear`, primitives, 270° ring arcs, and `"B&R PPC30"` brand badge.
- `PpcUiWidgets.h/.c`: Immediate-mode **10-tab** `NavBar` (`MON`, `SCOPE`, `TWIN`, `CTRL`, `FLUID`, `RAY`, `LINUX`, `DOS`, `DOOM`, `QUAKE`) + partial `NavBarUpdateStats` (`DT%`, `FPS`, `HW`/`VA`, `WEB`), `Card`, `Button`, `Toggle`, draggable `Slider`, `ArcGauge`, dual-channel `Scope`, and `Spectrum`.
- `PpcDspFft.h/.c`: 256-point Hann-windowed iterative Cooley-Tukey Radix-2 FFT (`100 Hz`, `0.39 Hz` bin resolution), Inferno waterfall spectrogram, and interactive touch frequency cursor.
- `PpcAiDiag.h/.c` & `PpcAiDiagWeights.h`: On-PLC Edge AI vibration fault classifier (MLP + Autoencoder anomaly detector) on live FFT bins.
- `PpcAppTwin3D.h/.c`: ARM NEONv1 Q15 integer software triangle rasterizer with 16-bit Z-buffer, analytical 3-DOF IK, 6-DOF FK chain, and 5 scenes (`ROBOT`, `DUAL`, `CNC`, `ORBIT`, `MANUAL`).
- `PpcAppCtrlLab.h/.c`: Nonlinear Lagrangian double inverted pendulum and cart-pole integrated at `500 Hz` (5 RK4 substeps/tick), LQR stabilization, energy swing-up, and touch kicks.
- `PpcAppFluid.h/.c`: Interactive `80×56` 2D incompressible Navier-Stokes CFD solver (Jos Stam Stable Fluids + vorticity confinement + Turbo colormap) with `TUNNEL`, `DUAL`, and `TANK` presets.
- `PpcAppRay.h/.c`: Real-time **ARM NEONv1 4-ray packet** Whitted ray tracer (`WHITTED`, chrome/orange/cyan reflective spheres + anti-aliased checkerboard floor + shadow rays + 1-bounce reflections, `skip_id` self-intersection elimination) and 3D SDF raymarchers (`METABALL` 5-blob smooth-min, `MANDEL` power-8 Mandelbulb DE with finite-difference normals). Includes touch-drag camera orbit, `LIGHT AZ` / `REFLECT` / `ZOOM` sliders, and `RES: 160 / 320` toggle.
- `PpcAppLinux.h/.c`, `mini-rv32ima.h`, `default64mbdtc.h`: Embeds **CNLohr `mini-rv32ima` (MIT)** using alignment-safe `memcpy` memory-bus helpers (`MINIRV32_CUSTOM_MEMORY_BUS`). Lazily preloads `USER/Linux/Image` in `64 KB` async `FileRead` chunks into a `20 MB` guest RAM block, patches the DTB RAM size, runs up to `5 ms`/tick with `WFI` idle throttling, renders a `69×23` VT100/ANSI phosphor terminal, and provides one-tap quick commands (`uname -a`, `cpuinfo`, `free`, `ls -la /`, `ps`, `dmesg`, `ROOT`, `^C`, `BOOT`), a 4-row touch QWERTY keyboard, and browser keyboard input via `/k?c=NN`.
- `PpcAppDos.h/.c`: Embeds **Adrian Cable `8086tiny` rev. 1.25 (MIT)** ported for ARMv7 (`signed char` explicit casts, alignment-safe `rd_u32`/`wr_u32`/`rd_i16`/`wr_i16`, synthetic `clock_ms()` RTC, in-RAM async `FileIO` disk backend for `USER/Dos/bios`, `USER/Dos/fd.img`, and optional `USER/Dos/hd.img`). Renders `80×25` ANSI/CGA text (`9×14` cells + 4-row touch QWERTY keyboard), CGA `320×200` 4-color upscaled 2× (`640×400`, port `0x3D9` palette tracking + held D-Pad/action Touch Game Bar), and Hercules `720×348` monochrome 1:1, with quick commands (`VER`, `DIR`, `MEM`, `ALLEYCAT`, `CLS`, `ESC`, `RET`, `^C`, `BOOT`).
- `PpcWebMirror.h/.c`: Zero-VNC embedded HTTP/1.1 frame mirror, remote touch & serialized keyboard server (`AsTCP` `:8080`, 4 concurrent slots, synchronous `TcpClose()` cleanup on `_EXIT`): serves minimal HTML5 canvas (`/`) with bottom-right FPS/fullscreen pill (`#b`), `512×300` RGB565 PackBits-RLE frames (`/f`, `PW56`), remote touch (`/t?x=&y=&d=`), FIFO-queued keyboard forwarding (`/k?c=`, including `Escape` and Arrow keys routed to `DOS` or `LINUX`), and live JSON telemetry (`/api`).
- `PpcUiSampleApp.h/.c`: Ten-tab orchestrator (`MON`, `SCOPE`, `TWIN`, `CTRL`, `FLUID`, `RAY`, `LINUX`, `DOS`, `DOOM`, `QUAKE`).
- `Doom*4PPC30.*`, `w_file_br.c`, and upstream `doomgeneric`: Optional DOOM tab (`USER/Doom/doom1.wad`) and `:5901` TCP streamer.

#### `ExtremePPC30/Logical/PrgQuake/` (`bur_heap_size = 32 MB`)

- Standalone AR6 task running upstream **id Software Quake 1 (`WinQuake`, GPL-2.0)** software 3D engine lazily when `gPpcUi.ActiveScreen == 9`.
- `sys_br.h/.c`, `vid_br.c`, `in_br.c`: Async `USER/Quake/id1/pak0.pak` RAM preloader, independent RAM demo reader (`demo1.dem`–`demo3.dem`), `320×200` → `960×600` 64-byte chunk-diff blit with `WebActive` mirroring, and 16-button touch overlay.
- **Stack-safety adaptation**: 20+ large local stack arrays moved to `static` BSS (`≤ 4096 B` max frame verified via `arm-eabi-objdump`).

#### `bare_os/` & `ExtremePPC30/Logical/PrgBare/` (`PPC30-BareOS v1.0`)

Standalone ARMv7-A bare-metal demo OS (`13,714 B`, zero libc/libm, zero RTOS) launched directly from DDR3 RAM via a `kexec`-style handoff from `PrgBare`:

- **Safety model**: 100% DDR3 RAM execution with **zero eMMC / flash / bootloader writes**. `_INIT` always clears `gBareOs.ArmMagic` and `gBareOs.LaunchCmd` to `0` so it never auto-launches on boot. Launching requires explicit two-key arming (`gBareOs.ArmMagic == 0x42415245` and `gBareOs.LaunchCmd == 1`). At the end of `HoldSeconds` (default `12 s`, clamped `2–60 s`) or the `HoldSeconds * 75` frame limit, `PPC30-BareOS` triggers `PRM_RSTCTRL` (`0x44E00F00`) to reboot cleanly back into Automation Runtime.
- **Handoff (`PrgBare`)**: Probes live CPU/MMU/FB registers in SVC mode (`0x13`), verifies the `halWatchdogDeinit()` prologue at `0x004FB058` to disable the external `I2C0` `bur-rstctl@75` hardware watchdog (`reg=1, bit=5`) while AR6 drivers are active, builds a 4 GB 1:1 section table plus a 1 KB L2 trampoline page, cleans/invalidates all L1+L2 caches, disables the MMU, copies `boot_info` to `0x8E0FF000` and `bare_os.bin` to `0x8E000000`, and branches to `_vectors`.
- **Bare-metal kernel (`bare_os/`)**: Installs its own `VBAR = 0x8E000000`, `TTBR0 = 0x8E100000` (WBWA cacheable code/backbuffer, Normal Non-Cacheable framebuffer `0x8FBEF040` and CPSW TX section `0x8E500000`), VFPv3/NEON, `DMTimer2` IRQ `#68` tick handler, `1024×600` direct LCDC DMA renderer (live telemetry + plasma + 3D wireframe cube), and an AM335x CPSW Dual-EMAC directed-TX (`TO_PORT_EN | TO_PORT=1`, descriptor flag `0xE0110000`, source MAC from `CTRL_MAC_ID0_LO/HI`) UDP subnet-broadcast beacon (`192.168.10.255:4444`).
- **Build**: Run `bare_os/build.ps1` (AS6 `arm-eabi-gcc`) to regenerate `ExtremePPC30/Logical/PrgBare/BareOsImage.h`, then build `PPC30_101` / `PPC30_Sim` in AS6. Prebuilt `.elf`/`.bin`/`.o` outputs are excluded from Git.

Live wire-captured UDP `:4444` telemetry on physical `4PPC30.101G-23B` (`HoldSeconds = 12`, `0` flash writes, `49` unique broadcast beacons / `98` dual-socket events captured with `45` unique beacons arriving strictly while `TCP :11169` was `DOWN`):

| Metric | Live Captured Value |
| --- | --- |
| `MIDR` | `0x413FC082` (TI AM335x Cortex-A8 r3p2) |
| `CPSR` | `0x20010113` (SVC mode `0x13`, IRQ enabled) |
| `VBAR` vs `AR6_VBAR` | `0x8E000000` vs `0x00020000` |
| `TTBR0` | `0x8E100000` (BareOS 1:1 L1 table) |
| `LCDC_PID` / `FB0` | `0x4F201000` / `0x8FBEF040` |
| Bare-Metal Run | `MS=0..11940` ticks (`11.016 s` wall time; `DMTimer2` assumed 24 MHz on a 26 MHz crystal ≈ `1083 Hz`), `FRAMES=0..893`, `FPS=74` (`~81 FPS` wall-clock) |
| Total Offline Duration | `21.969 s` (automatic reboot + full recovery to `RUN`, `gPpcUi.DirectFbActive = true`, `gPpcUi.Fps = 38`, `gBareOs.StatusText = "READY M=13 WDT=1 FB=8FBEF040"`) |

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

## Build & Deploy (Automation Studio 6)

1. Open `ExtremePPC30/ExtremePPC30.apj` in **Automation Studio 6** (`AR 6.6.3`, `VC 6.5.0`, `GCC 11.3.0`).
2. Select configuration:
   - `PPC30_101` for physical `4PPC30.101G-23B` (`192.168.10.30`, VNC `:5900` configured for `4` connections / `100 ms` refresh, Web Mirror `:8080`).
   - `PPC30_Sim` for local ARsim (`Simulation=1`, `VA_BlitBitmap` fallback).
3. Build (`0 errors, 0 warnings`).
4. Transfer to the target PLC:
   - Supply your own external guest/game assets (none are included in this repository):
     - `USER/Linux/Image` (`3,476,752 B`, from [`cnlohr/mini-rv32ima-images`](https://github.com/cnlohr/mini-rv32ima-images) `linux-6.1.14-rv32nommu-cnl-1.zip`) for `LINUX`
     - `USER/Dos/bios` (`7,665 B`) & `USER/Dos/fd.img` (`1,474,560 B`, optional `USER/Dos/hd.img`) from [`adriancable/8086tiny`](https://github.com/adriancable/8086tiny) for `DOS`
     - `USER/Doom/doom1.wad` (`4,196,020 B`) for `DOOM`
     - `USER/Quake/id1/pak0.pak` (`18,689,235 B`) for `QUAKE`
   - `Hardware.hw` enables `AutomaticTransferOfUserfiles="on"`; temporarily stage those files under `ExtremePPC30/USER/` with `AddToUserPart="True" AdditionalUserDir="\USER"` in `Cpu.pkg` when transferring, then remove `USER/` and revert `Cpu.pkg` before committing.
5. Minimal VC4 requirements:
   - `Logical/VCShared/AlarmGroups/` links `vcalarm.br` so `vcrt` registers class `0x000A0001`.
   - `Logical/Visu/Fonts/Default.fninfo` (`Arial 9`) resolves `Source[local].Localizer[en]` cleanly at startup.
   - `PrgExtreme` waits 2.5 s after boot before calling `VA_Setup` / `VA_Saccess` so `VCVisu` finishes creating `ulVisapiCS`.

## Tools (`tools/`)

- `tools/capture_vnc.py`: Pure-Python RFB/VNC screenshot and touch-automation client.
- `tools/stream_record_tcp.py`: Captures the `AsTCP` `:5901` indexed frame stream into an MP4 via `ffmpeg`.

```bash
python3 tools/capture_vnc.py --host 192.168.10.30 --out screen.png
python3 tools/stream_record_tcp.py --host 192.168.10.30 --seconds 20 --out doom.mp4
```

## License

- Original framework, HAL, DSP, Edge AI, NEON 3D rasterizer, control lab, 2D CFD solver, NEON ray tracer & SDF raymarcher, RISC-V Linux VM integration, Web Mirror, widgets, tooling, and docs: **MIT License** — see [LICENSE](LICENSE).
- `mini-rv32ima.h` / `default64mbdtc.h`: **MIT License** (`cnlohr/mini-rv32ima`).
- `PpcAppDos.c` x86 PC XT emulator core: **MIT License** (`adriancable/8086tiny` rev. 1.25).
- Upstream `doomgeneric` (`PrgExtreme`) and `WinQuake` (`PrgQuake`): **GNU GPL-2.0** (upstream headers preserved) — see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- No copyrighted `.wad`, `.pak`, `.img`, `bios`, or prebuilt Linux kernel `Image` binaries are distributed.
