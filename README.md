# ps1emu

<p align="center">
  <strong>A PlayStation 1 emulator prototype</strong><br>
  C++17 · Windows · Visual Studio
</p>

> **Early prototype:** compatibility varies by game. This project focuses on a
> readable implementation of the main PlayStation hardware blocks.

## What works

| Area | Current support |
|---|---|
| CPU | R3000A interpreter, COP0 exceptions, branch/load delays, COP2/GTE access |
| Graphics | GTE geometry and color commands; software GPU rasterizer and VRAM |
| Disc | CUE/BIN and ISO images, CD-ROM commands, sector FIFO and DMA |
| Video decode | Basic MDEC macroblock decoding, IDCT and DMA |
| Audio | 24 ADPCM voices mixed to stereo through the Windows audio device |
| Input | Digital pad protocol, keyboard and attached gamepads |

CD-DA and XA audio, analog controllers, memory cards, and accurate hardware
cycle timing are not implemented yet.

## How the pieces fit together

```mermaid
flowchart TB
    System --> CPU
    System --> Bus
    CPU <--> Bus
    CPU -->|COP2 commands| GTE
    Bus -->|MMIO| DMA
    Bus --> GPU
    Bus --> CDROM[CD-ROM]
    Bus --> MDEC
    Bus --> SPU
    Bus --> SIO0
    Bus --> Timers
    Bus --> IRQ
    DMA <--> RAM
    DMA <--> GPU
    DMA <--> CDROM
    DMA <--> MDEC
    DMA <--> SPU
    Frontend[Windows frontend] -->|controller input| SIO0
    GPU -->|frames| Frontend
    SPU -->|audio samples| Frontend
```

`System` owns the CPU and devices. The CPU uses `Bus` for memory accesses;
COP2 instructions call the GTE directly. The bus routes memory-mapped registers
to devices, while DMA moves words between RAM and hardware channels.

The timing model assigns two cycles to each instruction and advances devices
after every 32 instructions, passing 64 cycles per batch. The GPU tracks
scanlines and VBlank. DMA transfers currently complete immediately rather than
consuming bus cycles.

The CPU models its branch and load delays explicitly. The instruction after a
load sees the old register value; the instruction after a taken branch runs in
the delay slot. Exceptions in a delay slot save the branch address in EPC and
set the BD bit. Stores are ignored while COP0 cache isolation is enabled.

## Build and launch in Visual Studio

Install Visual Studio 2022 or newer with **Desktop development with C++** and a
Windows SDK.

1. Open [`vs/ps1emu.sln`](vs/ps1emu.sln).
2. Select `x64` and `Debug` or `Release`.
3. Set `ps1emu` as the startup project if it is not already selected.
4. Build the solution.

The repository contains no BIOS firmware or game data. To boot a game, put a
512 KiB BIOS dump from a console you own in a local `bios/` folder at the
project root. That folder and common game image formats are ignored by Git.

In Visual Studio, open **ps1emu Properties → Debugging** and put the disc path
in **Command Arguments**, for example `path\to\game.cue`. The debugger's working
directory is the project root, so relative paths resolve from there. If your
BIOS is elsewhere, put its path before the disc path in the arguments. Press
**F5** to launch.

You can also run the Release build from PowerShell in the project root:

```powershell
.\vs\bin\Release\ps1emu.exe path\to\game.cue
.\vs\bin\Release\ps1emu.exe path\to\bios.bin path\to\game.cue
.\vs\bin\Release\ps1emu.exe path\to\bios.bin --exe homebrew.exe
```

Drag a `.cue` or `.iso` file onto `ps1emu.exe` to start it. Hold **Tab** to
fast-forward; press **Esc** to quit.

## Controls

| Key | PlayStation button | Key | PlayStation button |
|---|---|---|---|
| Arrows | D-pad | Q / W | L1 / R1 |
| X / Z | Cross / Circle | 1 / 2 | L2 / R2 |
| S / A | Triangle / Square | Enter / Backspace | Start / Select |

## Extending the emulator

When adding a hardware component:

1. Add its class under `src/<device>/`.
2. Construct and own it in `System`.
3. For memory-mapped registers, add it to `BusDevices` and route the address
   range in `Bus::io_read()` and `Bus::io_write()`.
4. Call its `tick()` from `System::tick_devices()` if it needs timed updates.
5. Add its source files to `vs/psxcore.vcxproj` and cover its behavior in
   `psx_tests` where practical.

## Tests

The Visual Studio solution includes the `psx_tests` console project. Build the
solution, set `psx_tests` as the startup project, and run it. The tests cover
CPU, GPU, controller and disc behavior. They construct a synthetic BIOS and
temporary disc images, so they do not need firmware or game files.

## Source layout

```text
src/                  Emulator implementation
  cpu/                R3000A CPU and GTE
  gpu/                Command decoder and software rasterizer
  frontend/           Windows window, input and audio output
  ...                 One folder per hardware component
vs/                   Visual Studio solution and projects
tests/                Test source
```

## References

- [psx-spx](https://problemkaputt.de/psx-spx.htm) — Nocash PlayStation specifications
- [Rustation](https://github.com/simias/rustation), PCSX-Redux and DuckStation

## License

MIT — see [LICENSE](LICENSE).
