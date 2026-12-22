# Builds the downloadable CrossCrease NHL 17 packages and the feed the CrossCrease launcher reads.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\package_release.ps1
#
# Output (artifacts\release\<version>\), uploaded unchanged as the assets of GitHub release v<version>:
#   crosscrease-nhl17-runtime-<version>-windows-x64.zip  emulator runtime, default config, launch scripts and,
#                                                        in online\, the public files for connecting to a CrossCrease server
#   crosscrease-nhl17-feed.json                          package list with versions, sizes and SHA-256
#   crosscrease-nhl17-runtime-<version>-linux-x64.tar.gz with -LinuxRuntime <shadps4 built by tools/linux/build_release.sh>:
#                                                        the same runtime for Linux, built by tools/linux/package_linux.py
#                                                        (needs Python 3), listed in the feed as runtime-linux-x64
#   SHA256SUMS.txt
#
# Packages are built from an allowlist. Game files, firmware, keys, saves, caches and the developer's
# runtime\user folder are never included.
param(
    [string]$RuntimeDirectory = (Join-Path $PSScriptRoot '..\runtime'),
    [string]$OnlineDirectory = (Join-Path $PSScriptRoot '..\..\blaze\Blaze15.1.1.3.0-nhl.01\Games\NHL17\PS4\v1.08\Player'),
    [string]$OutputDirectory = '',
    [string]$ServerAddress = '',
    [string]$Repository = 'CrossCrease/nhl17',
    [string]$MinimumLauncher = '0.7.0',
    [string]$SourceCommit = '',
    [string]$LinuxRuntime = ''
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$version = (Get-Content -LiteralPath (Join-Path $PSScriptRoot 'release\VERSION') -Raw).Trim()
if ($version -notmatch '^\d+\.\d+\.\d+(-[0-9A-Za-z.-]+)?$') { throw "VERSION is not a semantic version: $version" }
if (-not $OutputDirectory) { $OutputDirectory = Join-Path $root "artifacts\release\$version" }
$out = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Recurse -Force }
$staging = Join-Path $out '.staging'
New-Item -ItemType Directory -Path $staging -Force | Out-Null

function Copy-Listed([string]$From, [string[]]$Files, [string]$To) {
    foreach ($file in $Files) {
        $source = Join-Path $From $file
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) { throw "Missing release file: $source" }
        $target = Join-Path $To $file
        New-Item -ItemType Directory -Path (Split-Path $target) -Force | Out-Null
        Copy-Item -LiteralPath $source -Destination $target
    }
}

function New-Package([string]$Folder, [string]$FileName) {
    $zip = Join-Path $out $FileName
    $base = (Resolve-Path -LiteralPath $Folder).Path.TrimEnd('\') + '\'
    $archive = [IO.Compression.ZipFile]::Open($zip, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($file in Get-ChildItem -LiteralPath $Folder -Recurse -File | Sort-Object FullName) {
            $name = $file.FullName.Substring($base.Length).Replace('\', '/')
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $file.FullName, $name, [IO.Compression.CompressionLevel]::Optimal)
        }
    } finally { $archive.Dispose() }
    $item = Get-Item -LiteralPath $zip
    [pscustomobject]@{ File = $FileName; Size = $item.Length; Sha256 = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant() }
}

$sourceUrl = "https://github.com/$Repository/tree/v$version"
$notesUrl = "https://github.com/$Repository/releases/tag/v$version"
if ($SourceCommit) {
    if (!$version.Contains('-') -or $SourceCommit -notmatch '^[0-9a-f]{40}$') {
        throw 'A source commit is only supported for prereleases and must be a full Git SHA.'
    }
    $sourceUrl = "https://github.com/$Repository/tree/$SourceCommit"
    $notesUrl = "https://github.com/$Repository/blob/$SourceCommit/CHANGELOG.md"
}
$notice = @"
CrossCrease NHL 17 runtime $version

This package is part of CrossCrease and is installed by the CrossCrease launcher.
It contains a build of shadPS4 (https://github.com/shadps4-emu/shadPS4) with CrossCrease
changes for NHL 17. It is not an official shadPS4 release.

shadPS4 is licensed under the GNU General Public License v2.0 or later; see LICENSE and LICENSES.
The complete corresponding source code for this build is available at:
$sourceUrl

The online\ folder holds the public client files for connecting to a CrossCrease server (server
address, the server's public CA certificate and the in-memory trust patch). They come from the
CrossCrease Blaze server project and contain no private keys.

The patches\ folder holds the CrossCrease compatibility patch for NHL 17 update 1.08 and the
optional render resolution patches (720p, 1080p, 1440p), applied in memory when the game starts. They
change a few bytes of game code; the game files are not modified.

No game files, console firmware, keys or saves are included. You need your own copy of NHL 17.
"@

# Runtime package
$runtimeStage = Join-Path $staging 'runtime'
$runtimeFiles = 'shadPS4.exe', 'msvcp140.dll', 'msvcp140_atomic_wait.dll', 'vcruntime140.dll', 'vcruntime140_1.dll'
Copy-Listed (Resolve-Path -LiteralPath $RuntimeDirectory).Path $runtimeFiles (Join-Path $runtimeStage 'runtime')
Copy-Listed (Join-Path $PSScriptRoot 'release\defaults\user') 'config.json', 'users.json' (Join-Path $runtimeStage 'runtime\defaults\user')
Copy-Listed $PSScriptRoot 'run_nhl17.ps1', 'run_nhl17_online.ps1', 'rename_online_id.ps1' (Join-Path $runtimeStage 'tools')
# The launcher (0.9.1+) runs crosscrease-nhl17.exe, which needs no PowerShell (Wine/Proton); older
# launchers still run the scripts above.
& (Join-Path $PSScriptRoot 'build_start_program.ps1') -Out (Join-Path $runtimeStage 'tools\crosscrease-nhl17.exe') | Out-Null
Copy-Listed (Join-Path $root 'patches') 'nhl17-compat.xml', 'nhl17-resolution-720p.xml', 'nhl17-resolution-1080p.xml', 'nhl17-resolution-1440p.xml' (Join-Path $runtimeStage 'patches')
Copy-Listed $root 'LICENSE' $runtimeStage
Copy-Item -LiteralPath (Join-Path $root 'LICENSES') -Destination (Join-Path $runtimeStage 'LICENSES') -Recurse
Set-Content -LiteralPath (Join-Path $runtimeStage 'README.txt') -Value $notice -Encoding ASCII

# Online connection files (public files only; requirements.json lists what must never ship)
$onlineStage = Join-Path $runtimeStage 'online'
$onlinePath = (Resolve-Path -LiteralPath $OnlineDirectory).Path
Copy-Listed $onlinePath 'server_connection.json', 'requirements.json', 'README.md', 'generated\nhl17-crosscrease-ca.xml', 'generated\crosscrease-ca-cert.pem', 'generated\trust-manifest.json' $onlineStage
$manifest = Get-Content -LiteralPath (Join-Path $onlineStage 'generated\trust-manifest.json') -Raw | ConvertFrom-Json
if ($manifest.contains_private_key) { throw 'The trust manifest says it contains a private key; refusing to package it.' }
if (@(Get-ChildItem -LiteralPath $onlineStage -Recurse -File | Select-String -Pattern '-----BEGIN ([A-Z]+ )?PRIVATE KEY-----' -CaseSensitive).Count -gt 0) { throw 'A private key was found in the online connection files.' }
$connectionFile = Join-Path $onlineStage 'server_connection.json'
if ($ServerAddress) {
    if ($ServerAddress -notmatch '^[a-zA-Z0-9.:-]+$') { throw "Invalid server address: $ServerAddress" }
    $connection = Get-Content -LiteralPath $connectionFile -Raw | ConvertFrom-Json
    $connection.server_address = $ServerAddress
    $connection | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $connectionFile -Encoding ASCII
}
$defaultServer = [string](Get-Content -LiteralPath $connectionFile -Raw | ConvertFrom-Json).server_address
if ($defaultServer -match '^(localhost|127\.|10\.|192\.168\.|172\.(1[6-9]|2[0-9]|3[01])\.)') {
    Write-Warning "The default server is $defaultServer, which only works on the packaging machine or its LAN. Pass -ServerAddress <public host name> for a public release."
}
try { [void][Net.Dns]::GetHostAddresses(($defaultServer -split ':')[0]) }
catch { Write-Warning "The default server $defaultServer does not resolve. Players could not connect; add its DNS record before publishing this package." }
$runtimePackage = New-Package $runtimeStage "crosscrease-nhl17-runtime-$version-windows-x64.zip"

# Linux runtime package: the same online files (already checked above), built by package_linux.py so the
# Linux allowlist lives in one place. Its id differs from 'runtime', so Windows launchers ignore it.
$linuxPackage = $null
if ($LinuxRuntime) {
    $linuxArguments = @((Join-Path $PSScriptRoot 'linux\package_linux.py'), '--runtime', (Resolve-Path -LiteralPath $LinuxRuntime).Path,
        '--online-directory', $onlineStage, '--repository', $Repository, '--output-directory', $out)
    if (Get-Command py -ErrorAction SilentlyContinue) { $python = 'py'; $linuxArguments = @('-3') + $linuxArguments }
    elseif (Get-Command python -ErrorAction SilentlyContinue) { $python = 'python' }
    else { throw 'Python 3 is needed to build the Linux package (py or python on PATH).' }
    $linuxResult = & $python @linuxArguments
    if ($LASTEXITCODE -ne 0) { throw "package_linux.py failed ($LASTEXITCODE)" }
    $linux = ($linuxResult | Select-Object -Last 1) | ConvertFrom-Json
    Remove-Item -LiteralPath (Join-Path $out ($linux.file + '.sha256'))
    $linuxPackage = [pscustomobject]@{ File = $linux.file; Size = [long]$linux.size; Sha256 = $linux.sha256 }
}

Remove-Item -LiteralPath $staging -Recurse -Force

# What each release changed, newest first: the "## <version> - <summary>" (dash or em dash) headings of CHANGELOG.md up to
# this release. Launcher 0.12.0+ shows the ones newer than the player's runtime when it offers the update.
$changes = @()
foreach ($line in Get-Content -LiteralPath (Join-Path $root 'CHANGELOG.md') -Encoding UTF8) {
    if ($line -match '^## (\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?) [-\u2013\u2014]+ (.+)$') {
        if ($changes.Count -eq 0 -and $Matches[1] -ne $version) { continue }
        $changes += [ordered]@{ version = $Matches[1]; summary = $Matches[2].Trim() }
        if ($changes.Count -ge 12) { break }
    }
}
if ($changes.Count -eq 0 -or $changes[0].version -ne $version) { throw "CHANGELOG.md has no '## $version - <summary>' heading." }

$feed = [ordered]@{
    schema_version = 1
    game = 'nhl17'
    release = $version
    prerelease = $version.Contains('-')
    published = (Get-Date).ToUniversalTime().ToString('yyyy-MM-dd')
    notes_url = $notesUrl
    source_url = $sourceUrl
    minimum_launcher = $MinimumLauncher
    changes = $changes
    packages = @(
        [ordered]@{
            id = 'runtime'; name = 'NHL 17 runtime'; version = $version
            description = 'shadPS4-based emulator runtime with CrossCrease NHL 17 compatibility work and the online connection files.'
            url = $runtimePackage.File; size = $runtimePackage.Size; sha256 = $runtimePackage.Sha256
        }
    )
}
if ($linuxPackage) {
    $feed.packages += [ordered]@{
        id = 'runtime-linux-x64'; name = 'NHL 17 runtime (Linux)'; version = $version
        description = 'Native Linux (x86-64) build of the NHL 17 runtime with the online connection files; start it with tools/crosscrease-nhl17.'
        url = $linuxPackage.File; size = $linuxPackage.Size; sha256 = $linuxPackage.Sha256
    }
}
$feedFile = Join-Path $out 'crosscrease-nhl17-feed.json'
$feed | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath $feedFile -Encoding ASCII
@($runtimePackage, $linuxPackage) | Where-Object { $_ } | ForEach-Object { "$($_.Sha256)  $($_.File)" } |
    Set-Content -LiteralPath (Join-Path $out 'SHA256SUMS.txt') -Encoding ASCII
Get-ChildItem -LiteralPath $out | Select-Object Name, Length
