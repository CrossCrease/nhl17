# Builds tools\start\CrossCreaseNhl17.cs into crosscrease-nhl17.exe, the program the CrossCrease launcher
# runs for Play and for renaming an online ID. The starter uses .NET Framework 4.
# The separate local CPU measurement helper uses LLVM clang and the Windows SDK.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_start_program.ps1 [-Out <file>]
param(
    [string]$Out = (Join-Path $PSScriptRoot '..\artifacts\start\crosscrease-nhl17.exe')
)
$ErrorActionPreference = 'Stop'
$compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path -LiteralPath $compiler)) { throw "csc.exe not found at $compiler" }
$source = Join-Path $PSScriptRoot 'start\CrossCreaseNhl17.cs'
$output = [IO.Path]::GetFullPath($Out)
New-Item -ItemType Directory -Path (Split-Path -Parent $output) -Force | Out-Null
& $compiler /nologo /target:winexe /optimize+ "/out:$output" `
    /r:System.dll /r:System.Core.dll /r:System.Xml.dll /r:System.Web.Extensions.dll /r:System.Windows.Forms.dll `
    $source (Join-Path $PSScriptRoot 'start\OnlineSettings.cs') (Join-Path $PSScriptRoot 'diagnostics\CpuStudy.cs') (Join-Path $PSScriptRoot 'diagnostics\FaceoffReport.cs')
if ($LASTEXITCODE -ne 0) { throw "csc failed ($LASTEXITCODE)" }
Get-Item -LiteralPath $output | Select-Object FullName, Length, LastWriteTime

$clang = Join-Path $env:ProgramFiles 'LLVM\bin\clang.exe'
$helper = Join-Path (Split-Path $output) 'crosscrease-cpu.exe'
& $clang -O2 -mavx -fms-runtime-lib=static -o $helper (Join-Path $PSScriptRoot 'diagnostics\measure.c')
if ($LASTEXITCODE -ne 0) { throw "CPU helper build failed ($LASTEXITCODE)" }
Copy-Item (Join-Path $PSScriptRoot 'release\VERSION') (Split-Path $output) -Force
