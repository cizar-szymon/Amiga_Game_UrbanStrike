# Urban Strike – port na Amigę (dziennik prac)

Dokument prowadzony jak w innych portach (`PORTING_PLAN.md`): tabela stanu, decyzje,
pomiary. Zapisuje tylko fakty i decyzje; szczegóły metody są w `PORTING_PLAN.md`
i `CLAUDE.md`.

## Tabela stanu

| Krok | Status | Uwagi |
|---|---|---|
| 0.1 ROM w `private/rom/` + SHA-1 | ✅ | 897a8f6a…; CRC32 CF690A75; MD5 0f0be2db… |
| 0.2 Porównanie z No-Intro DAT | ⏳ | do zrobienia (ściągnąć DAT „Sega - Mega Drive - Genesis”) |
| 0.3 Nagłówek i wektory (surowe) | ✅ | niżej, sekcja „ROM i wektory” |
| 0.4 Wstępny spis dostępów do sprzętu | ✅ | surowy, do potwierdzenia w Ghidrze; niżej |
| 0.5 Projekt Ghidry (`ghidra_sega_ldr`) | ✅ | Ghidra 11.0.1 + wtyczka v2.3 zainstalowana, headless analiza OK |
| 0.6 Pętle czekania na VBlank + licznik HV | ✅ | wnioski niżej, pliki `game/analysis/` |
| 0.7 Sterownik dźwięku Z80 (protokół) | ✅ | sterownik `$1219C`, 7011 B; dyspozytor `$1135A`; mapa komend niżej; `game/analysis/z80_driver.md` |
| 0.8 Decyzje użytkownika (sposób budowania, dźwięk, format RTG, klawisze) | ✅ | D1–D9 zaakceptowane 28.11.2026 |
| 1.1 MAME jako emulator wzorcowy – dump RAM | ✅ | `tools/mame_lua/dump_state.lua`; 68k RAM, Z80 RAM, rejestry; snapshot/savestate odłożone do fazy 2 |
| 1.2 MAME – wstrzykiwanie wejść pada | ✅ | `tools/mame_lua/play_script.lua`; sterowanie startem/A/B/C/strzałkami w skryptach |
| 1.3 Ślad PC z MAME | ⏸ | odłożone do konkretnej potrzeby w fazie 2; Ghidra już daje statyczne pokrycie |
| 1.4 Disassembly z Ghidry → vasm → roundtrip | 🟡 | PoC na 18-bajtowej procedurze: bajty identyczne. Pełny eksport 2 MB wymaga mapowania składni. Odłożone – faza 2 nie potrzebuje disassembly, idziemy przez Musashi |
| **2.1a** Musashi + ROM wykonuje się | ✅ | `port/pc/build/urbanstrike_pc.exe`; 10 M cykli bez problemu, wszystkie dostępy obsłużone |
| **2.1b** md/ HAL (VDP/pad/Z80/VBlank/DMA) | ✅ | Pełna maszyna stanu VDP, pady 3-pin, Z80 stub z udawaną odpowiedzią $A0004F=$FF, VBlank 50 Hz PAL, DMA 68k→VRAM/CRAM/VSRAM, fill, copy |
| **2.1c** SDL2 + renderer VDP | ✅ | Planes A/B, sprites, CRAM 64→RGB; gra renderuje poprawnie intro „A GAME FROM THE EDGE" (f=600), tytuł z helikopterem (f=1800), **menu główne „URBAN STRIKE / CAMPAIGN #1 HAWAII…"** po wciśnięciu Start |
| **2.1d** Porównanie RAM z MAME | ✅ | f=120: 68k RAM 100% identyczne. f=300: 99.83%. f=600: 99.55%. Różnice tylko w obszarach komunikacji z Z80/muzyki (`$FFFD00-$FFFF00`, `$FF4700`). Z80 RAM 80% identyczne (oczekiwane: nasz Z80 to stub). `tools/compare_ram.py` |
| **3.1 Amiga MVP (Musashi)** | ✅ | Build bebbo gcc 16.2 przez Docker (`port/amiga/build.ps1`), 684 KB hunk. WinUAE: logo EA na klatce 300 (~7 fps). **Amiga 1 (A1200 + Warp 1260 Extreme, 68060 @ 100 MHz, AmigaOS 3.2.2.1): logo EA na klatce 200 w 25 s = ~8 fps.** Esc czyste wyjście, Avail przed/po bez wycieku (120 B różnicy w Fast = bufor stdio). Okno Intuition + CGX WritePixelArray RECTFMT_ARGB (do przerobienia na 8-bit CLUT w 3.2). |
| **3.1a Pomiar podziału klatki** | ✅ | ReadEClock co 16. klatkę. **Amiga 1 Warp 1260 Extreme 100 MHz**: Musashi 30 ms (18%), **renderer `md/vdp_render` 118 ms (71%)**, konwersja ARGB 9 ms (5%), blit 10 ms (6%). Razem 167 ms = 5.98 fps. **Renderer jest wąskim gardłem, nie Musashi.** |
| **3.1b Optymalizacja renderera: per-cell loop** | ✅ | `render_plane` zmieniony z per-pixel na per-cell (zewnętrzna pętla 40×28 komórek, inner 8 pikseli). Nametable fetch raz per cell. **Amiga 1: 5.98 fps → 12.1 fps (2.0×)**. Renderer z 118 ms → 28 ms. Musashi/konwersja/blit bez zmian. |
| **3.1c Optymalizacja: single-pass render** | ✅ | `md_render_frame` 6 passes → 3 passes (ignoruj priority_want). **Amiga 1: 12.1 → 14.5 fps (1.2×)**. Renderer 28 ms → 20 ms. Dla gameplay z sprite-overlap-ami konieczny powrót do 6 passes (TODO: opcja `FULLRENDER`). |
| **3.1e Check-render piksel-w-piksel** | ✅ | `md_render_frame_slow` (per-pixel 6-pass wzorzec) + env `US_CHECK_RENDER=1` w `urbanstrike_pc`. **Wynik: 0 różnic / 21 504 000 pikseli** na 300 klatek intra. Szybki + single-pass renderer = **bitowo identyczny** z wzorcowym dla intro/tytuł. **⚠ Zastrzeżenie:** priorytety sprite/warstwa i okno (window plane) w rozgrywce jeszcze niesprawdzone; check-render powtórzyć gdy będzie skrypt do misji. |
| **3.1d Granica Musashi** | 📊 | Musashi stale ~30 ms (33 fps limit) nawet przy zerowym renderze. **To argument za sposobem C**: natywne wykonanie 68000 na 68060 pozwoliłoby ominąć ten limit. |
| **3.2 p96 8-bit CLUT** | ✅ | Zamiast `OpenScreenTags`+`SA_Depth=8` (WinUAE bug) używamy `p96OpenScreenTags`+`P96SA_Depth=8` (AmiWargus wzorzec). LoadRGB32 działa, WriteChunkyPixels blituje natywnie chunky. Konwersja ARGB pominięta. **Amiga 1: 14.5 → 19.0 fps**. Zrzut AmiAgent `shot` na 8-bit ma fałszywe kolory (znany problem), ale oceniane okiem użytkownika. |
| **5 Sposób C: kod gry natywnie na 68060** (`port/amiga/native/`) | ✅ 29.11.2026 | **Bez Musashi.** mmu.library (Thor): kontekst taska z ROM-em pod `$1000-$1FFFFF`, strona-cień `$0-$FFF` (Amiga `$0-$FF` z ExecBase + ROM `$100-$FFF`), gameRAM `$FF0000` + alias 32-bit `$FFFF0000`, Z80 RAM jako pamięć, `$A.../$C...` INVALID → hook → `md/` (VDP, DMA, pad). Trap handler (`tc_TrapCode`, wektor 8) emuluje `move usp`, `move →/← sr` (wszystkie EA), `andi/ori/eori sr`, `rte`; SR/USP wirtualne. VBlank: proces-tykacz prio 1 co 20 ms → `Signal` → wyjątek taska Exec → ramka 68000 + `jmp $7D30`, `rte` przez trap. Stos gry w Fast (łatka `$6A0/$6E0` w cieniu). Watchdogi: faulty (`EXDF_CALL`) i czasowy. Gra przechodzi logo EA → THE EDGE → tytuł → demo → intro; **WinUAE i Amiga 1**. Pułapki i szczegóły: pamięć projektu `mmu-native-bootstart-works`. Dźwięk: brak (Z80 nie emulowany, flaga gotowości `$A0004F`). |

## ROM i wektory (fakty)

- Plik `private/rom/Urban Strike (USA, Europe).md`, 2 097 152 B.
- Nagłówek: `SEGA GENESIS`, `(C)T-50 1994.JUL`, „Urban Strike” (domestic/overseas),
  serial `GM T-50886 -00` (EA, rewizja 00), I/O `J` (pad 3‑przyciskowy, 6‑przyciskowy pewnie
  też, do potwierdzenia w kodzie), region `UEJ`.
- Nagłówkowa suma kontrolna: `$DCCC` zapisana = `$DCCC` policzona – **OK**.
- ROM `$000000–$1FFFFF`, RAM `$FF0000–$FFFFFF`, SRAM: puste pole (brak).
- Wektory przerwań (fragmenty istotne):

  | # | Wektor | Adres | Uwaga |
  |---|---|---|---|
  | 0 | SSP | `$00000000` | kod startowy ustawia własny stos |
  | 1 | PC (reset) | `$00000200` | standardowy wpis MD |
  | 24 | Spurious | `$00000080` | (patrz niżej) |
  | 25 | L1 autovec | `$00000080` | |
  | 26 | L2 EXT | `$00000080` | |
  | 27 | L3 | `$00000080` | |
  | 28 | **L4 HBlank** | `$00000080` | **procedura to samo `RTE`** – gra HBlank nie używa |
  | 29 | L5 | `$00000000` | nieużywany efektywnie |
  | **30** | **L6 VBlank** | **`$00007D30`** | serce pętli klatki |
  | 31 | L7 | `$00000080` | |
  | 32 | TRAP #0 | `$4E73FFFF` | podejrzane – `$4E73` to kod `RTE`; sprawdzić w Ghidrze |
  | reszta | | `$FFFFFFFF` | nieużywane |

  **Wniosek pod renderer:** jedyne aktywne przerwanie to VBlank (`$7D30`). HBlank jest „pusta”.
  Oznacza to, że logika klatki nie zmienia rejestrów VDP ani palety między liniami – więc
  renderer może **rysować całą klatkę naraz**, o ile gra nie liczy na bieżąco licznika HV
  (patrz niżej, `$C00008`: 63 odwołania).

## Wstępny spis dostępów do sprzętu

Surowe liczenie 4‑bajtowych okien `abs.l` w ROM-ie (od `$200`, krok 2 B). Dane też trafią
się w wynikach – to **tylko punkt startu**, ostateczne liczby z Ghidry.

| Adres | Co | Trafień |
|---|---|---|
| `$C00000` | VDP data port | **227** |
| `$C00002` | mirror data | 3 |
| `$C00004` | VDP ctrl port | **106** |
| `$C00006` | mirror ctrl | 0 |
| `$C00008` | **VDP HV counter** | **63** |
| `$C00011` | PSG | **0** |
| `$A00000` | Z80 RAM base | 62 |
| `$A04000` | YM2612 base | 1 |
| `$A10001` | version reg | 1 |
| `$A10003/05/09` | pady | 4 / 3 / 4 |
| `$A11100` | Z80 busreq | **14** |
| `$A11200` | Z80 reset | 4 |
| `$A14000` | TMSS | **0** |

Zakresy (wszystkie adresy w przedziale):

| Zakres | Trafień |
|---|---|
| VDP `$C00000–$C0001F` | **588** |
| Z80 RAM `$A00000–$A01FFF` | 515 (dużo – wrzucany sterownik + tablice) |
| Z80 ctrl `$A11000–$A113FF` | 23 |
| I/O regs `$A10000–$A1001F` | 28 |

**Wnioski wstępne:**
- Dźwięk jest **w całości po stronie Z80** – PSG 0 odwołań z 68k, YM 1 (prawdopodobnie init).
  Potwierdza plan z `CLAUDE.md`, że wariant tani (przechwycenie komend 68k→Z80 + nagrania
  przez Paulę) jest wykonalny bez dotykania YM/PSG z Amigi.
- **Brak TMSS** – nie trzeba obsługiwać `$A14000`.
- **HV counter czytany 63 razy** – największa niewiadoma rendering-u. W fazie 0.6 trzeba
  zrozumieć, do czego: jeśli tylko jako źródło losowości / „czas”, HAL zwraca cokolwiek
  wiarygodnego; jeśli do efektów w trakcie klatki (splity palety itp.) – renderer musi
  działać na pasach.
- VDP ctrl 106 razy to 2× mniej niż data – to normalne (każdy transfer = 1–2 słowa adresu +
  N słów danych).

## Instrukcje uprzywilejowane / rzadkie (SUROWE)

Ostrzeżenie: liczby obejmują dane (sprite'y, tablice). Policzyć ponownie w Ghidrze.

| Opcode | Co | Trafień (raw) |
|---|---|---|
| `$46FC` | `MOVE #imm,SR` | 99 |
| `$4E72` | `STOP` | 2 |
| `$4E73` | `RTE` | 10 |
| `$40C0–$40C7` | `MOVE SR,Dn` | 16 |
| `$40D0–$40FF` | `MOVE SR,(An)…` | 12 |
| `$4E60–$4E6F` | `MOVE An,USP` | 12 |
| `$4AC0–$4AFF` | `TAS` | 98 |
| MOVEP (nibble) | – | 5070 (głównie fałszywe trafienia) |

**Pod 68060 problem jest z:** `MOVE from SR` (od 68010 uprzywilejowana → pułapka), `MOVEP`
(pułapka 060.library), `TAS` (nielubiany w L1 060), `STOP` (gra w trybie użytkownika).
Wszystkie te miejsca zostają zastąpione w budowniczym – lista „łatek sprzętowych”
w `game/patches/`.

## Decyzje do akceptacji użytkownika (koniec fazy 0)

Zebrane propozycje – każda z uzasadnieniem z analizy Ghidry. Tam, gdzie wnioski
rozstrzygają temat (np. HV counter), piszę fakt, nie propozycję.

### D1. Sposób budowania programu dla Amigi

**Propozycja: budowniczy `tools/usbuild`.**

Czyta ROM gracza (sprawdza SHA-1), nakłada łatki sprzętowe z `game/patches/` (podmiany
`jsr $1135A` → `jsr hal_sound_api`, miejsca z `MOVE SR,…`, `MOVE #imm,SR`, `STOP`),
relokuje adresy abs.w → abs.l (bo abs.w nie pomieści 32-bitowego adresu w Fast RAM 060),
linkuje z HAL-em `md/` i daje hunk Amigi.

Alternatywa: ręczne edytowanie disassembly (jak Wizard of Wor). Odrzucone, bo 2 MB kodu +
danych to za dużo.

### D2. Dźwięk

**Propozycja: najpierw tani, wierny jako opcja po pomiarze na 060.**

Tani wariant jest wyjątkowo prosty dzięki 0.7: podmieniamy **jedną procedurę**
`FUN_1135A`. HAL dostaje `D0`=numer komendy (0–15) i parametry; mapuje 10 komend
na Paulę przez `audio.device`. Próbki SFX i MOD-y utworów nagramy z MAME/BlastEm.

Wierny (rdzeń Z80 + YM2612 + PSG): oszacowanie 15–30% klatki 060 za Z80, YM2612 z 6
kanałami FM `+` DAC znacznie więcej. Decyzja w fazie 4 po pomiarze.

### D3. Format pikseli RTG

**Fakt: 8 bitów.**

Mega Drive ma CRAM 64 kolorów + cień/podświetlenie = do 192 kolorów logicznych, które
mieszczą się w palecie 256. Reguła `PORTING_PLAN` (28.11.2026) nakazuje trzymać format
źródłowy – a cały silnik obrazu (kafelki 8×8 z pamięci VRAM, sprite'y z palety) jest
w 4 bpp z paletą. Składanie w 8 bitach, ekran 8-bitowy CLUT, bez konwersji do 16/32.

### D4. Renderer

**Fakt: cała klatka naraz.**

Gra **nie** czyta licznika HV (`$C00008`), HBlank jest pusty. Nie ma efektów mid-klatka.
Renderer rysuje jeden pełny kadr, składa go w Fast RAM, do VRAM karty idzie tylko to,
co się zmieniło (reguła „zmienione bloki 8×8" z `PORTING_PLAN`).

### D5. Pętla klatki i HAL VBlank

**Propozycja: kooperacyjne wywołanie korpusu VBlank raz na ramkę 50 Hz PAL.**

HAL w pętli `timer.device`:
1. Zwiększa `($FF2EF8).l` – gra wyjdzie z `wait_n_frames`.
2. Wykonuje korpus VBlank `$7D30`: przechodzi listę zadań z `$FF2EFC`, wykonuje transfery
   VDP (lista blitów do VRAM karty), zeruje `$FF2EFC`.
3. Woła tail-handler z `$FF2F00` (dynamicznie patchowany przez grę w różnych stanach).

Pętla czekania na VBlank `$7D1E` może zostać – HAL zwiększa licznik, pętla kończy się sama.

### D6. Klawiatura

**Jak w `CLAUDE.md` (standard wszystkich portów od 12.10.2026):**

| Klawisz | Funkcja MD |
|---|---|
| strzałki | kierunki pada |
| **Z** | A (ogień 1) |
| **X** | B (ogień 2 / skok) |
| **C** | C (trzeci przycisk broni – Urban Strike go wymaga) |
| **P** | Start (pauza / mapa) |
| Esc | koniec gry / zamknięcie okna / Ctrl-C |
| F10 | zapis stanu do `user/bugNNN/` |

Joystick: 2 przyciski → A i B, C z klawiatury. Pad CD32: wszystkie klawisze.

### D7. Toolchain dla kodu Amigi

**Propozycja: bebbo gcc (amigadev/crosstools), `-mtune=68060`.**

bebbo gcc jest użyty w nowszych portach (OpenDUNE, Diablo, Zod, AmiXcom, AmiWargus). Lepszy
optymalizator niż vbcc dla C99 bez FPU, ma dobry dokumentowany tryb cross-compile dla
AmigaOS. `-mtune=68060` usuwa 64-bitowe `MULS.L/DIVS.L`, których 060 nie ma (reguła `PORTING_PLAN`).

Pamiętać o pułapce: `__stack` wymaga odwołania do `__stkinit`, inaczej start z ikony przepełnia
stos (reguła `PORTING_PLAN`).

Kod silnika `md/` jest C99 bez FPU, bez 64-bit, więc i vbcc by się nadał – gdybyś wolał
vbcc (jak Wizard of Wor i Vastar), powiedz.

### D8. Nazwy pliki doc / wydanie

**Zdecydowane 28.11.2026** (z koordynatorem WARP HUB):

- Nazwa gry: „Urban Strike"
- Klucz WARP HUB: `urbanstrike`
- `Urban Strike_release.txt`, `_en.txt`, `_de.txt` – **bez sidecarów `.info`**
  (skrypt wydania pomija per `PORTING_PLAN` fazy 5 pkt 8)
- Reszta dokumentów (`Install.txt`, `Urban Strike.txt` opis gracza, licencje) – z ikonami
- ROM nigdy w repo ani `releases/`; pełna paczka tylko `private/urbanstrike-<v>-full.zip`
  na prywatnym serwerze RP4

### D9. Testy

Zgodnie z `PORTING_PLAN`: Amiga 2 (A4000 Warp 7060) jako główna, Amiga 1 (A1200 Warp 1260)
jako weryfikacja, WinUAE i Pi400 (Amiberry) do szybkich prób. Blokady przez
`C:/amiga-dev/locks/lock.py`.

Pomiary wydajności wyłącznie na prawdziwym 060. Renderer, HAL, dźwięk – każda warstwa
z trybem porównania ze wzorcem (Musashi + MAME/BlastEm).

---

## Pytanie do Ciebie

Czy **D1–D9** wyżej akceptujesz? Punkt D7 (bebbo gcc vs vbcc) i ewentualnie D2 (tani dźwięk
jako pierwsza wersja) to jedyne, które mogą być dyskusyjne; reszta to konsekwencje analizy.

Po Twoim „OK D1–D9" zamykam fazę 0 i ruszam z fazą 1 (wzorzec: MAME + Lua, disassembly
z vasm, generator bazy wiedzy `game/` z Ghidry).

## Następne kroki (plan)

### Reszta fazy 1

- **1.4 (dokończenie)** – skrypt Ghidry eksportujący cały ROM do `.s` w składni vasm:
  - normalizacja operandów (regexy: `A[0-6]`→`a[0-6]`, `D[0-7][bwl]?`→`d[0-7]`,
    `{D5 D6 D7}`→`d5/d6/d7`, usunięcie spacji po przecinkach),
  - etykiety `L_xxxxxx:` przy każdym adresie-celu Bcc/BSR/JMP/JSR,
  - dane poza funkcjami jako `dc.b`,
  - weryfikacja SHA-1 po vasm.
- **1.5** – z disassembly + bazy wiedzy `game/`: powstaje pierwszy `tools/usbuild`
  (budowniczy), który czyta ROM gracza, nakłada łatki sprzętowe (podmiana `jsr $1135A`
  → `jsr hal_sound_api`), relokuje abs.w → abs.l (bo abs.w 2 B nie pomieści 32-bit adresu
  w Fast RAM 060), i daje hunk Amigi.

### Faza 3.2 – obraz 8-bit CLUT (reguła D3) – ZROBIONE 2026-11-29 (noc)

**Kluczowa lekcja:** zwykłe `OpenScreenTags`+`SA_Depth=8` **działa na prawdziwej Amidze**,
ale WinUAE Picasso96 ma bug i LoadRGB32 nie wpływa na paletę. Rozwiązanie:
**`p96OpenScreenTags`+`P96SA_Depth=8`** (wzorzec z AmiWargus `port/amiga/sdl/amiga_video.c`
linia 349) działa wszędzie.

Zrealizowane w `main_amiga.c`:
- `OpenLibrary("Picasso96API.library", 2)` – wymagane
- `p96BestModeIDTags(P96BIDTAG_NominalWidth/Height/Depth)` → modeID
- `p96OpenScreenTags(P96SA_DisplayID, modeID, P96SA_Depth, 8, P96SA_Quiet, P96SA_ShowTitle)`
- `LoadRGB32(&screen->ViewPort, palette_table)` – paleta
- `WriteChunkyPixels(win->RPort, 0, 0, w-1, h-1, indexed, w)` – natywny chunky blit
- Fallback ARGB okno na Workbench gdy p96 niedostępne

Konwersja ARGB w ogóle pominięta dla CLUT. Zysk Amiga 1: **blit 10 ms → 2.5 ms**,
**fps 14.5 → 19.0** (dalej Musashi 30 ms = 33 fps teoretyczny limit).

**Zastrzeżenia (do sprawdzenia przez użytkownika rano):**
- Kolory 17-19 CRAM → piksel myszy (reguła PORTING_PLAN). Gra może mieć te kolory,
  mogą się zmieniać przy ruchu myszy. Rozwiązanie: offset palety MD (np. kolory
  gry na indeksach 32-95) albo ukryć wskaźnik (SetPointer z pustym spritem).
- Zrzut AmiAgent `shot` na ekranie 8-bit pokazuje fałszywe kolory – ocena
  wizualna przez użytkownika.

### Ryzyka sposobu C do uwzględnienia w `usbuild` (wskazówki koordynatora, 28.11.2026)

**R1. Zmiana długości instrukcji przy abs.w → abs.l.**
Każda konwersja `abs.w` (2 B EA) → `abs.l` (4 B EA) rozszerza instrukcję o 2 B, przesuwając
cały kod za nią. Trzeba:
- tabela offsetów `orig → nowy`
- przeliczenie wszystkich `Bcc`, `BSR`, `DBcc`, `d16(PC)`, tablic skoków, `JSR/JMP` abs.l
  w ROM-ie – targety również się mogły przesunąć
- gdy pojedyncza relokacja pcha się poza zasięg short-Bcc (`±128`), konwersja Bcc.B → Bcc.W

Alternatywa: zostawić `abs.w` w miejscu i obsłużyć adres `$FFFFxxxx` (po rozszerzeniu znaku)
przez pułapkę lub trampolinę `jsr` do stuba. Dla user-space AmigaOS nie-trywialne; priorytet
zostaje wariant z tabelą offsetów.

**R2. Wskaźniki w DANYCH.**
Skanery instrukcji NIE widzą tablic adresów w danych (tablice funkcji dyspozytora, skryptów,
offsetów grafik). Przy relokacji kodu te wskaźniki trzymają stare offsety – potrzebny osobny
eksport z Ghidry: `References from DATA to ROM`. Każdy wskaźnik wymaga aktualizacji.

**R3. Pokrycie kodu z analizy statycznej.**
2% ROM-u jako kod = 11144 instrukcji (z `game/codemap.txt`) to wynik pasywnej analizy Ghidry.
Kod osiągany tylko przez tablice skoków lub obliczane cele mógł zostać pominięty. Pomocny
będzie ślad PC z Musashi w czasie faktycznej gry (zbiera wszystkie PC-ty wykonane podczas
intra + menu + misji) – przed relokacją porównać z `codemap.txt` i dodać do niego brakujące
bloki.

Lockstep Musashi vs natywna wersja (2.2f) wyłapie resztę problemów – każda rozbieżność RAM
lub pikseli między wersjami to miejsce, gdzie relokator się myli.

### Skala problemu sposobu C (28.11.2026, z `tools/scan_full.py`)

Na **11 144 instrukcji w ROM-ie** kodu:

| Co | Ilość | Wymaga |
|---|---:|---|
| `abs.w` EA source | 16 | relokacja na `abs.l` (+2 B) |
| `abs.w` EA destination | 270 | relokacja na `abs.l` (+2 B) |
| `abs.l` adres $C00000 (VDP) | 103 | łatka `jsr md_hal_vdp_*` |
| `abs.l` adres $A00000 (Z80 RAM) | 45 | łatka `jsr md_hal_z80_*` |
| `abs.l` adres $A10000-$A1FFFF (I/O) | 6 | łatka HAL |
| `MOVE from SR` / `MOVE #imm,SR` | 103 | zastąpienie (068010+ uprzywilejowane) |
| `MOVEP` / `STOP` / `TAS` | 0 / 0 / 0 | brak problemu |
| `JSR/JMP abs.l` do ROM | 71 | relokacja na nowy adres bazy ROM |

**Łącznie ~614 miejsc do zmiany** (~5.4% instrukcji). Nie 90%, jak zakładałem – reszta kodu MD działa na 68060 wprost.

**Konsekwencje dla usbuild:**
- 286 abs.w → abs.l rozszerza kod o ~572 B (0.3% ROM-u).
- Wszystkie Bcc/BSR z displacement muszą zostać przeliczone po relokacji (tabela offsetów).
- Łatki `jsr md_hal_*` zajmują 6 B każda vs oryginalne 4-8 B – też możliwe zmiany rozmiaru.

### Faza 2.2 – sposób C: kod gry natywnie na 68060 (`usbuild`)

Decyzja użytkownika 28.11.2026. Zamiast Musashi (podwójna emulacja → ~8 fps), gra chodzi
na 68060 WPROST, z łatkami sprzętowymi + relokacją abs.w → abs.l. Narzędzie: `tools/usbuild`.

**Dlaczego gra 68000 nie uruchomi się na 68060 bez przebudowy:**
- `abs.w` adresuje `$FFFF8000-$FFFFFFFF` (znakowe rozszerzenie 16-bit), MD trzyma tam RAM;
  na 68060 z 32-bit szyną to już pamięć, ale NIE w tym samym miejscu, co nasza Fast RAM.
- Instrukcje uprzywilejowane od 68010: `MOVE from SR`, `MOVE #imm,SR` (gra w user mode na 060).
- `MOVEP` – na 060 pułapka `68060.library` (koszt).
- `STOP` – w user mode nielegalna.
- Dostępy do sprzętu MD (`$C00000`, `$A00000`, `$A10000`, `$A11100`) – nie istnieją na Amidze.

**Plan kroków 2.2 (do akceptacji na końcu, każdy weryfikowalny):**

| Krok | Opis | Weryfikacja | Status |
|---|---|---|---|
| 2.2a | Baza wiedzy `game/` z Ghidry: eksport mapy code/data dla całego ROM-u (adresy instrukcji + rozmiary, obszary danych). Pozwala usbuild wiedzieć, które bajty to kod | liczba zdekodowanych instrukcji vs raw; porównanie z listą funkcji Ghidry | ⏳ |
| 2.2b | Relokator binarny – test PoC na kilku instrukcjach: wykryj abs.w do `$FFFF8xxx`, zamień na abs.l do nowej bazy RAM (np. `$01000000`). Skutek zmiany długości instrukcji: przesunięcie wszystkich dalszych adresów. Trzymać tabelę offsetów oryginalny→nowy | małe PoC: 1 funkcja z abs.w, wynik vs ręczna zmiana | ⏳ |
| 2.2c | Lista łatek sprzętowych w `game/patches/`: miejsca z `MOVE from SR`, `MOVE #imm,SR`, `STOP`, `MOVEP`, oraz wszystkie dostępy do sprzętu MD (`$C00000`, `$A00000`, `$A10000-$A11200`, `$A14000`). Dla każdej: reguła podmiany | wygenerowanie z `game/analysis/*.txt` + weryfikacja w Ghidrze | ⏳ |
| 2.2d | `tools/usbuild` – pierwsza wersja: ROM + baza + łatki → hunk Amigi. Kod gry trafia w Fast RAM; RAM gry w nowej bazie; dostępy do sprzętu → `jsr md_hal_*` | SHA-1 wyjścia stabilna; porównanie z nową wersją | 🟡 PoC v3 w `tools/usbuild/relocator.py`. Relokacje: 1 abs.w src, 0 abs.w dst (po poprawkach LEA/PEA), 255 Bcc.B→Bcc.W, 2133 Bcc.W, 169 DBcc, 71 JSR/JMP abs.l, 7 d16(PC) displacement. Rozmiar: +536 B. **Łatka ROM checksum** przez `patch_rom.py` (`$1FF0D4: moveq #0,D0; rts` zastępuje 2 kB checksum loop). **Lockstep: trace nie crashuje przez 100 000 instrukcji single-step**, gra wchodzi w pętlę ~$1212X (prawdopodobnie Z80 wait). Vector relocation okazał się problematyczny – odłożone. Pełne uruchomienie do intro wymaga: (a) pełnego pokrycia PC z gameplay (play_script na wejściu w misję), (b) iteracyjnego debugowania dalszych problemów. |
| 2.2d1 | Pokrycie kodu z PC trace (dynamic) | 716 unikalnych PC w 5M kroków vs codemap | 🟡 `US_PC_SET_FILE` w main.c zbiera PC. **157/716 (22%) PC Ghidra pominęła** – kod w regionach DATA, osiągany dynamicznie (tablice skoków, obliczane cele). Pierwszy brakujący: $690 (gra robi tam `beq.w`). |
| 2.2d2 | Pułapka w relokatorze + Ghidra reanalysis | Wszystkie Bcc/JSR targety w CODE; log w `missing_targets.txt` | 🟡 Pułapka w `relocator.py` (sprawdzenie targetu przeciw `code_insn_starts`). `ReanalyzeMissing.py` dla Ghidry: **4 iteracje → codemap +161 instrukcji** (11144→11305). Pozostało 10 statycznych + 17 dynamicznych PC-targetów nierozpoznanych – Ghidra je odrzuca (konkretny przypadek: `$68E` zawiera `4EF9 001FF0D4` = `JMP $1FF0D4.l` 6 B, ale Ghidra traktuje jako DATA bo poprzednie wyrównanie). Potrzebuje ręcznego `set_code(0x68E)` i powtórzenia cyklu. |
| 2.2e | `md_amiga/` – HAL dla natywnego kodu: zamiast md_read*/md_write* zgodne z Musashi, odrębne funkcje `md_hal_vdp_write16(addr, value)` itd., wywoływane z kodu gry przez relokowany `jsr` | pierwsze uruchomienie na PC (test-engine) i Amidze | ⏳ |
| 2.2f | **Tryb porównania z Musashi** (wymóg koordynatora): na PC uruchamiać OBIE wersje równolegle, na każdym VBlanku zrzucać 68k RAM i obraz, porównać piksel-w-piksel z Musashi-wersją. Różnica = regresja. Logika w `tools/lockstep.py` | 0 różnic w pierwszych 300 klatkach | ⏳ |
| 2.2g | Natywna wersja na Amidze 1 (Warp 1260 Extreme 100 MHz): pomiar fps vs Musashi (~8 fps). Cel MVP: co najmniej 30 fps bez optymalizacji | pomiar przez tytuł okna i stoper | ⏳ |

**Kolejność wykonania w ciągu najbliższej sesji:** 3.2 (obraz 8-bit CLUT) najpierw – jest szybka i działa z obecnym Musashi-portem, daje pomiar poprawy. Potem 2.2a–2.2b (baza wiedzy + PoC relokatora), reszta 2.2 stopniowo.

### Faza 4 – optymalizacja (po 2.2g)

Renderer w asm 68k, cache kafelków, pominięcie klatek, AHI z pierścieniem buforów – zgodnie
z `PORTING_PLAN` faza 4.

## Podsumowanie nocnej sesji 28/29 listopada 2026

**Cel:** Urban Strike grywalne na Amidze RTG (prośba użytkownika, praca do 6:00).

**Rezultat:** fps na Amidze 1 Warp 1260 Extreme 100 MHz: **5.98 → 19.0** (**3.18× zysku**).

**Co zrobione:**
1. ✅ Pomiar podziału klatki (`ReadEClock`) – wskazał że renderer, nie Musashi, jest wąskim gardłem.
2. ✅ Renderer per-cell loop + single-pass: 118 ms → 20 ms.
3. ✅ Check-render piksel-w-piksel: **0 różnic na 21.5M pikseli** przez 300 klatek – szybki renderer jest bitowo identyczny z wzorcowym (intro/tytuł).
4. ✅ 8-bit CLUT przez **p96OpenScreenTags** (AmiWargus wzorzec; zwykły OpenScreenTags+SA_Depth psuł się na WinUAE P96). Blit 10 ms → 2.5 ms. Konwersja ARGB pominięta.
5. ✅ Sposób C (2.2d): ForceCodeAtMissing dodał 219 instrukcji do codemap; patch_codemap.py dla $690-$6A0; patch_rom.py dla ROM checksum override. Lockstep z Musashi.

**Co zostało/do sprawdzenia rano:**
- 🟡 Sposób C regresja po dodaniu/usunięciu vector relocation – gra już nie startuje po patch_rom. Wymaga osobnej sesji.
- 🟡 Kolory CLUT 17-19 mogą się zmieniać przy ruchu myszy Intuition – `SetPointer` z pustym spritem lub offset palety (reguła PORTING_PLAN).
- 🟡 Sprite priority/window plane dla gameplay – single-pass pomija priority. Dodaj opcję `FULLRENDER=1` dla 6-pass gdy sprite-overlap-y.
- 🟡 Check-render dla gameplay (po napisaniu play_script na wejście w misję).

**Finalna binarka:** `port/amiga/build/UrbanStrike` (~688 KB), zdeployowana w `WorkSD:Games/UrbanStrike-test/UrbanStrike` na Amidze 1. **17.7 fps** (fix kolorów 17-19: translacja indeksów + ominięcie w LoadRGB32; koszt ~2 ms per klatka vs raw 19.0 fps).

## Wnioski z fazy 0.6 (Ghidra, 2026-11-28)

Skrypt `tools/ghidra_scripts/AnalyzeHardwareAccess.py` wyeksportował:
`game/analysis/vblank_handler.txt`, `hv_counter_refs.txt`, `vblank_wait_candidates.txt`,
`z80_control.txt`, `z80_ram_writes.txt`.

### Procedura VBlank `$7D30` (72 B)

Czysta, krótka:

1. Jeśli `($FF2EFC).l != 0` – czytaj z niej listę zadań `{word id, long arg1, long arg2}`
   zakończoną wordem 0. Dla każdego wołaj `bsr $A5F6` (dispatcher komend VDP/DMA).
2. Wyzeruj `($FF2EFC).l`.
3. **Zwiększ licznik klatek `($FF2EF8).l += 1`**.
4. `jmp ($FF2F00).l` – ogon do rozszerzonego handlera w RAM (różne stany gry
   patchują go dynamicznie).

HBlank, Lx autovec, spurious – wszystkie wskazują na `$80`, gdzie leży samo `RTE`.
Tylko VBlank robi cokolwiek.

**Co z tego wynika dla HAL-u Amigi:**
- HAL ma liczyć klatki (`frame_counter += 1` co 20 ms w PAL).
- Przy wywołaniu kooperacyjnym (patrz niżej) HAL wykonuje korpus VBlank: przechodzi listę
  zadań z `$FF2EFC`, wykonuje transfery VDP w naszym rendererze, zwiększa licznik,
  woła tail-handler z `$FF2F00`.
- Transfery do VDP z dispatchera `$A5F6` są ponad listą blitów do zrealizowania w naszym
  VRAM-ie karty.

### Pętla czekania na VBlank – `$7D1E`

Jedna procedura, lustrzane kopie w `$887D1E` i `$907D1E` (mirror ROM-u 32X):

```
$7D1E  ext.l   D0              ; D0 = ile klatek czekać (word → long)
$7D20  add.l   ($FF2EF8).l,D0  ; target = current + D0
$7D26  cmp.l   ($FF2EF8).l,D0  ; póki current < target...
$7D2C  bge.b   $7D26           ; ...spinlock
$7D2E  rts
```

W HAL-u Amigi zastąpienie banalne: `hal_wait_frames(D0.w)` czeka na `timer.device` tyle ramek,
ile trzeba. Wewnątrz HAL powinien **wywołać korpus VBlank raz na ramkę** (patrz wyżej) – to jest
„wywołanie kooperacyjne". Do budowniczego trafia jedna łatka sprzętowa, relokacja załatwia lustra.

### Licznik HV `$C00008`

**10 odwołań, wszystkie jako DATA, zero w kodzie.** Surowe trafienia w grafice i tablicach.
**Gra NIGDY nie czyta HV counter.**

**Wniosek:** nie ma efektów mid-klatka zależnych od pozycji wiązki.
Renderer VDP na Amidze może **składać całą klatkę naraz** (największy zysk fazy 4).

### Z80 bus control (`$A11100`, `$A11200`)

41 odwołań do BUSREQ (`$A11100`), kilkanaście do RESET (`$A11200`). Dwa wzorce:

1. Standard busreq:
   ```
   move.w #$100,$A11100      ; request
   btst.b #$0,$A11100        ; spin until granted
   bne.b  $-
   ... writes to Z80 RAM ...
   move.w #$0,$A11100        ; release
   ```
2. Reset cycle (w procedurze startowej dźwięku, `FUN_1135A`): busreq, assert reset, deassert
   reset, release, odczekaj ~500 cykli (`dbf #$1F4`).

HAL: `hal_z80_busreq()` od razu „grant", `hal_z80_busrel()`, `hal_z80_reset(bool)` powiadamia
emulację dźwięku, reset na początku i po wgraniu sterownika.

### Zapisy do Z80 RAM

Najczęściej używana procedura: **`FUN_1200E`** – „send_sound_command" – zapisuje do
`$A00100-$A00105` (slot 6-bajtowy) i do flag `$A00005/$A00006`. Również `FUN_11974` (8 zapisów,
inna komenda) i `FUN_12124` (4 zapisy, prostszy wariant).

**Podsumowanie protokołu (do uzupełnienia w 0.7, w emulatorze):**
- `$A00100` – ID komendy (bajt)
- `$A00101-$A00105` – parametry (do 5 bajtów)
- `$A00005-$A00006` – flaga „komenda gotowa" (prawdopodobnie).

Odczyty licznika klatek `$FF2EF8` poza VBlankiem – tylko w pętli czekania `$7D1E` (+ 2 lustra).
Nic poza tym nie czyta licznika → to czysty semafor VBlank, nic więcej na nim nie wisi.

## Decyzje (chronologicznie)

- **2026-11-28** – nazwa gry „Urban Strike”, klucz WARP HUB `urbanstrike`.
- **2026-11-28** – ROM w `private/rom/`, `.gitignore` z `private/`; cała szuflada
  `UrbanStrike/` i tak jest ignorowana przez repo‑rodzic `AmigaGAMES/`.
- **2026-11-28** – Ghidra 11.0.1 + `ghidra_sega_ldr` v2.3 jako disassembler. Projekt headless
  w `private/ghidra/projects/UrbanStrike/`. JDK 21 (Adoptium Temurin).
- **2026-11-28** – **renderer VDP może rysować całą klatkę naraz** (gra nie czyta HV counter).
- **2026-11-28** – zaakceptowane D1–D9 (koniec fazy 0, zgoda użytkownika):
  D1 budowniczy `tools/usbuild`;
  D2 dźwięk tani najpierw, wierny po pomiarze;
  D3 ekran 8-bit CLUT;
  D4 renderer całoklatkowy;
  D5 VBlank kooperacyjny 50 Hz PAL przez `timer.device`;
  D6 klawisze Z/X/C + P + Esc + F10;
  D7 bebbo gcc `-mtune=68060`;
  D8 „Urban Strike" / `urbanstrike`, pliki `_release*.txt` bez `.info`;
  D9 Amiga 2 główna, Amiga 1 weryfikacja, pomiary na prawdziwym 060.

## Wnioski z fazy 0.7 (Ghidra, 2026-11-28)

### Dyspozytor API dźwięku `$1135A`

Jeden punkt wejścia dla wszystkich usług dźwiękowych. `D0.w` = numer funkcji (0–14).
Rozkład 69 wywołań (bez luster `$88xxxx`/`$90xxxx` – ta sama lista):

| D0 | Call-sites | Prawdopodobna funkcja |
|---|---:|---|
| 0 | 1 | **load_driver** (kopia Z80 kodu do `$A00000`) |
| 1 | 1 | mark init done (zapis `$1234` do `$FFFE00` – flaga „zainicjowane") |
| 4 | 9 | stop / pause |
| 5 | 6 | resume / play |
| 6 | 1 | load_data (dodatkowe tabele) |
| 7 | 4 | send_raw_cmd (bezpośrednio do slotu Z80 `$A00100`) |
| 9 | 3 | ? |
| **$A (10)** | **21** | **play_sfx** – zdecydowanie najczęstsze |
| $D (13) | 9 | play_music |
| $E (14) | 9 | fade / change |
| $F (15) | 3 | ? |

Znaczenia D0 = 9 i $F ustalimy w fazie 1 (MAME / BlastEm z Lua, nagranie wywołań w czasie
gry). Numery konkretnych utworów / SFX (parametr `D1`) – tak samo.

### Sterownik Z80 w ROM-ie

- Adres w ROM: **`$0001219C`**, długość **7011 bajtów**.
- Pierwszy bajt `$C3` = Z80 `JP nnnn`; walidowany w `FUN_1135A` (`cmp.b #$C3,(A0)`).
- Brak sygnatury znanego silnika (EA GEMS, SMPS, XGM) – **własny sterownik Granite Bay / EA**
  zrobiony specjalnie dla Strike'a.
- Szczegóły: `game/analysis/z80_driver.md`.

### Pozostałe zapisy do Z80 RAM

- `FUN_1200E` (`send_sound_command`) wywoływane **tylko z dyspozytora** (jeden odnośnik,
  `$113C8`, bra `$1200E`). Czyli cały ruch 68k → Z80 przechodzi przez `$1135A`.
- Pozostałe procedury (`FUN_11974`, `FUN_12124`, `FUN_1216E` itd.) to warianty komend
  używane wewnętrznie w dyspozytorze.

### Co to znaczy dla portu

HAL podmienia **wyłącznie `FUN_1135A`** (budowniczy wstawi tam `jsr hal_sound_api`).
Cała reszta kodu dźwięku, Z80, tablic komend, slotu `$A00100-$A00105` – znika.

- **Wariant tani (domyślny):** `hal_sound_api(D0, D1, A0, D2, D3, D4)` tłumaczy numery
  komend na wywołania `audio.device`/AHI (Paula). Próbki SFX i MOD-y przygotowane
  wcześniej.
- **Wariant wierny (opcjonalny, po pomiarze na 060):** emulacja Z80 + YM2612 + PSG.
  W fazie 4 porównamy koszt.

HAL słuchać będzie `D0 = $A (play_sfx)` i `D0 = $D (play_music)` jako najważniejsze
komendy.

## Poprawki `md/` z portu Contry (1.12.2026, koordynator WARP HUB)

Wzorzec: Contra `45d453c`, `abc7dd5` (to samo w RoboCop vs Terminator `bf38b8a`).

- **Maska przezroczystości 7-bitowa** w `cell_row_msk()` i `ac_merge8()` (`md/vdp_render.c`): dopisane
  `| (v >> 6)` dla obu połówek. Na Amidze kolory 17–19 idą na pióra 64–66 (`md_render_index_lut`), a stara
  maska liczyła tylko bity 0–5, więc piksel pióra 64 był nakładany OR-em na to, co pod spodem (np. 64 | 6 = 70,
  zły kolor). Pióra 65 i 66 maska łapała przez bity 0–1.
  Sprawdzenie na PC z LUT-em jak na Amidze (`US_LUT1719=1`) i `US_CHECK_RENDER=1`, 4500 klatek, skrypty
  `tools/autopad/flight1.txt`, `foot1.txt`, `options.txt` (menu, ekran WATCHCOM, lot w misji 1):

  | | flight1 | foot1 | options |
  |---|---|---|---|
  | stara maska | 103 018 różnych pikseli, od klatki 626 | 22 198, od 626 | 236 261, od 626 |
  | nowa maska | **0** | **0** | **0** |

  Klatka 626 to menu główne (napisy z kolorami 17–19 w sprite'ach: szybki 70, wzorcowy 64). **Błąd był więc
  widoczny w Urban Strike na Amidze** (pojedyncze piksele napisów menu i sprite'ów w locie w złym kolorze).
  Bez LUT-u (PC) zrzuty co 250 klatek przed i po: 0 różnych z 36.
  Przy okazji poprawiony sam test: wzorcowy renderer daje plany jako surowe indeksy, ale sprite'y już przez
  LUT (64–66), więc w `main.c` LUT dla wzorcowego tylko dla wartości < 64 (wersja z `& 63` z RoboCopa
  zamieniała sprite'owe 64–66 na 0 i dawała fałszywe różnice w locie).
- **Wypełnianie VRAM przez DMA (R23 tryb 2)** w `md/md.c`: flaga `s_fill_pending` w `vdp_control_write`,
  wypełnienie po pierwszym zapisie do portu danych (kod VRAM), starszy bajt danych pod `addr ^ 1`, krok R15,
  długość R19/R20 (0 = 65536), jak Genesis Plus GX. Licznik `md_dma_fills` (PC wypisuje `[dma]` na końcu),
  `US_NOFILL=1` wyłącza. **Urban Strike tego wypełniania nie używa:** 0 w każdym przebiegu (3 × 4500 klatek:
  menu, opcje, mapa, lot, etap 1). Obraz bez zmian. Etapów pieszo i dalszych kampanii licznik jeszcze nie widział.
- Wersja Amigi (`port/amiga/native/build.ps1`) kompiluje się z obiema poprawkami. Na Amidze nie sprawdzone
  (1.12.2026: Amiga 1 bez połączenia, Amiga 2 zajęta przez Contrę) – do sprawdzenia przy następnym wydaniu:
  menu, napisy „CAMPAIGN”, sprite'y w locie.
- **Wydanie 0.3 (1.12.2026)** z tymi poprawkami: `releases/amiga/UrbanStrike-0.3.zip`, `private/UrbanStrike-0.3-full.zip`
  (0.2 do `private/old/`), `find_rom_bytes` 0 plików z bajtami ROM-u. Bez testu na Amidze (Amiga 1 zajęta przez
  RoboCopa, Amiga 2 niedostępna z PC).

## Zgłoszenia przez wspólny WarpReport (1.12.2026, decyzja użytkownika, `MegaDrive_REPORT.md`)

- Okno zgłoszenia w grze (e-mail, opis, wysyłka z gry) zastąpione wspólnym programem
  `C:\Workprojects\AmigaGAMES\MegaDrive_common\WarpReport\` (README tam; na bazie okna „Napisz do autora”
  WARP HUB 0.23 + wysyłka plików z dawnego `report.c`). Te same wywołanie i program w RoboCopie i Contrze.
- F10: pauza, pliki `user/bugNNN/` jak dotąd, `WBenchToFront()` (ekran RTG), proces „Urban Strike report”
  woła `SystemTags("\"<szuflada gry>WarpReport\" GAME=\"Urban Strike\" VERSION=UrbanStrike-<v> KIND=F10
  SERVER=<REPORTSERVER> FILE <txt> <bmp> <bin>")` synchronicznie; tykacz w tym czasie chodzi w pauzie
  (okienko „THE REPORT WINDOW IS OPEN ON THE WORKBENCH”). Koniec WarpReport (każdy kod) → `ScreenToFront`,
  `ActivateWindow`, koniec pauzy. Brak `WarpReport` w szufladzie → okienko „SAVED AS USER/BUGNNN”.
  Wyjście z gry przy otwartym oknie: Ctrl-C do procesu CLI `WarpReport` i czekanie (do 10 s).
- `report.c` to teraz tylko uruchamianie (bez gniazd); edytor tekstu w grze usunięty.
- Skrypt wydania kopiuje `WarpReport` do szuflady gry (bit E w ZIP-ie, `make_zip.py`); opisy dla graczy
  PL/EN i README opisują okno na Workbenchu.
- **Test na Amidze 2** (A4000 + Warp 7060, AmigaOS 3.2.2.1, 1.12.2026, gra z `RAM:UST`, ekran RTG 8-bit):
  F10 → pliki `bug001` → Workbench na wierzch, okno „Urban Strike: report a bug” z listą trzech plików
  (zrzut). Ctrl-C do WarpReport (rc 5) → ekran gry na wierzch, gra chodzi dalej. Drugie F10 i Ctrl-C do gry
  przy otwartym oknie → okno i gra zamknięte, w `Status` nic nie zostaje. Wysyłka plików `bug001` trybem
  `SEND TEXT="TEST Urban Strike"` → **REPORTED 35**. `Avail FLUSH` przed grą i po (po usunięciu plików
  testowych z RAM:): Chip i Fast **0 B różnicy**.
  Nie sprawdzone (AmiAgent nie ma myszy): przyciski Wyślij / Wyjdź i pisanie w oknie; Esc nie zamyka okna,
  gdy pole tekstowe jest aktywne. WinUAE (OS 3.2): string.gadget 41.16 – stąd wymagana wersja 41 (było 44,
  okno się nie otwierało; teraz przy braku klasy requester z jej nazwą).
- **Powrót ekranu gry po wysłaniu (Amiga 2, 1.12.2026, sprawdzenie po zgłoszeniu z RoboCopa):** ekran CLUT,
  F10 z opcją testową `REPORTTEST=<tekst>` (gra dopisuje do WarpReport `AUTOSEND TEXT=…`: okno otwiera się
  i od razu „klika” Wyślij) → requester „Thank you, the report is sent (number 41)” → Return → okno zamknięte,
  rc 0, z przodu ekran gry (titles, zrzut 320×224, obraz się zmienia). Błąd RoboCopa (warunek `WBENCHSCREEN`
  w `Flags`, tylko `WindowToFront`) tu nie występuje: `bug_poll` woła `ScreenToFront(g_screen)` bez warunku.
  `Avail FLUSH` przed i po: 0 B różnicy.

## Okno startowe zamyka się po „Graj” (1.12.2026, decyzja użytkownika dla wszystkich portów Mega Drive)

- Zmienia decyzję z 30.11.2026 (okno czekało w czasie gry z zajętym wskaźnikiem i wracało po grze).
  Teraz `run_game()` w `port/amiga/launcher/launcher.c` uruchamia `UrbanStrikeNative` przez
  `SystemTags(…, SYS_Asynch TRUE)` z osobnymi uchwytami `NIL:` na wejście i wyjście (zamyka je system po
  końcu gry), a launcher po udanym starcie kończy pracę. Brak ROM-u albo nieudany start (rc −1): requester,
  okno zostaje.
- Test bez myszy: `SetEnv UrbanStrikeAutoPlay 1` – launcher od razu robi „Graj” (bez zapisu ustawień).
- **Amiga 2** (A4000 + Warp 7060, OS 3.2.2.1): start launchera jak z ikony (`WBStart`), Play → `titles`:
  ekran gry z przodu, na Workbenchu brak okna launchera; w `Status` tylko proces gry. Po Ctrl-C do gry
  i usunięciu logu `RAM:urbanstrike_native.log`: `Avail FLUSH` **0 B różnicy** (dwa cykle).
  WinUAE pominięte (na PC działała pozostawiona instancja RoboCopa, konflikt AmiAgenta).
  Nie sprawdzone: kliknięcie Play myszą, requester braku ROM-u.
- **Wydanie 0.5 (1.12.2026):** z tą zmianą, `REPORTTEST` w grze i WarpReport z `AUTOSEND`; historia wydań
  także po niemiecku (`UrbanStrike_release_de.txt`, bez ikony – nazwa z `.info` ma 31 znaków).

## Okno startowe: nazwy działań z gry i pole według trybu sterowania (2.12.2026, decyzja użytkownika)

- Lista sterowania pokazuje działania pod nazwami z gry, bez przycisków Segi: PL „Ruch w górę/dół/lewo/prawo”,
  „Działko”, „Rakiety Hydra”, „Pociski Hellfire”, „Mapa i stan misji”, „Pauza”, „Zmiana broni” (EN „Move up…”,
  „Chain gun”, „Hydra rockets”, „Hellfire missiles”, „Map and mission status”, „Pause”, „Next weapon”).
  Znaczenie jak w grze: A działko, B Hydra, C Hellfire, Start mapa i stan misji. Okno nie ma wersji DE.
- Pole obok działania pokazuje, czym je uruchamia wybrany tryb (`field_text()` w `launcher.c`), zmienia się
  z wyborem urządzenia; „Zmień” tylko tam, gdzie da się zmienić:
  - klawiatura: klawisze (zmienne), „Zmiana broni” wyłączona;
  - joystick 1 przycisk / „1 strzał + 2 zmiana”: kierunki „Joystick”, trzy bronie „Przycisk 1” (wybrana broń),
    zmiana broni Spacja (zmienna) albo „Przycisk 2”; mapa i pauza klawiszem (zmienne);
  - „1 Gun + 2 Hellfire/Hydra”: działko „Przycisk 1”, Hydra i Hellfire „Przycisk 2”, zmiana klawiszem;
  - pad CD32: kierunki „Krzyżak”, bronie, mapa, pauza – przyciski pada (zmienne), zmiana broni „-”.
- Szerokość kolumny nazw liczona z czcionki ekranu, okno najwyżej 640 (przy topaz 8 zostaje 400).
  Sprawdzone w WinUAE (OS 3.2, angielski): zrzuty okna we wszystkich pięciu trybach (ustawienia z pliku
  `UrbanStrike.prefs`), wszystko mieści się w oknie. Polskich tekstów na ekranie nie oglądałem (WinUAE
  bez polskiego Locale); są tej samej długości lub krótsze.
- **Poprawka (Amiga 2, 2.12.2026):** zrzut pokazał napis „1 Fire + 2 Change” przy polach trybu „1 Gun +
  2 Hellfire/Hydra”. Start z ustawień był poprawny (WinUAE, 5 trybów); tryb zmieniał się tylko zdarzeniem listy
  urządzenia, które kod przyjmował też przy naciśnięciu (GADGETDOWN) z kodu zdarzenia. Teraz lista urządzenia
  i portu tylko przy GADGETUP, wartość odczytana z gadżetu (`GTCY_Active`). Użytkownik sprawdził na Amidze 2
  (rozwinięcie listy, zmiany trybu) – zgodne. Wydanie 0.6.

## Wspólne poprawki portów MD z BattleTech / SoR2 (3.12.2026, bez wydania)

| Punkt | Dotyczy Urban Strike? | Co zrobione |
|---|---|---|
| 1. `is_md_io()` maskował adres do 24 bitów (BattleTech `9a8a0cb`) | tak – ten sam kod | `bus_fast.c`: tylko adresy z górnym bajtem `$00`/`$FF` są portami MD |
| 2. Ekran RTG wyższy niż 224 linie (BattleTech `c8d245e`) | tak – ekran otwierany na 224 linie | `main_native.c`: wysokość ekranu z `DTAG_DIMS` trybu (gdy 225–256), obraz na środku, pasy piórem 255 (czarny) w `blit_move16` i `WriteChunkyPixels`; gra używa tylko trybu H40 320×224 |
| 3. Rejestry sterujące portów `$A10008–$A1000D` (BattleTech `d5c9c5d`) | tak – `$A10009/B` zwracały TH pada | `md/md.c`: `$A10009/B/D` = ostatnio zapisana wartość (po włączeniu 0), `$A10008/A/C` = 0. Gra przechodzi teraz zimny start; RAM na PC z MAME (klatki 120/300/600): 100 % / 99,83 % / 99,55 % jak przed zmianą – różnią się tylko liczniki klatek (o 3), ustawienia domyślne bez zmian |
| 4. `lines_slow` bez `md_render_pk_forget` | nie – Urban Strike nie ma renderera linia po linii (`vdp_lines.inc`) | – |
| 5. Częstotliwość nagłówka WAV | nie – nagrania z wersji PAL (bez `US_NTSC`), 52 781 Hz poprawne, `snd_convert.py` liczy z 52 781 | – |

Sprawdzenie: PC `US_LUT1719=1 US_CHECK_RENDER=1`, 4500 klatek `flight1`, `foot1`, `options`: 0 różnic.
Amiga 1 (A1200 + Warp 1260, OS 3.2.2.1): ekran CLUT ma tryb 320×240 – obraz na środku, pasy 8 linii u góry
i u dołu czarne (zrzuty: tytuł, menu, intro, lot w misji ze skryptu `flight1`). Wyjście Esc z menu, w `Status`
brak procesu gry, `Avail FLUSH` przed / po: Chip i Fast 0 B różnicy.

## Znane różnice względem oryginału

Jeszcze żadne – gra nie uruchomiona.

## Pomiary wydajności

### Amiga 1 (A1200 + Warp 1260 Extreme, 68060 @ 100 MHz, AmigaOS 3.2.2.1)

| Wersja | Musashi | Renderer | Konw. | Blit | Razem | fps | Zysk |
|---|---:|---:|---:|---:|---:|---:|---:|
| MVP (per-pixel, 6 passes, ARGB okno) | 30 ms | 118 ms | 9 ms | 10 ms | 167 ms | **5.98** | 1.00× |
| + per-cell loop (3.1b) | 30 ms | 28 ms | 9 ms | 10 ms | 77 ms | **12.1** | 2.03× |
| + single-pass (3.1c) | 30 ms | 20 ms | 9 ms | 10 ms | 69 ms | **14.5** | 2.42× |
| **+ p96 8-bit CLUT (3.2)** | 30 ms | 20 ms | 9 ms | **3 ms** | 62 ms | **16.3** | 2.73× |
| **+ pomijam konwersję (3.2b)** | 30 ms | 20 ms | **0 ms** | 2.5 ms | 52.5 ms | **19.0** | **3.18×** |
| **Sposób C natywnie, okno ARGB** (29.11) | **0** (natywnie; ~20 faultów VDP/klatkę × 30 µs) | 19.4 ms | 9.4 ms | 8.6 ms | +4 ms sen tykacza | **24** | – |
| **Sposób C natywnie, ekran CLUT** (29.11) | 0 | 19.4 ms | 4.1 ms (memcmp palety + remap 17–19) | **2.1 ms** | +4 ms | **35** | – |
| + remap 17–19 przez LUT w rendererze | 0 | 19.5 ms (B 9.4, A 9.1) | 0.02 ms | 2.3 ms | | 40 (sufit tykacza) | |
| + tablice 2-pikselowe, plan B bez warunków | 0 | 14.5 ms (B 8.2, A 6.2) | 0.02 | 2.2 | | 48 | |
| + kolejność pasami 8 linii × komórka | 0 | 12.9 ms (B 5.7, A 7.2) | 0.02 | 2.2 | | 49 | |
| + maska przezroczystości z wartości (ALU) | 0 | 11.7 ms (B 5.7, A 5.9) | 0.02 | 2.2 | | 49 | |
| (pasy 8 linii w buforze L1 + memcpy – odrzucone) | 0 | 12.4 ms | | | | | |
| + `cell_row` wymuszone inline (było `jsr` na wiersz) | 0 | 9.3 ms (B 6.1, A 3.2) | 0.03 | 2.2 | | 49 | |
| **+ `move.l` zamiast `memcpy` 4 B** (gcc m68k robił 8 kopii bajtów przez stos) | 0 | **7.1 ms (B 3.9, A 3.2)** | 0.03 | 2.1 | | **49 = 50 Hz** | |

| + priorytety (2 przebiegi: B cały + A-low + S-low, potem B/A/S-high) i sprite'y per komórka | 0 | 8.2 ms (B 4.0, A 3.3, high+S 0.9) | 0.03 | 2.2 | | 49 | |

**Rozgrywka (lot nad bazą, Hawaje), 75 s, Amiga 1:**

| Wersja | faultów/klatkę | koszt faultu | render | VBlanków/s |
|---|---:|---:|---:|---:|
| hook mmu.library (`faultbench`: 100 µs/fault, HAL czy stuby bez różnicy) | 167 | ~100 µs = 17 ms | 8.7 ms | **31** (1547 tyknięć w IPL=7 – gra nie nadąża) |
| **+ szybki handler wektora 2 przed biblioteką** (`bus_fast.c`: dekoder MOVE/TST/CLR/BTST/CMPI/ORI/ANDI/EORI, wykonanie przez md/, PC += długość, RTE) | 167 (382 908 obsłużonych, 0 fallbacków, 0 niezgodności EA) | kilka µs | 8.8 ms | **48** (pominięte 2) |

Check-render na PC ze skryptem wejścia (Start ×5, lot, ogień), 4200 klatek: **0 różnic / 301 M pikseli** – priorytety i sprite'y per komórka zgodne ze wzorcem także w rozgrywce.

**Wolne CPU w rozgrywce (dla dźwięku), Amiga 1, 29.11.2026.** Pomiar procesem prio −5 liczącym
obroty (kalibracja 1 s przed startem gry = 100 %). Pierwszy wynik: **0 % wolnego** – pozór, bo gra
czeka na klatkę pętlą aktywną. Które pętle: serwer przerwania VERTB (`us_vertb_server`) próbkuje PC
przerwanego kodu (ramka 060 `[SR][PC][$006C]` na stosie supervisora), histogram koszyków 32 B:

| Stan | próbek w kodzie gry | gdzie |
|---|---:|---|
| bez łatek | 1513 z 3560 (42 %; tykacz+blit 48 %, handlery 7 %) | **78 % w `$4C6E`**: `bclr #0,$FF0420 ; btst.b #0,($FF0420).l ; beq.b -8` – czeka na flagę „nowa klatka” ustawianą przez VBlank; 14 % w `$2060` (ta sama pętla w innej procedurze) |
| + łatka `$7D26` (`wait N klatek` → `Wait` na sygnał) | bez zmian | używana tylko 6× (ekrany wstępne) |
| **+ łatka 12 pętli flagi `$FF0420`** (wzorzec 10 B → `jsr us_hal_waitflag ; nop ; nop`, HAL: `while(!(flag&1)) Wait(wake)`) | **113 z 3560 (3 %)**; reszta logiki w `$9F80–$A0E0` | **wolne CPU 39 %**; gra+tykacz 61 % = render 8,3 ms + blit 2,2 ms (52 %) + logika gry ~9 % |

Tykacz sygnalizuje naraz wyjątek VBlank i sygnał „wake”; Exec najpierw wykonuje wyjątek (procedura
VBlank gry ustawia flagę), potem `Wait` wraca. 2846 klatek w 58 s = 49/s, 2677 uśpień. Opcja `NOHALWAIT`
przywraca pętle gry. Wniosek: **budżet na dźwięk to ~7,8 ms na klatkę**, a renderer+blit (10,5 ms) to
dalej największa pozycja – następny krok: plan B (mapa, 4 ms) w VRAM karty przewijany blitterem
(pomysł użytkownika 29.11), potem plan A i sprite'y dopisywane do VRAM bez odczytu.

### Dźwięk – wariant „nagrania + Paula” (29–30.11.2026)

Decyzja użytkownika 29.11: nie emulować Z80/YM2612 na Amidze, tylko zgrać dźwięki i grać je
Paulą (AHI jako opcja). Szczegóły protokołu: `game/analysis/sound_api.md`, ogólne wnioski:
`AmigaGAMES/MegaDrive_PORTING.md`, rozdział 5.

| Element | Stan |
|---|---|
| Emulacja wzorcowa PC (`port/pc/md_audio.c`: Z80 Vastar + Nuked-OPN2 + PSG) | ✅ po 3 poprawkach 30.11 (Z80 3–4× za wolny, zgubione zapisy YM, przeplot). Intro: obwiednia zgodna z MAME 95 %, z longplayem NTSC 97 %, widmo ±1 dB, DAC ~2800 zapisów/s |
| Nagrania `tools/snd_record.py --engine pc` (lub `mame`) | ✅ 162 = 3 zestawy × (16 utworów + 38 efektów), `private/sounds/v2/` |
| Konwersja `tools/snd_convert.py` | ✅ filtr FIR (resample_poly), każda próbka na pełnych 8 bitach + głośność względna w nagłówku (`USN2`) |
| Amiga `snd_paula.c` | ✅ API `$1135A` → `jmp`, mikser 8 głosów, 14 bitów (kanał hi vol 64 + lo vol 1 na stronę), rejestry Pauli + przerwanie AUD0 (audio.device CMD_WRITE i AHI na Amidze 1 bez dźwięku) |
| Test Amiga 1, 30.11 nocą | ✅ zrzut buforów Pauli (`SNDDUMP`) = nagranie (korelacja 1,000), 0 braków próbek w 30 s intra, wolne CPU na tytule 28 % |
| Otwarte | wirnik (komendy `fn 10` co klatkę, `tools/snd_rotor.py` gotowy), muzyka misji z zestawu 2 nie wgrana (paczka 27 MB: 5 utworów + 114 efektów), odsłuch użytkownika, NTSC jako opcja |

Wszystkie wiersze renderera: ekran tytułowy bez klawisza, 30 s, `[stats]` z każdej klatki; każda zmiana sprawdzona na PC `US_CHECK_RENDER=1` 1200 klatek: **0 różnic / 86 M pikseli** (szybki renderer bitowo zgodny z wolnym wzorcem 6-przebiegowym). Lekcje: na 060 liczy się liczba dostępów do pamięci, nie arytmetyka; zawsze obejrzeć asm z gcc (`-S`) dla gorącej pętli – dwie z trzech największych strat to kod wygenerowany (brak inline, `memcpy` 4 B jako kopie bajtowe).

Dane: `ReadEClock` co 16. klatkę, średnio po 60 s uruchomienia. ⚠ `scale=1` (okno 320×224) nie dał zysku vs scale=2 (Picasso96 blit scalowania jest darmowy).

Sposób C (`UrbanStrikeNative … bootstart <limit faultów> <ms> NODEAD Z80FLAG CLUT`): `[stats]` z tykacza, każda klatka, 30 s. Tykacz (prio 1) renderuje tylko po obsłużonym VBlanku i śpi min. 4 ms na obrót – sen 1 ms zagłodził grę (prio 0) do 4% CPU (0 VBlanków w 30 s). Do 50 kl./s brakuje ~10 ms: renderer 19.4 ms + remap 4 ms – faza 4.

**Wnioski:**
- **Musashi stała ~30 ms = 33 fps teoretyczny max** nawet bez renderera. **Sposób C jest konieczny dla ≥30 fps grywalności.**
- Renderer: 118 → 20 ms (**6× szybszy**) przez per-cell + single-pass.
- 8-bit CLUT przez `p96OpenScreenTags` (AmiWargus wzorzec) + `LoadRGB32` + `WriteChunkyPixels`: blit 10 → 2.5 ms, konwersja ARGB w ogóle pominięta.
- Zwykły `OpenScreenTags` z `SA_Depth=8` **nie działa poprawnie na WinUAE P96** (LoadRGB32 bez efektu). `p96OpenScreenTags` działa na WinUAE **i** na prawdziwej Amidze.

### WinUAE (pomocniczo)

| Wersja | fps |
|---|---:|
| MVP | 5.5 |
| Per-cell + single-pass | ~15 |

## Zgodność sumy ROM-a z No-Intro

- Nazwa „Urban Strike (USA, Europe)” zgadza się z konwencją nazewniczą No-Intro (potwierdzone
  w sieciowych katalogach wskazujących na wpis No-Intro „Urban Strike (UE) [!]”).
- Wewnętrzna suma nagłówkowa `$DCCC` **zgodna** (policzona = zapisana).
- Potwierdzenie samej pary CRC32 `CF690A75` / SHA-1 `897a8f6a…` z oficjalnego DAT-u
  „Sega - Mega Drive - Genesis” wymaga pobrania pliku DAT z `datomatic.no-intro.org`
  (strona wymaga logowania i captchy) – **do zrobienia przez użytkownika** albo przez
  porównanie z innym własnym dump'em.
