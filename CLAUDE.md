# Urban Strike na Amigę 68060 (kod 68000 z Mega Drive, sposób C)

@C:/Workprojects/AmigaGAMES/PORTING_PLAN.md
@C:/Workprojects/AmigaGAMES/AmiAgent/AMIAGENT.md

Ogólne zasady, sprzęt, maszyny testowe, procedury i wydanie są w `PORTING_PLAN.md`. Ten plik opisuje
tylko to, co dotyczy Urban Strike i warstwy Mega Drive. Gdy coś tutaj różni się od planu, obowiązuje
ten plik, a różnicę trzeba zapisać w `docs/PORTING.md` (sekcja „Decyzje”).

Nazwa wydania: **Urban Strike** (decyzja użytkownika 28.11.2026). Szuflada gry na Amidze
`Work:Games/Urban Strike`, program `Urban Strike`, klucz WARP HUB `urbanstrike`.

---

## Cel

- **Urban Strike (EA, 1994)** z Mega Drive na Amigę z kartą Warp: **68060** (główny cel), 68040 jako
  druga wersja, RTG Warpa. Gra nigdy nie wyszła na Amigę, choć poprzednie części serii (Desert Strike,
  Jungle Strike) tak.
- **Sposób C z planu:** kod gry (68000) wykonuje się **natywnie na 68060**. Nie emulujemy procesora
  68000. Podmieniamy sprzęt Mega Drive (VDP, Z80 z dźwiękiem, pad, rejestry I/O) na warstwę HAL.
- Domyślnie **PAL 50 Hz**: gra zachowuje się jak na europejskiej konsoli. NTSC 60 Hz jako opcja
  (`SYSTEM=NTSC`, PC `--ntsc`).
- Obraz gry 320×224 (do sprawdzenia, czy w PAL gra używa 224, czy 240 linii). Na RTG: okno
  ze skalą ×1/×2/×3 albo pełny ekran (np. 640×480 ze skalą ×2).
- Cel wydajności: pełne tempo oryginału (każda ramka logiki), każda klatka obrazu.
- **Warstwa Mega Drive (`md/`) ma posłużyć też innym grom** (Road Rash II/III i dalsze). Po skończonym
  porcie wydzielić ją do `C:\Workprojects\AmigaGAMES\MegaDrive\` (kod, testy, README), tak jak
  rdzenie w `AmigaGAMES\CPU\`.

---

## ROM (sprawdzony 28.11.2026)

| Pole | Wartość |
|---|---|
| Plik | `Urban Strike (USA, Europe).md`, zwykły format bin (nie przeplatany SMD) |
| Rozmiar | 2 097 152 B (2 MB), ROM `$000000–$1FFFFF`, RAM `$FF0000–$FFFFFF`, bez SRAM |
| Nagłówek | `SEGA GENESIS`, `(C)T-50 1994.JUL`, „Urban Strike”, `GM T-50886 -00` (rewizja 00) |
| Region | `UEJ`, I/O `J` (pad) |
| Suma w nagłówku | `DCCC`, zgodna z obliczoną |
| CRC32 | `CF690A75` |
| MD5 | `0f0be2db4084822d5514f8e34a0d1488` |
| SHA-1 | `897a8f6a08d6d7d6e5316f8047532b3e4603e705` |

- **Do zrobienia:** porównać sumy z DAT-em No-Intro i zapisać wynik w `PORTING.md`.
- **ROM jest prywatny:** leży w `private/rom/` (w `.gitignore`), nigdy w gicie ani w `releases/`.
  Program sprawdza SHA-1 przy wczytywaniu i odmawia pracy z innym plikiem (komunikat: której wersji
  potrzeba).

### Pierwsze obserwacje (surowy przegląd bajtów, bez disassemblera – potwierdzić w fazie 0)

- Wektory: SSP `$00000000`, PC `$00000200`, **VBlank (poziom 6) `$00007D30`**, **HBlank (poziom 4)
  `$00000080`, gdzie stoi samo `RTE`**, czyli przerwania HBlank nie są używane. Większość pozostałych
  wektorów to `$FFFFFFFF`.
- `$200`: standardowy kod startowy Segi (`tst.l $A10008`, `tst.w $A1000C`). Brak odwołań do TMSS
  (`$A14000`).
- **Dźwięk na Z80:** około 14 odwołań do `$A11100` (żądanie magistrali Z80), 6 do `$A11200` (reset),
  około 130 do `$A00000` (RAM Z80). Do YM2612 (`$A04000`) i PSG (`$C00011`) tylko pojedyncze odwołania.
- VDP: około 260 odwołań abs.l do `$C00000` i 106 do `$C00004`. Reszta dostępów idzie przez rejestry
  adresowe, więc pełna lista miejsc przyjdzie dopiero ze śladu wykonania.
- Pad: `$A10003`, `$A10005`, `$A10009` (zgodny z 6-przyciskowym padem według Sega Retro).
- Postęp gry zapisywany hasłami (w ROM-ie są alfabety haseł), ekran blokady regionu
  („DEVELOPED FOR USE ONLY WITH…”).
- Liczby wystąpień instrukcji (`move #imm,sr`, `stop`, `rte`, `MOVEP`) z wyszukiwania wzorców bajtów
  są niewiarygodne, bo łapią też dane. Policzyć je dopiero w disassemblerze.

---

## Architektura (propozycja do potwierdzenia w fazie 0)

```
ROM gracza ─► budowniczy (PC, potem Amiga): baza wiedzy o kodzie (bez bajtów ROM)
                │   relokacja adresów, abs.w → abs.l, dostępy do sprzętu → wywołania HAL
                ▼
        kod gry 68k jako zwykły program / hunk Amigi w Fast RAM ── natywnie na 060
                │ wywołania
                ▼
   md/ HAL Mega Drive (C99 + asm 68k): VDP → bufor chunky → RTG, pad, Z80/dźwięk,
   VBlank, rejestr wersji $A10001 (PAL/NTSC, region)
                │
   port/amiga/ (Intuition, RTG Warpa, timer.device, lowlevel, Paula/AHI)
   port/pc/    (SDL2 + Musashi: ten sam kod gry wykonywany przez emulator 68000 – wzorzec)
```

### Dlaczego trzeba przepisywać kod, a samo MMU nie wystarczy

- RAM Mega Drive to `$FF0000–$FFFFFF`, adresowany i jako abs.l `$00FFxxxx`, i jako abs.w `$FFFF8xxx`
  (24-bitowa szyna 68000 widzi to samo). Na Amidze `$F80000–$FFFFFF` zajmuje Kickstart, a
  `$000000` Chip RAM i wektory systemu. MMU pod AmigaOS jest jedno dla całego systemu, więc nie da się
  tych adresów przemapować tylko dla gry.
- abs.w (2 bajty) nie pomieści 32-bitowego adresu w Fast RAM. Instrukcja musi urosnąć do abs.l, co
  zmienia długość kodu. Potrzebne jest więc **ponowne złożenie kodu** (relokowalny program), a nie
  łatanie bajtów w miejscu.
- Wniosek: **disassembly, który da się złożyć z powrotem**, i narzędzie, które z ROM-u gracza
  i naszej bazy wiedzy buduje program dla Amigi.

### Rozpowszechnianie (zgodnie z zasadą „ROM-ów nie dołączać”)

- Disassembly z bajtami gry (kod i dane EA) trzymamy tylko w `private/`. W publicznym repo jest
  **baza wiedzy bez bajtów ROM**: podział kod/dane, granice instrukcji, etykiety, tablice skoków,
  relokacje, łatki sprzętowe, nasze nazwy procedur.
- Budowniczy (`tools/usbuild`) czyta ROM gracza (sprawdza SHA-1), łączy go z bazą wiedzy i HAL-em
  i zapisuje gotowy program. Najpierw jako narzędzie na PC (jak `wartool`), potem ewentualnie też
  na Amidze, przy pierwszym uruchomieniu.
- Zrobić test, że żaden plik w `releases/` ani w gicie nie zawiera fragmentu ROM-u (porównanie
  okien 16 B z ROM-em), i dołączyć go do skryptu wydania.

### Wykonanie na 68060 – co trzeba zastąpić

| Problem | Rozwiązanie (propozycja) |
|---|---|
| Dostępy do VDP, Z80, pada, I/O (abs.l i przez rejestry) | wywołania HAL. Wszystkie miejsca w kodzie ze śladu Musashi + analizy w Ghidrze |
| Tryb nadzorcy (`move #imm,sr`, `stop`, `rte`, `move usp`) | gra działa w trybie użytkownika: maskowanie przerwań → flaga HAL, `stop`/pętla czekania na VBlank → `hal_wait_vblank()` |
| VBlank (`$7D30`) jako przerwanie | **wywołanie kooperacyjne**: HAL w pętli czekania czeka na tik 50 Hz (timer.device), składa klatkę i woła procedurę VBlank gry. Bez prawdziwych przerwań na Amidze |
| `MOVE from SR` (uprzywilejowany od 68010) | zamiana na odczyt z kopii SR prowadzonej przez HAL / `move ccr` |
| `MOVEP` (na 060 pułapka 68060.library) | zamiana na zapisy bajtów, przynajmniej w gorących miejscach |
| Ramka stosu przerwań 68000 ≠ 060 | sprawdzić, czy procedury przerwań czytają stos. Przy wywołaniu kooperacyjnym problem znika |
| Górny bajt wskaźników (24 bity) | wykrycie: Musashi w trybie 32-bitowym + pułapka na dostęp z niezerowym górnym bajtem |
| Kod kopiowany do RAM / samomodyfikujący się | wykrycie w śladzie (wykonanie z RAM), po zapisie `CacheClearU()` |
| Pętle opóźniające zależne od szybkości CPU | znaleźć w śladzie, zastąpić odczekaniem w HAL |
| Żądanie magistrali Z80 (`$A11100`) | HAL od razu zwraca „przyznane” |
| Rejestr wersji `$A10001` | HAL zgłasza Europę / PAL (domyślnie) albo USA / NTSC (opcja) |

### Test relokacji (najważniejszy test sposobu C)

Na PC zbudowany program działa w Musashi **pod innymi adresami** (np. kod od `$400000`, RAM gdzie
indziej), a oryginalne obszary Mega Drive (`$000000–$3FFFFF`, `$A00000–$DFFFFF`, `$FF0000–$FFFFFF`)
są ustawione jako pułapka. Każde trafienie w pułapkę to brakująca relokacja albo brakująca łatka
sprzętowa: zapisać PC, poprawić bazę wiedzy. Cel: **0 trafień** w pełnym przejściu gry (wszystkie
kampanie, etapy pieszo, hasła, ekrany końcowe).

---

## Układ katalogów

```
C:\Workprojects\AmigaGAMES\UrbanStrike\
  CLAUDE.md
  docs/PORTING.md          stan prac, decyzje, tabela wydajności, znane różnice
  md/                      warstwa Mega Drive (C99 bez FPU + asm 68k): vdp_ref.c (renderer wzorcowy),
                           vdp_fast (szybki), pad, z80/sound, io, testy – później do AmigaGAMES\MegaDrive\
  game/                    baza wiedzy o kodzie Urban Strike (bez bajtów ROM): symbole, kod/dane,
                           relokacje, łatki, opis procedur
  tools/                   usbuild (budowniczy), skrypty MAME Lua / BlastEm, compare_render.py,
                           find_rom_bytes.py (test „brak bajtów ROM”), make_release.*
  port/pc/                 Musashi + md/ + SDL2 (wzorzec i wersja PC)
  port/amiga/              main_amiga.c (wzór z Vastar / WoW), HAL Amigi, Makefile.amiga
  private/                 rom/, disasm/ (pełny disassembly z bajtami), nagrania dźwięku – .gitignore
  releases/                według planu (faza 5)
```

Rdzeń Z80 brać z `AmigaGAMES\CPU\` albo z Vastar (`tools/gen_z80_68k.py`, `port/src/z80.c`),
nie pisać od nowa.

---

## Faza 0 – rozpoznanie (co zrobić w tym projekcie)

1. ROM do `private/rom/`, potwierdzić SHA-1, porównać z No-Intro.
2. **Ghidra + ghidra_sega_ldr** (lab313ru): import, wektory, start `$200`, VBlank `$7D30`.
   Zapisać projekt Ghidry w `private/`.
3. Spis dostępów do sprzętu: VDP (dane, sterowanie, licznik HV `$C00008`), DMA, Z80 (`$A00000`,
   `$A11100`, `$A11200`), I/O (`$A10001`, pady), PSG, YM. **Czy gra czyta licznik HV** (zmiany
   w trakcie rysowania klatki bez HBlank)? Od tego zależy, czy renderer może rysować całą klatkę naraz.
4. Tryby VDP: H40/H32, V28/V30 na PAL, rozmiary warstw, przewijanie (całość, pasy, linie, kolumny),
   okno, cień/podświetlenie, liczba sprite'ów, użycie DMA (VRAM fill, copy, z 68k). Etapy pieszo
   i ekrany fabuły: czy inny tryb.
5. **Dźwięk:** znaleźć blok kodu Z80 kopiowany do `$A00000` i rozpoznać sterownik (EA?). Ustalić
   protokół komend 68k→Z80 (adres w RAM Z80, numery). Test dźwięku: w menu przejść do „joystick”,
   nacisnąć dół, potem lewo/prawo.
6. Policzyć instrukcje uprzywilejowane, `MOVEP`, `TAS`, pętle opóźniające, kod w RAM.
7. Znaleźć pętle czekania na VBlank (miejsce wywołania kooperacyjnego).
8. **Decyzje do akceptacji użytkownika:**
   - sposób budowania programu: budowniczy z bazy wiedzy (propozycja) albo inny,
   - dźwięk: wierny (Z80 + YM2612 + PSG) albo tani (przechwycenie komend + nagrania przez Paulę). Propozycja: najpierw tani, wierny jako opcja po pomiarze kosztu na 060,
   - format obrazu RTG: 8 bitów (64 kolory CRAM + cień/podświetlenie) albo 16 bitów. Decyzja po pomiarze `WarpBench`,
   - klawisze (patrz „Sterowanie”).
9. Zapisać wszystko w `docs/PORTING.md`. **Wyjście z fazy 0:** akceptacja użytkownika.

## Faza 1 – wzorzec i disassembly

- **Emulator wzorcowy ze zdalnym sterowaniem:** MAME z Lua (`megadriv`, wersja PAL) albo BlastEm
  z debuggerem. Na każdą klatkę zrzut RAM 68k (64 KB), VRAM, CRAM, VSRAM, rejestrów VDP, wejść,
  zapisów do RAM Z80 i obrazu. Skrypt wejścia (`-script`) do powtarzalnych przebiegów.
- **Disassembly w `private/disasm/`** (vasm, składnia Motoroli). Złożony pod oryginalny adres musi dać
  ROM **bajt w bajt** (SHA-1 jak wyżej). Tablice skoków, wskaźniki w danych, dane między kodem.
- Z disassembly generować bazę wiedzy `game/` (bez bajtów ROM).

## Faza 2 – PC (Musashi + md/ + SDL2)

1. **Mini-emulator wzorcowy:** oryginalny ROM w Musashi pod oryginalnymi adresami, HAL `md/` udaje
   sprzęt pod adresami Mega Drive. Porównanie RAM klatka po klatce i obrazu piksel w piksel z MAME /
   BlastEm (`compare_render.py`). Renderer wzorcowy VDP: prosty, cała klatka.
2. **Program po przebudowie** (`usbuild`) w Musashi pod innymi adresami: **test relokacji, 0 trafień**.
   Wejścia i RAM gry identyczne z punktem 1.
3. Dźwięk: wariant tani (przechwycenie komend), potem ewentualnie wierny. Porównanie WAV z wzorcem.
4. Opcje testowe z planu (`-headless -frames N -shots … -wav … -script … --check-render`).

**Wyjście:** gra na PC od tytułu do końca kampanii, RAM i obraz zgodne z wzorcem, znane różnice opisane.

## Faza 3 – Amiga

- Ten sam program po przebudowie, tym razem natywnie na 68060 (bez Musashi). HAL Amigi według planu
  (Intuition, RTG, `timer.device`, `lowlevel.library`, Paula/AHI, Tool Types, Ctrl-C).
- bebbo gcc albo vbcc dla `md/` i `port/amiga/` (decyzja w fazie 0). Kod gry z budowniczego jako
  obiekt / hunk do konsolidacji. Stos: `__stkinit` według planu. `CacheClearU()` po załadowaniu kodu.
- **Wyjście:** gra działa na Amidze 2 (Warp 7060) i Amidze 1 (Warp 1260), z pomiarem `STATS`.

## Faza 4 – optymalizacja

- Renderer VDP w asm 68k: pamięć podręczna kafelków (dekodowanie 4bpp → chunky tylko po zmianie
  w VRAM), rysowanie w Fast RAM, do VRAM karty tylko zmienione bloki. Przewijanie warstwy jednolite →
  blit VRAM→VRAM. Zawsze z trybem porównania z rendererem wzorcowym (`--check-render`, `VERIFY`).
- Sprite'y: grafika śmigłowca w wielu kierunkach często wymieniana przez DMA, więc dekodować tylko
  zmienione kafelki.
- Dźwięk: koszt wariantu wiernego zmierzyć na 060. Paula zamiast AHI, jeśli się da.

---

## Sterowanie (propozycja do decyzji użytkownika)

Gra potrzebuje 3 przycisków broni (A, B, C) + Start (mapa / stan misji). Funkcje przycisków spisać
z instrukcji (Sega Retro: `Urban Strike MD US Manual.pdf`).

| Mega Drive | Klawiatura | Pad CD32 |
|---|---|---|
| kierunki | strzałki | krzyżak |
| A | **Z** | czerwony |
| B | **X** | niebieski |
| C | **C** (gra wymaga trzeciego przycisku) | zielony |
| Start | **P** (pauza / mapa) albo Return – decyzja użytkownika | Play |
| X / Y / Z (pad 6-przyciskowy) | tylko jeśli gra ich używa | żółty / L / R |
| — | Esc koniec gry, F10 zapis stanu do zgłoszeń | — |

Joystick z jednym albo dwoma przyciskami: pozostałe bronie z klawiatury (sprawdzić, czy to grywalne).
Dodatek jako opcja (domyślnie wyłączony): zapis ostatniego hasła do pliku.

---

## Ryzyka (mierzyć, nie zgadywać)

- **Disassembly:** to największa praca. Dane w środku kodu, obliczane skoki, tablice wskaźników.
  Mitygacja: ślad wykonania z Musashi (co jest kodem) + test relokacji.
- Licznik HV albo zmiany VDP w trakcie rysowania klatki: wtedy trzeba rysować liniami, co jest droższe.
- Sterownik dźwięku EA: nieznany protokół. Wariant tani wymaga jego rozpoznania, wierny kosztuje CPU.
- Gra zależna od czasu wykonania 68000 (np. zliczanie cykli zamiast VBlank) wymaga odczekiwania w HAL.
- Prawo: żadnych bajtów ROM w repo ani w wydaniu. Test `find_rom_bytes.py` przed każdym wydaniem.

---

## Licencja i wydanie

- Nasz kod (`md/`, `port/`, `tools/`, baza wiedzy `game/`): licencję wybiera użytkownik. Musashi ma
  własną licencję (dołączyć). Gra i ROM należą do EA: nie są dołączone.
- W paczce `data/ReadMe.txt`: potrzebny jest zrzut własnego kartridża „Urban Strike (USA, Europe)”,
  SHA-1 `897a8f6a08d6d7d6e5316f8047532b3e4603e705`, i trzeba go przepuścić przez budowniczy.
- Reszta (szuflada WARP, ZIP, WARP HUB, numer wersji, opisy PL/EN, README z kartami Warp) według
  fazy 5 planu.
