#!/bin/bash
# Build Urban Strike dla Amigi przez bebbo gcc w Dockerze.
# Uruchamiane z katalogu projektu (UrbanStrike/).
# Produkt: port/amiga/build/UrbanStrike (hunk Amiga)
set -e

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
cd "$ROOT"

IMG=amigadev/crosstools:m68k-amigaos-gcc10
MUSASHI=port/pc/third_party/Musashi
GEN=port/amiga/build/gen
BUILD=port/amiga/build
mkdir -p "$GEN" "$BUILD"

# Krok 1: zbuduj m68kmake (na hoście w Dockerze, ale dla hosta) i wygeneruj m68kops.{c,h}
# generator uruchamiamy na hoście przez crosstools image, bo ma linux gcc
# Zamiast tego: użyjmy po prostu wygenerowanych już plików w porcie PC,
# żeby nie powielać kroku.

cp -f port/pc/build/musashi_gen/m68kops.c "$GEN/"
cp -f port/pc/build/musashi_gen/m68kops.h "$GEN/"

CFLAGS="-O2 -std=c99 -Wall -Wno-unused-parameter -Wno-sign-compare -noixemul \
        -I$MUSASHI -I$GEN -Imd -D__AMIGA__ -D_AMIGA \
        -mcpu=68020 -mtune=68060 -m68020-60"

LDFLAGS="-noixemul -lamiga"

echo "=== compile ==="
set -x
docker run --rm -v "$PWD:/w" -w /w "$IMG" bash -c "
    set -e
    export PATH=/opt/m68k-amigaos/bin:\$PATH
    m68k-amigaos-gcc $CFLAGS -c -o $BUILD/m68kops.o   $GEN/m68kops.c
    m68k-amigaos-gcc $CFLAGS -c -o $BUILD/m68kcpu.o   $MUSASHI/m68kcpu.c
    m68k-amigaos-gcc $CFLAGS -c -o $BUILD/m68kdasm.o  $MUSASHI/m68kdasm.c
    m68k-amigaos-gcc $CFLAGS -c -o $BUILD/md.o        md/md.c
    m68k-amigaos-gcc $CFLAGS -c -o $BUILD/vdp_render.o md/vdp_render.c
    m68k-amigaos-gcc $CFLAGS -c -o $BUILD/main.o      port/amiga/main_amiga.c
    m68k-amigaos-gcc -o $BUILD/UrbanStrike \
        $BUILD/main.o $BUILD/md.o $BUILD/vdp_render.o \
        $BUILD/m68kops.o $BUILD/m68kcpu.o $BUILD/m68kdasm.o \
        $LDFLAGS
"
echo "=== built $BUILD/UrbanStrike ==="
ls -la "$BUILD/UrbanStrike"
