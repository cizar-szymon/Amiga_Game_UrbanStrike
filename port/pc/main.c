/* Urban Strike – PC mini-emulator wzorcowy (faza 2.1).
 *
 * Wczytuje ROM gracza, uruchamia go w Musashi pod oryginalnymi adresami Mega Drive.
 * Warstwa md/ udaje sprzęt MD; obraz jeszcze nie jest rysowany (to 2.1c).
 *
 * Teraz dodane w 2.1b: pełna warstwa md/ (VDP, pady, Z80 stub, VBlank co 20 ms).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../game/us_patches.h"

#include "m68k.h"
#include "../../md/md.h"
#include "md_audio.h"

/* Tor dźwięku (US_AUDIO=1 albo US_WAV=plik): Z80 + YM2612 + PSG przeplatane
   z 68k co ~1 linię obrazu (490 cykli 68k). */
static int g_audio_on = 0;
#define CYCLES_PER_LINE 490
/* Z dźwiękiem 68k w kawałkach po ~70 cykli: BUSREQ (68k zabiera Z80 szynę na
   kilkadziesiąt cykli w każdej klatce) zatrzymuje Z80 tylko na tyle, ile
   naprawdę trwa, a nie na całą linię. */
static int run68k(int cycles)
{
    if (!g_audio_on) return m68k_execute(cycles);
    int total = 0;
    while (cycles > 0) {
        int chunk = cycles < 70 ? cycles : 70;
        int done = m68k_execute(chunk);
        if (done <= 0) break;
        md_audio_run(done);
        total += done; cycles -= done;
        if (md_break_hit) break;
    }
    return total;
}

#define ROM_MAX 0x200000u
#define SCR_W 320
#define SCR_H 224

/* Zapis klatki do BMP 24-bit – do weryfikacji renderera bez okna. */
static int dump_bmp(const char *path, const uint8_t *indexed, const uint32_t *palette)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 1;
    int w = SCR_W, h = SCR_H;
    int row = (w * 3 + 3) & ~3;
    int pix_size = row * h;
    int size = 54 + pix_size;
    uint8_t hdr[54] = {0};
    hdr[0] = 'B'; hdr[1] = 'M';
    hdr[2] = size & 0xFF; hdr[3] = (size >> 8) & 0xFF; hdr[4] = (size >> 16) & 0xFF; hdr[5] = (size >> 24) & 0xFF;
    hdr[10] = 54;
    hdr[14] = 40;
    hdr[18] = w & 0xFF; hdr[19] = (w >> 8) & 0xFF;
    hdr[22] = h & 0xFF; hdr[23] = (h >> 8) & 0xFF;
    hdr[26] = 1;
    hdr[28] = 24;
    hdr[34] = pix_size & 0xFF; hdr[35] = (pix_size >> 8) & 0xFF; hdr[36] = (pix_size >> 16) & 0xFF;
    fwrite(hdr, 1, 54, f);
    for (int y = h - 1; y >= 0; y--) {
        for (int x = 0; x < w; x++) {
            uint32_t c = palette[indexed[y * w + x] & 0x3F];
            uint8_t px[3] = { (uint8_t)(c & 0xFF), (uint8_t)((c >> 8) & 0xFF), (uint8_t)((c >> 16) & 0xFF) };
            fwrite(px, 1, 3, f);
        }
        uint8_t pad[3] = {0, 0, 0};
        int pad_n = row - w * 3;
        if (pad_n > 0) fwrite(pad, 1, pad_n, f);
    }
    fclose(f);
    return 0;
}

static uint8_t rom[ROM_MAX];
static size_t  rom_size = 0;

unsigned int m68k_read_memory_8(unsigned int a)  { return md_read8(a); }
unsigned int m68k_read_memory_16(unsigned int a) { return md_read16(a); }
unsigned int m68k_read_memory_32(unsigned int a) { return md_read32(a); }
unsigned int m68k_read_disassembler_8(unsigned int a)  { return md_read8(a); }
unsigned int m68k_read_disassembler_16(unsigned int a) { return md_read16(a); }
unsigned int m68k_read_disassembler_32(unsigned int a) { return md_read32(a); }

void m68k_write_memory_8(unsigned int a, unsigned int v)  { md_write8(a, v); }
void m68k_write_memory_16(unsigned int a, unsigned int v) { md_write16(a, v); }
void m68k_write_memory_32(unsigned int a, unsigned int v) { md_write32(a, v); }

int m68k_irq_ack(int level) { (void)level; return M68K_INT_ACK_AUTOVECTOR; }

static int load_rom(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 1; }
    rom_size = fread(rom, 1, ROM_MAX, f);
    fclose(f);
    printf("[rom] %zu bajtów z %s\n", rom_size, path);
    return 0;
}

/* Mega Drive PAL: 50 Hz, 7.67 MHz CPU, czyli 7_670_453 / 50 ≈ 153_409 cykli na klatkę */
/* NTSC (US_NTSC=1): 7 670 453 / 60 ≈ 127 841 cykli na klatkę. */
static int g_cycles_per_frame = 153409;
#define CYCLES_PER_FRAME g_cycles_per_frame

/* Prosty skrypt wejść: lista "frame:button+/-" oddzielona spacjami z argv.
   Przyciski: up down left right a b c start. */
typedef struct { uint64_t frame; int btn; int down; } input_evt_t;
static input_evt_t events[4096];
static int event_count = 0;
static uint8_t pad[8];   /* [0]up [1]down [2]left [3]right [4]a [5]b [6]c [7]start */

static int parse_button(const char *name)
{
    if (!strcmp(name,"up")) return 0;
    if (!strcmp(name,"down")) return 1;
    if (!strcmp(name,"left")) return 2;
    if (!strcmp(name,"right")) return 3;
    if (!strcmp(name,"a")) return 4;
    if (!strcmp(name,"b")) return 5;
    if (!strcmp(name,"c")) return 6;
    if (!strcmp(name,"start")) return 7;
    return -1;
}

static void parse_script(const char *s)
{
    char buf[256];
    int bi = 0;
    for (const char *p = s; ; p++) {
        if (*p == ' ' || *p == 0) {
            if (bi > 0) {
                buf[bi] = 0;
                char *colon = strchr(buf, ':');
                char *sign = buf + strlen(buf) - 1;
                if (colon && (*sign == '+' || *sign == '-')) {
                    int is_down = (*sign == '+') ? 1 : 0;
                    *colon = 0; *sign = 0;
                    int btn = parse_button(colon + 1);
                    if (btn >= 0 && event_count < 4096) {
                        events[event_count].frame = strtoull(buf, NULL, 0);
                        events[event_count].btn = btn;
                        events[event_count].down = is_down;
                        event_count++;
                    }
                }
                bi = 0;
            }
            if (*p == 0) break;
        } else if (bi < (int)sizeof(buf) - 1) {
            buf[bi++] = *p;
        }
    }
}

/* Wstrzykiwanie wywołań API dźwięku gry (nagrywanie próbek):
   US_INJECT="frame:fn:d1[:d2:d3:d4] frame:fn:d1 ..." – na początku klatki
   wykonujemy synchronicznie `jsr $1135A` z podanymi rejestrami (reszta
   rejestrów zachowana), gra tego nie widzi. Domyślne d2/d3/d4 jak w grze
   dla fn 4: $FFFF, $7F, $100. */
typedef struct { uint64_t frame; uint32_t fn, d1, d2, d3, d4; } inject_t;
static inject_t injects[16384];
static int inject_count = 0;

static void parse_inject(const char *s)
{
    char buf[128]; int bi = 0;
    for (const char *p = s; ; p++) {
        if (*p == ' ' || *p == ',' || *p == 0) {
            if (bi > 0 && inject_count < 16384) {
                buf[bi] = 0;
                inject_t *in = &injects[inject_count];
                in->d2 = 0xFFFF; in->d3 = 0x7F; in->d4 = 0x100; in->d1 = 0;
                char *tok = strtok(buf, ":"); int k = 0;
                while (tok) {
                    uint32_t v = (uint32_t)strtoul(tok, NULL, 16);
                    switch (k) { case 0: in->frame = strtoull(tok, NULL, 10); break;
                                 case 1: in->fn = (uint32_t)strtoul(tok, NULL, 10); break; case 2: in->d1 = v; break;
                                 case 3: in->d2 = v; break; case 4: in->d3 = v; break;
                                 case 5: in->d4 = v; break; }
                    k++; tok = strtok(NULL, ":");
                }
                if (k >= 2) inject_count++;
                bi = 0;
            }
            if (*p == 0) break;
        } else if (bi < (int)sizeof(buf) - 1) buf[bi++] = *p;
    }
}

static void inject_call(const inject_t *in)
{
    static const int regs[] = { M68K_REG_D0, M68K_REG_D1, M68K_REG_D2, M68K_REG_D3, M68K_REG_D4,
        M68K_REG_D5, M68K_REG_D6, M68K_REG_D7, M68K_REG_A0, M68K_REG_A1, M68K_REG_A2, M68K_REG_A3,
        M68K_REG_A4, M68K_REG_A5, M68K_REG_A6 };
    uint32_t saved[15];
    for (int i = 0; i < 15; i++) saved[i] = m68k_get_reg(NULL, regs[i]);
    uint32_t sr = m68k_get_reg(NULL, M68K_REG_SR);
    uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC);
    uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
    /* Adres powrotu = `nop` w ROM ($9AA6); hak instrukcji zatrzymuje Musashi
       przed nim (md_break_pc), nop wykonuje się raz bez skutków. */
    const uint32_t ret = 0x9AA6;
    sp -= 4; m68k_write_memory_32(sp, ret); m68k_set_reg(M68K_REG_SP, sp);
    m68k_set_reg(M68K_REG_D0, in->fn); m68k_set_reg(M68K_REG_D1, in->d1);
    m68k_set_reg(M68K_REG_D2, in->d2); m68k_set_reg(M68K_REG_D3, in->d3);
    m68k_set_reg(M68K_REG_D4, in->d4);
    m68k_set_reg(M68K_REG_PC, 0x1135A);
    md_break_pc = ret; md_break_hit = 0;
    int budget = 2000000;
    while (budget > 0 && !md_break_hit) { int d = run68k(200); if (d <= 0) break; budget -= d; }
    md_break_pc = 0;
    uint32_t rc = m68k_get_reg(NULL, M68K_REG_D0) & 0xFFFF;
    printf("[inject] f=%llu fn=%u d1=%X d2=%X d3=%X d4=%X -> rc=%u%s PC=$%X\n", (unsigned long long)in->frame,
           in->fn, in->d1, in->d2, in->d3, in->d4, rc, budget <= 0 ? " (LIMIT CYKLI!)" : "",
           m68k_get_reg(NULL, M68K_REG_PC));
    for (int i = 0; i < 15; i++) m68k_set_reg(regs[i], saved[i]);
    m68k_set_reg(M68K_REG_SR, sr);
    m68k_set_reg(M68K_REG_PC, pc);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <rom.md> [frames] [script]\n", argv[0]);
        return 2;
    }
    if (load_rom(argv[1])) return 1;

    /* US_SKIP_ROM_CHECKSUM=1: patch procedury weryfikacji sumy ROM-u in-memory
       (moveq #0,D0; rts). Dla ROM-u zrelokowanego robi to patch_rom.py pod
       zmapowanym adresem; tutaj ta sama łatka dla oryginalnego ROM-u, żeby
       lockstep orig vs reloc nie rozjeżdżał się na tej procedurze.
       Adres domyślny $1FF0D4; US_SKIP_ROM_CHECKSUM_ADDR=0xNN pozwala zmienić. */
    if (getenv("US_SKIP_ROM_CHECKSUM")) {
        const char *as = getenv("US_SKIP_ROM_CHECKSUM_ADDR");
        uint32_t addr = as ? (uint32_t)strtoul(as, NULL, 0) : 0x1FF0D4;
        if (addr + 4 <= rom_size) {
            rom[addr + 0] = 0x70;  /* moveq #0,D0 */
            rom[addr + 1] = 0x00;
            rom[addr + 2] = 0x4E;  /* rts */
            rom[addr + 3] = 0x75;
            printf("[skip_rom_checksum] patch moveq/rts @ $%06X\n", addr);
        } else {
            fprintf(stderr, "[skip_rom_checksum] adres $%06X poza ROM (%zu B)\n",
                    addr, rom_size);
        }
    }

    if (getenv("US_NO_BUTTONS"))              /* łatka Amigi: OPTIONS bez BUTTONS */
        printf("[patch] OPTIONS bez BUTTONS: %s\n", us_patch_no_buttons(rom) ? "tak" : "ROM nie pasuje");
    uint64_t target_frames = (argc >= 3) ? strtoull(argv[2], NULL, 0) : 60;
    if (argc >= 4) parse_script(argv[3]);
    if (getenv("US_SCRIPT_FILE")) {          /* długi skrypt wejść z pliku (ten sam format) */
        FILE *sf = fopen(getenv("US_SCRIPT_FILE"), "rb");
        if (sf) {
            static char sbuf[256 * 1024];
            size_t n = fread(sbuf, 1, sizeof sbuf - 1, sf); sbuf[n] = 0; fclose(sf);
            for (size_t q = 0; q < n; q++) if (sbuf[q] == '\n' || sbuf[q] == '\r') sbuf[q] = ' ';
            parse_script(sbuf);
        }
    }
    printf("[input] %d zdarzen w skrypcie\n", event_count);
    /* US_POKE="klatka:adres:wartość:rozmiar ..." (hex adres/wartość, rozmiar 1/2/4):
       zapis do RAM gry na początku klatki – np. numer kampanii $FF10C0 (long). */
    struct { uint64_t f; uint32_t a, v; int sz; } pokes[32];
    int n_pokes = 0;
    if (getenv("US_POKE")) {
        char pb[512]; strncpy(pb, getenv("US_POKE"), sizeof pb - 1); pb[sizeof pb - 1] = 0;
        for (char *tok = strtok(pb, " "); tok && n_pokes < 32; tok = strtok(NULL, " ")) {
            unsigned long long ff; unsigned aa, vv; int ss = 4;
            if (sscanf(tok, "%llu:%x:%x:%d", &ff, &aa, &vv, &ss) >= 3) {
                pokes[n_pokes].f = ff; pokes[n_pokes].a = aa; pokes[n_pokes].v = vv; pokes[n_pokes].sz = ss; n_pokes++;
            }
        }
    }
    /* US_SHOT_EVERY=N: zrzut ekranu (BMP) co N klatek do build/shots/ */
    int shot_every = getenv("US_SHOT_EVERY") ? atoi(getenv("US_SHOT_EVERY")) : 0;
    if (shot_every > 0) { int rcs = system("cmd /c \"mkdir build\\shots 2>nul\""); (void)rcs; }

    /* US_DUMP_FRAMES=lista klatek – zrzuć RAM 68k/Z80 w tych momentach */
    const char *dump_env = getenv("US_DUMP_FRAMES");
    uint64_t dump_at[32] = {0};
    int n_dumps = 0;
    if (dump_env) {
        const char *p = dump_env;
        while (*p && n_dumps < 32) {
            while (*p == ' ') p++;
            if (!*p) break;
            dump_at[n_dumps++] = strtoull(p, (char**)&p, 0);
        }
    }

    md_init(rom, rom_size);
    { extern int md_dma_fill_off; if (getenv("US_NOFILL")) md_dma_fill_off = 1; }   /* test: bez wypełnień VRAM przez DMA */
    if (getenv("US_LUT1719")) {              /* jak na Amidze: kolory 17-19 na pióra 64-66 (test maski) */
        md_render_index_lut[17] = 64; md_render_index_lut[18] = 65; md_render_index_lut[19] = 66;
    }
    if (getenv("US_NTSC")) {
        md.ntsc = 1;
        g_cycles_per_frame = 127841;
        printf("[ntsc] 60 Hz, %d cykli 68k na klatkę\n", g_cycles_per_frame);
    }
    if (getenv("US_AUDIO") || getenv("US_WAV")) {
        md_audio_init(rom, rom_size);
        g_audio_on = 1;
        if (getenv("US_WAV")) {
            if (md_audio_wav_open(getenv("US_WAV"))) perror(getenv("US_WAV"));
            else printf("[audio] WAV → %s\n", getenv("US_WAV"));
        }
    }
    if (getenv("US_SNDLOG")) md_sndlog = 1;
    if (getenv("US_INJECT")) { parse_inject(getenv("US_INJECT")); printf("[inject] %d wywołań\n", inject_count); }
    if (getenv("US_INJECT_FILE")) {          /* długie listy (zmienna środowiska Windows: 32 KB) */
        FILE *jf = fopen(getenv("US_INJECT_FILE"), "rb");
        if (jf) {
            fseek(jf, 0, SEEK_END); long jn = ftell(jf); fseek(jf, 0, SEEK_SET);
            char *js = (char *)malloc((size_t)jn + 1);
            if (js) {
                size_t got = fread(js, 1, (size_t)jn, jf); js[got] = 0;
                for (size_t q = 0; q < got; q++) if (js[q] == '\n' || js[q] == '\r') js[q] = ' ';
                parse_inject(js); free(js);
            }
            fclose(jf);
            printf("[inject] %d wywołań (plik)\n", inject_count);
        }
    }

    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_set_int_ack_callback(m68k_irq_ack);
    m68k_pulse_reset();

    printf("[cpu] reset: PC=$%06X  SP=$%08X  SR=$%04X\n",
           m68k_get_reg(NULL, M68K_REG_PC),
           m68k_get_reg(NULL, M68K_REG_SP),
           (unsigned)m68k_get_reg(NULL, M68K_REG_SR));

    /* US_PC_SET_FILE=path, US_PC_SET_INSN=N – single-step i zapisz unikalny
       zestaw PC-ów wykonanych. Służy do rozszerzenia codemap o bloki kodu
       pominięte przez Ghidra static-analizę (ryzyko R3). */
    const char *pc_set_file = getenv("US_PC_SET_FILE");
    if (pc_set_file) {
        uint64_t n = strtoull(getenv("US_PC_SET_INSN") ? getenv("US_PC_SET_INSN") : "1000000", NULL, 0);
        /* Hashset-set przez bytearray ROM-rozmiaru */
        static uint8_t seen[0x200000];
        memset(seen, 0, sizeof(seen));
        for (uint64_t i = 0; i < n; i++) {
            uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC) & 0x1FFFFF;
            seen[pc] = 1;
            m68k_execute(1);
        }
        FILE *pf = fopen(pc_set_file, "w");
        if (!pf) { perror(pc_set_file); return 1; }
        fprintf(pf, "# unikalny zbiór PC wykonanych w %llu krokach\n", (unsigned long long)n);
        int cnt = 0;
        for (uint32_t p = 0; p < 0x200000; p++) {
            if (seen[p]) {
                fprintf(pf, "0x%06X\n", p);
                cnt++;
            }
        }
        fclose(pf);
        printf("[pc_set] zapisano %d unikalnych PC do %s\n", cnt, pc_set_file);
        return 0;
    }

    /* US_TRACE_FILE=path, US_TRACE_INSN=N – tryb single-step: po każdej
       instrukcji zapisz PC + rejestry do pliku. Umożliwia lockstep
       z inną wersją ROM-u (debug relokatora). */
    const char *trace_file = getenv("US_TRACE_FILE");
    if (trace_file) {
        uint64_t trace_n = strtoull(getenv("US_TRACE_INSN") ? getenv("US_TRACE_INSN") : "10000", NULL, 0);
        FILE *tf = fopen(trace_file, "w");
        if (!tf) { perror(trace_file); return 1; }
        fprintf(tf, "# step PC D0 D1 D2 D3 D4 D5 D6 D7 A0 A1 A2 A3 A4 A5 A6 SP SR\n");
        for (uint64_t i = 0; i < trace_n; i++) {
            fprintf(tf, "%llu %06X", (unsigned long long)i,
                    m68k_get_reg(NULL, M68K_REG_PC));
            static const int regs[] = {
                M68K_REG_D0, M68K_REG_D1, M68K_REG_D2, M68K_REG_D3,
                M68K_REG_D4, M68K_REG_D5, M68K_REG_D6, M68K_REG_D7,
                M68K_REG_A0, M68K_REG_A1, M68K_REG_A2, M68K_REG_A3,
                M68K_REG_A4, M68K_REG_A5, M68K_REG_A6, M68K_REG_SP
            };
            for (int r = 0; r < 16; r++)
                fprintf(tf, " %08X", m68k_get_reg(NULL, regs[r]));
            fprintf(tf, " %04X\n", (unsigned)m68k_get_reg(NULL, M68K_REG_SR));
            m68k_execute(1);   /* single-step: zazwyczaj wykona 1 instrukcję */
        }
        fclose(tf);
        printf("[trace] zapisano %llu kroków do %s\n", (unsigned long long)trace_n, trace_file);
        return 0;
    }

    /* US_COOP_VBLANK=1 – model kooperacyjny: zamiast m68k_set_irq(6) ręcznie
       wpychamy sztuczną ramkę przerwania na stos i skaczemy do handlera VBlank
       (adres z wektora $78). Handler kończy przez RTE, które poprawnie zdejmuje
       ramkę i wraca do przerwanej pętli. Dokładnie taki model będzie na Amidze
       natywnej (Krok 4c): timer.device wywołuje tę samą sekwencję z Amiga ISR,
       zamiast Musashi'ego m68k_set_irq. Nie używamy IRQ systemu Musashi w ogóle. */
    int coop_vblank = getenv("US_COOP_VBLANK") ? 1 : 0;
    uint32_t vbl_handler_addr = 0;
    if (coop_vblank) {
        /* Wektor $78 = IRQ6 wektor. Adres handlera. Można nadpisać przez
           US_VBL_HANDLER=0xADDR – używane gdy ROM jest zrelokowany i wektor
           pokazuje stary adres $7D30, a kod przeniesiono gdzie indziej. */
        const char *override = getenv("US_VBL_HANDLER");
        if (override) {
            vbl_handler_addr = (uint32_t)strtoul(override, NULL, 0);
            printf("[coop_vblank] handler z US_VBL_HANDLER = $%08X\n", vbl_handler_addr);
        } else {
            vbl_handler_addr = (rom[0x78]<<24) | (rom[0x79]<<16) | (rom[0x7A]<<8) | rom[0x7B];
            printf("[coop_vblank] handler z wektora $78 = $%08X\n", vbl_handler_addr);
        }
    }

    for (uint64_t f = 0; f < target_frames; f++) {
        md_sndlog_frame = f;
        for (int i = 0; i < inject_count; i++) if (injects[i].frame == f) inject_call(&injects[i]);
        /* Zastosuj zdarzenia wejścia zaplanowane na tę klatkę */
        for (int i = 0; i < event_count; i++) {
            if (events[i].frame == f) {
                pad[events[i].btn] = events[i].down;
            }
        }
        md_pad1_set(pad[0], pad[1], pad[2], pad[3], pad[4], pad[5], pad[6], pad[7]);
        for (int i = 0; i < n_pokes; i++) {
            if (pokes[i].f != f) continue;
            if (pokes[i].sz == 1) md_write8(pokes[i].a, pokes[i].v);
            else if (pokes[i].sz == 2) md_write16(pokes[i].a, pokes[i].v);
            else md_write32(pokes[i].a, pokes[i].v);
            printf("[poke] f=%llu $%06X = $%X (%d B)\n", (unsigned long long)f, pokes[i].a, pokes[i].v, pokes[i].sz);
        }

        /* Czy zrzut na tej klatce? (przed krokiem – stan po poprzedniej klatce) */
        for (int i = 0; i < n_dumps; i++) {
            if (dump_at[i] == f) {
                /* mkdir -p przez cmd (backslashe!) */
                char cmd1[200];
                snprintf(cmd1, sizeof(cmd1), "cmd /c \"mkdir build\\port_dumps\\frame_%05llu 2>nul\"",
                         (unsigned long long)f);
                int rc1 = system(cmd1);
                char q[200];
                int ok68 = 0, okz = 0;
                snprintf(q, sizeof(q), "build/port_dumps/frame_%05llu/ram_68k.bin",
                         (unsigned long long)f);
                FILE *g = fopen(q, "wb");
                if (g) { fwrite(md.ram, 1, 0x10000, g); fclose(g); ok68 = 1; }
                snprintf(q, sizeof(q), "build/port_dumps/frame_%05llu/ram_z80.bin",
                         (unsigned long long)f);
                g = fopen(q, "wb");
                if (g) { fwrite(md.z80_ram, 1, 0x2000, g); fclose(g); okz = 1; }
                printf("[dump] frame %05llu: mkdir_rc=%d ram68=%s z80=%s\n",
                       (unsigned long long)f, rc1,
                       ok68 ? "OK" : "FAIL",
                       okz ? "OK" : "FAIL");
            }
        }

        /* Zasymuluj VBlank co klatkę: active display, potem VBlank interrupt */
        int left = CYCLES_PER_FRAME - 3420;   /* ok. 3420 cykli to okres VBlank */
        while (left > 0) {
            int done = run68k(left < CYCLES_PER_LINE ? left : CYCLES_PER_LINE);
            if (done <= 0) break;
            left -= done;
        }
        if (g_audio_on) md_audio_vblank();
        if (coop_vblank) {
            /* Model kooperacyjny: ustaw bit 7 statusu VDP (bez IRQ), potem
               wpychamy ramkę przerwania i wywołujemy handler ale TYLKO gdy
               gra jest już zainicjowana (SP w RAM, VINT włączony, interrupt
               mask poniżej 6). Inaczej to byłoby pisanie do ROM-u / vector table. */
            md.vdp.status |= 0x0080;
            md.frame_count++;
            uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
            uint32_t saved_sr = m68k_get_reg(NULL, M68K_REG_SR);
            int sp_in_ram = (sp >= 0xFF0000 && sp <= 0x1000000);
            int vint_on = (md.vdp.regs[1] & 0x20) != 0;
            int irq_mask = (saved_sr >> 8) & 7;
            if (sp_in_ram && vint_on && irq_mask < 6) {
                uint32_t saved_pc = m68k_get_reg(NULL, M68K_REG_PC);
                /* 68000 ramka: PC (long) + SR (word), 6 bajtów */
                sp -= 4;
                m68k_write_memory_32(sp, saved_pc);
                sp -= 2;
                m68k_write_memory_16(sp, saved_sr);
                m68k_set_reg(M68K_REG_SP, sp);
                /* Supervisor + IRQ level 6: bit 13 = S, bits 10-8 = 110 */
                m68k_set_reg(M68K_REG_SR, (saved_sr & 0xF8FF) | 0x2600);
                m68k_set_reg(M68K_REG_PC, vbl_handler_addr);
                /* Wykonuj aż RTE zdejmie ramkę i wróci do saved_pc. Maksymalnie
                   3500 cykli budżetu VBlank (jak w IRQ6 mode). */
                int vb_left = 3500;
                while (vb_left > 0) {
                    int done = run68k(200);
                    if (done <= 0) break;
                    vb_left -= done;
                    if (m68k_get_reg(NULL, M68K_REG_PC) == saved_pc) break;
                }
            }
            md.vdp.status &= ~0x0080;
        } else {
            md_vblank();  /* bit 7 status + IRQ6 jeśli włączone */
            /* ~3420 cykli w VBlank – gra odbiera IRQ i wraca */
            int vb_left = 3420;
            while (vb_left > 0) {
                int done = run68k(vb_left < CYCLES_PER_LINE ? vb_left : CYCLES_PER_LINE);
                if (done <= 0) break;
                vb_left -= done;
            }
            md_vblank_end();
        }
        if (shot_every > 0 && (f % (uint64_t)shot_every) == 0) {
            static uint8_t sidx[SCR_W * SCR_H];
            uint32_t spal[64];
            char sp[64];
            md_render_palette(spal);
            md_render_frame(sidx);
            snprintf(sp, sizeof sp, "build/shots/f%05llu.bmp", (unsigned long long)f);
            dump_bmp(sp, sidx, spal);
        }

        /* US_CHECK_RENDER=1 – porównaj szybki renderer z wzorcowym per klatkę */
        if (getenv("US_CHECK_RENDER")) {
            #define SCRW_R 320
            #define SCRH_R 224
            static uint8_t fast_idx[SCRW_R * SCRH_R];
            static uint8_t slow_idx[SCRW_R * SCRH_R];
            static uint64_t total_pix_tested = 0;
            static uint64_t total_pix_diff = 0;
            static int first_diff_frame = -1;
            md_render_frame(fast_idx);
            md_render_frame_slow(slow_idx);
            if (getenv("US_LUT1719"))          /* wzorcowy: plany surowe indeksy, sprite'y już przez LUT (64-66 zostają) */
                for (int i = 0; i < SCRW_R * SCRH_R; i++) if (slow_idx[i] < 64) slow_idx[i] = md_render_index_lut[slow_idx[i]];
            int diff_this_frame = 0;
            for (int i = 0; i < SCRW_R * SCRH_R; i++) {
                if (fast_idx[i] != slow_idx[i]) {
                    if (diff_this_frame < 3 && first_diff_frame == -1) {
                        printf("[checkrender] klatka %llu px=%d (%d,%d): "
                               "fast=%d slow=%d\n",
                               (unsigned long long)f, i,
                               i % SCRW_R, i / SCRW_R,
                               fast_idx[i], slow_idx[i]);
                    }
                    diff_this_frame++;
                    total_pix_diff++;
                }
                total_pix_tested++;
            }
            if (diff_this_frame > 0 && first_diff_frame == -1) first_diff_frame = (int)f;
            if ((f + 1) % 50 == 0 || f + 1 == target_frames) {
                printf("[checkrender] klatek %llu  roznic %llu/%llu  (%.4f%%)  pierwsza_klatka=%d\n",
                       (unsigned long long)(f + 1),
                       (unsigned long long)total_pix_diff,
                       (unsigned long long)total_pix_tested,
                       (double)total_pix_diff * 100.0 / total_pix_tested,
                       first_diff_frame);
            }
        }

        if ((f + 1) % 10 == 0 || f + 1 == target_frames) {
            uint32_t game_frame = md_read32(0xFF2EF8);
            printf("[frame %4llu] PC=$%06X  SR=$%04X  gra VBlank-cnt=%u  "
                   "VDP[1]=$%02X  unhandled rd/wr=%llu/%llu\n",
                   (unsigned long long)(f + 1),
                   m68k_get_reg(NULL, M68K_REG_PC),
                   (unsigned)m68k_get_reg(NULL, M68K_REG_SR),
                   game_frame,
                   md.vdp.regs[1],
                   (unsigned long long)md.unhandled_reads,
                   (unsigned long long)md.unhandled_writes);
        }
    }

    { extern uint32_t md_dma_fills; printf("[dma] wypełnienia VRAM: %u\n", (unsigned)md_dma_fills); }
    printf("[end] VDP regs:");
    for (int i = 0; i < 24; i++) printf(" %02X", md.vdp.regs[i]);
    printf("\n");
    if (g_audio_on) {
        md_audio_wav_close();
        printf("[audio] Z80 instrukcji=%u zapisów YM=%u PSG=%u próbek=%u (%.1f s) szczyt=%d\n",
               md_audio_z80_insns, md_audio_ym_writes, md_audio_psg_writes, md_audio_ym_samples,
               md_audio_ym_samples / 52781.0, md_audio_peak);
        printf("[audio] DAC: zapisów $2A=%u, $2B=%02X\n", md_audio_dac_writes, md_audio_dac_enable);
        md_audio_prof_dump();
    }

    /* Diagnostyka pamięci graficznej */
    int nonzero_vram = 0, nonzero_cram = 0;
    for (int i = 0; i < 0x10000; i++) if (md.vdp.vram[i]) nonzero_vram++;
    for (int i = 0; i < 0x80; i++)    if (md.vdp.cram[i]) nonzero_cram++;
    printf("[vdp] VRAM niezerowych bajtow: %d / 65536  (%.1f%%)\n",
           nonzero_vram, nonzero_vram * 100.0 / 65536);
    printf("[vdp] CRAM niezerowych bajtow: %d / 128\n", nonzero_cram);
    printf("[vdp] CRAM (16 pierwszych kolorow): ");
    for (int i = 0; i < 16; i++) {
        uint16_t c = ((uint16_t)md.vdp.cram[i*2] << 8) | md.vdp.cram[i*2+1];
        printf("%04X ", c);
    }
    printf("\n");
    /* Pokaż początek nametable A */
    uint32_t nta = ((uint32_t)(md.vdp.regs[2] & 0x38)) << 10;
    printf("[vdp] Nametable A @ $%X: ", nta);
    for (int i = 0; i < 8; i++) {
        uint16_t e = ((uint16_t)md.vdp.vram[nta + i*2] << 8) | md.vdp.vram[nta + i*2 + 1];
        printf("%04X ", e);
    }
    printf("\n");

    /* Dump klatki do BMP – ośmiesza wariant headless, ale pozwala zobaczyć co widzi gra. */
    static uint8_t indexed[SCR_W * SCR_H];
    uint32_t palette[64];
    md_render_palette(palette);
    md_render_frame(indexed);
    const char *bmp_path = "build/frame.bmp";
    if (dump_bmp(bmp_path, indexed, palette) == 0) {
        printf("[bmp] zapisano %s\n", bmp_path);
    } else {
        printf("[bmp] FAIL zapisu %s\n", bmp_path);
    }

    return 0;
}
