# Input latency tools

`deke_measure.ps1` measures press to pixels: it sends right-stick flicks through the pad pipe as SDL
gamepad events (the real-controller path), grabs a square around the player from the desktop every
~4 ms and reports the first grab that changed clearly more than the scene's own noise.

```powershell
tools\latency\deke_measure.ps1 -GamePid <pid> -X 640 -Y 460 -Size 180 -Trials 20 -Setup "padqueue coalesce|present paced" -LoadHz 500
```

- `-X/-Y` are client coordinates of the player in a 1280x720 window; stand still in Practice.
- `-Setup` sends pad pipe commands first ("|"-separated). `-LoadHz 500` keeps the pad queue busy
  like a moving stick (small L2 analog changes that do nothing on screen).
- The game window must be uncovered (desktop capture). The script is per-monitor DPI aware.
- Start the game with `SHADPS4_LOG_INPUT_LATENCY=1` to also get the runtime's per-press stages.
