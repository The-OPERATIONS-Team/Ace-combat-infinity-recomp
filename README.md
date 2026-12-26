# Operation eternal liberation static recompilation

A static recompilation of the PS3 version of ACE COMBAT INFINITY (NPUB31347) to native x86-64 Windows code.

The game's PowerPC and SPU code is translated to C ahead of time and compiled like any other program, so nothing is interpreted or JIT-compiled while you play. The PS3 operating system and the system libraries the game calls are reimplemented by the runtime in `gen/`. Graphics run through a Vulkan renderer that translates the PS3 GPU's command stream and shaders as the game issues them.

The official servers shut down in 2018. By default, the runtime answers the game's online calls locally and removes the fuel requirement, so the campaign can be played offline.

No game code or data is in this repository. You need your own copy of the game and you generate the recompiled sources yourself.

## Status

- The campaign boots, plays and moves between missions.
- Renders at the game's native resolution by default, with optional internal resolution scaling.
- Shaders are converted the first time they are used, so expect small hitches in new scenes.
- Progress is not saved between sessions yet.
- Multiplayer modes don't work.
- Windows only.

## Layout

| Folder | What's in it |
| --- | --- |
| `src/` | The recompiler (`ppu-recompile`) and the SPU lifter (`spu-lift`), plus two small analysis tools |
| `gen/` | The runtime: lv2 syscalls, SPU threads and DMA, HLE system libraries, input and audio. Generated code is written here too |
| `rsx/` | The Vulkan renderer, frame capture/replay, profiler and state snapshots |
| `game/` | Game-specific inputs: imported function names, the offline patches, and the list of SPU jobs to lift |
| `spu/` | The SPU opcode table used by the lifter |
| `tools/` | `generate.py`, which drives the whole generation step |

## What you need

Software:

- Windows 10 or 11, 64-bit, on a CPU with AVX2
- A GPU with Vulkan support
- [LLVM](https://github.com/llvm/llvm-project/releases) (clang). Built and tested with 22.1
- Visual Studio Build Tools with the Windows SDK, for the libraries clang links against
- CMake 3.20 or newer, and Ninja
- The [Vulkan SDK](https://vulkan.lunarg.com/). Its installer sets `VULKAN_SDK`, which the build uses
- [SDL3](https://github.com/libsdl-org/SDL/releases), the MSVC development package. The build looks in `C:\SDL3` unless you pass `-DRSX_SDL3_ROOT`
- Python 3

Game files:

- ACE COMBAT INFINITY, US PSN version NPUB31347, updated to 02.11. You need its `USRDIR` folder with the `DATA*.PAC` files and the `target` folder.
- The game's `EBOOT.BIN`, decrypted to an ELF. RPCS3 can do this under Utilities > Decrypt PS3 Binaries.
- `libsre.sprx` and `libspurs_jq.sprx` from PS3 firmware 4.93, also decrypted. They are in `dev_flash/sys/external`. If you install the 4.93 firmware in RPCS3 you'll find them there, and the same decrypt option works on them.

The generator checks every piece of code it takes from these files. A different game version or firmware fails with a clear message instead of producing a broken build.

## Building

All commands run from the repository root.

### 1. Build the tools

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang++
ninja -C build
```

### 2. Generate the recompiled sources

```
python tools/generate.py --eboot C:\path\to\EBOOT.ELF --libsre C:\path\to\libsre.prx --libspurs-jq C:\path\to\libspurs_jq.prx
```

This recompiles the PPU code of the game and both firmware modules, applies the offline patches from `game/patches.txt`, and lifts the SPU jobs listed in `game/spu_lifts.csv`. It takes under a minute and writes everything into `gen/`.

The game reads `EBOOT.ELF` at startup. It looks in a `game` folder next to `game.exe` first and then at the path you gave the generator, so either leave the file where it is or copy it to `gen\build\game\EBOOT.ELF`.

### 3. Build the game

```
cmake -S gen -B gen/build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_RC_COMPILER=llvm-rc
ninja -C gen/build
```

This is the long step: around 10 to 15 minutes on a 12-thread CPU. The SPU job files take the longest. When it finishes you have `gen\build\game.exe` with `SDL3.dll` next to it.

## Running

If you downloaded a release, follow the `README.txt` that comes with it. You only need your decrypted `EBOOT.ELF` and the game's `USRDIR` folder.

Copy `config.example.ini` to `config.ini` next to `game.exe`. Set `[Game] UsrDir` to the absolute path of your game's `USRDIR` folder, or leave it blank to use `game\USRDIR` next to the executable. Leave `[Game] Eboot` blank to use `game\EBOOT.ELF` or the path supplied when generating the sources.
Start `game.exe` directly, for example by double-clicking it. It keeps `cache`, `logs` and `out` in its own folder and writes its log to `logs\run.txt`. To send the log somewhere else, redirect it:

```
gen\build\game.exe 2> game.log
```

The game reads `config.ini` on startup. If the file is absent, the built-in defaults apply.

Controllers work through XInput and SDL3, so Xbox pads and a DualShock 4 both work. On the keyboard:

| Key | Button |
| --- | --- |
| W A S D | Left stick |
| I J K L | Right stick |
| Arrow keys | D-pad |
| X or Space | Cross |
| C | Circle |
| V | Square |
| T | Triangle |
| Q / E | L1 / R1 |
| 1 / 3 | L2 / R2 |
| Enter | Start |
| Backspace | Select |
| F4 | Settings menu |

Press F4 to open the settings menu. It changes the display mode, vertical sync, resolution, frame rate limit, anisotropic filtering, VR settings and the mission timer while the game runs, and saves them to `config.ini` when you close it. Use the arrow keys, the mouse or a controller. The game keeps running behind the menu but does not receive your input.

A few settings in `config.ini`:

| Setting | Effect |
| --- | --- |
| `[Game] Fuel` | Sortie tickets granted per refill (default 6). `0` turns the offline fuel patch off |
| `[Game] OelDebug` | Enable OEL debug script callbacks (default 1). Set to 0 to use the original checks |
| `[Game] CampaignCleared` | Report eight campaign clears and both completion flags to scripts (default 1). Set to 0 for actual progress. This does not grant rewards |
| `[Game] LongMissions` | F4 > Game > 30-Minute Missions. Off (0) by default. Changes apply when the next mission timer initializes. Use the same value on all clients |
| `[Audio] Volume` | Master volume, default `1.0` |
| `[Input] GamepadForegroundOnly` | `1` requires window focus for gamepads and is the default. `0` allows gamepads to work in the background. Keyboard input always requires focus |
| `[Video] WindowMode` | `windowed` or `borderless`, which fills the screen. Defaults to `windowed` |
| `[Video] Present` | `fifo` waits for your monitor's vsync. The default is `mailbox` when the driver offers it |
| `[Video] RenderScale` | Internal GPU rendering multiplier from `0.5` to `3.0`. The default is `1.0`. Values below `1.0` lower only the 3D scene, for slow GPUs. `1.5` renders a 1280×720 target at 1920×1080, and `2.0` renders it at 2560×1440 |
| `[Video] FrameRateLimit` | Rendered frames per second, from `30` to `240`. Defaults to `30`, which uses the original pacing |
| `[Video] AnisotropicFiltering` | `1` (off) to `16`. Higher values keep the ground sharp when seen from a low angle |
| `[Video] ShowFps` | `1` displays the frame rate in the upper right corner |
| `[VR] Enabled` | `1` plays on a VR headset. See [VR](#vr) |
| `[Optimizations] SPU_LL_ADDRESS_WAIT` | Defaults to 1. Set to 0 for the original SPU event and timer waits. |
| `[Optimizations] SPU_EVENT_LOG` | Defaults to 0. Set to 1 to log sampled SPU events. |
| `[Optimizations] SPU_THREAD_PRIORITY` | Defaults to `-1` (below normal). Set to `0` for normal priority. |
| `[Optimizations] SPU_MLAA` | Blank follows `RSX_WB` (off unless writeback is enabled). Set to `1` to force SPU MLAA on or `0` to force it off. |
| `[RenderingFixes] RSX_TXLHALF` | Defaults to 1. Set to 0 to disable terrain correction. |
| `[RenderingFixes] RSX_PSIZEMAX` | Leave blank for the device limit or specify a point size cap in pixels. |
| `[Advanced] PROF` | Set to `1` to enable the profiler. F7 starts and stops a recording in `out/` |

The optimization and rendering settings above also accept legacy entries in `[Advanced]`, including `SPU_PRIO` for worker priority. A key in its new section takes precedence, including a blank value that restores the default.

Put other runtime and replay diagnostic settings under `[Advanced]`. Use their previous names without the `PS3_` prefix, for example `RSXTRACE = 1`. For switches enabled by the presence of a value, leave the value blank to disable them. Put comments on separate lines.

The `RenderScale` multiplier applies to GPU render targets in RSX local memory. SPU MLAA and CPU-visible buffers use the game's original dimensions and pitch. The resizable window displays the rendered frame at its current size.

Set the frame rate limit to 60 to allow up to 60 rendered frames per second. Going from 30 to a higher limit, or back to 30, needs a restart. The game continues to measure simulation time in real seconds. In-game cutscenes and frame-based menu animation use the original 30 FPS timing. The achieved rate depends on the scene, hardware, and Vulkan presentation mode.

F8 writes a full state snapshot to `out/` and F9 starts or stops a gameplay capture that `rsxreplay` can play back. Each capture is saved as its own `out/rec_<date>_<time>.rsxc` file. Both are for debugging.

### VR

VR mode is optional and works through OpenXR, so it needs a headset with an OpenXR runtime such as SteamVR, Virtual Desktop or Meta Quest Link. Connect the headset, turn on `VR Mode` in the F4 menu and restart the game. Without a headset the game starts normally on the monitor.

| Setting | Effect |
| --- | --- |
| `[VR] View` | `immersive` places you inside the scene and follows your head. `screen` shows the game on a large 3D screen |
| `[VR] WorldScale` | `0.25` to `4.0`. Lower values make the world look smaller and strengthen the 3D effect |
| `[VR] HudDistance` | Distance to the HUD, menus and screen in meters, from `1` to `50`. Defaults to `10` |
| `[VR] HudSize` | `0.5` to `2.0`. Defaults to `1.0`. Target markers stay on their targets at every size |

In the immersive view the game camera follows your head, so anything that depends on where the camera points works by looking at it. The right stick still turns the camera, and your head movement is added to it. The camera sway when you accelerate or brake is off in this view.

Movies, loading screens and zoomed views always appear on the 3D screen. `Recenter View` in the F4 menu makes the direction you face the new front.

Set the frame rate limit to your headset's refresh rate or as close as your PC can hold. Head movement stays smooth below that, but moving objects do not. The scene covers a much wider view than on a monitor, so a higher resolution helps more than usual.

In the immersive view the game draws buildings, terrain and trees wherever you look, which takes more processor time than playing on a monitor. Shadows are only calculated for the middle of your view, so some are missing towards the edges. The `screen` view does not have this problem.

### RPCN sign-in

Fill in the `[RPCN]` section to use RPCN protocol 32. Leave `Host` blank for offline mode.

| Key | Value |
| --- | --- |
| `Host` | RPCN host name or IP address, without a scheme or port |
| `Port` | RPCN TCP port. Defaults to `31313` |
| `NpId` | RPCN account ID |
| `Password` | Original RPCN account password in plain text. Use double quotes if the password starts or ends with spaces |
| `Token` | RPCN token if the server requires one |

The client reads the server certificate on every TLS connection, including reconnects, and validates it before sending credentials. It uses Windows trust for CA-signed certificates. On the first connection to a self-signed server, it saves that certificate's SHA-256 fingerprint under `rpcn-trust` next to `game.exe`, with a separate record for each host and port. An existing `CertSha256` setting can seed the trust record. After a successful connection you can remove the setting from `config.ini`. If the server replaces its self-signed certificate, verify the replacement with the server operator, then delete the trust record named in the game log and connect again.

During sign-in the runtime uses the RPCN account profile and network clock. Guest NP ticket requests return the bytes issued by RPCN.

The client derives the RPCN login value in memory using the same algorithm as RPCS3. Replace any previously copied `rpcn.yml` password value with the original account password. Save `config.ini` as UTF-8 for passwords containing non-ASCII characters.

### ACI game server

Configure RPCN as above and run ACI-CN-Game-Server. Put its HTTP or HTTPS base URL (optionally including a path prefix) in `[GameServer] Url` and point `[Game] TssDir` at the folder containing your RPCS3 `NPWR04428_00-*.tss` files. The default TSS folder is `game\tss` next to the executable. For example, a game server started with `--bind-ip 127.0.0.1 --http-port 43180 --no-https` uses this configuration.

```ini
[Game]
TssDir = D:\RPCS3\portable\tss

[GameServer]
Url = http://127.0.0.1:43180
UseSystemProxy = 0
```

Game server requests connect directly by default. Set `UseSystemProxy = 1` to use Windows proxy settings after restarting the game. RPCN is unaffected.

The client sends the game's HTTP requests to this base URL, including the RPCN-issued ticket in `/Wind/authorize`. For an HTTPS origin the certificate must be trusted by Windows. Leave both `[RPCN] Host` and `[GameServer] Url` blank to play offline.

The runtime automatically completes the agreement step whenever the game requests it during sign-in.

With both `[RPCN] Host` and `[GameServer] Url` configured, the game reads and writes cloud saves and counters through RPCN Title User Storage (TUS). Use the same RPCN server and account to resume progress on another installation. An empty slot starts a new save. An RPCN or storage error is reported to the game.

The local game server integration covers startup and menu HTTP calls. With RPCN enabled, the runtime uses its Matching2 server and world lists, filtered room searches, and room creation, join, and leave requests. Configure the title's world in the RPCN server configuration. The local ACI-CN-RPCN fixture uses server 1 and world 65537 for `NPWR04428_00`.

### Slot 15 TSS overlay

Put the File Tools output `NPWR04428_00-15.tss` in `[Game] TssDir` or the default `game\tss` directory alongside the existing TSS files. The recompiled NPUB31347 02.11 build mounts it at startup, including offline play. The game resolves duplicate FHM roots by date and its existing source priority rules.

On the North American region (index 0), the observed online mount order was `15 -> 0 -> 5 -> 6`. The game read the slot 15 payload once. In both offline and online startup, the first lookups of `DEC73B58` and `375BA2DC` selected the slot 15 roots dated `2016010201`. The same lookups selected the original PAC roots dated `2016010101` when the overlay was absent.

### Peer networking

Online play uses IPv4 UDP port 3658 for both RPCN endpoint registration (server UDP 3657) and peer traffic. Leave `BindAddress` under `[RPCN]` blank to follow the local interface used by RPCN. Set a local IPv4 address only to select a specific interface. If RPCS3 already owns UDP 3658 on the same machine, automatic binding keeps a separate Internet endpoint and uses `127.0.0.2:3658` for traffic to the local RPCS3 host. Offline mode needs no UDP listener.

The runtime honors explicit Matching2 signaling options. When the game registers a signaling callback without providing a topology, room creation requests a mesh. The log reports UDP registration, peer establishment (`0x5102`) and disconnection (`0x5101`). Room search uses sceNpSignaling to resolve the owner through RPCN, then exchanges probe datagrams over the verified SIGN connection before joining. Lobby traffic uses RPCS3-compatible U2S0 streams on the same UDP socket. The log distinguishes RPCN membership ([NP2]), peer establishment ([P2P]) and stream negotiation ([U2S]). There is no relay fallback.

On the same machine, ACI caches its IPv4 address pair before resolving the room host. The runtime refreshes that pair before the pre-join probe after switching to loopback. The RPCS3 host can then match the probe and the lobby stream to the guest's member slot and send its room status. A recompiled guest and a co-resident RPCS3 host reached the two-player lobby in a live test.

## Legal

This project contains no code or assets from the game. Every recompiled file is produced on your machine from files you supply. ACE COMBAT is a trademark of Bandai Namco Entertainment. This project is not affiliated with Bandai Namco or Sony.
