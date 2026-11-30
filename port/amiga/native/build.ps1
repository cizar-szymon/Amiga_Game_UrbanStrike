# Build Urban Strike natywny (bez Musashi) przez bebbo gcc w Dockerze.
$ErrorActionPreference = "Continue"
$ROOT = (Resolve-Path "$PSScriptRoot\..\..\..").Path
Set-Location $ROOT

$IMG = "amigadev/crosstools:m68k-amigaos-gcc10"
$BUILD = "port/amiga/native/build"
New-Item -ItemType Directory -Force -Path $BUILD | Out-Null

$CF = "-O2 -std=c99 -Wall -Wno-unused-parameter -noixemul -D__AMIGA__ -D_AMIGA -mcpu=68020 -mtune=68060 -m68020-60 -I/w/port/amiga/native/includes"

Write-Host "=== compile native (Docker $IMG) ===" -ForegroundColor Cyan

$cmd = "set -e; export PATH=/opt/m68k-amigaos/bin:" + '$PATH' + "; "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/main_native.o port/amiga/native/main_native.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/mmu_setup.o port/amiga/native/mmu_setup.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/bus_err.o port/amiga/native/bus_err.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/bus_err_asm.o port/amiga/native/bus_err_asm.s && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/priv_trap.o port/amiga/native/priv_trap.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/bus_fast.o port/amiga/native/bus_fast.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/snd_paula.o port/amiga/native/snd_paula.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/report.o port/amiga/native/report.c && "
$cmd += "m68k-amigaos-gcc $CF -DMD_NATIVE -c -o $BUILD/md.o md/md.c && "
$cmd += "m68k-amigaos-gcc $CF -DMD_NATIVE -c -o $BUILD/vdp_render.o md/vdp_render.c && "
$cmd += "m68k-amigaos-gcc -noixemul -o $BUILD/UrbanStrikeNative $BUILD/main_native.o $BUILD/mmu_setup.o $BUILD/bus_err.o $BUILD/bus_err_asm.o $BUILD/priv_trap.o $BUILD/bus_fast.o $BUILD/snd_paula.o $BUILD/report.o $BUILD/md.o $BUILD/vdp_render.o -lamiga"

& docker run --rm -v "${PWD}:/w" -w /w $IMG bash -c $cmd 2>&1
$rc = $LASTEXITCODE
if ($rc -ne 0) {
    Write-Host "BLAD builda (exit $rc)" -ForegroundColor Red
    exit 1
}

Write-Host "=== gotowe ===" -ForegroundColor Green
Get-Item "$BUILD/UrbanStrikeNative" | Format-List Name, Length, LastWriteTime
