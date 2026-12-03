/* md/md.c – implementacja warstwy MD (faza 2.1b: minimum funkcjonalne).
 *
 * Co jest:
 * - Odczyt/zapis całej przestrzeni 68k Mega Drive przez md_read/write*.
 * - VDP: pełna maszyna stanu portu sterowania ($C00004/$C00006), zapisy do
 *   VRAM/CRAM/VSRAM działają, odczyty działają (choć gra rzadko odczytuje VRAM).
 * - Status VDP ($C00004 read) z flagą VBlank.
 * - Pady 3-przyciskowe (TH toggle protokol).
 * - Z80 stub: busreq zawsze „granted" (bit 0 = 0), zapisy do $A00000-$A01FFF
 *   przyjmowane, zapisy do $A11100/$A11200 ignorowane, odczyty zwracają 0xFF.
 * - RAM gry $FF0000-$FFFFFF.
 *
 * Czego nie ma (później):
 * - Renderer obrazu (osobny md_render_frame → bufor pikseli) – 2.1c.
 * - FIFO VDP (gra używa DMA które jest sekwencją transferów, teraz ignorowane).
 * - DMA VRAM fill, DMA copy, DMA z 68k RAM – jeszcze bez tego (wiele gier działa,
 *   bo odkładamy grafikę do czasu rendera).
 * - 6-przyciskowy pad (3-pin wystarczy do nawigacji i strzału; C też jest w 3‑pin).
 */
#include "md.h"
#ifndef MD_NATIVE
#include "m68k.h"
#endif
#include <string.h>
#include <stdio.h>
/* Rejestry sterowania portów $A10009 / $A1000B / $A1000D (kierunek linii, ostatnio zapisana wartość; po włączeniu 0),
   $A10008 / $A1000A / $A1000C = 0. Wspólna poprawka portów MD (BattleTech d5c9c5d, 3.12.2026): kod startowy Segi
   `tst.l $A10008 ; bne ; tst.w $A1000C ; bne` – przy zerach pełna inicjalizacja (zimny start). Wcześniej $A10009/B
   zwracały stan TH pada ($40). */
uint8_t md_io_ctrl[3] = { 0, 0, 0 };

md_state_t md;
static uint8_t md_ram_storage[0x10000];

void    (*md_ym_write_hook)(int port, uint8_t v) = NULL;
uint8_t (*md_ym_read_hook)(int port) = NULL;
void    (*md_psg_write_hook)(uint8_t v) = NULL;
void    (*md_z80_ctrl_hook)(int busreq, int reset) = NULL;
int      md_sndlog = 0;
uint64_t md_sndlog_frame = 0;

#ifndef MD_NATIVE
/* Hak Musashi przed każdą instrukcją: log wywołań API dźwięku gry
   ($1135A: d0.w = funkcja, d1-d4 argumenty, a0 wskaźnik). */
uint32_t md_break_pc = 0;      /* wstrzykiwanie (port/pc/main.c): zatrzymaj przed tym PC */
int      md_break_hit = 0;
void us_insn_hook(unsigned int pc)
{
    if (pc == md_break_pc && md_break_pc) { md_break_hit = 1; m68k_end_timeslice(); return; }
    if (!md_sndlog || pc != 0x1135A) return;
    printf("[sndapi] f=%llu fn=%u d1=%08X d2=%08X d3=%08X d4=%08X a0=%08X\n",
           (unsigned long long)md_sndlog_frame,
           (unsigned)(m68k_get_reg(NULL, M68K_REG_D0) & 0xFFFF),
           (unsigned)m68k_get_reg(NULL, M68K_REG_D1), (unsigned)m68k_get_reg(NULL, M68K_REG_D2),
           (unsigned)m68k_get_reg(NULL, M68K_REG_D3), (unsigned)m68k_get_reg(NULL, M68K_REG_D4),
           (unsigned)m68k_get_reg(NULL, M68K_REG_A0));
}
#endif

void md_init(const uint8_t *rom, size_t rom_size)
{
    memset(&md, 0, sizeof(md));
    md.ram = md_ram_storage;
    md.z80_mem = md.z80_ram;
    md.rom = rom;
    md.rom_size = rom_size;
    /* TH obu padów zaczyna „1" (podciąg w szynie). */
    md.pad1.th = 1;
    md.pad2.th = 1;
    md_io_ctrl[0] = md_io_ctrl[1] = md_io_ctrl[2] = 0;
    md.z80_reset = 1;                        /* MD startuje z Z80 w resecie */
    /* Udawana odpowiedź Z80: flaga „driver ready" w Z80 RAM.
       Gra po załadowaniu sterownika czeka na $A0004F == $FF (wait_z80_ready
       w FUN_1217E, sprawdzenie w $11482). W wariancie tanim nie emulujemy Z80 –
       zwracamy znak gotowości, żeby kod init poszedł dalej. */
    md.z80_ram[0x4F] = 0xFF;
}

/* --------------------------------------------------------------- VDP --- */

/* Przełóż 17-bitowy adres + 4-bitowy code na dostęp do konkretnej pamięci. */
static uint8_t vdp_read_data_byte(void)
{
    uint32_t off = md.vdp.addr;
    switch (md.vdp.code) {
    case 0x0: /* VRAM read */
        return md.vdp.vram[off & 0xFFFF];
    case 0x4: /* VSRAM read */
        if ((off & 0x7F) < 0x50) return md.vdp.vsram[off & 0x7F];
        return 0;
    case 0x8: /* CRAM read */
        return md.vdp.cram[off & 0x7F];
    default:
        return 0;
    }
}

/* Wersja każdego kafelka VRAM (32 B): rośnie przy każdym zapisie – renderer
   z pamięcią podręczną planu B przerysowuje komórkę, gdy wersja jej kafelka
   się zmieniła (30.11.2026). */
uint16_t md_tile_ver[2048];
#define TILE_TOUCH(a) (md_tile_ver[((a) >> 5) & 0x7FF]++)

static void vdp_write_data_byte(uint8_t v)
{
    uint32_t off = md.vdp.addr;
    md.vdp.gen++;
    switch (md.vdp.code) {
    case 0x1: /* VRAM write */
        md.vdp.vram[off & 0xFFFF] = v;
        TILE_TOUCH(off & 0xFFFF);
        break;
    case 0x3: /* CRAM write – bajty po parze tworzą kolor */
        md.vdp.cram[off & 0x7F] = v;
        break;
    case 0x5: /* VSRAM write */
        if ((off & 0x7F) < 0x50) md.vdp.vsram[off & 0x7F] = v;
        break;
    default:
        break;
    }
}

static uint16_t vdp_read_data(void)
{
    uint16_t hi = vdp_read_data_byte();
    md.vdp.addr++;
    uint16_t lo = vdp_read_data_byte();
    md.vdp.addr += md.vdp.regs[15] - 1;  /* auto-increment (reg 15), zakładamy ≥ 1 */
    return (hi << 8) | lo;
}

uint32_t md_dma_fills = 0;   /* diagnostyka: wypełnienia VRAM przez DMA (tryb 2) */
static uint8_t s_fill_pending = 0;
int md_dma_fill_off = 0;     /* diagnostyka PC (US_NOFILL): porównanie obrazu bez wypełnień */
static void vdp_dma_fill(uint8_t value);
static void vdp_write_data(uint16_t v)
{
    vdp_write_data_byte((v >> 8) & 0xFF);
    md.vdp.addr++;
    vdp_write_data_byte(v & 0xFF);
    md.vdp.addr += md.vdp.regs[15] - 1;
    /* Wypełnienie VRAM (DMA tryb 2, z Contry 1.12.2026 – wcześniej nigdy nie wykonywane):
       po ustawieniu adresu z bitem DMA pierwszy zapis do portu danych idzie normalnie,
       potem VDP wpisuje starszy bajt danych pod kolejne adresy (krok R15). */
    if (s_fill_pending) {
        s_fill_pending = 0;
        if ((md.vdp.code & 0x0F) == 0x1 && !md_dma_fill_off) { md_dma_fills++; vdp_dma_fill((uint8_t)(v >> 8)); }
    }
}

/* Wykonaj transfer DMA 68k → VRAM/CRAM/VSRAM na podstawie rejestrów 18–23
 * i aktualnego code/addr. Działa tylko gdy reg 23 bit 7 = 0 (68k memory copy).
 */
static void vdp_dma_from_68k(void)
{
    uint32_t src_word = ((uint32_t)md.vdp.regs[21]) |
                       ((uint32_t)md.vdp.regs[22] << 8) |
                       ((uint32_t)(md.vdp.regs[23] & 0x7F) << 16);
    uint32_t src = src_word << 1;   /* 68k byte address */
    uint32_t len = (((uint32_t)md.vdp.regs[20]) << 8) | md.vdp.regs[19];
    if (len == 0) len = 0x10000;
    md.vdp.gen++;

    for (uint32_t i = 0; i < len; i++) {
        /* Czytamy z przestrzeni 68k przez md_read16 (obsługuje ROM i RAM MD).
           Zapisujemy do VRAM/CRAM/VSRAM zgodnie z code. */
        uint16_t v = (uint16_t)md_read16(src + i * 2);
        uint8_t hi = (v >> 8) & 0xFF;
        uint8_t lo = v & 0xFF;
        /* Kod code & 0x7 = właściwy typ (CD0..CD2); bit 5 = flaga DMA */
        switch (md.vdp.code & 0x7) {
        case 0x1: /* VRAM */
            md.vdp.vram[md.vdp.addr & 0xFFFF] = hi;
            md.vdp.vram[(md.vdp.addr + 1) & 0xFFFF] = lo;
            TILE_TOUCH(md.vdp.addr & 0xFFFF);
            TILE_TOUCH((md.vdp.addr + 1) & 0xFFFF);
            break;
        case 0x3: /* CRAM */
            md.vdp.cram[md.vdp.addr & 0x7F] = hi;
            md.vdp.cram[(md.vdp.addr + 1) & 0x7F] = lo;
            break;
        case 0x5: /* VSRAM */
            if ((md.vdp.addr & 0x7F) < 0x50) md.vdp.vsram[md.vdp.addr & 0x7F] = hi;
            if (((md.vdp.addr + 1) & 0x7F) < 0x50) md.vdp.vsram[(md.vdp.addr + 1) & 0x7F] = lo;
            break;
        }
        md.vdp.addr += md.vdp.regs[15];
    }
    /* Po DMA gra oczekuje że flaga DMA busy się wyzeruje – nasz model nie modeluje statusu busy */
}

/* Wykonaj VRAM fill (reg 23 bits 7:6 = 10): po pierwszym zapisie do portu danych. */
static void vdp_dma_fill(uint8_t value)
{
    uint32_t len = (((uint32_t)md.vdp.regs[20]) << 8) | md.vdp.regs[19];
    if (len == 0) len = 0x10000;
    md.vdp.gen++;
    /* jak Genesis Plus GX: bajt pod kolejne adresy z krokiem R15, od adresu po pierwszym zapisie */
    for (uint32_t i = 0; i < len; i++) {
        md.vdp.vram[(md.vdp.addr ^ 1) & 0xFFFF] = value;
        TILE_TOUCH(md.vdp.addr & 0xFFFF);
        md.vdp.addr += md.vdp.regs[15];
    }
}

static void vdp_dma_copy(void)
{
    uint32_t src = ((uint32_t)md.vdp.regs[22] << 8) | md.vdp.regs[21];
    uint32_t len = (((uint32_t)md.vdp.regs[20]) << 8) | md.vdp.regs[19];
    if (len == 0) len = 0x10000;
    md.vdp.gen++;
    for (uint32_t i = 0; i < len; i++) {
        md.vdp.vram[(md.vdp.addr + i) & 0xFFFF] = md.vdp.vram[(src + i) & 0xFFFF];
        TILE_TOUCH((md.vdp.addr + i) & 0xFFFF);
    }
    md.vdp.addr += len;
}

static void vdp_control_write(uint16_t w)
{
    if (md.vdp.pending_second) {
        /* Drugie słowo – składamy komendę 32-bit */
        uint32_t cmd = (((uint32_t)md.vdp.first_word) << 16) | w;
        md.vdp.addr  = ((cmd >> 16) & 0x3FFF) | ((cmd & 0x3) << 14);
        md.vdp.code  = ((cmd >> 30) & 0x3) | ((cmd >> 2) & 0x3C);
        md.vdp.pending_second = 0;

        /* Jeżeli wywołane DMA (bit 5 code = 1) i DMA enable (reg 1 bit 4): */
        if ((md.vdp.code & 0x20) && (md.vdp.regs[1] & 0x10)) {
            uint8_t dma_mode = (md.vdp.regs[23] >> 6) & 0x3;
            if (dma_mode == 0 || dma_mode == 1) {
                /* 68k → VRAM/CRAM/VSRAM */
                vdp_dma_from_68k();
            } else if (dma_mode == 2) {
                /* VRAM fill – czeka na pierwszy zapis do portu danych (vdp_write_data) */
                s_fill_pending = 1;
            } else {
                /* VRAM copy */
                vdp_dma_copy();
            }
        }
        return;
    }
    if ((w & 0xC000) == 0x8000) {
        uint8_t reg = (w >> 8) & 0x1F;
        if (reg < 24 && md.vdp.regs[reg] != (w & 0xFF)) { md.vdp.regs[reg] = w & 0xFF; md.vdp.gen++; }
        return;
    }
    md.vdp.first_word = w;
    md.vdp.pending_second = 1;
}

static uint16_t vdp_status_read(void)
{
    /* Zwrot: bit 7 = VBlank, bit 3 = PAL (gra nie sprawdza, ale ustawmy) */
    return md.vdp.status | 0x0008;
}

static uint32_t vdp_hv_counter_read(void)
{
    /* Gra nie czyta tego rejestru (sprawdzone w 0.6), ale dla kompletności */
    return 0;
}

/* -------------------------------------------------- PAD 3-przyciskowy --- */

/* Protokół pada MD 3-przyciskowego:
 * Bajt pod $A10003 (pad1) kodowany bitami: 7:nc 6:TH 5:C/Start 4:B/A 3:R/0 2:L/0 1:D/0 0:U/0
 * Wartość bitów 5..0 zależy od stanu TH:
 *  - TH = 1 -> C(5) B(4) R(3) L(2) D(1) U(0)
 *  - TH = 0 -> Start(5) A(4) 0 0 D(1) U(0)
 * Bity „wciśnięty" to 0 (aktywne niskie).
 */
static uint8_t pad_read(const md_pad_t *p)
{
    uint8_t up = p->up, dn = p->down, lf = p->left, rt = p->right;
    uint8_t a = p->a, b = p->b, c = p->c, st = p->start;
    uint8_t out = 0x40 * (p->th ? 1 : 0);  /* bit 6 = TH */
    if (p->th) {
        /* Bity: 5=C, 4=B, 3=R, 2=L, 1=D, 0=U; aktywne niskie */
        out |= (!c  << 5) | (!b  << 4) | (!rt << 3) | (!lf << 2) | (!dn << 1) | (!up);
    } else {
        out |= (!st << 5) | (!a  << 4) | /* 0 << 3 */ 0 | /* 0 << 2 */ 0 | (!dn << 1) | (!up);
    }
    return out | 0x80;  /* bit 7 zawsze 1 */
}

static void pad_write(md_pad_t *p, uint8_t v)
{
    /* Zapis do $A10003 steruje TH (bit 6) */
    p->th = (v & 0x40) ? 1 : 0;
}

void md_pad1_set(uint8_t up, uint8_t down, uint8_t left, uint8_t right,
                 uint8_t a, uint8_t b, uint8_t c, uint8_t start)
{
    md.pad1.up = !!up;
    md.pad1.down = !!down;
    md.pad1.left = !!left;
    md.pad1.right = !!right;
    md.pad1.a = !!a;
    md.pad1.b = !!b;
    md.pad1.c = !!c;
    md.pad1.start = !!start;
}

/* ---------------------------------------------------------- VBlank --- */

int md_vblank(void)
{
    md.frame_count++;
    md.vdp.status |= 0x0080;                 /* VBlank w statusie */
    /* reg1 bit 5 = VINT enable */
    if (md.vdp.regs[1] & 0x20) {
#ifndef MD_NATIVE
        m68k_set_irq(6);
#endif
        return 1;
    }
    return 0;
}

void md_vblank_end(void)
{
    md.vdp.status &= ~0x0080;
}

/* ------------------------------------- Główna mapa adresowa 68k MD --- */

static inline uint32_t canon(uint32_t a) { return a & 0xFFFFFFu; }

uint32_t md_read8(uint32_t a)
{
    a = canon(a);
    if (a < md.rom_size)              return md.rom[a];
    if (a >= 0xFF0000)                return md.ram[a - 0xFF0000];
    /* Z80 RAM: specjalne adresy udawanego sterownika (wariant tani dźwięku)
       – gra po załadowaniu sterownika czyta bajty, których nasz Z80-stub nie
       umie policzyć. Zwracamy stałe tak, jakby kod Z80 zdążył się wykonać. */
    if (a == 0xA0004F && !md.z80_emu) return 0xFF;    /* driver ready flag (szukane w $11482) */
    if (a >= 0xA00000 && a <= 0xA01FFF) return md.z80_mem[a - 0xA00000];
    if (a >= 0xA04000 && a <= 0xA04003) return md_ym_read_hook ? md_ym_read_hook(a & 3) : 0x00;
    /* I/O */
    if (a == 0xA10001) return md.ntsc ? 0x80 : 0xA0;   /* USA/NTSC albo Europa/PAL, model 1 */
    if (a == 0xA10003) return pad_read(&md.pad1);
    if (a == 0xA10005) return pad_read(&md.pad2);
    if (a == 0xA10009) return md_io_ctrl[0];
    if (a == 0xA1000B) return md_io_ctrl[1];
    if (a == 0xA1000D) return md_io_ctrl[2];
    if (a == 0xA10008 || a == 0xA1000A || a == 0xA1000C) return 0x00;
    /* Z80 BUSREQ ($A11100) – bit 0 = 0 znaczy "granted" */
    if (a == 0xA11100) return 0x00;
    if (a == 0xA11101) return 0x00;
    /* VDP */
    if (a == 0xC00004 || a == 0xC00005 || a == 0xC00006 || a == 0xC00007) {
        uint16_t s = vdp_status_read();
        return (a & 1) ? (s & 0xFF) : ((s >> 8) & 0xFF);
    }
    if (a >= 0xC00008 && a <= 0xC0000F) {
        uint32_t hv = vdp_hv_counter_read();
        return (a & 1) ? (hv & 0xFF) : ((hv >> 8) & 0xFF);
    }
    md.unhandled_reads++;
    return 0xFF;
}

uint32_t md_read16(uint32_t a)
{
    a = canon(a);
    /* VDP data port 16-bit */
    if (a == 0xC00000 || a == 0xC00002) return vdp_read_data();
    if (a == 0xC00004 || a == 0xC00006) return vdp_status_read();
    if (a >= 0xC00008 && a <= 0xC0000E) return vdp_hv_counter_read();
    return (md_read8(a) << 8) | md_read8(a + 1);
}

uint32_t md_read32(uint32_t a)
{
    return (md_read16(a) << 16) | md_read16(a + 2);
}

void md_write8(uint32_t a, uint32_t v)
{
    a = canon(a);
    v &= 0xFF;
    if (a >= 0xFF0000)                 { md.ram[a - 0xFF0000] = v; return; }
    if (a >= 0xA00000 && a <= 0xA01FFF){
        uint32_t off = a - 0xA00000;
        if (md_sndlog && off == 0x0C && v > md.z80_mem[0x0C] && v <= 16) {
            const uint8_t *e = md.z80_mem + 0x0D + 4 * (v - 1);
            printf("[sndq] f=%llu cmd=%08X\n", (unsigned long long)md_sndlog_frame,
                   (unsigned)(e[0] | (e[1] << 8) | (e[2] << 16) | ((uint32_t)e[3] << 24)));
        }
        md.z80_mem[off] = v; return;
    }
    if (a >= 0xA04000 && a <= 0xA04003) { if (md_ym_write_hook) md_ym_write_hook(a & 3, v); return; }
    if (a == 0xA10003)                  { pad_write(&md.pad1, v); return; }
    if (a == 0xA10005)                  { pad_write(&md.pad2, v); return; }
    if (a == 0xA10009) { md_io_ctrl[0] = (uint8_t)v; return; }   /* kierunek linii portu – tylko do odczytu zwrotnego */
    if (a == 0xA1000B) { md_io_ctrl[1] = (uint8_t)v; return; }
    if (a == 0xA1000D) { md_io_ctrl[2] = (uint8_t)v; return; }
    /* Bajt parzysty = górny bajt słowa: $100 = BUSREQ / wyjście z resetu. */
    if (a == 0xA11100) { md.z80_busreq = v ? 1 : 0; if (md_z80_ctrl_hook) md_z80_ctrl_hook(md.z80_busreq, md.z80_reset); return; }
    if (a == 0xA11200) { md.z80_reset  = v ? 0 : 1; if (md_z80_ctrl_hook) md_z80_ctrl_hook(md.z80_busreq, md.z80_reset); return; }
    if (a == 0xA11101 || a == 0xA11201) return;
    if (a >= 0xC00000 && a <= 0xC00003) { vdp_write_data((v << 8) | v); return; }
    if (a >= 0xC00004 && a <= 0xC00007) { vdp_control_write((v << 8) | v); return; }
    if (a == 0xC00011)                  { if (md_psg_write_hook) md_psg_write_hook(v); return; }
    md.unhandled_writes++;
}

void md_write16(uint32_t a, uint32_t v)
{
    a = canon(a);
    v &= 0xFFFF;
    if (a >= 0xFF0000)                { md.ram[a - 0xFF0000] = v >> 8; md.ram[a - 0xFF0000 + 1] = v & 0xFF; return; }
    if (a >= 0xA00000 && a <= 0xA01FFF){ md_write8(a, v >> 8); md_write8(a + 1, v & 0xFF); return; }
    if (a == 0xC00000 || a == 0xC00002) { vdp_write_data(v); return; }
    if (a == 0xC00004 || a == 0xC00006) { vdp_control_write(v); return; }
    /* 16-bit I/O rozkłada się na 2 × 8-bit */
    md_write8(a,     (v >> 8) & 0xFF);
    md_write8(a + 1, v & 0xFF);
}

void md_write32(uint32_t a, uint32_t v)
{
    md_write16(a,     (v >> 16) & 0xFFFF);
    md_write16(a + 2, v & 0xFFFF);
}
