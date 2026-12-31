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

# Strict check 3: .ramtext + .bss must stay within 0x4000 bytes (0x01C40000..0x01C43FFF, before FX_MEM_AUX)
$textLine = $secDump | Where-Object { $_ -match '^\s*\d+\s+\.text\s+' } | Select-Object -First 1
$textSize = 0
if ($textLine) {
    $textHex = ($textLine.Trim() -split '\s+')[2]
    $textSize = [Convert]::ToInt32($textHex, 16)
}
$ramtextLine = $secDump | Where-Object { $_ -match '^\s*\d+\s+\.ramtext\s+' } | Select-Object -First 1
$ramtextSize = 0
if ($ramtextLine) {
    $ramtextHex = ($ramtextLine.Trim() -split '\s+')[2]
    $ramtextSize = [Convert]::ToInt32($ramtextHex, 16)
}
$bssLine = $secDump | Where-Object { $_ -match '^\s*\d+\s+\.bss\s+' } | Select-Object -First 1
$bssSize = 0
if ($bssLine) {
    $bssHex = ($bssLine.Trim() -split '\s+')[2]
    $bssSize = [Convert]::ToInt32($bssHex, 16)
}
if (($ramtextSize + $bssSize) -gt 0x4000) {
    Write-Host $secDump
    throw ("Build failed: .ramtext + .bss too large (0x{0:X} + 0x{1:X} > 0x4000, collides with FX_MEM_AUX)" -f $ramtextSize, $bssSize)
}

# Extract .text + .ramtext binary (contiguous by LMA)
$bin = Join-Path $buildDir "tankg_fx_app.bin"
$textBin = Join-Path $buildDir "_text.bin"
$ramBin  = Join-Path $buildDir "_ramtext.bin"
& $objcopy -O binary -j .text $elf $textBin
if ($LASTEXITCODE -ne 0) { throw "objcopy (.text) failed" }
$textBytes = [System.IO.File]::ReadAllBytes($textBin)
Remove-Item -Path $textBin -Force -ErrorAction SilentlyContinue
if ($ramtextSize -gt 0) {
    & $objcopy -O binary -j .ramtext $elf $ramBin
    if ($LASTEXITCODE -ne 0) { throw "objcopy (.ramtext) failed" }
    $ramBytes = [System.IO.File]::ReadAllBytes($ramBin)
    Remove-Item -Path $ramBin -Force -ErrorAction SilentlyContinue
    $pad = (4 - ($textBytes.Length % 4)) % 4
    $bytes = New-Object byte[] ($textBytes.Length + $pad + $ramBytes.Length)
    [Array]::Copy($textBytes, 0, $bytes, 0, $textBytes.Length)
    [Array]::Copy($ramBytes, 0, $bytes, $textBytes.Length + $pad, $ramBytes.Length)
} else {
    $bytes = $textBytes
}
[System.IO.File]::WriteAllBytes($bin, $bytes)

# Validate entry header (goto +4; rts -> 04 81 80 00) and size limit
$expectedSize = $textSize + $ramtextSize
if ($bytes.Length -lt $expectedSize -or ($bytes.Length - $expectedSize) -gt 16) {
    throw ("Unexpected binary size: {0} bytes (expected ~{1} = .text 0x{2:X} + .ramtext 0x{3:X})" -f $bytes.Length, $expectedSize, $textSize, $ramtextSize)
}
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
Write-Host ("Built {0}: {1} bytes (0x{1:X}), .data=00000000, .ramtext=0x{2:X}, .bss=0x{3:X}, undef=0" -f $bin, $bytes.Length, $ramtextSize, $bssSize)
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
