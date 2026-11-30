/* Emulacja instrukcji uprzywilejowanych kodu MD (68000 w trybie supervisor)
 * wykonywanego na 68060 w trybie user. Wołane z us_trap_entry (bus_err_asm.s)
 * w supervisor mode, z numeru trapu 8 (privilege violation).
 *
 * Bez wywołań systemu. regs[0..7]=d0-d7, regs[8..14]=a0-a6.
 * frame[0]=SR, frame[1..2]=PC (hi,lo), frame[3]=format/wektor (format 0).
 *
 * Model: gra na MD działa cały czas w supervisor na SSP. U nas działa w user
 * na USP. "move An,usp" dotyczy więc nieużywanego rejestru – trzymamy go
 * wirtualnie, nie dotykamy prawdziwego USP (to stos gry!). Górny bajt SR
 * (S, IPL) też jest wirtualny; CCR idzie do prawdziwej ramki.
 */
#include <exec/types.h>

APTR            g_us_old_trapcode = NULL;
ULONG           g_us_c_sp = 0;

volatile ULONG  g_md_usp   = 0;
volatile UWORD  g_md_sr_hi = 0x27;        /* po resecie: S=1, IPL=7 */
volatile ULONG  g_priv_count[8];          /* statystyki wg typu */
volatile ULONG  g_priv_last_pc = 0;
volatile ULONG  g_priv_last_op = 0;
volatile ULONG  g_us_priv_exit_pc = 0;    /* user-mode funkcja wyjścia (longjmp) */
volatile ULONG  g_vb_pending = 0;         /* VBlank czeka na opadnięcie IPL < 6 */
volatile ULONG  g_vb_handler_addr = 0;    /* $7D30 – procedura VBlank gry */
volatile ULONG  g_vb_delivered_trap = 0;  /* ile VBlanków dostarczonych z trapu */
volatile ULONG  g_us_priv_exit_reason = 0;/* 3=stop, 4=rte, 5=nieznana */

/* Fizyczne bazy naszych mapowań – supervisor NIE widzi naszego kontekstu
   dla strony 0 (odczyt *(UWORD*)$234 dał $0000 z Chip RAM zamiast $4E66
   z cienia), więc opcode czytamy przez własne tłumaczenie adresu. */
volatile ULONG  g_us_phys_p0   = 0;   /* strona-cień $0-$FFF */
volatile ULONG  g_us_phys_rom  = 0;   /* rom_base: $0-$1FFFFF */
volatile ULONG  g_us_phys_gram = 0;   /* gram_base: $FF0000-$FFFFFF i $FFFF0000+ */

static const UWORD *phys_code(ULONG logical)
{
    if (logical < 0x1000UL)       return (const UWORD *)(g_us_phys_p0 + logical);
    if (logical < 0x200000UL)     return (const UWORD *)(g_us_phys_rom + logical);
    if (logical >= 0xFFFF0000UL)  return (const UWORD *)(g_us_phys_gram + (logical & 0xFFFF));
    if ((logical & 0xFFFF0000UL) == 0x00FF0000UL)
                                  return (const UWORD *)(g_us_phys_gram + (logical & 0xFFFF));
    return (const UWORD *)logical;  /* reszta: identyczność (Fast RAM Amigi) */
}

enum { PC_USP, PC_MOVE_IMM_SR, PC_LOGIC_SR, PC_MOVE_DN_SR, PC_MOVE_SR_DN,
       PC_STOP, PC_RTE, PC_UNKNOWN };

static void set_sr(UWORD *frame, UWORD v)
{
    g_md_sr_hi = v >> 8;
    frame[0] = (UWORD)((frame[0] & 0xFF00) | (v & 0x00FF));
}

static UWORD get_sr(const UWORD *frame)
{
    return (UWORD)(((UWORD)g_md_sr_hi << 8) | (frame[0] & 0x00FF));
}

/* Jak CPU: gdy maska opada poniżej 6, a przerwanie czeka – wejście w handler.
   Ramka 68000 (SR.w, PC.l) na stosie gry (USP), IPL=6 w handlerze. */
static ULONG deliver_pending_vblank(UWORD *frame, ULONG usp, ULONG next_pc)
{
    if (!g_vb_pending || !g_vb_handler_addr) return usp;
    if ((g_md_sr_hi & 7) >= 6) return usp;
    g_vb_pending = 0;
    UWORD sr = get_sr(frame);
    usp -= 6;
    UWORD *fr = (UWORD *)phys_code(usp);
    fr[0] = sr;
    fr[1] = (UWORD)(next_pc >> 16);
    fr[2] = (UWORD)(next_pc & 0xFFFF);
    g_md_sr_hi = (UWORD)((g_md_sr_hi & ~7) | 6);
    frame[1] = (UWORD)(g_vb_handler_addr >> 16);
    frame[2] = (UWORD)(g_vb_handler_addr & 0xFFFF);
    g_vb_delivered_trap++;
    return usp;
}

/* Adres EA (tryby pamięciowe) dla operandu słowa; 0 = nieobsługiwany.
   Aktualizuje An dla (An)+ / -(An); reg 7 = USP gry. */
static int ea_addr(ULONG *regs, ULONG *usp, UWORD op, const UWORD *code,
                   ULONG *addr, ULONG *extlen)
{
    int mode = (op >> 3) & 7, reg = op & 7;
    ULONG *an = (reg == 7) ? usp : &regs[8 + reg];
    *extlen = 0;
    switch (mode) {
    case 2: *addr = *an; return 1;                               /* (An)   */
    case 3: *addr = *an; *an += 2; return 1;                     /* (An)+  */
    case 4: *an -= 2; *addr = *an; return 1;                     /* -(An)  */
    case 5: *addr = *an + (ULONG)(LONG)(WORD)code[1]; *extlen = 2; return 1; /* d16(An) */
    case 7:
        if (reg == 0) { *addr = (ULONG)(LONG)(WORD)code[1]; *extlen = 2; return 1; }   /* abs.w */
        if (reg == 1) { *addr = ((ULONG)code[1] << 16) | code[2]; *extlen = 4; return 1; } /* abs.l */
        return 0;
    default: return 0;
    }
}

volatile ULONG  g_us_trap_armed = 0;      /* 1 = kod gry działa, łap wszystkie trapy */
#define PRIV_RING 1024
volatile ULONG  g_priv_ring_pc[PRIV_RING];   /* ślad: PC emulowanej instrukcji */
volatile ULONG  g_priv_ring_op[PRIV_RING];   /* (wektor<<16) | opcode */
volatile ULONG  g_priv_ring_usp[PRIV_RING];  /* USP gry przy wejściu */
volatile ULONG  g_priv_ring_count = 0;
volatile ULONG  g_priv_last_vec = 0;      /* numer wektora ostatniego wyjątku */
volatile UWORD  g_priv_last_frame[8];     /* kopia ramki (SR, PC, fmt, ...) */

/* usp = USP gry przy wejściu; zwraca (być może zmieniony) USP.
   vec = numer wektora z Exec (8 = privilege violation). */
ULONG us_trap_c(ULONG *regs, UWORD *frame, ULONG usp, ULONG vec)
{
    ULONG pc  = ((ULONG)frame[1] << 16) | frame[2];
    const UWORD *code = phys_code(pc);
    UWORD op  = code[0];
    UWORD ext = code[1];
    ULONG len = 2;
    int   exit_reason = 0;
    ULONG addr, extlen;

    g_priv_last_pc  = pc;
    g_priv_last_op  = op;
    g_priv_last_vec = vec;
    if (g_priv_ring_count < PRIV_RING) {
        g_priv_ring_pc[g_priv_ring_count] = pc;
        g_priv_ring_op[g_priv_ring_count] = (vec << 16) | op;
        g_priv_ring_usp[g_priv_ring_count] = usp;
        g_priv_ring_count++;
    }
    for (int i = 0; i < 8; i++) g_priv_last_frame[i] = frame[i];

    if (vec != 8) {                                /* inny wyjątek: tylko wyjście z diagnostyką */
        g_priv_count[PC_UNKNOWN]++;
        if (g_us_priv_exit_pc) {
            g_us_priv_exit_reason = 6;
            frame[1] = (UWORD)(g_us_priv_exit_pc >> 16);
            frame[2] = (UWORD)(g_us_priv_exit_pc & 0xFFFF);
        }
        return usp;
    }

    if (op == 0x4E70) {                            /* reset – nic */
        g_priv_count[PC_LOGIC_SR]++;
    } else if ((op & 0xFFC0) == 0x40C0 && (op & 0x38) != 0) {   /* move sr,<ea> pamięć */
        if (ea_addr(regs, &usp, op, code, &addr, &extlen)) {
            *(UWORD *)phys_code(addr) = get_sr(frame);
            len = 2 + extlen;
            g_priv_count[PC_MOVE_SR_DN]++;
        } else { g_priv_count[PC_UNKNOWN]++; exit_reason = 5; }
    } else if ((op & 0xFFC0) == 0x46C0 && (op & 0x38) != 0 && op != 0x46FC) { /* move <ea>,sr pamięć */
        if (ea_addr(regs, &usp, op, code, &addr, &extlen)) {
            set_sr(frame, *(const UWORD *)phys_code(addr));
            len = 2 + extlen;
            g_priv_count[PC_MOVE_DN_SR]++;
        } else { g_priv_count[PC_UNKNOWN]++; exit_reason = 5; }
    } else if ((op & 0xFFF0) == 0x4E60) {          /* move An,usp / move usp,An */
        int an = op & 7;
        if (op & 8) regs[8 + an] = g_md_usp;
        else        g_md_usp = regs[8 + an];
        g_priv_count[PC_USP]++;
    } else if (op == 0x46FC) {                     /* move #imm,sr */
        set_sr(frame, ext); len = 4;
        g_priv_count[PC_MOVE_IMM_SR]++;
    } else if (op == 0x027C || op == 0x007C || op == 0x0A7C) { /* andi/ori/eori #imm,sr */
        UWORD cur = get_sr(frame);
        UWORD nv  = (op == 0x027C) ? (UWORD)(cur & ext)
                  : (op == 0x007C) ? (UWORD)(cur | ext)
                                   : (UWORD)(cur ^ ext);
        set_sr(frame, nv); len = 4;
        g_priv_count[PC_LOGIC_SR]++;
    } else if ((op & 0xFFF8) == 0x46C0) {          /* move Dn,sr */
        set_sr(frame, (UWORD)regs[op & 7]);
        g_priv_count[PC_MOVE_DN_SR]++;
    } else if ((op & 0xFFF8) == 0x40C0) {          /* move sr,Dn */
        regs[op & 7] = (regs[op & 7] & 0xFFFF0000UL) | get_sr(frame);
        g_priv_count[PC_MOVE_SR_DN]++;
    } else if (op == 0x4E72) {                     /* stop #imm – czekanie na przerwanie */
        set_sr(frame, ext); len = 4;
        g_priv_count[PC_STOP]++;
        exit_reason = 3;
    } else if (op == 0x4E73) {                     /* rte – ramka 68000: SR.w, PC.l na stosie gry */
        const UWORD *fr = phys_code(usp);
        UWORD sr = fr[0];
        ULONG npc = ((ULONG)fr[1] << 16) | fr[2];
        usp += 6;
        set_sr(frame, sr);
        g_priv_count[PC_RTE]++;
        frame[1] = (UWORD)(npc >> 16);
        frame[2] = (UWORD)(npc & 0xFFFF);
        usp = deliver_pending_vblank(frame, usp, npc);   /* rte odsłonił IPL */
        return usp;
    } else {
        g_priv_count[PC_UNKNOWN]++;
        exit_reason = 5;
    }

    if (exit_reason && g_us_priv_exit_pc) {
        g_us_priv_exit_reason = exit_reason;
        frame[1] = (UWORD)(g_us_priv_exit_pc >> 16);
        frame[2] = (UWORD)(g_us_priv_exit_pc & 0xFFFF);
    } else {
        pc += len;
        frame[1] = (UWORD)(pc >> 16);
        frame[2] = (UWORD)(pc & 0xFFFF);
        /* Instrukcja zmieniła SR – jeśli odsłoniła VBlank, dostarcz od razu
           (na MD przerwanie czeka zalatchowane, u nas inaczej gubiliśmy
           ~40% klatek w rozgrywce, gdzie gra często trzyma IPL=7). */
        usp = deliver_pending_vblank(frame, usp, pc);
    }
    return usp;
}
