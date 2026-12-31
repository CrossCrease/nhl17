<!--
SPDX-FileCopyrightText: 2026 CrossCrease
SPDX-FileCopyrightText: 2024 shadPS4 Emulator Project
SPDX-License-Identifier: GPL-2.0-or-later
-->

# CrossCrease NHL 17

### Private Online Team Play (base 1.00 development branch)

Sign in to CrossCreaseNet and open **Online Team Play → Play With Friends
→ Invite to Game**. Select friends and send, or use **F3** from team
selection. Friends need a linked account, the same base game and a
compatible runtime. Allow a few seconds for the list to refresh. Choose
sides, lock positions and have both captains select Ready.

Private invites are unranked even when the game shows Ranked. The separate
F3 2v2 challenge still uses Quick Match. Keep the compatibility XML with
the runtime when updating.

### EASHL career counts (development branch)

With a compatible server on 1.00 or 1.08, open Player Progression or Club
Progression for career totals. Select a row to inspect it. Back returns to
the list and Back again returns to the hub. XP rules have not been recovered.
Locked icons do not represent earned rewards. The runtime reads the original
game files and applies the menu changes in memory.

### EASHL Drop-In dressing room chat (development branch)

In **Play Drop-In → Group Matchmaking**, press **V** (default Square binding)
or **Square**. Type directly on the keyboard. Use **Backspace** to edit,
**Enter** to send or **Escape** to discard. The on-screen keys still work
with a controller. If you switch to those keys, click the text field to
resume typing. The updated NHL 17 game server shows your own sent lines too.

### CrossCreaseNet team challenges (development branch)

On base game 1.00, open **F3**, hover over a friend and choose **VS**.
When both players and the dedicated server support team challenges, choose
**Online Team Play** or **EASHL Drop-In**. After acceptance, both players
close F3 and follow the on-screen search prompt. The OTP menu calls the
button **Ranked OTP Quick Match**, but these invited games are unranked.
For Drop-In choose **Play Drop-In**, **Solo Quick Match** and a position.
Use **Cancel** in F3 to withdraw. The two friends play opposing sides.

For four players, challenge the other captain to **Online Team Play 2v2**
or **EASHL Drop-In 2v2**. After acceptance, each captain chooses **Invite
teammate** in F3. Wait for **4/4 ready**. Everyone closes F3 and searches
individually using the quick match option above. In OTP, choose the same
side as your teammate. In Drop-In, pick different positions on your team
and at most one goalie per side. The captains ready up after position selection.
If someone declines or cancels, stop searching and send a new challenge.

If two teammates pick goalie, NHL 17 shows **Could not find opponent**.
Check F3. If the card still says **4/4 ready**, everyone can press **Back**,
open **Solo Quick Match** again and choose compatible positions. You can
keep the same invite.

### Faceoff diagnostics on Windows (0.4.21)

For NHL 17 CUSA04326 01.00, install the same update through the CrossCrease launcher on both PCs. Press **F8 once at the main menu** on each PC and acknowledge the confirmation. Start one Online Versus match. If the opening faceoff repeats, allow two drops in that match. Otherwise play through the first stoppage. Close NHL 17 normally. Choose **Yes** to run the CPU test and save a local JSON file. Keep the two files from that same match together. No automatic upload occurs.

Recording may slow the opening faceoff. It ends with the session. A CPU-only or partial report cannot establish that the game stayed in sync. See [the comparison guide](documents/faceoff-diagnostics.md) for what the report measures and how to interpret it.

For a controlled test, use matching rosters, the base game and 60 fps on both PCs. NHL 17 1.00 and 1.08 on Windows use division and square root for decoded packed AVX reciprocal estimates. Mixed-hardware results are still being tested.

CrossCrease NHL 17 is the runtime that lets you play **NHL 17 (PlayStation 4)** on Windows as part of [CrossCrease](https://github.com/CrossCrease). It is a fork of the [shadPS4](https://github.com/shadps4-emu/shadPS4) emulator with compatibility, performance and online work for NHL 17, plus the scripts that start the game the supported way.

This is **not** an official shadPS4 release. Please report problems with this build to CrossCrease, not to the shadPS4 project. The original shadPS4 README is kept in [README.shadPS4.md](README.shadPS4.md).

## Custom Match invites (1.00)

Press F3 and open a friend's **VS** menu, or right-click their name and
choose **Invite to play**. Select **Custom Match**. Both players need a
compatible CrossCreaseNet version and server.

- **Host** — Open Online Versus > Custom Matchmaking. Choose Unranked,
  set the rules, wait for acceptance, then search.
- **Guest** — On 1.00, pick **Accept & search** in CrossCreaseNet from the
  main menu or the Online Versus hub. Leave the controls idle while the game
  opens Online Versus and searches for your host. Your reserved match is
  unranked and uses the host's rules. If you accepted from another screen,
  use Ranked Quick Match while the invitation remains active.

Both players still choose their teams. Cancel the in-game search before
cancelling the invite.

If your opponent quits during play, the server awards a 1-0 forfeit win.
CrossCrease displays the award over the game's connection dialog. Press X
to continue. The box score still shows the goals scored on the ice.
Unranked matches leave the standings unchanged. A dropped connection
does not award a forfeit win.

## Playing

### Download

**[Download the CrossCrease launcher](https://github.com/CrossCrease/nhl17/releases/latest/download/crosscrease-launcher-windows-x64.zip)** (Windows 10/11 x64). Unzip it to a folder you own, for example `Documents\CrossCrease`, and start `CrossCrease.exe`. The launcher installs this runtime, keeps it and itself up to date, and starts the game. Every [release](https://github.com/CrossCrease/nhl17/releases) of this repository carries the current launcher, and its notes list what changed in the game.

Most players never build this project. They use the [CrossCrease launcher](https://github.com/CrossCrease/launcher):

1. Install the launcher (above) and select **NHL 17**.
2. Press **Download**. The launcher installs the latest runtime from this repository's [releases](https://github.com/CrossCrease/nhl17/releases) and checks its checksum.
3. Open **Game settings** and select your game's `eboot.bin` (or its folder).
4. Press **Play**. The first time, the launcher asks for your online ID (the server can stay `default`). The game then connects to the CrossCrease server. With **Start with the game update** turned off, the base game (1.00) starts online too; base-game players play online against other base-game players only.

### Online settings preview

For NHL 17 CUSA04326 01.00 and 01.08 on Windows, use the updated runtime and starter
with a compatible CrossCrease server. The game receives settings during
online checks. On update 1.08 the server can send the selected mode's
sliders when entering its hub or starting a search. If the cached copy is
missing, the runtime requests the complete match settings again. No
settings take effect in the hub. When a tuned match is created each player must confirm
the same version-specific publication and all Competitive values before setup.
Update 1.08 has 56 settings. The base game has 55 and omits minimum pass speed.
If confirmation fails, verify that everyone has updated. No manual
download or restart is needed between matches.

New publications wait until the next match. Leaving restores the
original preset. The other three styles and game files stay unchanged.
Two muted Windows clients verified Ranked Online Versus and EASHL Drop-In
on both versions on loopback. On 1.08 the checks also covered Online Team
Play, Online Shootout, Versus Play a Friend, HUT Play a Friend, HUT Online and Competitive
Seasons, and Draft Champions Head-to-Head. Wine remains unverified.

### CPU skaters for local testing

For a two-client test of CUSA04326 on Windows, use separate muted test
profiles, runtime directories and a loopback server address such as
`127.0.0.2`. Pass `-ComputerPlays` on **both** launches with the developer
starter (`play`), `run_nhl17_online.ps1` or `run_nhl17_server.ps1`.
Use the same game version on both sides. The starter needs the matching
XML in `patches/test`, which is excluded from release packages.

Use the pads for menus, teams and player positions. Once play starts,
leave the pads idle. The game keeps both network players connected and
uses its own AI for skaters. Check `ComputerPlays` in the run record for
both clients. Omit the switch and restart for normal controls.
This is opt-in per process, independent of published slider settings.

### Game modes

These modes are playable online on the CrossCrease server:

- **Online Versus**
- **Online Shootout**
- **Online Team Play**
- **EASHL**: most game modes
- **HUT** (Hockey Ultimate Team): some features; still experimental

### What you need

- Your own copy of NHL 17 for PS4 (CUSA04326 or CUSA04330), dumped from your own console, with update **1.08**. Put the update next to the game folder, in a folder with the same name plus `-UPDATE`.
- Windows 10/11 x64 and a Vulkan-capable GPU.

CrossCrease never includes or downloads game files, console firmware, keys or saves.

### Frame rate, image quality and controller response

On NHL 17 1.00 and 1.08 at 60 Hz, CrossCrease targets 60 FPS throughout the match, including arena introductions, stoppages and replays. The front end keeps the game's pacing. Detection follows the two match archives, so it includes in-match overlays. It cannot add new motion to prerecorded footage. Set `CROSSCREASE_MATCH_60=0` before launch to compare with native pacing. Other game versions and refresh settings keep their native divisors.

Use `--flip-rate 0 --requested-rate 0` at 60 Hz to select steady full-rate samples the game requested. Use `--flip-rate 0 --requested-rate 1` for scenes raised from 30 to 60 FPS. Both filters exclude rate transitions. Capture gameplay separately because other scenes can also request 60 FPS. The start program preserves rate changes in `timing.log`. For older captures without those events, use the original runtime log.

Texture lookup, page tracking and CPU texture staging work across all render resolutions. Higher resolutions can still increase GPU load. Command profiles include `lookup_ms` for image lookup and creation, `track_ms` for changes to tracked image ranges and `protect_ms` for host page protection calls. These can overlap.

For camera cuts, use `-FrameStats -LogFilter '*:warning Lib.VideoOut:info Render:info Debug:info'` with `-TimingLog`. A `Texture burst` line marks a submit with at least 64 image uploads or 4 MiB of source data. Compare `at_ms` with the flip samples. Source bytes include image padding and GPU-backed copies. `registered_this_tick` counts uploads whose image was registered during the submit. `trimmed_since_burst` counts images the collector freed directly since the last burst. These are aggregate counts, so they cannot identify individual reuploads. Heap usage is a device estimate, zero when unavailable. Sample process dedicated memory separately. The renderer can now record push constants and descriptor updates together, so recorded command counts across versions may differ for the same draw count.

Small sparse buffer requests share 4 MiB GPU allocations with separate aligned offsets. At most one allocation has an unused tail. In command profiles, `ArenaMakeResident` covers the full setup and `ArenaAllocateMemory` measures new allocations within it. Compare the same intro skip with the same cache and separate the skip from uninterrupted playback. Sparse events can span multiple frame samples.

During active 60 Hz matches, a late frame can complete in the remainder of an empty refresh interval. Recovery also applies to match scenes raised from 30 FPS. A spacing guard limits back-to-back flips. Menu timing and the vblank timer are unchanged.

Use `-FrameStats` to check the time between completed game flips. Each roughly one-second sample reports the 95th percentile (`p95_ms`) and the count more than 1 ms past the target (`over_target_1ms`). The summary shows the worst sample percentile, not a percentile over the full run. Empty slots count initial misses, including recovered flips. Inspect unfiltered samples around goals because rate filters omit transitions. Use `-TimingLog` to compare actual presentation spacing. Graphics drivers may lack screen timing support.

On MSVC and clang-cl builds, CPU-backed texture uploads of at least 1 MiB use four disjoint copy ranges. They finish before the staging buffer is flushed. Smaller transfers and other toolchains retain the serial copy. GPU-modified textures keep their existing synchronization path. No graphics setting changes are required.

With `-ProfileScopes`, each `Command slice` line describes one GPU command processor task that took at least 4 ms of host time. Compare its end time (`at_ms`) with frame timing samples. Draw and dispatch times include nested work such as texture preparation, compilation and synchronization, so do not sum the fields. `staged_bytes` and `stage_ms` cover CPU-backed texture staging. These measurements exclude time executing on the GPU itself except where the host waits for it.

The runtime caches shaders and pipelines locally for later launches. The first time a scene uses a new shader, compilation can still interrupt play. Keep the game profile and its cache between runs. For diagnosis, use `tools/run_nhl17.ps1 -BaseOnly -Resolution 900p -FrameRate 60 -Presentation paced -ProfileScopes -FrameStats` with an isolated 1.00 profile. Compare the same matchup and camera twice, checking `Preloaded`, `CompileShaderModule`, `CompileGraphicsPipeline` and `SemaphoreWait` in the runtime log. Profiling adds overhead. Use a separate test profile for an empty cache so the player's cache stays intact.

The launcher offers the following options in NHL 17 settings. The command-line equivalents work with the start program and the offline and online PowerShell scripts.

- **Display mode** (`-Display borderless|windowed`) defaults to borderless full screen in the start program. Windowed opens a 1280x720 window (`window_width` and `window_height` in `config.json`). **F11** switches while you play. The PowerShell scripts default to `windowed`, for development; pass `-Display windowed` when testing with the start program.
- **120 fps** targets full refresh during menus, real-time cutscenes and gameplay. A local NHL 17 1.00 Online Versus test displayed about 120 fps on one client and 60 fps on the other. Display rate does not measure game simulation speed. Heavy scenes can still drop frames.
- **120 fps + recovery** (`-FrameRate 120 -RecoverLateFlips`) also lets a late gameplay frame finish during the first third of the next refresh interval. Both 120 Hz modes allow this for half-rate menus and cutscenes. Recovery can still produce uneven intervals during loading. This option is experimental. Use standard timing online.
- **Image filter** (`-Scaling default|off|fsr|sharp`) preserves existing settings by default. At 900p, the game already scales the scene to 1080p. Sharp runs RCAS on that output at 1080p, including the game HUD. Above 1080p it runs FSR 1 upscaling before sharpening. Below 1080p the upscaler and RCAS are skipped.
  Both FSR modes also smooth jagged edges in the final picture at every output size, including native 1080p and smaller windows. The filter follows edges and limits blending across thin strokes. It can affect the game HUD. **Off** disables this step too.
  For jersey lettering, try **1080p** render resolution and **FSR 1** without extra sharpening. Lower internal resolutions may lose detail before the display filter sees it.
  For the lowest memory use with upscaling, choose **FSR 1** under **Image filter**.
  Upscaling uses a reusable full-resolution working image. **FSR 1 + sharpening**
  adds a second working image when both passes run. **Off** skips both passes.
  Window size also affects GPU memory use, even at the same game resolution.
  DLSS is not available in this runtime.
- **Frame delivery** (`-Presentation paced|ready`) defaults to paced. Low latency (ready) can reduce the time before showing a frame at the cost of uneven spacing. It does not change controller polling, game logic or network timing.
- **Voice chat** (`-VoiceChat off|listen|on`) defaults to `listen`: you hear other players, and your microphone stays closed. Press **F1** in the game to turn your microphone on, and again to turn it off; it is off again at the next start. With `on`, it is on from the start. The microphone opens while you are connected to other players and closes afterwards; only speech is sent. The game lists the players and can mute each one. The other player needs a CrossCrease runtime with voice chat too. It uses the default microphone and speakers of the computer.
- **Performance log** (`-TimingLog`) records frame and input diagnostics in `user/log/nhl17_log.txt`. The start program also extracts timing summaries to `logs/online-<time>/timing.log` on exit. Compare the same camera and game situation with one setting changed. The input probe times the next frame after a read. Use the [screen meter](tools/latency/README.md) to check when animation starts. Disable logging after testing.

For a 60 Hz gameplay comparison, run `python tools/summarize_frame_stats.py timing.log --flip-rate 0 --requested-rate 0 --last 60` on each capture. Exclude menus and stoppages. Check late frames and empty slots alongside average FPS. In paced mode, once the GPU finishes early, the presentation thread sleeps until the scheduled time or the next vblank, whichever comes first. The summary counts timer waits per completed flip and waits longer than 500 µs. Mean paced wake lateness measures how far the timer returned past the scheduled time for frames ready early. It excludes GPU-late frames and does not measure display latency. Older logs omit these counters.

## Repository layout

| Path | Contents |
| --- | --- |
| `src/`, `externals/`, `CMakeLists.txt` | The emulator source (shadPS4 plus CrossCrease changes). |
| `tools/run_nhl17.ps1` | Supported way to start the game (configuration, environment, separate player data folder). Applies `patches/nhl17-compat.xml` together with any `-PatchFile`. |
| `patches/nhl17-compat.xml` | CrossCrease compatibility patches, applied in memory to the game version each entry names (1.00 or 1.08) (addresses are ELF virtual address + 0x400000, the shadPS4 convention). Currently fixes the main-menu invitation accept that stayed on "Connecting", and the empty Ranked OTP Quick Match tile on the Online Team Play hub (a `chunkzip_text` line that corrects one hub-script line in `boot.big` as the game reads it; the file on disk is not changed), both 1.08 only; and a crash while taking a shot (1.00 and 1.08). The file's comments explain each change. |
| `patches/nhl17-resolution-720p.xml`, `patches/nhl17-resolution-1080p.xml`, `patches/nhl17-resolution-1440p.xml` | Optional render resolution patches for the base game (1.00) and the update (1.08), applied in memory when `-Resolution 720p`, `1080p` or `1440p` is chosen. The game normally draws at 1600x900 and scales to 1080p; 720p (1280x720) needs about a third less graphics work, for slower graphics cards. The files' comments explain the patched values. |
| `tools/start/CrossCreaseNhl17.cs`, `tools/build_start_program.ps1` | `crosscrease-nhl17.exe`, what the launcher (0.9.1+) runs: `play` starts the game connected to a CrossCrease server using the runtime package's `online\` files (the base game with `-BaseOnly`; `-Resolution 720p\|900p\|1080p\|1440p` and `-FrameRate 60\|120` for the graphics options, `-Display borderless\|windowed` for the display mode; 120 targets up to 120 displayed frames per second) and writes `<data>\logs\online-<time>\launch.log`; `rename` renames an online ID. It needs no PowerShell, so it also runs under Wine/Proton. It does the same as the scripts below; keep them in step. |
| `tools/run_nhl17_online.ps1`, `tools/rename_online_id.ps1` | The same as `crosscrease-nhl17.exe play` / `rename`, as PowerShell scripts: what launchers up to 0.9.0 run, and handy for developer tests. |
| `tools/run_nhl17_server.ps1` | Developer toggle between offline, CrossCrease and custom servers. See [SERVER-CONNECTION.md](SERVER-CONNECTION.md). |
| `tools/control_nhl17.ps1`, `tools/capture_nhl17_window.ps1` | Developer automation: press pad buttons and take window screenshots. With a game started by `tools/run_nhl17.ps1` (which sets `SHADPS4_PAD_PIPE=true`), buttons go through the emulator's local pad pipe `\\.\pipe\shadps4-pad-<pid>`, so the game window does not need focus; screenshots work while it is covered but not minimised. |
| `tools/package_release.ps1`, `tools/release/` | Build the downloadable release packages. See [RELEASING.md](RELEASING.md). |
| `tools/hardware/` | Hardware tests used to verify emulation changes. |
| `tools/*.py`, other `tools/*.ps1` | Developer analysis and capture tools. |
| `ONLINE-MODES.md`, `ONLINE-RESEARCH.md` | Status and research notes for NHL 17 online modes. |

Local-only folders such as `game/`, `game-UPDATE/`, `runtime/`, `build*/` and `artifacts/` are ignored by Git and must never be committed.

## Building

On Windows with Visual Studio Build Tools (C++), LLVM (`clang-cl`), CMake, Ninja and Python:

```powershell
git clone --recursive https://github.com/CrossCrease/nhl17.git
cd nhl17
powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_windows.ps1
```

Copy the resulting `shadPS4.exe` and the Visual C++ runtime DLLs into `runtime\`, put your game in `game\` (and the update in `game-UPDATE\`), then run `tools\run_nhl17.ps1`. For other platforms see the upstream build documents in [documents/](documents/).

## Releases and versioning

Releases follow semantic versioning. The version lives in `tools/release/VERSION`, and each GitHub release `v<version>` carries the runtime package (which includes the online connection files), the launcher feed and checksums. The tag contains the exact source of the released `shadPS4.exe`. See [RELEASING.md](RELEASING.md).

## License and attribution

CrossCrease NHL 17 is licensed under the **GNU General Public License v2.0 or later**, like shadPS4; see [LICENSE](LICENSE) and [LICENSES/](LICENSES/). It is built on the work of the shadPS4 team and contributors; full credits are in [README.shadPS4.md](README.shadPS4.md) and the Git history. Bundled third-party components keep their own licenses (see `externals/` and `REUSE.toml`).

NHL and the NHL Shield are trademarks of the National Hockey League. EA SPORTS and NHL 17 are trademarks of Electronic Arts Inc. PlayStation is a trademark of Sony Interactive Entertainment. CrossCrease is not affiliated with or endorsed by any of them.

## Discord Rich Presence

Discord Rich Presence shows NHL 17, the cover with a CrossCrease logo badge and elapsed play time when Discord Desktop is running and activity sharing is enabled. This is on by default for new and existing Windows installations. The old discord_rpc_enabled setting belonged to an inactive integration and has no effect on CrossCrease presence. With the game closed, set **General → crosscrease_discord_presence** in the game's user/config.json to false to disable it or true to enable it. Add the key if it is missing. You can also disable activity sharing in Discord. Restart the game after changing the setting. Outside matches, Discord shows 'Plays on CrossCrease' and any recognized screen or lobby. In a match, the first line shows the mode and optional opponent. The second shows the score (home first, with team abbreviations when available) and period. Online mode detection requires a compatible CrossCrease game server. To include a visible opponent’s username during one-on-one Online Versus, enable **General → crosscrease_discord_opponents** and restart the game. This is off by default. People who can see your Discord activity can see the details you share.

## Runtime log

Look in `user/log/nhl17_log.txt` for the CPU and GPU models. CrossCrease uses this name even with separate title logs enabled. A normal game session replaces startup output. Append mode keeps it and adds a hardware header for each launch. A failed hardware query reports `unavailable`.

CrossCrease replaces detected host paths and the remainder of that line with `<path>` before writing runtime and launch logs. This covers paths with spaces. The game can still report virtual paths such as `/app0/eboot.bin`. Older files and previous entries kept by append mode are unchanged. Review old logs before sharing them.
