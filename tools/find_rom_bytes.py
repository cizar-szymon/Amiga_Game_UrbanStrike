#!/usr/bin/env python3
"""Test „brak bajtów ROM-u” przed publikacją i wydaniem (CLAUDE.md, PORTING_PLAN faza 5).

Szuka w plikach okien 16 bajtów, które występują w ROM-ie gracza. Pomija okna przypadkowe (generic):
z mniej niż 6 różnymi bajtami (spacje, zera, $FF, cisza w nagraniach, nagłówki) – takie
są w każdym pliku i w ROM-ie przypadkiem; kod i dane gry mają ich dużo.

    python tools/find_rom_bytes.py private/rom/urbanstrike.md PLIK|KATALOG...
    python tools/find_rom_bytes.py private/rom/urbanstrike.md --git      (pliki śledzone w gicie)

Kod wyjścia 1, gdy w którymś pliku jest prawdziwy fragment ROM-u.
"""
import os
import subprocess
import sys

W = 16


def generic(w):
    """okno, które pasuje przypadkiem: mało różnych bajtów, ciąg z 1-3 różnymi krokami
    (tablice 0,1,2…, narastanie / wygaszenie dźwięku) albo zwykły tekst ASCII
    (angielskie zwroty w licencjach; napisy gry to tylko krótkie cytaty)"""
    if len(set(w)) < 6:
        return True
    if len({(b - a) & 255 for a, b in zip(w, w[1:])}) <= 3:
        return True
    if len(set(w[0::2])) == 1 or len(set(w[1::2])) == 1:
        return True                     # co drugi bajt stały: "1\0" "2\0"…, słowa ze stałym bajtem
    if len({(b - a) & 255 for a, b in zip(w[1::2], w[3::2])}) <= 1:
        return True                     # ciąg co drugi bajt (tablica słów 0, 1, 2…)
    return all(32 <= c < 127 for c in w)


def rom_windows(rom):
    s = set()
    for i in range(0, len(rom) - W + 1):
        w = rom[i:i + W]
        if not generic(w):
            s.add(w)
    return s


def files_from(args):
    for a in args:
        if os.path.isdir(a):
            for root, _, names in os.walk(a):
                for n in names:
                    yield os.path.join(root, n)
        else:
            yield a


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    rom = open(sys.argv[1], 'rb').read()
    wins = rom_windows(rom)
    if sys.argv[2] == '--git':
        out = subprocess.run(['git', 'ls-files', '-z'], capture_output=True, check=True).stdout
        paths = [p.decode('utf-8') for p in out.split(b'\0') if p]
    else:
        paths = list(files_from(sys.argv[2:]))
    bad = 0
    for p in paths:
        try:
            d = open(p, 'rb').read()
        except OSError:
            continue
        hits = [i for i in range(0, len(d) - W + 1) if d[i:i + W] in wins]
        if hits:
            bad += 1
            # długość najdłuższego ciągu kolejnych trafień = ile bajtów ROM-u
            run = best = 1
            for a, b in zip(hits, hits[1:]):
                run = run + 1 if b == a + 1 else 1
                best = max(best, run)
            print('%s: %d okien, najdłuższy fragment %d B, od %d: %s'
                  % (p, len(hits), best + W - 1, hits[0], d[hits[0]:hits[0] + W].hex()))
    print('plików z bajtami ROM-u: %d (z %d)' % (bad, len(paths)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
