#!/bin/sh
# Wydanie Urban Strike dla Amigi (po port/amiga/native/build.ps1 i port/amiga/launcher/build.ps1),
# numer z port/amiga/version.h (US_VERSION). Układ (standard portów, PORTING_PLAN faza 5):
#   releases/amiga/UrbanStrike.info          ikona szuflady gry (logo WARP)
#   releases/amiga/UrbanStrike-<v>.zip       publiczny ZIP (w gicie) – bez ROM-u
#   releases/amiga/UrbanStrike/              to samo rozpakowane (w gicie, bajt w bajt jak ZIP):
#       Urban Strike, Urban Strike.info      okno startowe (główny program, $VER) i jego ikona
#       UrbanStrikeNative                    gra
#       WarpReport                           okno zgłoszenia błędu (F10), MegaDrive_common/WarpReport
#       sounds/                              nagrania dźwięków gry (za zgodą autora, decyzja
#                                            użytkownika 30.11.2026) i wirnik z filmu autora portu
#       rom/ReadMe.txt                       pusta szuflada na ROM gracza
#       doc/, doc.info                       opisy PL/EN, historia wydań, Install.txt, COPYING
#   private/UrbanStrike-<v>-full.zip         to samo + rom/urbanstrike.md (tylko na tym PC i RP4)
# Nazwa w ZIP-ie i szufladzie bez spacji (WARP HUB: litery, cyfry, _).
#   sh tools/make_release.sh [--no-full]
set -e
cd "$(dirname "$0")/.."
V=$(sed -n 's/^#define US_VERSION "\(.*\)"/\1/p' port/amiga/version.h)
[ -n "$V" ] || { echo "US_VERSION not found in port/amiga/version.h" >&2; exit 1; }
FULL=1
for a in "$@"; do case "$a" in --no-full) FULL=0 ;; esac; done
G=UrbanStrike
R=releases/amiga
D=docs/release/amiga
L=port/amiga/launcher/build/UrbanStrike
N=port/amiga/native/build/UrbanStrikeNative
WR=../MegaDrive_common/WarpReport/build/WarpReport   # okno zgłoszeń wspólne dla portów z Mega Drive (sh build.sh tam)
SND=private/sounds/amiga
ROM=private/rom/urbanstrike.md

has() { python -c "import sys; sys.exit(0 if sys.argv[2].encode('latin-1') in open(sys.argv[1], 'rb').read() else 1)" "$@"; }
has "$L" "\$VER: $G $V (" || { echo "$L is not $V: port/amiga/launcher/build.ps1 first" >&2; exit 1; }
has "$N" "\$VER: UrbanStrikeNative $V (" || { echo "$N is not $V: port/amiga/native/build.ps1 first" >&2; exit 1; }
[ -f "$WR" ] && has "$WR" "\$VER: WarpReport " || { echo "$WR missing: sh ../MegaDrive_common/WarpReport/build.sh first" >&2; exit 1; }
[ -f "$SND/index.txt" ] || { echo "$SND/index.txt missing" >&2; exit 1; }

# drzewo publiczne od nowa
rm -rf "$R/$G"
mkdir -p "$R/$G/doc" "$R/$G/rom" "$R/$G/sounds"
cp "$L" "$R/$G/Urban Strike"
cp port/amiga/launcher/UrbanStrike.info "$R/$G/Urban Strike.info"
cp "$N" "$R/$G/UrbanStrikeNative"
cp "$WR" "$R/$G/WarpReport"
cp "$SND"/index.txt "$SND"/*.snd "$R/$G/sounds/"
cp "$D/rom_ReadMe.txt" "$R/$G/rom/ReadMe.txt"
cp "$D/Install.txt" "$D/$G.txt" "$D/${G}_en.txt" "$D/${G}_release.txt" "$D/${G}_release_en.txt" "$D/${G}_release_de.txt" "$R/$G/doc/"
cp COPYING "$R/$G/doc/COPYING"
cp tools/release/icon/warp-drawer.info "$R/$G.info"
python -W ignore::DeprecationWarning tools/make_doc_icon.py "$R/$G/doc.info" --frame tools/release/icon/drawer.png --crop 0 0 46 40 --transparent --drawer --window 430 230 --pos 230 12 >/dev/null
# teksty z ikonami (MultiView); nazwa z .info najwyżej 30 znaków (FFS), dłuższe bez ikony
for t in Install.txt:doc_i:72:10 $G.txt:doc_pl:72:80 ${G}_en.txt:doc_en:282:80 ${G}_release.txt:doc_pl:72:150 ${G}_release_en.txt:doc_en:282:150 ${G}_release_de.txt:doc_en:282:220; do
	IFS=: read -r f pic x y <<EOT
$t
EOT
	if [ $(printf '%s.info' "$f" | wc -c) -gt 30 ]; then echo "  $f: bez ikony (nazwa z .info > 30 znaków)"; continue; fi
	python -W ignore::DeprecationWarning tools/make_doc_icon.py "$R/$G/doc/$f.info" --frame "tools/release/icon/$pic.png" --crop 0 0 36 44 --transparent --project SYS:Utilities/MultiView --pos "$x" "$y" >/dev/null
done

# ZIP: tylko bieżący w releases/, starsze do private/old/
mkdir -p private/old
for f in "$R"/$G-*.zip; do
	[ -e "$f" ] && [ "$f" != "$R/$G-$V.zip" ] && { git rm -q --cached "$f" 2>/dev/null || true; mv "$f" private/old/; }
done
python tools/make_zip.py "$R/$G-$V.zip" "$R" $G $G.info

# test: żadnych bajtów ROM-u w wydaniu publicznym
python tools/find_rom_bytes.py "$ROM" "$R/$G" "$R/$G.info" "$R/$G-$V.zip" || \
	{ echo "bajty ROM-u w wydaniu publicznym - stop" >&2; exit 1; }

if [ "$FULL" = 1 ]; then
	[ -f "$ROM" ] || { echo "$ROM missing: no full package" >&2; exit 1; }
	for f in private/$G-*-full.zip; do
		[ -e "$f" ] && [ "$f" != "private/$G-$V-full.zip" ] && mv "$f" private/old/
	done
	python tools/make_zip.py "private/$G-$V-full.zip" "$R" $G $G.info --add "$ROM" "$G/rom/urbanstrike.md"
fi
ls -l "$R/$G-$V.zip" private/$G-$V-full.zip 2>/dev/null
