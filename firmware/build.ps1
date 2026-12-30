# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 tankg-fx-base contributors
# Build TANK-G FX BASE natively on Windows using JieLi's pi32v2 toolchain.
param(
    [string]$ToolchainBin = "C:\JL\pi32\bin",
    [string]$IncludeDir   = "C:\JL\pi32\pi32v2-include",
    [switch]$NoSyncInstaller
)

$ErrorActionPreference = "Stop"
$fwDir    = $PSScriptRoot
$buildDir = Join-Path $fwDir "build"
$instDir  = Join-Path (Split-Path $fwDir -Parent) "installer"
$clang    = Join-Path $ToolchainBin "clang.exe"
$ld       = Join-Path $ToolchainBin "pi32v2-ld.exe"
$nm       = Join-Path $ToolchainBin "pi32v2-nm.exe"
$objdump  = Join-Path $ToolchainBin "llvm-objdump.exe"
$objcopy  = Join-Path $ToolchainBin "llvm-objcopy.exe"

foreach ($tool in @($clang, $ld, $nm, $objdump, $objcopy)) {
    if (-not (Test-Path $tool)) { throw "Toolchain tool not found: $tool" }
}

New-Item -ItemType Directory -Force -Path $buildDir | Out-Null

$cFlags = @("-target", "pi32v2", "-O2", "-ffreestanding", "-fno-builtin", "-nostdlib", "-Wall", "-Wextra")
$objs = @()

# Assemble crt0.S
$crt0Obj = Join-Path $buildDir "crt0.o"
& $clang @cFlags -c (Join-Path $fwDir "crt0.S") -o $crt0Obj
if ($LASTEXITCODE -ne 0) { throw "Failed to assemble crt0.S" }
$objs += $crt0Obj

# Compile core C files + optional firmware\slots\*.c
$cFiles = @(
    (Join-Path $fwDir "main.c"),
    (Join-Path $fwDir "fx_slots.c")
)
$slotsDir = Join-Path $fwDir "slots"
if (Test-Path $slotsDir) {
    $extra = Get-ChildItem -Path $slotsDir -Filter "*.c" -File | Sort-Object Name
    foreach ($f in $extra) { $cFiles += $f.FullName }
}

foreach ($src in $cFiles) {
    $name = [System.IO.Path]::GetFileNameWithoutExtension($src)
    $obj  = Join-Path $buildDir ($name + ".o")
    & $clang @cFlags -isystem $IncludeDir -c $src -o $obj
    if ($LASTEXITCODE -ne 0) { throw "Failed to compile $src" }
    $objs += $obj
}

# Link
$elf = Join-Path $buildDir "fw.elf"
& $ld -T (Join-Path $fwDir "app.ld") @objs -o $elf
if ($LASTEXITCODE -ne 0) { throw "Link failed" }

# Strict check 1: no undefined symbols allowed (-nostdlib)
$undef = (& $nm -u $elf) | Where-Object { $_ -and $_.Trim().Length -gt 0 }
if ($undef) {
    Write-Host "Undefined symbols detected:"
    $undef | ForEach-Object { Write-Host ("  " + $_) }
    throw "Build failed: undefined symbols present"
}

# Strict check 2: .data section must stay empty (bootloader maps only .text)
$secDump = & $objdump -h $elf
$dataLine = $secDump | Where-Object { $_ -match '^\s*\d+\s+\.data\s+' } | Select-Object -First 1
if (-not $dataLine) {
    Write-Host $secDump
    throw "Could not find .data section in $elf"
}
$dataSize = ($dataLine.Trim() -split '\s+')[2]
if ($dataSize -ne "00000000") {
    Write-Host $secDump
    throw "Build failed: .data section is not empty (size 0x$dataSize)"
}

# Strict check 3: .bss must stay within 0x4000 bytes (0x01C40000..0x01C43FFF, before FX_MEM_AUX)
$bssLine = $secDump | Where-Object { $_ -match '^\s*\d+\s+\.bss\s+' } | Select-Object -First 1
$bssSize = 0
if ($bssLine) {
    $bssHex = ($bssLine.Trim() -split '\s+')[2]
    $bssSize = [Convert]::ToInt32($bssHex, 16)
    if ($bssSize -gt 0x4000) {
        Write-Host $secDump
        throw ("Build failed: .bss section too large (0x{0:X} > 0x4000, collides with FX_MEM_AUX)" -f $bssSize)
    }
}

# Extract .text binary
$bin = Join-Path $buildDir "tankg_fx_app.bin"
& $objcopy -O binary -j .text $elf $bin
if ($LASTEXITCODE -ne 0) { throw "objcopy failed" }

# Validate entry header (goto +4; rts -> 04 81 80 00) and size limit
$bytes = [System.IO.File]::ReadAllBytes($bin)
if ($bytes.Length -lt 4 -or $bytes[0] -ne 0x04 -or $bytes[1] -ne 0x81 -or $bytes[2] -ne 0x80 -or $bytes[3] -ne 0x00) {
    throw ("Invalid entry header: {0:X2} {1:X2} {2:X2} {3:X2} (expected 04 81 80 00)" -f $bytes[0], $bytes[1], $bytes[2], $bytes[3])
}
if ($bytes.Length -gt 0x768D8) {
    throw ("Binary too large for TANK-Gv2_098 slot: {0} bytes (max 0x768D8 = 485592 bytes)" -f $bytes.Length)
}
if ($bytes.Length -gt 0x75400) {
    Write-Warning ("Binary exceeds TANK-Gv2_097 slot size (0x75400): {0} bytes" -f $bytes.Length)
}

$sha = (Get-FileHash -Path $bin -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Host ("Built {0}: {1} bytes (0x{1:X}), .data=00000000, .bss=0x{2:X}, undef=0" -f $bin, $bytes.Length, $bssSize)
Write-Host ("SHA-256: {0}" -f $sha)

if (-not $NoSyncInstaller) {
    $dstBin = Join-Path $instDir "tankg_fx_app.bin"
    Copy-Item -Path $bin -Destination $dstBin -Force
    $csPath = Join-Path $instDir "tankg_flash.cs"
    $csText = [System.IO.File]::ReadAllText($csPath)
    $updated = [System.Text.RegularExpressions.Regex]::Replace(
        $csText,
        'public static readonly string OURS_SHA = "[0-9a-fA-F]{64}";',
        ('public static readonly string OURS_SHA = "' + $sha + '";')
    )
    if ($updated -eq $csText -and -not $csText.Contains($sha)) {
        throw "Failed to update OURS_SHA in $csPath"
    }
    [System.IO.File]::WriteAllText($csPath, $updated)
    Write-Host ("Synced installer: {0} + OURS_SHA in tankg_flash.cs" -f $dstBin)
}
