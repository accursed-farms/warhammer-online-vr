# Running WARVR on DXVK instead of dgVoodoo (experimental)

DXVK and dgVoodoo both sit between the game and your graphics card: the game draws with Direct3D 9, DXVK translates that
to Vulkan, dgVoodoo to Direct3D 11. The mod's zip includes DXVK's `d3d9.dll`; dgVoodoo is a separate download (see the
README).

**Status: tested by Ross Scott on Windows with SteamVR and a headset (2026-11-22): 90 fps across the board, including
the spots where dgVoodoo dropped frames, with GPU use up to about 80%.** Before that it was checked under Wine with a fake
headset (`tools/fakevr`, and the Linux test setup in [tools/linux-rig](https://github.com/lucastraba/warhammer-online-vr/tree/main/tools/linux-rig) on Lucas's fork). If something goes wrong, set
`log=on` and send `%TEMP%\WARVR.log`.

**Open problem (2026-12-04):** Ross sees the picture twitch when he turns his head in a busy place on DXVK, with the frame
counter still at 90 fps. Version 2026.12.04 adds `vk_sync` to address it. See
[Twitching or stutter when turning your head](#twitching-or-stutter-when-turning-your-head).

## Why

WAR is limited by one CPU thread. With dgVoodoo, every D3D9 call the game makes (twice per object in VR) appears to be
translated to D3D11 on that same thread (dgVoodoo is closed source, so this is what the measurements fit, not something
seen in its code). DXVK translates D3D9 to Vulkan and does most of that work on its own worker thread, so the game
thread has less to do. Flat-screen WAR players report noticeably higher frame rates with DXVK. In VR the mod issues every
world draw twice, so the translation cost matters even more.

DXVK also lets the mod hand the finished picture to SteamVR as a Vulkan image: no copy, no CPU readback. With dgVoodoo the
mod has to find dgVoodoo's private D3D11 device first (the "GPU path"), and falls back to a slow CPU copy if it can't.

## Setup

1. Start **SteamVR first**, then the game. (DXVK asks SteamVR which Vulkan extensions it needs at the moment the game
   creates its D3D9 device. If SteamVR isn't running then, the hand-off can't work and the mod falls back to the CPU path.)
2. Remove dgVoodoo's `D3D9.dll` (and its `D3DImm.dll`, `DDraw.dll`) from the Warhammer folder. Keep a backup.
3. The mod's zip includes DXVK's 32-bit `d3d9.dll` (version 3.1.1), so unzipping it into the Warhammer folder is enough.
   If you want another DXVK version, download it from https://github.com/doitsujin/dxvk/releases and copy
   **`x32\d3d9.dll`** into the Warhammer folder (WAR.exe is 32-bit; the x64 one will not load). DXVK needs a Vulkan 1.3
   capable GPU and driver.
4. Install WARVR as usual (`dinput8.dll`, `openvr_api.dll` next to WAR.exe), start the game, load a character.
   VR switches on by itself in the world (`Ctrl+Shift+Numpad*` toggles it).

Nothing else changes; `vk_path=auto` is the default. `vk_path=off` in WARVR.ini disables the hand-off.

## Twitching or stutter when turning your head

**What Ross sees (2026-12-04, Pimax headset, 90 Hz):** on DXVK the picture twitches when he turns his head facing a busy
place such as a fort, and is mostly fine facing away, while the frame counter still says 90 fps. On dgVoodoo the same spot
runs at about 75 fps with no twitching, and 90 fps facing away. It began around SteamVR and Pimax software updates in
early December 2026.

**The likely cause, not confirmed.** This comes from reading the code of the mod, DXVK, OpenVR and Proton. Nobody has
confirmed it in a headset yet. Two gaps in the DXVK path:

1. Nothing made the game wait for the graphics card. While in VR the mod skips the game's normal `Present`, which is
   where DXVK usually holds a game back, and the steps it does run only wait for DXVK's own CPU-side work. So in a heavy
   view the game could hand frames to SteamVR faster than the card finished drawing them, and they reached the headset
   late and unevenly. The dgVoodoo path already waits for the card.
2. The mod runs SteamVR in "explicit timing" mode (the mod tells SteamVR when each frame starts) but never made the call
   that mode requires, `SubmitExplicitTimingData`.

Version 2026.12.04 closes both. The second needs no setting. The first is the new `vk_sync` setting in `WARVR.ini`:

| `vk_sync=` | What it does |
|---|---|
| `frame` (default, also used for any value it doesn't know) | Before frame N is handed to SteamVR, the graphics card must have finished frame N-1. At most one frame of graphics work is ever waiting in line. |
| `strict` | Before frame N is handed to SteamVR, the graphics card must have finished frame N itself. |
| `off` | No waiting: the behaviour of release 2026.11.23. The log still measures (see below). |

The wait never lasts more than 100 ms per frame. If the card hasn't answered by then, the mod counts a time-out and
carries on, so a stuck graphics card can't freeze the game. `vk_sync` only matters on DXVK; dgVoodoo ignores it.

**How to compare them.** The mod reads `WARVR.ini` when the game starts, so restart the game after each change. Use
`log=on`, go to the same spot (the fort), turn your head the same way for a minute or two, and quit. Every run is
added to the end of the same `%TEMP%\WARVR.log`, and its `WARVR.ini: vk_sync -> ...` line shows which mode that run
used, so one log can hold all of them. Try:

1. `vk_sync=off`: the old behaviour. Its log shows whether the game was running ahead of the graphics card.
2. `vk_sync=frame` (or no line at all): the new default.
3. `vk_sync=strict`, if `frame` still twitches.

If it still twitches:

- Lower the picture size with `max_pixels`: the pixel budget for both eyes together, in millions. `max_pixels=30` is a
  good first try. A smaller picture gives the graphics card less to do per frame.
- Switch to dgVoodoo (README, "DXVK or dgVoodoo"). It is slower in busy places but did not twitch for Ross.

Send the logs from the runs either way: they show whether the cause above is the right one.

## Stutter in the first minutes

Some stutter at the start, which then goes away, is DXVK compiling shaders the first time the game uses them, not the
mod. It is usually less on later runs: DXVK 3 keeps a shader cache in `%LOCALAPPDATA%\dxvk`, and on drivers with
`VK_EXT_graphics_pipeline_library` it compiles most shaders while the game loads. No log is needed for it. If it keeps
coming back in the same places on every run, `DXVK_HUD=compiler` (an environment variable) shows when DXVK is compiling.

## Texture filtering

WARVRConfig.exe can set this for you ("Texture filtering (DXVK)"), and the log switch below too.

dgVoodoo can force anisotropic filtering; DXVK doesn't by default, so distant textures can look softer. To force it, create
a text file `dxvk.conf` next to `WAR.exe` (where DXVK's `d3d9.dll` is) containing:

```
d3d9.samplerAnisotropy = 16
```

DXVK reads it at startup (its own log shows `Found config file: dxvk.conf` and `d3d9.samplerAnisotropy = 16`).

## DXVK's log file

DXVK writes its own log, `WAR_d3d9.log`, next to `WAR.exe` every time. That one is DXVK's, not the mod's: `WARVR.log` (in
`%TEMP%`) is still only written with `log=on`, as before, so the two never both appear unless you ask for the mod's log.
DXVK's log can't be switched off from `WARVR.ini` or `dxvk.conf`; set the environment variable `DXVK_LOG_LEVEL=none` instead
(for example `setx DXVK_LOG_LEVEL none` in a command prompt, then start the launcher again). Remove it if you ever need
DXVK's log for a problem.

## What to look for in the log

```
D3D9 layer: ...\d3d9.dll -> DXVK
VK path: preloaded openvr_api.dll for DXVK -> ok
VK path: DXVK interop device found: VkInstance=... VkQueue=... (family 0, index 0)
VK path: DXVK is the D3D9 layer; eye pictures go to SteamVR as Vulkan images (no copy, no CPU readback)
VK path: explicit timing mode set ...
VK path: ACTIVE - submitting VkImage 0x... 12480x6280 (VkFormat 44, layout ..., usage 0x...) straight to SteamVR
VR: submit pair 0 (VK) -> left err=0 right err=0
```

At startup, `WARVR.ini: vk_sync -> frame` (or `strict`, `off`) shows which mode is in use. The first time the mod
makes the SteamVR timing call,

```
VK path: SubmitExplicitTimingData -> err=0 (called after every WaitGetPoses, under the queue lock)
```

shows that SteamVR accepted the timing call; any other `err` number means it didn't.

Every 300 frames there is a `VK PATH (DXVK): ... active=1 frames=...` line next to the usual `PERF` lines. Compare the
`PERF ... game thread busy` number with a dgVoodoo run in the same spot. The `PERF` line now also shows the `vk_sync`
wait separately: `(frame minus WaitGetPoses ... minus GPU wait ... minus vk_sync wait ...)`.

Two more lines come with it. The numbers cover the time since the previous report.

```
   VK SYNC: mode=%s | waited %.2f ms per frame (worst %.2f) | time-outs=%u | GPU not finished with the previous frame at hand-off: %u of %u frames | GPU finish lag ms avg %.2f worst %.2f | frames not measured (all queries busy)=%u | explicit timing data ok=%u err=%u
```

- `mode`: `frame`, `strict` or `off`. `unavailable` means the mod couldn't set up its measurement and runs as `off`
  without measuring.
- `waited`: how long the mod waited for the graphics card per frame, on average and at worst.
- `time-outs`: waits that gave up after 100 ms.
- `GPU not finished with the previous frame at hand-off: X of Y frames`: how many frames were handed to SteamVR while
  the card was still drawing the frame before.
- `GPU finish lag`: the time from the mod marking the end of a frame to the mod seeing the card report it finished.
  With `off` and `frame` the mod looks once per frame, so a healthy value is about one frame (11 ms at 90 Hz) and what
  matters is whether it climbs above that. With `strict` the mod waits on the spot, so the number is the real time.
- `frames not measured`: the mod keeps four markers in flight. When all four are still waiting for the card, it skips
  measuring that frame, which itself means the card was several frames behind.
- `explicit timing data ok/err`: the SteamVR timing calls. `err` should be 0.

With `vk_sync=off`, a high X in "GPU not finished with the previous frame at hand-off" together with a "GPU finish lag"
that keeps growing means the game was running ahead of the graphics card: the first gap above.

```
   SteamVR frame timing (%u frames): shown more than once=%u (worst %u times) | mis-presented=%u | dropped=%u | app GPU ms before submit avg %.2f worst %.2f | total render GPU ms avg %.2f worst %.2f | client frame interval ms avg %.2f worst %.2f | reprojection flags seen=0x%x
```

These are SteamVR's own numbers for each frame:

- `shown more than once`: frames the headset showed again because the next one wasn't there in time.
  `mis-presented`: frames shown on a different refresh of the headset than SteamVR expected. Both are frames that
  arrived late, which is what twitching looks like.
- `dropped`: how many extra times SteamVR had to show the frame before.
- `app GPU ms before submit`: graphics card time for the game's drawing between `WaitGetPoses` and the hand-off.
  `total render GPU ms`: graphics card time for the whole frame, SteamVR's own work included.
- `client frame interval`: the time between the mod's `WaitGetPoses` calls, so one game frame. At 90 Hz an even run is
  about 11.1 ms.
- `reprojection flags seen`: SteamVR's reprojection bits from all frames, combined. `0x1` or `0x2` means SteamVR
  reused an old picture because the game's CPU or GPU work was late. `0x4` only means asynchronous reprojection is
  switched on, and `0x8` that motion smoothing kicked in. Bits above `0xF` mean SteamVR was predicting further ahead
  or slowing the game down (throttling).

If SteamVR reports no frames for a period, the line is left out.

If SteamVR rejects the images five times in a row, the log says so and the mod switches to the CPU path for the session.

## How it works (for developers)

`src/vkpath.h`, and `VRSubmitVulkan` / `VRAfterPresent` in `src/WARVR.cpp`. DXVK exposes `ID3D9VkInteropDevice` /
`ID3D9VkInteropTexture` (DXVK `src/d3d9/d3d9_interfaces.h`). Per frame, in `VRSubmitVulkan`:

1. `VRPrepareMainTarget`: the frame's last draw.
2. Describe the image; set explicit timing mode `Explicit_ApplicationPerformsPostPresentHandoff` once.
3. New: mark the end of this frame's GPU work with a D3D9 event query (`D3DQUERYTYPE_EVENT`, `Issue(D3DISSUE_END)`).
4. Transition the VR render target to `TRANSFER_SRC_OPTIMAL`, then `FlushRenderingCommands`.
5. New: the wait chosen by `vk_sync`. It polls the query with `GetData`, yielding between polls as `src/gpupath.h` does,
   and gives up after 100 ms (counted as a time-out). It has to come before `LockSubmissionQueue`, because no D3D9 calls
   are allowed while the queue is locked.
6. `LockSubmissionQueue` -> `IVRCompositor::Submit` twice with `TextureType_Vulkan` and the left/right half as texture
   bounds -> `ReleaseSubmissionQueue` -> transition back.

Then in `VRAfterPresent`: `PostPresentHandoff` under the queue lock, `WaitGetPoses` (explicit timing mode keeps it off
DXVK's queue), and, new, `SubmitExplicitTimingData` under the queue lock once explicit timing mode is set and the
interop device is attached.

For the measurements, a ring of four event queries, each with the time it was issued, tells the mod in every mode
(`off` included) whether the card had finished the previous frame at hand-off and how long each frame's GPU work took to
finish. If all four are still pending, no query is issued that frame and it is counted. The queries are created on
first use; if `CreateQuery` fails the mod logs it once and runs as `off` without measuring. They are released wherever
`g_vk.ReleaseCopy()` is called. The mode parser, the ring bookkeeping and the bounded wait are in `src/vksync.h`, with
a native unit test.

Older versions of this file said the sequence matched Proton's `vrclient_x64/vrcompositor_manual.c`. It did not: the mod
set explicit timing mode but never called `SubmitExplicitTimingData`, which OpenVR's header says "must be called
immediately before the application's first vkQueueSubmit ... of each frame" in that mode, and which Proton calls after
every `WaitGetPoses`, under DXVK's queue lock. The mod now does the same. Neither gap is proven to be the cause of the
twitching; see above.
SteamVR requires `SAMPLED | TRANSFER_SRC` image usage, which DXVK only gives to textures, so under DXVK the VR render
target is created as a render-target texture instead of a plain render-target surface.

Known cost: `FlushRenderingCommands` waits for DXVK's worker thread to finish the frame before the hand-off. It and
`LockSubmissionQueue` only wait for DXVK's CPU-side queues, not for the graphics card; that is what the `vk_sync` wait
adds, and its time shows in the `VK SYNC` and `PERF` lines.
