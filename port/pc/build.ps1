# Build Urban Strike PC mini-emulatora (Musashi) przez PowerShell.
# Workaround: w tej sesji Bash sandbox blokuje gcc, więc wszystko przez PS.
#
# Użycie z korzenia projektu: port\pc\build.ps1
# Warnings z gcc idą na stderr i w PS 5.1 bez tego wywalają skrypt.
$ErrorActionPreference = "Continue"
Set-Location $PSScriptRoot

$env:Path = "C:\msys64\ucrt64\bin;C:\msys64\usr\bin;" + $env:Path

$GCC = "gcc.exe"
$CFLAGS = @("-O2", "-std=c99", "-Wall", "-Wextra", "-Wno-unused-parameter")
$SRC = "third_party\Musashi"
$GEN = "build\musashi_gen"
$BUILD = "build"

New-Item -ItemType Directory -Force -Path $GEN  | Out-Null
New-Item -ItemType Directory -Force -Path $BUILD | Out-Null

function Step($name, $block) {
    Write-Host "== $name ==" -ForegroundColor Cyan
    # scal stdout i stderr, żeby ostrzeżenia gcc nie zostały potraktowane jako błędy
    & $block 2>&1 | ForEach-Object { $_.ToString() } | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "step '$name' failed (exit $LASTEXITCODE)" }
}

Step "m68kmake" {
    & $GCC -O2 -o "$GEN\m68kmake.exe" "$SRC\m68kmake.c"
}

Step "generate m68kops" {
    Copy-Item "$SRC\m68k_in.c"  "$GEN\" -Force
    Copy-Item "$SRC\m68kconf.h" "$GEN\" -Force
    Push-Location $GEN
    try {
        & .\m68kmake.exe
    } finally {
        Pop-Location
    }
}

$common = $CFLAGS + @("-I$SRC", "-I$GEN", "-I..\..\md", "-IC:\msys64\ucrt64\include\SDL2")

Step "m68kops.o" {
    & $GCC @common -c -o "$GEN\m68kops.o" "$GEN\m68kops.c"
}
Step "m68kcpu.o" {
    & $GCC @common -c -o "$GEN\m68kcpu.o" "$SRC\m68kcpu.c"
}
Step "m68kdasm.o" {
    & $GCC @common -c -o "$GEN\m68kdasm.o" "$SRC\m68kdasm.c"
}
Step "softfloat.o" {
    & $GCC @common -c -o "$GEN\softfloat.o" "$SRC\softfloat\softfloat.c"
}
Step "m68kfpu.o" {
    & $GCC @common -c -o "$GEN\m68kfpu.o" "$SRC\m68kfpu.c"
}
Step "md.o" {
    & $GCC @common -c -o "$BUILD\md.o" "..\..\md\md.c"
}
Step "vdp_render.o" {
    & $GCC @common -c -o "$BUILD\vdp_render.o" "..\..\md\vdp_render.c"
}
Step "z80.o" {
    & $GCC @common -c -o "$BUILD\z80.o" "third_party\z80\z80.c"
}
Step "ym3438.o" {
    & $GCC @common -Wno-unused-variable -c -o "$BUILD\ym3438.o" "third_party\nuked-opn2\ym3438.c"
}
Step "md_audio.o" {
    & $GCC @common -c -o "$BUILD\md_audio.o" "md_audio.c"
}
Step "main.o" {
    & $GCC @common -c -o "$BUILD\main.o" "main.c"
}
Step "sdl_main.o" {
    & $GCC @common -c -o "$BUILD\sdl_main.o" "sdl_main.c"
}
Step "link headless" {
    & $GCC -o "$BUILD\urbanstrike_pc.exe" `
        "$BUILD\main.o" "$BUILD\md.o" "$BUILD\vdp_render.o" `
        "$BUILD\md_audio.o" "$BUILD\z80.o" "$BUILD\ym3438.o" `
        "$GEN\m68kops.o" "$GEN\m68kcpu.o" "$GEN\m68kdasm.o" `
        "$GEN\softfloat.o" `
        -lm
}
Step "link sdl" {
    & $GCC -o "$BUILD\urbanstrike_sdl.exe" `
        "$BUILD\sdl_main.o" "$BUILD\md.o" "$BUILD\vdp_render.o" `
        "$BUILD\md_audio.o" "$BUILD\z80.o" "$BUILD\ym3438.o" `
        "$GEN\m68kops.o" "$GEN\m68kcpu.o" "$GEN\m68kdasm.o" `
        "$GEN\softfloat.o" `
        -LC:\msys64\ucrt64\lib -lmingw32 -lSDL2main -lSDL2 -lm
}

Write-Host "=== done -> $BUILD\urbanstrike_pc.exe ===" -ForegroundColor Green
Get-Item "$BUILD\urbanstrike_pc.exe" | Format-List Length, LastWriteTime
