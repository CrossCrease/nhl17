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
- Goals: the puck inside a net (past the goal line 27.13 m, less than 1.12 m deep, within 0.95 m of
  the middle) while the clock runs, then the clock stays still. `homeDefends` comes from the teams'
  places at faceoff drops.
- Team stats come from the scoreboard bindings (below), rescanned until found.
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

Scoreboard binding entry: `[u64 FNV-1 hash of the name][u64 binding vtable][u64 record][u64 flags]`;
live entries have flags `1 << 32`. The record holds `int32 [home, away]`. Always bound: score,
shots, hits, blocked shots, faceoffs. Passing, time on attack, penalty minutes and power plays are
bound only while the pause screen is open, so they show up after someone paused.

Checked on a CPU vs CPU Play Now game: team 0 is home (score order and the net the away goal went
into), the clock, the period in the third period, puck and player movement, team stats against the
pause screen. End to end with a local server17: runtime reports, server answers `live`, the website
draws the rink.

## NHL 17 1.00 (not on yet)

Ported from 1.08 by matching the code that uses each address (count of agreeing references):

| What | 1.00 candidate |
| --- | --- |
| `Game_Clock` text | 0x32acb0b (exact string) |
| Period | 0x45fe890 (1581) |
| Clock ticks | 0x46f15a0 (12) |
| Rink half width | 0x46f157c (12) |
| Puck | 0x46d7540 (75) |
| Player slots | 0x467f5f0 or 0x46c3f30 (33 each) |
| Binding vtable | 0x3d64850 (120) |
| Value record vtable | 0x3e52d08 (81) |

Check them on a running 1.00 game (`run_nhl17.ps1 -BaseOnly`, a Play Now game), then fill in the
1.00 entry of `LAYOUTS`. The base game needs its own profile (it cannot load the update's).
