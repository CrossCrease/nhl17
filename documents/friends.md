# CrossCrease friends panel in NHL 17

F3 opens the CrossCrease friends panel, the same panel every CrossCrease game uses
(`externals/friends-panel`, public repository `CrossCrease/CrossCreaseNet`, formerly `friends-panel`; it started as the
NHL 27 / Faceoff panel). The emulator settings moved from F3 to F2. A saved `global.ini` with the
old keys (`hotkey_emulator_settings = f3`, `hotkey_toggle_friends = f2`) is swapped once at start.

## EASHL Drop-In dressing room

On NHL 17 base 1.00, open EASHL > Play Drop-In > Group Matchmaking.
Once the room opens, press F3 and hover an online friend for **Invite**,
open **NHL 17 players** to invite someone who is not a friend, or use Triangle and select them in the game picker. Allow a few seconds
for the server to publish the room. Both players need linked CrossCrease IDs
and the same game version. Accept the CrossCreaseNet invitation to join,
choose different positions and let the room leader start matchmaking.

The game server must support room invites. The room owner invites players
to the same group. The VS menu still offers separate private challenges.
Club membership and Club Seasons rooms use their existing paths.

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
- Challenges only between players in the same game and the same game version, friends or not unless the other
  player takes invites from friends only (panel: `CanPlay`;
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

## Verified (2026-12-12, base game 1.00, panel ef75b29)

Two NHL 17 1.00 clients (`run_nhl17_online.ps1 -BaseOnly`, encrypted sign-in on 31318, runtime folders
without 1.08 roster saves) against a local server17 `friends` build (with `main`'s sign-in hardening
merged) on the LAN address and a local CrossCrease ID service (`CROSSCREASE_ID_URL`,
`CROSSCREASE_ID_FILE` pointing at test files):

- Player A had an ID file (written as the launcher writes it): about 30 s after sign-in the account
  was linked with the panel closed (`links`: `nhl17`, account 11; identity log "link from the friends
  panel ... 200").
- Player B had none: F3 showed the Join CrossCreaseNet card; Join with a name created the ID, wrote
  the ID file and linked the account (`link` 200, "Welcome to CrossCreaseNet").
- "NHL 17 players" listed A as "NHL 17 as CCFriendA · Online"; Add, then Accept on A: friends, with
  Chat and VS (same game and version 01.00).
- Chat both ways, unread badge on the receiver.
- A challenged B (VS), B accepted ("Open Online Versus ... You will only meet FriendTestA"); both
  chose Online Versus > Ranked Quick Match: "Match found · You play FriendTestB", team select
  CCFriendA vs CCFriendB; the ID service showed the challenge `matched` and both players `match`
  / `versus`.

Not covered: playing that match to the end, presence ("where" in the game: NHL 17 sends none yet, so
friends show "Online"), 1.08, and creating the ID through the launcher's own window (the test wrote
the same file format the launcher writes). Cosmetic: the challenge line reads "Online Versus · Online
Versus" (game mode label next to the mode name).

## Verified (2026-12-15, base game 1.00, panel 0.2.0 + f758d34)

Build of `main` with the panel at f758d34 (CrossCreaseNet 0.2.0 plus the account-page fix), copied
into `artifacts/player3-runtime` and `player4-runtime` (originals put back afterwards). Two 1.00
clients started with `artifacts/probe-tools/eashl-nav/base-client.ps1 -Player 3|4 -Server
127.0.0.17 -LocalIp 127.0.0.23|.24` (plain sign-in on 31313, own loopback addresses), against a local
server17 (`main` code) and a local CrossCrease ID service (`CROSSCREASE_ID_URL`,
`CROSSCREASE_ID_FILE` pointing at test ID files). The saved profiles were from 1.08, so the game
showed "Title update is required to load your profile"; Continue Without Saving is enough for the
panel. The server forwards every panel op to the ID service unchanged, so no server change was needed.

- Chat with a player who is not a friend: A opened "NHL 17 players", clicked B and sent a message; B
  saw it under Messages with the unread badge.
- B unticked "Players who are not my friends can message me" (the click that closed NHL 20 before
  f758d34): no crash, the note changes to "Only friends, and players you wrote to first ...".
- B pressed "Make a sign-in code": the code is shown, no crash.
- Look for a match: NHL 17 has one mode, so the button posts at once ("You are looking for a match ·
  Online Versus · 30 min left"). A saw the post with Play; Play showed "You asked ... to play" on A
  and "... wants to play · Answered your post" with Accept / Decline on B. Decline used; Accept
  (walking into Online Versus) was not repeated here.

What did not work first: `run_nhl17_online.ps1` with all clients on 127.0.0.1 failed with
"Network connection issue": the redirector TLS handshake from 127.0.0.1 ended in an EOF and a
second try dropped the sign-in. With `SHADPS4_LOCAL_IP` set to each client's own loopback address
(as `base-client.ps1` does) both signed in. Not covered: 1.08, a match started from a post.

