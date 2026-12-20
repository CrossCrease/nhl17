# CrossCrease NHL 17 faceoff reports

## Capture

Use the Windows CPU sync branch with CUSA04326 01.00 and matching rosters. Both players press F8 once before entering Online Versus. Record one match per launch. Allow the opening faceoff to repeat twice if it loops. Close the game and accept the local report prompt on both PCs. Record whether the match played normally and which Game Style each player saw.

The starter creates a new session ID and waits for the runtime's signal. F8 enables extra records in the local NHL 17 log. Declining the prompt skips the CPU test and JSON export. The report includes CPU model, instruction features, arithmetic fingerprints, game and runtime checksums, game settings, positions, simulation values and network timing, sizes and hashes. The exporter selects structured fields and excludes player names, paths, packet bodies and raw logs. Share the JSON only if you choose. No dashboard connection is required.

## Compare

Run with Python 3.10 or later from the repository root.

~~~text
python tools/diagnostics/compare_faceoff.py first.json second.json
python tools/diagnostics/replay_cpu.py first.json --against second.json
~~~

Use matching game and runtime builds for attribution. Check the following in order.

1. Check build IDs, clock coverage and named Game Style candidates. These are raw values from the game variable. A mask can contain several candidates. An empty list means no verified binding was found.
2. Check saved mismatch reasons and reset counters. The receiver checks packet number, checksum and animation timer in that order. The counter and its threshold are recorded separately. A failure can precede a visible clock rewind. A rewind alone cannot identify its cause.
3. Compare native queue entries by match, attempt and index. The analysis recomputes the checksum from the ordered single-precision puck sum, countdown, and floored X and Z positions for 40 entities. It attributes a difference only when the corresponding inputs reproduce the game checksum. Display frames are asynchronous and can look different while native records agree.
4. Follow the goalie sources through the last pre-drop update, destination candidates, velocity correction, heading, speed and position stores. Timer offsets are relative to the first 35970 tick sample. The observed 1.00 timer advances by 33 per simulation step. Pre-drop writes are aligned backwards from that transition. Extra visits are reported separately.
5. Check reciprocal and reciprocal square root calls, controls and operands. Native CPU tables characterize the processor. The CPU sync branch uses its existing division and square root replacements during gameplay. Direct distance samples use slot 7 as a sentinel. Slots 0 through 6 identify the projected seven-slot loop. The comparison recomputes squared distances before using the samples.

The most detailed traces cover the first two opening attempts, up to 32768 recent math calls, 1024 goalie changes, 512 movement events per side and 8192 distance samples per attempt. Other session limits include 7200 display frames, 512 outgoing sync records, 32 mismatch pairs and 12288 datagram observations. Missing or evicted data is unknown. A truncated capture or a timing difference cannot establish the first divergent calculation.

## Build

Use the repository Windows build instructions and run `tools/build_start_program.ps1` with the .NET Framework compiler, LLVM clang and the Windows SDK installed. Keep the generated starter, `crosscrease-cpu.exe` and `VERSION` together. The release packaging script invokes this build. The legacy PowerShell game launcher has no post-exit diagnostic prompt. The offline comparison scripts stay in the source tree.
