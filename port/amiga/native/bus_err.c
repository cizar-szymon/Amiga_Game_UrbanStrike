/* Bus error / segmentation fault handler dla sposobu C natywnego.
 *
 * Używa mmu.library AddContextHook (MMUEH_SEGFAULT). Gdy gra dostępuje
 * MAPP_INVALID region ($A00000-$AFFFFF Z80/pad, $C00000-$C1FFFF VDP),
 * hook jest wołany z ExceptionData *. Odczytujemy:
 *   - exd_FaultAddress – co trafiło
 *   - exd_Flags & EXDF_WRITE – odczyt czy zapis
 *   - exd_Data – dane zapisywane (dla write)
 *
 * Dla odczytu: ustawiamy exd_Data na wartość do zwrotu + EXDF_READBACK.
 * Dla zapisu: ustawiamy EXDF_WRITECOMPLETE (zapis był obsłużony).
 *
 * UWAGA: hook działa w kontekście supervisor, interrupty off. Nie wolno
 * wywoływać funkcji systemu (OpenLibrary, printf). Logujemy do bufora RAM,
 * main dumpuje po wyjściu.
 *
 * Status: iteracja 2 – tylko LOG, bez prawdziwej emulacji. Pierwsza
 * próba aktywacji pokaże, które adresy gra atakuje.
 */
#include <stdio.h>
#include <exec/types.h>
#include <mmu/mmubase.h>
#include <mmu/context.h>
#include <mmu/exceptions.h>
#include <mmu/mmutags.h>
#include <proto/mmu.h>
#include "../../../md/md.h"

int g_us_md_hal = 1;     /* opcja NOMDHAL = 0: stare stuby zamiast md/ */

/* --- bufor logu dostępów (32 KB zapisów, nadpisywany) --- */
#define FAULT_LOG_SIZE 8192
struct fault_log_entry {
    ULONG fault_addr;
    ULONG return_pc;
    ULONG data;
    UWORD flags_lo;    /* niższa część exd_Flags – EXDF_WRITE etc */
    UWORD count;       /* dla agregacji */
};
struct fault_log_entry fault_log[FAULT_LOG_SIZE];   /* czytane też przez logger */
volatile ULONG fault_log_count = 0;

extern struct Library *MMUBase;
extern void *g_us_z80ram;
static struct ExceptionHook *g_hook = NULL;

/* --- bootstart watchdog --- */
/* main_native.c ustawia te, zanim wykona skok do $200.
   Hook po przekroczeniu g_us_fault_limit modyfikuje exd_ReturnPC → trampoline. */
volatile ULONG  g_us_fault_limit     = 0;     /* 0 = brak watchdog */
volatile ULONG  g_us_fault_counter   = 0;
volatile ULONG  g_us_exit_trampoline = 0;     /* adres asm trampoline */
volatile ULONG  g_us_exit_fired      = 0;     /* 1 po zmianie exd_ReturnPC */
volatile ULONG  g_us_instr_fault_addr = 0;    /* !=0: wyjście przez fetch z INVALID */
int             g_us_fetch_exit = 0;          /* opcja FETCHEXIT */
int             g_us_trace_each = 0;          /* opcja TRACEFAULT: EXDF_CALL po każdym faulcie */
volatile ULONG  g_us_trace_flush_pc = 0;      /* user-mode rutyna zrzutu śladu (wraca RTS) */
volatile ULONG  g_us_trace_pending = 0;       /* 1 = ten fault jest ponowieniem po zrzucie */
int             g_us_z80_flag   = 0;          /* opcja Z80FLAG: $A0004F=$FF po zwolnieniu Z80 */

/* Prototype asm wrapper (niżej). C handler woła prosta funkcja.
   W asm: a0 = exd, call C handler, return. */
extern void bus_err_asm_entry(void);

/* C handler – wywoływany z asm wrappera. Nie ma dostępu do SysBase,
   ale może używać własnych globali (poza NULL testami – inne taski
   nie powinny tu wchodzić). */
void bus_err_c_handler(struct ExceptionData *exd)
{
    ULONG addr = (ULONG)exd->exd_FaultAddress;
    ULONG flags = exd->exd_Flags;
    ULONG data = exd->exd_Data;
    ULONG pc = (ULONG)exd->exd_ReturnPC;
    int is_write = (flags & EXDF_WRITE) != 0;
    ULONG next = (ULONG)exd->exd_NextFaultAddress;
    ULONG size = (next >= addr) ? (next - addr + 1) : (addr - next + 1);

    /* Ponowienie dostępu po zrzucie śladu (EXDF_CALL wrócił): nie loguj
       drugi raz, obsłuż normalnie. */
    if (g_us_trace_pending) {
        g_us_trace_pending = 0;
    } else {
        /* Log: ring cykliczny (TRACEFAULT czyta liniowo, więc tam bez wrap) */
        if (fault_log_count < FAULT_LOG_SIZE || !g_us_trace_each) {
            ULONG i = fault_log_count & (FAULT_LOG_SIZE - 1);
            fault_log[i].fault_addr = addr;
            fault_log[i].return_pc = pc;
            fault_log[i].data = data;
            fault_log[i].flags_lo = (UWORD)(flags & 0xFFFF);
            fault_log[i].count = 1;
            fault_log_count++;
        }
        /* TRACEFAULT: najpierw zrzut na dysk w user mode, potem retry. */
        if (g_us_trace_each && g_us_trace_flush_pc && !g_us_exit_fired
            && !(flags & EXDF_INSTRUCTION)) {
            g_us_trace_pending = 1;
            exd->exd_ReturnPC = (APTR)g_us_trace_flush_pc;
            exd->exd_Flags |= EXDF_CALL;
            return;
        }
    }

    /* Fetch instrukcji ze strony INVALID = gra skoczyła w dziki adres.
       Thor: dla EXDF_INSTRUCTION nie wolno podać danych – jedyne wyjście
       to EXDF_CALL do naszej funkcji (longjmp). Adres zostaje w logu. */
    if (g_us_fetch_exit && (flags & EXDF_INSTRUCTION) && g_us_exit_trampoline && !g_us_exit_fired) {
        g_us_exit_fired = 1;
        g_us_instr_fault_addr = addr;
        exd->exd_ReturnPC = (APTR)g_us_exit_trampoline;
        exd->exd_Flags |= EXDF_CALL;
        return;
    }

    /* Watchdog: po N faultach biblioteka ma wywołać naszą rutynę w user mode
       przez EXDF_CALL – exd_ReturnPC wskazuje na nią. Rutyna robi
       LeaveMMUContext + longjmp i nie wraca, więc retry fault się nie wydarza.
       Thor dokumentuje że EXDF_CALL NIE wolno łączyć z EXDF_READBACK /
       EXDF_WRITECOMPLETE. (Licznik liczony raz na fault, nie na retry.) */
    if (!g_us_trace_each) g_us_fault_counter++;
    else if (fault_log_count <= FAULT_LOG_SIZE) g_us_fault_counter = fault_log_count;
    if (g_us_fault_limit && g_us_fault_counter >= g_us_fault_limit
        && !g_us_exit_fired && g_us_exit_trampoline) {
        g_us_exit_fired = 1;
        exd->exd_ReturnPC = (APTR)g_us_exit_trampoline;
        exd->exd_Flags |= EXDF_CALL;
        return;
    }

    if (is_write) {
        /* Zapisy do rejestrów MD – na razie wszystkie połykane.
           TODO: $C00000/$C00002 VDP data → stub VDP. */
        /* Emulacja handshake sterownika Z80: gdy 68k zwalnia reset ($A11200
           bit 8 = 1) albo magistralę ($A11100 = 0), "Z80 rusza" i jego
           sterownik ustawia bajt gotowości $A0004F = $FF (tak samo robi
           HAL PC: md.z80_ram[0x4F] = 0xFF). Bez tego gra kręci się w
           $11476 w nieskończoność. */
        if (g_us_z80ram && g_us_z80_flag &&
            ((addr == 0x00A11200 && (data & 0x0100)) ||
             (addr == 0x00A11100 && (data & 0x0100) == 0))) {
            ((volatile UBYTE *)g_us_z80ram)[0x4F] = 0xFF;
        }
        if (g_us_md_hal) {
            /* HAL md/: VDP (rejestry, VRAM/CRAM/VSRAM, DMA z RAM gry przez
               md.ram=gameRAM), pad TH, Z80 ctrl. Czysty C, bez OS – wolno
               w hooku. */
            if (size == 1)      md_write8(addr, data & 0xFF);
            else if (size == 2) md_write16(addr, data & 0xFFFF);
            else                md_write32(addr, data);
        }
        exd->exd_Flags |= EXDF_WRITECOMPLETE;
        return;
    }

    /* Odczyt – zwróć wartość adekwatną dla regionu MD. */
    ULONG read_value;
    if (g_us_md_hal) {
        if (size == 1)      read_value = md_read8(addr);
        else if (size == 2) read_value = md_read16(addr);
        else                read_value = md_read32(addr);
        exd->exd_Data = read_value;
        exd->exd_Flags |= EXDF_READBACK;
        return;
    }
    switch (addr) {
    /* --- Pad / I/O ($A10000-$A1001F, step 2 bajty) --- */
    case 0x00A10000: case 0x00A10001:
        /* Wersja konsoli: bit7=1 Overseas, bit6=1 PAL, bit5=0 Cart, rev=0.
           0xA0 = EU PAL, cartridge, rev 0. */
        read_value = 0xA0;
        break;
    case 0x00A10002: case 0x00A10003:
    case 0x00A10004: case 0x00A10005:
    case 0x00A10006: case 0x00A10007:
        /* Pad 1-3 data – brak wejścia = linie wysoko (dolne 6 bitów). */
        read_value = 0x7F;
        break;
    case 0x00A10008: case 0x00A10009:
    case 0x00A1000A: case 0x00A1000B:
    case 0x00A1000C: case 0x00A1000D:
        /* Pad ctrl – gra po resecie je ustawia, ale czyta zwykle 0. */
        read_value = 0x00;
        break;

    /* --- Z80 control ($A11100 BUSREQ, $A11200 RESET) --- */
    case 0x00A11100: case 0x00A11101:
        /* Bit 0 = 1: Z80 jeszcze pracuje. Zwracamy 0 → Z80 od razu "oddaje"
           magistralę, więc gra nie zapętli się w czekaniu. */
        read_value = 0x0000;
        break;
    case 0x00A11200: case 0x00A11201:
        read_value = 0x0000;
        break;

    /* --- VDP ($C00000 data, $C00004 control, $C00008 HV) --- */
    case 0x00C00000: case 0x00C00002:
        /* Odczyt z portu danych VDP – TODO: emulacja VRAM/CRAM/VSRAM. */
        read_value = 0x0000;
        break;
    case 0x00C00004: case 0x00C00006:
        /* VDP status.
           bit 3 = VBlank in progress (ustawiony zwykle w czasie VBlank),
           bit 9 = FIFO empty,
           bit 10 = FIFO full (= 0).
           Zwracamy 0x3400 = FIFO empty + VBlank – gra przestaje czekać na
           koniec aktywnej linii. */
        read_value = 0x3400;
        break;
    case 0x00C00008: case 0x00C00009:
    case 0x00C0000A: case 0x00C0000B:
        /* HV counter – pozioma/pionowa pozycja promienia. TODO. */
        read_value = 0x0000;
        break;

    default:
        read_value = 0x0000;
        break;
    }

    exd->exd_Data = read_value;
    exd->exd_Flags |= EXDF_READBACK;

    /* Ciche usunięcie "unused" w kompilacji bez debug printów */
    (void)data; (void)pc;
}

/* Asm thunk w osobnym pliku bus_err_asm.s – wymagany przez AddContextHook. */

/* Instalacja hooka na kontekst. Wywołane PRZED EnterMMUContext.
   WAŻNE: AddContextHook dodaje hook do listy, ale go NIE aktywuje.
   mmu.doc: "The hook must be activated with ActivateException() before
   it gets called." Bez tego fault nie trafia do nas, tylko do vector 2. */
int us_bus_err_install(struct MMUContext *ctx)
{
    g_hook = AddContextHook(
        MADTAG_CONTEXT, (ULONG)ctx,
        MADTAG_TYPE,    MMUEH_SEGFAULT,
        MADTAG_CODE,    (ULONG)bus_err_asm_entry,
        MADTAG_NAME,    (ULONG)"urban-strike-bus-err",
        MADTAG_PRI,     0L,
        TAG_DONE);
    if (!g_hook) return 1;
    ActivateException(g_hook);
    return 0;
}

void us_bus_err_remove(void)
{
    if (g_hook) {
        RemContextHook(g_hook);
        g_hook = NULL;
    }
}

/* Dump log po zakończeniu testu – wywoływane z main. */
void us_bus_err_dump(FILE *out)
{
    fprintf(out, "[bus_err] %lu faultów zarejestrowanych (ring %u):\n",
            (unsigned long)fault_log_count, FAULT_LOG_SIZE);
    {
        /* Statystyka wg regionu: ile R/W na Z80 RAM, YM, I/O, VDP data/ctrl/HV */
        static const struct { ULONG lo, hi; const char *name; } regs[] = {
            { 0x00A00000, 0x00A03FFF, "Z80 RAM"   },
            { 0x00A04000, 0x00A04003, "YM2612"    },
            { 0x00A06000, 0x00A06001, "Z80 bank"  },
            { 0x00A10000, 0x00A1001F, "I/O pad"   },
            { 0x00A11100, 0x00A11201, "Z80 ctrl"  },
            { 0x00C00000, 0x00C00003, "VDP data"  },
            { 0x00C00004, 0x00C00007, "VDP ctrl"  },
            { 0x00C00008, 0x00C0000F, "VDP HV"    },
            { 0x00C00011, 0x00C00011, "PSG"       },
        };
        ULONG r[16] = {0}, w[16] = {0}, other = 0;
        ULONG span = (fault_log_count < FAULT_LOG_SIZE) ? fault_log_count : FAULT_LOG_SIZE;
        fprintf(out, "  (statystyka ostatnich %lu)\n", (unsigned long)span);
        for (ULONG k = 0; k < span; k++) {
            ULONG i = (fault_log_count - span + k) & (FAULT_LOG_SIZE - 1);
            ULONG a = fault_log[i].fault_addr; int hit = 0;
            for (unsigned k = 0; k < sizeof(regs)/sizeof(regs[0]); k++)
                if (a >= regs[k].lo && a <= regs[k].hi) {
                    if (fault_log[i].flags_lo & EXDF_WRITE) w[k]++; else r[k]++;
                    hit = 1; break;
                }
            if (!hit) other++;
        }
        for (unsigned k = 0; k < sizeof(regs)/sizeof(regs[0]); k++)
            if (r[k] | w[k])
                fprintf(out, "  %-9s R=%-6lu W=%lu\n", regs[k].name,
                        (unsigned long)r[k], (unsigned long)w[k]);
        if (other) fprintf(out, "  inne     %lu\n", (unsigned long)other);
    }
    /* Pierwsze 40 i ostatnie 80 (ring) – koniec logu mówi, gdzie gra jest. */
    ULONG n = fault_log_count;
    ULONG first = (n > FAULT_LOG_SIZE) ? n - FAULT_LOG_SIZE : 0;
    for (ULONG i = first; i < n; i++) {
        if (n - first > 120 && i == first + 40) {
            fprintf(out, "  ... (%lu pominiętych) ...\n", (unsigned long)(n - first - 120));
            i = n - 80;
        }
        struct fault_log_entry *e = &fault_log[i & (FAULT_LOG_SIZE - 1)];
        fprintf(out, "  [%6lu] addr=$%08lX  PC=$%08lX  data=$%08lX  %s\n",
                (unsigned long)i,
                (unsigned long)e->fault_addr,
                (unsigned long)e->return_pc,
                (unsigned long)e->data,
                (e->flags_lo & EXDF_WRITE) ? "W" : "R");
    }
}
