# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 tankg-fx-base contributors
# Compile and run fsim2 offline simulator against a 1 MiB factory backup and tankg_fx_app.bin.
param(
    [string]$BackupPath = "C:\Users\Pichau\Documents\tankg_installer\backup_20261228_233353\flash_full_1MiB.bin",
    [string]$AppPath    = (Join-Path (Split-Path $PSScriptRoot -Parent) "installer\tankg_fx_app.bin"),
    [string]$ScratchDir = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$csc  = "C:\Windows\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
$fsim = Join-Path $PSScriptRoot "fsim2.cs"
$cs   = Join-Path $root "installer\tankg_flash.cs"

if (-not (Test-Path $csc))        { throw "csc.exe not found at $csc" }
if (-not (Test-Path $BackupPath)) { throw "Backup not found: $BackupPath" }
if (-not (Test-Path $AppPath))    { throw "App binary not found: $AppPath" }

if ([string]::IsNullOrEmpty($ScratchDir)) {
    $ScratchDir = Join-Path $env:TEMP "tankg_fx_fsim2"
}
New-Item -ItemType Directory -Force -Path $ScratchDir | Out-Null
$exe = Join-Path $ScratchDir "fsim2.exe"
$tmp = Join-Path $ScratchDir "sim_tmp"

& $csc /nologo /out:$exe $fsim $cs
if ($LASTEXITCODE -ne 0) { throw "Failed to compile fsim2" }

& $exe $BackupPath $AppPath "-" $tmp
exit $LASTEXITCODE
