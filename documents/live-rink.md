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

What the penalty was for is not read yet. The game has the infraction names as bit flags
(BOARDING 0x1, CHARGING 0x2, CROSS_CHECKING 0x4, ELBOWING 0x8, FIGHTING 0x10, HIGH_STICKING 0x20,
HOLDING 0x40, HOOKING 0x80, INSTIGATOR 0x100, INTERFERENCE 0x200, ROUGHING 0x400, SLASHING 0x800,
TRIPPING 0x1000, ..., DELAY_OF_GAME 0x80000, TOO_MANY_MEN 0x200000, UNSPORTSMANLIKE 0x400000,
INTERFERENCE_GOALIE 0x800000, ..., KNEEING 0x10000000) and severities (MINOR 1, MAJOR 2,
MISCONDUCT 4, GAME_MISCONDUCT 8, PENALTY_SHOT 0x10, DOUBLE_MINOR 0x20), but no game variable holds
the type (`PenaltyDetailString` has no text of its own; `Overlays_PenaltyCalled` is 0 between
penalties) and searching memory for the values found no record. Next step: trace the code that
writes "Slashing (Minor)" into the box score.
