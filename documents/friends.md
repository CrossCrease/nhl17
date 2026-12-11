# CrossCrease friends panel in NHL 17

F3 opens the CrossCrease friends panel, the same panel every CrossCrease game uses
(`externals/friends-panel`, public repository `CrossCrease/CrossCreaseNet`, formerly `friends-panel`; it started as the
NHL 27 / Faceoff panel). The emulator settings moved from F3 to F2. A saved `global.ini` with the
old keys (`hotkey_emulator_settings = f3`, `hotkey_toggle_friends = f2`) is swapped once at start.

## How it is wired

- `src/core/crosscrease_friends.cpp` is the NHL 17 part (the panel's `Host`): game `nhl17`, one
  challenge mode `versus` (Online Versus), requests through the shadNet connection to the NHL 17
  server (command 52, `CrossCreaseFriends`), keyboard and mouse released to the panel while it
  is open.
- `src/sdl_window.cpp` hands every SDL event to the panel first; `src/imgui/renderer/imgui_core.cpp`
  adds its fonts and draws it after the runtime's own overlays.
- Sign-in (`src/shadnet/client.cpp`): LoginRequest field 7 carries the launcher's CrossCrease ID
  ticket (`CROSSCREASE_ID_TICKET`), field 8 the game version (param.sfo APP_VER), so the server
  can link the account and friends see which version a friend runs.
- The server (`crosscrease-server17`, branch `friends`) forwards the panel's requests to the
  shared CrossCrease ID service and pairs friends with an accepted challenge only with each other
  in Online Versus matchmaking.
- Challenges only between friends in the same game and the same game version (panel: `CanPlay`;
  ID service: "is playing another game"). Friends in other games are listed with their game and
  name there, but have no VS button.
- Text: the ImGui font atlas uses FreeType with light hinting (sharp small text, owner rule
  2026-12-11).

## Inherited from NHL 20 (cross-project rule)

The code was carried over from the NHL 20 runtime (`CrossCrease/nhl20`, branch `friends`), which
has the same shadNet client and ImGui. Verified for NHL 17 so far: it applies and builds on
`main` 0.4.16. Not yet verified on NHL 17: the panel in game on 1.00, linking, a challenge through
Online Versus matchmaking (`online_vs`).

## Verified (2026-12-11, base game 1.00)

- NHL 17 1.00 client (`-BaseOnly`) against a local server17 `friends` build and a local
  CrossCrease ID service, with an NHL 20 client signed in as a friend: the panel opens with F3,
  the friend shows as "NHL 20 as <name> · Online" without a VS button (different game), chat works
  both ways with messages arriving within about 1 s while the panel is open, and clicks and keys
  register within a frame or two.
- Not yet tested on NHL 17: an Online Versus challenge between two NHL 17 players (needs two 1.00
  clients), presence ("where") reporting, and 1.08.
