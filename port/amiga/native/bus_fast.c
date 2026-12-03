/* Szybka ścieżka bus error (wektor 2) dla dostępów kodu gry do I/O Mega Drive.
 *
 * mmu.library kosztuje ~100 µs na fault (Warp 1260, 29.11.2026) – w rozgrywce
 * 167 faultów na klatkę = 17 ms. Nasz handler stoi w VBR[2] PRZED biblioteką:
 * dla faultu z user mode naszego taska w zakresie I/O MD dekoduje instrukcję
 * 68000 (MOVE/MOVEA ze wszystkimi EA, TST, CLR, BTST, CMPI, ORI/ANDI/EORI do
 * pamięci), wykonuje ją przez md_read/md_write (I/O) albo przez fizyczny
 * dostęp (ROM/RAM gry – supervisor nie widzi mapowania użytkownika),
 * aktualizuje rejestry, CCR i PC ramki, RTE. 68060 przerywa instrukcję bez
 * częściowych efektów (restart), więc emulujemy ją całą. Wszystko inne
 * (nieznana instrukcja, EA ≠ adres faultu, fault spoza gry) → stary handler
 * (mmu.library), stos nietknięty.
 *
 * Supervisor, przerwania jak przy wyjątku. Bez wywołań OS.
 */
#include <exec/types.h>
#include <string.h>
#include "../../../md/md.h"

extern volatile ULONG g_us_trap_armed;
extern volatile ULONG g_us_phys_p0, g_us_phys_rom, g_us_phys_gram;
extern void *g_us_z80ram;
extern int   g_us_no_dead;
extern int   g_us_z80_flag;

volatile ULONG g_fast_handled = 0, g_fast_fallback = 0, g_fast_mismatch = 0;
volatile ULONG g_fast_last_op = 0, g_fast_last_pc = 0;
#define FAST_RING 64
volatile ULONG g_fast_fb_pc[FAST_RING], g_fast_fb_op[FAST_RING];
volatile ULONG g_fast_fb_count = 0;

/* --- adresy --------------------------------------------------------- */

static inline int is_md_io(ULONG a)
{
    /* Tylko przestrzeń gry: górny bajt $00 albo $FF (adresy 24-bit, np. $FFC00004). Pamięć Fast Amigi
       (stos gry, np. $42A4xxxx) ma inne górne bajty – bez tego jej dolne 24 bity mogły wpaść w port
       Z80/YM/VDP (wynik $FF; BattleTech 9a8a0cb, 3.12.2026). */
    if ((a >> 24) != 0x00UL && (a >> 24) != 0xFFUL) return 0;
    a &= 0xFFFFFFUL;
    if (a >= 0xA00000UL && a <= 0xAFFFFFUL) {
        if (a <= 0xA01FFFUL && g_us_z80ram) return 0;     /* Z80 RAM = pamięć */
        return 1;
    }
    if (a >= 0xC00000UL && a <= 0xC1FFFFUL) return 1;
    if (!g_us_no_dead && a >= 0x200000UL && a <= 0x9FFFFFUL) return 1;
    return 0;
}

static inline UBYTE *phys(ULONG logical)
{
    if (logical < 0x1000UL)       return (UBYTE *)(g_us_phys_p0 + logical);
    if (logical < 0x200000UL)     return (UBYTE *)(g_us_phys_rom + logical);
    if (logical >= 0xFFFF0000UL)  return (UBYTE *)(g_us_phys_gram + (logical & 0xFFFF));
    if ((logical & 0xFFFF0000UL) == 0x00FF0000UL)
                                  return (UBYTE *)(g_us_phys_gram + (logical & 0xFFFF));
    if (logical >= 0xA00000UL && logical <= 0xA01FFFUL && g_us_z80ram)
                                  return (UBYTE *)g_us_z80ram + (logical - 0xA00000UL);
    return (UBYTE *)logical;
}

static ULONG mem_read(ULONG a, int size)
{
    if (is_md_io(a)) {
        if (size == 1) return md_read8(a);
        if (size == 2) return md_read16(a);
        return md_read32(a);
    }
    const UBYTE *p = phys(a);
    if (size == 1) return p[0];
    if (size == 2) return ((ULONG)p[0] << 8) | p[1];
    return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | p[3];
}

static void mem_write(ULONG a, int size, ULONG v)
{
    if (is_md_io(a)) {
        if (size == 1) md_write8(a, v & 0xFF);
        else if (size == 2) md_write16(a, v & 0xFFFF);
        else md_write32(a, v);
        /* Handshake Z80 jak w hooku bus_err.c: zwolnienie resetu/magistrali →
           „sterownik gotowy" $A0004F=$FF. */
        a &= 0xFFFFFFUL;
        if (g_us_z80ram && g_us_z80_flag &&
            ((a == 0xA11200UL && (v & 0x0100)) || (a == 0xA11100UL && !(v & 0x0100))))
            ((volatile UBYTE *)g_us_z80ram)[0x4F] = 0xFF;
        return;
    }
    UBYTE *p = phys(a);
    if (size == 1) { p[0] = (UBYTE)v; return; }
    if (size == 2) { p[0] = (UBYTE)(v >> 8); p[1] = (UBYTE)v; return; }
    p[0] = (UBYTE)(v >> 24); p[1] = (UBYTE)(v >> 16); p[2] = (UBYTE)(v >> 8); p[3] = (UBYTE)v;
}

/* --- dekoder EA ------------------------------------------------------ */

struct cpu {
    ULONG *regs;      /* d0-d7, a0-a6 */
    ULONG  usp;
    ULONG  pc;        /* początek instrukcji */
    ULONG  ext;       /* offset kolejnego słowa rozszerzenia (od pc) */
};

static inline ULONG *areg(struct cpu *c, int n) { return (n == 7) ? &c->usp : &c->regs[8 + n]; }
static inline UWORD fetch_w(struct cpu *c)
{
    const UBYTE *p = phys(c->pc + c->ext);
    c->ext += 2;
    return (UWORD)(((UWORD)p[0] << 8) | p[1]);
}

/* Oblicza adres operandu pamięciowego; dla Dn/An/#imm ustawia kind. */
enum { EA_MEM, EA_DREG, EA_AREG, EA_IMM, EA_BAD };
struct ea { int kind; ULONG addr; int reg; ULONG imm; };

static int ea_decode(struct cpu *c, int mode, int reg, int size, struct ea *e)
{
    e->kind = EA_MEM; e->reg = reg;
    switch (mode) {
    case 0: e->kind = EA_DREG; return 1;
    case 1: e->kind = EA_AREG; return 1;
    case 2: e->addr = *areg(c, reg); return 1;
    case 3: { ULONG *a = areg(c, reg); e->addr = *a;
              *a += (reg == 7 && size == 1) ? 2 : size; return 1; }
    case 4: { ULONG *a = areg(c, reg);
              *a -= (reg == 7 && size == 1) ? 2 : size; e->addr = *a; return 1; }
    case 5: { WORD d = (WORD)fetch_w(c); e->addr = *areg(c, reg) + (LONG)d; return 1; }
    case 6: { UWORD x = fetch_w(c);
              if (x & 0x0100) return 0;                      /* pełny format 020 – nie */
              ULONG idx = (x & 0x8000) ? *areg(c, (x >> 12) & 7) : c->regs[(x >> 12) & 7];
              if (!(x & 0x0800)) idx = (ULONG)(LONG)(WORD)idx;
              e->addr = *areg(c, reg) + idx + (LONG)(BYTE)(x & 0xFF); return 1; }
    case 7:
        switch (reg) {
        case 0: e->addr = (ULONG)(LONG)(WORD)fetch_w(c); return 1;
        case 1: { ULONG hi = fetch_w(c); e->addr = (hi << 16) | fetch_w(c); return 1; }
        case 2: { ULONG base = c->pc + c->ext; WORD d = (WORD)fetch_w(c); e->addr = base + (LONG)d; return 1; }
        case 3: { ULONG base = c->pc + c->ext; UWORD x = fetch_w(c);
                  if (x & 0x0100) return 0;
                  ULONG idx = (x & 0x8000) ? *areg(c, (x >> 12) & 7) : c->regs[(x >> 12) & 7];
                  if (!(x & 0x0800)) idx = (ULONG)(LONG)(WORD)idx;
                  e->addr = base + idx + (LONG)(BYTE)(x & 0xFF); return 1; }
        case 4: e->kind = EA_IMM;
                if (size == 4) { ULONG hi = fetch_w(c); e->imm = (hi << 16) | fetch_w(c); }
                else { UWORD w = fetch_w(c); e->imm = (size == 1) ? (w & 0xFF) : w; }
                return 1;
        }
        return 0;
    }
    return 0;
}

static ULONG ea_read(struct cpu *c, const struct ea *e, int size)
{
    switch (e->kind) {
    case EA_DREG: { ULONG v = c->regs[e->reg]; return size == 1 ? (v & 0xFF) : size == 2 ? (v & 0xFFFF) : v; }
    case EA_AREG: { ULONG v = *areg(c, e->reg); return size == 2 ? (v & 0xFFFF) : v; }
    case EA_IMM:  return e->imm;
    default:      return mem_read(e->addr, size);
    }
}

static void ea_write(struct cpu *c, const struct ea *e, int size, ULONG v)
{
    switch (e->kind) {
    case EA_DREG:
        if (size == 1)      c->regs[e->reg] = (c->regs[e->reg] & 0xFFFFFF00UL) | (v & 0xFF);
        else if (size == 2) c->regs[e->reg] = (c->regs[e->reg] & 0xFFFF0000UL) | (v & 0xFFFF);
        else                c->regs[e->reg] = v;
        return;
    case EA_AREG:
        *areg(c, e->reg) = (size == 2) ? (ULONG)(LONG)(WORD)v : v;   /* MOVEA: sign-extend .w */
        return;
    case EA_IMM: return;
    default: mem_write(e->addr, size, v); return;
    }
}

static inline int ea_hits(const struct ea *e, int size, ULONG fault)
{
    if (e->kind != EA_MEM) return 0;
    ULONG a = e->addr & 0xFFFFFFUL, f = fault & 0xFFFFFFUL;
    return f >= a && f < a + (ULONG)size;
}

/* CCR w ramce: X N Z V C = bity 4..0 */
static inline void set_nz(UWORD *frame, ULONG v, int size)
{
    ULONG msk = size == 1 ? 0x80 : size == 2 ? 0x8000 : 0x80000000UL;
    ULONG all = size == 1 ? 0xFF : size == 2 ? 0xFFFF : 0xFFFFFFFFUL;
    UWORD ccr = frame[0] & 0x10;                    /* X zostaje, N Z V C = 0 */
    if (v & msk) ccr |= 0x08;
    if ((v & all) == 0) ccr |= 0x04;
    frame[0] = (UWORD)((frame[0] & 0xFF00) | ccr);
}

static inline void set_cmp(UWORD *frame, ULONG dst, ULONG src, int size)
{
    ULONG all = size == 1 ? 0xFF : size == 2 ? 0xFFFF : 0xFFFFFFFFUL;
    ULONG msk = size == 1 ? 0x80 : size == 2 ? 0x8000 : 0x80000000UL;
    ULONG d = dst & all, s = src & all, r = (d - s) & all;
    UWORD ccr = frame[0] & 0x10;
    if (r & msk) ccr |= 0x08;
    if (r == 0) ccr |= 0x04;
    if (((d ^ s) & (d ^ r)) & msk) ccr |= 0x02;    /* V */
    if (s > d) ccr |= 0x01;                          /* C (borrow) */
    frame[0] = (UWORD)((frame[0] & 0xFF00) | ccr);
}

/* --- główny handler --------------------------------------------------- */

/* regs: d0-d7,a0-a6; frame: SR, PC(hi,lo), fmt/vec, EA(hi,lo), FSLW(hi,lo);
   usp: USP gry. Zwraca nowy USP i ustawia *handled. */
ULONG us_fast_bus_c(ULONG *regs, UWORD *frame, ULONG usp, int *handled)
{
    *handled = 0;
    ULONG pc    = ((ULONG)frame[1] << 16) | frame[2];
    ULONG fault = ((ULONG)frame[4] << 16) | frame[5];
    if (!is_md_io(fault)) return usp;              /* nie nasz obszar → biblioteka */

    /* Praca na kopii rejestrów: przy fallbacku asm przywraca oryginał ze stosu,
       więc (An)+ / -(An) wykonane przez dekoder nie mogą go dotknąć. */
    ULONG r[15];
    memcpy(r, regs, sizeof(r));
    struct cpu c = { r, usp, pc, 0 };
    UWORD op = fetch_w(&c);
    g_fast_last_op = op; g_fast_last_pc = pc;
    struct ea src, dst;
    int size;

    switch (op >> 12) {
    case 0x1: case 0x2: case 0x3: {                   /* MOVE / MOVEA */
        size = (op >> 12) == 1 ? 1 : (op >> 12) == 3 ? 2 : 4;
        int smode = (op >> 3) & 7, sreg = op & 7;
        int dreg = (op >> 9) & 7, dmode = (op >> 6) & 7;
        if (!ea_decode(&c, smode, sreg, size, &src)) goto fallback;
        if (!ea_decode(&c, dmode, dreg, size, &dst)) goto fallback;
        if (!ea_hits(&src, size, fault) && !ea_hits(&dst, size, fault)) goto mismatch;
        ULONG v = ea_read(&c, &src, size);
        ea_write(&c, &dst, size, v);
        if (dst.kind != EA_AREG) set_nz(frame, v, size);
        break;
    }
    case 0x4: {
        if ((op & 0xFF00) == 0x4A00 && (op & 0xC0) != 0xC0) {       /* TST */
            size = 1 << ((op >> 6) & 3);
            if (!ea_decode(&c, (op >> 3) & 7, op & 7, size, &src)) goto fallback;
            if (!ea_hits(&src, size, fault)) goto mismatch;
            set_nz(frame, ea_read(&c, &src, size), size);
            break;
        }
        if ((op & 0xFF00) == 0x4200 && (op & 0xC0) != 0xC0) {       /* CLR */
            size = 1 << ((op >> 6) & 3);
            if (!ea_decode(&c, (op >> 3) & 7, op & 7, size, &dst)) goto fallback;
            if (!ea_hits(&dst, size, fault)) goto mismatch;
            ea_write(&c, &dst, size, 0);
            set_nz(frame, 0, size);
            break;
        }
        goto fallback;
    }
    case 0x0: {
        if ((op & 0xFFC0) == 0x0800 || ((op & 0xF1C0) == 0x0100 && ((op >> 3) & 7) != 0)) {
            /* BTST #imm,<ea> / BTST Dn,<ea> na pamięci: bajt, bit n&7 */
            int bit;
            if ((op & 0xFFC0) == 0x0800) bit = fetch_w(&c) & 7;
            else bit = c.regs[(op >> 9) & 7] & 7;
            if (!ea_decode(&c, (op >> 3) & 7, op & 7, 1, &src)) goto fallback;
            if (!ea_hits(&src, 1, fault)) goto mismatch;
            ULONG b = ea_read(&c, &src, 1);
            frame[0] = (UWORD)((frame[0] & 0xFFFB) | ((b & (1UL << bit)) ? 0 : 0x04));
            break;
        }
        if ((op & 0xFF00) == 0x0C00 && (op & 0xC0) != 0xC0) {       /* CMPI */
            size = 1 << ((op >> 6) & 3);
            struct ea im; ea_decode(&c, 7, 4, size, &im);
            if (!ea_decode(&c, (op >> 3) & 7, op & 7, size, &dst)) goto fallback;
            if (!ea_hits(&dst, size, fault)) goto mismatch;
            set_cmp(frame, ea_read(&c, &dst, size), im.imm, size);
            break;
        }
        if (((op & 0xFF00) == 0x0000 || (op & 0xFF00) == 0x0200 || (op & 0xFF00) == 0x0A00)
            && (op & 0xC0) != 0xC0 && ((op >> 3) & 7) >= 2) {        /* ORI/ANDI/EORI #,<mem> */
            size = 1 << ((op >> 6) & 3);
            struct ea im; ea_decode(&c, 7, 4, size, &im);
            if (!ea_decode(&c, (op >> 3) & 7, op & 7, size, &dst)) goto fallback;
            if (!ea_hits(&dst, size, fault)) goto mismatch;
            ULONG d = ea_read(&c, &dst, size), r;
            if ((op & 0xFF00) == 0x0000) r = d | im.imm;
            else if ((op & 0xFF00) == 0x0200) r = d & im.imm;
            else r = d ^ im.imm;
            ea_write(&c, &dst, size, r);
            set_nz(frame, r, size);
            break;
        }
        goto fallback;
    }
    default:
        goto fallback;
    }

    /* OK: rejestry z kopii, PC za instrukcję, zaliczone */
    memcpy(regs, r, sizeof(r));
    pc += c.ext;
    frame[1] = (UWORD)(pc >> 16);
    frame[2] = (UWORD)(pc & 0xFFFF);
    g_fast_handled++;
    *handled = 1;
    return c.usp;

mismatch:
    g_fast_mismatch++;
fallback:
    g_fast_fallback++;
    if (g_fast_fb_count < FAST_RING) {
        g_fast_fb_pc[g_fast_fb_count] = pc;
        g_fast_fb_op[g_fast_fb_count] = op;
        g_fast_fb_count++;
    }
    return 0xFFFFFFFFUL;   /* znacznik: asm przywraca rejestry z kopii sprzed dekodowania */
}
