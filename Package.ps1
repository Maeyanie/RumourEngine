# Build the release zips, Output\RumourEngine-<version>.zip and the "Old Lore" download beside it
# (Output\RumourEngine-OldLore-<version>.zip, from Extras\OldLore), straight from the build: the files
# Deploy.ps1 ships, copied into an empty staging folder (Output\package\RumourEngine) and zipped
# from there, so nothing in the MO2 mod folder can slip in or go out stale.
#
#   .\Package.ps1           # package what is built
#   .\Package.ps1 -Build    # build the scripts and the DLL first
#
# The version is the layer manifest's. Entries use forward slashes, as mod managers expect.
# Windows PowerShell 5 would write them with backslashes, so this needs PowerShell 7.

#Requires -Version 7

param(
    [switch]$Build
)

$ErrorActionPreference = "Stop"
$Root = $PSScriptRoot

$manifest = Get-Content "$Root\SKSE\Plugins\SkyrimNet\external\maeyanie.rumourengine\manifest.json" -Raw | ConvertFrom-Json
$version = $manifest.version

$stage = "$Root\Output\package\RumourEngine"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

$deployArgs = @{ Target = $stage; LoreTarget = "" }
if ($Build) { $deployArgs.Build = $true }
& "$Root\Deploy.ps1" @deployArgs
if ($LASTEXITCODE) { exit 1 }  # unset, in a fresh shell, is no failure

$out = "$Root\Output\RumourEngine-$version.zip"
if (Test-Path $out) { Remove-Item $out -Force }
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory($stage, $out, [System.IO.Compression.CompressionLevel]::Optimal, $false)
Write-Host "Packaged $out ($([math]::Round((Get-Item $out).Length / 1KB)) KB)" -ForegroundColor Green

# "Old Lore", its own download: old news from the game's books, for RumourEngine to tell.
$loreOut = "$Root\Output\RumourEngine-OldLore-$version.zip"
if (Test-Path $loreOut) { Remove-Item $loreOut -Force }
[System.IO.Compression.ZipFile]::CreateFromDirectory("$Root\Extras\OldLore", $loreOut, [System.IO.Compression.CompressionLevel]::Optimal, $false)
Write-Host "Packaged $loreOut ($([math]::Round((Get-Item $loreOut).Length / 1KB)) KB)" -ForegroundColor Green
