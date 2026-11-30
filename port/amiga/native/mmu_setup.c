/* MMU setup dla sposobu C natywnego.
 *
 * Konfiguruje mapowania:
 *   logical $0000000-$01FFFFF → physical rom_base       (MAPP_REMAPPED)
 *   logical $A000000-$AFFFFFF → MAPP_INVALID            (bus error → HAL)
 *   logical $C000000-$C1FFFFF → MAPP_INVALID            (bus error → HAL)
 *   logical $FF0000-$FFFFFF  → physical gram_base       (MAPP_REMAPPED)
 *
 * Wzorzec: MuFastZero.c + MuFastRom.c z NDK 3.2 MuManual.
 *
 * Status: iteracja 1 – tworzenie kontekstu + ustawienie właściwości + wypisanie.
 * NIE aktywujemy kontekstu jeszcze (sesja 3+ zajmie się bus error handlerem).
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <mmu/mmubase.h>
#include <mmu/context.h>
#include <mmu/mmutags.h>
#include <mmu/descriptor.h>
#include <proto/exec.h>
#include <proto/mmu.h>

#include <stdio.h>
#include <stdint.h>

extern struct Library *MMUBase;

#define CACHEFLAGS (MAPP_CACHEINHIBIT|MAPP_COPYBACK|MAPP_NONSERIALIZED|MAPP_IMPRECISE)
/* Dodatkowe flagi które chcemy mieć na pewno WYCZYSZCZONE w naszych mapowaniach
   (tak jak odziedziczone z default context dla $FF0000 Kickstartu – tam jest
   MAPP_ROM, który by zignorował zapisy do gameRAM). */
#define CLEARFLAGS (MAPP_ROM|MAPP_WRITEPROTECTED|MAPP_INVALID|MAPP_BLANK|MAPP_SWAPPED|MAPP_SUPERVISORONLY)

/* Stan MMU dla naszego native path */
struct MMUContext *g_us_ctx = NULL;
void *g_us_page0_shadow = NULL;   /* ustawia main (bootstart) przed create_context */
void *g_us_z80ram = NULL;         /* 8 KB, wyrównane do strony; NULL = Z80 RAM przez hook */
int   g_us_no_dead = 0;           /* 1 = nie oznaczaj $200000-$9FFFFF jako INVALID */
int   g_us_writethrough = 0;      /* 1 = gameRAM/Z80 RAM writethrough zamiast copyback */

/* Konfiguruje mapowania w podanym kontekście. Zwraca 0 jeśli OK. */
int us_mmu_configure(struct MMUContext *ctx, void *rom_base, void *gram_base)
{
    ULONG props_rom, props_gram, props_io;

    printf("[mmu] rom_base=%p gram_base=%p pagesize=%lu\n",
           rom_base, gram_base, (unsigned long)GetPageSize(ctx));
    printf("[mmu] alignment: rom lo12=$%03lX gram lo12=$%03lX\n",
           (unsigned long)((ULONG)rom_base & 0xFFF),
           (unsigned long)((ULONG)gram_base & 0xFFF));

    /* 1) ROM: $1000-$1FFFFF → rom_base + $1000
       WAŻNE: pierwsza strona $0-$FFF ZOSTAJE w kontekście bazowym (Chip RAM
       z ExecBase@$4). Powód: Thor's mmu.library buduje osobny supervisor
       table gdy user table jest niekompatybilny z default. Interrupt handler
       AmigaOS czyta ExecBase z $4 w supervisor – jeśli $0-$FFF jest REMAPPED
       na rom_base, dostaje bajty ROM-u MD zamiast wskaźnika → system wisi.
       MCXTAG_EXECBASE+MCXTAG_ZEROBASE emulują ExecBase tylko gdy pierwsza
       strona jest INVALID, nie REMAPPED (zobacz mmu.doc).
       Wektory 68k MD są zwykle używane tylko przez CPU przy reset/interrupt,
       nie czytane jako dane z kodu gry. Nasz "jumpstart" ustawi PC=$200 ręcznie
       bez czytania wektora z $4. */
    props_rom = MAPP_REMAPPED | MAPP_COPYBACK;
    if (!SetProperties(ctx,
                       props_rom,                  /* flags */
                       MAPP_REMAPPED | CACHEFLAGS | CLEARFLAGS, /* mask */
                       0x00001000UL,               /* lower – druga strona 4K */
                       0x001FF000UL,               /* size: 2 MB - 4K = 2 092 544 B */
                       MAPTAG_DESTINATION, (ULONG)rom_base + 0x1000,
                       TAG_DONE)) {
        printf("[mmu] SetProperties ROM $1000 FAIL (dest=%p)\n",
               (void*)((ULONG)rom_base + 0x1000));
        return 1;
    }
    printf("[mmu] ROM $1000..$1FFFFF → %p (REMAPPED|COPYBACK)\n",
           (void*)((ULONG)rom_base + 0x1000));
    printf("[mmu]   NB: $0-$FFF zostaje w default (ExecBase safety)\n");

    /* 2) Game RAM: $FF0000-$FFFFFF → gram_base
       WAŻNE: w default context $FF0000 pokrywa się z Kickstartem (MAPP_ROM),
       wyczyść wszystkie CLEARFLAGS, żeby zapisy do gameRAM nie były ignorowane. */
    /* gameRAM: domyślnie COPYBACK (jak w biegu 5, który działał); opcja
       WRITETHROUGH – gdy gra kopiuje kod do RAM i go wykonuje. */
    props_gram = g_us_writethrough ? MAPP_REMAPPED : (MAPP_REMAPPED | MAPP_COPYBACK);
    if (!SetProperties(ctx,
                       props_gram,
                       MAPP_REMAPPED | CACHEFLAGS | CLEARFLAGS,
                       0x00FF0000UL,
                       0x00010000UL,               /* 64 KB */
                       MAPTAG_DESTINATION, (ULONG)gram_base,
                       TAG_DONE)) {
        printf("[mmu] SetProperties gameRAM $FF0000 FAIL\n");
        return 2;
    }
    printf("[mmu] gameRAM $FF0000..$FFFFFF → %p (REMAPPED|COPYBACK)\n", gram_base);

    /* 2b) Alias 32-bitowy: $FFFF0000-$FFFFFFFF → ten sam gameRAM.
       68000 ma 24-bitową szynę: abs.w $FFFF8xxx (sign-extended) i stos
       z SSP=0 (-(sp) → $FFFFFFFC) trafiają na MD w $FFxxxx. Na 060 to są
       adresy 32-bitowe – alias sprawia, że działają natywnie bez relokacji. */
    if (!SetProperties(ctx,
                       props_gram,
                       MAPP_REMAPPED | CACHEFLAGS | CLEARFLAGS,
                       0xFFFF0000UL,
                       0x00010000UL,
                       MAPTAG_DESTINATION, (ULONG)gram_base,
                       TAG_DONE)) {
        printf("[mmu] SetProperties alias $FFFF0000 FAIL\n");
        return 2;
    }
    printf("[mmu] alias $FFFF0000..$FFFFFFFF → %p (gameRAM, 24-bit wrap)\n", gram_base);

    /* 2c) Strona-cień $0-$FFF (opcjonalnie): kopia ROM $100-$FFF (nagłówek,
       kod startowy Segi) z wektorami CPU i ExecBase Amigi w $0-$FF.
       Dzięki temu PC=$200 i jsr $xxx.w do podprogramów w stronie 0 działają,
       a OS w supervisor dalej czyta poprawny ExecBase z $4. */
    if (g_us_page0_shadow) {
        if (!SetProperties(ctx,
                           props_rom,
                           MAPP_REMAPPED | CACHEFLAGS | CLEARFLAGS,
                           0x00000000UL,
                           0x00001000UL,
                           MAPTAG_DESTINATION, (ULONG)g_us_page0_shadow,
                           TAG_DONE)) {
            printf("[mmu] SetProperties strona-cień $0 FAIL\n");
            return 2;
        }
        printf("[mmu] strona-cień $0..$FFF → %p (Amiga $0-$FF + ROM $100-$FFF)\n",
               g_us_page0_shadow);
    }

    /* 3) Sprzęt $A00000-$AFFFFF: MAPP_INVALID + cache off + REPAIRABLE.
       MAPP_REPAIRABLE sprawia że biblioteka wyciąga dane zapisów z CPU dla
       exd_Data (bez tego EXDF_WRITEDATAUNKNOWN i tracimy, co gra pisze). */
    props_io = MAPP_INVALID | MAPP_CACHEINHIBIT | MAPP_IMPRECISE | MAPP_REPAIRABLE;
    if (!SetProperties(ctx,
                       props_io,
                       MAPP_INVALID | MAPP_REMAPPED | CACHEFLAGS | MAPP_REPAIRABLE | CLEARFLAGS,
                       0x00A00000UL,
                       0x00100000UL,               /* 1 MB */
                       TAG_DONE)) {
        printf("[mmu] SetProperties Z80/pad $A00000 FAIL\n");
        return 3;
    }
    printf("[mmu] Z80/pad $A00000..$AFFFFF → MAPP_INVALID|REPAIRABLE\n");

    /* 3b) Z80 RAM $A00000-$A01FFF (8 KB) to zwykła pamięć – gra czyści ją
       bajt po bajcie i kopiuje tam sterownik dźwięku. REMAPPED na bufor,
       zero faultów. Lustro $A02000-$A03FFF, YM2612 $A04000, bank $A06000
       i I/O $A1xxxx zostają INVALID. */
    if (g_us_z80ram) {
        if (!SetProperties(ctx,
                           props_gram,
                           MAPP_INVALID | MAPP_REMAPPED | CACHEFLAGS | MAPP_REPAIRABLE | CLEARFLAGS,
                           0x00A00000UL,
                           0x00002000UL,
                           MAPTAG_DESTINATION, (ULONG)g_us_z80ram,
                           TAG_DONE)) {
            printf("[mmu] SetProperties Z80 RAM $A00000 FAIL\n");
            return 3;
        }
        printf("[mmu] Z80 RAM $A00000..$A01FFF → %p (REMAPPED)\n", g_us_z80ram);
    }

    /* 4) VDP $C00000-$C1FFFF: tak samo. */
    if (!SetProperties(ctx,
                       props_io,
                       MAPP_INVALID | MAPP_REMAPPED | CACHEFLAGS | MAPP_REPAIRABLE | CLEARFLAGS,
                       0x00C00000UL,
                       0x00020000UL,               /* 128 KB wystarcza */
                       TAG_DONE)) {
        printf("[mmu] SetProperties VDP $C00000 FAIL\n");
        return 4;
    }
    printf("[mmu] VDP $C00000..$C1FFFF → MAPP_INVALID|REPAIRABLE\n");

    /* 4b) Przestrzeń MD bez sprzętu $200000-$9FFFFF (kartridż >2 MB, nic).
       Na Amidze to Zorro II – bez karty „puste”, dostęp = bus error Gayle →
       Alert. Jako INVALID|REPAIRABLE zabłąkany dostęp gry ląduje w hooku.
       NIGDY nie ruszać $A00000+ poza MD I/O ani $B00000-$FFFFFF: tam są CIA
       ($BFxxxx), custom chips ($DFF000), Gayle/IDE/RTC ($D8xxxx-$DExxxx)
       i Kickstart ($F80000-$FFFFFF) – przerwania w supervisor używają ich
       w naszym kontekście (lekcja 29.11.2026: INVALID na $C20000-$FEFFFF =
       fetch z $F82EF0 w pętli, sztorm przerwań, reboot).
       Jeśli w $200000-$9FFFFF jest pamięć z MemList (Zorro II RAM), pomiń. */
    {
        int overlap = 0;
        struct MemHeader *mh;
        for (mh = (struct MemHeader *)SysBase->MemList.lh_Head;
             mh->mh_Node.ln_Succ; mh = (struct MemHeader *)mh->mh_Node.ln_Succ) {
            if ((ULONG)mh->mh_Upper > 0x00200000UL && (ULONG)mh->mh_Lower < 0x00A00000UL)
                overlap = 1;
        }
        if (overlap || g_us_no_dead) {
            printf("[mmu] $200000-$9FFFFF: zostawiam jak w default (%s)\n",
                   overlap ? "pamięć systemowa" : "NODEAD");
        } else if (!SetProperties(ctx,
                                  props_io,
                                  MAPP_INVALID | MAPP_REMAPPED | CACHEFLAGS | MAPP_REPAIRABLE | CLEARFLAGS,
                                  0x00200000UL, 0x00800000UL, TAG_DONE)) {
            printf("[mmu] SetProperties $200000-$9FFFFF FAIL\n");
            return 4;
        } else {
            printf("[mmu] $200000-$9FFFFF (MD bez sprzętu) → INVALID|REPAIRABLE\n");
        }
    }

    /* 5) Przebuduj drzewo MMU (bez tego mapowania się nie uaktualniają) */
    if (!RebuildTree(ctx)) {
        printf("[mmu] RebuildTree FAIL\n");
        return 5;
    }
    printf("[mmu] RebuildTree OK\n");

    return 0;
}

/* Tworzy nasz kontekst MMU dla native path. Nie aktywuje go. */
struct MMUContext *us_mmu_create_context(void *rom_base, void *gram_base)
{
    struct MMUContext *def = DefaultContext();
    if (!def) {
        printf("[mmu] DefaultContext FAIL\n");
        return NULL;
    }
    printf("[mmu] DefaultContext = %p\n", def);

    /* Twórz nowy kontekst, kopiując z default – bierzemy mapowania Amigi
       (Chip RAM, Fast RAM), potem nadpisujemy MD regiony. */
    struct MMUContext *ctx = CreateMMUContext(
        MCXTAG_COPY, (ULONG)def,
        TAG_DONE);
    if (!ctx) {
        printf("[mmu] CreateMMUContext FAIL\n");
        return NULL;
    }
    printf("[mmu] CreateMMUContext (copy default) = %p\n", ctx);

    if (us_mmu_configure(ctx, rom_base, gram_base) != 0) {
        DeleteMMUContext(ctx);
        return NULL;
    }
    g_us_ctx = ctx;
    return ctx;
}

void us_mmu_destroy_context(void)
{
    if (g_us_ctx) {
        DeleteMMUContext(g_us_ctx);
        g_us_ctx = NULL;
        printf("[mmu] kontekst zwolniony\n");
    }
}

/* Mały bezpieczny kontekst – TYLKO $A00000 i $C00000 jako INVALID,
   bez remapowania ROM i gameRAM. Dzięki temu ExecBase przy $4 dalej
   wskazuje właściwy adres i OS pracuje normalnie. Służy do walidacji
   samego bus error handlera – bez większego ryzyka przy pierwszym enter. */
struct MMUContext *us_mmu_create_io_only_context(void)
{
    struct MMUContext *def = DefaultContext();
    if (!def) return NULL;
    struct MMUContext *ctx = CreateMMUContext(MCXTAG_COPY, (ULONG)def, TAG_DONE);
    if (!ctx) {
        printf("[mmu] io_only: CreateMMUContext FAIL\n");
        return NULL;
    }
    printf("[mmu] io_only: ctx = %p\n", ctx);

    ULONG props_io = MAPP_INVALID | MAPP_CACHEINHIBIT | MAPP_IMPRECISE | MAPP_REPAIRABLE;
    ULONG io_mask = MAPP_INVALID | MAPP_REMAPPED | CACHEFLAGS | MAPP_REPAIRABLE | CLEARFLAGS;

    if (!SetProperties(ctx, props_io, io_mask,
                       0x00A00000UL, 0x00100000UL, TAG_DONE)) {
        printf("[mmu] io_only: SetProperties $A00000 FAIL\n");
        DeleteMMUContext(ctx);
        return NULL;
    }
    if (!SetProperties(ctx, props_io, io_mask,
                       0x00C00000UL, 0x00020000UL, TAG_DONE)) {
        printf("[mmu] io_only: SetProperties $C00000 FAIL\n");
        DeleteMMUContext(ctx);
        return NULL;
    }
    if (!RebuildTree(ctx)) {
        printf("[mmu] io_only: RebuildTree FAIL\n");
        DeleteMMUContext(ctx);
        return NULL;
    }
    printf("[mmu] io_only: $A00000/$C00000 INVALID, rest = default\n");
    g_us_ctx = ctx;
    return ctx;
}

/* Weryfikacja: odczytaj właściwości dla kilku adresów i porównaj. */
void us_mmu_dump_properties(struct MMUContext *ctx)
{
    static const struct { ULONG addr; const char *name; } probes[] = {
        { 0x00000000, "$0 (ROM start)" },
        { 0x000001FF, "$1FF (po vektorach)" },
        { 0x00100000, "$100000 (środek ROM)" },
        { 0x00A00000, "$A00000 (Z80 ctrl)" },
        { 0x00A11100, "$A11100 (Z80 BUSREQ)" },
        { 0x00C00000, "$C00000 (VDP data)" },
        { 0x00C00004, "$C00004 (VDP ctrl)" },
        { 0x00FF0000, "$FF0000 (gameRAM)" },
        { 0x00FFFFFC, "$FFFFFC (koniec gameRAM)" },
    };
    for (int i = 0; i < (int)(sizeof(probes)/sizeof(probes[0])); i++) {
        ULONG props = GetProperties(ctx, probes[i].addr, TAG_DONE);
        printf("[mmu] %-30s props = $%08lX\n", probes[i].name, (unsigned long)props);
    }
}
