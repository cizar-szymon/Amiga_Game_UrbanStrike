/* Urban Strike – sposób C natywny (68060 bez Musashi).
 *
 * Pierwsza iteracja (29.11.2026): skeleton + weryfikacja podstaw.
 * Kolejne iteracje dodają MMU, bus error handler, HAL i uruchomienie gry.
 *
 * Model (ze szczegółowym opisem w docs/KROK5B_HAL_DESIGN.md):
 *   - Fast RAM 2 MB dla ROM-u gry + 64 KB dla game RAM
 *   - MMU remap virtualne $0-$1FFFFF → rom_base, $FF0000-$FFFFFF → game_ram_base
 *   - Bus error handler dla dostępów do $A00000+ (Z80) i $C00000+ (VDP) → HAL
 *   - Coop VBlank przez timer.device SoftInt
 *
 * Status obecny: tylko alokacje i checki środowiska. Gra nie uruchamia się
 * jeszcze (brak MMU, brak bus error, brak HAL).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include "../../../game/us_patches.h"
#include "report.h"
#include "font57.h"
#include <setjmp.h>

#include <exec/exec.h>
#include <exec/memory.h>
#include <exec/interrupts.h>
#include <hardware/intbits.h>
#include <devices/timer.h>
#include <proto/timer.h>
#include <dos/dostags.h>
#include <intuition/intuition.h>
#include <graphics/gfxbase.h>
#include <graphics/displayinfo.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <libraries/lowlevel.h>
#include <proto/lowlevel.h>
#include <proto/keymap.h>
#include <proto/expansion.h>
#include <devices/inputevent.h>
struct Library *KeymapBase = NULL;
#include <proto/cybergraphics.h>
#include <proto/Picasso96.h>
#include <libraries/Picasso96.h>
#include "../../../md/md.h"
#include "snd_paula.h"

static const char *g_snd_dir = NULL;   /* SOUND=katalog z index.txt i *.snd; brak = cisza */
static int g_snd_on = 0;
static volatile int g_snd_out = 0;     /* 0 brak, 1 Paula, 2 AHI */

struct IntuitionBase *IntuitionBase = NULL;
struct GfxBase       *GfxBase = NULL;
struct Library       *CyberGfxBase = NULL;
#include <mmu/mmubase.h>
#include <mmu/context.h>
#include <proto/mmu.h>

#define ROM_SIZE   0x200000u    /* 2 MB */
#define GRAM_SIZE  0x10000u     /* 64 KB game RAM */
#define CHK_ADDR   0x1FF0D4u    /* ROM checksum skip patch */

/* Zmienne stanu natywnego. rom_base / gram_base to adresy WYRÓWNANE do strony MMU
   (potrzebne dla SetProperties z MAPP_REMAPPED). rom_raw / gram_raw to adresy
   z AllocMem używane przez FreeMem. */
static uint8_t  *rom_base = NULL;
static uint8_t  *rom_raw  = NULL;
static ULONG     rom_raw_size = 0;
static uint8_t  *gram_base = NULL;
static uint8_t  *gram_raw  = NULL;
static ULONG     gram_raw_size = 0;
static ULONG     g_pagesize = 0;
struct Library *MMUBase = NULL;   /* publiczna – używana w mmu_setup.c, bus_err.c */

/* --- bootstart exit (używane przez bus_err.c) --- */
static jmp_buf g_bootstart_jmp;
extern volatile ULONG g_us_fault_limit;
extern volatile ULONG g_us_fault_counter;
extern volatile ULONG g_us_exit_trampoline;
extern volatile ULONG g_us_exit_fired;
extern volatile ULONG g_us_instr_fault_addr;
void us_bootstart_exit_c(void);

/* --- trap handler (priv_trap.c / bus_err_asm.s) --- */
extern void  us_trap_entry(void);
extern void  us_call_on_stack(void (*fn)(void), void *stack_top);
extern APTR  g_us_old_trapcode;
extern volatile ULONG g_md_usp;
extern volatile UWORD g_md_sr_hi;
extern volatile ULONG g_priv_count[8];
extern volatile ULONG g_priv_last_pc, g_priv_last_op;
extern volatile ULONG g_us_priv_exit_pc, g_us_priv_exit_reason;
extern volatile ULONG g_us_phys_p0, g_us_phys_rom, g_us_phys_gram;
extern volatile ULONG g_us_trap_armed, g_priv_last_vec;
extern volatile ULONG g_vb_pending, g_vb_handler_addr, g_vb_delivered_trap;
/* szybki bus error (bus_fast.c / bus_err_asm.s) */
extern void  us_fast_bus_entry(void);
extern ULONG us_set_vec2_super(void);
ULONG g_us_old_vec2 = 0, g_us_new_vec2 = 0;
static int g_fast_on = 1;                 /* opcja NOFAST = 0 */
extern volatile ULONG g_fast_handled, g_fast_fallback, g_fast_mismatch, g_fast_last_op, g_fast_last_pc;
extern volatile ULONG g_fast_fb_pc[], g_fast_fb_op[], g_fast_fb_count;
extern volatile UWORD g_priv_last_frame[8];
extern void *g_us_page0_shadow;
extern void *g_us_z80ram;
extern int   g_us_md_hal;

/* --- proces-logger: ślad faultów i trapów na dysk, przeżywa crash gry --- */
extern volatile ULONG g_us_trace_flush_pc;
extern int g_us_trace_each;
struct fault_log_entry { ULONG fault_addr, return_pc, data; UWORD flags_lo, count; };
extern struct fault_log_entry fault_log[];
extern volatile ULONG fault_log_count;
extern volatile ULONG g_priv_ring_pc[], g_priv_ring_op[], g_priv_ring_usp[], g_priv_ring_count;

static const char *g_trace_path = NULL;
/* Notatka tekstowa do pliku śladu (Open/Seek/Write/Close – przeżywa crash). */
static void trace_note(const char *s)
{
    if (!g_trace_path || strcmp(g_trace_path, "none") == 0) return;
    BPTR fh = Open((CONST_STRPTR)g_trace_path, MODE_READWRITE);
    if (!fh) return;
    Seek(fh, 0, OFFSET_END);
    Write(fh, (APTR)s, (LONG)strlen(s));
    Close(fh);
}
static ULONG g_wd_exit_sp = 0;
static ULONG g_wd_exit_stack[12];
static volatile int g_in_flush = 0;      /* 1 = trwa zrzut śladu (DOS) w tasku gry */
static volatile int g_wd_pending = 0;    /* timer odpalił w czasie zrzutu – wyjdź po nim */
static volatile int g_wd_armed;          /* definicja niżej (sekcja timer) */
#define LOGGER_FAULT_MAX 8192
static volatile int g_logger_quit = 0, g_logger_done = 0;

/* Formatowanie bez libc – proces potomny bez startupu libnix. */
static char *put_hex(char *p, ULONG v, int digits)
{
    static const char hx[] = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0; i--) p[i] = hx[v & 15], v >>= 4;
    return p + digits;
}
static char *put_dec(char *p, ULONG v, int width)
{
    char tmp[12]; int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = n; i < width; i++) *p++ = ' ';
    while (n) *p++ = tmp[--n];
    return p;
}
static char *put_str(char *p, const char *s) { while (*s) *p++ = *s++; return p; }

#define LOGGER_MAX_BYTES (2UL << 20)
static ULONG g_tr_done_f = 0, g_tr_done_p = 0, g_tr_total = 0;

/* Jedna partia: Open/Seek(END)/Write/Close – WinUAE spuszcza dane na dysk
   hosta dopiero przy Close, a ślad ma przeżyć crash emulowanej Amigi.
   Wołane z procesu-loggera albo (TRACEFAULT) z user-mode rutyny w tasku gry. */
static int trace_flush_batch(void)
{
    char buf[96];
    int wrote = 0;
    BPTR fh = 0;
    if ((g_tr_done_f < fault_log_count && g_tr_done_f < LOGGER_FAULT_MAX) ||
        (g_tr_done_p < g_priv_ring_count && g_tr_done_p < 1024)) {
        fh = Open((CONST_STRPTR)g_trace_path, MODE_READWRITE);
        if (fh) Seek(fh, 0, OFFSET_END);
    }
    while (fh && g_tr_done_f < fault_log_count && g_tr_done_f < LOGGER_FAULT_MAX && g_tr_total < LOGGER_MAX_BYTES) {
        struct fault_log_entry *e = &fault_log[g_tr_done_f];
        char *p = buf;
        p = put_str(p, "F "); p = put_dec(p, g_tr_done_f, 5); *p++ = ' ';
        p = put_hex(p, e->fault_addr, 8); p = put_str(p, " PC="); p = put_hex(p, e->return_pc, 8);
        *p++ = ' '; p = put_hex(p, e->data, 8); *p++ = ' ';
        *p++ = (e->flags_lo & 1) ? 'W' : 'R';
        if (e->flags_lo & 2) p = put_str(p, " FETCH");
        *p++ = '\n';
        g_tr_total += (ULONG)(p - buf);
        Write(fh, buf, (LONG)(p - buf)); g_tr_done_f++; wrote = 1;
    }
    while (fh && g_tr_done_p < g_priv_ring_count && g_tr_done_p < 1024 && g_tr_total < LOGGER_MAX_BYTES) {
        char *p = buf;
        p = put_str(p, "P "); p = put_dec(p, g_tr_done_p, 5); p = put_str(p, " vec=");
        p = put_dec(p, g_priv_ring_op[g_tr_done_p] >> 16, 1); p = put_str(p, " PC=");
        p = put_hex(p, g_priv_ring_pc[g_tr_done_p], 8); p = put_str(p, " op=");
        p = put_hex(p, g_priv_ring_op[g_tr_done_p] & 0xFFFF, 4);
        p = put_str(p, " usp="); p = put_hex(p, g_priv_ring_usp[g_tr_done_p], 8); *p++ = '\n';
        g_tr_total += (ULONG)(p - buf);
        Write(fh, buf, (LONG)(p - buf)); g_tr_done_p++; wrote = 1;
    }
    if (fh) Close(fh);
    return wrote;
}

static void logger_entry(void)
{
    ULONG ticks = 0;
    for (;;) {
        int wrote = trace_flush_batch();
        if (g_logger_quit && !wrote) break;
        if (++ticks > 3000) break;        /* 60 s bez quit = główny task padł */
        Delay(1);
    }
    g_logger_done = 1;
}

/* TRACEFAULT: biblioteka woła to w user mode (EXDF_CALL) po każdym faulcie.
   Zrzut partii na dysk poza kontekstem MMU, powrót → retry dostępu.
   Stos gry musi być w Fast RAM (po Leave gameRAM znika spod stosu). */
extern struct MMUContext *g_us_ctx;
void us_trace_flush_user(void)
{
    ULONG sp;
    __asm__ volatile ("move.l %%sp,%0" : "=r"(sp));
    if ((sp & 0xFFFF0000UL) == 0x00FF0000UL || sp >= 0xFFFF0000UL) return;
    g_in_flush = 1;
    LeaveMMUContext(FindTask(NULL));
    trace_flush_batch();
    EnterMMUContext(g_us_ctx, FindTask(NULL));
    g_in_flush = 0;
    if (g_wd_pending) {               /* timer odpalił w czasie zrzutu */
        g_wd_pending = 0;
        g_wd_armed = 0;
        g_us_exit_fired = 1;
        longjmp(g_bootstart_jmp, 2);
    }
}

static int logger_start(const char *path)
{
    g_trace_path = path; g_logger_quit = 0; g_logger_done = 0;
    g_tr_done_f = g_tr_done_p = g_tr_total = 0;
    { BPTR fh = Open((CONST_STRPTR)path, MODE_NEWFILE); if (!fh) return 1; Close(fh); }
    if (g_us_trace_each) {
        extern void us_trace_flush_asm(void);
        g_us_trace_flush_pc = (ULONG)&us_trace_flush_asm;
        return 0;                          /* bez procesu – zrzut po każdym faulcie */
    }
    struct Process *p = CreateNewProcTags(NP_Entry, (ULONG)logger_entry,
                                          NP_Name, (ULONG)"urbanstrike-logger",
                                          NP_StackSize, 16000, NP_Priority, 1,
                                          TAG_DONE);
    return p ? 0 : 1;
}

static void logger_stop(void)
{
    if (g_us_trace_each) { g_us_trace_flush_pc = 0; trace_flush_batch(); g_logger_done = 1; return; }
    g_logger_quit = 1;
    for (int i = 0; i < 250 && !g_logger_done; i++) Delay(1);
}

/* --- proces bezczynności: ile CPU zostaje (kalibracja vs w grze) --- */
static volatile ULONG g_idle_count = 0;
static volatile int   g_idle_quit = 0, g_idle_done = 0;
static ULONG          g_idle_cal = 0;   /* obrotów na 1 s bez gry */
/* Czas rzeczywisty (E-Clock tykacza) i wolne CPU w oknach po 5 s. Wcześniej
   dzielono przez limit czasu z wiersza poleceń, więc po wcześniejszym wyjściu
   (Esc) wynik był zaniżony do 0% (Amiga 2, 30.11.2026). */
static volatile ULONG g_run_ec = 0, g_cal_ec = 0;
static ULONG          g_tick_gap_max = 0, g_tick_gap_late = 0;   /* E-Clock, liczba odstępów > 50 ms */
#define IDLE_WIN_MAX 720
typedef struct { UBYTE ms10[4]; UBYTE empty[2]; UBYTE frames; UBYTE logic; } rwin_t;   /* B, A, sprite'y+high, blit; logika % tyknięć */
static rwin_t         g_rwin[IDLE_WIN_MAX];
extern uint32_t md_stat_cells[2], md_stat_empty[2], md_stat_unaligned[2], md_stat_frames;
static UBYTE          g_idle_win[IDLE_WIN_MAX];
static int            g_idle_win_n = 0;
static ULONG          g_idle_win_last = 0;
static void idle_entry(void)
{
    while (!g_idle_quit) {
        g_idle_count++;
    }
    g_idle_done = 1;
}

/* --- timer watchdog + VBlank: Exec task exception --- */
extern void us_wd_except_asm(void);
extern void us_vblank_call(ULONG handler, ULONG sr_word);
static struct MsgPort     *g_wd_port = NULL;
static struct timerequest *g_wd_req  = NULL;   /* watchdog: jednorazowy */
static int                 g_wd_open = 0;
static APTR                g_wd_old_except = NULL;
static volatile int        g_wd_armed = 0;   /* 1 = jesteśmy w kodzie MD, wolno longjmp (deklaracja wyżej) */
static int                 g_vb_enabled = 1;  /* opcja NOVBLANK = 0 */
static ULONG               g_vb_handler = 0;  /* wektor $78 z ROM-u ($7D30) */
static volatile ULONG      g_vb_delivered = 0, g_vb_skipped_ipl = 0, g_vb_skipped_flush = 0;
static ULONG               g_vb_period_us = 20000;
static BYTE                g_vb_sig = -1;     /* sygnał taska gry = wyjątek VBlank */
static ULONG               g_vb_mask = 0;
static BYTE                g_wake_sig = -1;   /* sygnał „wake" dla HAL wait (bez wyjątku) */
static ULONG               g_wake_mask = 0;
static int                 g_halwait_on = 1;  /* opcja NOHALWAIT = 0 (spinlock gry) */
static volatile ULONG      g_halwait_calls = 0, g_halwait_sleeps = 0;

/* Próbkowanie PC gry z tykacza: Exec Switch() zapisuje na stosie taska
   d0-d7/a0-a6 (60 B), potem SR.w i PC.l (ramka wyjątku skopiowana z SSP).
   Histogram adresów → gdzie gra spędza czas (spinlock VBlank). */
#define PCH_N 48
static ULONG g_pch_addr[PCH_N], g_pch_cnt[PCH_N];
static int   g_pch_used = 0;
static ULONG g_pch_raw[24];        /* surowy zrzut stosu z pierwszej próbki (diagnostyka układu) */
static int   g_pch_raw_done = 0;
static volatile ULONG g_pch_total = 0, g_pch_game = 0, g_pch_super = 0, g_pch_other = 0;
/* Z serwera VERTB (supervisor, przerwanie): skan stosu supervisora w górę
   w poszukiwaniu ramki przerwanego kodu [SR z S=0][PC w ROM gry]. */
/* Oddawanie procesora z obsług w trybie nadzorcy (bus_err_asm.s,
   _us_rte_maybe_yield): co g_yield_n-te wyjście przez Forbid()+Permit(). */
volatile LONG g_yield_cnt = 32;
LONG          g_yield_n = 32;              /* opcja NOYIELD → 0, YIELD=n */
volatile ULONG g_yield_done = 0;
static ULONG g_stall_key[48], g_stall_cnt[48], g_stall_samples = 0;
static int   g_stall_used = 0;
void us_pc_sample_c(UBYTE *sp)
{
    g_pch_total++;
    if (!g_us_trap_armed) return;
    if (!g_pch_raw_done && g_pch_total > 100) { for (int i = 0; i < 24; i++) g_pch_raw[i] = ((ULONG *)sp)[i]; g_pch_raw_done = 1; }
    /* Ramka 060 dla autowektora poziomu 3: [SR][PC.l][$006C] – wymagamy słowa
       formatu, inaczej para [0000][dana] ze stosu daje fałszywe PC. */
    ULONG pc = 0; UWORD srf = 0;
    for (int o = 0; o <= 120; o += 2) {
        UWORD sr  = *(UWORD *)(sp + o);
        UWORD fmt = *(UWORD *)(sp + o + 6);
        if (fmt != 0x006C) continue;
        ULONG cand = *(ULONG *)(sp + o + 2);
        if (cand & 1) continue;
        pc = cand; srf = sr; break;
    }
    if (!pc) return;
    {   /* Przestój systemu (tykacz stoi ≥ 3 VBlanki chipsetu = 60 ms): gdzie jest
           CPU? Koszyki 32 B z trybem (S = supervisor). Przerwy Pauli powstają
           tylko w takich chwilach (30.11.2026). */
        static ULONG last_tick = 0, same = 0;
        if (snd_now_tick == last_tick) same++; else same = 0;
        last_tick = snd_now_tick;
        if (same >= 3 && snd_now_tick > 0) {
            ULONG key = (pc & ~0x1FUL) | ((srf & 0x2000) ? 1 : 0);
            int i;
            for (i = 0; i < g_stall_used; i++) if (g_stall_key[i] == key) { g_stall_cnt[i]++; break; }
            if (i == g_stall_used && g_stall_used < 48) { g_stall_key[i] = key; g_stall_cnt[i] = 1; g_stall_used++; }
            g_stall_samples++;
        }
    }
    if (srf & 0x2000) { g_pch_super++; return; }   /* przerwany supervisor: handlery, OS */
    if (pc >= 0x200000UL) { g_pch_other++; return; } /* user poza ROM: tykacz, HAL, OS */
    g_pch_game++;
    pc &= ~0x1FUL;                           /* koszyki 32 B */
    for (int i = 0; i < g_pch_used; i++) if (g_pch_addr[i] == pc) { g_pch_cnt[i]++; return; }
    if (g_pch_used < PCH_N) { g_pch_addr[g_pch_used] = pc; g_pch_cnt[g_pch_used] = 1; g_pch_used++; }
}
extern void us_vertb_server(void);
static struct Interrupt g_vertb_is;
static int g_vertb_added = 0;

/* Zastępuje spinlock gry ($7D26: cmp.l ($FF2EF8).l,d0 ; bge.b): śpi do
   tyknięcia, dopóki licznik klatek < cel. Wołane z user mode w kontekście
   gry (Exec Wait() – kod exec.library leży na początku Kickstartu, poza
   naszym remapem $FF0000). Wyjątek VBlank budzi task i zwiększa licznik. */
/* Pętla gry: `bclr #0,$FF0420 ; loop: btst.b #0,($FF0420).l ; beq.b loop` –
   czeka, aż procedura VBlank ustawi bit „nowa klatka". Łatane wszędzie
   (10 B → jsr + 2×nop). 78% czasu gry w rozgrywce siedziało w tej pętli. */
static volatile ULONG g_halflag_calls = 0;
static void game_render_snapshot(void);
static int  g_snap_on;
static ULONG g_snap_vb = 0;
/* Ostatnie miejsce w kodzie gry, które czekało na klatkę (adres powrotu
   jsr z łatki), i kiedy: rozpoznanie ekranu, np. menu główne ($206A → $2070). */
static volatile ULONG g_wait_ret = 0, g_wait_tick = 0;
static volatile ULONG g_tick_count;          /* definicja niżej */
/* RESET gry (Esc w misji, użytkownik 30.11.2026): jak przycisk RESET konsoli –
   nowy stan HAL-u, stos gry od nowa i skok pod $200. Wykonywany tu, w łatce
   czekania na klatkę (zwykły kod zadania gry w jego kontekście MMU), a nie
   longjmp-em z wyjątku zadania: tamto zawieszało Amigę (30.11.2026). Tykacz
   potem sam przewija logo i intro do menu głównego (g_restart_skip). */
static volatile int g_restart_req = 0;       /* RESET gry przy najbliższym czekaniu na klatkę */
static volatile ULONG g_mission_tick;
static volatile int g_paused;
static ULONG g_restart_count, g_restart_skip;
static void *g_game_stack_top = NULL;
extern void us_game_jump(void (*pc)(void), void *sp);
static void game_reset(void)
{
    g_restart_req = 0;
    Forbid();                                 /* tykacz nie rysuje w trakcie zerowania */
    int ntsc = md.ntsc;
    md_init(rom_base, ROM_SIZE);
    md.ram = gram_base; md.ntsc = ntsc;
    Permit();
    g_md_usp = 0; g_md_sr_hi = 0x27; g_vb_pending = 0;
    g_mission_tick = 0;
    g_paused = 0; snd_paused = 0;
    g_restart_count++;
    g_restart_skip = 1;
    us_game_jump((void (*)(void))0x00000200UL, g_game_stack_top);
}

void us_hal_waitflag_c(ULONG ret)
{
    if (g_restart_req && g_game_stack_top) game_reset();
    g_halflag_calls++;
    g_wait_ret = ret; g_wait_tick = g_tick_count;
    while (!(*(volatile UBYTE *)0x00FF0420UL & 1)) {
        if (!g_wake_mask) break;
        g_halwait_sleeps++;
        Wait(g_wake_mask);
        if (g_restart_req && g_game_stack_top) game_reset();
    }
    /* Flaga ustawiona = handler VBlank gry już przeszedł, pętla główna jeszcze
       nie zaczęła nowej klatki: spójny stan VDP – migawka obrazu (zwykły
       kontekst zadania gry, nie wyjątek: rysowanie w wyjątku dawało czarny
       ekran i zawieszenie, 30.11.2026). */
    if (g_snap_on && g_vb_delivered != g_snap_vb) {
        g_snap_vb = g_vb_delivered;
        game_render_snapshot();
    }
}

/* Pętla w locie ($6E70): `btst.b #0,($FF12FA).l ; beq.b -8`. Niełatana
   zjadała w locie cały wolny czas (PC ~$6E60: 83% próbek kodu gry). */
static ULONG g_halflag2_calls = 0;
static volatile ULONG g_mission_tick = 0;    /* ostatnie tyknięcie w pętli lotu */
void us_hal_waitflag2_c(void)
{
    g_halflag2_calls++;
    if (g_restart_req && g_game_stack_top) game_reset();
    g_mission_tick = g_tick_count;              /* pętla lotu = trwa misja (napis broni) */
    while (!(*(volatile UBYTE *)0x00FF12FAUL & 1)) {
        if (!g_wake_mask) break;
        g_halwait_sleeps++;
        Wait(g_wake_mask);
        if (g_restart_req && g_game_stack_top) game_reset();
    }
}

void us_hal_wait_c(ULONG target)
{
    g_halwait_calls++;
    while ((LONG)*(volatile LONG *)0x00FF2EF8UL < (LONG)target) {
        if (!g_wake_mask) break;
        g_halwait_sleeps++;
        Wait(g_wake_mask);
    }
}
static struct Task        *g_game_task = NULL;
static volatile int        g_tick_quit = 0, g_tick_done = 0;
static volatile ULONG      g_tick_count = 0;
static volatile int        g_user_quit = 0;      /* okno zamknięte / Esc */
static int                 g_window_on = 1;      /* opcja NOWINDOW = 0 */
static volatile ULONG      g_frames_drawn = 0;
struct Device *TimerBase = NULL;              /* dla ReadEClock w tykaczu */
static volatile ULONG      g_t_render = 0, g_t_conv = 0, g_t_blit = 0, g_t_n = 0;   /* tiki E-Clock */
static ULONG               g_probe_t[6], g_t_stage[6];   /* memset, plan B, plan A, S-low, B/A-high, S-high */
static void render_probe(int stage)
{
    struct EClockVal ev;
    if (!TimerBase) return;
    ReadEClock(&ev);
    g_probe_t[stage] = ev.ev_lo;
}
#define PEN_BLACK 67
#define PEN_WHITE 68
static int                 g_clut = 0;        /* opcja CLUT: ekran P96 8-bit zamiast okna ARGB */
static ULONG               g_disp_hz10 = 0;   /* zmierzone odświeżanie ekranu RTG × 10 */
static ULONG               g_mode_id = 0;
static char                g_mode_name[40];
/* Synchronizacja z odświeżaniem ekranu RTG (30.11.2026). HDMI Warpa bywa 60 Hz,
   a gra PAL 50 Hz: co piąta klatka pokazana 2× („bujanie” tła, zgłoszenie
   użytkownika). Dwa bufory ekranu (AllocScreenBuffer) i ChangeScreenBuffer:
   odpowiedź dbi_DispMessage przychodzi przy odświeżeniu – z niej pomiar Hz
   i takt gry. SYSTEM=AUTO (domyślnie): 50 Hz → PAL, 60 Hz → NTSC (decyzja
   użytkownika), PAL/NTSC wymusza; program uruchamiający poda wybór. */
static int                 g_system = 0;           /* 0 AUTO, 1 PAL, 2 NTSC */
static int                 g_vsync = 0;            /* 1 = takt z odświeżania ekranu */
static int                 g_novsync = 0;          /* opcja NOVSYNC */
static volatile int        g_disp_ready = 0;       /* pomiar ekranu zakończony */
static struct ScreenBuffer *g_sb[3];                   /* potrójne buforowanie */
static struct RastPort     g_sb_rp[3];
static int                 g_sb_disp = 0, g_sb_prev = -1, g_sb_ready = -1;
static struct MsgPort     *g_sb_port = NULL;           /* dbi_DispMessage (tylko odbierane) */
static struct MsgPort     *g_sb_sport = NULL;          /* dbi_SafeMessage (takt) */
static struct RastPort    *g_out_rp = NULL;        /* cel WriteChunkyPixels w trybie vsync */
static ULONG               g_vs_flips = 0, g_vs_fail = 0, g_vs_timeouts = 0;
/* Diagnostyka bujania: przesunięcie planu B i odstęp w tyknięciach między
   kolejnymi migawkami (ostatnie SCROLL_RING). */
#define SCROLL_RING 400
static BYTE  g_sr_dx[SCROLL_RING], g_sr_dy[SCROLL_RING];
static UBYTE g_sr_dt[SCROLL_RING];
static ULONG g_sr_n = 0;
struct Library            *P96Base = NULL;   /* nagłówek proto/Picasso96.h deklaruje extern */
static struct Screen      *g_screen = NULL;
static ULONG               g_pal_prev[64];
static ULONG               g_loadrgb[4 + 66 * 3 + 2];
#define SCR_W 320
#define SCR_H 224
static uint8_t g_indexed_own[SCR_W * SCR_H];   /* render w tykaczu (zapas: VBlank z trapu) */
static ULONG   g_rgb[SCR_W * SCR_H];
static ULONG   g_pal_own[64];
static uint8_t *g_indexed = g_indexed_own;
static ULONG   *g_pal = g_pal_own;

/* Migawka klatki zaraz po handlerze VBlank gry (30.11.2026). Wcześniej tykacz
   rysował w chwili tyknięcia, a przy 0% wolnego CPU w locie gra była wtedy
   w połowie aktualizacji VRAM / przewinięcia – tło „bujało się” (zgłoszenie
   użytkownika). Na Mega Drive obraz klatki to stan VDP po przerwaniu VBlank,
   więc rysujemy w zadaniu gry tuż po handlerze, do jednego z dwóch buforów;
   tykacz (wyższy priorytet, gra go nie przerywa) wysyła ostatni gotowy. */
/* Wyrównane do 16 B (MOVE16); loader hunków daje tylko 8, więc ręcznie. */
static uint8_t  g_snap_raw[2 * SCR_W * SCR_H + 16];
static uint8_t *g_snap_idx[2];
static ULONG   g_snap_pal[2][64];
static volatile int   g_snap_ready = -1;
static volatile ULONG g_snap_seq = 0;
static int            g_snap_on = 0;          /* okno otwarte i opcja nie wyłączona */
static ULONG          g_snap_last_tick = 0;   /* tyknięcie ostatniej migawki (zapas po 5 bez) */
static int            g_snap_disabled = 0;    /* opcja NOSNAP: stare zachowanie */
static ULONG          g_snap_fallback = 0;    /* klatek rysowanych jeszcze w tykaczu */
static ULONG g_snap_gen = 0xFFFFFFFFUL, g_snap_same = 0;
static ULONG g_snap_scroll_prev = 0, g_snap_scroll_moves = 0;
static void game_render_snapshot(void)
{
    /* Bez zmian w VDP od poprzedniej migawki: obraz byłby identyczny – pomiń
       render (oszczędza ~10 ms CPU dla gry na klatkach, gdy gra nie zdążyła). */
    g_snap_last_tick = g_tick_count;           /* tykacz: migawki są, bez zapasowego renderu */
    if (md.vdp.gen == g_snap_gen && g_snap_ready >= 0) { g_snap_same++; return; }
    g_snap_gen = md.vdp.gen;
    {   /* diagnostyka płynności: czy przewinięcie planu B zmieniło się */
        ULONG hb = ((ULONG)md.vdp.regs[13] & 0x3F) << 10;
        ULONG sc = ((ULONG)md.vdp.vram[hb + 2] << 24) | ((ULONG)md.vdp.vram[hb + 3] << 16)
                 | ((ULONG)md.vdp.vsram[2] << 8) | md.vdp.vsram[3];
        if (sc != g_snap_scroll_prev) g_snap_scroll_moves++;
        static ULONG prev_tick = 0;
        WORD dx = (WORD)((sc >> 16) & 0xFFFF) - (WORD)((g_snap_scroll_prev >> 16) & 0xFFFF);
        WORD dy = (WORD)(sc & 0xFFFF) - (WORD)(g_snap_scroll_prev & 0xFFFF);
        ULONG k = g_sr_n % SCROLL_RING;
        g_sr_dx[k] = (BYTE)(dx > 127 ? 127 : dx < -127 ? -127 : dx);
        g_sr_dy[k] = (BYTE)(dy > 127 ? 127 : dy < -127 ? -127 : dy);
        g_sr_dt[k] = (UBYTE)(g_tick_count - prev_tick > 255 ? 255 : g_tick_count - prev_tick);
        prev_tick = g_tick_count;
        g_sr_n++;
        g_snap_scroll_prev = sc;
    }
    int w = (g_snap_ready == 0) ? 1 : 0;
    struct EClockVal t0, t1;
    if (TimerBase) ReadEClock(&t0);
    md_render_palette(g_snap_pal[w]);
    md_render_probe = render_probe;
    md_render_frame(g_snap_idx[w]);
    if (TimerBase) {
        ReadEClock(&t1);
        g_t_stage[0] += g_probe_t[0] - t0.ev_lo;
        g_t_stage[1] += g_probe_t[1] - g_probe_t[0];
        g_t_stage[2] += g_probe_t[2] - g_probe_t[1];
        g_t_stage[3] += g_probe_t[3] - g_probe_t[2];
        g_t_stage[4] += g_probe_t[4] - g_probe_t[3];
        g_t_stage[5] += g_probe_t[5] - g_probe_t[4];
        g_t_render += t1.ev_lo - t0.ev_lo;
    }
    g_snap_ready = w;
    g_snap_seq++;
}

/* Okno ARGB na Workbenchu (jak MVP z Musashi), renderowanie w procesie-tykaczu
   = default context, więc Intuition/CyberGfx bez przełączania MMU. */
static UWORD *g_blank_ptr = NULL;            /* pusty wskaźnik myszy (Chip RAM) */
static struct Window *tick_open_window(void)
{
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase       = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    CyberGfxBase  = OpenLibrary("cybergraphics.library", 40);
    if (!IntuitionBase || !GfxBase || !CyberGfxBase) return NULL;
    if (g_clut) {
        /* Reguła D3: cała droga obrazu 8-bit. Ekran P96 320×224×8, okno
           backdrop; paleta LoadRGB32 (kolory 17-19 zostają dla wskaźnika). */
        P96Base = OpenLibrary("Picasso96API.library", 2);
        if (P96Base) {
            ULONG modeID = p96BestModeIDTags(P96BIDTAG_NominalWidth, SCR_W,
                                             P96BIDTAG_NominalHeight, SCR_H,
                                             P96BIDTAG_Depth, 8, TAG_DONE);
            if (modeID != INVALID_ID) {
                struct NameInfo ni;
                g_mode_id = modeID;
                if (GetDisplayInfoData(NULL, (UBYTE *)&ni, sizeof ni, DTAG_NAME, modeID) > 0)
                    strncpy(g_mode_name, (char *)ni.Name, sizeof g_mode_name - 1);
            }
            /* Ekran przez intuition OpenScreenTags z trybem P96, nie p96OpenScreenTags:
               tylko na takim AllocScreenBuffer/ChangeScreenBuffer działa i odpowiedź
               dbi_DispMessage przychodzi przy odświeżeniu HDMI (vsynctest na Amidze 2,
               30.11.2026: 59,9 Hz; na ekranie p96OpenScreenTags AllocScreenBuffer = NULL). */
            if (modeID != INVALID_ID)
                g_screen = OpenScreenTags(NULL, SA_DisplayID, modeID,
                                          SA_Width, SCR_W, SA_Height, SCR_H,
                                          SA_Depth, 8, SA_Quiet, TRUE,
                                          SA_ShowTitle, FALSE, SA_Type, CUSTOMSCREEN,
                                          SA_Title, (ULONG)"Urban Strike", TAG_DONE);
        }
        if (g_screen) {
            memset(g_pal_prev, 0xFF, sizeof(g_pal_prev));
            /* Kolory 17-19 ekranu należą do wskaźnika myszy: kolory gry 17-19
               idą na wolne pióra 64-66 (gra ma 64 kolory). Wcześniej → 16: gradient
               napisów z drugiej linii palety (OPTIONS, menu) miał czarny pas
               (użytkownik 30.11.2026). */
            md_render_index_lut[17] = 64; md_render_index_lut[18] = 65; md_render_index_lut[19] = 66;
            struct Window *fw = OpenWindowTags(NULL,
                WA_CustomScreen, (ULONG)g_screen,
                WA_Left, 0, WA_Top, 0, WA_Width, SCR_W, WA_Height, SCR_H,
                WA_Backdrop, TRUE, WA_Borderless, TRUE, WA_Activate, TRUE,
                WA_RMBTrap, TRUE, WA_IDCMP, IDCMP_RAWKEY | IDCMP_CLOSEWINDOW,
                TAG_DONE);
            /* Gra nie używa myszy: pusty wskaźnik na ekranie gry (użytkownik
               30.11.2026). Obrazek wskaźnika musi leżeć w Chip RAM. */
            if (fw) {
                g_blank_ptr = (UWORD *)AllocVec(16, MEMF_CHIP | MEMF_CLEAR);
                if (g_blank_ptr) SetPointer(fw, g_blank_ptr, 1, 16, 0, 0);
            }
            return fw;
        }
        g_clut = 0;   /* brak P96 / trybu – okno ARGB */
    }
    struct Screen *pub = LockPubScreen(NULL);
    if (!pub) return NULL;
    struct Window *w = OpenWindowTags(NULL,
        WA_Title,       (ULONG)"Urban Strike (natywnie 68060)",
        WA_InnerWidth,  SCR_W, WA_InnerHeight, SCR_H,
        WA_DragBar, TRUE, WA_DepthGadget, TRUE, WA_CloseGadget, TRUE,
        WA_Activate, TRUE, WA_PubScreen, (ULONG)pub,
        WA_IDCMP, IDCMP_CLOSEWINDOW | IDCMP_RAWKEY,
        TAG_DONE);
    UnlockPubScreen(NULL, pub);
    return w;
}

static void tick_close_window(struct Window *w)
{
    if (w && g_blank_ptr) ClearPointer(w);
    if (w) CloseWindow(w);
    if (g_blank_ptr) { FreeVec(g_blank_ptr); g_blank_ptr = NULL; }
    if (g_screen) { CloseScreen(g_screen); g_screen = NULL; }
    if (P96Base) { CloseLibrary(P96Base); P96Base = NULL; }
    if (CyberGfxBase) { CloseLibrary(CyberGfxBase); CyberGfxBase = NULL; }
    if (GfxBase) { CloseLibrary((struct Library *)GfxBase); GfxBase = NULL; }
    if (IntuitionBase) { CloseLibrary((struct Library *)IntuitionBase); IntuitionBase = NULL; }
}

/* Kopia klatki do bitmapy RTG przez MOVE16 (Warp: ~60 MB/s zamiast 35 MB/s
   WriteChunkyPixels). Warunki: CLUT, adres i BytesPerRow podzielne przez 16,
   źródło wyrównane; inaczej 0 i WriteChunkyPixels. Źródło w Fast RAM jest
   w cache copyback, a MOVE16 czyta pamięć – najpierw CacheClearE. */
extern void us_copy_rows16(const void *src, void *dst, ULONG bytesPerRow, ULONG rows, ULONG dstModulo);
static int   g_move16 = 1;                /* opcja NOMOVE16 */
static volatile int g_paused = 0;         /* P: pauza portu (standard klawiszy) */
static ULONG g_bc_toggles = 0;            /* naciśnięcia F9 */
static ULONG g_blit_m16 = 0, g_blit_wcp = 0;
static int blit_move16(struct BitMap *bm, const uint8_t *src)
{
    if (!g_move16 || !bm || ((ULONG)src & 15)) return 0;
    struct RenderInfo ri;
    LONG lock = p96LockBitMap(bm, (UBYTE *)&ri, sizeof ri);
    if (!lock) return 0;
    int ok = 0;
    if (ri.RGBFormat == RGBFB_CLUT && ri.Memory && ((ULONG)ri.Memory & 15) == 0
        && ri.BytesPerRow >= SCR_W && (ri.BytesPerRow & 15) == 0) {
        CacheClearE((APTR)src, SCR_W * SCR_H, CACRF_ClearD);
        us_copy_rows16(src, ri.Memory, SCR_W, SCR_H, (ULONG)ri.BytesPerRow);
        ok = 1;
        g_blit_m16++;
    }
    p96UnlockBitMap(bm, lock);
    return ok;
}

/* Sterowanie ze skryptu (pomiary bez gracza, 30.11.2026): AUTOPAD=plik
   "tyknięcie:przycisk+/-" (up down left right a b c start), ten sam format co
   skrypt wersji PC (tools/autopad/); AUTOQUIT=n – wyjście po n tyknięciach. */
typedef struct { ULONG f; UBYTE btn, down; } ap_evt_t;
#define AP_MAX 4096
static ap_evt_t g_ap[AP_MAX];
static int      g_ap_n = 0, g_ap_i = 0;
static UBYTE    g_ap_pad[8];
static ULONG    g_autoquit = 0;
/* AUTOPOKE=tyknięcie:adres:wartość:rozmiar[,...] (hex adres/wartość) – zapis do
   RAM gry, np. numer kampanii $FF10C0 (long, 0 = Hawaii ... 8 = Casino). */
typedef struct { ULONG f, a, v; int sz; } poke_t;
static poke_t g_poke[32];
static int    g_poke_n = 0;
static void autopoke_parse(const char *s)
{
    while (*s && g_poke_n < 32) {
        unsigned long f, a, v; int sz = 4;
        if (sscanf(s, "%lu:%lx:%lx:%d", &f, &a, &v, &sz) >= 3) {
            g_poke[g_poke_n].f = f; g_poke[g_poke_n].a = a; g_poke[g_poke_n].v = v;
            g_poke[g_poke_n].sz = sz; g_poke_n++;
        }
        const char *c = strchr(s, ',');
        if (!c) break;
        s = c + 1;
    }
}
static void autopoke_apply(void)
{
    for (int i = 0; i < g_poke_n; i++) {
        if (g_poke[i].f != g_tick_count || !md.ram) continue;
        ULONG o = g_poke[i].a & 0xFFFF, v = g_poke[i].v;
        if (g_poke[i].sz == 1) md.ram[o] = (UBYTE)v;
        else if (g_poke[i].sz == 2) { md.ram[o] = (UBYTE)(v >> 8); md.ram[(o + 1) & 0xFFFF] = (UBYTE)v; }
        else { md.ram[o] = (UBYTE)(v >> 24); md.ram[(o + 1) & 0xFFFF] = (UBYTE)(v >> 16);
               md.ram[(o + 2) & 0xFFFF] = (UBYTE)(v >> 8); md.ram[(o + 3) & 0xFFFF] = (UBYTE)v; }
    }
}
static int ap_button(const char *s, int n)
{
    static const char *names[8] = { "up", "down", "left", "right", "a", "b", "c", "start" };
    for (int i = 0; i < 8; i++)
        if ((int)strlen(names[i]) == n && strncmp(s, names[i], n) == 0) return i;
    return -1;
}
static void autopad_load(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    char tok[64]; int tl = 0, c;
    for (;;) {
        c = fgetc(f);
        if (c == EOF || c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            if (tl > 0) {
                tok[tl] = 0;
                char *colon = strchr(tok, ':');
                char sign = tok[tl - 1];
                if (colon && (sign == '+' || sign == '-') && g_ap_n < AP_MAX) {
                    int b = ap_button(colon + 1, (int)(tok + tl - 1 - (colon + 1)));
                    if (b >= 0) {
                        g_ap[g_ap_n].f = (ULONG)atol(tok);
                        g_ap[g_ap_n].btn = (UBYTE)b;
                        g_ap[g_ap_n].down = (sign == '+');
                        g_ap_n++;
                    }
                }
                tl = 0;
            }
            if (c == EOF) break;
        } else if (tl < (int)sizeof tok - 1) tok[tl++] = (char)c;
    }
    fclose(f);
    /* sortowanie po tyknięciu, stabilne (kolejność z pliku przy równych) */
    for (int i = 1; i < g_ap_n; i++) {
        ap_evt_t e = g_ap[i]; int j = i - 1;
        while (j >= 0 && g_ap[j].f > e.f) { g_ap[j + 1] = g_ap[j]; j--; }
        g_ap[j + 1] = e;
    }
}

/* --- Warstwa wejścia (30.11.2026, docs/LAUNCHER.md) ----------------------
   Działania: 0 góra, 1 dół, 2 lewo, 3 prawo, 4 A, 5 B, 6 C, 7 Start (mapa),
   8 pauza, 9 zmiana broni. KEYS=9 kodów hex (działania 0-8), KEY_NEXTWEAPON=,
   CONTROL=KEYBOARD|JOY1|JOY2A|JOY2B|CD32, JOYPORT=n (lowlevel: 1 = port
   joysticka), WEAPONHUD=0/1. Klawiatura działa zawsze; Esc = koniec. */
enum { CTL_KEYBOARD = 0, CTL_JOY1, CTL_JOY2A, CTL_JOY2B, CTL_CD32 };
static int   g_control = CTL_KEYBOARD;
static UBYTE g_keys[10] = { 0x4C, 0x4D, 0x4F, 0x4E, 0x31, 0x32, 0x33, 0x37, 0x19, 0x40 };
static UBYTE g_key_action[128];            /* kod klawisza → działanie + 1 */
static int   g_joyport = 1;
static int   g_weapon_hud = 1;
static int   g_weapon = 0;                 /* wybrana broń dla joysticka: 0 A, 1 B, 2 C */
static ULONG g_joy_prev = 0;
/* pad CD32: przycisk (0 czerwony, 1 niebieski, 2 zielony, 3 żółty, 4 Play, 5 L, 6 R)
   dla działań A, B, C, Start, pauza – PADBTN= z okna startowego */
static UBYTE g_padbtn[5] = { 0, 1, 2, 4, 3 };
static const ULONG g_padbit[7] = { JPF_BUTTON_RED, JPF_BUTTON_BLUE, JPF_BUTTON_GREEN, JPF_BUTTON_YELLOW,
                                   JPF_BUTTON_PLAY, JPF_BUTTON_REVERSE, JPF_BUTTON_FORWARD };
struct Library *LowLevelBase = NULL;

static void input_build_keymap(void)
{
    memset(g_key_action, 0, sizeof g_key_action);
    for (int a = 9; a >= 0; a--) g_key_action[g_keys[a] & 0x7F] = (UBYTE)(a + 1);
}

/* Broń na początek misji (użytkownik 30.11.2026): działko (GUN = A); przy
   JOY2A działko jest pod przyciskiem 1, drugi zaczyna od Hellfire (C). */
static int weapon_default(void) { return g_control == CTL_JOY2A ? 2 : 0; }

static void weapon_next(void)
{
    if (g_control == CTL_JOY2A) g_weapon = (g_weapon == 2) ? 1 : 2;   /* przycisk 1 = A (Gun), drugi: C/B */
    else g_weapon = (g_weapon + 1) % 3;
}

/* Esc nie kończy gry od razu (użytkownik 30.11.2026): pierwsze Esc zatrzymuje
   grę i pokazuje pytanie, drugie Esc kończy, ogień / inny klawisz wraca. */
static volatile int g_esc_ask = 0;
/* Esc zależnie od ekranu (użytkownik 30.11.2026): w misji pytanie i RESET gry do
   menu głównego (g_esc_mode 2), w menu głównym pytanie i koniec gry (1), gdzie
   indziej (OPTIONS, kampania, pilot, mapa, intro) Esc = Start. */
static int g_esc_mode = 1;
static int g_esc_start_pulse = 0;            /* tyknięcia trzymania Startu z Esc */
/* g_restart_req, g_restart_count, g_restart_skip: przy game_reset() wyżej */
static ULONG g_keep_camp = 0; static UBYTE g_keep_pilot = 0;
static int g_in_mission_sticky = 0;          /* misja (zamrożona w pauzie P) */
static int g_esc_was_paused = 0;
static void esc_cancel(void)
{
    g_esc_ask = 0;
    g_paused = g_esc_was_paused; snd_paused = g_paused;
}

/* Menu główne gry ($206A, powrót $2070) przy joysticku: kreska jak w OPTIONS
   przed A / B / C / „Press Start”, góra-dół ją przesuwa, ogień 1 naciska
   wybrany przycisk (użytkownik 30.11.2026). */
#define MENU_MAIN_RET 0x2070UL
static int g_menu_sel = 3;                    /* 0 A, 1 B, 2 C, 3 Start */
static int g_menu_btn = 0;                    /* przycisk MD trzymany od naciśnięcia w menu */
static int menu_main_now(void)
{
    /* joystick i klawiatura (strzałki + Spacja); pad CD32 ma wszystkie przyciski */
    return g_control != CTL_CD32 &&
           g_wait_ret == MENU_MAIN_RET && g_tick_count - g_wait_tick < 10;
}

static ULONG g_dbg_joy_n = 0, g_dbg_red_n = 0, g_dbg_mis_n = 0, g_dbg_menu_n = 0, g_dbg_type = 0;

/* stan okienka zgłoszenia F10 (pełna obsługa niżej, przy tick_frame) */
enum { BUG_NONE = 0, BUG_EDIT, BUG_SEND, BUG_DONE };
static volatile int g_bug = BUG_NONE;
static int g_bug_close_req = 0;            /* joystick zamyka okienko wyniku */

static void input_key(UWORD code, uint8_t *kb)
{
    int down = !(code & 0x80);
    int key = code & 0x7F;
    if (key == 0x45) {                                             /* Esc zależnie od ekranu */
        if (!down) return;
        if (g_esc_ask) {                                           /* drugie Esc = tak */
            if (g_esc_mode == 2) {
                g_esc_ask = 0;
                if (gram_base) {                                   /* kampania i pilot zostają */
                    g_keep_camp = (ULONG)gram_base[0x10C0] << 24 | (ULONG)gram_base[0x10C1] << 16 |
                                  (ULONG)gram_base[0x10C2] << 8 | gram_base[0x10C3];
                    g_keep_pilot = gram_base[0x10A4];
                }
                g_restart_req = 1;
                g_paused = 0; snd_paused = 0;                  /* gra dojdzie do pętli czekania */
            } else g_user_quit = 1;
            return;
        }
        int mm = g_wait_ret == MENU_MAIN_RET && g_tick_count - g_wait_tick < 10;
        if (g_in_mission_sticky || mm) {
            g_esc_mode = g_in_mission_sticky ? 2 : 1;
            g_esc_ask = 1; g_esc_was_paused = g_paused; g_paused = 1; snd_paused = 1;
        } else g_esc_start_pulse = 6;                              /* podmenu, mapa, intro: Start */
        return;
    }
    if (g_esc_ask && down) { esc_cancel(); return; }               /* inny klawisz = nie kończ */
    if (key == 0x58) {                                             /* F9: pomiar planu B */
        if (down) { extern int md_render_bcache; md_render_bcache ^= 1; g_bc_toggles++; }
        return;
    }
    int a = g_key_action[key] - 1;
    if (g_control == CTL_KEYBOARD) {
        /* Klawiatura poza misją jak joystick (użytkownik 30.11.2026): w menu głównym
           strzałki góra/dół przesuwają kreskę, Spacja wybiera; w innych menu
           (demo, OPTIONS, mapa) Spacja = Start. W misji Spacja jak dotąd. */
        static int space_btn = 0;                    /* przycisk MD trzymany Spacją (4..7) */
        int mis = g_mission_tick && g_tick_count - g_mission_tick <= 25;
        if (key == 0x40) {
            if (!down && space_btn) { kb[space_btn] = 0; space_btn = 0; return; }
            if (down && !space_btn && !mis) {
                space_btn = menu_main_now() ? (g_menu_sel < 3 ? 4 + g_menu_sel : 7) : 7;
                kb[space_btn] = 1;
                return;
            }
        }
        if (down && menu_main_now() && (a == 0 || a == 1)) {
            g_menu_sel = (g_menu_sel + (a == 0 ? 3 : 1)) % 4;
            return;
        }
    }
    if (a < 0) {
        /* Joystick: klawisze A, B, C = przyciski A, B, C pada (menu gry: kampania,
           drugi pilot, OPTIONS; użytkownik 30.11.2026), gdy nie mają innej funkcji */
        if (g_control == CTL_JOY1 || g_control == CTL_JOY2A || g_control == CTL_JOY2B) {
            if (key == 0x20) kb[4] = (uint8_t)down;          /* A */
            else if (key == 0x35) kb[5] = (uint8_t)down;     /* B */
            else if (key == 0x33) kb[6] = (uint8_t)down;     /* C */
        }
        return;
    }
    if (a <= 7) kb[a] = (uint8_t)down;
    else if (a == 8) { if (down) { g_paused ^= 1; snd_paused = g_paused; } }
    else if (a == 9) { if (down) weapon_next(); }
}

/* Joystick / pad CD32 → stan przycisków MD (raz na tyknięcie, ReadJoyPort jest wolny). */
static void input_joy(uint8_t *jp)
{
    memset(jp, 0, 8);
    if (g_control == CTL_KEYBOARD || !LowLevelBase) return;
    ULONG st = ReadJoyPort(g_joyport);
    ULONG rise = st & ~g_joy_prev;
    g_joy_prev = st;
    if ((st & JP_TYPE_MASK) == JP_TYPE_NOTAVAIL) return;
    jp[0] = (st & JPF_JOY_UP) != 0;   jp[1] = (st & JPF_JOY_DOWN) != 0;
    jp[2] = (st & JPF_JOY_LEFT) != 0; jp[3] = (st & JPF_JOY_RIGHT) != 0;
    int red = (st & JPF_BUTTON_RED) != 0, blue = (st & JPF_BUTTON_BLUE) != 0;
    g_dbg_joy_n++; if (red) g_dbg_red_n++; g_dbg_type = st & JP_TYPE_MASK;
    if (g_mission_tick && g_tick_count - g_mission_tick <= 25) g_dbg_mis_n++;
    if (menu_main_now()) g_dbg_menu_n++;
    {   /* początek misji po ≥ 10 s poza nią (menu, odprawa) → broń domyślna;
           krótkie zajrzenie na mapę nie zmienia broni */
        static int prev_mis = 0;
        static ULONG out_since = 0;
        int mis = g_mission_tick && g_tick_count - g_mission_tick <= 25;
        if (mis && !prev_mis && g_tick_count - out_since >= 600) g_weapon = weapon_default();
        if (!mis && prev_mis) out_since = g_tick_count;
        prev_mis = mis;
    }
    if (g_bug != BUG_NONE) {                                  /* okienko zgłoszenia: joystick tylko zamyka wynik */
        if ((rise & (JPF_BUTTON_RED | JPF_BUTTON_BLUE)) && g_bug == BUG_DONE) g_bug_close_req = 1;
        memset(jp, 0, 8);
        return;
    }
    if (g_esc_ask) {                                          /* pytanie po Esc: ogień = nie kończ */
        if (rise & (JPF_BUTTON_RED | JPF_BUTTON_BLUE | JPF_BUTTON_PLAY)) esc_cancel();
        memset(jp, 0, 8);
        return;
    }
    if (g_menu_btn) {                                         /* naciśnięcie z menu trwa do puszczenia */
        if (red) { memset(jp, 0, 8); jp[g_menu_btn] = 1; return; }
        g_menu_btn = 0;
    }
    if (menu_main_now()) {
        if (rise & JPF_JOY_UP)   g_menu_sel = (g_menu_sel + 3) % 4;
        if (rise & JPF_JOY_DOWN) g_menu_sel = (g_menu_sel + 1) % 4;
        memset(jp, 0, 8);
        if (rise & JPF_BUTTON_RED) { g_menu_btn = g_menu_sel < 3 ? 4 + g_menu_sel : 7; jp[g_menu_btn] = 1; }
        return;
    }
    /* Poza misją (menu, demo, odprawa, mapa) ogień 1 joysticka = Start
       (użytkownik 30.11.2026: demo kończy się ogniem 1). Misja = pętla lotu
       w ostatnich 25 tyknięciach, jak dla napisu broni. */
    int in_mission = g_mission_tick && g_tick_count - g_mission_tick <= 25;
    if (!in_mission && g_control != CTL_CD32) {
        jp[7] = (uint8_t)red;
        return;
    }
    switch (g_control) {
    case CTL_JOY1:  if (red) jp[4 + g_weapon] = 1; break;
    case CTL_JOY2A: if (red) jp[4] = 1; if (blue) jp[4 + g_weapon] = 1; break;   /* 1 = Gun, 2 = Hellfire/Hydra */
    case CTL_JOY2B: if (red) jp[4 + g_weapon] = 1; if (rise & JPF_BUTTON_BLUE) weapon_next(); break;
    case CTL_CD32:
        for (int k = 0; k < 4; k++) jp[4 + k] = (st & g_padbit[g_padbtn[k]]) != 0;   /* A, B, C, Start */
        if (rise & g_padbit[g_padbtn[4]]) { g_paused ^= 1; snd_paused = g_paused; }  /* pauza */
        break;
    }
}

/* Napisy z bronią przycisków joysticka w prawym górnym rogu klatki
   (30.11.2026, prośba użytkownika: małe, jeden pod drugim, bez tła):
   jeden przycisk albo „Fire + Change” – „FIRE1: <wybrana>”, dwa przyciski
   A + B/C – „FIRE1: GUN” i pod nim „FIRE2: <B/C>”, oba od tego samego X. Czcionka 3×4,
   najjaśniejszy kolor palety gry z cieniem w najciemniejszym (+1, +1). */
static const char g_hud_chars[] = "ADEFGHILNRUY12: ";
static const uint8_t g_hud_font[16][4] = {          /* 3×4 */
    { 2, 5, 7, 5 },   /* A */
    { 6, 5, 5, 6 },   /* D */
    { 7, 6, 4, 7 },   /* E */
    { 7, 4, 6, 4 },   /* F */
    { 3, 4, 5, 3 },   /* G */
    { 5, 7, 5, 5 },   /* H */
    { 7, 2, 2, 7 },   /* I */
    { 4, 4, 4, 7 },   /* L */
    { 6, 5, 5, 5 },   /* N */
    { 6, 5, 6, 5 },   /* R */
    { 5, 5, 5, 7 },   /* U */
    { 5, 5, 2, 2 },   /* Y */
    { 2, 6, 2, 2 },   /* 1 */
    { 6, 1, 2, 7 },   /* 2 */
    { 0, 2, 0, 2 },   /* : */
    { 0, 0, 0, 0 },   /* spacja */
};
/* przyciski portu (w misji A i C zamienione względem gry, patrz md_pad1_set):
   A = GUN, B = HYDRA, C = HELLFIRE (użytkownik 30.11.2026) */
static const char *const g_hud_name[3] = { "GUN", "HYDRA", "HELLFIRE" };

static void hud_text(uint8_t *fb, int x0, int y0, const char *txt, int col)
{
    int n = (int)strlen(txt);
    for (int k = 0; k < n; k++) {
        const char *cp = strchr(g_hud_chars, txt[k]);
        const uint8_t *g = g_hud_font[cp ? (int)(cp - g_hud_chars) : 15];
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 3; x++)
                if (g[y] & (4 >> x)) fb[(y0 + y) * 320 + x0 + k * 4 + x] = (uint8_t)col;
    }
}

static void weapon_hud(uint8_t *fb, const ULONG *pal)
{
    if (!g_weapon_hud || g_control == CTL_KEYBOARD || g_control == CTL_CD32) return;
    /* tylko w trakcie misji: gra była w pętli lotu w ostatnich 25 tyknięciach
       (menu, odprawy, mapa – pętla $FF0420) */
    if (g_mission_tick == 0 || g_tick_count - g_mission_tick > 25) return;
    int hi = 1, lo = 1; ULONG lhi = 0, llo = 0xFFFFFFFFUL;
    for (int i = 1; i < 64; i++) {                 /* najjaśniejszy / najciemniejszy kolor palety */
        if (i >= 17 && i <= 19) continue;          /* kolory wskaźnika myszy */
        ULONG c = pal[i], l = ((c >> 16) & 0xFF) * 3 + ((c >> 8) & 0xFF) * 6 + (c & 0xFF);
        if (l > lhi) { lhi = l; hi = i; }
        if (l < llo) { llo = l; lo = i; }
    }
    if (g_clut) { hi = PEN_WHITE; lo = PEN_BLACK; }    /* stałe kolory nakładek */
    char l1[24], l2[24];
    l2[0] = 0;
    if (g_control == CTL_JOY2A) {
        snprintf(l1, sizeof l1, "FIRE1: %s", g_hud_name[0]);
        snprintf(l2, sizeof l2, "FIRE2: %s", g_hud_name[g_weapon]);
    } else
        snprintf(l1, sizeof l1, "FIRE1: %s", g_hud_name[g_weapon]);
    /* oba wiersze od tego samego X, dosunięte do prawej według dłuższego */
    int n = (int)strlen(l1), n2 = (int)strlen(l2);
    if (n2 > n) n = n2;
    int x0 = 320 - 4 - (n * 4 - 1), y0 = 4;
    hud_text(fb, x0 + 1, y0 + 1, l1, lo);
    hud_text(fb, x0, y0, l1, hi);
    if (l2[0]) {
        hud_text(fb, x0 + 1, y0 + 7, l2, lo);
        hud_text(fb, x0, y0 + 6, l2, hi);
    }
}

/* Najjaśniejszy i najciemniejszy kolor palety gry (bez 17-19 wskaźnika). */
static void pal_hi_lo(const ULONG *pal, int *hi, int *lo)
{
    ULONG lhi = 0, llo = 0xFFFFFFFFUL;
    *hi = *lo = 1;
    for (int i = 1; i < 64; i++) {
        if (i >= 17 && i <= 19) continue;
        ULONG c = pal[i], l = ((c >> 16) & 0xFF) * 3 + ((c >> 8) & 0xFF) * 6 + (c & 0xFF);
        if (l > lhi) { lhi = l; *hi = i; }
        if (l < llo) { llo = l; *lo = i; }
    }
}

/* Nakładki portu (napis broni, okienka Esc i F10): na ekranie 8-bit stałe pióra
   67 = czarny, 68 = biały (ustawiane razem z paletą gry), bo jasność palety gry
   bywa wyrównana i tekst ginął (menu główne, 30.11.2026). Okno ARGB: z palety gry. */
static void overlay_pens(const ULONG *pal, int *hi, int *lo)
{
    if (g_clut) { *hi = PEN_WHITE; *lo = PEN_BLACK; }
    else pal_hi_lo(pal, hi, lo);
}

/* Kreska wyboru w menu głównym: przed „A:”, „B:”, „C:” (kolumna 4, wiersze
   8 / 13 / 18 skryptu ekranu $7CA2C, litery 16 px) i przed „Press Start To
   Play” (kolumna 9, wiersz 24, litery 8 px). */
static void menu_cursor(uint8_t *fb, const ULONG *pal)
{
    /* kreska 9×3 jak w OPTIONS; przy „Press Start” 8×2 (mniejsze litery) –
       wcześniej 6×2 przy Start była niewidoczna (użytkownik 30.11.2026) */
    static const short cx[4] = { 30, 30, 30, 69 }, cy[4] = { 70, 110, 150, 195 };
    static const short cw[4] = { 9, 9, 9, 8 }, ch[4] = { 3, 3, 3, 2 };
    int hi, lo;
    if (!menu_main_now()) return;
    pal_hi_lo(pal, &hi, &lo);
    int x0 = cx[g_menu_sel], y0 = cy[g_menu_sel];
    for (int y = 0; y < ch[g_menu_sel]; y++)
        for (int x = 0; x < cw[g_menu_sel]; x++) {
            fb[(y0 + y + 1) * 320 + x0 + x + 1] = (uint8_t)lo;
            fb[(y0 + y) * 320 + x0 + x] = (uint8_t)hi;
        }
}

/* Pytanie po Esc, czcionka 5×7, okienko na środku klatki. */
static const char g_f57_chars[] = "ACEFGIKMNOQRSTUY?: ";
static const uint8_t g_f57[19][7] = {
    { 0x0E,0x11,0x11,0x1F,0x11,0x11,0x11 }, { 0x0E,0x11,0x10,0x10,0x10,0x11,0x0E },   /* A C */
    { 0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F }, { 0x1F,0x10,0x10,0x1E,0x10,0x10,0x10 },   /* E F */
    { 0x0E,0x11,0x10,0x17,0x11,0x11,0x0F }, { 0x0E,0x04,0x04,0x04,0x04,0x04,0x0E },   /* G I */
    { 0x11,0x12,0x14,0x18,0x14,0x12,0x11 }, { 0x11,0x1B,0x15,0x15,0x11,0x11,0x11 },   /* K M */
    { 0x11,0x19,0x15,0x13,0x11,0x11,0x11 }, { 0x0E,0x11,0x11,0x11,0x11,0x11,0x0E },   /* N O */
    { 0x0E,0x11,0x11,0x11,0x15,0x12,0x0D }, { 0x1E,0x11,0x11,0x1E,0x14,0x12,0x11 },   /* Q R */
    { 0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E }, { 0x1F,0x04,0x04,0x04,0x04,0x04,0x04 },   /* S T */
    { 0x11,0x11,0x11,0x11,0x11,0x11,0x0E }, { 0x11,0x11,0x0A,0x04,0x04,0x04,0x04 },   /* U Y */
    { 0x0E,0x11,0x01,0x02,0x04,0x00,0x04 }, { 0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00 },   /* ? : */
    { 0,0,0,0,0,0,0 },                                                                 /* spacja */
};
static void f57_text(uint8_t *fb, int x0, int y0, const char *t, int col)
{
    for (int k = 0; t[k]; k++) {
        const char *cp = strchr(g_f57_chars, t[k]);
        const uint8_t *g = g_f57[cp ? (int)(cp - g_f57_chars) : 18];
        for (int y = 0; y < 7; y++)
            for (int x = 0; x < 5; x++)
                if (g[y] & (0x10 >> x)) fb[(y0 + y) * 320 + x0 + k * 6 + x] = (uint8_t)col;
    }
}
static void f57_str(uint8_t *fb, int x0, int y0, const char *t, int n, int col);
static void esc_box(uint8_t *fb, const ULONG *pal)
{
    static const char *const lq[3] = { "QUIT THE GAME?", "ESC: YES", "FIRE OR KEY: NO" };
    static const char *const lm[3] = { "QUIT THE MISSION?", "ESC: YES, TO THE MAIN MENU", "FIRE OR KEY: NO" };
    const char *const *ln = g_esc_mode == 2 ? lm : lq;
    int hi, lo;
    if (!g_esc_ask) return;
    overlay_pens(pal, &hi, &lo);
    int w = 26 * 6 - 1 + 16, h = 3 * 11 - 4 + 16;
    int x0 = (320 - w) / 2, y0 = (224 - h) / 2;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int edge = (y == 0 || y == h - 1 || x == 0 || x == w - 1);
            fb[(y0 + y) * 320 + x0 + x] = (uint8_t)(edge ? hi : lo);
        }
    for (int i = 0; i < 3; i++) {
        int tw = (int)strlen(ln[i]) * 6 - 1;
        f57_str(fb, x0 + (w - tw) / 2, y0 + 8 + i * 11, ln[i], 40, hi);
    }
}

/* ===================== Zgłoszenie błędu (F10) =====================
   (użytkownik 30.11.2026; PORTING_PLAN faza 5, GAME_SERVER.md)
   F10 zatrzymuje grę i zapisuje w <katalog gry>/user/bugNNN/: bugNNN.txt (wersja,
   Amiga, ustawienia, stan gry, opis gracza), bugNNN-screen.bmp (klatka 8 bit)
   i bugNNN.bin (stan maszyny: RAM gry, VRAM, CRAM, VSRAM, rejestry VDP, RAM Z80).
   Gdy działa TCP/IP: okienko w grze (e-mail, opis do 1000 znaków), Return =
   wysłanie na serwer gier (report.c, osobny proces), Esc = bez wysyłania. */
static void nlog(const char *fmt, ...);
#include "../version.h"
static const char us_vers[] __attribute__((used)) = "$VER: UrbanStrikeNative " US_VERSION " (" US_DATE ")";
static char g_gamedir[256] = "";              /* katalog gry, z ':' lub '/' na końcu */
static char g_report_host[64] = "83.12.152.135";
static int  g_report_port = 6810;
static int  g_bug_mission = 0;              /* czy w misji w chwili F10 */
static ULONG g_bug_tick = 0;
static int  g_bug_was_paused = 0, g_bug_field = 1, g_bug_n = 0, g_bug_net = 0;
static char g_bug_email[81] = "", g_bug_text[1001] = "", g_bug_msg[96] = "", g_bug_msg2[64] = "";
static char g_bug_file[3][300];
static const char *const g_ctl_name[5] = { "keyboard", "joystick 1 button", "joystick 2 buttons (gun + hellfire/hydra)",
                                           "joystick 2 buttons (fire + change)", "CD32 pad" };

static void bug_machine(char *b, int n)
{
    UWORD af = SysBase->AttnFlags;
    const char *cpu = (af & AFF_68060) ? "68060" : (af & AFF_68040) ? "68040" : (af & AFF_68030) ? "68030" : "68020";
    int warp = 0;
    struct Library *eb = OpenLibrary("expansion.library", 37);
    if (eb) {
        struct Library *ExpansionBase = eb;
        warp = FindConfigDev(NULL, 0x1400, 101) != NULL;     /* Warp: producent $1400, produkt 101 */
        CloseLibrary(eb);
    }
    snprintf(b, n, "%s%s, Kickstart %d.%d, Fast %lu MB, Chip %lu KB, %s %lu.%lu Hz, sound %s, control %s",
             cpu, warp ? " Warp" : "", (int)SysBase->LibNode.lib_Version, (int)SysBase->SoftVer,
             (unsigned long)(AvailMem(MEMF_FAST | MEMF_TOTAL) >> 20),
             (unsigned long)(AvailMem(MEMF_CHIP | MEMF_TOTAL) >> 10),
             g_clut ? "RTG 8-bit screen" : "window", (unsigned long)(g_disp_hz10 / 10), (unsigned long)(g_disp_hz10 % 10),
             snd_use_ahi == 1 ? "AHI" : "Paula", g_ctl_name[g_control]);
}

static int bug_write(const char *path, const void *d, ULONG len)
{
    BPTR f = Open((STRPTR)path, MODE_NEWFILE);
    if (!f) return 0;
    LONG w = Write(f, (APTR)d, len);
    Close(f);
    return w == (LONG)len;
}

static void bug_mkdir(const char *path)
{
    BPTR l = Lock((STRPTR)path, ACCESS_READ);
    if (!l) l = CreateDir((STRPTR)path);
    if (l) UnLock(l);
}

static void put_le32(uint8_t *p, ULONG v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* klatka 8 bit (indeksy portu, kolory 17-19 gry w 64-66) jako BMP */
static int bug_save_bmp(const char *path, const uint8_t *idx, const ULONG *pal)
{
    static uint8_t hdr[54 + 1024];
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    put_le32(hdr + 2, sizeof hdr + SCR_W * SCR_H);
    put_le32(hdr + 10, sizeof hdr);
    put_le32(hdr + 14, 40); put_le32(hdr + 18, SCR_W); put_le32(hdr + 22, SCR_H);
    hdr[26] = 1; hdr[28] = 8;
    put_le32(hdr + 34, SCR_W * SCR_H); put_le32(hdr + 46, 256);
    for (int i = 0; i < 69; i++) {
        ULONG c = i < 64 ? pal[i] : i < 67 ? pal[17 + (i - 64)] : i == PEN_BLACK ? 0 : 0xFFFFFF;
        hdr[54 + i * 4 + 0] = c & 0xFF; hdr[54 + i * 4 + 1] = (c >> 8) & 0xFF; hdr[54 + i * 4 + 2] = (c >> 16) & 0xFF;
    }
    BPTR f = Open((STRPTR)path, MODE_NEWFILE);
    if (!f) return 0;
    int ok = Write(f, hdr, sizeof hdr) == (LONG)sizeof hdr;
    for (int y = SCR_H - 1; y >= 0 && ok; y--) ok = Write(f, (APTR)(idx + y * SCR_W), SCR_W) == SCR_W;
    Close(f);
    return ok;
}

/* stan maszyny (big endian jak na Amidze): "USBUG1\0\0", potem kolejno
   RAM gry 64 KB, VRAM 64 KB, CRAM 128, VSRAM 80, rejestry VDP 24, RAM Z80 8 KB */
static int bug_save_bin(const char *path)
{
    BPTR f = Open((STRPTR)path, MODE_NEWFILE);
    if (!f) return 0;
    int ok = Write(f, "USBUG1\0\0", 8) == 8;
    if (ok && gram_base) ok = Write(f, gram_base, 0x10000) == 0x10000;
    if (ok) ok = Write(f, md.vdp.vram, sizeof md.vdp.vram) == (LONG)sizeof md.vdp.vram;
    if (ok) ok = Write(f, md.vdp.cram, sizeof md.vdp.cram) == (LONG)sizeof md.vdp.cram;
    if (ok) ok = Write(f, md.vdp.vsram, sizeof md.vdp.vsram) == (LONG)sizeof md.vdp.vsram;
    if (ok) ok = Write(f, md.vdp.regs, sizeof md.vdp.regs) == (LONG)sizeof md.vdp.regs;
    if (ok) ok = Write(f, md.z80_ram, sizeof md.z80_ram) == (LONG)sizeof md.z80_ram;
    Close(f);
    return ok;
}

static void bug_save_txt(void)
{
    static char t[2400];
    char mach[200];
    bug_machine(mach, sizeof mach);
    ULONG camp = gram_base ? ((ULONG)gram_base[0x10C0] << 24 | (ULONG)gram_base[0x10C1] << 16 |
                              (ULONG)gram_base[0x10C2] << 8 | gram_base[0x10C3]) : 0;
    int n = snprintf(t, sizeof t,
        "Urban Strike for Amiga %s - bug report bug%03d\n"
        "Machine: %s\n"
        "System: %s, rotor %s\n"
        "Game: tick %lu, campaign %lu, in mission %s, weapon %d, last wait $%06lX\n"
        "\nWhat happened:\n%s\n",
        US_VERSION, g_bug_n, mach, md.ntsc ? "NTSC 60 Hz" : "PAL 50 Hz",
        snd_rotor_set == 10 ? "real" : "MD", (unsigned long)g_bug_tick, (unsigned long)camp,
        g_bug_mission ? "yes" : "no", g_weapon,
        (unsigned long)g_wait_ret, g_bug_text[0] ? g_bug_text : "(not written)");
    bug_write(g_bug_file[0], t, n > 0 ? (ULONG)n : 0);
}

static void bug_prefs_path(char *b, int n) { snprintf(b, n, "%suser/report.prefs", g_gamedir); }

static void bug_start(void)
{
    char dir[300], p[300];
    if (g_bug != BUG_NONE) return;
    if (g_esc_ask) esc_cancel();
    g_bug_mission = g_mission_tick && g_tick_count - g_mission_tick <= 25;
    g_bug_tick = g_tick_count;
    g_bug_was_paused = g_paused; g_paused = 1; snd_paused = 1;
    snprintf(dir, sizeof dir, "%suser", g_gamedir);
    bug_mkdir(dir);
    for (g_bug_n = 1; g_bug_n < 1000; g_bug_n++) {             /* pierwsza wolna szuflada bugNNN */
        snprintf(p, sizeof p, "%suser/bug%03d", g_gamedir, g_bug_n);
        BPTR l = Lock((STRPTR)p, ACCESS_READ);
        if (!l) break;
        UnLock(l);
    }
    bug_mkdir(p);
    snprintf(g_bug_file[0], sizeof g_bug_file[0], "%s/bug%03d.txt", p, g_bug_n);
    snprintf(g_bug_file[1], sizeof g_bug_file[1], "%s/bug%03d-screen.bmp", p, g_bug_n);
    snprintf(g_bug_file[2], sizeof g_bug_file[2], "%s/bug%03d.bin", p, g_bug_n);
    g_bug_text[0] = 0;
    int ok = bug_save_bmp(g_bug_file[1], g_indexed, g_pal) & bug_save_bin(g_bug_file[2]);
    bug_save_txt();
    nlog("[bug] F10: %s (%s)\n", p, ok ? "zapisane" : "BŁĄD zapisu");
    g_bug_net = us_report_network();
    if (g_bug_net && ok) {
        BPTR f;                                                 /* zapamiętany e-mail */
        bug_prefs_path(p, sizeof p);
        g_bug_email[0] = 0;
        if ((f = Open((STRPTR)p, MODE_OLDFILE))) {
            LONG r = Read(f, g_bug_email, sizeof g_bug_email - 1);
            g_bug_email[r > 0 ? r : 0] = 0;
            for (char *c = g_bug_email; *c; c++) if (*c == '\n' || *c == '\r') { *c = 0; break; }
            Close(f);
        }
        g_bug_field = 1;                                        /* od razu opis */
        g_bug = BUG_EDIT;
    } else {
        snprintf(g_bug_msg, sizeof g_bug_msg, ok ? "SAVED AS USER/BUG%03d." : "COULD NOT SAVE USER/BUG%03d!", g_bug_n);
        snprintf(g_bug_msg2, sizeof g_bug_msg2, ok ? "NO TCP/IP: SEND THE FILES BY E-MAIL." : "");
        g_bug = BUG_DONE;
    }
}

static void bug_close(void)
{
    g_bug = BUG_NONE;
    g_paused = g_bug_was_paused; snd_paused = g_paused;
}

static void bug_send(void)
{
    char p[300], mach[200], ver[24];
    bug_save_txt();                                             /* z opisem gracza */
    bug_prefs_path(p, sizeof p);
    bug_write(p, g_bug_email, strlen(g_bug_email));
    bug_machine(mach, sizeof mach);
    snprintf(ver, sizeof ver, "UrbanStrike-%s", US_VERSION);
    const char *files[3] = { g_bug_file[0], g_bug_file[1], g_bug_file[2] };
    if (us_report_send(g_report_host, g_report_port, ver, g_bug_email, g_bug_text, mach, files, 3)) {
        g_bug = BUG_SEND;
        nlog("[bug] wysyłka bug%03d na %s:%d\n", g_bug_n, g_report_host, g_report_port);
    } else {
        snprintf(g_bug_msg, sizeof g_bug_msg, "COULD NOT START SENDING.");
        snprintf(g_bug_msg2, sizeof g_bug_msg2, "THE FILES ARE IN USER/BUG%03d.", g_bug_n);
        g_bug = BUG_DONE;
    }
}

static void bug_key(UWORD code, UWORD qual)
{
    int key = code & 0x7F;
    if (code & 0x80) return;
    if (g_bug == BUG_DONE) { bug_close(); return; }
    if (g_bug != BUG_EDIT) return;
    if (key == 0x45) { bug_save_txt(); bug_close(); return; }  /* Esc: bez wysyłania */
    if (key == 0x42) { g_bug_field ^= 1; return; }             /* Tab */
    if (key == 0x44 || key == 0x43) { bug_send(); return; }    /* Return / Enter */
    char *s = g_bug_field ? g_bug_text : g_bug_email;
    int max = g_bug_field ? 1000 : 80, len = strlen(s);
    if (key == 0x41) { if (len) s[len - 1] = 0; return; }      /* Backspace */
    struct InputEvent ie;
    char buf[8];
    memset(&ie, 0, sizeof ie);
    ie.ie_Class = IECLASS_RAWKEY; ie.ie_Code = code; ie.ie_Qualifier = qual;
    LONG n = KeymapBase ? MapRawKey(&ie, (STRPTR)buf, sizeof buf, NULL) : 0;
    for (LONG i = 0; i < n && len < max; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (c < 32 || c > 126) continue;                        /* czcionka: ASCII */
        if (!g_bug_field && !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                              c == '@' || c == '.' || c == '_' || c == '-' || c == '+')) continue;
        s[len++] = (char)c; s[len] = 0;
    }
}

static void f57_str(uint8_t *fb, int x0, int y0, const char *t, int n, int col)
{
    for (int k = 0; k < n && t[k]; k++) {
        unsigned char c = (unsigned char)t[k];
        const unsigned char *g = g_font57[(c >= 32 && c < 128) ? c - 32 : '?' - 32];
        for (int y = 0; y < 7; y++)
            for (int x = 0; x < 5; x++)
                if (g[y] & (0x10 >> x)) fb[(y0 + y) * 320 + x0 + k * 6 + x] = (uint8_t)col;
    }
}

static void bug_box(uint8_t *fb, const ULONG *pal)
{
    if (g_bug == BUG_NONE) return;
    int hi, lo;
    char t[64];
    overlay_pens(pal, &hi, &lo);
    const int X0 = 6, Y0 = 20, W = 308, H = 192;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            fb[(Y0 + y) * 320 + X0 + x] = (uint8_t)((y == 0 || y == H - 1 || x == 0 || x == W - 1) ? hi : lo);
    snprintf(t, sizeof t, "BUG REPORT BUG%03d - URBAN STRIKE %s", g_bug_n, US_VERSION);
    f57_str(fb, X0 + 6, Y0 + 6, t, 50, hi);
    if (g_bug == BUG_EDIT) {
        int blink = (g_tick_count / 20) & 1;
        f57_str(fb, X0 + 6, Y0 + 22, "YOUR E-MAIL (OPTIONAL):", 50, hi);
        int el = strlen(g_bug_email), es = el > 48 ? el - 48 : 0;
        f57_str(fb, X0 + 6, Y0 + 32, g_bug_email + es, 48, hi);
        if (g_bug_field == 0 && blink) f57_str(fb, X0 + 6 + (el - es) * 6, Y0 + 32, "_", 1, hi);
        if (g_bug_field == 0) f57_str(fb, X0, Y0 + 32, ">", 1, hi);
        snprintf(t, sizeof t, "WHAT HAPPENED? (%d / 1000)", (int)strlen(g_bug_text));
        f57_str(fb, X0 + 6, Y0 + 48, t, 50, hi);
        if (g_bug_field == 1) f57_str(fb, X0, Y0 + 58, ">", 1, hi);
        /* zawijanie między słowami po 49 znaków, widać ostatnie 11 wierszy */
        static short ls[40], ll[40];
        int nl = 0, pos = 0, tl = strlen(g_bug_text);
        while (nl < 40) {
            int rem = tl - pos, len = rem > 49 ? 49 : rem;
            if (rem > 49) { int k = len; while (k > 0 && g_bug_text[pos + k] != ' ') k--; if (k > 0) len = k; }
            ls[nl] = pos; ll[nl] = len; nl++;
            pos += len;
            while (pos < tl && g_bug_text[pos] == ' ' && rem > 49) pos++;
            if (pos >= tl) break;
        }
        int first = nl > 11 ? nl - 11 : 0;
        for (int i = first; i < nl; i++) f57_str(fb, X0 + 6, Y0 + 58 + (i - first) * 10, g_bug_text + ls[i], ll[i], hi);
        if (g_bug_field == 1 && blink) {
            int i = nl - 1;
            f57_str(fb, X0 + 6 + ll[i] * 6 + (ll[i] == 49 ? -6 : 0), Y0 + 58 + (i - first) * 10, "_", 1, hi);
        }
        f57_str(fb, X0 + 6, Y0 + H - 12, "RETURN: SEND  TAB: E-MAIL/TEXT  ESC: CANCEL", 50, hi);
    } else if (g_bug == BUG_SEND) {
        f57_str(fb, X0 + 6, Y0 + 80, "SENDING THE REPORT TO THE GAME SERVER...", 50, hi);
    } else {
        f57_str(fb, X0 + 6, Y0 + 70, g_bug_msg, 50, hi);
        f57_str(fb, X0 + 6, Y0 + 82, g_bug_msg2, 50, hi);
        f57_str(fb, X0 + 6, Y0 + H - 12, "PRESS ANY KEY TO GO ON PLAYING.", 50, hi);
    }
}

static void bug_poll(void)
{
    char r[64];
    int ok;
    if (g_bug != BUG_SEND || !us_report_result(r, sizeof r, &ok)) return;
    if (ok) {
        snprintf(g_bug_msg, sizeof g_bug_msg, "REPORT NO. %s SENT. THANK YOU!", r);
        g_bug_msg2[0] = 0;
    } else {
        snprintf(g_bug_msg, sizeof g_bug_msg, "NOT SENT: %.50s", r);
        snprintf(g_bug_msg2, sizeof g_bug_msg2, "THE FILES ARE IN USER/BUG%03d.", g_bug_n);
    }
    nlog("[bug] wynik wysyłki: %s %s\n", ok ? "OK nr" : "BŁĄD", r);
    g_bug = BUG_DONE;
}

static void tick_frame(struct Window *w, uint8_t *pad)
{
    struct IntuiMessage *msg;
    while ((msg = (struct IntuiMessage *)GetMsg(w->UserPort))) {
        ULONG cls = msg->Class; UWORD code = msg->Code, qual = msg->Qualifier;
        ReplyMsg((struct Message *)msg);
        if (cls == IDCMP_CLOSEWINDOW) g_user_quit = 1;
        if (cls == IDCMP_RAWKEY) {
            if (g_bug != BUG_NONE) bug_key(code, qual);            /* okienko zgłoszenia ma klawisze */
            else if (code == 0x59) bug_start();                     /* F10 */
            else input_key(code, pad);
        }
    }
    bug_poll();
    uint8_t jp[8];
    input_joy(jp);
    if (g_bug_close_req) { g_bug_close_req = 0; if (g_bug == BUG_DONE) bug_close(); }
    while (g_ap_i < g_ap_n && g_ap[g_ap_i].f <= g_tick_count) {
        g_ap_pad[g_ap[g_ap_i].btn] = g_ap[g_ap_i].down;
        g_ap_i++;
    }
    if (g_autoquit && g_tick_count >= g_autoquit) g_user_quit = 1;
    if (g_poke_n) autopoke_apply();
    /* Bronie portu (użytkownik 30.11.2026): A = GUN, B = HYDRA, C = HELLFIRE.
       Gra ma A = Hellfire, C = działko (a jej ustawienie BUTTONS zna tylko
       przesunięcia, bez tego układu), więc w misji port zamienia przyciski
       A i C. W menu A / B / C zostają jak w grze (kampania, pilot, OPTIONS). */
    if (!g_paused) g_in_mission_sticky = g_mission_tick && g_tick_count - g_mission_tick <= 25;
    int start_extra = 0;
    if (g_esc_start_pulse) { g_esc_start_pulse--; start_extra = 1; }   /* Esc w podmenu = Start */
    if (g_restart_skip) {
        /* po RESET gry: Start co 30 tyknięć przewija logo i intro do menu głównego;
           kampania i pilot sprzed RESET-u wpisywane, aż menu się pojawi */
        if (gram_base) {
            gram_base[0x10C0] = g_keep_camp >> 24; gram_base[0x10C1] = g_keep_camp >> 16;
            gram_base[0x10C2] = g_keep_camp >> 8;  gram_base[0x10C3] = g_keep_camp;
            gram_base[0x10A4] = g_keep_pilot;
        }
        if (g_wait_ret == MENU_MAIN_RET && g_tick_count - g_wait_tick < 10) g_restart_skip = 0;
        else if (++g_restart_skip > 3000) g_restart_skip = 0;          /* zapas: ok. 50 s */
        else if ((g_restart_skip % 30) < 4) start_extra = 1;
    }
    int ka = pad[4] | g_ap_pad[4] | jp[4], kc = pad[6] | g_ap_pad[6] | jp[6];
    if (g_mission_tick && g_tick_count - g_mission_tick <= 25) { int t = ka; ka = kc; kc = t; }
    md_pad1_set(pad[0] | g_ap_pad[0] | jp[0], pad[1] | g_ap_pad[1] | jp[1], pad[2] | g_ap_pad[2] | jp[2],
                pad[3] | g_ap_pad[3] | jp[3], ka, pad[5] | g_ap_pad[5] | jp[5],
                kc, pad[7] | g_ap_pad[7] | jp[7] | start_extra);
    struct EClockVal t0, t1, t2, t3;
    if (TimerBase) ReadEClock(&t0);
    static ULONG last_seq = 0;
    if (g_snap_on && g_snap_seq != last_seq && g_snap_ready >= 0) {
        /* migawka z zadania gry (po handlerze VBlank) – spójny stan klatki */
        int r = g_snap_ready;
        last_seq = g_snap_seq;
        g_snap_last_tick = g_tick_count;
        g_pal = g_snap_pal[r];
        g_indexed = g_snap_idx[r];
    } else if (g_snap_on && g_tick_count - g_snap_last_tick < 5) {
        /* migawka jeszcze nie gotowa: bez vsync poczekaj; z vsync narysuj
           poprzednią do drugiego bufora (każde odświeżenie = zamiana buforów) */
        if (!g_vsync) return;
    } else {
        /* zapas: VBlank dostarczony z trapu (bez migawki) albo NOSNAP */
        g_pal = g_pal_own;
        g_indexed = g_indexed_own;
        md_render_palette(g_pal);
        md_render_probe = render_probe;
        md_render_frame(g_indexed);
        if (TimerBase) {
            struct EClockVal tr;
            ReadEClock(&tr);
            g_t_stage[0] += g_probe_t[0] - t0.ev_lo;          /* paleta + memset */
            g_t_stage[1] += g_probe_t[1] - g_probe_t[0];      /* plan B */
            g_t_stage[2] += g_probe_t[2] - g_probe_t[1];      /* plan A */
            g_t_stage[3] += g_probe_t[3] - g_probe_t[2];      /* S-low */
            g_t_stage[4] += g_probe_t[4] - g_probe_t[3];      /* B/A-high */
            g_t_stage[5] += g_probe_t[5] - g_probe_t[4];      /* S-high */
            g_t_render += tr.ev_lo - t0.ev_lo;
            g_snap_fallback++;
        }
    }
    if (TimerBase) ReadEClock(&t1);
    weapon_hud(g_indexed, g_pal);
    menu_cursor(g_indexed, g_pal);
    esc_box(g_indexed, g_pal);
    bug_box(g_indexed, g_pal);
    if (g_clut) {
        /* Paleta tylko gdy CRAM się zmienił; kolory 17-19 należą do wskaźnika. */
        if (memcmp(g_pal, g_pal_prev, sizeof(g_pal_prev)) != 0) {
            int k = 0;
            g_loadrgb[k++] = (17UL << 16) | 0;
            for (int i = 0; i < 17; i++) {
                ULONG c = g_pal[i];
                g_loadrgb[k++] = ((c >> 16) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ((c >>  8) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ( c        & 0xFF) * 0x01010101UL;
            }
            g_loadrgb[k++] = (44UL << 16) | 20;
            for (int i = 20; i < 64; i++) {
                ULONG c = g_pal[i];
                g_loadrgb[k++] = ((c >> 16) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ((c >>  8) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ( c        & 0xFF) * 0x01010101UL;
            }
            g_loadrgb[k++] = (3UL << 16) | 64;             /* kolory gry 17-19 → pióra 64-66 */
            for (int i = 17; i < 20; i++) {
                ULONG c = g_pal[i];
                g_loadrgb[k++] = ((c >> 16) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ((c >>  8) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ( c        & 0xFF) * 0x01010101UL;
            }
            g_loadrgb[k++] = (2UL << 16) | PEN_BLACK;      /* stałe pióra nakładek: czarny, biały */
            g_loadrgb[k++] = 0; g_loadrgb[k++] = 0; g_loadrgb[k++] = 0;
            g_loadrgb[k++] = 0xFFFFFFFFUL; g_loadrgb[k++] = 0xFFFFFFFFUL; g_loadrgb[k++] = 0xFFFFFFFFUL;
            g_loadrgb[k++] = 0;
            LoadRGB32(&g_screen->ViewPort, g_loadrgb);
            memcpy(g_pal_prev, g_pal, sizeof(g_pal_prev));
        }
        /* Kolory 17-19 → 64-66 robi renderer przez md_render_index_lut (0 ms). */
        if (TimerBase) ReadEClock(&t2);
        if (!(g_out_rp && blit_move16(g_out_rp->BitMap, g_indexed))) {
            WriteChunkyPixels(g_out_rp ? g_out_rp : w->RPort, 0, 0, SCR_W - 1, SCR_H - 1, g_indexed, SCR_W);
            g_blit_wcp++;
        }
    } else {
        for (int i = 0; i < SCR_W * SCR_H; i++) g_rgb[i] = g_pal[g_indexed[i] & 0x3F];
        if (TimerBase) ReadEClock(&t2);
        WritePixelArray(g_rgb, 0, 0, SCR_W * 4, w->RPort,
                        w->BorderLeft, w->BorderTop, SCR_W, SCR_H, RECTFMT_ARGB);
    }
    if (TimerBase) {
        ReadEClock(&t3);
        g_t_conv   += t2.ev_lo - t1.ev_lo;
        g_t_blit   += t3.ev_lo - t2.ev_lo;
        g_t_n++;
    }
    g_frames_drawn++;
}

/* Proces-tykacz (prio 1): co 20 ms wywłaszcza grę i sygnalizuje jej VBlank.
   Exec uruchamia wyjątek taska dopiero przy jego dispatchu – gra sama nigdy
   nie oddaje CPU, więc sygnał z przerwania timera nie wystarczał
   (29.11.2026: 2 wyjątki w 10 s). Wywłaszczenie przez wyższy priorytet
   gwarantuje dispatch gry tuż po Signal(). */
/* Proces dźwięku (30.11.2026): osobno od tykacza, bo tykacz rysuje klatkę
   (do 340 ms przy ciężkich klatkach) i w tym czasie bufory Pauli się kończyły
   (56–72 przerwy na 5 min). Priorytet 21, budzony przerwaniem AUD0 (bufor
   wziął Paula, snd_paula.c) i tyknięciem. Otwiera i zamyka Paulę sam, bo
   żądania audio.device są przypisane do procesu. */
static volatile int g_snd_quit = 0, g_snd_ready = 0, g_snd_done = 1;
static ULONG g_snd_gap_max = 0, g_snd_gap30 = 0;     /* us; przebudzenia procesu dźwięku > 30 ms */
static ULONG g_gap_ring_tick[32], g_gap_ring_ms[32];  /* przestoje tykacza > 50 ms */
static int   g_gap_ring_n = 0;
static struct Task *g_snd_task = NULL;
static ULONG        g_snd_sig = 0;
static void snd_proc_entry(void)
{
    BYTE sig = AllocSignal(-1);
    if (sig < 0) { g_snd_ready = 1; g_snd_done = 1; return; }
    g_snd_sig = 1UL << sig;
    g_snd_task = FindTask(NULL);
    int out = snd_paula_open(1);
    g_snd_out = out;
    if (out) snd_set_wake(g_snd_task, g_snd_sig);
    g_snd_ready = 1;
    struct EClockVal wprev; int have_prev = 0;
    while (out && !g_snd_quit) {
        Wait(g_snd_sig | SIGBREAKF_CTRL_C | snd_wait_mask());
        snd_proc_seen_seq = snd_irq_seq;        /* proces zdążył po tym przerwaniu */
        if (g_snd_quit) break;
        struct EClockVal m0, m1;
        int timed = TimerBase != NULL;
        if (timed) ReadEClock(&m0);
        if (timed) {                             /* odstęp między przebudzeniami procesu */
            if (have_prev) {
                ULONG gap = (m0.ev_lo - wprev.ev_lo) * 1000UL / 709UL;
                if (gap > g_snd_gap_max) g_snd_gap_max = gap;
                if (gap > 30000UL) g_snd_gap30++;
            }
            wprev = m0; have_prev = 1;
        }
        snd_tick();
        if (timed) {
            ReadEClock(&m1);
            ULONG us = (m1.ev_lo - m0.ev_lo) * 1000UL / 709UL;
            snd_stat_mix_us += us; snd_stat_mix_n++;
            if (us > snd_stat_mix_max_us) snd_stat_mix_max_us = us;
        }
    }
    snd_set_wake(NULL, 0);
    if (out) snd_paula_close();
    g_snd_task = NULL;
    FreeSignal(sig);
    g_snd_done = 1;
}

/* --- dwa bufory ekranu i czekanie na odświeżenie ------------------------- */
static void sb_free(struct timerequest *req);
static int g_sb_err = 0;   /* 1 port, 2 bufor ekranu, 3 drugi bufor (kopia), 4 drugi bufor (nowy) */
static int sb_setup(void)
{
    g_sb_port = CreateMsgPort();
    g_sb_sport = CreateMsgPort();
    if (!g_sb_port || !g_sb_sport) { g_sb_err = 1; return 0; }
    g_sb[0] = AllocScreenBuffer(g_screen, NULL, SB_SCREEN_BITMAP);
    if (!g_sb[0]) { g_sb_err = 2; return 0; }
    for (int i = 1; i < 3; i++) {
        g_sb[i] = AllocScreenBuffer(g_screen, NULL, SB_COPY_BITMAP);
        if (!g_sb[i]) {
            g_sb_err = 3;
            g_sb[i] = AllocScreenBuffer(g_screen, NULL, 0);
            if (!g_sb[i]) { g_sb_err = 4; return 0; }
        }
    }
    for (int i = 0; i < 3; i++) {
        g_sb[i]->sb_DBufInfo->dbi_DispMessage.mn_ReplyPort = g_sb_port;
        g_sb[i]->sb_DBufInfo->dbi_SafeMessage.mn_ReplyPort = g_sb_sport;
        InitRastPort(&g_sb_rp[i]);
        g_sb_rp[i].BitMap = g_sb[i]->sb_BitMap;
    }
    g_sb_disp = 0; g_sb_prev = -1; g_sb_ready = -1;
    return 1;
}

/* Bufor do rysowania: ani wyświetlany, ani ten, który dopiero zszedł z ekranu. */
static int sb_draw_index(void)
{
    if (g_sb_prev < 0) return (g_sb_disp + 1) % 3;
    return 3 - g_sb_disp - g_sb_prev;
}

/* Czeka na dbi_DispMessage (nowy bufor na ekranie) najwyżej timeout_us.
   1 = przyszła, 0 = limit czasu. */
static int port_wait(struct timerequest *req, struct MsgPort *mp, ULONG timeout_us)
{
    struct Message *m;
    if ((m = GetMsg(mp))) return 1;
    req->tr_node.io_Command = TR_ADDREQUEST;
    req->tr_time.tv_secs  = timeout_us / 1000000UL;
    req->tr_time.tv_micro = timeout_us % 1000000UL;
    SendIO((struct IORequest *)req);
    ULONG sbsig = 1UL << mp->mp_SigBit;
    ULONG tsig  = 1UL << req->tr_node.io_Message.mn_ReplyPort->mp_SigBit;
    for (;;) {
        if ((m = GetMsg(mp))) {
            if (!CheckIO((struct IORequest *)req)) AbortIO((struct IORequest *)req);
            WaitIO((struct IORequest *)req);
            return 1;
        }
        if (CheckIO((struct IORequest *)req)) { WaitIO((struct IORequest *)req); return 0; }
        Wait(sbsig | tsig);
    }
}

/* Diagnostyka zamian (us): praca od poprzedniej wiadomości do wywołania,
   czas samego ChangeScreenBuffer, czekanie na wiadomość; średnia i maks. */
static ULONG g_vs_work_sum, g_vs_work_max, g_vs_call_sum, g_vs_call_max, g_vs_wait_sum, g_vs_wait_max;
static struct EClockVal g_vs_last_msg;
static int g_vs_have_last = 0;
/* Protokół (vsynctest na Amidze 2, 30.11.2026): sterownik Warpa wykonuje
   zamianę od razu tylko, gdy ChangeScreenBuffer przyjdzie zaraz po odświeżeniu;
   wywołanie po kilku ms pracy blokuje do następnego (13,7 ms) i wychodzą 2
   odświeżenia na klatkę (30 Hz). Dlatego: czekanie na dbi_SafeMessage
   poprzedniej zamiany (= odświeżenie), NATYCHMIAST zamiana na klatkę
   narysowaną wcześniej, potem rysowanie następnej w trzecim buforze (potrójne
   buforowanie). DispMessage tylko odbierane. Wzorzec „Safe, zamiana, 3 ms
   pracy” dał 60,0 Hz i wywołanie 0,1 ms. */
static int g_safe_pending = 0;
static int sb_wait_safe(struct timerequest *req)
{
    if (!g_safe_pending) return 0;
    struct EClockVal t0, t1;
    ReadEClock(&t0);
    int ok = port_wait(req, g_sb_sport, 100000);
    g_safe_pending = 0;
    ReadEClock(&t1);
    if (!ok) { g_vs_timeouts++; return 0; }
    ULONG w = (t1.ev_lo - t0.ev_lo) * 1000UL / 709UL;
    g_vs_wait_sum += w; if (w > g_vs_wait_max) g_vs_wait_max = w;
    g_vs_last_msg = t1; g_vs_have_last = 1;
    return 1;
}

/* Na ekran klatkę z g_sb_ready. Zwraca 1, gdy takt dało odświeżenie
   (SafeMessage), 0 gdy nie było czego czekać / zamiana się nie udała. */
static int sb_present(struct timerequest *req)
{
    if (g_sb_ready < 0) return 0;
    int paced = sb_wait_safe(req);
    struct EClockVal t0, t1;
    ReadEClock(&t0);
    if (g_vs_have_last) {
        ULONG w = (t0.ev_lo - g_vs_last_msg.ev_lo) * 1000UL / 709UL;
        g_vs_work_sum += w; if (w > g_vs_work_max) g_vs_work_max = w;
    }
    if (!ChangeScreenBuffer(g_screen, g_sb[g_sb_ready])) { g_vs_fail++; g_sb_ready = -1; return 0; }
    ReadEClock(&t1);
    while (GetMsg(g_sb_port)) ;
    ULONG c = (t1.ev_lo - t0.ev_lo) * 1000UL / 709UL;
    g_vs_call_sum += c; if (c > g_vs_call_max) g_vs_call_max = c;
    g_sb_prev = g_sb_disp;
    g_sb_disp = g_sb_ready;
    g_sb_ready = -1;
    g_safe_pending = 1;
    g_vs_flips++;
    return paced;
}

static void sb_free(struct timerequest *req)
{
    if (g_safe_pending) sb_wait_safe(req);
    if (g_sb[0] && g_sb_disp != 0) {             /* na ekranie inny bufor: wróć do 0 */
        if (ChangeScreenBuffer(g_screen, g_sb[0])) { g_safe_pending = 1; sb_wait_safe(req); }
        g_sb_disp = 0;
    }
    while (g_sb_port && GetMsg(g_sb_port)) ;
    while (g_sb_sport && GetMsg(g_sb_sport)) ;
    for (int i = 2; i >= 0; i--)
        if (g_sb[i]) { FreeScreenBuffer(g_screen, g_sb[i]); g_sb[i] = NULL; }
    if (g_sb_port) { DeleteMsgPort(g_sb_port); g_sb_port = NULL; }
    if (g_sb_sport) { DeleteMsgPort(g_sb_sport); g_sb_sport = NULL; }
    g_out_rp = NULL;
}

/* Pomiar odświeżania (30 zamian) i wybór systemu MD: SYSTEM=AUTO → 50 Hz PAL,
   60 Hz NTSC; takt z odświeżania tylko, gdy zgadza się z systemem. */
static void disp_decide(struct timerequest *req)
{
    int vs_ok = 0;
    if (g_screen && !g_novsync && sb_setup()) {
        struct EClockVal a, b;
        vs_ok = 1;
        /* 32 zamiany bez rysowania; czas mierzony od pierwszej zamiany z taktem */
        for (int i = 0; i < 32 && vs_ok; i++) {
            g_sb_ready = sb_draw_index();
            int paced = sb_present(req);
            if (g_vs_fail) vs_ok = 0;
            if (i == 1) { if (!paced) vs_ok = 0; ReadEClock(&a); }
            else if (i > 1 && !paced) vs_ok = 0;
        }
        if (vs_ok) {
            ReadEClock(&b);
            ULONG us = (b.ev_lo - a.ev_lo) * 1000UL / 709UL;   /* 30 odświeżeń */
            g_disp_hz10 = us ? 300000000UL / us : 0;
            if (g_disp_hz10 < 400 || g_disp_hz10 > 800) vs_ok = 0;   /* bez prawdziwego czekania */
        }
    }
    int ntsc;
    if (g_system == 2) ntsc = 1;
    else if (g_system == 1) ntsc = 0;
    else ntsc = (vs_ok && g_disp_hz10 >= 550);
    md.ntsc = ntsc;
    g_vb_period_us = ntsc ? 16683 : 20000;
    /* takt z ekranu tylko, gdy częstotliwość pasuje do systemu gry */
    if (vs_ok && ((ntsc && g_disp_hz10 >= 550) || (!ntsc && g_disp_hz10 < 550))) {
        g_vsync = 1;
        g_out_rp = &g_sb_rp[sb_draw_index()];
    } else {
        g_vsync = 0;
        if (g_sb_port) sb_free(req);
    }
    g_disp_ready = 1;
}

/* Puls do pliku (opcja HEARTBEAT=ścieżka): co 250 tyknięć tykacz nadpisuje
   jeden wiersz stanu. Po zawieszeniu / resecie Amigi zostaje ostatni stan
   (dziennik w RAM: ginie). 30.11.2026: gra przestała reagować na AUTOQUIT. */
static const char *g_hb_path = NULL;
static volatile ULONG g_exc_count;
static void tick_heartbeat(void)
{
    BPTR f = Open((STRPTR)g_hb_path, MODE_NEWFILE);
    if (!f) return;
    char b[160];
    int n = snprintf(b, sizeof b, "tick %lu vb %lu wyjatkow %lu klatek %lu quit %d flush %d ipl %lu\n",
                     (unsigned long)g_tick_count, (unsigned long)g_vb_delivered,
                     (unsigned long)g_exc_count, (unsigned long)g_frames_drawn,
                     (int)g_user_quit, (int)g_in_flush, (unsigned long)g_vb_skipped_ipl);
    Write(f, b, n);
    Close(f);
}

static void tick_entry(void)
{
    struct MsgPort *port = CreateMsgPort();
    struct timerequest *req = port ? (struct timerequest *)CreateIORequest(port, sizeof(struct timerequest)) : NULL;
    if (!req || OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *)req, 0)) {
        if (req) DeleteIORequest((struct IORequest *)req);
        if (port) DeleteMsgPort(port);
        g_tick_done = 1; return;
    }
    struct Window *win = g_window_on ? tick_open_window() : NULL;
    uint8_t pad[8] = {0};
    TimerBase = req->tr_node.io_Device;
    disp_decide(req);                  /* pomiar odświeżania, PAL/NTSC, vsync */
    int paula = 0;
    if (g_snd_on) {
        g_snd_quit = 0; g_snd_ready = 0; g_snd_done = 0;
        if (CreateNewProcTags(NP_Entry, (ULONG)snd_proc_entry, NP_Name, (ULONG)"urbanstrike-sound",
                              NP_StackSize, 16000, NP_Priority, 21, TAG_DONE)) {
            for (int i = 0; i < 200 && !g_snd_ready; i++) Delay(1);
            paula = g_snd_out != 0;
        } else g_snd_done = 1;
    }
    struct EClockVal ts, te;
    ULONG last_rendered_vb = 0;
    ReadEClock(&ts);
    while (!g_tick_quit) {
        int flipped = 0;
        if (g_vsync) {
            /* odświeżenie (SafeMessage poprzedniej zamiany) = takt gry; zaraz
               po nim zamiana na klatkę z poprzedniego obrotu, rysowanie
               następnej w trzecim buforze */
            flipped = sb_present(req);
            g_out_rp = &g_sb_rp[sb_draw_index()];
        }
        if (!flipped) {
            /* Okres liczony od początku tyknięcia: czekamy tylko resztę 20 ms
               (gdy render trwa dłużej, min. 1 ms – kwant dla innych tasków). */
            ReadEClock(&te);
            ULONG elapsed_us = (te.ev_lo - ts.ev_lo) * 1000UL / 709UL;
            ULONG wait_us = (elapsed_us < g_vb_period_us) ? g_vb_period_us - elapsed_us : 0;
            /* Gra (prio 0) dostaje CPU tylko gdy tykacz śpi: minimum 4 ms na obrót,
               inaczej render dłuższy niż okres zagładza grę (29.11: 4% CPU, 0 VBlanków). */
            if (wait_us < 4000) wait_us = 4000;
            req->tr_node.io_Command = TR_ADDREQUEST;
            req->tr_time.tv_secs  = 0;
            req->tr_time.tv_micro = wait_us;
            DoIO((struct IORequest *)req);
        }
        if (g_tick_quit) break;
        {
            ULONG prev_lo = ts.ev_lo;
            ReadEClock(&ts);
            ULONG gap = ts.ev_lo - prev_lo;
            g_run_ec += gap;
            if (g_tick_count > 50) {                  /* odstępy tyknięć (spóźnienia tykacza) */
                if (gap > g_tick_gap_max) g_tick_gap_max = gap;
                if (gap > 709UL * 50) {               /* > 50 ms */
                    g_tick_gap_late++;
                    if (g_gap_ring_n < 32) {
                        g_gap_ring_tick[g_gap_ring_n] = g_tick_count;
                        g_gap_ring_ms[g_gap_ring_n++] = gap / 709;
                    }
                }
            }
        }
        g_tick_count++;
        snd_now_tick = g_tick_count;
        if (g_hb_path && (g_tick_count % 250) == 0) tick_heartbeat();
        if ((g_tick_count % 250) == 0) {             /* co 5 s: wolne CPU w oknie */
            ULONG c = g_idle_count, d = c - g_idle_win_last;
            g_idle_win_last = c;
            if (g_idle_cal >= 20 && g_idle_win_n < IDLE_WIN_MAX) {
                ULONG p = d / (g_idle_cal / 20);     /* d*100 / (cal*5) */
                /* etapy rysowania w tym oknie: średnio na klatkę, w 0,1 ms */
                static ULONG ps[4], pb, pn, pc[2], pe[2];
                ULONG fn = g_t_n - pn;
                rwin_t *rw = &g_rwin[g_idle_win_n];
                for (int s = 0; s < 4; s++) {
                    ULONG v = s < 2 ? g_t_stage[s + 1] : s == 2 ? g_t_stage[3] + g_t_stage[4] + g_t_stage[5] : g_t_blit;
                    ULONG dv = v - ps[s]; ps[s] = v;
                    rw->ms10[s] = (UBYTE)(fn ? (dv / fn) / 71 > 255 ? 255 : (dv / fn) / 71 : 0);
                }
                (void)pb;
                for (int q = 0; q < 2; q++) {
                    ULONG dc = md_stat_cells[q] - pc[q], de = md_stat_empty[q] - pe[q];
                    pc[q] = md_stat_cells[q]; pe[q] = md_stat_empty[q];
                    rw->empty[q] = (UBYTE)(dc ? de * 100 / dc : 0);
                }
                rw->frames = (UBYTE)(fn > 255 ? 255 : fn);
                pn = g_t_n;
                {   /* klatki logiki gry = wejścia do pętli czekania na klatkę */
                    static ULONG pl;
                    ULONG lc = g_halflag_calls + g_halflag2_calls + g_halwait_calls;
                    ULONG dl = lc - pl; pl = lc;
                    dl = dl * 100 / 250;
                    rw->logic = (UBYTE)(dl > 255 ? 255 : dl);
                }
                g_idle_win[g_idle_win_n++] = (UBYTE)(p > 100 ? 100 : p);
            }
        }
        /* Render tylko gdy gra obsłużyła VBlank od ostatniego renderu (nowa
           klatka); w init (IPL=7) nie ma czego rysować. */
        if (win && g_vsync) {
            /* vsync: każdy takt rysuje do ukrytego bufora (inaczej po zamianie
               pokazałby klatkę sprzed dwóch taktów – skok wstecz) */
            last_rendered_vb = g_vb_delivered;
            tick_frame(win, pad);
        } else if (win && g_vb_delivered != last_rendered_vb) {
            last_rendered_vb = g_vb_delivered;
            tick_frame(win, pad);
        } else if (win && g_tick_count < 3) {
            tick_frame(win, pad);              /* pierwsza klatka: wyczyść okno */
        }
        if (g_vsync && win) g_sb_ready = sb_draw_index();   /* narysowana: na ekran przy następnym odświeżeniu */
        /* pauza (P): gra nie dostaje VBlanków, więc staje w pętli czekania na klatkę */
        /* sygnał także w pauzie: wyjątek sprawdza wtedy tylko wyjście (drugie
           Esc, Ctrl-C) i nie daje grze klatki */
        if (g_game_task && g_vb_mask) Signal(g_game_task, g_vb_mask | (g_paused ? 0 : g_wake_mask));
        if (paula && g_snd_task) Signal(g_snd_task, g_snd_sig);   /* komendy gry co tyknięcie */
    }
    if (!g_snd_done) {                                 /* koniec procesu dźwięku przed timerem */
        g_snd_quit = 1;
        if (g_snd_task) Signal(g_snd_task, g_snd_sig);
        for (int i = 0; i < 200 && !g_snd_done; i++) Delay(1);
    }
    us_report_quit();                  /* proces wysyłki zgłoszenia (zaczęty w tym procesie) */
    if (g_sb_port) sb_free(req);       /* bufory ekranu przed zamknięciem ekranu */
    g_vsync = 0;
    tick_close_window(win);
    TimerBase = NULL;
    CloseDevice((struct IORequest *)req);
    DeleteIORequest((struct IORequest *)req);
    DeleteMsgPort(port);
    g_tick_done = 1;
}

/* Prostego logu do RAM:urbanstrike_native.log – tak jak w main_amiga.c */
static FILE *g_log = NULL;
static void nlog(const char *fmt, ...)
{
    if (!g_log) return;
    va_list a; va_start(a, fmt);
    vfprintf(g_log, fmt, a);
    va_end(a);
    fflush(g_log);
}

/* EXDF_CALL: biblioteka wywołuje tę funkcję W USER MODE, z własnym stosem,
   pełny dostęp do exec. Wymagany longjmp – jeśli wrócimy, biblioteka retry
   fault na nieskończoność. */
/* Wszystkie trzy wyjścia TYLKO longjmp – LeaveMMUContext robi main po
   powrocie z setjmp. Powód: te funkcje działają na stosie gry (może być
   w gameRAM, który po Leave znika spod stosu). longjmp najpierw przywraca
   stos C, dopiero potem Leave. */
void us_bootstart_exit_c(void)
{
    g_wd_armed = 0;
    longjmp(g_bootstart_jmp, 1);
}

/* Exec task exception – wołane przez stub asm w user mode naszego taska,
   gdy timer.device odpowiedział sygnałem ustawionym w tc_SigExcept.
   Działa niezależnie od tego, czy kod MD fault'uje. */
/* Zwraca sygnały do ponownego włączenia jako wyjątek (stub asm → d0). */
static volatile ULONG g_exc_count = 0;
ULONG us_wd_except_c(ULONG sigs)
{
    g_exc_count++;
    if (!g_wd_armed) return sigs;     /* za wcześnie / za późno – ignoruj */
    {   /* zrzut stosu gry (diagnostyka) */
        ULONG sp; __asm__ volatile ("move.l %%sp,%0" : "=r"(sp));
        g_wd_exit_sp = sp;
        for (int i = 0; i < 12; i++) g_wd_exit_stack[i] = ((ULONG *)sp)[i];
    }

    /* VBlank: sygnał od tykacza */
    if (sigs & g_vb_mask) {
        /* Ctrl-C (AmiAgent stop, Break w Shellu) kończy grę tak jak Esc.
           Wcześniej nie był sprawdzany: gra go ignorowała (Amiga 2, 30.11.2026). */
        if (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) g_user_quit = 1;
        /* JOYSTICK w OPTIONS zawsze „3 BUTTON” (0): wybór 6 przycisków
           przełączałby odczyt pada gry, a HAL udaje pad 3-przyciskowy */
        *(volatile ULONG *)0x00FF10B4UL = 0;
        if (g_user_quit && !g_in_flush) {       /* okno zamknięte / Esc / Ctrl-C */
            g_wd_armed = 0;
            g_us_exit_fired = 1;
            longjmp(g_bootstart_jmp, 7);
        }
        if (g_paused) return sigs;              /* pauza: bez VBlanku gry */
        int vint = md_vblank();                 /* status VBlank + czy VINT włączony (reg1 bit5) */
        if (g_in_flush) {
            g_vb_skipped_flush++;
        } else if ((g_md_sr_hi & 7) >= 6) {
            g_vb_skipped_ipl++;                 /* gra ma zamaskowany VBlank – trap dostarczy, gdy opadnie */
            if (vint) g_vb_pending = 1;
        } else if (g_vb_handler && vint) {
            UWORD old_hi = g_md_sr_hi;
            g_md_sr_hi = (UWORD)((old_hi & ~7) | 6);   /* jak CPU: IPL=6 w handlerze */
            us_vblank_call(g_vb_handler, (ULONG)old_hi << 8);
            g_vb_delivered++;                   /* rte przywrócił SR_hi */
            /* Stan VDP zaraz po handlerze VBlank = obraz tej klatki na MD. W locie
               gra (0% wolnego CPU) nie dochodzi do pętli czekania, więc migawka
               w us_hal_waitflag_c łapała tylko menu (1038 z 5343 klatek). Stos gry
               64 KB w Fast RAM. */
            if (g_snap_on) { g_snap_vb = g_vb_delivered; game_render_snapshot(); }
        }
        md_vblank_end();
    }

    /* Watchdog czasowy odpowiedział? */
    if ((sigs & (1UL << g_wd_port->mp_SigBit)) && g_wd_req && CheckIO((struct IORequest *)g_wd_req)) {
        if (g_in_flush) {             /* w środku DOS Write – nie wolno longjmp */
            g_wd_pending = 1;
            return sigs;
        }
        g_wd_armed = 0;
        g_us_exit_fired = 1;          /* hook bus_err ma już nie ustawiać EXDF_CALL */
        longjmp(g_bootstart_jmp, 2);
    }
    return sigs;
}

/* Trap handler (stop/rte/nieznana instrukcja uprzywilejowana) ustawia PC
   ramki na tę funkcję – RTE wraca tu w user mode. */
void us_priv_exit_user(void)
{
    g_wd_armed = 0;
    g_us_exit_fired = 1;
    longjmp(g_bootstart_jmp, (int)g_us_priv_exit_reason);
}

static int wd_timer_start(ULONG ms)
{
    struct Task *me = FindTask(NULL);
    g_wd_port = CreateMsgPort();
    if (!g_wd_port) return 1;
    g_wd_req = (struct timerequest *)CreateIORequest(g_wd_port, sizeof(struct timerequest));
    if (!g_wd_req) return 2;
    if (OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *)g_wd_req, 0)) return 3;
    g_wd_open = 1;

    g_wd_old_except = me->tc_ExceptCode;
    me->tc_ExceptCode = (APTR)us_wd_except_asm;
    me->tc_ExceptData = NULL;
    SetExcept(1UL << g_wd_port->mp_SigBit, 1UL << g_wd_port->mp_SigBit);

    g_wd_req->tr_node.io_Command = TR_ADDREQUEST;
    g_wd_req->tr_time.tv_secs  = ms / 1000;
    g_wd_req->tr_time.tv_micro = (ms % 1000) * 1000;
    SendIO((struct IORequest *)g_wd_req);
    nlog("[wd] timer %lu ms wysłany, sygnał bit %d jako wyjątek taska\n",
         (unsigned long)ms, (int)g_wd_port->mp_SigBit);

    if (g_vb_enabled) {
        g_vb_sig = AllocSignal(-1);
        if (g_vb_sig >= 0) {
            g_vb_mask = 1UL << g_vb_sig;
            g_game_task = me;
            if (g_halwait_on) {
                g_wake_sig = AllocSignal(-1);
                g_wake_mask = (g_wake_sig >= 0) ? (1UL << g_wake_sig) : 0;
            }
            SetExcept(g_vb_mask, g_vb_mask);
            g_tick_quit = 0; g_tick_done = 0; g_tick_count = 0;
            g_disp_ready = 0;
            if (CreateNewProcTags(NP_Entry, (ULONG)tick_entry, NP_Name, (ULONG)"urbanstrike-vblank",
                                  NP_StackSize, 32000, NP_Priority, 1, TAG_DONE)) {
                /* gra startuje dopiero po pomiarze ekranu (PAL/NTSC czytany przy starcie) */
                for (int i = 0; i < 300 && !g_disp_ready; i++) Delay(1);
                nlog("[ekran] odświeżanie %lu.%lu Hz, system %s%s, takt %s\n",
                     (unsigned long)(g_disp_hz10 / 10), (unsigned long)(g_disp_hz10 % 10),
                     md.ntsc ? "NTSC 60 Hz" : "PAL 50 Hz",
                     g_system == 0 ? " (AUTO)" : " (wymuszony)",
                     g_vsync ? "z odświeżania ekranu (vsync)" : "timer.device (bez synchronizacji)");
                nlog("[vb] tykacz co %lu us, sygnał %d → handler $%08lX\n",
                     (unsigned long)g_vb_period_us, (int)g_vb_sig, (unsigned long)g_vb_handler);
            }
            else { nlog("[vb] tykacz FAIL\n"); g_tick_done = 1; g_disp_ready = 1; }
        } else {
            nlog("[vb] AllocSignal FAIL\n");
        }
    }
    return 0;
}

static void wd_timer_stop(void)
{
    struct Task *me = FindTask(NULL);
    g_wd_armed = 0;
    if (g_wd_port) SetExcept(0, 1UL << g_wd_port->mp_SigBit);
    if (g_vb_mask) {
        SetExcept(0, g_vb_mask);
        g_tick_quit = 1;
        for (int i = 0; i < 100 && !g_tick_done; i++) Delay(1);
        SetSignal(0, g_vb_mask);
        FreeSignal(g_vb_sig); g_vb_sig = -1; g_vb_mask = 0; g_game_task = NULL;
        if (g_wake_sig >= 0) { SetSignal(0, g_wake_mask); FreeSignal(g_wake_sig); g_wake_sig = -1; g_wake_mask = 0; }
    }
    if (g_wd_req && g_wd_open) {
        if (!CheckIO((struct IORequest *)g_wd_req)) AbortIO((struct IORequest *)g_wd_req);
        WaitIO((struct IORequest *)g_wd_req);
        CloseDevice((struct IORequest *)g_wd_req);
        g_wd_open = 0;
    }
    if (g_wd_old_except || me->tc_ExceptCode == (APTR)us_wd_except_asm)
        me->tc_ExceptCode = g_wd_old_except;
    if (g_wd_req)  { DeleteIORequest((struct IORequest *)g_wd_req); g_wd_req = NULL; }
    if (g_wd_port) { DeleteMsgPort(g_wd_port); g_wd_port = NULL; }
    nlog("[wd] timer zatrzymany, wyjątek odpięty\n");
}

/* -------------------------------------------- alokacja + kopia ROM */

static int load_rom_fastram(const char *rom_path)
{
    rom_raw_size = ROM_SIZE + g_pagesize;
    rom_raw = AllocMem(rom_raw_size, MEMF_FAST | MEMF_CLEAR);
    if (!rom_raw) {
        nlog("[err] AllocMem ROM %lu B Fast nieudane\n", (unsigned long)rom_raw_size);
        return 1;
    }
    rom_base = (uint8_t*)(((ULONG)rom_raw + g_pagesize - 1) & ~(g_pagesize - 1));
    nlog("[alloc] ROM raw=%p aligned=%p (page %lu, %lu B Fast)\n",
         rom_raw, rom_base, (unsigned long)g_pagesize, (unsigned long)rom_raw_size);

    FILE *f = fopen(rom_path, "rb");
    if (!f) { nlog("[err] fopen %s nieudane\n", rom_path); return 2; }
    size_t rd = fread(rom_base, 1, ROM_SIZE, f);
    fclose(f);
    if (rd != ROM_SIZE) {
        nlog("[err] ROM read %zu z %u oczekiwanych\n", rd, ROM_SIZE);
        return 3;
    }
    nlog("[rom] wczytano %zu B\n", rd);

    /* Patch checksum: moveq #0, D0; rts na $1FF0D4 */
    rom_base[CHK_ADDR + 0] = 0x70;
    rom_base[CHK_ADDR + 1] = 0x00;
    rom_base[CHK_ADDR + 2] = 0x4E;
    rom_base[CHK_ADDR + 3] = 0x75;
    nlog("[patch] checksum skip @ $%X\n", CHK_ADDR);
    nlog("[patch] OPTIONS bez BUTTONS: %s\n", us_patch_no_buttons(rom_base) ? "tak" : "ROM nie pasuje");
    {
        static const char *const lbl[5] = { "KEYBOARD", "1 BUTTON", "2 BUTTON", "2 BUTTON", "PAD CD32" };
        const char *t = lbl[g_control];
        nlog("[patch] OPTIONS JOYSTICK = %s: %s\n", t, us_patch_joystick_label(rom_base, t) ? "tak" : "ROM nie pasuje");
    }

    return 0;
}

static int alloc_game_ram(void)
{
    gram_raw_size = GRAM_SIZE + g_pagesize;
    gram_raw = AllocMem(gram_raw_size, MEMF_FAST | MEMF_CLEAR);
    if (!gram_raw) { nlog("[err] AllocMem game RAM %lu B Fast nieudane\n", (unsigned long)gram_raw_size); return 1; }
    gram_base = (uint8_t*)(((ULONG)gram_raw + g_pagesize - 1) & ~(g_pagesize - 1));
    nlog("[alloc] game RAM raw=%p aligned=%p\n", gram_raw, gram_base);
    return 0;
}

/* -------------------------------------------- MMU sprawdzenie */

static int check_mmu_lib(void)
{
    MMUBase = OpenLibrary("mmu.library", 40);
    if (!MMUBase) {
        nlog("[mmu] OpenLibrary('mmu.library', 40) FAIL\n");
        printf("Brak mmu.library (wersja 40+). Pobierz z Aminet: util/sys/MMULib.lha\n");
        printf("Rozpakuj do SYS:Libs/. Sposób C natywny tego wymaga.\n");
        return 1;
    }
    nlog("[mmu] mmu.library opened, version %u\n",
         (unsigned)MMUBase->lib_Version);

    g_pagesize = GetPageSize(DefaultContext());
    nlog("[mmu] PageSize = %lu B\n", (unsigned long)g_pagesize);
    if (g_pagesize < 0x1000 || (g_pagesize & (g_pagesize - 1))) {
        nlog("[mmu] PageSize dziwny – przerywam\n");
        return 2;
    }
    return 0;
}

/* -------------------------------------------- cleanup */

static void cleanup(void)
{
    if (LowLevelBase) {                 /* port joysticka z powrotem do systemu */
        SetJoyPortAttrs(g_joyport, SJA_Reinitialize, TRUE, TAG_DONE);
        CloseLibrary(LowLevelBase); LowLevelBase = NULL;
    }
    if (KeymapBase) { CloseLibrary(KeymapBase); KeymapBase = NULL; }
    if (MMUBase) { CloseLibrary(MMUBase); MMUBase = NULL; }
    if (gram_raw) { FreeMem(gram_raw, gram_raw_size); gram_raw = NULL; gram_base = NULL; }
    if (rom_raw) { FreeMem(rom_raw, rom_raw_size); rom_raw = NULL; rom_base = NULL; }
    if (g_log) { fclose(g_log); g_log = NULL; }
}

/* -------------------------------------------- main */

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: UrbanStrikeNative <rom_path>\n");
        return 2;
    }

    /* Log: domyślnie RAM:, albo LOG=ścieżka w argumentach (na WinUAE
       URBAN: leży na dysku PC – log przeżywa crash emulowanej Amigi). */
    const char *log_path = "RAM:urbanstrike_native.log";
    extern int g_us_no_dead, g_us_writethrough, g_us_fetch_exit, g_us_z80_flag;
    int rotorvol_given = 0;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "LOG=", 4) == 0) log_path = argv[i] + 4;
        if (strncmp(argv[i], "HEARTBEAT=", 10) == 0) g_hb_path = argv[i] + 10;
        if (strncmp(argv[i], "REPORTSERVER=", 13) == 0) {   /* host[:port] serwera gier (zgłoszenia F10) */
            strncpy(g_report_host, argv[i] + 13, sizeof g_report_host - 1);
            char *c = strchr(g_report_host, ':');
            if (c) { *c = 0; g_report_port = atoi(c + 1); }
        }
        if (strcmp(argv[i], "NODEAD") == 0)       g_us_no_dead = 1;
        if (strcmp(argv[i], "TRACEFAULT") == 0)   g_us_trace_each = 1;
        if (strcmp(argv[i], "NOVBLANK") == 0)     g_vb_enabled = 0;
        if (strcmp(argv[i], "NOWINDOW") == 0)     g_window_on = 0;
        if (strcmp(argv[i], "CLUT") == 0)         g_clut = 1;
        if (strcmp(argv[i], "NOFAST") == 0)       g_fast_on = 0;
        if (strcmp(argv[i], "NOHALWAIT") == 0)    g_halwait_on = 0;
        if (strcmp(argv[i], "NOMDHAL") == 0)      g_us_md_hal = 0;
        if (strncmp(argv[i], "VBUS=", 5) == 0)    g_vb_period_us = (ULONG)atoi(argv[i] + 5);
        if (strcmp(argv[i], "WRITETHROUGH") == 0) g_us_writethrough = 1;
        if (strcmp(argv[i], "FETCHEXIT") == 0)    g_us_fetch_exit = 1;
        if (strcmp(argv[i], "Z80FLAG") == 0)      g_us_z80_flag = 1;
        if (strncmp(argv[i], "SOUND=", 6) == 0)   g_snd_dir = argv[i] + 6;
        if (strcmp(argv[i], "SNDOUT=PAULA") == 0) snd_use_ahi = 0;
        if (strcmp(argv[i], "SNDOUT=AHI") == 0)   snd_use_ahi = 1;
        if (strcmp(argv[i], "SNDDUMP") == 0) {
            snd_dump_max = 22030UL * 20;
            snd_dump_buf = AllocMem(snd_dump_max, MEMF_ANY);
        }
        if (strcmp(argv[i], "SNDOUT=AUDIODEV") == 0) snd_use_ahi = 2;
        if (strcmp(argv[i], "NOSNAP") == 0) g_snap_disabled = 1;
        if (strcmp(argv[i], "NOVSYNC") == 0) g_novsync = 1;
        if (strcmp(argv[i], "NOMOVE16") == 0) g_move16 = 0;
        if (strcmp(argv[i], "NOYIELD") == 0) g_yield_n = 0;
        if (strncmp(argv[i], "AUTOPAD=", 8) == 0) autopad_load(argv[i] + 8);
        if (strncmp(argv[i], "AUTOQUIT=", 9) == 0) g_autoquit = (ULONG)atol(argv[i] + 9);
        if (strncmp(argv[i], "AUTOPOKE=", 9) == 0) autopoke_parse(argv[i] + 9);
        /* sterowanie (okno startowe, docs/LAUNCHER.md) */
        if (strcmp(argv[i], "CONTROL=KEYBOARD") == 0) g_control = CTL_KEYBOARD;
        if (strcmp(argv[i], "CONTROL=JOY1") == 0)     g_control = CTL_JOY1;
        if (strcmp(argv[i], "CONTROL=JOY2A") == 0)    g_control = CTL_JOY2A;
        if (strcmp(argv[i], "CONTROL=JOY2B") == 0)    g_control = CTL_JOY2B;
        if (strcmp(argv[i], "CONTROL=CD32") == 0)     g_control = CTL_CD32;
        if (strncmp(argv[i], "KEYS=", 5) == 0) {      /* 9 kodów hex po przecinku */
            const char *s = argv[i] + 5;
            for (int a = 0; a < 9 && *s; a++) {
                g_keys[a] = (UBYTE)strtoul(s, NULL, 16);
                const char *c = strchr(s, ','); if (!c) break; s = c + 1;
            }
        }
        if (strncmp(argv[i], "KEY_NEXTWEAPON=", 15) == 0) g_keys[9] = (UBYTE)strtoul(argv[i] + 15, NULL, 16);
        if (strncmp(argv[i], "JOYPORT=", 8) == 0)   g_joyport = atoi(argv[i] + 8);
        if (strncmp(argv[i], "WEAPONHUD=", 10) == 0) g_weapon_hud = atoi(argv[i] + 10);
        if (strncmp(argv[i], "PADBTN=", 7) == 0) {        /* 5 indeksów przycisków pada */
            const char *s = argv[i] + 7;
            for (int a = 0; a < 5 && *s; a++) {
                int b = atoi(s); if (b >= 0 && b < 7) g_padbtn[a] = (UBYTE)b;
                const char *c = strchr(s, ','); if (!c) break; s = c + 1;
            }
        }
        if (strncmp(argv[i], "YIELD=", 6) == 0) g_yield_n = atoi(argv[i] + 6);
        if (strcmp(argv[i], "NOBCACHE") == 0) { extern int md_render_bcache; md_render_bcache = 0; }
        if (strcmp(argv[i], "NOTOUCHSKIP") == 0) { extern int md_render_touchskip; md_render_touchskip = 0; }
        if (strcmp(argv[i], "NOACACHE") == 0) { extern int md_render_acache; md_render_acache = 0; }
        if (strcmp(argv[i], "SYSTEM=PAL") == 0)  g_system = 1;
        if (strcmp(argv[i], "SYSTEM=NTSC") == 0) g_system = 2;
        if (strcmp(argv[i], "SYSTEM=AUTO") == 0) g_system = 0;
        if (strcmp(argv[i], "NOEMPTYSKIP") == 0) { extern int md_render_emptyskip; md_render_emptyskip = 0; }
        if (strncmp(argv[i], "ROTORVOL=", 9) == 0) { snd_rotor_vol = atoi(argv[i] + 9); rotorvol_given = 1; }   /* % */
        if (strcmp(argv[i], "ROTOR=REAL") == 0) snd_rotor_set = 10;   /* prawdziwy śmigłowiec */
        if (strcmp(argv[i], "ROTOR=MD") == 0)   snd_rotor_set = 9;
    }
    if (snd_rotor_set == 10 && !rotorvol_given) snd_rotor_vol = 100;   /* nagranie ma już właściwy poziom */
    input_build_keymap();
    g_weapon = weapon_default();
    KeymapBase = OpenLibrary("keymap.library", 37);        /* znaki w okienku zgłoszenia (F10) */
    {   /* katalog gry: user/bugNNN dla F10 (pełna ścieżka – proces tykacza nie ma PROGDIR:) */
        BPTR pd = GetProgramDir();
        if (!pd || !NameFromLock(pd, (STRPTR)g_gamedir, sizeof g_gamedir - 2)) strcpy(g_gamedir, "PROGDIR:");
        int gl = strlen(g_gamedir);
        if (gl && g_gamedir[gl - 1] != ':' && g_gamedir[gl - 1] != '/') { g_gamedir[gl] = '/'; g_gamedir[gl + 1] = 0; }
    }
    if (g_control != CTL_KEYBOARD) {
        LowLevelBase = OpenLibrary("lowlevel.library", 40);
        if (LowLevelBase && g_control == CTL_CD32)
            SetJoyPortAttrs(g_joyport, SJA_Type, SJA_TYPE_GAMECTLR, TAG_DONE);
    }
    g_snap_on = g_window_on && !g_snap_disabled;
    g_snap_idx[0] = (uint8_t *)(((ULONG)g_snap_raw + 15) & ~15UL);
    g_snap_idx[1] = g_snap_idx[0] + SCR_W * SCR_H;
    if (!(SysBase->AttnFlags & (AFF_68040 | AFF_68060))) g_move16 = 0;   /* MOVE16 tylko 040/060 */
    g_log = fopen(log_path, "w");
    nlog("[boot] Urban Strike native skeleton 0.1\n");

    int rc = 0;
    /* check_mmu_lib ustala g_pagesize – alokacje muszą być po nim. */
    if (check_mmu_lib())             { rc = 12; goto out; }
    if (load_rom_fastram(argv[1])) { rc = 10; goto out; }
    if (alloc_game_ram())            { rc = 11; goto out; }

    nlog("[boot] Wszystkie podstawy OK.\n");

    /* Sesja 2: konfiguracja MMU – tworzymy kontekst z naszymi mapowaniami,
       ale go NIE aktywujemy (bez bus error handlera MMU_INVALID skończyłoby
       Guru). To tylko walidacja że API działa i mapowania są akceptowane. */
    extern struct MMUContext *us_mmu_create_context(void*, void*);
    extern struct MMUContext *us_mmu_create_io_only_context(void);
    extern void us_mmu_destroy_context(void);
    extern void us_mmu_dump_properties(struct MMUContext *);
    extern int  us_bus_err_install(struct MMUContext *);
    extern void us_bus_err_remove(void);
    extern void us_bus_err_dump(FILE *);
    extern void bus_err_asm_entry(void);
    extern void bus_err_c_handler(void *);

    /* Log adresów kluczowych funkcji – żeby PC w SmartCrash można było
       zdekodować do nazwy. Główny punkt odniesienia to &main. */
    nlog("[addr] &main=%p &us_bus_err_install=%p\n",
         (void*)&main, (void*)&us_bus_err_install);
    nlog("[addr] &bus_err_asm_entry=%p &bus_err_c_handler=%p\n",
         (void*)&bus_err_asm_entry, (void*)&bus_err_c_handler);

    const char *mode = (argc >= 3) ? argv[2] : "default";
    int do_activate  = (0 == strcmp(mode, "activate"));
    int do_hooktest  = (0 == strcmp(mode, "hooktest"));
    int do_enteronly = (0 == strcmp(mode, "enteronly"));
    int do_hookenter = (0 == strcmp(mode, "hookenter"));
    int do_probes    = (0 == strcmp(mode, "probes"));
    int do_fullctx   = (0 == strcmp(mode, "fullctx"));
    int do_jumpstart = (0 == strcmp(mode, "jumpstart"));
    int do_jumpstart_wd = (0 == strcmp(mode, "jumpstart_wd"));
    int do_bootstart = (0 == strcmp(mode, "bootstart"));
    int do_sysinfo   = (0 == strcmp(mode, "sysinfo"));
    int do_loggertest = (0 == strcmp(mode, "loggertest"));
    int do_faultbench = (0 == strcmp(mode, "faultbench"));

    if (do_faultbench) {
        /* Koszt jednego faultu (hook mmu.library + md_write/md_read) na tym CPU:
           N zapisów słowa do $C00000 (port danych VDP) i N odczytów $A10001. */
        extern struct MMUContext *us_mmu_create_io_only_context(void);
        extern void us_mmu_destroy_context(void);
        extern int  us_bus_err_install(struct MMUContext *);
        extern void us_bus_err_remove(void);
        struct MsgPort *tp = CreateMsgPort();
        struct timerequest *tr = tp ? (struct timerequest *)CreateIORequest(tp, sizeof(*tr)) : NULL;
        if (!tr || OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *)tr, 0)) { nlog("[fb] timer FAIL\n"); goto out; }
        TimerBase = tr->tr_node.io_Device;
        md_init(rom_base, ROM_SIZE); md.ram = gram_base;
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx || us_bus_err_install(ctx) != 0) { nlog("[fb] ctx/hook FAIL\n"); goto out; }
        const ULONG N = 5000;
        struct EClockVal t0, t1, t2, t3;
        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        if (prev) {
            ReadEClock(&t0);
            for (ULONG i = 0; i < N; i++) *(volatile UWORD *)0x00C00000UL = (UWORD)i;
            ReadEClock(&t1);
            volatile UBYTE sink = 0;
            for (ULONG i = 0; i < N; i++) sink += *(volatile UBYTE *)0x00A10001UL;
            ReadEClock(&t2);
            for (ULONG i = 0; i < N; i++) *(volatile UWORD *)0x00C00004UL = 0x8F02;
            ReadEClock(&t3);
            LeaveMMUContext(FindTask(NULL));
            (void)sink;
        }
        us_bus_err_remove();
        us_mmu_destroy_context();
        nlog("[faultbench] N=%lu: zapis $C00000 %lu us/fault, odczyt $A10001 %lu us/fault, zapis $C00004 %lu us/fault (HAL %s)\n",
             (unsigned long)N,
             (unsigned long)(((t1.ev_lo - t0.ev_lo) * 1000UL / 709UL) / N),
             (unsigned long)(((t2.ev_lo - t1.ev_lo) * 1000UL / 709UL) / N),
             (unsigned long)(((t3.ev_lo - t2.ev_lo) * 1000UL / 709UL) / N),
             g_us_md_hal ? "md/" : "stuby");
        CloseDevice((struct IORequest *)tr); DeleteIORequest((struct IORequest *)tr); DeleteMsgPort(tp);
        TimerBase = NULL;
        printf("Faultbench OK. Zobacz RAM:urbanstrike_native.log.\n");
        goto out;
    }

    if (do_loggertest) {
        const char *trace_path = "RAM:urbanstrike_trace.log";
        for (int i = 1; i < argc; i++)
            if (strncmp(argv[i], "TRACE=", 6) == 0) trace_path = argv[i] + 6;
        nlog("[loggertest] logger → %s\n", trace_path);
        if (logger_start(trace_path) != 0) { nlog("[loggertest] start FAIL\n"); goto out; }
        for (ULONG i = 0; i < 300; i++) {
            fault_log[i].fault_addr = 0x00C00004UL + (i & 3);
            fault_log[i].return_pc  = 0x1000 + i * 2;
            fault_log[i].data       = 0x8000 | i;
            fault_log[i].flags_lo   = (UWORD)(i & 1);
            fault_log_count = i + 1;
            if ((i % 50) == 49) Delay(2);
        }
        for (ULONG i = 0; i < 5; i++) {
            g_priv_ring_pc[i] = 0x234 + i; g_priv_ring_op[i] = (8UL << 16) | 0x4E66;
            g_priv_ring_count = i + 1;
        }
        Delay(10);
        logger_stop();
        nlog("[loggertest] done=%d, wpisów F=%lu P=%lu\n", g_logger_done,
             (unsigned long)fault_log_count, (unsigned long)g_priv_ring_count);
        printf("Loggertest OK.\n");
        goto out;
    }

    if (do_sysinfo) {
        /* Czy strona 0 Chip RAM da się zastąpić cieniem ROM-u z wszytym
           ExecBase? Potrzebne: SysBase poza $0-$FFF, co żyje w $100-$FFF, VBR. */
        extern ULONG us_get_vbr_super(void);
        ULONG vbr = Supervisor((ULONG (*)())us_get_vbr_super);
        nlog("[sysinfo] SysBase=%p ThisTask=%p VBR=$%08lX AttnFlags=$%04X\n",
             (void*)SysBase, (void*)SysBase->ThisTask, (unsigned long)vbr,
             (unsigned)SysBase->AttnFlags);
        nlog("[sysinfo] MaxLocMem=$%08lX (koniec Chip)\n",
             (unsigned long)SysBase->MaxLocMem);
        nlog("[sysinfo] SysStk %p..%p  Cold/Cool/Warm=%p/%p/%p KickMem=%p\n",
             SysBase->SysStkLower, SysBase->SysStkUpper,
             SysBase->ColdCapture, SysBase->CoolCapture, SysBase->WarmCapture,
             SysBase->KickMemPtr);
        {
            struct MemHeader *mh;
            for (mh = (struct MemHeader *)SysBase->MemList.lh_Head;
                 mh->mh_Node.ln_Succ; mh = (struct MemHeader *)mh->mh_Node.ln_Succ) {
                nlog("[sysinfo] MemHeader '%s' attr=$%04X lower=%p upper=%p first=%p free=%lu\n",
                     mh->mh_Node.ln_Name ? mh->mh_Node.ln_Name : "?",
                     (unsigned)mh->mh_Attributes, mh->mh_Lower, mh->mh_Upper,
                     (void*)mh->mh_First, (unsigned long)mh->mh_Free);
            }
            int lowdata = 0;
            for (int i = 0; i < 16; i++)
                if ((ULONG)SysBase->IntVects[i].iv_Data < 0x1000 && SysBase->IntVects[i].iv_Data)
                    lowdata++;
            nlog("[sysinfo] IntVects z iv_Data w stronie 0: %d; tc_SPLower=%p tc_SPUpper=%p\n",
                 lowdata, SysBase->ThisTask->tc_SPLower, SysBase->ThisTask->tc_SPUpper);
        }
        const volatile UBYTE *p0 = (const volatile UBYTE *)0;
        ULONG nz_vec = 0, nz_rest = 0;
        for (ULONG i = 0; i < 0x100; i++)   if (p0[i]) nz_vec++;
        for (ULONG i = 0x100; i < 0x1000; i++) if (p0[i]) nz_rest++;
        nlog("[sysinfo] strona 0: niezerowe bajty $0-$FF: %lu, $100-$FFF: %lu\n",
             (unsigned long)nz_vec, (unsigned long)nz_rest);
        nlog("[sysinfo] $0=$%08lX $4(ExecBase)=$%08lX $8=$%08lX\n",
             (unsigned long)*(volatile ULONG*)0, (unsigned long)*(volatile ULONG*)4,
             (unsigned long)*(volatile ULONG*)8);
        for (ULONG i = 0x100; i < 0x1000; i += 0x100) {
            ULONG nz = 0;
            for (ULONG j = 0; j < 0x100; j++) if (p0[i + j]) nz++;
            if (nz) nlog("[sysinfo]   $%03lX-$%03lX: %lu niezerowych\n",
                         (unsigned long)i, (unsigned long)(i + 0xFF), (unsigned long)nz);
        }
        printf("Sysinfo OK. Zobacz RAM:urbanstrike_native.log.\n");
        goto out;
    }

    if (do_jumpstart_wd) {
        /* Test watchdog+trampoline na kontrolowanym kodzie.
           Wstawiamy do $1000 pętlę: `move.b ($A10001).l, d1 ; bra.s -8` –
           nieskończenie faultuje. Watchdog=5 → po 5 faultach hook modyfikuje
           exd_ReturnPC → trampoline → LeaveMMU + longjmp → wracamy do C.
           Jeśli to zadziała, mechanizm wyjścia jest bezpieczny. */
        ULONG limit = 5;
        if (argc >= 4) { limit = (ULONG)atoi(argv[3]); if (!limit) limit = 5; }

        nlog("[jumpstart_wd] >>> watchdog test: pętla faultów + trampoline <<<\n");
        nlog("[jumpstart_wd] watchdog = %lu\n", (unsigned long)limit);

        struct MMUContext *ctx = us_mmu_create_context(rom_base, gram_base);
        if (!ctx) { rc = 13; goto out; }
        if (us_bus_err_install(ctx) != 0) {
            us_mmu_destroy_context();
            rc = 14; goto out;
        }

        /* Pętla w rom_base+$1000:
             $1000: move.b (0x00A10001).l, d1   (6 B)
             $1006: bra.s  $1000                (2 B, offset -8)
           Nigdy nie wraca – wyjście tylko przez trampoline. */
        UBYTE *code = rom_base + 0x1000;
        static const UBYTE test_code[] = {
            0x12, 0x39, 0x00, 0xA1, 0x00, 0x01,  /* move.b (abs.l), d1 */
            0x60, 0xF8                           /* bra.s -8 (do move.b) */
        };
        memcpy(code, test_code, sizeof(test_code));
        CacheClearE(code, sizeof(test_code), CACRF_ClearI | CACRF_ClearD);

        g_us_fault_limit     = limit;
        g_us_fault_counter   = 0;
        g_us_exit_fired      = 0;
        g_us_exit_trampoline = (ULONG)&us_bootstart_exit_c;
        nlog("[jumpstart_wd] exit_c=%p (biblioteka wywoła w user mode przez EXDF_CALL)\n",
             (void*)&us_bootstart_exit_c);
        fflush(g_log);

        void (*target)(void) = (void (*)(void))0x00001000UL;
        int from_longjmp = setjmp(g_bootstart_jmp);
        if (from_longjmp == 0) {
            struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
            if (prev) {
                target();   /* nigdy nie wraca normalnie */
                LeaveMMUContext(FindTask(NULL));
                nlog("[jumpstart_wd] UPS: target() wrócił RTS-em\n");
            } else {
                nlog("[jumpstart_wd] EnterMMUContext FAIL\n");
            }
        } else {
            LeaveMMUContext(FindTask(NULL));
            nlog("[jumpstart_wd] wyjście przez EXDF_CALL po %lu faultach, Leave OK\n",
                 (unsigned long)g_us_fault_counter);
        }

        us_bus_err_remove();
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        nlog("[jumpstart_wd] kontekst zwolniony.\n");
        printf("JumpstartWD zakończony. Zobacz RAM:urbanstrike_native.log.\n");
        goto out;
    }

    if (do_bootstart) {
        /* BOOTSTART: skok do PC=$200 (prawdziwy reset vector Urban Strike).
           Kod gry nigdy nie wraca RTS-em, więc używamy watchdog: po N faultach
           hook modyfikuje exd_ReturnPC na trampoline, która odtwarza SP,
           wywołuje LeaveMMUContext i longjmp – wraca do setjmp tu.
           Log pokaże każdy fault: adres + PC kodu MD → od razu wiemy,
           które sekwencje dostępu do sprzętu gra wywołuje na starcie. */
        ULONG limit = 50;   /* watchdog na faulty */
        ULONG wd_ms = 2000; /* watchdog czasowy */
        if (argc >= 4) { limit = (ULONG)atoi(argv[3]); if (limit == 0) limit = 50; }
        if (argc >= 5) { wd_ms = (ULONG)atoi(argv[4]); if (wd_ms == 0) wd_ms = 2000; }

        nlog("[bootstart] >>> REAL JSR do PC=$200 (Urban Strike reset) <<<\n");
        nlog("[bootstart] watchdog = %lu faultów / %lu ms\n",
             (unsigned long)limit, (unsigned long)wd_ms);

        /* Strona-cień $0-$FFF: Amiga $0-$FF (wektory CPU 0-63 + ExecBase@$4)
           + ROM $100-$FFF (nagłówek MD, kod startowy Segi). */
        ULONG p0_raw_size = 2 * g_pagesize;
        UBYTE *p0_raw = AllocMem(p0_raw_size, MEMF_FAST | MEMF_CLEAR);
        if (!p0_raw) { rc = 16; goto out; }
        UBYTE *p0 = (UBYTE*)(((ULONG)p0_raw + g_pagesize - 1) & ~(g_pagesize - 1));
        {
            const volatile UBYTE *chip0 = (const volatile UBYTE *)0;
            for (ULONG i = 0; i < 0x100; i++) p0[i] = chip0[i];
            memcpy(p0 + 0x100, rom_base + 0x100, 0x1000 - 0x100);
            CacheClearE(p0, 0x1000, CACRF_ClearI | CACRF_ClearD);
        }
        g_us_page0_shadow = p0;
        nlog("[bootstart] strona-cień @%p: $4=%08lX (ExecBase), $200=%02X%02X (tst.l)\n",
             p0, (unsigned long)*(ULONG*)(p0 + 4), p0[0x200], p0[0x201]);

        /* Łatka HAL wait: $7D26 `cmp.l ($FF2EF8).l,d0 ; bge.b $7D26` (8 B)
           → `jsr us_hal_wait_asm.l ; nop`. Gra śpi zamiast spinlocka. */
        if (g_halwait_on) {
            extern void us_hal_wait_asm(void);
            UBYTE *p = rom_base + 0x7D26;
            if (p[0] == 0xB0 && p[1] == 0xB9 && p[6] == 0x6C && p[7] == 0xF8) {
                ULONG a = (ULONG)&us_hal_wait_asm;
                p[0] = 0x4E; p[1] = 0xB9;
                p[2] = (UBYTE)(a >> 24); p[3] = (UBYTE)(a >> 16); p[4] = (UBYTE)(a >> 8); p[5] = (UBYTE)a;
                p[6] = 0x4E; p[7] = 0x71;
                CacheClearE(p, 8, CACRF_ClearI | CACRF_ClearD);
                nlog("[bootstart] patch $7D26 spinlock VBlank → jsr %p (HAL wait)\n", (void*)a);
            } else {
                nlog("[bootstart] UWAGA: $7D26 nie wygląda jak spinlock (%02X%02X..%02X%02X) – bez HAL wait\n",
                     p[0], p[1], p[6], p[7]);
                g_halwait_on = 0;
            }
            /* Dźwięk: biblioteka gry $1135A → jmp us_snd_api_asm (próbki przez
               Paulę). Bez SOUND= biblioteka zostaje (Z80FLAG, cisza). */
            if (g_snd_dir) {
                extern void us_snd_api_asm(void);
                UBYTE *q = rom_base + 0x1135A;
                if (q[0] == 0x4A && q[1] == 0x40 && q[2] == 0x66) {
                    int n = snd_load(g_snd_dir);
                    if (n > 0) {
                        ULONG a = (ULONG)&us_snd_api_asm;
                        q[0] = 0x4E; q[1] = 0xF9;
                        q[2] = (UBYTE)(a >> 24); q[3] = (UBYTE)(a >> 16); q[4] = (UBYTE)(a >> 8); q[5] = (UBYTE)a;
                        CacheClearE(q, 6, CACRF_ClearI | CACRF_ClearD);
                        g_snd_on = 1;
                    }
                    nlog("[snd] %s: %d próbek, %lu KB; API $1135A → %s\n", g_snd_dir, n,
                         (unsigned long)(snd_loaded_bytes >> 10), n > 0 ? "Paula" : "bez zmian (cisza)");
                    {
                        APTR cb = AllocMem(64, MEMF_CHIP);
                        ULONG pd = GetProperties(DefaultContext(), (ULONG)cb, TAG_DONE);
                        ULONG pg = g_us_ctx ? GetProperties(g_us_ctx, (ULONG)cb, TAG_DONE) : 0;
                        nlog("[snd] Chip %p: MMU domyślny=%08lX gry=%08lX (CI=$40 CB=$2000 IMPRECISE=$200000)\n",
                             cb, (unsigned long)pd, (unsigned long)pg);
                        if (cb) FreeMem(cb, 64);
                    }
                } else {
                    nlog("[snd] UWAGA: $1135A nie wygląda jak dispatcher – bez dźwięku\n");
                }
            }
            /* Pętle „czekaj na flagę klatki": btst.b #0,($FF0420).l ; beq.b -8 */
            {
                extern void us_hal_waitflag_asm(void);
                static const UBYTE pat[10] = { 0x08,0x39,0x00,0x00,0x00,0xFF,0x04,0x20,0x67,0xF6 };
                ULONG a = (ULONG)&us_hal_waitflag_asm;
                int n = 0;
                for (ULONG off = 0; off + 10 <= ROM_SIZE; off += 2) {
                    if (memcmp(rom_base + off, pat, 10) != 0) continue;
                    UBYTE *q = rom_base + off;
                    q[0] = 0x4E; q[1] = 0xB9;
                    q[2] = (UBYTE)(a >> 24); q[3] = (UBYTE)(a >> 16); q[4] = (UBYTE)(a >> 8); q[5] = (UBYTE)a;
                    q[6] = 0x4E; q[7] = 0x71; q[8] = 0x4E; q[9] = 0x71;
                    n++;
                }
                CacheClearU();
                nlog("[bootstart] patch pętli flagi $FF0420: %d miejsc → jsr %p\n", n, (void*)a);
            }
            {   /* to samo dla flagi $FF12FA (pętla lotu) */
                extern void us_hal_waitflag2_asm(void);
                static const UBYTE pat[10] = { 0x08,0x39,0x00,0x00,0x00,0xFF,0x12,0xFA,0x67,0xF6 };
                ULONG a = (ULONG)&us_hal_waitflag2_asm;
                int n = 0;
                for (ULONG off = 0; off + 10 <= ROM_SIZE; off += 2) {
                    if (memcmp(rom_base + off, pat, 10) != 0) continue;
                    UBYTE *q = rom_base + off;
                    q[0] = 0x4E; q[1] = 0xB9;
                    q[2] = (UBYTE)(a >> 24); q[3] = (UBYTE)(a >> 16); q[4] = (UBYTE)(a >> 8); q[5] = (UBYTE)a;
                    q[6] = 0x4E; q[7] = 0x71; q[8] = 0x4E; q[9] = 0x71;
                    n++;
                }
                CacheClearU();
                nlog("[bootstart] patch pętli flagi $FF12FA: %d miejsc → jsr %p\n", n, (void*)a);
            }
        }

        /* Z80 RAM 8 KB jako prawdziwa pamięć (REMAPPED). */
        ULONG z80_raw_size = 0x2000 + g_pagesize;
        UBYTE *z80_raw = AllocMem(z80_raw_size, MEMF_FAST | MEMF_CLEAR);
        if (!z80_raw) { FreeMem(p0_raw, p0_raw_size); rc = 16; goto out; }
        g_us_z80ram = (void*)(((ULONG)z80_raw + g_pagesize - 1) & ~(g_pagesize - 1));

        /* Prywatny stos 64 KB dla kodu gry (stos Shella może być za mały). */
        ULONG stack_size = 0x10000;
        UBYTE *stack_mem = AllocMem(stack_size, MEMF_FAST | MEMF_CLEAR);
        if (!stack_mem) { FreeMem(p0_raw, p0_raw_size); rc = 16; goto out; }
        void *stack_top = stack_mem + stack_size - 64;

        /* Jedyne dwa miejsca w ROM-ie ustawiające SP – oba w stronie 0:
             $6A0: movea.l #$FFFE00,a7   (2E7C 00FFFE00)
             $6E0: movea.l #$0,a7        (2E7C 00000000 → $FFFFFFFC po wrap)
           Stos gry musi być w Fast RAM: wyjątki Exec (timer) i EXDF_CALL
           pchają ramki na USP w supervisor, który aliasu gameRAM nie widzi
           (29.11.2026: crash ~3 s po starcie = wyjątek timera na SP=$FFFFFFxx). */
        {
            static const ULONG sp_sites[] = { 0x6A0, 0x6E0 };
            for (unsigned i = 0; i < 2; i++) {
                ULONG off = sp_sites[i];
                if (p0[off] == 0x2E && p0[off + 1] == 0x7C) {
                    ULONG v = (ULONG)stack_top;
                    p0[off + 2] = (UBYTE)(v >> 24); p0[off + 3] = (UBYTE)(v >> 16);
                    p0[off + 4] = (UBYTE)(v >> 8);  p0[off + 5] = (UBYTE)v;
                    nlog("[bootstart] patch $%03lX movea.l #%p,a7\n", (unsigned long)off, stack_top);
                } else {
                    nlog("[bootstart] UWAGA: $%03lX nie jest movea.l #imm,a7 (%02X%02X)\n",
                         (unsigned long)off, p0[off], p0[off + 1]);
                }
            }
            CacheClearE(p0, 0x1000, CACRF_ClearI | CACRF_ClearD);
        }

        struct MMUContext *ctx = us_mmu_create_context(rom_base, gram_base);
        if (!ctx) { FreeMem(stack_mem, stack_size); FreeMem(p0_raw, p0_raw_size); rc = 13; goto out; }
        if (us_bus_err_install(ctx) != 0) {
            nlog("[bootstart] install FAIL\n");
            us_mmu_destroy_context();
            FreeMem(stack_mem, stack_size); FreeMem(p0_raw, p0_raw_size);
            rc = 14; goto out;
        }

        /* Trap handler: instrukcje uprzywilejowane kodu MD. */
        struct Task *me = FindTask(NULL);
        g_us_old_trapcode = me->tc_TrapCode;
        me->tc_TrapCode = (APTR)us_trap_entry;
        g_us_priv_exit_pc = (ULONG)&us_priv_exit_user;
        g_us_priv_exit_reason = 0;
        g_us_phys_p0 = (ULONG)p0; g_us_phys_rom = (ULONG)rom_base; g_us_phys_gram = (ULONG)gram_base;
        g_vb_handler = ((ULONG)rom_base[0x78] << 24) | ((ULONG)rom_base[0x79] << 16)
                     | ((ULONG)rom_base[0x7A] << 8)  |  (ULONG)rom_base[0x7B];
        g_vb_delivered = g_vb_skipped_ipl = g_vb_skipped_flush = 0;
        g_vb_pending = 0; g_vb_handler_addr = g_vb_handler; g_vb_delivered_trap = 0;
        g_user_quit = 0; g_frames_drawn = 0;
        /* HAL md/: VDP + pady; RAM gry = gameRAM (DMA czyta prawdziwą pamięć). */
        md_init(rom_base, ROM_SIZE);
        md.ram = gram_base;
        nlog("[md] HAL %s, okno %s\n", g_us_md_hal ? "md/" : "stuby", g_window_on ? "tak" : "nie");
        for (int i = 0; i < 8; i++) g_priv_count[i] = 0;
        g_md_usp = 0; g_md_sr_hi = 0x27;
        nlog("[bootstart] trap handler %p (stary %p), stos gry %p\n",
             (void*)&us_trap_entry, g_us_old_trapcode, stack_top);

        g_us_fault_limit     = limit;
        g_us_fault_counter   = 0;
        g_us_exit_fired      = 0;
        g_us_instr_fault_addr = 0;
        g_us_exit_trampoline = (ULONG)&us_bootstart_exit_c;
        nlog("[bootstart] exit_c=%p (EXDF_CALL w user mode)\n",
             (void*)&us_bootstart_exit_c);
        fflush(g_log);

        if (wd_timer_start(wd_ms) != 0) {
            nlog("[bootstart] timer watchdog FAIL\n");
            wd_timer_stop();
            me->tc_TrapCode = g_us_old_trapcode;
            us_bus_err_remove();
            us_mmu_destroy_context();
            FreeMem(stack_mem, stack_size); FreeMem(p0_raw, p0_raw_size);
            FreeMem(z80_raw, z80_raw_size); g_us_z80ram = NULL;
            g_us_page0_shadow = NULL;
            rc = 15; goto out;
        }
        fflush(g_log);

        /* Próbkowanie PC gry z przerwania VERTB (50 Hz). */
        g_vertb_is.is_Node.ln_Type = NT_INTERRUPT;
        g_vertb_is.is_Node.ln_Pri  = -60;
        g_vertb_is.is_Node.ln_Name = (char *)"urbanstrike-pcsample";
        g_vertb_is.is_Data = NULL;
        g_vertb_is.is_Code = (void (*)())us_vertb_server;
        AddIntServer(INTB_VERTB, &g_vertb_is);
        g_vertb_added = 1;

        /* Pomiar wolnego CPU: proces prio -5 liczy obroty; 1 s kalibracji
           przed grą (gra jeszcze nie działa, tykacz nie renderuje). */
        g_idle_count = 0; g_idle_quit = 0; g_idle_done = 0;
        if (CreateNewProcTags(NP_Entry, (ULONG)idle_entry, NP_Name, (ULONG)"urbanstrike-idle",
                              NP_StackSize, 4000, NP_Priority, -5, TAG_DONE)) {
            Delay(50);
            g_idle_cal = g_idle_count / 1;   /* ~1 s */
            g_cal_ec = g_run_ec;
            nlog("[idle] kalibracja: %lu obrotów/s\n", (unsigned long)g_idle_cal);
        } else {
            g_idle_done = 1;
        }

        /* Logger na dysk: TRACE=ścieżka (domyślnie obok logu, URBAN:trace.log
           na WinUAE, RAM:urbanstrike_trace.log na prawdziwej Amidze). */
        const char *trace_path = "RAM:urbanstrike_trace.log";
        for (int i = 1; i < argc; i++)
            if (strncmp(argv[i], "TRACE=", 6) == 0) trace_path = argv[i] + 6;
        int logger_on = strcmp(trace_path, "none") != 0;
        if (!logger_on)
            nlog("[bootstart] logger wyłączony (TRACE=none)\n");
        else if (logger_start(trace_path) == 0)
            nlog("[bootstart] logger → %s\n", trace_path);
        else
            nlog("[bootstart] logger FAIL\n");
        Delay(5);

        void (*target)(void) = (void (*)(void))0x00000200UL;
        g_game_stack_top = stack_top;              /* RESET gry (Esc w misji) */
        int from_longjmp = setjmp(g_bootstart_jmp);

        if (from_longjmp == 0) {
            /* Normalna ścieżka: Enter + skok do kodu gry na prywatnym stosie. */
            struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
            if (prev) {
                if (g_fast_on && !g_us_old_vec2) {         /* raz – także po RESET gry */
                    g_fast_handled = g_fast_fallback = g_fast_mismatch = g_fast_fb_count = 0;
                    g_us_new_vec2 = (ULONG)&us_fast_bus_entry;
                    g_us_old_vec2 = Supervisor((ULONG (*)())us_set_vec2_super);
                }
                g_wd_armed = 1;
                g_us_trap_armed = 1;
                us_call_on_stack(target, stack_top);   /* JSR $200 – nie wraca */
                g_us_trap_armed = 0;
                g_wd_armed = 0;
                LeaveMMUContext(FindTask(NULL));
                nlog("[bootstart] kod MD wrócił RTS-em (nieoczekiwane!)\n");
            } else {
                nlog("[bootstart] EnterMMUContext FAIL\n");
            }
        } else {
            g_us_trap_armed = 0;
            LeaveMMUContext(FindTask(NULL));
            static const char *reasons[] = {
                "?", "watchdog FAULTÓW", "watchdog CZASOWY",
                "STOP #imm (gra czeka na przerwanie)", "RTE",
                "NIEZNANA instrukcja uprzywilejowana", "INNY WYJĄTEK CPU",
                "zamknięcie okna / Esc" };
            int r = (from_longjmp >= 1 && from_longjmp <= 7) ? from_longjmp : 0;
            nlog("[bootstart] wyjście: %s (faultów %lu)\n",
                 reasons[r], (unsigned long)g_us_fault_counter);
            {   /* to samo do pliku śladu – native.log może nie dotrzeć na dysk hosta */
                char nb[400]; char *p = nb;
                p = put_str(p, "X exit="); p = put_dec(p, (ULONG)from_longjmp, 1);
                p = put_str(p, " faults="); p = put_dec(p, g_us_fault_counter, 1);
                p = put_str(p, " lastPC="); p = put_hex(p, g_priv_last_pc, 8);
                p = put_str(p, " sp="); p = put_hex(p, g_wd_exit_sp, 8);
                p = put_str(p, " stack=");
                for (int i = 0; i < 12; i++) { p = put_hex(p, g_wd_exit_stack[i], 8); *p++ = ' '; }
                *p++ = '\n'; *p = 0;
                trace_note(nb);
            }
            if (g_us_instr_fault_addr)
                nlog("[bootstart]   FETCH INSTRUKCJI ze strony INVALID: $%08lX (dziki skok)\n",
                     (unsigned long)g_us_instr_fault_addr);
            if (from_longjmp == 6)
                nlog("[bootstart]   wektor %lu PC=$%08lX ramka: SR=$%04X PC=$%04X%04X fmt=$%04X +8: %04X %04X %04X %04X\n",
                     (unsigned long)g_priv_last_vec, (unsigned long)g_priv_last_pc,
                     g_priv_last_frame[0], g_priv_last_frame[1], g_priv_last_frame[2],
                     g_priv_last_frame[3], g_priv_last_frame[4], g_priv_last_frame[5],
                     g_priv_last_frame[6], g_priv_last_frame[7]);
        }
        me->tc_TrapCode = g_us_old_trapcode;
        g_us_priv_exit_pc = 0;
        if (g_fast_on && g_us_old_vec2) {
            g_us_new_vec2 = g_us_old_vec2;
            Supervisor((ULONG (*)())us_set_vec2_super);
            g_us_old_vec2 = 0;
            nlog("[fast] bus error: obsłużone=%lu fallback=%lu (EA≠fault %lu) ostatni op=$%04lX PC=$%08lX\n",
                 (unsigned long)g_fast_handled, (unsigned long)g_fast_fallback,
                 (unsigned long)g_fast_mismatch, (unsigned long)g_fast_last_op,
                 (unsigned long)g_fast_last_pc);
            for (ULONG i = 0; i < g_fast_fb_count && i < 16; i++)
                nlog("[fast]   fallback PC=$%08lX op=$%04lX\n",
                     (unsigned long)g_fast_fb_pc[i], (unsigned long)g_fast_fb_op[i]);
        }
        trace_note("X trap handler restored\n");

        nlog("[priv] usp=%lu move#sr=%lu logic_sr=%lu moveDnsr=%lu movesrDn=%lu stop=%lu rte=%lu unknown=%lu\n",
             (unsigned long)g_priv_count[0], (unsigned long)g_priv_count[1],
             (unsigned long)g_priv_count[2], (unsigned long)g_priv_count[3],
             (unsigned long)g_priv_count[4], (unsigned long)g_priv_count[5],
             (unsigned long)g_priv_count[6], (unsigned long)g_priv_count[7]);
        nlog("[priv] ostatnia: PC=$%08lX op=$%04lX  wirtualne USP=$%08lX SR_hi=$%02X\n",
             (unsigned long)g_priv_last_pc, (unsigned long)g_priv_last_op,
             (unsigned long)g_md_usp, (unsigned)g_md_sr_hi);
        nlog("[vb] tyknięć=%lu dostarczone=%lu (+%lu z trapu po IPL) pominięte(IPL)=%lu pominięte(zrzut)=%lu wyjątków=%lu klatek=%lu\n",
             (unsigned long)g_tick_count, (unsigned long)g_vb_delivered,
             (unsigned long)g_vb_delivered_trap,
             (unsigned long)g_vb_skipped_ipl, (unsigned long)g_vb_skipped_flush,
             (unsigned long)g_exc_count, (unsigned long)g_frames_drawn);
        if (g_t_n)
            {
                extern uint32_t md_stat_bc_redraw, md_stat_bc_frames;
                extern int md_render_bcache;
                nlog("[stats] plan B z pamięci podręcznej: %lu klatek, przerysowanych komórek średnio %lu na klatkę, F9 naciśnięty %lu razy, na końcu %s\n",
                     (unsigned long)md_stat_bc_frames,
                     (unsigned long)(md_stat_bc_frames ? md_stat_bc_redraw / md_stat_bc_frames : 0),
                     (unsigned long)g_bc_toggles, md_render_bcache ? "włączony" : "wyłączony");
            }
            {
                extern uint32_t md_stat_bhigh_drawn, md_stat_bhigh_skipped, md_stat_ac_redraw;
                nlog("[stats] plan A z pamięci podręcznej: przerysowanych komórek razem %lu\n",
                     (unsigned long)md_stat_ac_redraw);
                nlog("[stats] plan B high: przerysowanych komórek %lu, pominiętych (nic nie przykryło) %lu\n",
                     (unsigned long)md_stat_bhigh_drawn, (unsigned long)md_stat_bhigh_skipped);
            }
            nlog("[stats] kopia klatki: MOVE16 %lu, WriteChunkyPixels %lu%s\n",
                 (unsigned long)g_blit_m16, (unsigned long)g_blit_wcp, g_move16 ? "" : " (NOMOVE16)");
            nlog("[stats] migawki po VBlank: %lu, bez zmian w VDP (pominięte): %lu, ze zmianą przewinięcia B: %lu, render w tykaczu (zapas): %lu%s\n",
                 (unsigned long)g_snap_seq, (unsigned long)g_snap_same, (unsigned long)g_snap_scroll_moves,
                 (unsigned long)g_snap_fallback, g_snap_on ? "" : " (NOSNAP)");
            nlog("[stats] na klatkę: render %lu us, konwersja/paleta %lu us, blit %lu us (%s, %lu klatek)\n",
                 (unsigned long)((g_t_render / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_conv / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_blit / g_t_n) * 1000UL / 709UL),
                 g_clut ? "CLUT 8-bit WriteChunkyPixels" : "ARGB WritePixelArray",
                 (unsigned long)g_t_n);
        if (g_t_n)
            nlog("[stats] render: paleta+memset %lu us, plan B %lu us, plan A %lu us, sprite'y niskie %lu us, plany high %lu us, sprite'y wysokie %lu us\n",
                 (unsigned long)((g_t_stage[0] / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_stage[1] / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_stage[2] / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_stage[3] / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_stage[4] / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_stage[5] / g_t_n) * 1000UL / 709UL));
        nlog("[md] VDP reg0=%02X reg1=%02X reg2=%02X reg5=%02X reg12=%02X frame_count=%lu unhandled R=%lu W=%lu\n",
             md.vdp.regs[0], md.vdp.regs[1], md.vdp.regs[2], md.vdp.regs[5], md.vdp.regs[12],
             (unsigned long)md.frame_count, (unsigned long)md.unhandled_reads,
             (unsigned long)md.unhandled_writes);

        wd_timer_stop();
        trace_note("X timer stopped\n");
        {
            ULONG total = g_idle_count;
            g_idle_quit = 1;
            for (int i = 0; i < 50 && !g_idle_done; i++) Delay(1);
            /* obroty w czasie gry = total - kalibracja; czas gry ≈ wd_ms */
            ULONG in_game = total > g_idle_cal ? total - g_idle_cal : 0;
            ULONG run_ms = (g_run_ec - g_cal_ec) / 709;    /* E-Clock 709 379 Hz */
            ULONG secs = run_ms / 1000; if (!secs) secs = 1;
            ULONG per_s = in_game / secs;
            nlog("[idle] czas gry %lu s (E-Clock), wolne CPU co 5 s:", (unsigned long)secs);
            for (int k = 0; k < g_idle_win_n; k++) nlog(" %u", (unsigned)g_idle_win[k]);
            nlog("\n");
            nlog("[rwin] okno 250 tyknięć: wolne%% | klatek | plan B, plan A, sprite'y+high, blit [0,1 ms/klatkę] | puste kafelki B%%, A%% | logika gry %% tyknięć\n");
            for (int k = 0; k < g_idle_win_n; k++)
                nlog("[rwin] %3d: %3u%% | %3u | %3u %3u %3u %3u | %3u %3u | %3u\n", k, (unsigned)g_idle_win[k],
                     (unsigned)g_rwin[k].frames, (unsigned)g_rwin[k].ms10[0], (unsigned)g_rwin[k].ms10[1],
                     (unsigned)g_rwin[k].ms10[2], (unsigned)g_rwin[k].ms10[3],
                     (unsigned)g_rwin[k].empty[0], (unsigned)g_rwin[k].empty[1], (unsigned)g_rwin[k].logic);
            {   /* 5 najcięższych okien (najmniej wolnego CPU) */
                int used[IDLE_WIN_MAX] = {0};
                nlog("[heavy] najcięższe okna (nr: wolne%%, B A S blit, logika%%):");
                for (int t = 0; t < 5 && t < g_idle_win_n; t++) {
                    int best = -1;
                    for (int k = 0; k < g_idle_win_n; k++)
                        if (!used[k] && (best < 0 || g_idle_win[k] < g_idle_win[best])) best = k;
                    used[best] = 1;
                    nlog(" %d: %u%%, %u %u %u %u, %u%%;", best, (unsigned)g_idle_win[best],
                         (unsigned)g_rwin[best].ms10[0], (unsigned)g_rwin[best].ms10[1],
                         (unsigned)g_rwin[best].ms10[2], (unsigned)g_rwin[best].ms10[3], (unsigned)g_rwin[best].logic);
                }
                nlog("\n");
            }
            nlog("[rwin] przewinięcie nie co 8 px: B %lu, A %lu z %lu klatek\n",
                 (unsigned long)md_stat_unaligned[0], (unsigned long)md_stat_unaligned[1],
                 (unsigned long)md_stat_frames);
            if (g_snd_on)
                nlog("[snd] graj=%lu stop=%lu brak próbki=%lu tyknięć=%lu przerw Pauli=%lu zestaw=%d\n",
                     (unsigned long)snd_stat_play, (unsigned long)snd_stat_stop, (unsigned long)snd_stat_missing,
                     (unsigned long)snd_stat_ticks, (unsigned long)snd_stat_underrun, snd_cur_set);
            if (g_snd_on && snd_missing_n) {
                nlog("[snd] brak w paczce (zestaw:id):");
                for (int k = 0; k < snd_missing_n; k++)
                    nlog(" %d:%02X", snd_missing[k] >> 8, snd_missing[k] & 0xFF);
                nlog("\n");
            }
            if (g_snd_on)
                nlog("[snd] mikser: średnio %lu us na tyknięcie, maks. %lu us (%lu tyknięć); "
                     "tykacz: najdłuższy odstęp %lu ms, odstępów > 50 ms: %lu\n",
                     (unsigned long)(snd_stat_mix_n ? snd_stat_mix_us / snd_stat_mix_n : 0),
                     (unsigned long)snd_stat_mix_max_us, (unsigned long)snd_stat_mix_n,
                     (unsigned long)(g_tick_gap_max / 709), (unsigned long)g_tick_gap_late);
            if (g_snd_on) {
                nlog("[snd] przerwy Pauli: proces dźwięku spóźniony %lu, proces zdążył %lu; przebudzenia procesu: najdłuższy odstęp %lu ms, odstępów > 30 ms: %lu\n",
                     (unsigned long)snd_ur_late, (unsigned long)snd_ur_ontime,
                     (unsigned long)(g_snd_gap_max / 1000), (unsigned long)g_snd_gap30);
                nlog("[snd] przerwy przy tyknięciu:");
                for (int k = 0; k < snd_ur_n; k++) nlog(" %lu", (unsigned long)snd_ur_ring[k]);
                nlog("\n[vb] przestoje tykacza > 50 ms (tyknięcie:ms):");
                for (int k = 0; k < g_gap_ring_n; k++)
                    nlog(" %lu:%lu", (unsigned long)g_gap_ring_tick[k], (unsigned long)g_gap_ring_ms[k]);
                nlog("\n");
            }
            if (g_snd_on && snd_use_ahi == 1)
                nlog("[snd] AHI: oddanych buforów %lu, pierwszy przy tyknięciu %lu, ostatni przy %lu (z %lu)\n",
                     (unsigned long)snd_stat_ahi_done, (unsigned long)(snd_stat_ahi_first ? snd_stat_ahi_first - 1 : 0),
                     (unsigned long)snd_stat_ahi_last, (unsigned long)g_tick_count);
            if (g_snd_on)
                nlog("[snd] wirnik: włączeń=%lu zmian wysokości=%lu ROTORVOL=%d%%\n",
                     (unsigned long)snd_stat_rotor_on, (unsigned long)snd_stat_rotor_pp, snd_rotor_vol);
            if (g_snd_on)
                for (int k = 0; k < snd_calls_n; k++)
                    nlog("[sndcall] fn=%u %08lX x%lu od tyknięcia %lu\n", (unsigned)snd_calls[k].fn,
                         (unsigned long)snd_calls[k].v, (unsigned long)snd_calls[k].count,
                         (unsigned long)snd_calls[k].first);
            if (g_snd_on)
                nlog("[snd] przerwań AUD0=%lu buforów z dźwiękiem=%lu\n",
                     (unsigned long)snd_stat_irq, (unsigned long)snd_stat_queued);
            if (g_snd_on)
                nlog("[snd] wyjście=%s głosów uruchomionych=%lu bloków z głosem=%lu szczyt miksu=%lu\n",
                     g_snd_out == 3 ? "Paula-rejestry" : g_snd_out == 2 ? "AHI" : g_snd_out == 1 ? "audio.device" : "BRAK",
                     (unsigned long)snd_stat_started, (unsigned long)snd_stat_voiceblocks, (unsigned long)snd_stat_peak);
            nlog("[halwait] wait_frames=%lu waitflag=%lu waitflag2($FF12FA)=%lu uśpień=%lu\n",
                 (unsigned long)g_halwait_calls, (unsigned long)g_halflag_calls,
                 (unsigned long)g_halflag2_calls, (unsigned long)g_halwait_sleeps);
            nlog("[ekran] tryb RTG $%08lX \"%s\"\n", (unsigned long)g_mode_id, g_mode_name);
            {
                ULONG cnt = g_sr_n < SCROLL_RING ? g_sr_n : SCROLL_RING;
                ULONG start = g_sr_n - cnt;
                nlog("[scroll] ostatnie %lu migawek: dx,dy(odstęp w tyknięciach, gdy ≠1):\n", (unsigned long)cnt);
                for (ULONG i = 0; i < cnt; i++) {
                    ULONG k = (start + i) % SCROLL_RING;
                    if (g_sr_dt[k] != 1) nlog(" %d,%d(%u)", g_sr_dx[k], g_sr_dy[k], g_sr_dt[k]);
                    else nlog(" %d,%d", g_sr_dx[k], g_sr_dy[k]);
                    if ((i % 20) == 19) nlog("\n");
                }
                nlog("\n");
            }
            nlog("[ekran] zamian buforów: %lu, nieudanych: %lu, bez odpowiedzi w 100 ms: %lu, błąd przydziału buforów: %d\n",
                 (unsigned long)g_vs_flips, (unsigned long)g_vs_fail, (unsigned long)g_vs_timeouts, g_sb_err);
            if (g_vs_flips > 1)
                nlog("[ekran] na zamianę (us, średnio/maks.): praca tykacza %lu/%lu, ChangeScreenBuffer %lu/%lu, czekanie na odświeżenie %lu/%lu\n",
                     (unsigned long)(g_vs_work_sum / (g_vs_flips - 1)), (unsigned long)g_vs_work_max,
                     (unsigned long)(g_vs_call_sum / g_vs_flips), (unsigned long)g_vs_call_max,
                     (unsigned long)(g_vs_wait_sum / g_vs_flips), (unsigned long)g_vs_wait_max);
            if (g_vertb_added) { RemIntServer(INTB_VERTB, &g_vertb_is); g_vertb_added = 0; }
            if (g_ap_n) nlog("[autopad] zdarzeń %d, wykonanych %d, AUTOQUIT %lu\n", g_ap_n, g_ap_i, (unsigned long)g_autoquit);
            nlog("[joy] odczytów %lu, ogień %lu, w misji %lu, menu główne %lu, typ $%08lX, ostatnie czekanie $%06lX\n",
                 (unsigned long)g_dbg_joy_n, (unsigned long)g_dbg_red_n, (unsigned long)g_dbg_mis_n,
                 (unsigned long)g_dbg_menu_n, (unsigned long)g_dbg_type, (unsigned long)g_wait_ret);
            nlog("[yield] oddań procesora z obsług nadzorcy: %lu (co %ld wyjście%s)\n",
                 (unsigned long)g_yield_done, (long)g_yield_n, g_yield_n ? "" : ", NOYIELD");
            nlog("[stall] próbek PC w przestojach (tykacz stoi >= 60 ms): %lu\n", (unsigned long)g_stall_samples);
            for (int k = 0; k < g_stall_used; k++)
                nlog("[stall] PC~$%08lX %s: %lu\n", (unsigned long)(g_stall_key[k] & ~1UL),
                     (g_stall_key[k] & 1) ? "S" : "U", (unsigned long)g_stall_cnt[k]);
            nlog("[pcsample] VERTB: próbek %lu: kod gry %lu, supervisor %lu, user poza ROM %lu\n",
                 (unsigned long)g_pch_total, (unsigned long)g_pch_game,
                 (unsigned long)g_pch_super, (unsigned long)g_pch_other);
            for (int pass = 0; pass < 10; pass++) {       /* top 10 */
                int best = -1;
                for (int i = 0; i < g_pch_used; i++)
                    if (g_pch_cnt[i] && (best < 0 || g_pch_cnt[i] > g_pch_cnt[best])) best = i;
                if (best < 0) break;
                nlog("[pcsample] PC~$%06lX: %lu próbek\n", (unsigned long)g_pch_addr[best],
                     (unsigned long)g_pch_cnt[best]);
                g_pch_cnt[best] = 0;
            }
            nlog("[idle] w grze: %lu obrotów/s = wolne CPU %lu%% (gra + tykacz zajmują %lu%%)\n",
                 (unsigned long)per_s,
                 (unsigned long)(g_idle_cal ? per_s * 100UL / g_idle_cal : 0),
                 (unsigned long)(g_idle_cal ? 100UL - (per_s * 100UL / g_idle_cal > 100 ? 100 : per_s * 100UL / g_idle_cal) : 0));
        }
        if (logger_on) {
            logger_stop();
            nlog("[bootstart] logger zatrzymany (done=%d)\n", g_logger_done);
        }
        us_bus_err_remove();
        trace_note("X hook removed\n");
        FreeMem(stack_mem, stack_size);
        g_us_page0_shadow = NULL;
        nlog("[bootstart] hook zdjęty\n");
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        trace_note("X context destroyed\n");
        FreeMem(p0_raw, p0_raw_size);
        FreeMem(z80_raw, z80_raw_size);
        g_us_z80ram = NULL;
        nlog("[bootstart] kontekst zwolniony.\n");
        trace_note("X done\n");
        printf("Bootstart zakończony. Zobacz RAM:urbanstrike_native.log.\n");
        goto out;
    }

    if (do_jumpstart) {
        /* JUMPSTART: wykonanie prawdziwego kodu MD w naszym kontekście.
           Wstawiamy do rom_base[0x1000..] krótki kod:
               NOP; NOP                                 ; wyrównanie, łatwa identyfikacja
               move.b  (0x00A10001).l, d1               ; przez hook → d1.b = $A0
               move.l  d1, (0x00FF8000).l               ; zapis do gameRAM offset $8000
               rts
           Flush cache, Enter, JSR 0x1000, Leave, sprawdź gram_base[0x8000].
           Dowodzi: MMU remapuje $1000→rom_base+$1000, CPU wykonuje kod, hook
           łapie fault z WEWNĄTRZ kodu MD (nie tylko z kodu Amigi), gameRAM
           zapis dociera do gram_base. */
        nlog("[jumpstart] >>> JSR do logical $1000 w kontekście MMU <<<\n");
        struct MMUContext *ctx = us_mmu_create_context(rom_base, gram_base);
        if (!ctx) { rc = 13; goto out; }
        if (us_bus_err_install(ctx) != 0) {
            nlog("[jumpstart] install FAIL\n");
            us_mmu_destroy_context();
            rc = 14; goto out;
        }

        /* Wstaw testowy kod do bufora ROM pod offset $1000. */
        UBYTE *code = rom_base + 0x1000;
        static const UBYTE test_code[] = {
            0x4E, 0x71,                       /* NOP */
            0x4E, 0x71,                       /* NOP */
            0x12, 0x39, 0x00, 0xA1, 0x00, 0x01, /* move.b (0x00A10001).l, d1 */
            0x23, 0xC1, 0x00, 0xFF, 0x80, 0x00, /* move.l d1, (0x00FF8000).l */
            0x4E, 0x75                        /* RTS */
        };
        memcpy(code, test_code, sizeof(test_code));
        nlog("[jumpstart] kod wstawiony pod rom_base+$1000 (%zu B)\n",
             sizeof(test_code));

        /* Flush cache 68060: zapisy do code są w d-cache COPYBACK, i-cache
           ich nie widzi, dlatego CacheClearE z CACRF_ClearI|CACRF_ClearD. */
        CacheClearE(code, sizeof(test_code), CACRF_ClearI | CACRF_ClearD);
        nlog("[jumpstart] cache flushed (I+D)\n");

        /* Wyzeruj docelowy sygnał w gameRAM, żeby widzieć różnicę. */
        *(volatile ULONG*)(gram_base + 0x8000) = 0xDEADBEEFUL;
        fflush(g_log);

        void (*target)(void) = (void (*)(void))0x00001000UL;
        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        if (prev) {
            target();   /* JSR do logical $1000 */
            LeaveMMUContext(FindTask(NULL));
        }

        ULONG result = *(volatile ULONG*)(gram_base + 0x8000);
        nlog("[jumpstart] Enter zwrócił %p\n", prev);
        nlog("[jumpstart] gram[$8000] = $%08lX  (dolny bajt ma być $A0; górne 3 = śmieci z D1)\n",
             (unsigned long)result);
        /* Sprawdzamy TYLKO dolny bajt – górne 3 bajty D1 mają dowolną wartość z C.
           Fault na $A10001 oznacza że hook zareagował z WEWNĄTRZ natywnego kodu MD;
           dolny bajt = $A0 oznacza że EXDF_READBACK dał wartość do D1 i move.l
           zapisał ją do gameRAM przez remap. Łańcuch działa. */
        UBYTE lo = (UBYTE)(result & 0xFFUL);
        nlog("[jumpstart] wynik: %s (dolny bajt = $%02X)\n",
             (lo == 0xA0) ? "OK – kod MD wykonany natywnie w kontekście MMU"
                          : "FAIL – zobacz log hook'a",
             lo);

        us_bus_err_remove();
        nlog("[jumpstart] hook zdjęty\n");
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        nlog("[jumpstart] kontekst zwolniony.\n");
        printf("Jumpstart zakończony. Zobacz RAM:urbanstrike_native.log.\n");
        goto out;
    }

    if (do_fullctx) {
        /* PEŁNY kontekst MMU: ROM na $0, gameRAM na $FF0000, hook $A/$C.
           Enter + odczyt ROM z $0 (powinien zgadzać się z bajtami pliku) +
           zapis do $FF0000 + odczyt tego samego + Leave. Walidacja remapowania. */
        nlog("[fullctx] >>> PEŁNY kontekst (ROM@$0, gameRAM@$FF0000, hook) <<<\n");
        struct MMUContext *ctx = us_mmu_create_context(rom_base, gram_base);
        if (!ctx) {
            nlog("[fullctx] create full context FAIL\n");
            rc = 13; goto out;
        }
        if (us_bus_err_install(ctx) != 0) {
            nlog("[fullctx] install FAIL\n");
            us_mmu_destroy_context();
            rc = 14; goto out;
        }
        nlog("[fullctx] hook OK, Enter + ROM read + RAM write/read + Leave\n");
        /* Oczekiwane bajty z ROM-u na offsetach $1000 i $1FF000 (header).
           Wektory $0-$FFF zostają w default context i nie są tu testowane
           (zobacz komentarz w us_mmu_configure). */
        ULONG expected_1000 = ((ULONG)rom_base[0x1000] << 24)
                            | ((ULONG)rom_base[0x1001] << 16)
                            | ((ULONG)rom_base[0x1002] <<  8)
                            |  (ULONG)rom_base[0x1003];
        ULONG expected_1FF = ((ULONG)rom_base[0x1FF000] << 24)
                           | ((ULONG)rom_base[0x1FF001] << 16)
                           | ((ULONG)rom_base[0x1FF002] <<  8)
                           |  (ULONG)rom_base[0x1FF003];
        nlog("[fullctx]   bajty rom[0x1000]=$%08lX rom[0x1FF000]=$%08lX\n",
             (unsigned long)expected_1000, (unsigned long)expected_1FF);
        fflush(g_log);

        volatile ULONG r_1000  = 0xDEADBEEFUL;
        volatile ULONG r_1FF   = 0xDEADBEEFUL;
        volatile ULONG ram_rb0 = 0;
        volatile ULONG ram_rb1 = 0;

        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        if (prev) {
            /* Czytamy z remapowanego ROM-u offsetu $1000 i $1FF000 */
            r_1000 = *(volatile ULONG*)0x00001000UL;
            r_1FF  = *(volatile ULONG*)0x001FF000UL;
            /* Zapis do gameRAM i odczyt – remap dwukierunkowo */
            *(volatile ULONG*)0x00FF0000UL = 0xCAFEBABEUL;
            *(volatile ULONG*)0x00FFFFFCUL = 0x12345678UL;
            ram_rb0 = *(volatile ULONG*)0x00FF0000UL;
            ram_rb1 = *(volatile ULONG*)0x00FFFFFCUL;
            LeaveMMUContext(FindTask(NULL));
        }

        nlog("[fullctx] Enter zwrócił %p\n", prev);
        nlog("[fullctx]   ROM @$1000    = $%08lX  (expect $%08lX) %s\n",
             (unsigned long)r_1000, (unsigned long)expected_1000,
             (r_1000 == expected_1000) ? "OK" : "FAIL");
        nlog("[fullctx]   ROM @$1FF000  = $%08lX  (expect $%08lX) %s\n",
             (unsigned long)r_1FF, (unsigned long)expected_1FF,
             (r_1FF == expected_1FF) ? "OK" : "FAIL");
        nlog("[fullctx]   RAM $FF0000   = $%08lX  (expect $CAFEBABE) %s\n",
             (unsigned long)ram_rb0, (ram_rb0 == 0xCAFEBABEUL) ? "OK" : "FAIL");
        nlog("[fullctx]   RAM $FFFFFC   = $%08lX  (expect $12345678) %s\n",
             (unsigned long)ram_rb1, (ram_rb1 == 0x12345678UL) ? "OK" : "FAIL");

        us_bus_err_remove();
        nlog("[fullctx] hook zdjęty\n");
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        nlog("[fullctx] kontekst zwolniony.\n");
        printf("Fullctx OK. Zobacz RAM:urbanstrike_native.log.\n");
        goto out;
    }

    if (do_probes) {
        /* Probe wszystkich adresów MD. Każdy odczyt wyzwala fault, hook
           ma zwracać odpowiednią wartość. Potem pełny log. */
        nlog("[probes] >>> hook aktywny, probe wszystkich adresów MD <<<\n");
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx) { rc = 13; goto out; }
        if (us_bus_err_install(ctx) != 0) {
            nlog("[probes] install FAIL\n");
            us_mmu_destroy_context();
            rc = 14; goto out;
        }
        nlog("[probes] hook OK, Enter + batch probe + Leave\n");
        fflush(g_log);

        /* Bufor na wyniki; log dopiero po Leave – w locie nic. */
        volatile UBYTE r_a10001_b = 0;
        volatile UBYTE r_a10003_b = 0;
        volatile UBYTE r_a10005_b = 0;
        volatile UWORD r_a11100_w = 0;
        volatile UBYTE r_a11100_b = 0;
        volatile UWORD r_a11200_w = 0;
        volatile UWORD r_c00000_w = 0;
        volatile UWORD r_c00004_w = 0;
        volatile UWORD r_c00008_w = 0;

        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        if (prev) {
            r_a10001_b = *(volatile UBYTE*)0x00A10001UL;
            r_a10003_b = *(volatile UBYTE*)0x00A10003UL;
            r_a10005_b = *(volatile UBYTE*)0x00A10005UL;
            r_a11100_w = *(volatile UWORD*)0x00A11100UL;
            r_a11100_b = *(volatile UBYTE*)0x00A11100UL;
            r_a11200_w = *(volatile UWORD*)0x00A11200UL;
            r_c00000_w = *(volatile UWORD*)0x00C00000UL;
            r_c00004_w = *(volatile UWORD*)0x00C00004UL;
            r_c00008_w = *(volatile UWORD*)0x00C00008UL;
            /* Dla kompletności: zapis też */
            *(volatile UWORD*)0x00C00004UL = 0x8000;  /* VDP reg 0 = 0x00 */
            *(volatile UWORD*)0x00A11100UL = 0x0100;  /* grab Z80 */
            LeaveMMUContext(FindTask(NULL));
        }

        nlog("[probes] Enter zwrócił %p\n", prev);
        nlog("[probes]   $A10001.b = $%02X  (expect $A0 = EU PAL cart)\n", r_a10001_b);
        nlog("[probes]   $A10003.b = $%02X  (expect $7F = pad1 brak)\n", r_a10003_b);
        nlog("[probes]   $A10005.b = $%02X  (expect $7F = pad2 brak)\n", r_a10005_b);
        nlog("[probes]   $A11100.w = $%04X (expect $0000 = Z80 granted)\n", r_a11100_w);
        nlog("[probes]   $A11100.b = $%02X  (expect $00)\n", r_a11100_b);
        nlog("[probes]   $A11200.w = $%04X (expect $0000)\n", r_a11200_w);
        nlog("[probes]   $C00000.w = $%04X (expect $0000 = VDP data stub)\n", r_c00000_w);
        nlog("[probes]   $C00004.w = $%04X (expect $3400 = VDP status: FIFO empty+VBlank)\n", r_c00004_w);
        nlog("[probes]   $C00008.w = $%04X (expect $0000 = HV counter stub)\n", r_c00008_w);

        us_bus_err_remove();
        nlog("[probes] hook zdjęty\n");
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        nlog("[probes] kontekst zwolniony.\n");
        printf("Probes OK. Zobacz RAM:urbanstrike_native.log.\n");
        goto out;
    }

    if (do_hookenter) {
        /* hook + Enter + Leave + remove, BEZ probe'a. Hook jest aktywny
           podczas gdy jesteśmy w kontekście, ale nic go nie wyzwala. */
        nlog("[hookenter] >>> hook + Enter + Leave + remove, bez probe'a <<<\n");
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx) { rc = 13; goto out; }
        if (us_bus_err_install(ctx) != 0) {
            nlog("[hookenter] install FAIL\n");
            us_mmu_destroy_context();
            rc = 14; goto out;
        }
        nlog("[hookenter] hook OK, EnterMMUContext...\n");
        fflush(g_log);
        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        /* NIC nie robić – żadnych odczytów $A... */
        LeaveMMUContext(FindTask(NULL));
        nlog("[hookenter] Enter zwrócił %p, Leave OK\n", prev);
        us_bus_err_remove();
        nlog("[hookenter] hook zdjęty\n");
        us_mmu_destroy_context();
        nlog("[hookenter] kontekst zwolniony.\n");
        printf("Hookenter OK. Zobacz RAM:urbanstrike_native.log.\n");
        goto out;
    }

    if (do_enteronly) {
        /* Enter + Leave BEZ probe'a i BEZ hook'a. Jeśli to wiesza – problem
           jest w samym EnterMMUContext/LeaveMMUContext dla kontekstu io_only. */
        nlog("[enteronly] >>> io_only ctx + Enter + Leave, bez hook'a <<<\n");
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx) { rc = 13; goto out; }
        nlog("[enteronly] io_only ctx = %p, EnterMMUContext...\n", ctx);
        fflush(g_log);
        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        /* NIC NIE ROBIĆ TUTAJ – żadnych odczytów $A... */
        LeaveMMUContext(FindTask(NULL));
        nlog("[enteronly] Enter zwrócił %p, Leave zakończone\n", prev);
        us_mmu_destroy_context();
        nlog("[enteronly] kontekst zwolniony.\n");
        printf("Enteronly OK. Zobacz RAM:urbanstrike_native.log.\n");
        goto out;
    }

    if (do_hooktest) {
        /* Minimalny test: tylko install + remove hook, bez entera i bez
           wyzwalania faultu. Jeśli to się wywala – problem w AddContextHook,
           MADTAG_CODE albo thunku asemblerowym. */
        nlog("[hooktest] >>> AddContextHook + RemContextHook, bez entera <<<\n");
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx) { rc = 13; goto out; }
        nlog("[hooktest] io_only ctx = %p, instaluję hook...\n", ctx);
        fflush(g_log);
        int install_rc = us_bus_err_install(ctx);
        nlog("[hooktest] install_rc = %d\n", install_rc);
        if (install_rc == 0) {
            nlog("[hooktest] zdejmuję hook\n");
            fflush(g_log);
            us_bus_err_remove();
            nlog("[hooktest] hook zdjęty bez faultu\n");
        }
        us_mmu_destroy_context();
        nlog("[hooktest] kontekst zwolniony.\n");
        printf("Hooktest OK. Zobacz RAM:urbanstrike_native.log.\n");
    } else if (!do_activate) {
        /* Bez aktywacji: testujemy pełny kontekst + GetProperties (sesja 2). */
        struct MMUContext *ctx = us_mmu_create_context(rom_base, gram_base);
        if (!ctx) {
            nlog("[boot] MMU setup FAIL – patrz stdout\n");
            rc = 13;
            goto out;
        }
        nlog("[boot] MMU pełny kontekst skonfigurowany.\n");
        us_mmu_dump_properties(ctx);
        us_mmu_destroy_context();
        nlog("[boot] kontekst zwolniony.\n");
        printf("Skeleton+MMU OK. Zobacz RAM:urbanstrike_native.log.\n");
    } else {
        /* Z aktywacją: BEZPIECZNY wariant io_only – tylko $A00000/$C00000 jako
           INVALID. $0-$1FFFFF zostaje identyczne z default context (ExecBase przy
           $4 działa), więc możemy używać OS normalnie przed i po. */
        nlog("[act] >>> AKTYWACJA (io_only context) <<<\n");
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx) { rc = 13; goto out; }

        if (us_bus_err_install(ctx) != 0) {
            nlog("[act] AddContextHook FAIL – rezygnuję\n");
            us_mmu_destroy_context();
            rc = 14;
            goto out;
        }
        nlog("[act] bus error hook zainstalowany\n");
        nlog("[act] enter + probe $A11100 (ulong) + leave – bez logów w środku\n");
        fflush(g_log);  /* na wszelki wypadek */

        volatile ULONG probe_result = 0xDEADBEEFUL;
        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        if (prev) {
            probe_result = *(volatile ULONG*)0x00A11100UL;
            LeaveMMUContext(FindTask(NULL));
        }

        nlog("[act] EnterMMUContext zwrócił %p\n", prev);
        nlog("[act] probe $A11100 odczyt → $%08lX (0xDEAD... = brak enter)\n",
             (unsigned long)probe_result);
        us_bus_err_remove();
        nlog("[act] bus error hook zdjęty\n");
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        nlog("[act] kontekst zwolniony.\n");
        printf("Aktywacja io_only OK. Zobacz RAM:urbanstrike_native.log.\n");
    }

out:
    if (snd_dump_buf) {
        BPTR fh = Open((STRPTR)"RAM:snd_dump.raw", MODE_NEWFILE);
        if (fh) { Write(fh, snd_dump_buf, snd_dump_len); Close(fh); }
        FreeMem(snd_dump_buf, snd_dump_max); snd_dump_buf = NULL;
    }
    snd_free();
    cleanup();
    return rc;
}
