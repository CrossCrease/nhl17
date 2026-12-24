# Live rink (CrossCrease live) for NHL 17

The runtime reads where the puck and the players are while a match is played and sends it to the
CrossCrease server the player is signed in to, so crosscrease.com can draw the game live ("Show
Live Action" on the Matches page). Code: `src/core/crosscrease_live.cpp`. NHL 27 has the same
feature in Faceoff; both servers write the same file format.

## How it works

- After the executable is loaded, `CrossCreaseLive::Start` checks the version by the text
  `Game_Clock` at a known address. An unknown executable turns the feature off.
- A sampler reads guest memory about 60 times a second (ReadProcessMemory / process_vm_readv, so a
  bad address never crashes the game). A match counts when the rink width is set and at least
  three players per team are active. Changed frames are kept at most every 30 ms (about 30 a
  second); a still picture every 250 ms.
- Goals come from the score: when a team's `Team_Score` goes up, a goal is sent with the period,
  the clock and the puck's place. Only while the score is not found yet does the old guess run (the
  puck inside a net, past the goal line 27.13 m, less than 1.12 m deep, within 0.95 m of the middle,
  while the clock runs).
- `homeDefends` comes from the game's own `Team_AttacksUp` (below); only when that is unknown from
  the teams' places at faceoff drops.
- Team stats come from the game's named variables (below), rescanned until found. Sent: score,
  shots, hits, blocked shots, passes and completed passes, faceoffs won, time on attack (s),
  penalty minutes (s), power-play goals and chances, short-handed goals, power-play time (s),
  breakaways and breakaway goals, `delayed` (a delayed penalty is waiting against that team) and
  `powerPlay` (that team is on a power play now).
- During an intermission (`Game_IsIntermission` or `Game_IsPeriodOver`) no players are sent: the
  game leaves them frozen and active.
- Pulled goalies: a goalie slot counts only while its team has not pulled the goalie
  (`Team_GoaliePulled`), the extra-attacker slot only while it has. Offline the player in the penalty box
  stands at x -14.2 m, outside the rink, so the rink check drops him. Online (1.00, test match
  2026-12-14) his slot does not go to the box: it stays active, frozen to the decimetre where the
  penalty was called, until the power play ends. So while a team is short-handed (the other team's
  `Team_OnPowerPlay`), the runtime leaves out its skater who has stood still the longest, if he has
  not moved for 1 s of running clock or for 3 s while a teammate moves; at most one per team. Checked
  by replaying the rule over the recorded test frames: the frozen dot is gone for the whole power
  play, one moving skater was dropped for 0.5 s at the call. Released in 0.4.19.
- `CROSSCREASE_LIVE_DUMP=<file>` writes every report the runtime sends as one JSON line (tests).
- Every 500 ms the newest frames go to the server as ShadNet command 51 (`CrossCreaseLive`) with a
  JSON body, on the already signed-in connection (no extra key needed). The server answers
  `{"live": true}` while the player is in a running online game on that server, `{"busy": true}`
  when reports come too fast, and the runtime slows down otherwise (5 s, 3 s, 60 s on errors).
  Offline games are never stored: the server only accepts reports for a running online game.

## Addresses, NHL 17 1.08 (ELF vaddr; live = eboot base + vaddr)

| What | vaddr | Notes |
| --- | --- | --- |
| `Game_Clock` text | 0x33476eb | version check |
| Rink half width | 0x4757a4c | float 12.954 (m) |
| Clock ticks | 0x4757a70 | int32, 30 per displayed second, updated in whole seconds |
| Period | 0x46acd70 | int32 from 0; read 2 in the third period. (0x4757a80 stays 1: it is not the period) |
| Displayed clock seconds | 0x46acd64 | int32 |
| Puck | 0x4787590 | float x, y, z (m); x across, z along the rink |
| Player slots | 0x472f2e0 | 14 x 0x720; position floats at +0; int32 active at -0x130, team (0 home, 1 away) at -0x12c; slots 0 and 7 goalies, 6 and 13 unused extras |
| Binding vtable | 0x3e0a5f0 | scoreboard bindings in the heap (0x7000000000-0x7100000000) |
| Value record vtable | 0x3ef9bf8 | at record - 0x20 |
| Game variable vtable | 0x3e0a348 | static match only (see below), not checked in a running 1.08 game |

Scoreboard binding entry: `[u64 FNV-1 hash of the name][u64 binding vtable][u64 record][u64 flags]`;
live entries have flags `1 << 32`. The record holds `int32 [home, away]`. Always bound: score,
shots, hits, blocked shots, faceoffs. Passing, time on attack, penalty minutes and power plays are
bound only while the pause screen is open, so they show up after someone paused.

Checked on a CPU vs CPU Play Now game: team 0 is home (score order and the net the away goal went
into), the clock, the period in the third period, puck and player movement, team stats against the
pause screen. End to end with a local server17: runtime reports, server answers `live`, the website
draws the rink.

## NHL 17 1.00

Ported from 1.08 by matching the code that uses each address, then checked on a running 1.00 Play
Now game (Pittsburgh home vs San Jose): clock ticks counting down with the displayed clock, period 0
in the first period, the puck, all 12 players in the slots (team 0 home), the rink width, and 209
live scoreboard bindings whose records carry the value vtable.

| What | 1.00 vaddr |
| --- | --- |
| `Game_Clock` text | 0x32acb0b |
| Rink half width | 0x46a7bac |
| Clock ticks | 0x46a7bd0 |
| Period | 0x45fe890 |
| Displayed clock seconds | 0x45fe884 |
| Puck | 0x46d7540 |
| Player slots | 0x467f5f0 |
| Binding vtable | 0x3d64850 |
| Value record vtable | 0x3e52d08 |
| Game variable vtable | 0x3d645a8 |

The code-matching port got the clock and rink width wrong (0x46f15a0 / 0x46f157c read 0); they were
found by value instead, 0x24 apart as in 1.08.

## Game variables (team stats, power play, delayed penalty)

The game keeps every scoreboard and game value as a named variable object in the heap:
`[u64 vtable][char* name][u64 FNV-1 hash of the name (low 32 bits)] ...`, and word 12 + 0x20 is
the value record (`int32 [home, away]`; record - 0x20 holds the value record vtable). NHL 17 1.00
has one object per name (1962 names in a match; NHL 20 has two sets). The names are on the heap.
The runtime scans the heap once for the binding entries of all wanted hashes and for variable
objects (name string checked), takes as anchor the variable whose record is the most-bound
`Team_Score` record, and for each stat the variable nearest to it (else the most-bound binding).
So passing, time on attack and the power-play values are found without opening the pause screen.

The 1.08 variable vtable 0x3e0a348 was found statically: its entries move by the same 0x5de00 as
the binding vtable's between 1.00 and 1.08, and the functions they point to match. Not yet checked
in a running 1.08 game.

| Name | Meaning (checked on 1.00) |
| --- | --- |
| `Team_Score`, `Team_Shots`, `Team_Hits`, `Team_BlockedShots`, `Team_FaceoffsWon` | as on the pause screen |
| `Team_Passes`, `Team_PassesCompleted` | passing % = completed / passes (BOS 16/24 = 66.7 %, ANA 30/35 = 85.7 % matched) |
| `Team_AttackTime` | seconds (134/169 matched) |
| `Team_PenaltyMin` | seconds (a minor = 120) |
| `Team_PPGoals`, `Team_PPChances`, `Team_SHGoals` | counts; a power-play chance counts only when that power play ends |
| `Team_PPMin` | seconds on the power play (165 after a full minor that ended at a whistle) |
| `Team_BreakAwayAttempts`, `Team_BreakAwayGoals` | counts (stayed 0 in the test games: non-zero not seen yet) |
| `Team_DelayedPenaltiesWaiting` | 1 for the team that will get the penalty, while play goes on |
| `Team_OnPowerPlay` | 1 for the team on the power play |
| `Team_GoaliePulled` | 1 while that team's goalie is pulled (also during a delayed penalty) |
| `Team_AttacksUp` | 1 for the team that attacks towards +z; home 0 = home defends +z (checked with the goalies' places in period 2) |
| `Game_IsPeriodOver`, `Game_IsIntermission` | [1, 0] from the end of a period (clock 0) through the intermission |

A delayed penalty seen in a CPU game (period 3, 06:24): `Team_DelayedPenaltiesWaiting` [0, 1]
and `Team_GoaliePulled` [1, 0] together; at the whistle both went back to 0, `Team_OnPowerPlay`
became [1, 0], `Team_PenaltyMin` [0, 120]. The box score called it Slashing (Minor).

What the penalty was for comes from the event log, see below. The game also has the infraction names as bit flags
(BOARDING 0x1, CHARGING 0x2, CROSS_CHECKING 0x4, ELBOWING 0x8, FIGHTING 0x10, HIGH_STICKING 0x20,
HOLDING 0x40, HOOKING 0x80, INSTIGATOR 0x100, INTERFERENCE 0x200, ROUGHING 0x400, SLASHING 0x800,
TRIPPING 0x1000, ..., DELAY_OF_GAME 0x80000, TOO_MANY_MEN 0x200000, UNSPORTSMANLIKE 0x400000,
INTERFERENCE_GOALIE 0x800000, ..., KNEEING 0x10000000) and severities (MINOR 1, MAJOR 2,
MISCONDUCT 4, GAME_MISCONDUCT 8, PENALTY_SHOT 0x10, DOUBLE_MINOR 0x20), but no game variable holds the type.

## Penalties, the penalty box, offside (2026-12-15)

The report follows the CrossCrease live rink standard (version 2), the same for every game:
`goalieFirst` (the first player of a team's list is its goalie unless `goaliePulled` is 1 for it),
`penalties` (every penalty of the match so far, sent whole each time) and `box` (who sits in the
penalty box and the seconds he has left).

- `penalties` entry: `[ms, period, ticks, team, number, name, reason, minutes]`; name and reason are
  null when not known.
- `box` entry: `[ms, ticks, [[team, number, seconds], ...]]`, sent when somebody comes or goes, when a
  period starts, or when the game's timer is more than a second off what a countdown with the game
  clock would show (the "Penalty Time Scaling" rule and video replays can do that).

**The event log.** The game writes everything that happens into a list, which its box score reads.
The pointer at `0x44fd538` leads to the log object (vtable `0x3d003c0`); the first event is at +0xb0. An
event: +0x08 next, +0x10 previous, +0x18 u16 type, +0x24 i16 period from 0, +0x26 i16 clock (seconds left,
as the clock shows them).

| Type | Event | Fields used |
| --- | --- | --- |
| 62 | penalty called | +0x2e u16 1 = the whistle comes later (delayed penalty), +0x30 u16 player, +0x34 u16 infraction, +0x36 u16 severity |
| 67 | penalty whistle | its clock and period are the penalty's when the call was delayed |

The reader does what the box score code does: it lists the 62 events; for a delayed one it takes the
clock of the next 67. Player = team * 20 + slot; his place in the `Player_*` variables is
1 + team * 40 + slot. Severity: 1 minor (2 min), 2 double minor (4), 4 major (5), 8 match penalty (5),
0x10, 0x20 and 0x40 misconducts (10), 0x80 penalty shot (0). These are not the flags of the rules
setting above. Source: the code that adds a player's penalty minutes (1.00 0x39506 with the table at
0x306ad20, 1.08 0x39466 with the table at 0x30e0b40). Up to 0.4.22 the reader took 2 for a major: in a 1.08
match on 2026-12-24 it sent 5 minutes for "High Sticking (Double Minor)", which the game counted as 4.

Infractions 1-27: abuse of official, attempt to injure, boarding, charging, checking from behind,
cross-checking, delay of game, diving, elbowing, fighting, instigator, game misconduct, goaltender
interference, high-sticking, holding, holding the stick, hooking, interference, misconduct,
obstruction (holding, hooking, tripping), roughing, slashing, spearing, tripping, unsportsmanlike.

The offsets were read from the box score code (1.00 vaddr 0x26c8d30 and on) and checked in a running 1.00
match: the list, its count (+0xa8) and the events' clocks. For 1.08 the same places are pointer
`0x45a74b8` and vtable `0x3da4430`, found by matching the code around them; not checked in a running
1.08 game.

**The box online.** A penalized player's slot stays on the ice, frozen (see above). The number of
players of a team in the box (timers of 5:00 or less, so no misconducts) now says how many frozen
skaters to leave out, at most two, so a 5 on 3 and coincidental penalties are right too. Not checked
in an online match yet.

**Players.** `Player_PenaltySecondsRemaining`, `Player_JerseyNum` and `Player_LastName` are named
variables like the team's, but int32[81]: index 0 unused, 1-40 home, 41-80 away. The last name is an
FNV-1 hash; the text is found once per match in the game's table of hashed texts
(`[u32 hash, u32 unused, char* text]` on the heap; a text counts only when it gives the hash again).

**A power-play goal.** `Player_PenaltySecondsRemaining` keeps running to the end of the two minutes after a
power-play goal has let the player out (NHL 17 1.00, 2026-12-15: goal at 9:22, `Team_OnPowerPlay` 0, timer
until 8:43). So when `Team_PPGoals` goes up, the reader drops the other team's minor with the least time left.

**Offside.** `Team_IsOffside` is 1 for the team that is offside while the linesman waits (delayed
offside). `Team_OffsideNum` counts the whistles (seen going up on 2026-12-15). `Team_IcingNum` should do
the same for icing; it was not seen going up yet.

## 2026-12-15 - individual scoring (1.00)

Compared the 81 signed integers in Player_GoalsScored and Player_GoalsAssisted with
Team_Score in the offline named-variable recording (watch_vars.py, 51.59 s, away 1 to 2, slot 58 scored, 50 and 52 assisted).
Indices here are absolute, starting at 1. Reject a snapshot when team totals disagree.
The recordings establish counter changes only. Online reporting, player names and Action
Tracker video export still need verification. No video is present in the position stream.

In the 1.00 test profile, user/temp/<title ID>/replayPS4 contains Audio.replay and
RenderLowFidelity.replay. The offline CrossCrease inspector found 12630 complete render
records and 5 undecodable markers. Records start on 512-byte boundaries with RPLY,
an LZ4 frame and YLPR. Decoded records include SkaterHome_ and SkaterAway_ tables.
No decoded record started with a recognized MP4, WebM, RIFF or Ogg header. This is
evidence of game state, not a verified way to export video. Keep raw files local.

### 2026-12-15 - scoring verified in Play Now 1.00

CPU vs CPU, Marchand (63), Backes and Chara, first period 19:25 (34950 ticks). The scorer and time matched the on-screen
Action Tracker. The assist names came from the live player arrays. Path to replay:
Pause > Action Tracker. A rotating capture of the live game also saved the scoring play automatically. Select the goal and press Cross.
Captured the rendered game client area with PrintWindow, flags 3, at 1280x720. Cropped
the video panel only. The runtime dump went through the title's server parser, snapshot,
website cleaner, recorder and score correction. The stored scorer matched. Both Chromium
and the Windows launcher played the reviewed silent clip through the local video endpoint.
This does not test online transport or automatic Action Tracker selection.

## 2026-12-15 - individual box score, Play Now 1.00

Read Player_SkaterIndex or Player_GoalieIndex from each of the 80 player slots.
Add one to a valid index to access the 71-entry Skater or 11-entry Goalie
array. Each side occupies 35 skater and five goalie indices. A negative index
has no record. Player_PlayedSeconds and Player_PenaltyMin use player slots.
The new runtime produced 36 skaters and two goalies. Verified the full rows
through the game server parser, snapshot, website cleaner and replay encoder.
In vars17 the skater shots summed to 6 and 6, faceoffs won to 4 and 3,
plus/minus to -10 and +10. A separate BaseOnly run gave Marchand one shot
and Gibson one shot against. This run did not show nonzero individual PIM
or blocked shots. Verify those in a penalty game. No 1.08 or online test.

The Action Tracker clip still requires the game to display the event. No
automatic background renderer or automatic public client upload is enabled.

## 2026-12-15 - automatic local goal scene extraction, PS4 1.00

The replayPS4 RenderLowFidelity file contains LZ4 frames bracketed by RPLY
and YLPR. In decoded skater keyframes, the little-endian double at byte 6
is time in seconds. The MD@ model label ending in -Puck has XYZ floats 47
bytes after the beginning of that label. Compare X and Z in metres against
report decimetres using the approach to the net. The local research reader
checks the clock against a 30 Hz count across the entire scene. The raw
records are session data. They stay out of public archives and releases.

CUSA04326 base game, nhl17-new4 offline report and its replay. The first
period goals at 11:45 and 3:37 aligned independently to scene times 291.747
and 469.480 s. The offset drifted by about 17 seconds between them. The
two saved windows contained 250 records apiece. A constant clock offset
would have missed the second goal. No cross-process rendering test.

## 2026-12-15 - replay model and pose mapping, PS4 1.00

Offline inspection of RenderLowFidelity records found a row directory at
the offset in the last four decoded bytes. Variable-length sizes describe
the rows. Changes use literal bytes and skip/copy runs against a keyframe.
Model labels have a session-dependent prefix. Match the suffix to the
receiving model and its exact XYZ to field 8 of a numbered pose (zero-based).
Retain receiver object references. Pose fields 10 and 11 are a count and
a variable array with a two-byte header and 18 bytes per entry. Players
also have a 48-byte field 12. The field meanings are still under study.

CUSA04326 base game. In two offline AHL goal windows starting at records
4814 and 10091, 16 actors matched per frame. Transferring to other frames
in the same session (offsets -30 and +40) and decoding the result passed
for ten frames each. The Boston/Anaheim recording failed the lineup check
as expected. No cross-session playback verified. Do not enable this in
a client or publish clips from this test.

## 2026-12-16 - Action Tracker worker diagnostics, CUSA04326 1.00

Two base-only CPU matches, Anaheim at Detroit. Keep all test recordings
private. Only disposable offline receivers were modified. No runtime or
player input changes.

* Native deltas split on even one equal byte. Rebuilding 500 records
  (258 to 507 and 1860 to 2109) reproduced the decoded bytes exactly.
  Recompressing the 19:31 first-period goal with new LZ4 blocks and waiting
  for cache eviction led to actual playback. A read-only comparison found
  135 rebuilt frame prefixes and no original ones during playback.
* The 19:31 goal matched 14 puck trail samples. A shot chosen by clock
  alone accessed another part of the recording. Verify actual event reads.
  The second session used a different line during its own 14:41 goal.
  Reuse the receiving session's own earlier poses for changes between
  bench and skating. Bench field 8 had size 2, active size 16. In the
  second session the player pose indices differed from the source.
* The named puck's 752-byte field contains 64-byte motion samples from
  offset 80, count at 720. A second numbered pose (400 in the source,
  397 in this receiver) has six fields, with a count followed by 48 bytes
  per transform and four bytes per time. Copy the complete motion tail,
  retaining the receiver header. Without that second pose the native
  camera showed a low puck instead of the high shot.
* In an isolated test, 170 frames of the source scene mapped to receiver
  records 2028 to 2197. The 16 pose tails and puck transforms matched the
  source in every frame. This experiment permits decoded size changes
  only in the disposable test. Keep strict checks on by default.
* With the archived AHL match the local extractor's full index requested
  3,339,190,400 bytes. Probing LZ4 block boundaries and validating the
  selected windows requested 117,463,324 bytes for the index alone.
  Same 1,275 keyframes and both matched goal files. Warm-cache CPU time
  for indexing fell from 1.08-1.27 seconds to 0.22-0.27. These are local
  Python measurements. No live match frame-time impact was established.

* A read-only whole-slot comparison found 101 replacement blocks and no
  earlier versions after eviction. The second instance played the mapped
  goal in its own Action Tracker. A wide angle showed Detroit number 40,
  and the overhead view showed the puck in the net. This is one offline
  proof only. The receiver menu still names its own event. Bind video to
  the source game, period and ticks, never to the receiving event.
* For this proof the receiver template and camera cuts were selected
  manually. Need automatic matching, reliable cache replacement, strict
  limits on the data crossing machines, and live performance testing.
  Do not deploy or send raw game records to a server.

## 2026-12-16 - in-match capture and automatic receiver matching

PS4 CUSA04326 1.00, offline Anaheim at Detroit, 60 Hz, CPU-controlled
teams. Used the base-only test runtime with TimingLog and live reports.
Nine 20-second phases in order: off, on, stress, off, stress, on, off, on,
stress. Timing and reports stayed enabled throughout. For stress the
watcher ran while an archived two-goal recording was extracted every
five seconds. No goal occurred inside those nine intervals. Based on
complete one-second VideoOut samples ending at flip_rate 0:

| Extractor | Samples | Frames | Frames/s | Late | Max ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Off | 50 | 3026 | 59.88 | 0 | 34.00 |
| Watching | 41 | 2461 | 59.42 | 0 | 33.72 |
| Stress | 37 | 2195 | 58.80 | 0 | 33.73 |

These include transitions from 30 Hz cutscenes. The runtime changes its
late-frame threshold with the target cadence. Different plays were sampled,
so the FPS differences cannot be attributed to the watcher alone. The
test excludes network transfer, background native rendering, encoding,
spectator video and any extra cost of enabling live reports themselves.

The continuing watcher extracted a new second-period goal at 11:34.
All 16 approach samples matched. No late frames in the 11 seconds around
file creation, including the 60 to 30 Hz transition. After the circular
recording reused its first extents, a fresh index recovered the same file
byte for byte. Index in time order but revalidate physical continuity.

Two substitutions in the event yielded 16 or 17 visible actors. A late
keyframe followed its first two deltas in physical order. Moving it before
them restored the 30 Hz timestamps. A receiver catalog constructed from
1,067 keyframes found stable role assignments. The offline job preserved
2,780 actor pose tails and all 170 puck transform sequences. It fits its
compressed slots, but 40 decoded frames exceed the original sizes by up
to 7,863 bytes. Strict mode blocks this job. No native playback test of
the new 11:34 scene. Do not publish experimental output.

### 2026-12-16 — Offline receiver allocation and concurrent playback, 1.00

The earlier per-record decoded-size comparison rejected valid motion.
The private worker now keeps independent native high-water marks for
keyframes and deltas within a single recording. These are empirical
limits, not measurements of the game's allocation. When a delta is too
large, including isolated equal bytes as literals can reduce the run
directory. Decode back to the exact mapped frame, preserve key cadence,
and keep every compressed slot and its offset. The 11:34 event passed
these checks. In a separate receiver it first exceeded the observed
key peak by 1,196 bytes. Replaying a growing snapshot triggered an
automatic retry that reproduced the full snapshot's 170 records exactly.

In a fresh ANA at DET worker the first-period 9:08 goal was the receiver
event for the earlier 19:31 goal. The worker selected the goal from the
Action Tracker list, then a read-only comparison found 101 replacement
slot matches and zero original matches, up from zero of either before
selection. The rendered camera followed Detroit number 40. The inbox
received only the cropped MP4. The local website attached it to 19:31,
served a range request, and retained its link after finalization.

A second CPU vs CPU game ran concurrently on the same RTX 5090 host.
Six runs of the same event each covered 14 seconds of native Action
Tracker playback, window capture, H.264 encoding, private loopback HTTP
upload, website transcoding, attachment and range verification. The
extractor watched the second match during the last five runs. No source
goal occurred during those intervals. Its subsequent 4:01 goal matched
13 approach samples. The baseline followed shutdown of the renderer.

| Player, complete VideoOut intervals ending at flip_rate 0 | Intervals | Frames | Frames/s | Late | Max ms |
| --- | ---: | ---: | ---: | ---: | ---: |
| Concurrent renderer and local delivery | 68 | 4104 | 59.87 | 0 | 33.774 |
| Player alone | 64 | 3871 | 59.94 | 0 | 33.487 |

Across both frame rates there were zero reported late frames in 80
concurrent and 87 baseline intervals. The local PUT took 6.5 to 36.5 ms
(median 9.0 ms). Total elapsed capture through range verification was
14.87 to 15.11 seconds. The windows include cadence changes and different
plays. This does not isolate a causal FPS cost or measure internet upload,
online input latency, worker startup, mapping, cache verification, or a
complete live goal-to-website delay. No production service was changed.

In a further same-roster session, the receiver needed more shifts to
supply missing player poses before it could accept the earlier 11:34
goal. The menu had a light away badge and a red home badge. Reading
the GOAL text instead of the badge allowed selection of the second goal
in the list, the 15:26 event. The first cache sample saw only 31
replacement slots. A later one saw 96 and no originals. Resuming the
test produced a 14-second clip with Anaheim number 16 scoring. The
local website stored it under the original second-period 11:34 goal.
The worker now retries incomplete cache reads and rejects any observed
original slot. These checks are experimental and cannot prove that
every decoded model or camera frame is correct.

The earlier 19:31 clip played alongside the rink in the local browser
example and in a launcher test window. Both removed playback automatically.
The launcher fetched a local MP4 using a simulated live update. Neither
test used a public game server.

A second-period recording had opaque gaps of one and seven allocation
units. Preserve intervening bytes and cap each replacement at the
original record's rounded extent. All three event windows from that
worker decoded with 170 continuous frames each. Rechecking the earlier
receiver samples preserved decoded frames and offsets for both scenes.
The 11:34 output retained 1,471 additional original padding bytes.

Do not infer missing pose indices from a matching roster. Only one of
33 jointly observed skaters had the same pose index in two of these
sessions. Missing substitutions still block rendering until the worker
has seen the appropriate skaters. The lab process handles one compatible
event at a time. Provisioning, worker recycling, camera trimming and
network delivery from live players remain open. No guarantee of every
goal or of performance on other hardware.

### 2026-12-16 — Automated cross-period worker test

The 1.00 worker held 140 original records for its 1:06 second-period
goal. Playing other clips left them cached. Letting the worker resume
into the third period reduced the count to 84, then 58, then zero.
The worker checks before auto-pause and again before writing. Holding
the period trigger and pressing left in Action Tracker selects the
previous period. The input is confined to the reserved worker.

With the worker playing in the third period, one invocation processed
the earlier 19:31 recording through extraction, preparation, worker
pause, period selection, playback, capture and private local HTTP
delivery. There were 14 approach matches. The worker read 32 then 76
mapped records and no originals. The 4,061,072-byte MP4 showed Detroit
number 40. The website test archive kept it under the original goal,
including after finalization. The browser preview and launcher harness
both played that MP4 and dismissed the video automatically.

The opposite-end 4:01 source remained blocked. Even with 34 skaters
observed, one required home skater had no active pose in the catalog.
The test used an already running worker and a saved source recording.
Live online transfer and unattended coverage of all goals remain open.

### 2026-12-16 — Bench mapping and online upload timing

On NHL 17 1.00, a seated pose stores X and Z in the first eight bytes
of field 9. Matching those bytes to the named model at offsets 16 and
24 of field 0 gave the same pose index as active play for all 34
observed skaters in one offline receiver. Require unique matches over
at least three distinct timestamps spanning five seconds. Check roster
and rig compatibility before carrying the source motion into the local
slot. This resolved SkaterHome_7 at slot 338 in that session and let
the 4:01 source pass preparation. Slot numbers are session evidence,
never constants. Playback quality for this case still needs inspection.

With Detroit's goalie pulled in a private online match, the goalie had
a short bench pose and a sixth skater could be active. A sampled check
mapped 145 of 146 selected frames without the active home goalie and
rejected one unsupported strength. This checks role sets only.

Two 720p base clients on one RTX 5090 played through regulation and
overtime on a local server. During the monitored interval through the
end of overtime, 60 Hz gameplay averaged 59.73 and 59.71 FPS. During
timing intervals overlapping 32 local HTTP uploads of a saved
4,061,072-byte native goal video the clients averaged 59.98 and 60.00
FPS. The other gameplay intervals averaged 59.72 and 59.69 FPS.
The comparison is observational. The score was 0–0 through overtime.
The run did not measure encoding a fresh online goal or WAN delivery.

### 2026-12-16 — Native video from a private Online Versus match

NHL 17 1.00 recorded five Detroit goals against Anaheim. A fresh extraction
from each client's saved replay yielded five 250-record scenes with
independent puck alignment. The first client reported 10:43 where the
second reported 10:44. Match on the source client's clock first, then
require a unique matching puck trail and period before linking across
clients. Never round the clock and assume two goals are identical.

One delta at physical index 123 decoded at tick 131 against its own key.
Both indices are relative to the selected 170-record window. In a separate
receiver, physical index 28 belonged at tick 41. Reorder for decoding only
when a single permutation passes the complete 30 Hz clock check. Preserve
each physical index and allocation when encoding for the receiver.

At the circular boundary, records continued at zero and in a separate
overflow area. Following both cursors with the recorded key positions and
delta timestamps recovered the 6:05 goal. Later windows contained a run of
displaced deltas in overflow. Require one matching run and full decode
before accepting a scene. These were observed layouts in this match.
Other matches may differ. No synthesized motion or replacement frames.

An isolated base-game CPU match rendered the 16:20 goal using a different
period's event. Cache checks saw 93 mapped slots and no originals. The
private HTTP inbox accepted 5,812,322 bytes. Two more sessions delivered
14:20 and 17:42. The first two clips show different plays by number 51.
Local website archive checks returned partial MP4 data for all three.
The website preview played a clip alongside the rink. Rendering happened
after capture and took minutes waiting for compatible events. This does
not measure real-time delivery, remote transport or player impact.

### 2026-12-16 — Five private goal clips and camera validation

All five NHL 17 1.00 goals from the controller test now have 14-second
native video clips. All five played in the local browser preview. After
finalizing the local website archive, each period and tick pair matched
one stored video and all five SHA-256 digests verified. The archive
returned chronological order rather than upload order. The launcher
test used a simulated visible rink rectangle in an offscreen window
and the archive's 16:20 goal. It fetched the MP4, moved playback below
the rink at narrow width and closed the player at the end.

An opposite-end lab trial loaded 83 mapped records with zero originals
but followed the wrong goalie. Reject that combination before staging.
For the matching-end retry, the replay bar had edge values on both sides
of the brightness cutoff. Compare the same three columns on consecutive
rows when locating the upper edge. The retry kept the same selection,
saw 98 mapped records and produced the 6:05 clip. Only this retry was
attached to the goal. The 10:43 render used the second client's 10:44
recording, verified against the first client's puck trail.

The split-slot reader round-tripped three recorded windows through
temporary files without changing the saved sources. Live performance
with five renders and network uploads remains untested. The test
required separate worker launches, retries and review.

### 2026-12-16 — Scoreless standby playback

An isolated NHL 17 1.00 CPU game can supply an ordinary Action Tracker
shot even at 0–0. The private test used the same Anaheim and Detroit
rosters as the saved Online Versus match. Match the net direction and
align the shot's puck trail independently. Preserve strict net checks
on the source goal. Count both shots and goals in the menu and skip
faceoffs. Check the shot label again before playback.

A 45-second-old shot still had 170 original records cached in one run.
Check candidate records before pausing and repeat the check at staging.
Switching between mapped entries once froze playback despite a positive
read check. Use one worker per clip and reject frozen video. Ordinary
unmodified shots switched successfully. One saved receiver could map
only two of the five goals within its frame and slot limits. Keep these
limits and retry other workers.

In the hands-free run the scoreless worker played the saved third-period
17:42 goal using a first-period shot. It read 88 mapped slots and zero
originals. Conversion through local HTTP delivery took 18.79 seconds
after standby. Cold startup through delivery took about 173 seconds.
The nine-second MP4 was 3,521,473 bytes. A separate local website archive
test attached it by period and clock. The offscreen launcher fetched
it, moved it below the rink on resize and dismissed it after playback.

Parallel and serial mapping gave identical output for a separate trial
of the same goal. Checking the first timestamp before parsing unrelated
overflow footers, bounding speculative reads and fast decoding of short
integers reduced the five-goal extraction from 13.4 to 7.4 seconds on
the saved recording. All scenes matched byte for byte, including with
Windows background priority. Each scene was 9.3 to 9.7 MB. These are
local measurements. Continuous replenishment was tested with simulated
jobs. Full-match frame times, network impact, simultaneous game workers
and production delivery remain unverified.


### 2026-12-16 — Online extraction and delayed scoring

Two NHL 17 1.00 clients completed three periods of private Online Versus
at 720p. Both clients' puck paths aligned with each of three saved goals.
Each scene held 250 consecutive records. The live watcher saved the first
two. The third needed reprocessing during the match. The score changed
about 35 seconds after the puck stopped in the net at 4:51, when the
clock already read 4:47. A single score increase and sustained evidence
at one stopped clock recovered 4:51. Repeating extraction after the horn
recovered only the last scene. Keep early scenes as the recording wraps.

A first-period render froze. Another attempt exceeded a frame allocation
by 406 bytes. A more recent shot fit in offline checks, pending a live
cache check. The second goal passed automatic playback validation on
retry with 88 mapped blocks and zero stale blocks. A nine-second clip
reached the local archive after the horn in 20.76 seconds from warm
assignment. The launcher played it over HTTP and closed the player.
Neither of the other goals reached video delivery.

On one RTX 5090 host the two clients averaged 59.90 and 59.95 FPS
during running-clock intervals. A later single-worker phase averaged
59.96 and 60.00 FPS with one and zero late frames. The earlier parallel
stress phase had 49 and 22 late frames. A private loopback upload retry
took 32 ms during play. These observations lack a matched control and
exclude internet transfer. The old test server rejected extended rink
reports. The local archive used the current parser on the client reports
in parallel. Public delivery and rapid consecutive goals remain unverified.

### 2026-12-18 - NHL 17 1.00 replay playback and slot eligibility

The same offline profile offered Toronto instead of Detroit on a later
Play Now date. Verified the two English 720p CPU selection labels at
native resolution. Cycling the home team until the selected label matched
restored the intended matchup. Compare all 38 roster entries again before
mapping. This only establishes the Anaheim at Detroit test pairing.

Four native playback attempts exited in isolated workers, three with the
reviewed second-period goal and one with the first-period goal. In each
case the shot was recorded before all source skaters had taken a shift.
The fourth failure occurred even with every required skater in the later
catalog. Coordinate agreement at a bench seat and a successful 170-frame
decode are insufficient. Compare first observed active poses to the start
of each candidate slot. This rule excludes the four crashed attempts and the earlier frozen
render. All three successful deliveries pass it. This is a correlation. The crash mechanism is still unproven.

A new first-period render used the later 12:15 shot, after all required
skaters had taken a shift. It verified 63 mapped records and no stale
records, then delivered a 3,905,348-byte clip via authenticated loopback
PUT in 19.25 seconds from warm assignment. Cold preparation took several
minutes. Comparing the complete mapped files to the extracted scenes
confirmed 2,752 active poses for the first goal and 2,720 for the second
over 170 frames each, including puck motion. Both played on the local
website and in the launcher.

The reviewed second-period goal used a 15:57 shot after all required
skaters had taken a shift. It verified 60 mapped blocks and zero stale
blocks and delivered 3,276,785 bytes in 18.47 seconds once ready. All
2,720 active poses and puck transfers matched over 170 frames. Both
remaining goals needed separate offline workers. The local website and
launcher each played the three resulting clips in sequence, closed the
player, and opened each saved goal by its original period and clock.

Local playback test with a separate five-goal archive on Windows. The
website and launcher queued and played all five real clips, then dismissed
the player. All five archived links decoded and played in each client.
The test used delayed delivery and HTTP range reads on loopback with
existing video. It does not measure renderer throughput or internet
latency. The public website has no video player in the deployed Matches
script. No deployment or production test.

## Players' numbers on 1.08, online (2026-12-24)

Ranked Online Versus, Anaheim against Buffalo, two muted 1.08 clients (Precise), 60 fps throughout, three periods, overtime and
shootout. Both clients reported the same players; the server confirmed the feed.

- Ice time, shots, plus/minus, penalty minutes, hits and faceoffs taken of all 36 skaters equal the game's Box Score
  (ice time within the last second: the feed stopped just before the end).
- The last snapshot also had both goalies with the other team's shots (11 and 18).
- A second match, Anaheim against Anaheim, ended 1-0. The scorer, plus/minus on both sides and ice time equal the Box Score
  ("N. Ritchie (1) (Unassisted)"), and players with the same name and number on both teams stay apart.
- A private Online Team Play game (San Jose at Pittsburgh, 1-0): goal, both assists, passes and Murray's goal against equal the
  Box Score ("J. Pavelski (1) (P. Martin, J. Thornton)").
- In that game, the second of a session, all names were missing until the first intermission. At the start of a match
  `Player_LastName` still holds the players of the match before; their names were found and the search was not repeated. It
  now runs again when the players change. Checked: Anaheim against Anaheim, then Buffalo at Carolina in the same
  session, all names there from the first report with player numbers.
- Buffalo's skaters add up to 10 shots, the team total is 11. The game's own page has the same difference.
- `offsides`, `ppChances` and the whole match's four penalties were right. The double minor was sent as 5 minutes: fixed, see
  the severity list above.
- In 589 snapshots the skaters' hits, blocked shots and faceoffs won always equalled the team totals.
