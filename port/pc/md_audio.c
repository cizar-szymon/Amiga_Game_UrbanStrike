/* port/pc/md_audio.c – Z80 + YM2612 + PSG Mega Drive (PAL) na PC.
 *
 * Mapa Z80: $0000-$1FFF RAM (lustro $2000-$3FFF), $4000-$4003 YM2612,
 * $6000 rejestr banku (9 bitów, po jednym bicie na zapis), $7F11 PSG,
 * $8000-$FFFF okno 32 KB na przestrzeń 68k (bank).
 *
 * Rdzeń Z80 (Vastar) czyta pamięć wprost z tablicy, więc: okno banku to kopia
 * 32 KB ROM-u odświeżana po zmianie banku, a status YM jest wpisywany do
 * $4000-$4003 przed każdą instrukcją (sterowniki czekają na bit „busy").
 *
 * Zegary PAL: Z80 3 546 893 Hz, YM2612 7 600 489 Hz / 144 = 52 781 Hz,
 * PSG = Z80 / 16 = 221 681 Hz. Z80 steruje czasem: 67,2 cykli Z80 na próbkę
 * YM, 4,2 zegara PSG na próbkę.
 */
#include "md_audio.h"
#include "../../md/md.h"
#include "third_party/z80/z80.h"
#include "third_party/nuked-opn2/ym3438.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

uint32_t md_audio_z80_insns = 0, md_audio_ym_writes = 0, md_audio_psg_writes = 0, md_audio_ym_samples = 0;
int32_t  md_audio_peak = 0;
uint32_t md_audio_dac_writes = 0, md_audio_dac_enable = 0, md_audio_ta_edges = 0;

static Z80       z80;
static uint8_t   zmem[0x10000 + 4];
static ym3438_t  ym;
static const uint8_t *g_rom;
static size_t    g_rom_size;
static uint32_t  g_bank = 0;          /* 9 bitów, okno = bank << 15 */
static int       g_z80_running = 0;   /* 1 = poza resetem */
static int       g_busreq = 0;
static int       g_reset = 1;         /* MD startuje z Z80 w resecie */
static int       g_irq_lines = 0;     /* ile linii jeszcze trzymać INT */
static uint32_t *prof = NULL;         /* US_Z80PROF */
static int       prof_on = -1;

/* --- PSG SN76489 ------------------------------------------------------ */
static struct {
    uint16_t tone[4];      /* okres (10 bitów), kanał 3 = szum */
    uint8_t  vol[4];       /* tłumienie 0..15 (15 = cisza) */
    int16_t  cnt[4];
    uint8_t  out[4];       /* bieżąca polaryzacja */
    uint8_t  latch_ch, latch_vol;
    uint16_t lfsr;
    uint32_t clk_acc;      /* zegar PSG × 1000 */
} psg;

static const int16_t psg_voltab[16] = {
    /* 2 dB na krok, maks. ~2000 na kanał (4 kanały → 8000) */
    2000, 1589, 1262, 1003, 797, 633, 503, 399, 317, 252, 200, 159, 126, 100, 80, 0
};

static void psg_reset(void)
{
    memset(&psg, 0, sizeof psg);
    for (int i = 0; i < 4; i++) { psg.vol[i] = 15; psg.out[i] = 1; }
    psg.lfsr = 0x8000;
}

static void psg_write(uint8_t v)
{
    md_audio_psg_writes++;
    if (v & 0x80) {
        psg.latch_ch  = (v >> 5) & 3;
        psg.latch_vol = (v >> 4) & 1;
        if (psg.latch_vol) psg.vol[psg.latch_ch] = v & 15;
        else if (psg.latch_ch == 3) { psg.tone[3] = v & 7; psg.lfsr = 0x8000; }
        else psg.tone[psg.latch_ch] = (psg.tone[psg.latch_ch] & 0x3F0) | (v & 15);
    } else {
        if (psg.latch_vol) psg.vol[psg.latch_ch] = v & 15;
        else if (psg.latch_ch == 3) { psg.tone[3] = v & 7; psg.lfsr = 0x8000; }
        else psg.tone[psg.latch_ch] = (psg.tone[psg.latch_ch] & 0x00F) | ((v & 0x3F) << 4);
    }
}

/* Jeden zegar PSG (Z80/16). */
static void psg_clock(void)
{
    for (int c = 0; c < 3; c++) {
        if (--psg.cnt[c] <= 0) {
            psg.cnt[c] = psg.tone[c];
            if (psg.tone[c] > 1) psg.out[c] ^= 1; else psg.out[c] = 1;
        }
    }
    /* szum: okres z bitów 0-1 (16/32/64) albo kanał 2 */
    if (--psg.cnt[3] <= 0) {
        int sel = psg.tone[3] & 3;
        psg.cnt[3] = (sel == 3) ? psg.tone[2] : (16 << sel);
        static uint8_t half = 0;
        half ^= 1;                               /* LFSR taktowany co drugi obrót (wyjście tonu) */
        if (half) {
            int white = psg.tone[3] & 4;
            uint16_t fb = white ? (((psg.lfsr) ^ (psg.lfsr >> 3)) & 1) : (psg.lfsr & 1);
            psg.lfsr = (psg.lfsr >> 1) | (fb << 15);
            psg.out[3] = psg.lfsr & 1;
        }
    }
}

static int32_t psg_sample(void)
{
    int32_t s = 0;
    for (int c = 0; c < 4; c++) s += psg.out[c] ? psg_voltab[psg.vol[c]] : -psg_voltab[psg.vol[c]];
    return s;
}

/* --- YM2612 ----------------------------------------------------------- */
static uint32_t g_stat_a = 0, g_stat_reads = 0;
static void ym_refresh_status(void)
{
    uint8_t st = OPN2_Read(&ym, 0);
    g_stat_reads++; if (st & 1) g_stat_a++;
    static uint8_t prev = 0;
    if ((st & 1) && !(prev & 1)) md_audio_ta_edges++;
    prev = st;
    zmem[0x4000] = zmem[0x4001] = zmem[0x4002] = zmem[0x4003] = st;
}

static uint32_t ym_acc = 0;    /* cykle Z80 × 1000 do następnej próbki YM */
#define YM_CYC_PER_SAMPLE 67200u

/* --- WAV -------------------------------------------------------------- */
static FILE    *wav = NULL;
static uint32_t wav_frames = 0;
#define WAV_RATE 52781

static void wav_header(FILE *f, uint32_t frames)
{
    uint32_t data = frames * 4, riff = 36 + data;
    uint8_t h[44] = { 'R','I','F','F', riff, riff>>8, riff>>16, riff>>24, 'W','A','V','E',
        'f','m','t',' ', 16,0,0,0, 1,0, 2,0, WAV_RATE&255, (WAV_RATE>>8)&255, (WAV_RATE>>16)&255, 0,
        (WAV_RATE*4)&255, ((WAV_RATE*4)>>8)&255, ((WAV_RATE*4)>>16)&255, 0, 4,0, 16,0,
        'd','a','t','a', data, data>>8, data>>16, data>>24 };
    fseek(f, 0, SEEK_SET);
    fwrite(h, 1, 44, f);
}

int md_audio_wav_open(const char *path)
{
    wav = fopen(path, "wb");
    if (!wav) return 1;
    wav_header(wav, 0);
    return 0;
}

void md_audio_wav_close(void)
{
    if (!wav) return;
    wav_header(wav, wav_frames);
    fclose(wav);
    wav = NULL;
}

/* YM2612 taktowany po każdej instrukcji Z80 (nie paczkami co próbkę):
   Nuked przyjmuje zapis rejestru dopiero w swoim cyklu zegara, więc kilka
   zapisów między taktami ginęło (zostawał ostatni) – kasowanie flagi Timer A
   i zapisy DAC przepadały, perkusja DAC grała 65 bajtów zamiast ~2000/s
   (30.11.2026, porównanie z MAME przez ym_trace.lua). */
static int32_t ym_sum_l = 0, ym_sum_r = 0;
static int     ym_clk_n = 0;
static void emit_sample_sum(int32_t l, int32_t r);
static void ym_clock_one(void)
{
    Bit16s buf[2];
    OPN2_Clock(&ym, buf);
    ym_sum_l += buf[0]; ym_sum_r += buf[1];
    if (++ym_clk_n == 24) {
        emit_sample_sum(ym_sum_l, ym_sum_r);
        ym_sum_l = ym_sum_r = 0; ym_clk_n = 0;
    }
}

static void emit_sample_sum(int32_t l, int32_t r)
{
    /* 24 zegary = 4 × suma kanałów; wyjście Nuked ~9 bitów na kanał.
       Wzmocnienie 2,5: porównanie szczytów z MAME 0.289 (-wavwrite) na tej
       samej scenie – muzyka tytułowa 10 936 vs 4430, bronie 7712 vs 2720. */
    /* ×3,65 (wcześniej ×2,5): po poprawce szybkości Z80 poziom dopasowany do
       MAME 0.289 na intrze (stosunek średnich RMS 1,46). */
    l = (l / 4) * 73 / 5; r = (r / 4) * 73 / 5;
    static int psg_pct = -1, fm_on = 1;
    if (psg_pct < 0) {
        /* PSG 40 %: dobrane do widma MAME i nagrania z prawdziwej konsoli
           (YouTube) – przy 250 % PSG był ~16 dB za głośny i zagłuszał FM. */
        const char *e = getenv("US_PSG_GAIN"); psg_pct = e ? atoi(e) : 58;
        fm_on = getenv("US_FM_OFF") ? 0 : 1;
    }
    if (!fm_on) { l = 0; r = 0; }
    int32_t p = psg_sample() * psg_pct / 100;
    l += p; r += p;
    if (l > 32767) l = 32767; if (l < -32768) l = -32768;
    if (r > 32767) r = 32767; if (r < -32768) r = -32768;
    if (l > md_audio_peak) md_audio_peak = l; if (-l > md_audio_peak) md_audio_peak = -l;
    md_audio_ym_samples++;
    if (wav) {
        int16_t s[2] = { (int16_t)l, (int16_t)r };
        fwrite(s, 2, 2, wav);
        wav_frames++;
    }
}

static void advance_chips(int z80_cycles)
{
    ym_acc += (uint32_t)z80_cycles * 1000u;
    psg.clk_acc += (uint32_t)z80_cycles * 1000u;
    while (psg.clk_acc >= 16000u) { psg.clk_acc -= 16000u; psg_clock(); }
    /* 1 takt Nuked = 6 taktów zegara YM (7,6 MHz) = 2,8 cyklu Z80 (3,55 MHz) */
    while (ym_acc >= YM_CYC_PER_SAMPLE / 24) { ym_acc -= YM_CYC_PER_SAMPLE / 24; ym_clock_one(); }
}

/* --- bank --------------------------------------------------------------- */
static void bank_refresh(void)
{
    uint32_t base = g_bank << 15;
    if (base >= 0xFF0000u) {
        memcpy(zmem + 0x8000, md.ram + ((base - 0xFF0000u) & 0x8000), 0x8000);
    } else if (base + 0x8000 <= g_rom_size) {
        memcpy(zmem + 0x8000, g_rom + base, 0x8000);
    } else {
        memset(zmem + 0x8000, 0xFF, 0x8000);
    }
}

/* --- zapisy Z80 do stron I/O ------------------------------------------- */
static void z80_io_write(void *ctx, uint16_t a, uint8_t v)
{
    (void)ctx;
    if (a >= 0x4000 && a <= 0x4003) {
        static uint8_t addr0 = 0;
        if ((a & 3) == 0) addr0 = v;
        else if ((a & 3) == 1) {
            if (addr0 == 0x2A) md_audio_dac_writes++;
            if (addr0 == 0x2B) md_audio_dac_enable = v;
            static int nlog = 0;
            if ((addr0 == 0x24 || addr0 == 0x25 || addr0 == 0x2B || (addr0 == 0x27 && v != 0x2A)) && prof_on > 0 && nlog < 40) {
                printf("[ym] reg %02X = %02X (z80 pc %04X)\n", addr0, v, z80.pc); nlog++;
            }
        }
        OPN2_Write(&ym, a & 3, v);
        md_audio_ym_writes++;
        return;
    }
    if (a >= 0x6000 && a <= 0x60FF) {
        g_bank = ((g_bank >> 1) | ((uint32_t)(v & 1) << 8)) & 0x1FF;
        bank_refresh();
        return;
    }
    if (a == 0x7F11 || a == 0x7F15) { psg_write(v); return; }
    /* $7F00-$7F1F: VDP przez Z80 – gra tego nie używa (ignoruj) */
}

/* --- haki 68k --------------------------------------------------------- */
static void hook_ym_write(int port, uint8_t v) { OPN2_Write(&ym, port & 3, v); md_audio_ym_writes++; }
static uint8_t hook_ym_read(int port) { return OPN2_Read(&ym, port & 3); }
static void hook_psg_write(uint8_t v) { psg_write(v); }

static void hook_z80_ctrl(int busreq, int reset)
{
    g_busreq = busreq;
    if (reset && !g_reset) {
        /* wejście w reset: Z80 i YM2612 (linia resetu wspólna) */
        OPN2_Reset(&ym);
        g_z80_running = 0;
    }
    if (!reset && g_reset) {
        z80_reset(&z80);
        g_bank = 0; bank_refresh();
        g_z80_running = 1;
    }
    g_reset = reset;
}

void md_audio_init(const uint8_t *rom, size_t rom_size)
{
    g_rom = rom; g_rom_size = rom_size;
    memset(zmem, 0, sizeof zmem);
    z80_init(&z80, zmem);
    z80.write = z80_io_write;
    /* $2000-$3FFF lustro RAM; $4000-$7FFF I/O; $8000-$FFFF okno ROM (zapisy ignorowane) */
    z80_set_wtype(&z80, 0x2000, 0x3FFF, Z80_MIRROR, zmem);
    z80_set_wtype(&z80, 0x4000, 0x7FFF, Z80_IO, NULL);
    z80_set_wtype(&z80, 0x8000, 0xFFFF, Z80_ROM, NULL);
    z80_reset(&z80);
    OPN2_SetChipType(ym3438_mode_ym2612);
    OPN2_Reset(&ym);
    psg_reset();
    bank_refresh();
    md.z80_mem = zmem;
    md.z80_emu = 1;
    md_ym_write_hook  = hook_ym_write;
    md_ym_read_hook   = hook_ym_read;
    md_psg_write_hook = hook_psg_write;
    md_z80_ctrl_hook  = hook_z80_ctrl;
}

#define Z80_CYC_PER_LINE 227

/* US_Z80PROF=1: histogram PC Z80 (diagnostyka sterownika), zrzut RAM Z80. */
void md_audio_prof_dump(void)
{
    if (!prof) return;
    printf("[z80prof] odczytów statusu YM %u, z flagą Timer A %u\n", g_stat_reads, g_stat_a);
    uint64_t tot = 0; for (int i = 0; i < 65536; i++) tot += prof[i];
    printf("[z80prof] instrukcji %llu, najczęstsze PC:\n", (unsigned long long)tot);
    for (int n = 0; n < 40; n++) {
        int b = 0; for (int i = 1; i < 65536; i++) if (prof[i] > prof[b]) b = i;
        if (!prof[b]) break;
        printf("  %04X %6.2f%%\n", b, 100.0 * prof[b] / (double)tot); prof[b] = 0;
    }
    FILE *f = fopen("build/z80ram.bin", "wb"); if (f) { fwrite(zmem, 1, 0x2000, f); fclose(f); }
}

/* Przeplot drobny: 68k woła to po każdym kawałku (~70 cykli 68k), Z80
   dostaje proporcjonalną liczbę cykli (Z80/68k = 3 546 893 / 7 600 489 ≈ 7/15).
   Linia INT Z80 trzymana w cyklach Z80 (1 linia = 227). Nadwyżkę ostatniej
   instrukcji Z80 odejmuje się od następnego kawałka. */
static int32_t g_z80_debt = 0;      /* cykle Z80 do wykonania (×15) */
static int32_t g_irq_cyc = 0;
static int32_t g_z80_over = 0;
void md_audio_run(int m68k_cycles)
{
    g_z80_debt += m68k_cycles * 7;
    int left = g_z80_debt / 15;
    g_z80_debt -= left * 15;
    if (g_irq_cyc > 0) { g_irq_cyc -= left; if (g_irq_cyc <= 0) z80_set_irq(&z80, 0, 0); }
    static uint32_t st_tot = 0, st_bus = 0, st_pause = 0;
    st_tot += left;
    if (g_busreq) st_bus += left; else if (zmem[0x50]) st_pause += left;
    if (prof_on > 0 && st_tot > 3546893u * 5) {
        printf("[z80time] 5 s: BUSREQ %u%%, pauza $50 %u%%\n", st_bus * 100u / st_tot, st_pause * 100u / st_tot);
        st_tot = st_bus = st_pause = 0;
    }
    if (!g_z80_running || g_busreq) {
        advance_chips(left);
        g_z80_over = 0;
        return;
    }
    left -= g_z80_over;
    g_z80_over = 0;
    if (prof_on < 0) { prof_on = getenv("US_Z80PROF") ? 1 : 0; if (prof_on) prof = calloc(65536, 4); }
    while (left > 0) {
        ym_refresh_status();
        if (prof_on) {
            prof[z80.pc]++;
            static int nb = 0;
            if (z80.pc == 0x15A0 && nb < 30) {
                uint16_t bc = (z80.b << 8) | z80.c;
                printf("[dac] bc=%04X bank=%03X (68k $%06X) bajt=%02X\n", bc, g_bank,
                       (g_bank << 15) | (bc & 0x7FFF), zmem[bc]);
                nb++;
            }
        }
        static int trace_left = -1;
        if (trace_left < 0) trace_left = getenv("US_YMTRACE") ? 0 : -2;
        if (trace_left == 0 && md_audio_dac_writes > 3000) trace_left = 400;
        if (trace_left > 0) {
            trace_left--;
            printf("[t] pc=%04X st=%02X cyc=%u a0=%02X\n", z80.pc, zmem[0x4000], ym.cycles, ym.write_data & 0xFF);
        }
        /* Dokładnie jedna instrukcja: z80_run przenosi nadwyżkę cykli na
           następne wywołanie, więc run(1) po długiej instrukcji zwracał 0,
           a stary kod doliczał wtedy 4 cykle – Z80 chodził 3–4× za wolno
           (DAC ~1300 zamiast ~7000 próbek/s, „szarpana” muzyka; 30.11.2026). */
        z80.icount = 0;
        int used = z80_run(&z80, 1);
        if (used <= 0) used = 4;
        md_audio_z80_insns++;
        advance_chips(used);
        left -= used;
    }
    g_z80_over = -left;
}

void md_audio_line(void) { md_audio_run(490); }

void md_audio_prof_dump(void);
void md_audio_vblank(void)
{
    static uint32_t vb = 0;
    if (prof_on > 0 && ++vb % 50 == 0) printf("[ym] f=%u DAC $2A zapisów: %u, zboczy flagi Timer A: %u\n", vb, md_audio_dac_writes, md_audio_ta_edges);
    if (!g_z80_running) return;
    z80_set_irq(&z80, 1, 1);
    g_irq_cyc = Z80_CYC_PER_LINE;
}
