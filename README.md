# RocketLeagueTAS

**Copyright (c) 2026 BernardoAurelioGuilherme.**

RocketLeagueTAS is a BakkesMod plugin bundle for recording Rocket League shots
and playing them back in offline or LAN matches. The project is adding LAN
hosting and joining directly to its own companion plugin, so the goal is to
use these LAN controls without needing the separate Rocket Plugin. The bundle
contains two plugin DLLs, which appear as separate settings entries in
BakkesMod:

- `RocketLeagueTAS.dll` records and replays the local car's controller input,
  restores the recorded starting car and ball state, and saves named shots.
- `RocketLeagueTASLAN.dll` provides built-in LAN host/join controls, including
  arena, mode, bot difficulty, player slots, and direct IP/port settings. It
  also includes individually configurable bot profiles and a 2D loadout
  preview; Rocket Plugin is not intended to be a dependency.

## Features

- Record, play, stop, update, and retry shot attempts from frame zero.
- Save and select named shots in the plugin menu; shot files use the `.rltas`
  format (version 6; versions 1–5 remain loadable).
- Restore the starting car and ball state for repeatable attempts.
- Scale local car velocity changes on ball contact from 1.0x to 5.0x, in 0.1x
  steps. The multiplier applies immediately and its maximum ball speed cap is
  raised to match.
- Change the ball hit multiplier while recording or playing; the value is
  stored at the current TAS input frame and restored on retries.
- Host or join a basic LAN match from the separate RocketLeagueTASLAN settings
  entry. Friends outside your local network can join using the host's VPN IP;
  VPN setup remains external to the plugin.
- Set a shared match bot difficulty and configure up to seven bot profiles with
  names, teams, team/accent palette IDs, and equipable cosmetics from the local
  item catalog, including painted items, finishes, banners, and goal effects.
  The preview is a 2D loadout mockup rather than a live 3D car render.

The plugin records car inputs only. It does not record or replay other players'
inputs. These tools are intended for offline and LAN sessions with BakkesMod
available, not public online matchmaking.

## Install

1. Download the Windows x64 plugin ZIP from the latest release.
2. Copy both `RocketLeagueTAS.dll` and `RocketLeagueTASLAN.dll` to the BakkesMod plugins directory, usually
   `%APPDATA%\\bakkesmod\\bakkesmod\\plugins`.
3. In Rocket League, open the BakkesMod console and run `plugin load
   RocketLeagueTAS` and `plugin load RocketLeagueTASLAN`, or enable both from
   BakkesMod's plugin manager.
4. Open the BakkesMod F2 menu and select either plugin's settings entry.

## Build

The BakkesMod SDK import library uses Microsoft's C++ ABI, so build with Visual
Studio 2022 and CMake on Windows:

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

The two DLLs are written to `build/Release/`. The solution file
`RocketLeagueTAS.sln` builds both plugins in Visual Studio. GitHub Actions also
builds both Windows x64 DLLs for each workflow run; those temporary workflow
artifacts expire after 14 days.

## Shot editing

Create a shot in the desired starting setup, then record and refine it with
Play, Stop, and Update. Each retry begins at the first frame. Stopping stages a
candidate attempt; Update commits it. A ball hit multiplier change made during
a shot is queued for the next input frame and stored with that frame.

## Project status

The built-in LAN host/join panel avoids requiring Rocket Plugin. The project
owner has confirmed the host flow works; the new per-bot appearance settings
still need in-game validation because BakkesMod marks its bot-loadout setter as
experimental. Ball hit scaling and its saved TAS multiplier points should be
verified in your LAN setup. Physics and timing can vary with map, game version,
host, and match settings.

## Copyright and reuse

Copyright (c) 2026 BernardoAurelioGuilherme. All rights reserved. No
open-source license is included, so public visibility alone does not grant
permission to reuse, modify, or redistribute the code.
