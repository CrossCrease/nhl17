# Releasing CrossCrease NHL 17

CrossCrease players never build this project. The CrossCrease launcher downloads the NHL 17 runtime, which includes the online connection files, from this repository's GitHub releases, verifies them, and installs them per user. This document describes how those releases are produced.

## What gets published

`tools\package_release.ps1` produces `artifacts\release\<version>\`:

| File | Contents |
| --- | --- |
| `crosscrease-nhl17-runtime-<version>-windows-x64.zip` | `runtime\shadPS4.exe` and its Visual C++ runtime DLLs, `runtime\defaults\user\` (default `config.json` and `users.json`), `tools\crosscrease-nhl17.exe` (built from `tools\start\CrossCreaseNhl17.cs` by `tools\build_start_program.ps1`), `tools\run_nhl17.ps1`, `tools\run_nhl17_online.ps1`, `tools\rename_online_id.ps1`, `LICENSE`, `LICENSES\`, a `README.txt` that names the exact source tag, and `online\`: the public client files from the Blaze project's NHL 17 player pack (`server_connection.json`, `requirements.json`, `README.md`, and `generated\` with the server's public CA certificate, trust patch and trust manifest). |
| `crosscrease-nhl17-runtime-<version>-linux-x64.tar.gz` | Only with `-LinuxRuntime` (native Linux runtime, in development on `linux-build`): the same contents for Linux, with `runtime/shadps4` and the start program `tools/crosscrease-nhl17` (Python 3). Listed in the feed as `runtime-linux-x64`, which Windows launchers ignore. See [documents/linux-runtime.md](documents/linux-runtime.md). |
| `crosscrease-nhl17-feed.json` | The list the launcher reads: release version, minimum launcher version, and each package's version, size and SHA-256. |
| `SHA256SUMS.txt` | Checksums of the runtime packages. Step 7 adds the launcher checksums. |

Packages are built from an allowlist. The script never includes game files, `game-UPDATE`, console firmware, `keys.json`, saves, caches, logs, or the developer's `runtime\user` folder. It refuses to package if any of the online files contains a PEM private key or if the trust manifest reports one.

## Branches

`main` is always releasable: released work, fixes for the public alpha, and finished features. Releases are built and tagged from `main`. Unfinished EASHL work lives on `eashl` and is merged into `main` once a piece is finished and tested in a match; `main` is merged into `eashl` after every release or fix (merge, never rebase or force-push a published branch).

## Steps

1. Do step 2 first, commit it and create the annotated tag locally (`git tag -a v<version> -m "CrossCrease NHL 17 <version>"`): the window title takes its version from it. Push the tag only after step 5. Then build the runtime: `powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_windows.ps1`, then copy the resulting `shadPS4.exe` into `runtime\` as usual.
2. Set the version in `tools\release\VERSION` and add an entry to `CHANGELOG.md` (semantic versioning; use `-rc.1` etc. for prereleases). Its heading, `## <version> — <summary>`, is what players see: the feed lists the summaries of the last releases, and the launcher (0.12.0+) shows those newer than the player's runtime when it asks them to update before playing. Write the summary for players ("Fix for a freeze in matches"), not for developers.
3. If the default player configuration changed, update `tools\release\defaults\user\config.json` / `users.json`. They must not contain personal addresses, online IDs or credentials.
4. Package:

   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File tools\package_release.ps1 -ServerAddress nhl17.crosscrease.com
   ```

   Public releases use `nhl17.crosscrease.com` as the default server. Each CrossCrease game server has its own host name, `<game id>.crosscrease.com`, so one game's server can move to another machine by changing one DNS record. Releases up to 0.4.0 use `crosscrease.com`, so that name must keep pointing at the NHL 17 server while those releases are in use.

   For the Linux package, first build the emulator from the same commit with `tools/linux/build_release.sh --no-package` (in a container; WSL works) and add `-LinuxRuntime <path>/shadps4`.
   For a local prerelease built before tagging, pass -SourceCommit (git rev-parse HEAD) to reference its published source commit. The runtime reads the prerelease display version from tools/release/VERSION at configure time.

   Options: `-ServerAddress <host>` sets the default server in `online\server_connection.json` (without it the package keeps the developer default `127.0.0.1`; the script warns when the default is loopback or private, or does not resolve), `-MinimumLauncher <version>` sets the oldest launcher that may install this release, and `-OnlineDirectory` / `-RuntimeDirectory` select other inputs.
5. Test it with the launcher before publishing: put the feed into `%LOCALAPPDATA%\CrossCrease\feeds.json` (see the launcher README), then download, play and update through the launcher.
   Release order when the launcher profile depends on a new runtime (launcher 0.6.0 requires runtime 0.2.0 through `minimum_versions`): publish the NHL 17 release first, then the launcher. The feed's `minimum_launcher` makes older launchers ask for a launcher update before they install it.
6. Tag the source as `v<version>`, create the GitHub release `v<version>` in `CrossCrease/nhl17`, and upload all three files unchanged. Mark prereleases as prereleases, because the launcher's feed URL (`releases/latest/download/crosscrease-nhl17-feed.json`) only follows full releases.
7. Attach the current launcher: in the `launcher` repository, run `.\publish_to_games.ps1`. It adds `crosscrease-launcher-<version>-windows-x64.zip` and `crosscrease-launcher-windows-x64.zip` to this release and their lines to its `SHA256SUMS.txt`. The README's download link (`releases/latest/download/crosscrease-launcher-windows-x64.zip`) needs that file on the latest release. Start the release notes with: "New here? Download `crosscrease-launcher-windows-x64.zip` below, unzip it and start `CrossCrease.exe`. It installs this runtime for you."

The release tag must contain the exact source of the published `shadPS4.exe`. shadPS4 is GPL-2.0-or-later, and the runtime package's `README.txt` points players to that tag.

## How the installed runtime runs

The launcher starts `tools\run_nhl17.ps1` from the installed package with `-DataDirectory %LOCALAPPDATA%\CrossCrease\games\nhl17`. shadPS4 keeps its `user` folder in its working directory, so the script starts the emulator from that data folder. Saves, settings and shader caches therefore survive runtime updates. On first start the script copies the default `config.json` / `users.json` and creates the empty player home folders. Without those folders, shadPS4 would ask a "Save Migration" question in a window nobody can see. Without `-DataDirectory`, the script behaves exactly as before for the developer workspace.

The launcher's **Play** runs `tools\crosscrease-nhl17.exe play` (launcher 0.9.1+; launchers up to 0.9.0 run `tools\run_nhl17_online.ps1`, which does the same) with the player's online ID and the server (`default` uses the address in `online\server_connection.json`). It uses the runtime package's own `online\` folder. With `-BaseOnly` (the game update turned off) it starts the base game (1.00) online the same way; the server trust patch covers both versions. Like `run_nhl17_server.ps1`, it changes the player's network configuration only for that session and restores it when the game closes. The program needs no PowerShell, so it also runs under Wine/Proton, and it writes `logs\online-<time>\launch.log` in the data folder. A launcher whose NHL 17 profile needs a newer runtime (`minimum_versions`) must be released after that runtime.
