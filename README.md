# SoundStep

A lightweight, low-latency, open-source Windows desktop audio processor for
competitive tactical gaming (PUBG: Battlegrounds). It captures **only**
`TslGame.exe`'s audio via the Windows Application Loopback API, applies a
PUBG-tuned DSP chain, and routes the result to your default playback device.

<p align="center">
  <img src="docs/SoundStep.png" alt="SoundStep interface" width="640">
</p>

It is **pure audio signal processing** — no game-memory reads, no DLL
injection/hooks, no interaction with BattlEye/ACE, and no virtual audio cable.
It operates entirely at the OS audio-engine level.

## Features

- **Process-isolated capture** (`AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK`)
  of `TslGame.exe` at 48 kHz float32 stereo.
- **Auto-engage / auto-release:** starts capturing and processing when the game
  launches, and stops when it closes.
- **PUBG-tuned DSP chain:**
  - 4th-order high-pass (default 100 Hz) to strip red-zone/vehicle rumble.
  - 3-band minimum-phase footstep EQ (thud / stomp / scuff).
  - Upward compressor to lift distant/crouch footsteps (20–50 m).
  - Transient shaper to add attack punch.
  - Mid/Side self-footstep suppressor (ducks center-panned own steps).
  - Downward compressor ("Gun reduce") to tame loud gunshots *without* touching footsteps.
  - Lookahead brickwall limiter to cap gunshots/flashbangs/vehicles.
- **Phase-coherent processing** — linked stereo gain and identical L/R filters
  preserve HRTF/azimuth/elevation cues.
- **Low latency & low CPU** — lock-free SPSC ring buffers, wait-free config
  updates (no locks or allocations on the audio thread), MMCSS *Pro Audio*
  threads, `IAudioClient3` low-latency render path, <1% CPU.
- **Dark custom UI** — rotary knobs, toggle switches, presets, and a live output
  level meter:
  - master on/off toggle (window, tray icon, and `F8` hotkey);
  - per-feature toggles (EQ, upward compressor, transient shaper,
    self-footstep suppressor, limiter);
  - 9 tuning knobs (high-pass, 3-band EQ, distant lift, transient punch,
    self-step depth, gun reduce, ceiling);
  - presets (**Footstep** / **Balanced** / **Gunshot-safe**);
  - **persistent settings** — preset, knob positions, feature toggles and the
    master bypass are saved to `%APPDATA%\SoundStep\settings.ini` as you change
    them and restored on the next launch (delete the file to reset to defaults).

## No ban risk

SoundStep operates **only on the Windows audio engine**, exactly like your
gaming headset's software or a system-wide equalizer:

- It **does not read PUBG's memory**, open its process, or attach a debugger.
- It **does not modify any game files** and **does not inject/hook any DLL**
  into the game.
- It **sends nothing to the game** — it only reads the audio the OS has already
  mixed for `TslGame.exe` and re-renders it to your output device.

BattlEye/ACE watch *inside* the game process; SoundStep never goes inside it.
The game is not even aware the capture exists.

## Requirements

- **Windows 10 build 20348 (Server 2022) or Windows 11** — process loopback
  capture is not available on earlier Windows 10 consumer builds.
- 64-bit Windows.

## Download

Grab the latest `SoundStep.exe` from the
[Releases page](https://github.com/archangel00uk/SoundStepOS/releases) — no
installer, no dependencies. (Unsigned, so SmartScreen may prompt on first run.)

## Build

Requires Visual Studio 2022/2026 (MSVC) with the C++ workload, or CMake + MSVC.

```powershell
# From a "x64 Native Tools" (vcvars64) prompt:
cmake -S . -B build
cmake --build build --config Release
```

The executable is written to `build\Release\SoundStep.exe`.

## Run

1. Launch `SoundStep.exe`. A control window and a system-tray icon appear.
2. Launch PUBG. The tool detects `TslGame.exe` and engages processing
   automatically (status line updates to show the PID).
3. Adjust knobs, toggle features, or switch presets live in the window, or
   right-click the tray icon. Press `F8` to toggle processing on/off.
4. Closing the window hides it to the tray; use the tray **Exit** to quit
   (or close the console).

> **Tip:** SoundStep renders to the Windows **default playback device** and does
> not mute the game — you hear the game's own audio plus the processed layer. If
> you hear no effect, check that the default playback device is the one you
> listen through, and that any virtual mixer in the path (e.g. Elgato Wave Link)
> routes SoundStep's stream to an audible channel. For the lowest render
> latency, make sure the game is not running and no other app holds the device
> in exclusive mode when the tool engages.

## Tuning

Presets live in `src/gui/presets.h`; every underlying DSP parameter is in
`src/config.h` (`struct Config`). See [`docs/TUNING_GUIDE.md`](docs/TUNING_GUIDE.md)
for a full calibration workflow using Training Mode / Replay recordings and a
spectrum analyzer.

## Architecture

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for the thread model,
ring-buffer design, WASAPI details, and the DSP pipeline description.

## Notes & limitations

- **Format:** follows the default device's mix rate and channel count — the
  loopback is downmixed to stereo for processing, then upmixed back to the
  device (front L/R) on output. No resampling is needed since the DSP runs at
  the device's native rate.
- **Self-footstep suppression** is a time-domain Mid/Side duck; a dead-ahead or
  dead-behind enemy is also center-panned and may be partially ducked (see the
  tuning guide for a proposed spectral-gating extension).
- **Additive by design:** the game is never muted — its own audio keeps playing
  and the processed layer is mixed on top of it, so both are heard.
- The preset/knob UI is live and persists across runs; fine-grained DSP defaults
  are still edited in `src/config.h` and `src/gui/presets.h` and rebuilt.

## Disclaimer

This project is for audio enhancement and does not modify or read game memory,
does not inject code into any process, and does not interfere with anti-cheat
software. Use in accordance with the game's terms of service.
