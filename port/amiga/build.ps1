# Build Urban Strike dla Amigi przez bebbo gcc w Dockerze (Windows PowerShell).
$ErrorActionPreference = "Continue"
$ROOT = (Resolve-Path "$PSScriptRoot\..\..").Path
Set-Location $ROOT

$IMG = "amigadev/crosstools:m68k-amigaos-gcc10"
$MUSASHI = "port/pc/third_party/Musashi"
$GEN = "port/amiga/build/gen"
$BUILD = "port/amiga/build"

New-Item -ItemType Directory -Force -Path $GEN  | Out-Null
New-Item -ItemType Directory -Force -Path $BUILD | Out-Null

# Użyj wygenerowanych m68kops z builda PC – nie trzeba regenerować
Copy-Item -Force "port/pc/build/musashi_gen/m68kops.c" "$GEN/"
Copy-Item -Force "port/pc/build/musashi_gen/m68kops.h" "$GEN/"

$CF = "-O2 -std=c99 -Wall -Wno-unused-parameter -Wno-sign-compare -noixemul -I$MUSASHI -I$GEN -Imd -D__AMIGA__ -D_AMIGA -mcpu=68020 -mtune=68060 -m68020-60"

Write-Host "=== compile w Docker ($IMG) ===" -ForegroundColor Cyan

# Komendy jako jedna linia shell (sklejone przez &&)
$cmd = "set -e; export PATH=/opt/m68k-amigaos/bin:" + '$PATH' + "; "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/m68kops.o $GEN/m68kops.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/m68kcpu.o $MUSASHI/m68kcpu.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/m68kdasm.o $MUSASHI/m68kdasm.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/softfloat.o $MUSASHI/softfloat/softfloat.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/md.o md/md.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/vdp_render.o md/vdp_render.c && "
$cmd += "m68k-amigaos-gcc $CF -c -o $BUILD/main.o port/amiga/main_amiga.c && "
$cmd += "m68k-amigaos-gcc -noixemul -o $BUILD/UrbanStrike $BUILD/main.o $BUILD/md.o $BUILD/vdp_render.o $BUILD/m68kops.o $BUILD/m68kcpu.o $BUILD/m68kdasm.o $BUILD/softfloat.o -lamiga -lm"

& docker run --rm -v "${PWD}:/w" -w /w $IMG bash -c $cmd 2>&1
$rc = $LASTEXITCODE
if ($rc -ne 0) {
    Write-Host "BLAD builda (exit $rc)" -ForegroundColor Red
    exit 1
}

Write-Host "=== gotowe ===" -ForegroundColor Green
Get-Item "$BUILD/UrbanStrike" | Format-List Name, Length, LastWriteTime
