# Krok 5b – HAL dla natywnego wykonania 68k na 68060

Data: 29.11.2026

## Mapowanie pamięci – wymiar problemu

| Region | Przeznaczenie | Liczba dostępów w kodzie | Strategia |
|---|---|---:|---|
| $000000-$1FFFFF | ROM gry (kod + dane) | – (wykonanie + odczyt) | **MMU remap do Fast RAM** |
| $A00000-$AFFFFF | Z80, pady, kontrola | 72 | **Bus error → HAL** |
| $C00000-$C1FFFF | VDP data/ctrl/HV | 178 | **Bus error → HAL** |
| $FF0000-$FFFFFF | Game RAM (64 KB) | 1500 | **MMU remap do Fast RAM** |

**1500 odwołań do game RAM wyklucza patchowanie w locie** – za dużo instrukcji.
**250 odwołań do sprzętu MD** może być obsłużone przez bus error handler.

## Alokacja pamięci

```
Fast RAM alloc #1 (2 MB):  rom_base      ← byte-for-byte kopia ROM-u + checksum patch
Fast RAM alloc #2 (64 KB): game_ram_base ← inicjalnie wyzerowane

MMU TLB setup:
  virtualne $0-$1FFFFF    → fizyczne rom_base
  virtualne $A00000-$AFFFFF → BUS_ERROR (strona oznaczona trap)
  virtualne $C00000-$C1FFFF → BUS_ERROR
  virtualne $FF0000-$FFFFFF → fizyczne game_ram_base
```

## MMU na 68060 – dwie drogi

### A. `mmu.library` (standardowa, bezpieczna)
- Biblioteka SetiTec / Thomas Richter – dostępna przez Aminet
- API: `AllocMMUContext()`, `SetMMUPage()`, `ActivateMMUContext()`
- Działa pod AmigaOS, obok własnych mapowań OS
- Koszt: dependency na zewnętrzną libkę

### B. Ręczny setup MMU 68060
- Konstrukcja tablicy page table w Fast RAM
- Zapis do rejestru URP (User Root Pointer) / SRP (Supervisor)
- `PFLUSH` – inwalidacja TLB
- Działa niezależnie, ale musi NIE kolidować z mapowaniami AmigaOS
- Ryzyko Guru – jeśli OS nie widzi swojego kodu/stosu, system umiera

**Wybór: A dla pierwszej iteracji.** Jeśli brak `mmu.library`, dokumentacja mówi gdzie wziąć.

## Bus error handler

### Format ramki 68060 access fault (vector 2)

```
SP   + 0: SR word
SP   + 2: PC long (instrukcji która trapnęła)
SP   + 6: format/vector word (XXXX pattern)
SP   + 8: fault address long (co próbowano)
SP   +12: FSLW long (fault status long word)
SP   +16: ... dalsze pola (DBuf, data in/out, instruction)
```

68060 używa format $4 (16-word) dla access fault. Obsługa w assembly dla szybkości.

### Pseudokod handlera

```asm
bus_err_handler:
    movem.l D0-D7/A0-A6,-(SP)      ; save all
    move.l  fault_addr(SP),D0       ; fault address
    move.l  faulting_pc(SP),D1      ; PC
    move.w  fslw(SP),D2             ; access type (read/write, size)
    
    ; dispatch po fault_addr
    cmpi.l  #$C00000,D0
    bcs     not_vdp
    cmpi.l  #$C00020,D0
    bcc     not_vdp
    ; VDP region
    jsr     hal_vdp_access         ; emulate
    bra     done
not_vdp:
    cmpi.l  #$A00000,D0
    bcs     not_z80
    cmpi.l  #$B00000,D0
    bcc     not_z80
    ; Z80/pad region
    jsr     hal_z80_access
    bra     done
not_z80:
    ; prawdziwy bus error – zrzut i zakończenie
    jmp     original_handler
done:
    ; Adjust PC za instrukcją – wymaga długości instrukcji z FSLW
    movem.l (SP)+,D0-D7/A0-A6
    rte
```

### Koszt na 68060 (prognoza, z WarpBench i dokumentacji Motorola)

| Operacja | Cykle 68060 @ 100 MHz |
|---|---:|
| Bus error entry (push 16-word frame) | ~30 cykli |
| Dispatch w HAL | ~50 cykli |
| Emulacja prostego VDP write | ~100 cykli |
| RTE | ~20 cykli |
| **Razem/trap** | **~200 cykli = 2 µs** |

Gra wykonuje ~300 dostępów do sprzętu MD/klatka (szacunek z VDP 178 miejsc w kodzie × ~2 wywołania każde) = 600 µs/klatka.

Budżet klatki PAL 20 ms = 3% na trapy VDP/Z80. Akceptowalne.

## Entry point gry

```c
/* Po setup MMU + alokacji: */
void run_game_native(void)
{
    /* Z ROM header – reset PC z wektora $4 */
    uint32_t reset_pc = *(uint32_t*)(rom_base + 0x4);  /* = $200 */
    
    /* SP – z wektora $0 (ale Urban Strike ma SSP=$0, gra sama ustawi
       SP przy $6A0: MOVE.L #$00FFFE00, A7). Zero problem.*/
    
    /* Skocz do gry przez wyraźny JSR, 68060 wykona natywnie od $200 */
    extern void jump_to_game(uint32_t pc);
    jump_to_game(reset_pc);  /* asm: move.l pc, A0; jmp (A0) */
    
    /* Gra działa. Timer tyka co 20 ms → coop VBlank handler. */
}
```

## Wersja prototype (bez MMU) – dla pierwszej walidacji

**Pre-5c-MMU prototyp:** Zamiast MMU – użyj **in-place relocation** przy ładowaniu ROM-u:

1. Load ROM do Fast RAM at `rom_base`
2. Walk codemap: dla każdej instrukcji z abs.l w zakresie:
   - $0-$1FFFFF (code/data): **dodaj `rom_base` do wartości**
   - $FF0000-$FFFFFF (game RAM): **dodaj (`game_ram_base - $FF0000`)**
   - $A00000+, $C00000+ (sprzęt): **zostaw** (bus error załatwi)
3. abs.w JSR/JMP w zakresie $0-$7FFF: trzeba promować na abs.l + rom_base (code expansion)
   - albo: zostaw, bus error złapie na $0-$7FFF (wykrywalne bo rom_base NIE pokrywa tego)

Problem: **data pointers w ROM tables NIE są patchowane** (nie wiemy które bajty to pointery).
Rozwiązanie: **symulacja MMU przez bus error dla $0-$1FFFFF i $FF0000-$FFFFFF**:
- Każdy dostęp do $0-$1FFFFF (gdy PC już jest w rom_base) → bus error, handler redirectuje
- To masowo za dużo trapów (tysiące/instrukcja dla stacka)

**Wniosek: bez MMU prototyp nie da się ruszyć sensownie.**
**→ Wracamy do mmu.library jako konieczne.**

## Kroki implementacji 5c

1. Pobrać `mmu.library` z Aminet (aminet.net util/sys/MMULib.lha)
2. Instrukcja instalacji na Amidze 2 (Warp 1260 Extreme 100 MHz):
   - Rozpakuj do SYS:Libs
   - Sprawdź: `List SYS:Libs/mmu.library` powinna istnieć
3. Dodaj do `port/amiga/main_amiga.c`:
   - Tryb `NATIVE=1` env (arg)
   - Alokacje Fast RAM (ROM + game RAM)
   - Otworzenie mmu.library
   - Setup kontekstu MMU z mapowaniami
   - Install bus error handler (vector 2, VBR relokowany)
   - JSR do rom_base + $200
4. HAL w `md/hal_amiga_asm.s`:
   - `hal_vdp_access` – emulacja VDP data/ctrl
   - `hal_z80_access` – emulacja Z80 bus request
   - `hal_pad_read` – emulacja odczytu $A10003/5
5. Timer.device alarm 20 ms → SoftInt → coop VBlank (wywołanie handlera $7D30 w kontekście gry)
6. Test – pierwszy boot, oczekiwanie: albo Guru (bug), albo intro leci

## Risk i backup

**Jeśli mmu.library nie działa na Warp 1260 Extreme:**
- Fallback: ręczny setup MMU 68060 (opcja B wyżej)
- Fallback 2: **zostaw Musashi, zoptymalizuj go** (recompile 68060-specific, inline hot ops w asm)

**Jeśli trap handler overhead za duży:**
- Pre-scan ROM do listy znanych instrukcji MD-hardware, pre-patch je na `JSR hal_*` zamiast triggered bus error
- Trade: szybciej runtime, wolniej load, więcej code expansion do zarządzania
