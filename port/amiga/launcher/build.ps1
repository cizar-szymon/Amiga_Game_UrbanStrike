# Build okna startowego Urban Strike (GadTools) przez bebbo gcc w Dockerze.
# Bez -lamiga: amiga.lib zasłania sprintf z libnix (notatka z innego portu).
$ErrorActionPreference = "Continue"
$ROOT = (Resolve-Path "$PSScriptRoot\..\..\..").Path
Set-Location $ROOT
$IMG = "amigadev/crosstools:m68k-amigaos-gcc10"
$BUILD = "port/amiga/launcher/build"
New-Item -ItemType Directory -Force -Path $BUILD | Out-Null
$CF = "-O2 -std=gnu99 -Wall -Wno-unused-parameter -Wno-pointer-sign -noixemul -D__AMIGA__ -mcpu=68020 -mtune=68060"
$cmd = "set -e; export PATH=/opt/m68k-amigaos/bin:" + '$PATH' + "; "
$cmd += "m68k-amigaos-gcc $CF -o $BUILD/UrbanStrike port/amiga/launcher/launcher.c"
& docker run --rm -v "${PWD}:/w" -w /w $IMG bash -c $cmd 2>&1
if ($LASTEXITCODE -ne 0) { Write-Host "BLAD builda" -ForegroundColor Red; exit 1 }
Write-Host "=== gotowe ===" -ForegroundColor Green
Get-Item "$BUILD/UrbanStrike" | Format-List Name, Length
