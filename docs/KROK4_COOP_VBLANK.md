# Krok 4 – model kooperacyjny VBlank (sposób C)

Status: **4a + 4b zrobione** (29.11.2026). 4c zaplanowane do uruchomienia po Kroku 3 (klasyfikacja wskaźników).

## 4a – analiza

Urban Strike nie używa `stop #$imm` do czekania na VBlank (2 trafienia w ROM-ie są w danych).
Zamiast tego:

### Handler VBlank w ROM-ie @ $7D30

```asm
$7D30: move.l D0, -(SP)
$7D32: tst.l  ($FF2EFC).L         ; flaga pending-job
$7D38: beq.w  $7D6A               ; jeśli 0 → skok
$7D3C: movem.l D1-D2/A0, -(SP)
$7D40: movea.l ($FF2EFC).L, A0    ; A0 = ptr do kolejki jobów
$7D46: move.w (A0)+, D2           ; D2 = count jobu
$7D48: beq.w  $7D5C                ; jeśli 0 → clear
$7D4C: andi.l #$FFFF, D2
$7D52: move.l (A0)+, D0            ; argumenty
$7D54: move.l (A0)+, D1
$7D56: bsr.w  $A5F6                ; dispatcher job
$7D5A: bra.b  $7D46                ; loop
$7D5C: move.l #0, ($FF2EFC).L      ; clear flagi
$7D66: movem.l (SP)+, D1-D2/A0
$7D6A: addq.l #1, ($FF2EF8).L      ; INKREMENT FRAME COUNTER
$7D70: move.l (SP)+, D0
$7D72: jmp    ($FF2F00).L          ; wywołaj chained user handler
$7D78: rte                         ; nie osiągane główną ścieżką
```

### Chained user handler @ $FF2F00

Gra pisze w RAM dwa longi:
- `move.w #$4EF9, ($FF2F00).L` – kod opcode `JMP abs.l`
- `move.l #user_handler_addr, ($FF2F02).L` – adres docelowy

Tak stworzony `JMP $XXXXXXXX` jest wykonywany przez `JMP ($FF2F00).L` w $7D72. User handler kończy się RTE.

W ROM-ie Urban Strike znalezione **13 miejsc instalacji** chained handlera (wzorzec `23FC XXXXXXXX 00FF2F02`).

### Pętla czekania w grze @ $7D1E

```asm
$7D1E: ext.l  D0                   ; D0.W → D0.L (frames do czekania)
$7D20: add.l  ($FF2EF8).L, D0      ; target = now + D0
$7D26: cmp.l  ($FF2EF8).L, D0      ; jeśli target >= now → loop
$7D2C: bge.b  $7D26
$7D2E: rts
```

**Kluczowe:** gra polluje `$FF2EF8` (licznik klatki). **Wystarczy go inkrementować co 20 ms, żeby spinloop wyszedł i gra ruszyła.**

## 4b – implementacja na PC (zakończona)

W `port/pc/main.c` opcja `US_COOP_VBLANK=1` robi dokładnie to, co trzeba zrobić na Amidze:

```c
if (sp_in_ram && vint_on && irq_mask < 6) {
    uint32_t saved_pc = m68k_get_reg(NULL, M68K_REG_PC);
    /* 68000 ramka: PC (long) + SR (word) */
    sp -= 4; m68k_write_memory_32(sp, saved_pc);
    sp -= 2; m68k_write_memory_16(sp, saved_sr);
    m68k_set_reg(M68K_REG_SP, sp);
    m68k_set_reg(M68K_REG_SR, (saved_sr & 0xF8FF) | 0x2600);  /* S + IRQ6 */
    m68k_set_reg(M68K_REG_PC, vbl_handler_addr);
    /* Wykonuj aż RTE zdejmie ramkę i wróci */
    while (vb_left > 0) {
        m68k_execute(200);
        if (pc == saved_pc) break;
    }
}
```

**Weryfikacja:** oryginalny ROM, 100 klatek w trybie IRQ6 vs coop → **15 bajtów różnicy w 64 KB RAM = 0.023%** (różnice w timing-sensitive stan: RNG, scrolling offsets).

Tryb coop działa BEZ `m68k_set_irq()` – żadnych przerwań Musashi. Pure cooperative handoff.

Opcja `US_VBL_HANDLER=0xADDR` pozwala podać adres handlera (dla ROM-u zrelokowanego gdzie $7D30 jest pod nowym offsetem $7DCC).

## 4c – implementacja na Amidze natywnej (plan)

### Architektura

```
main_amiga.c:
    timer.device alarm co 20 ms
       ↓
    callback: SoftInt (Cause())
       ↓
    SoftInt handler (w kontekście gry):
       push ramki IRQ (SR word + PC long) na stos gry
       PC = vbl_handler_addr (zrelokowany $7D30 → $7DCC lub podobny)
       SR = S + IRQ6 (0x2600)
       return → kod gry kontynuuje od handlera
       handler kończy RTE → zdejmie ramkę → wróci do przerwanego punktu
```

### Co potrzebne

1. **Adres zrelokowanego handlera VBlank** – usbuild zapisuje do pliku (np. `game/vbl_handler.txt`):
   ```
   # orig_addr new_addr
   7D30 7DCC
   ```
   `main_amiga.c` wczytuje i używa.

2. **Stos gry w Fast RAM** – `main_amiga.c` alokuje blok np. 1 MB jako „RAM gry" ($FF0000-$FFFFFF emulowana). SP gry wskazuje w ten blok.

3. **SoftInt callback** (Amiga asm 68k):
   ```asm
   softint_vbl:
       move.l  game_sp,A1       ; A1 = SP gry
       move.l  game_pc,D0       ; PC do uratowania
       move.l  game_sr,D1       ; SR do uratowania
       ; push ramka IRQ
       move.l  D0,-(A1)          ; PC long
       move.w  D1,-(A1)          ; SR word (wait: trzeba word-aligned)
       move.l  A1,game_sp
       move.l  vbl_handler_addr,game_pc
       move.l  #$2600,game_sr    ; supervisor + IRQ6
       rts
   ```
   Uwaga: 68000 push SR jest WORD (2 B) + PC LONG (4 B) = 6 B razem, kolejność w pamięci: `[SR][PC_hi][PC_lo]`.

4. **Nie wywoływać handlera z WŁASNEGO kontekstu Amigi**. Gra musi iść dalej z JEJ stosu / rejestrów. Czyli każde przerwanie zapisuje stan gry do globalu, podmienia go na „wyszedł z handlera", a kiedy gra wraca, przywracamy.

### Alternatywa: prostszy model

Zamiast prawdziwej podmiany PC (co wymaga kontroli rejestrów gry w locie):

- Gra działa w pętli `main_amiga.c`, która:
  1. Uruchamia zrelokowany kod gry porcjami (np. przez emulator typu Musashi, ALE dla **tylko** fragmentu od ostatniego VBlank do następnego)
  2. Co 20 ms: triggered VBlank (push ramki + JSR do handlera)
  3. Powtarza
  
  Ta droga jest HYBRID: natywny 68k dla większości kodu, ale wywołany z pętli zarządzającej.

### Alternatywa 3: pure native + flag

- Zrezygnować z faktycznego push ramki IRQ
- Zmodyfikować handler $7D30 w relokatorze:
  - Zamienić `RTE` na `RTS`
  - Wywoływać handler jako `JSR` z timera
- Chained handler też musi mieć `RTS` zamiast `RTE`. To trudniejsze bo chained handler jest w RAM (gra go pisze), nie w ROM. Rozwiązanie: writer game's chained handler install bytes w relokatorze podmienia `JMP XX; RTE` na `JSR XX; RTS` (jeśli dopasowalne po długości).

Każda z tych dróg wymaga **stabilnego zrelokowanego ROM-u** – ten obecnie wisi na Kroku 2 (`move.l A0,D0; move.b D0, mem` uzależnia flow od niskiego bajtu wskaźnika).

## Następne kroki

1. **Krok 3 (odblokowanie)**: zidentyfikować, do czego gra używa serialized pointer @ $011F94 (BSR do subprocedury $12192). Jeśli to komunikacja z Z80 driver → HAL to filtruje. Jeśli to obliczanie hash/ID → potrzebna lista wskaźników-nie-tłumaczonych.
2. **Krok 4c** po stabilnym zrelokowanym ROM-ie – implementacja w `main_amiga.c` z usbuild dostarczającym `vbl_handler_addr`.
