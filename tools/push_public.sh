#!/bin/sh
# Publikacja na publicznym GitHubie (origin, gałąź main) – decyzja użytkownika 30.11.2026.
#
# Lokalny master ma pełną historię pracy (analiza ROM-u, listingi kodu gry). Publiczny main
# dostaje przy każdym wydaniu JEDEN nowy commit z drzewem mastera BEZ plików z listy
# tools/public_exclude.txt (bajty i listingi kodu gry, narzędzia analizy ROM-u i zgrywania
# dźwięków, pliki MAME). Historia mastera nigdy nie trafia na GitHub.
#
#   sh tools/push_public.sh "opis commita"        (najpierw make_release.sh i commit w master)
#   sh tools/push_public.sh --dry "opis"          (tylko pokazuje, co pójdzie)
set -e
cd "$(dirname "$0")/.."
DRY=0
[ "$1" = "--dry" ] && { DRY=1; shift; }
MSG=${1:?opis commita}
ROM=private/rom/urbanstrike.md
[ -z "$(git status --porcelain --untracked-files=no)" ] || { echo "master ma niezatwierdzone zmiany - najpierw commit" >&2; exit 1; }
git fetch -q origin main

IDX=$(mktemp)
export GIT_INDEX_FILE=$IDX
git read-tree master
# wykluczenia: ścieżki (katalogi z / na końcu) z public_exclude.txt
grep -v '^\s*#' tools/public_exclude.txt | sed '/^\s*$/d' | while read -r p; do
	git rm -r -q --cached --ignore-unmatch -- "$p" >/dev/null
done
TREE=$(git write-tree)
FILES=$(git ls-files | wc -l)

# test: żadnych bajtów ROM-u w tym, co idzie publicznie
TMP=$(mktemp -d)
git checkout-index -a --prefix="$TMP/"
unset GIT_INDEX_FILE
python tools/find_rom_bytes.py "$ROM" "$TMP" || { rm -rf "$TMP" "$IDX"; echo "bajty ROM-u w drzewie publicznym - stop" >&2; exit 1; }
# test: żadnych bajtów kodu gry zapisanych szesnastkowo (jak game/instructions.csv)
if grep -rlE '(^|,)[0-9a-f]{12,}(,|$)' "$TMP" --include=*.csv 2>/dev/null; then
	rm -rf "$TMP" "$IDX"; echo "csv z bajtami kodu w drzewie publicznym - stop" >&2; exit 1
fi
rm -rf "$TMP" "$IDX"

echo "drzewo publiczne: $FILES plików, $TREE"
if [ "$DRY" = 1 ]; then exit 0; fi
C=$(git commit-tree "$TREE" -p origin/main -m "$MSG")
git push origin "$C:refs/heads/main"
git fetch -q origin main
echo "main na GitHubie: $(git rev-parse --short origin/main)"
