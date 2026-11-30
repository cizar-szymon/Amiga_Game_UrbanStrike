/* Urban Strike – PC z SDL2 (faza 2.1c).
 *
 * Okno 640×448 (2×), tekstura 320×224, obraz z md_render_frame + paleta.
 * Pętla klatki 50 Hz PAL, Musashi wykonuje cykle, md_vblank co klatkę.
 * Klawisze: strzałki + Z/X/C + P (Start) + Esc.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <SDL.h>
#include "m68k.h"
#include "../../md/md.h"

#define ROM_MAX 0x200000u
#define SCR_W 320
#define SCR_H 224
#define SCALE 2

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

/* Mega Drive PAL: 50 Hz, 7.67 MHz → ~153 409 cykli na klatkę */
#define CYCLES_PER_FRAME 153409
/* Zakładamy, że VBlank zajmuje ostatnie ~3420 cykli klatki */
#define CYCLES_VBLANK    3420
#define CYCLES_ACTIVE    (CYCLES_PER_FRAME - CYCLES_VBLANK)

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <rom.md>\n", argv[0]);
        return 2;
    }
    if (load_rom(argv[1])) return 1;

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) < 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window *win = SDL_CreateWindow("Urban Strike (PC port, faza 2.1c)",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        SCR_W * SCALE, SCR_H * SCALE, SDL_WINDOW_SHOWN);
    if (!win) { fprintf(stderr, "window: %s\n", SDL_GetError()); return 1; }
    SDL_Renderer *rend = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!rend) { fprintf(stderr, "renderer: %s\n", SDL_GetError()); return 1; }
    SDL_Texture *tex = SDL_CreateTexture(rend, SDL_PIXELFORMAT_ARGB8888,
                                         SDL_TEXTUREACCESS_STREAMING, SCR_W, SCR_H);

    md_init(rom, rom_size);
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_set_int_ack_callback(m68k_irq_ack);
    m68k_pulse_reset();

    static uint8_t  indexed[SCR_W * SCR_H];
    static uint32_t rgb[SCR_W * SCR_H];
    uint32_t palette[64];

    int running = 1;
    uint32_t next_tick = SDL_GetTicks();
    const uint32_t frame_ms = 20;  /* 50 Hz */

    uint64_t frame = 0;
    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = 0;
            if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_ESCAPE) running = 0;
        }
        /* Stan klawiszy */
        const uint8_t *keys = SDL_GetKeyboardState(NULL);
        md_pad1_set(keys[SDL_SCANCODE_UP], keys[SDL_SCANCODE_DOWN],
                    keys[SDL_SCANCODE_LEFT], keys[SDL_SCANCODE_RIGHT],
                    keys[SDL_SCANCODE_Z], keys[SDL_SCANCODE_X],
                    keys[SDL_SCANCODE_C], keys[SDL_SCANCODE_P]);

        /* 1 klatka CPU: aktywna część + VBlank */
        int left = CYCLES_ACTIVE;
        while (left > 0) { int d = m68k_execute(left); if (d <= 0) break; left -= d; }
        md_vblank();
        left = CYCLES_VBLANK;
        while (left > 0) { int d = m68k_execute(left); if (d <= 0) break; left -= d; }
        md_vblank_end();

        /* Render do bufora indeksów + konwersja przez paletę do ARGB */
        md_render_palette(palette);
        md_render_frame(indexed);
        for (int i = 0; i < SCR_W * SCR_H; i++) rgb[i] = palette[indexed[i] & 0x3F];
        SDL_UpdateTexture(tex, NULL, rgb, SCR_W * sizeof(uint32_t));
        SDL_RenderClear(rend);
        SDL_RenderCopy(rend, tex, NULL, NULL);
        SDL_RenderPresent(rend);

        /* Czekaj do następnej klatki */
        next_tick += frame_ms;
        int32_t sleep = (int32_t)(next_tick - SDL_GetTicks());
        if (sleep > 0 && sleep < 100) SDL_Delay(sleep);
        else next_tick = SDL_GetTicks();   /* opóźnienie – resynchronizuj */

        frame++;
        if (frame % 50 == 0) {
            char title[160];
            snprintf(title, sizeof(title),
                "Urban Strike – klatka %llu  PC=$%06X  gra_VBlank=%u  VDP1=$%02X",
                (unsigned long long)frame,
                m68k_get_reg(NULL, M68K_REG_PC),
                md_read32(0xFF2EF8),
                md.vdp.regs[1]);
            SDL_SetWindowTitle(win, title);
        }
    }

    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(rend);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
