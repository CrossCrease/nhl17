# Changelog

Changes to CrossCrease NHL 17 releases. Versions follow [semantic versioning](https://semver.org/); the version source of truth is `tools/release/VERSION`. See [RELEASING.md](RELEASING.md) for how releases are built.

## Unreleased

- Native Linux runtime (in development, `linux-build` branch): `tools/linux/build_release.sh` builds
  the emulator for Linux x86-64 in an Ubuntu 24.04 container (Clang 19 as in upstream CI, C++ runtime linked in,
  glibc 2.39+), and `tools/linux/package_linux.py` builds a reproducible
  `crosscrease-nhl17-runtime-<version>-linux-x64.tar.gz` with the same contents as the Windows
  package. `tools/linux/crosscrease-nhl17` (Python 3) is the Linux start program, with the same
  `play` and `rename` commands as `crosscrease-nhl17.exe`. `tools\package_release.ps1 -LinuxRuntime`
  adds the package to the release, its checksums and the feed as `runtime-linux-x64`, which
  Windows launchers ignore. See `documents/linux-runtime.md`.
- Developer pad control on Linux: with `SHADPS4_PAD_PIPE=true` the emulator listens on the Unix socket
  `$XDG_RUNTIME_DIR/shadps4-pad-<pid>.sock` (owner only), with the same commands as the Windows
  named pipe, so test automation can press buttons without window focus. Windows is unchanged.

## 0.4.29 — Website codes in the F3 friends panel

- Press **F3**, select the person icon and choose **Make website code**. Use the code once within five minutes to sign in on crosscrease.com and comment on NHL 27 rosters.
- The friends list and the Join CrossCreaseNet card now show **NHL 24 (ICEHOUSE)**. Both changes use the shared CrossCreaseNet panel at 30c4e98.

## 0.4.28 — Do not disturb, and times in the friends chat

- **F3 panel: times in the chats.** Every message shows when it was sent: the time today, "Yesterday" and the time, and the date for older messages.
- **F3 panel: Do not disturb.** Your ID has the new switch "Do not disturb": nobody can invite you to play, friends included, and players who try are told why. A player in Do not disturb has a red status dot and "Do not disturb" in front of their status, and no VS or Invite button. Your own panel says "Do not disturb" in red next to the online count. The CrossCreaseNet friends panel is updated to 5bbf1c0.

## 0.4.27 — Smoother goal celebrations and replays, lower GPU memory use

- Removed most of the remaining stutter at camera cuts. The first time a game thread touches memory next to data the GPU produced, the runtime no longer stops its GPU command thread to download that data.
- Textures of goal celebrations and replays stay loaded between goals, so the camera cut no longer reloads 150 to 245 MB of textures in one frame. Peak GPU memory stays below 2 GB.
- Fewer short stutters at the camera cut into goal celebrations and replays. Game threads no longer wait for the GPU on memory pages where the game only uses the data next to a small GPU-written value.
- Goal celebrations hold 60 FPS more steadily. The runtime no longer allocates two full-screen images every frame and no longer waits for the previous GPU submission on each flush.
- Smoother goal celebrations and opening shots. Game threads no longer wait for the GPU when they write next to data the GPU produced, and draws within one batch reuse their small buffer copies.
- Reduced CPU work during busy arena shots and queued texture conversions and copies during camera changes. Smaller GPU allocations and revised texture retention help control memory use. Frame diagnostics now report large texture uploads.
- Reduced CPU work on busy arena and celebration shots by reusing graphics lookups and simplifying buffer tracking. Late gameplay frames can recover within the refresh interval.
- Added frame-time percentiles and counts of frames over budget to performance diagnostics.
- Both FSR modes now smooth jersey outlines at all output resolutions, including 1080p and smaller windows. The filter preserves more contrast in thin lettering.
- Reduced GPU memory use during loading, play and replays. Temporary image copies now
  use the space they need and upload buffers grow on demand. Older textures can be
  reclaimed without downloading them from the GPU.
- FSR 1 reuses its working image between frames and only allocates a second image
  when upscaling and sharpening run together.
- Improved frame pacing during demanding camera cuts at 60 Hz. Late frames have more
  time to reach the screen and the following frame is spaced out to avoid a double flip.

- Reduced Vulkan memory use by allocating shader address tables only when needed and
  using smaller memory blocks. Resolution and texture quality are unchanged.
- Fixed invalid Vulkan shader inputs on draws without a fragment shader and passed the window
  instance when creating the Windows surface. Updated the shader inspection tool for newer caches.
- Guarded frame reuse before the first frame and when resizing or switching display modes.
- Ordered repeated texture uploads so a second layout change waits for the first.
- Each graphics submission now waits for its own sparse memory mappings to finish.
- Removed a false Vulkan startup error on PCs with no optional layers installed.
- Corrected Vulkan texture bindings for empty slots, mip arrays and cached shaders. Graphics
  pipelines are rebuilt on first use after the update. The reported device resets remain under investigation.
- Failed GPU submissions and waits now report the error instead of waiting indefinitely for work
  that cannot finish. A lost device still requires a restart.
- Fixed a possible crash in the jersey editor on graphics cards with little memory. When memory ran low, an old
  picture could be written over memory the game had already used for something else (probable cause of report #177).
- Let Windows handle recoverable access violations on host threads. Crash files now include the
  game version and load address when available, even if the player sends no log.

## 0.4.26 — Borderless full screen by default

- The game opens in borderless full screen instead of a small window. Choose **Windowed** under **Display mode** in the launcher (`-Display windowed`) for a 1280x720 window. **F11** still
  switches while you play.

## 0.4.25 — Fix for the game closing at start, and less memory needed

- The game window no longer freezes at the start while the saved graphics pipelines are prepared, which can take long on
  the first start after a driver update. Windows called it "not responding" and could close it, and the game never
  started (probable cause of reports #146, #154 to #160, #163 to #165 and #171 to #174). The log says how long it takes.
- The game reserves 2.6 GB less memory (RAM plus page file) at the start. When memory runs out, a message says what to do
  and the log shows how much was left; before, the game just crashed (reports #131 to #133, #141, #144).
- A PC whose processor has no AVX2 gets a clear message instead of a game that ends without a word.

## 0.4.24 — Press F1 to talk in voice chat

- F1 turns your microphone on and off in the game, so you can talk in voice chat without a launcher option. A message at the
  top shows whether it is on. It is off at every start. The key can be changed in the input settings
  (`hotkey_toggle_microphone`).
- The function keys (for example F10 for the frame rate) also work while the friends panel is open.

## 0.4.23 — Hear other players in voice chat, menu window fixes and correct penalty lengths

- The game no longer contacts EA's own servers at start-up or when a match link fails. Four addresses lead to the player's
  own PC, where nothing answers.
- The player profile window (View Profile on a leaderboard) keeps the controller until it is closed, and Circle closes it.
  Before, every press also reached the menu behind it: Cross opened a menu tile, and the window stayed open.
- The Enter Code window (Customize) and the store windows keep the controller in the same way. Before, closing one with
  Cross also opened the menu tile behind it, and Circle left the menu instead of closing the window.
- The live rink reports every skater's and goalie's own numbers: goals, assists, shots, hits, saves and more. Needs a
  game server with player stats. The website and the launcher show them after their next updates.

- Live rink: a double minor now shows as 4 minutes (before: 5), a major as 5 (before: 10) and
  a misconduct as 10.
- Voice chat in online matches. You hear the other players; to talk yourself, start with `-VoiceChat on`. The microphone is
  only open while you are connected to other players, and only speech is sent. Players can be muted in the game's own list.
  The launcher gets its voice chat option with its next update.
  Everyone who wants to talk or listen needs this version. Online Team Play and EASHL also need a server with voice chat.
- The log names a server port that never answered ("Server port ... did not answer within 30 s"), for example when a
  firewall or security program blocks it. The game itself only shows "Network connection issue".

## 0.4.22 — Club logos, Custom Match invites, sign back in without a restart and clean menu text

- Club logos now show in the TV-style banners of EASHL club matches: the intro, the player banners and the end of the game.
  Before, there was a block of coloured noise or nothing at all. The game draws these logos on the graphics card and saves them
  as temporary files, but the runtime never passed the finished picture back to the game. Broken files from earlier sessions are
  cleared at the next start.
- Going online again after a lost connection works without restarting the game. The game unloads its sign-in module after each
  sign-in and loads it again for the next one; the runtime ignored the unload, so the second sign-in hung on "Online Versus".

- Closing the on-screen keyboard with the controller no longer passes the same button press to the game. In Hockey Ultimate Team,
  Cross on "Done" opened the keyboard again at once, and Circle also left the screen behind it.

- Accepting or leaving an invitation with the controller no longer passes the same button press to the game.
  Inside Hockey Ultimate Team it opened the selected tile and the game stayed on "Joining invite".

- The invitation window of Play a Friend no longer draws the message over its buttons, and an incoming
  invitation shows its whole hint on small windows.

- Join a custom match from the main menu with one acceptance in CrossCreaseNet.

- Accept a custom invite from any Online Versus hub tile.
- Show a confirmed forfeit win when an opponent quits during Online Versus, Online Shootout, HUT Online Seasons and Playoffs, Draft Champions or HUT Competitive Seasons. Keep the connection message for disconnects.

- Let the host set Custom Match rules. Guests can accept and search from the Online Versus hub with a compatible CrossCrease server.

- Invite a friend to Custom Match through CrossCreaseNet in NHL 17 1.00 and 1.08.
- Invite CrossCreaseNet players who are not your friends: VS and Invite show for every available player in the F3 player list and search, and the dressing room picker lists them after your friends. Turn it off under Your ID in F3. Needs a compatible ID service and game server.

- Show Unranked in the Play With Friends settings (1.00 and 1.08). Retry compressed file overlays with zlib when the first encoding exceeds the original space.

- Restore Online Team Play invitations for base 1.00 with a compatible server. Share eligible friends between the picker and CrossCreaseNet, label private sessions and preserve recent login callbacks during invite cleanup.

- Show read-only career totals in Player and Club Progression (1.00 and 1.08) with a compatible server and avoid the empty badge grid lock.
- Populate the base-game Ranked Online Team Play tile after delayed stats and missing avatar responses.

- Match the on-screen keyboard to the CrossCreaseNet friends panel with rounded keys and keyboard shortcuts.
- Use CrossCreaseNet in online notifications, friends, settings and store labels.

- Type directly into single-line text dialogs including EASHL Drop-In room chat. Enter submits, Escape cancels and closing the keyboard with Circle no longer backs out of the room.

- Invite CrossCreaseNet friends to your EASHL Drop-In dressing room from F3 or the invite button with a compatible server (1.00 and 1.08).

- Document how to retry a Drop-In 2v2 invite after both teammates select goalie.

- Invite two teams of two through CrossCreaseNet in base-game Online Team Play and EASHL Drop-In. F3 shows when all four players can search.

- CrossCreaseNet offers Online Team Play and EASHL Drop-In challenges for compatible base-game friends through F3.

- Developer tool: `tools/run_nhl17_server.ps1 -BaseOnly` starts the base game (1.00) against a
  test server, so online modes can be tested on 1.00, the version most players run.

- NHL 17 with update 1.08 now gets what 1.00 already had: 60 fps for match intros, replays and stoppages at 60 Hz, and consistent vector math on Windows for online play.

- Fixed menu letters that were sometimes garbled or missing, for example in the Online Versus and Shootout hubs.
  The game writes letters into a text texture while the runtime uploads it, and such a write could be lost for good. Writes just before
  the upload are caught now too. The same now goes for textures whose smaller sizes are merged right after the upload.

- Both 120 fps modes target full refresh in menus and real-time cutscenes. Limit late-frame recovery to the first third of a refresh to reduce closely spaced frames.
- Reuse texture view information for unchanged image descriptors.
- Correct the online frame rate guidance after testing 60 and 120 Hz clients together on 1.00.

- Prevent light L2 and R2 movements from briefly registering a press below the trigger threshold. Reduce temporary allocations when processing controller bindings.

## 0.4.21 — Smoother match scenes, faster texture loading and F8 faceoff reports

- NHL 17 1.00 now targets 60 fps for match intros, replays and stoppages at 60 Hz. In paced and ready modes, a short recovery window lets slightly late cinematic frames finish.
- Reduce rendering stalls with faster texture lookups, parallel uploads, fewer shader cache reads, shared GPU allocations and reuse of current GPU readbacks. Optional timing logs now show frame-rate changes.
- Press F8 once at the main menu on Windows with NHL 17 1.00 to record a local faceoff report. Both players can save a report after closing the game to compare Game Style, puck drops, player movement and online sync. Nothing is uploaded automatically.
- Use consistent vector math on Windows for NHL 17 1.00. Mixed-CPU online play still needs testing.

- Discord shows the match mode above the live score and period. The home team comes first. If either abbreviation is unavailable, the score uses Home and Away.
- With a compatible game server, players can opt in to show their one-on-one Online Versus opponent on Discord. Set General.crosscrease_discord_opponents to true in user/config.json while the game is closed. This setting is off by default.

- Experimental 120 fps late frame recovery for offline play. A frame that just missed a refresh can complete before the next one. The existing 60 and 120 fps choices keep their timing.
- Optional RCAS sharpening at matching output resolution, including 900p scenes displayed at 1080p. Fixed the Vulkan output transition for FSR without sharpening. Added launch options for filtering, low-latency presentation and local frame and controller timing summaries.

- **Live rink: penalties, the penalty box and offside.** The runtime now reports every penalty with the player, his number, what it was for and the minutes; who sits in the penalty box and how long he has left; a delayed offside; a goalie pulled for an extra skater; and which dot is the goalie. Read from the game's own event log and player variables (`documents/live-rink.md`). Needs the server update that accepts the new fields first.
- Live rink, online: with two players of a team in the penalty box (5 on 3), or one of each team, all of them now leave the ice, not just one.

## 0.4.20 — Show NHL 17 on Discord with CrossCrease

- Discord shows the game cover, CrossCrease badge, 'Plays on CrossCrease' and elapsed time. This is on by default after updating when Discord Desktop is running and activity sharing is allowed. To opt out for this game, set General.crosscrease_discord_presence to false in user/config.json while the game is closed.
- The runtime log is now nhl17_log.txt and includes CPU and GPU details. Launch and runtime logs hide personal paths.

## 0.4.20-intel.amd.cpu.1 - Intel and AMD online sync test

- Both players should select this test runtime and turn off the game update. Match synchronization still needs a two-PC test.
## 0.4.19 — Less input lag, look for a match in F3, every stat on the live rink

- **F3 panel: look for a match and chat with anyone.** The CrossCreaseNet friends panel is updated to 0.2.0: "Look for a match" posts that you want an Online Versus game, everyone's panel lists the posts with a Play button, and the poster gets Accept/Decline; you can also message players who are not your friends, with a setting to turn that off (on by default). Also fixes the game closing when "Make a sign-in code" or "Disconnect Discord" was clicked in the account page (panel f758d34). Checked on 1.00 with two clients against a local server and test ID service: chat both ways, the setting and the sign-in code without a crash, a post and Play arriving as Accept/Decline.
- **Live rink: every team stat, power plays and delayed penalties.** The runtime now reads the game's own named stat variables instead of the scoreboard bindings, so passing, time on attack and the power-play values are there without anyone opening the pause screen. New in the reports: short-handed goals, power-play time, breakaways and breakaway goals, `delayed` (a delayed penalty is waiting against that team) and `powerPlay` (that team is on a power play). Goals now come from the score going up (the puck-in-net guess only runs while the score is not found), which side each team defends comes from the game itself, no players are sent during intermissions, a pulled goalie and the extra attacker are shown correctly, and in online games the player in the penalty box no longer stays on the ice as a frozen dot (online his slot stays where the penalty was called; the runtime leaves out the short-handed team's skater who stands still the longest while play goes on, at most one per team). Found and checked on 1.00 (CPU game against the pause screen and the box score, then a two-client online match); the 1.08 address is a static match, not yet checked in a running game. `CROSSCREASE_LIVE_DUMP=<file>` writes every report as a JSON line for tests. Needs the server update that accepts the new stats first.
- **Less input lag.** A finished frame no longer waits for the next emulated vblank before it is shown. By default (`paced`) the runtime presents each frame at a steady point just after the host GPU has finished drawing most frames (the 95th percentile of recent GPU-done times after the vblank), so frames stay evenly spaced; the game still sees the flip at the vblank, so its timing is unchanged. Measured on NHL 17 1.00 (pad pipe, RTX 5090, 240 Hz): in 30 fps menus the runtime's part from the game handing over a frame to the frame on screen went from about 34 ms to under 10 ms. In 60 fps play NHL 17's frames finish only 1–5 ms before the next vblank (drawn p50 about 12 ms, p95 about 16 ms after it), so `paced` gains little there; `SHADPS4_PRESENT_TIMING=ready` presents each frame as soon as it is handed over and saves about 4–5 ms more, with less even frame spacing. `vblank` restores the old timing. The pad pipe command `present <vblank|ready|paced>` switches it while the game runs.
- **Less stick lag with real controllers.** Every stick change from a real pad was queued as its own pad state, so while a stick moved (hundreds of changes a second) the 64-state queue stayed full and the game, which reads at most 16 states 30 times a second, oldest first, got states up to 48 changes behind. The runtime now queues at most one state per 4 ms, like a PS4 pad's 250 Hz reports; a sooner change replaces the newest queued state unless it changes a button, so no press is lost. Measured in an NHL 17 1.00 match with stick movement sent as SDL gamepad events: states left in the queue after each game read went from 48 to 0; with a real DualSense the newest stick state the game got went from up to 107 ms old to at most ~8 ms, and press to screen went from 59 to 36 ms (median) and 117 to 50 ms (p90). Right-stick dekes timed to the first visible change on screen: 115 to 79 ms (mean) while the other stick moves. `SHADPS4_PAD_QUEUE=flood` or the pad pipe command `padqueue flood|coalesce` switches back for comparison.
- Input latency probe for developers: `SHADPS4_LOG_INPUT_LATENCY=1` logs, for every pad press, how long each stage took (pad to game read, game read to frame, frame to GPU ready, ready to presented, presented to on screen via Vulkan present wait), a median/p90 summary every 16 presses, how the game reads the pad (including how old the newest state it gets is), and frame pacing. New pad pipe commands for tests: `sdlbutton`/`sdlstick` send events through the real-controller (SDL) path, and `pad2 connect` plugs in a second player. `tools/latency/deke_measure.ps1` times stick presses to the first visible change on screen.

## 0.4.18 — Fix for streaks from players' hair and beards

- Fixed dark streaks from players' hair and beards across helmets, visors and faces, seen most in replays and close-ups. The game reads GPU results back on the CPU, and the runtime served those reads from stale memory (readback mode Relaxed). NHL 17 now runs with Precise readbacks; the start program and the default config set it, so existing players get it too. Checked on 1.00: the same match streaked with Relaxed and was clean with Precise; gameplay stayed at 60 fps.
- Fixed a race where a memory readback could write old GPU data over memory the game had just written. Readback snapshots are now written on the GPU thread, and only to pages that no other fault has served since (the same fix as NHL 20 runtime report #42; checked on NHL 17 1.00).
- The game window is now named `CrossCrease/<game> v.<runtime version> | <title ID> - <game title> <<game version>>`, for example `CrossCrease/nhl17 v.0.4.17 | CUSA04326 - NHL™ 17 <01.00>`.
- The taskbar shows the game's own icon instead of the shadPS4 logo.

## 0.4.17 — Friends panel (F3): CrossCreaseNet friends, chat and challenges

- Friends panel (CrossCreaseNet ef75b29, the panel NHL 27 / Faceoff 0.60.0 uses): "NHL 17 players" on top of the
  friends list opens every NHL 17 player on CrossCreaseNet (online first), each with Add.
- Friends panel (CrossCreaseNet e97b721): Join with Discord / Sign in with Discord (in the web browser); Connect Discord under Your ID.
- Friends panel (CrossCreaseNet 7e8444b): join CrossCreaseNet in one click (a name, no password); sign in with a one-time code from another PC; Your ID (person icon) makes codes and adds or changes the password.
- Security review: the friends panel (CrossCreaseNet a302af5) asks for a one-time ticket for this game account only; a wrong PC clock no longer signs the player out.
- Friends panel (F3): **Join CrossCreaseNet** for players without a CrossCrease ID: create one (name and password) or sign in, right in the panel; a PC that already has an ID (from the launcher or another game) links on its own.
- **CrossCrease friends panel (F3).** The friends panel every CrossCrease game uses (shared
  `externals/friends-panel`): friends across NHL 17, NHL 20 and NHL 27 under one CrossCrease ID,
  which game each friend plays and under which name, chat, friend requests, and Online Versus
  challenges between friends in the same game and version (the server then pairs only the two of
  them). A PC that has a CrossCrease ID (made in the launcher, another game or the panel)
  links the NHL 17 account on its own after sign-in, through the panel and the server's `link`; a sign-in
  ticket in `CROSSCREASE_ID_TICKET` is also passed on.
- **F3 opens the friends panel; the emulator settings moved to F2.** Saved `global.ini` files with
  the old keys are swapped once.
- Sharp overlay text: ImGui fonts use FreeType with light hinting.
- Pad pipe: `key`, `mouse` and `text` commands (keyboard, mouse and typing for test automation).

## 0.4.16 — Watch online games live on crosscrease.com

- **Live rink (CrossCrease live).** During an online game on a CrossCrease server, the runtime sends
  where the puck and the players are, the clock, the period, goals and the team stats to the server,
  so crosscrease.com can show the game live. Works with NHL 17 1.00 and 1.08. Research notes: `documents/live-rink.md`.

## 0.4.15 — Fix for the game closing without a real crash

- Fix (report #11): the game closed with "Unhandled Exception code 0x6bf" although nothing had
  gone wrong. The emulator's crash handler sees every Windows exception first, including
  software exceptions that Windows DLLs raise and catch themselves (here an RPC call failure),
  and shut the game down on them. Only hardware faults are now treated as a crash at that
  point; other exceptions go on to their normal handlers, and a crash report is written only
  if none of them takes the exception.

## 0.4.14 — Fix for a graphics crash in menus

- Fix (reports #6, #8): "Device lost during submit" crashes on NVIDIA cards in menus. Image copies
  made when the emulator enlarges a cached texture (more layers or mip levels, or a different
  size at the same address) could reach past the end of the source or destination image. Vulkan
  leaves such copies undefined and an NVIDIA driver can drop the GPU over them. The copies are now
  limited to what both images hold (`CopyImage`, `CopyMip`, `ResolveImage`). The crash was not
  reproduced here, so this is the likely cause, not a confirmed one.
- When the graphics device is lost, the log now records the driver's fault report
  (`VK_EXT_device_fault`, where the driver offers it) and the GPU memory in use, so the next
  report of this kind shows what failed.

## 0.4.13 — Fix for a crash while taking a shot

- README: a launcher download link at the top, and the list of playable online modes. Each release now
  also carries the current launcher (`crosscrease-launcher-windows-x64.zip`), attached by the launcher's
  `publish_to_games.ps1`.
- Fix (report #7): a crash while taking a shot (access violation in a "General Job" thread). The
  game looks up a player slot, gets "no player" (-1) back and uses it without checking. A new entry
  in `patches/nhl17-compat.xml` (1.00 and 1.08) adds the missing check and takes the game's own
  "no player" path. Checked against both eboots; the crash itself was not reproduced here, and this release was
  not tested in a match before publishing.
- The compatibility patch now also loads for the base game (1.00, the version most players use).
  Before, it was left out with `-BaseOnly`. Its earlier entries are 1.08-only and still apply
  only to 1.08.
- The feed (`crosscrease-nhl17-feed.json`) lists what the last releases changed (`changes`: the
  version and summary of each `CHANGELOG.md` release heading). Launcher 0.12.0 and newer show the
  ones a player is missing when they press Play on an older runtime.

## 0.4.12 — Fix for a freeze in matches, clearer start-up errors

- Fix (reports #3 and #4): a possible freeze in matches with threaded command recording (new in 0.4.11).
  The present thread could queue a frame's present while that frame's drawing was still waiting
  in the recording thread, and then hold the graphics-queue lock that the recording thread
  needs to submit the drawing. The present thread now waits, without holding any lock, until
  the frame's drawing has been submitted.
  Checked in a Play Now match on the NVIDIA test PC (intro, three minutes of play with a goal
  and replay, 60 fps, no stall). The freeze itself was never reproduced here, so whether this
  removes it will show in players' reports.
- Diagnostics (reports #2 and #3): the log file is written to disk once a second. Before, it
  was only written in 4 KB blocks, so when the game hung or was closed from Windows'
  "not responding" prompt, the last lines (the ones that show where it stopped) were lost.
- When Windows has too little memory left to start the game (RAM plus page file; the game
  commits about 8.3 GB at start), a message now says so and what to do (close programs, let
  Windows manage the page file) instead of the game ending with a bare assertion (report #5).

## 0.4.11 — Lighter graphics work for slower PCs, 720p option

- Graphics option for slower graphics cards: `-Resolution 720p` (new in-memory patch
  `patches/nhl17-resolution-720p.xml`, base game 1.00 and update 1.08) draws the 3D scene at
  1280x720 instead of the game's own 1600x900 and scales it to the 1080p picture: about a third
  fewer pixels to draw. Verified on 1.08 in an Overhead match: every scene buffer is 1280x720,
  gameplay and stoppage close-ups look right.
- Performance: before every draw the emulator no longer asks the graphics driver how far the GPU
  has got unless an operation is actually waiting for it. On Linux (AMD/RADV) that query is a
  kernel call and under Proton/Wine it also goes through the Windows-to-Linux translation, so
  this saves about 100,000 such calls per second in an Overhead match. On the NVIDIA test PC the
  time to record a draw changed only from 3.40 to 3.36 µs.
- Performance: draw, dispatch, barrier and buffer-copy commands, and the submission of each
  command buffer to the GPU, are now done by a thread of their own
  (`shadPS4:GpuCommandRecorder`), so most of the graphics driver's cost leaves the GPU command
  thread. Code that records into the command buffer directly first waits for that thread and
  then records in place until the next draw, so the order of commands is unchanged. In an
  Overhead CPU-vs-CPU match on the NVIDIA test PC (same build, on vs off) the GPU command
  thread's busy time fell from 427 to 379 ms per second, the time to record a draw from 3.33 to
  2.95 µs and a submission from 16 to 11 µs. The gain should be larger under Proton, where
  every Vulkan call also passes through Wine (not measured). `SHADPS4_THREADED_RECORDING=0`
  turns it off. Frame statistics now also report `recording_syncs` (waits for the recording
  thread), `recorded_commands` and `direct_recordings`.
- Diagnostics: `SHADPS4_PROFILE_SCOPES=1` also counts GPU memory allocations
  (`ArenaMakeResident`, `ArenaBindSparse`, `CreateVkBuffer`, `CreateVkImage`) and the extra
  submissions made for readback snapshots (`FlushOnFence`, `FlushSnapshotHit`).

## 0.4.10 — Smoother Overhead camera on slower PCs

- Performance: less CPU work per draw on the emulator's GPU command thread, which limited the
  frame rate with the Overhead camera on slower CPUs (reported under Proton: about 30 fps while
  the camera pans over centre ice, which draws both crowds, about 2,000 draws per frame). The
  per-frame memory pages a draw uses are now checked once per submission instead of on every
  draw, and compared in place; buffer barrier tracking keeps its memory instead of freeing it
  after each barrier; a draw that uses the same pipeline and vertex layout as the previous one
  no longer binds them again (fewer Vulkan calls, which cost more under Wine). On the test PC
  the command thread's busy time in an Overhead match fell from about 554 to 453 ms per second
  (18% less) and the time to record a draw from 4.2 to 3.4 µs.
- The online connection files are the same as in 0.4.9.

## 0.4.9 — Resolution and 120 fps options

- Graphics options: `-Resolution 900p|1080p|1440p` and `-FrameRate 60|120` for
  `crosscrease-nhl17.exe play`, `tools/run_nhl17_online.ps1` and `tools/run_nhl17.ps1` (the
  launcher shows them in Game settings). NHL 17 draws its picture at 1600x900 and scales it up;
  the new in-memory patches `patches/nhl17-resolution-1080p.xml` and `-1440p.xml` make it draw at
  1920x1080 or 2560x1440 (1440p also makes the game's output 1440p). They work with the base game
  (1.00) and the update (1.08). 120 sets the emulated screen refresh to 120 Hz: offline gameplay
  then runs at up to 120 fps and menus at 60. Online matches stay near 60 fps, because the game
  keeps every player in a match in step; mixing 60 and 120 players in one match works. Higher
  settings need a faster graphics card; the defaults (900p, 60) are unchanged.
- The emulator (`shadPS4.exe`) and the online connection files are the same as in 0.4.8.

## 0.4.8 — Faster on slower graphics cards

- Performance: gameplay no longer drops to 30 fps on PCs whose graphics card is the limit
  (reported on a Radeon RX 7600 under Linux). When the game wrote memory the GPU had just
  written, the emulator stopped and waited for the whole GPU queue, many times per frame. It
  now copies such pages right after the GPU writes them and hands the game that copy, waiting
  only for the GPU work the game itself waited for, on the game's thread. With a test load
  that halves the GPU's speed, gameplay ran at 59 fps instead of 32.
- Performance: memory pages the game rewrites every frame are no longer write-protected and
  checked by a fault after every upload; the emulator compares their contents once per
  frame instead. This removes about 17,000 page faults per second in a match, which matters
  most under Linux (Proton or Wine), where each fault is slow.
- Developer tests: `SHADPS4_READBACK_SNAPSHOTS=0` turns the page copies off (the previous
  readback path); `SHADPS4_DEBUG_GPU_LOAD_MB=<n>` adds GPU work before every dispatch so a
  fast PC behaves like one with a slower graphics card. More profile scopes for GPU waits.
- Graphics: textures the game paints at run time and later reads with more mip levels (for
  example EASHL club jerseys) keep their content. Before, the texture cache threw the painted
  image away, so some clients showed a club's jersey black with no trim or crest, and each
  client could show different uniforms in the same match.
- Pad pipe (developer tests): raw trigger commands `l2axis|r2axis <0-255>` (trigger value
  only) and `l2button|r2button <0|1>` (digital bit only), next to `<button> <0|1>`.
- Developer tests: `SHADPS4_LOCAL_IP` (opt-in environment variable) makes an emulator instance
  report that address as its own. Several instances on one PC can then each use the game's
  fixed P2P port, for example 127.0.0.1/.2/.3 with a server on loopback. Windows does not send
  from a 127.x address to a LAN address, so all parts must be on loopback. Normal play is
  unaffected.
- Network capture (`SHADPS4_NET_CAPTURE_DIR`, developer only): also records `bind` (local
  address and port) and the socket type in each `socket` event.
- Crash logs: an unhandled guest exception also logs the registers and the stack values that
  point into the guest module range, so the game call chain can be reconstructed.
- The online connection files are the same as in 0.4.7.

## 0.4.7 — Linux startup crash fixed

- Linux (Proton or Wine): NHL 17 no longer crashes a few seconds after the window opens
  (report #1). Wine's C runtime dropped the read buffer of game files whenever the emulator
  checked a file's size, so the next read skipped ahead, the game misread an archive table
  and never mounted `boot.big`. Read-only files are no longer flushed.
- The online connection files are the same as in 0.4.6.

## 0.4.6 — Starts under Linux (Proton/Wine)

- Linux (Proton or Wine): the runtime package has `tools\crosscrease-nhl17.exe`, which starts
  the game online (`play`) and renames an online ID (`rename`) exactly like
  `run_nhl17_online.ps1` and `rename_online_id.ps1`, without Windows PowerShell. Proton and
  Wine do not provide PowerShell, so with the scripts a window flashed and the game never
  started. Each start writes `logs\online-<time>\launch.log` in the player's data folder
  (with the Wine version when there is one), and a failed start shows a message naming it.
  The CrossCrease launcher runs it from 0.9.1; older launchers keep using the scripts, which
  are still included.
- The emulator (`shadPS4.exe`) and the online connection files are the same as in 0.4.5.

## 0.4.5 — Online Team Play hub stats

- Online Team Play: the hub's Ranked OTP Quick Match tile shows the player's games, rank and
  goals-assists-points (with the placeholder avatar, as on the Online Versus hub). The
  game's own OTP hub scripts ignored the stats once they arrived and waited forever for an
  avatar that cannot be downloaded, so the tile stayed empty. The compatibility patch
  (update 1.08) corrects those two script lines in `boot.big` the way the Online Versus hub
  already does it, as the game reads the file. The game files on disk are not changed.
  Needs a CrossCrease NHL 17 server with OTP stats (server 0.3.7 or newer).
- Patches: new patch line type `chunkzip_text` (`File`, `Offset`, `Find`, `Replace`). It
  replaces text of the same length inside a compressed record of a game file while the game
  reads it. The record is rebuilt from the player's own file, so no game data ships with the patch.
- Nothing else changed since 0.4.4.

## 0.4.4 — Crash reports

- Crash file for crash reports: when the emulator catches a crash (an unhandled exception or a
  failed assertion), it writes `user\log\crash.txt` next to `shad_log.txt` with a few
  `key=value` lines: `kind` (`exception` or `assert`), `code`, `address` (the exception address,
  or `file:line` of the assertion), `time` and `version`. `run_nhl17_online.ps1` writes one with
  `kind=exit` when the game ends with a non-zero exit code and the emulator wrote none. The
  CrossCrease launcher (0.9.0 and newer) finds the file and offers to send a crash report to
  the CrossCrease team. Nothing else changed since 0.4.3.

## 0.4.3 — Encrypted game services

- PSN WebAPI requests (profile, entitlements, sessions and invitations, which carry the
  player's sign-in token) go to the server over HTTPS (`psn_webapi_tls_port`, 31319, in
  `online\server_connection.json`). The emulator accepts only a certificate issued by the
  CrossCrease CA in `online\generated\`, whatever the game asks for and even with
  `Network.disable_https`. There is no fallback to plain HTTP.
- Blaze (matchmaking, stats, EASHL, HUT) is encrypted too. That needs no runtime change: a
  CrossCrease server 0.3.5 or newer tells the game to use TLS, and the game checks the server
  against the CA in the trust patch every release already loads, so older runtimes get it as
  well.
- Needs a CrossCrease server 0.3.5 or newer. Older servers have no HTTPS WebAPI, so online
  features that use it fail against them.

## 0.4.2 — Encrypted sign-in

- Signing in to the CrossCrease server is encrypted (TLS). Before, the online ID, password and
  sign-in token crossed the network in plain text. The emulator's shadNet connection, its
  server check and `tools/rename_online_id.ps1` connect to the server's encrypted sign-in port
  (`identity_tls_port`, 31318, in `online\server_connection.json`) and accept only a server
  certificate issued by the CrossCrease CA that ships in `online\generated\`; the Windows
  certificate store is not used. There is no fallback to the unencrypted port.
- New emulator setting `Network.shadnet_ca_certificate` (CA certificate file; empty keeps the
  unencrypted connection). `tools/run_nhl17_online.ps1` sets it for the session.
- Needs a CrossCrease server 0.3.4 or newer. Older servers have no encrypted sign-in, so this
  runtime cannot sign in to them.

## 0.4.1 — Own server name

- The default server is `nhl17.crosscrease.com` (before: `crosscrease.com`). Both names reach the same server, so players on older releases keep connecting and nobody has to change a setting. A custom Server setting in the launcher is not affected.
- `tools/package_release.ps1` warns when the default server name does not resolve.
- The emulator is unchanged from 0.4.0.

## 0.4.0 — Base game online

- The base game (1.00, **Start with the game update** turned off) now plays online. Before, `tools/run_nhl17_online.ps1 -BaseOnly` started it offline. Base-game players are matched only with other base-game players, and update players only with update players. Online play uses the roster built into each game version; nothing is downloaded. Needs a CrossCrease server 0.3.0 or newer (older servers sign the base game in, but Ranked Quick Match stops at "Unable to download rosters").
- The base game cannot load a profile saved by the update, and its "Create New Profile" replaces it. When an update is installed, `tools/run_nhl17.ps1 -BaseOnly` with a data folder first copies the player's saves to `<data folder>\save-backups\<date>-before-base-game\` (newest 5 kept).
- `tools/run_nhl17_online.ps1` has `-AllowMultipleInstances` for developer tests with a second player on one PC (each needs its own runtime folder).
- Verified on one PC against a local server: two base-game players matched in Ranked Quick Match and reached live gameplay. Not verified: a base-game player against a CrossCrease server on the Internet.

## 0.3.0 — Online passwords, renaming

- The default server is `crosscrease.com`. Players can leave the launcher's Server setting at `default`.
- Requires CrossCrease launcher 0.7.0 or newer; older launchers ask for a launcher update first.

- `tools/run_nhl17_online.ps1` signs in with the player's password. The CrossCrease launcher 0.7.0 passes its Password setting in the `CROSSCREASE_SETTING_PASSWORD` environment variable; developers can use `-Password`. Without either, the shared developer password `local-only` is sent, which CrossCrease servers on the Internet refuse.
- The password is never written to disk: the script leaves `shadnet_password` in `users.json` empty and hands the password to the emulator in `SHADPS4_SHADNET_PASSWORD`, which the emulator uses for the primary user and then removes from its environment.
- A rejected sign-in shows a notification: wrong password, online ID not accepted, or refused (too many wrong passwords or a suspended account). Before, the game only stayed offline. These server warnings stay on screen for 20 seconds (other notifications 6), so they are still visible after the boot logos.
- A friend request from the friends overlay (F2) that the server refuses shows why: no player with that online ID, already friends, or refused (you blocked them, or a friend list is full). Before, the name stayed under sent requests with no reply. Blocking needs a CrossCrease server with blocking support.
- New `tools/rename_online_id.ps1` renames the player's online ID on the server and keeps the account (HUT, stats, friends, password). The CrossCrease launcher runs it when a player changes their Online ID in Player settings and chooses to rename. The password comes from `CROSSCREASE_SETTING_PASSWORD` (developers can use `-Password`). Needs a CrossCrease server with renaming; older servers give a clear message. The runtime package includes it.

## 0.2.0 — Online files included, background pad input, invite fix

- The runtime package now includes the online connection files in `online\`. The separate `crosscrease-nhl17-online-<version>.zip` is no longer published.
- `tools/run_nhl17_online.ps1` uses the bundled `online\` folder by default and starts the base game offline with `-BaseOnly`. The CrossCrease launcher's single **Play** button runs it.
- The feed requires CrossCrease launcher 0.6.0 or newer.
- Pad pipe: started with `SHADPS4_PAD_PIPE=true` (set by `tools/run_nhl17.ps1`), the emulator accepts pad 1 button presses on the local named pipe `\\.\pipe\shadps4-pad-<pid>` (`<button> <1|0>` per line). Input reaches the game while its window is in the background. `tools/control_nhl17.ps1` uses the pipe automatically and no longer needs `-Focus -NativeInput` with such a runtime; button names include `L1`/`R1`/`L2`/`R2`/`L3`/`R3`/`Touchpad`.
- Pad pipe buttons also navigate the emulator's own overlays (for example the session invitation dialog and prompt), so they can be operated in the background too. A new `share` pipe button (`control_nhl17.ps1 -Keys Share`, hold it with `-HoldMs 800`) reaches only the overlays, never the game; holding it focuses an invitation prompt.
- Invitation dialog: the friend list and the pending-invitation list can be reached with the controller's D-pad (previously gamepad navigation skipped over them, so a controller user could not tick a friend).
- Accepting a HUT Play a Friend invitation from the main menu no longer stays on "Connecting". New compatibility patch `patches/nhl17-compat.xml` (update 1.08 only, applied in memory; game files are not changed). The cause is in the game's own menu logic: on the main menu, the invite flow's online check sends its login request before the invite flow clears all pending menu requests, so the login reply was thrown away. The patch keeps the replies of requests made after a game mode was left (at most 8). `tools/run_nhl17.ps1` combines this patch with the server trust patch, because the emulator accepts one patch file; the runtime package now includes `patches\`. Verified with two players on one PC: a main-menu accept reaches Select Team on both, and accepting inside HUT still works.

## 0.1.1 — Update test

- No gameplay or compatibility changes. This release exists to verify that the CrossCrease launcher offers and installs runtime updates (the previous version stays on disk for rollback, and player data is untouched).
- `shadPS4.exe` is rebuilt from this tag, so its built-in commit information changes.

## 0.1.0 — First test release

- First CrossCrease NHL 17 runtime and online connection packages, installed by the CrossCrease launcher.
- Based on shadPS4 0.21.0 with CrossCrease NHL 17 compatibility, performance and online work.
