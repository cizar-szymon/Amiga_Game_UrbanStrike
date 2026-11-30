# Krok 3 – przełomowe odkrycie: relokator jest niepotrzebny

Data: 29.11.2026

## Odkrycie

Dla Urban Strike **kod 68000 może być wykonywany byte-for-byte na 68060** bez żadnej
transformacji (poza patchem checksum $1FF0D4).

### Dowód: lockstep milion kroków identyczne

Przygotowanie:
```
cp private/rom/urbanstrike.md port/pc/build/usbuild/urbanstrike_noreloc.bin
# Patch moveq #0,D0; rts na $1FF0D4 (short-circuit ROM checksum)
# Identity offset_map (orig=new dla każdego bajtu)
```

Uruchomienie lockstepu oryg vs noreloc po 1 000 000 instrukcji:
> **Brak REALNYCH różnic w zakresie porównania – ślady identyczne.**

## Dlaczego relokacja była niepotrzebna

### abs.w source (16 instancji)

Wszystkie są `JSR $XXXX.W` z celami $0-$7FFF (positive 16-bit, sign-extend do tej samej wartości na 68000 i 68060):

```
$00192C: jsr $1278.w     $00001278
$005D06: jsr $079C.w     $0000079C
$006F6A: jsr $0BEC.w     $00000BEC
...
$010804: jsr $54BA.w     $000054BA
```

Na obu procesorach: `PC = sign_extend_16_to_32($XXXX)` = tę samą wartość. Instrukcja działa identycznie.

### Bcc.B (264 instancji)

Branch offset 8-bit pozwala skakać ±127 bajtów. **Jeśli kod się nie przesuwa (offsety stałe), wszystkie Bcc.B działają.** Promocja Bcc.B → Bcc.W była POTRZEBNA tylko dlatego, że inne relokacje przesuwały cele – samo z siebie nie wymagała.

### MOVE from SR, MOVEP, STOP

- `MOVE from SR` uprzywilejowany od 68010+ – gra chodzi w supervisor mode (S bit set), więc działa
- `MOVEP` – przechwytywany przez `68060.library`, działa (wolno, ale rzadko używany)
- `STOP` – nieużywany w Urban Strike (0 instancji, potwierdzone w Kroku 4a)

### Interrupt stack frame

Nieużywane – model kooperacyjny (Krok 4) wprowadza fake IRQ frame ręcznie, więc format 68000 (6 bajtów: SR word + PC long) jest wymuszony.

## Nowa architektura sposobu C (uproszczona)

```
                    Amiga 1 (A1200 + Warp 1260, 68060)
┌────────────────────────────────────────────────────────┐
│ main_amiga.c                                           │
│  ├── alokuj Fast RAM 2 MB dla ROM-u                    │
│  ├── alokuj Fast RAM 64 KB dla game RAM                │
│  ├── wczytaj ROM, zapatchuj checksum $1FF0D4           │
│  ├── zainstaluj HAL trap handlers:                     │
│  │    – $A00000-$AFFFFF (Z80, pady, kontrola I/O)      │
│  │    – $C00000-$C1FFFF (VDP data/ctrl/HV)             │
│  │    – $FF0000-$FFFFFF (game RAM – jeśli MMU)         │
│  ├── timer.device alarm co 20 ms → coop VBlank         │
│  ├── set PC = $200 (reset vector)                      │
│  └── JSR game_entry                                    │
│                                                         │
│ 68060 wykonuje kod gry NATYWNIE od $200                │
│  ├── wywołania JSR/BSR: wszystkie adresy oryginalne    │
│  ├── dostępy do VDP/Z80: trap → HAL emulacja           │
│  ├── dostępy do game RAM: bezpośredni Fast RAM         │
│  └── timer wywołuje $7D30 (VBlank handler) jako JSR    │
└────────────────────────────────────────────────────────┘
```

### Co potrzebne (szkic implementacji)

1. **`load_rom(rom_buf)` w Fast RAM**: alokacja 2 MB, kopia ROM-u, patch $1FF0D4.

2. **Alokacja game RAM** ($FF0000-$FFFFFF, 64 KB) – jedna z dwóch dróg:
   - **MMU setup (ryzykowne, ale szybkie):** zainstaluj mapowanie $00FF0000-$00FFFFFF → Fast RAM. Dostępy gra natywnie, zero overheadu.
   - **Trap handler (prostsze, ale wolniejsze):** bus error handler dla $00FF0000+ → ręczne odczyty/zapisy Fast RAM blob. ~500ns per dostęp = problem w gorących pętlach.

3. **HAL dla VDP/Z80 przez trap:**
   - Bus error handler – klasyfikuje PC + fault address → wywołuje właściwą funkcję HAL
   - Na 68060 bus error jest BARDZO szybki (dziesiątki cykli), ale dostępy do VDP są częste (setki/klatka). W sumie może być akceptowalne (~0.1 ms/klatka na trapy).

4. **Instalacja w main_amiga.c:**
   ```c
   APTR old_bus_handler;
   old_bus_handler = SetHandler(busvec, my_bus_error_handler);
   /* my_bus_error_handler: analiza ssp, SP, fault_addr → emulacja dostępu */
   ```

5. **Entry point:** `game_entry()` ustawia SP (z ROM $0 jeśli tam jest poprawny) i skacze do PC z $4.
   Urban Strike SSP w $0 = $00000000 – gra sama ustawia SP przy $6A0 (`MOVE.L #$00FFFE00, A7`). Więc entry:
   ```asm
   lea rom_base, A0
   jmp (A0, $200)       ; PC = $200 (reset vector w ROM)
   ```

## Co to oznacza dla planu portu

- **usbuild** – tool wciąż przydatny, ale zminimalizowany: tylko patch checksum $1FF0D4. Wszystkie inne relokacje usunięte.
- **Krok 2 (lockstep)** – dalej używamy do weryfikacji, ale głównie do upewnienia się że patch checksum nie psuje innych rzeczy.
- **Krok 4 (coop VBlank)** – ready. Do zaimplementowania na Amidze z timer.device.
- **Główna praca przeniesiona do HAL**: emulacja VDP, Z80 stub, kooperacyjny VBlank.
  
To bliskie tego, co było pierwotnie zaplanowane dla sposobu C w `CLAUDE.md` – „kod gry (68000) wykonuje się natywnie na 68060. Nie emulujemy procesora 68000. Podmieniamy sprzęt Mega Drive (VDP, Z80 z dźwiękiem, pad, rejestry I/O) na warstwę HAL."

Poprzednia droga przez relokator była niepotrzebną komplikacją.

## Następne kroki

1. **Krok 5a:** Zmodyfikować relokator do trybu "no-reloc" (tylko checksum patch). Zaktualizować dokumentację.
2. **Krok 5b:** Zaprojektować HAL trap handler na Amigę:
   - Jakie adresy trap-ować (VDP, Z80, pady)
   - Jak szybko trap działa (zmierzyć na 68060)
   - Czy VBlank handler ($7D30) należy sam emulować, czy wystarczy coop z timera
3. **Krok 5c:** Implementacja w `port/amiga/main_amiga.c` – rozbudować obecny program (Musashi path) o drugą ścieżkę "native 68k + HAL trap".
4. **Krok 5d:** Pierwsze uruchomienie natywne i pomiar: ile fps bez Musashi?
