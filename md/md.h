/* md/md.h – wspólny interfejs warstwy Mega Drive.
 *
 * Projekt zgodnie z D4: renderer wzorcowy całoklatkowy, bez pasów (gra nie
 * czyta licznika HV). Format pikseli 8-bit CLUT zgodnie z D3 (cała droga obrazu
 * pozostaje paletowa). VDP generuje klatkę jako bufor indeksów, SDL pokazuje go
 * z paletą CRAM.
 */
#ifndef MD_MD_H
#define MD_MD_H

#include <stdint.h>
#include <stddef.h>

/* --- stan VDP ---------------------------------------------------------- */

typedef struct {
    uint8_t  vram[0x10000];     /* 64 KB VRAM */
    uint8_t  cram[0x80];        /* 128 B – 64 kolorów × 2 bajty (format BGR 9-bit w 16) */
    uint8_t  vsram[0x50];       /* 80 B – scroll per column */

    uint8_t  regs[24];          /* $80..$97 */

    /* Maszyna stanu portu sterowania */
    uint32_t addr;              /* 17-bit adres z kodem (Megadrive używa 14-bit + code) */
    uint8_t  code;              /* code bits: $0 vram r, $1 vram w, $3 cram w, $4 vsram r, $5 vsram w, $8 cram r */
    int      pending_second;    /* 1 = czeka na drugie słowo komendy */
    uint16_t first_word;

    /* Status */
    uint16_t status;            /* bit 7 = VBlank, bit 6 = HBlank, ... */

    /* Licznik zmian stanu widocznego (VRAM/CRAM/VSRAM/rejestry): renderer
       pomija klatkę, gdy od ostatniej nic się nie zmieniło (30.11.2026). */
    uint32_t gen;
} md_vdp_t;


/* --- stan pada (3 przyciskowy; 6-przyciskowy dodamy jeśli potrzeba) --- */

typedef struct {
    /* Bity ustawione gdy przycisk WCIŚNIĘTY (odwracamy przy odczycie, MD używa
       logiki aktywnej niskiej na szynie pada). */
    uint8_t up, down, left, right;
    uint8_t a, b, c, start;
    /* Wewnętrzny stan TH (bit 6 pada) – pad 3-przycisk reaguje różnie na TH=0/1 */
    uint8_t th;
} md_pad_t;


/* --- globalny stan Mega Drive ----------------------------------------- */

typedef struct {
    md_vdp_t vdp;
    md_pad_t pad1;
    md_pad_t pad2;

    /* Stuby Z80 */
    uint8_t  z80_ram[0x2000];
    uint8_t *z80_mem;           /* RAM Z80 widziany przez 68k: z80_ram albo pamięć emulatora (PC) */
    int      z80_emu;           /* 1 = prawdziwa emulacja Z80 (PC, md_audio) – bez udawanej flagi $4F */
    int      ntsc;              /* 1 = konsola USA/NTSC 60 Hz (rejestr wersji, tempo) */
    int      z80_busreq;        /* 1 = BUSREQ asserted przez 68k (grant: zawsze OK) */
    int      z80_reset;         /* 1 = w resecie */

    /* Diagnostyka */
    uint64_t unhandled_reads;
    uint64_t unhandled_writes;
    uint64_t frame_count;       /* ile klatek VBlank-u gracz zobaczył (zwiększamy na irq) */

    /* ROM */
    const uint8_t *rom;
    size_t         rom_size;

    /* RAM gry $FF0000-$FFFFFF: wskaźnik, bo w sposobie C (natywnie na 060)
       to prawdziwa pamięć gry (gameRAM pod MMU), nie kopia. PC: md_init
       ustawia bufor statyczny. */
    uint8_t *ram;
} md_state_t;


extern md_state_t md;

/* Haki toru dźwięku (PC: md_audio; Amiga: NULL = ignoruj). */
extern void    (*md_ym_write_hook)(int port, uint8_t v);
extern uint8_t (*md_ym_read_hook)(int port);
extern void    (*md_psg_write_hook)(uint8_t v);
extern void    (*md_z80_ctrl_hook)(int busreq, int reset);
/* Log komend 68k→Z80 (kolejka w RAM Z80 $0C/$0D) i API $1135A na stdout. */
extern int md_sndlog;
extern uint64_t md_sndlog_frame;
extern uint32_t md_break_pc;     /* PC: hak instrukcji kończy przebieg Musashi (wstrzykiwanie) */
extern int      md_break_hit;

/* --- API ------------------------------------------------------------- */

void md_init(const uint8_t *rom, size_t rom_size);

/* Dostęp 68k do przestrzeni MD. 24-bit a przekazywany bez górnego bajtu. */
uint32_t md_read8(uint32_t a);
uint32_t md_read16(uint32_t a);
uint32_t md_read32(uint32_t a);
void md_write8(uint32_t a, uint32_t v);
void md_write16(uint32_t a, uint32_t v);
void md_write32(uint32_t a, uint32_t v);

/* Wywoływane raz na klatkę PAL (50 Hz) – realizuje VBlank:
   1. ustaw status bit 7, 2. jeśli reg1 bit 5 = vint_enable to IRQ L6.
   Powrót: 1 gdy wygenerowano IRQ, 0 wpp. */
int  md_vblank(void);

/* Zwolnienie flagi VBlank gdy CPU opuści handler (po pewnej liczbie cykli) */
void md_vblank_end(void);

/* Ustaw stan pada 1 z zewnątrz (SDL warstwa). */
void md_pad1_set(uint8_t up, uint8_t down, uint8_t left, uint8_t right,
                 uint8_t a, uint8_t b, uint8_t c, uint8_t start);

/* Render: paleta 64 kolorów w XRGB8888 + bufor pikseli 320×224 indeksowanych. */
void md_render_palette(uint32_t out[64]);
/* Tablica przekładu indeksów na wyjściu renderera (domyślnie identyczność).
   Amiga 8-bit CLUT: kolory 17-19 należą do wskaźnika Intuition → 16. */
extern uint8_t md_render_index_lut[64];
/* Sonda pomiarowa (NULL = brak): wołana po etapach 0=memset, 1=plan B,
   2=plan A, 3=sprite'y. Amiga: ReadEClock do podziału czasu klatki. */
extern void (*md_render_probe)(int stage);
void md_render_frame(uint8_t out[320 * 224]);
/* Wzorcowy per-pixel 6-pass; do trybu check-render. */
void md_render_frame_slow(uint8_t out[320 * 224]);

#endif
