/* Urban Strike – wersja Amigi (faza 3.1, nocna sesja 2026-11-29).
 *
 * MVP przez Musashi. 8-bit CLUT odłożony (WinUAE P96 bug: LoadRGB32 nie
 * wprowadza kolorów na CustomScreen 8-bit). Zostaje ARGB fallback (działa
 * stabilnie, Logo EA + menu widoczne) + optymalizacja Musashi.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>

#include <exec/types.h>
#include <exec/libraries.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <graphics/gfxbase.h>
#include <graphics/rastport.h>
#include <devices/timer.h>
#include <libraries/lowlevel.h>
#include <workbench/startup.h>

#include <devices/timer.h>
#include <proto/timer.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#include <proto/lowlevel.h>
#include <proto/cybergraphics.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/Picasso96.h>
#include <libraries/Picasso96.h>

#include "m68k.h"
#include "../../md/md.h"

#define SCR_W 320
#define SCR_H 224

/* bebbo gcc / libnix: __stack + __stkinit – 400 KB stosu z zapasem */
unsigned long __stack = 400000;
extern void __stkinit(void);
void (*const amiga_stackSwap)(void) = __stkinit;

/* --- Musashi callbacks → md/ --------------------------------------------- */
unsigned int m68k_read_memory_8(unsigned int a)   { return md_read8(a); }
unsigned int m68k_read_memory_16(unsigned int a)  { return md_read16(a); }
unsigned int m68k_read_memory_32(unsigned int a)  { return md_read32(a); }
unsigned int m68k_read_disassembler_8(unsigned int a)  { return md_read8(a); }
unsigned int m68k_read_disassembler_16(unsigned int a) { return md_read16(a); }
unsigned int m68k_read_disassembler_32(unsigned int a) { return md_read32(a); }
void m68k_write_memory_8(unsigned int a, unsigned int v)  { md_write8(a, v); }
void m68k_write_memory_16(unsigned int a, unsigned int v) { md_write16(a, v); }
void m68k_write_memory_32(unsigned int a, unsigned int v) { md_write32(a, v); }
int  m68k_irq_ack(int level) { (void)level; return M68K_INT_ACK_AUTOVECTOR; }

/* --- Log diagnostyczny do pliku RAM:urbanstrike.log ---------------------- */
static FILE *g_log = NULL;
static void dlog(const char *fmt, ...)
{
    if (!g_log) g_log = fopen("RAM:urbanstrike.log", "w");
    if (!g_log) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fflush(g_log);
}

/* --- Pamięć: ROM na stosie 2 MB, Musashi i md/ w statyce ----------------- */
static uint8_t rom[0x200000];
static size_t  rom_size = 0;

static int load_rom(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("[rom] nie otwarto %s\n", path); return 1; }
    rom_size = fread(rom, 1, sizeof(rom), f);
    fclose(f);
    printf("[rom] wczytano %u B z %s\n", (unsigned)rom_size, path);
    return 0;
}

struct IntuitionBase *IntuitionBase;
struct GfxBase       *GfxBase;
struct Library       *CyberGfxBase;
struct Library       *LowLevelBase;
struct Device        *TimerBase;

static struct MsgPort *timer_port = NULL;
static struct timerequest *timer_req = NULL;

static int open_libs(void)
{
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    if (!IntuitionBase) return 1;
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    if (!GfxBase) return 1;
    CyberGfxBase = OpenLibrary("cybergraphics.library", 40);
    if (!CyberGfxBase) return 1;
    LowLevelBase = OpenLibrary("lowlevel.library", 40);
    timer_port = CreateMsgPort();
    if (!timer_port) return 1;
    timer_req = (struct timerequest *)CreateIORequest(timer_port, sizeof(*timer_req));
    if (!timer_req) return 1;
    if (OpenDevice("timer.device", UNIT_VBLANK, (struct IORequest *)timer_req, 0) != 0) return 1;
    TimerBase = timer_req->tr_node.io_Device;
    return 0;
}

static void close_libs(void)
{
    if (TimerBase) CloseDevice((struct IORequest *)timer_req);
    if (timer_req) DeleteIORequest((struct IORequest *)timer_req);
    if (timer_port) DeleteMsgPort(timer_port);
    if (LowLevelBase) CloseLibrary(LowLevelBase);
    if (CyberGfxBase) CloseLibrary(CyberGfxBase);
    if (GfxBase) CloseLibrary((struct Library *)GfxBase);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
}

/* --- Pętla klatki: PAL MD = 50 Hz = 20 ms ------------------------------- */
#define CYCLES_PER_FRAME 153409
#define CYCLES_VBLANK    3420

static void timer_wait_us(ULONG delta_us)
{
    timer_req->tr_node.io_Command = TR_ADDREQUEST;
    timer_req->tr_time.tv_secs = delta_us / 1000000;
    timer_req->tr_time.tv_micro = delta_us % 1000000;
    DoIO((struct IORequest *)timer_req);
}

int main(int argc, char **argv)
{
    const char *rom_path = "PROGDIR:urbanstrike.md";
    int window_scale = 2;   /* 640x448 – scale=1 nie dało zysku na pomiarach */

    if (argc >= 2 && argv[1] && argv[1][0] != '?') rom_path = argv[1];

    printf("Urban Strike - port Amigi (noc 2026-11-29)\n");
    dlog("[boot] Urban Strike start\n");

    if (open_libs()) { close_libs(); return 20; }
    dlog("[boot] libs OK\n");
    if (load_rom(rom_path)) { close_libs(); return 20; }
    dlog("[boot] rom %u B\n", (unsigned)rom_size);

    /* Próba 8-bit CLUT p96OpenScreenTags (AmiWargus), fallback ARGB okno */
    struct Screen *screen = NULL;
    struct Window *win = NULL;
    int use_clut = 0;
    static ULONG loadrgb_cmd[2 + 64 * 3 + 2];

    struct Library *P96Base = OpenLibrary("Picasso96API.library", 2);
    dlog("[gfx] Picasso96API.library -> %p\n", P96Base);
    if (P96Base) {
        ULONG modeID = p96BestModeIDTags(
            P96BIDTAG_NominalWidth,  SCR_W,
            P96BIDTAG_NominalHeight, SCR_H,
            P96BIDTAG_Depth,         8,
            TAG_DONE);
        dlog("[gfx] p96BestModeIDTags 320x224x8 -> $%lx\n", (unsigned long)modeID);
        if (modeID != INVALID_ID) {
            screen = p96OpenScreenTags(
                P96SA_DisplayID, modeID,
                P96SA_Width,     SCR_W,
                P96SA_Height,    SCR_H,
                P96SA_Depth,     8,
                P96SA_Quiet,     TRUE,
                P96SA_ShowTitle, FALSE,
                P96SA_Title,     (ULONG)"Urban Strike",
                TAG_DONE);
            dlog("[gfx] p96OpenScreenTags -> %p\n", screen);
        }
    }
    if (screen) {
        use_clut = 1;
        win = OpenWindowTags(NULL,
            WA_CustomScreen, (ULONG)screen,
            WA_Left, 0, WA_Top, 0,
            WA_Width, SCR_W, WA_Height, SCR_H,
            WA_Backdrop, TRUE, WA_Borderless, TRUE,
            WA_Activate, TRUE, WA_RMBTrap, TRUE,
            WA_IDCMP, IDCMP_RAWKEY | IDCMP_CLOSEWINDOW,
            TAG_DONE);
        dlog("[gfx] 8-bit CLUT okno na p96 screen -> %p\n", win);
    }
    if (!win) {
        struct Screen *pubscreen = LockPubScreen(NULL);
        if (!pubscreen) { printf("brak Workbench\n"); close_libs(); return 20; }
        win = OpenWindowTags(NULL,
            WA_Title,       (ULONG)"Urban Strike (ARGB)",
            WA_InnerWidth,  SCR_W * window_scale,
            WA_InnerHeight, SCR_H * window_scale,
            WA_DragBar,     TRUE,
            WA_DepthGadget, TRUE,
            WA_CloseGadget, TRUE,
            WA_SizeGadget,  FALSE,
            WA_Activate,    TRUE,
            WA_PubScreen,   (ULONG)pubscreen,
            WA_IDCMP,       IDCMP_CLOSEWINDOW | IDCMP_RAWKEY | IDCMP_REFRESHWINDOW,
            TAG_DONE);
        UnlockPubScreen(NULL, pubscreen);
        if (!win) { printf("nie otwarto okna\n"); close_libs(); return 20; }
        dlog("[gfx] ARGB okno na Workbench (fallback)\n");
    }

    static uint8_t  indexed[SCR_W * SCR_H];
    static ULONG    rgb[SCR_W * SCR_H];
    static ULONG    palette[64];

    md_init(rom, rom_size);
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_set_int_ack_callback(m68k_irq_ack);
    m68k_pulse_reset();

    uint8_t pad_state[8] = {0};
    int running = 1;
    ULONG frame = 0;
    const ULONG frame_us = 20000;
    ULONG fps_last_tick_s = 0, fps_last_tick_us = 0;
    ULONG fps_frames = 0;

    while (running) {
        struct IntuiMessage *msg;
        while ((msg = (struct IntuiMessage *)GetMsg(win->UserPort))) {
            ULONG cls = msg->Class;
            UWORD code = msg->Code;
            ReplyMsg((struct Message *)msg);
            if (cls == IDCMP_CLOSEWINDOW) running = 0;
            if (cls == IDCMP_RAWKEY) {
                int down = !(code & 0x80);
                int sc = code & 0x7F;
                switch (sc) {
                case 0x4C: pad_state[0] = down; break;
                case 0x4D: pad_state[1] = down; break;
                case 0x4F: pad_state[2] = down; break;
                case 0x4E: pad_state[3] = down; break;
                case 0x31: pad_state[4] = down; break;
                case 0x32: pad_state[5] = down; break;
                case 0x33: pad_state[6] = down; break;
                case 0x19: pad_state[7] = down; break;
                case 0x45: running = 0; break;
                }
            }
        }
        if (SetSignal(0L, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) running = 0;

        md_pad1_set(pad_state[0], pad_state[1], pad_state[2], pad_state[3],
                    pad_state[4], pad_state[5], pad_state[6], pad_state[7]);

        /* Pomiar czasu per etap klatki (tylko co 16. klatkę, żeby nie zakłócać) */
        struct EClockVal t0, t1, t2, t3, t4, t5;
        int measure = ((frame & 0xF) == 0);

        if (measure) ReadEClock(&t0);
        int left = CYCLES_PER_FRAME - CYCLES_VBLANK;
        while (left > 0) { int d = m68k_execute(left); if (d <= 0) break; left -= d; }
        md_vblank();
        left = CYCLES_VBLANK;
        while (left > 0) { int d = m68k_execute(left); if (d <= 0) break; left -= d; }
        md_vblank_end();
        if (measure) ReadEClock(&t1);

        md_render_palette(palette);
        if (measure) ReadEClock(&t2);
        md_render_frame(indexed);
        if (measure) ReadEClock(&t3);
        if (!use_clut) {
            int i; int n = SCR_W * SCR_H;
            for (i = 0; i < n; i++) rgb[i] = palette[indexed[i] & 0x3F];
        }
        if (measure) ReadEClock(&t4);
        if (use_clut) {
            /* 8-bit CLUT: LoadRGB32 paletę 64 kolorów (0-63),
             * ale kolory 17-19 zjada wskaźnik myszy Intuition.
             * Rozwiązanie: piksele 17/18/19 w buforze zamieniamy na 16 (najbliższy),
             * Intuition zostawia 17-19 w palecie dla myszy. */
            loadrgb_cmd[0] = (17UL << 16) | 0;       /* pierwsze 17 kolorów 0-16 */
            int i, w = 1;
            for (i = 0; i < 17; i++) {
                ULONG c = palette[i];
                loadrgb_cmd[w++] = ((c >> 16) & 0xFF) * 0x01010101UL;
                loadrgb_cmd[w++] = ((c >>  8) & 0xFF) * 0x01010101UL;
                loadrgb_cmd[w++] = ( c        & 0xFF) * 0x01010101UL;
            }
            loadrgb_cmd[w++] = (44UL << 16) | 20;    /* 20..63 (ominięte 17-19) */
            for (i = 20; i < 64; i++) {
                ULONG c = palette[i];
                loadrgb_cmd[w++] = ((c >> 16) & 0xFF) * 0x01010101UL;
                loadrgb_cmd[w++] = ((c >>  8) & 0xFF) * 0x01010101UL;
                loadrgb_cmd[w++] = ( c        & 0xFF) * 0x01010101UL;
            }
            loadrgb_cmd[w++] = 0;
            LoadRGB32(&screen->ViewPort, loadrgb_cmd);
            /* Zamień piksele 17/18/19 na 16 (pomimo utraty 3 kolorów gry) */
            {
                uint8_t *p = indexed;
                int n = SCR_W * SCR_H;
                int k;
                for (k = 0; k < n; k++) {
                    uint8_t v = p[k];
                    if (v == 17 || v == 18 || v == 19) p[k] = 16;
                }
            }
            WriteChunkyPixels(win->RPort, 0, 0,
                              SCR_W - 1, SCR_H - 1,
                              indexed, SCR_W);
        } else {
            WritePixelArray(rgb, 0, 0, SCR_W * 4,
                            win->RPort,
                            win->BorderLeft, win->BorderTop,
                            SCR_W, SCR_H,
                            2 /* RECTFMT_ARGB */);
        }
        if (measure) ReadEClock(&t5);

        static ULONG sum_m68k = 0, sum_pal = 0, sum_render = 0, sum_conv = 0, sum_blit = 0;
        static int sum_n = 0;
        if (measure) {
            sum_m68k   += t1.ev_lo - t0.ev_lo;
            sum_pal    += t2.ev_lo - t1.ev_lo;
            sum_render += t3.ev_lo - t2.ev_lo;
            sum_conv   += t4.ev_lo - t3.ev_lo;
            sum_blit   += t5.ev_lo - t4.ev_lo;
            sum_n++;
        }

        /* NIE czekamy na next_tick – gra chodzi tak szybko jak może.
         * Musashi na 68060 to zazwyczaj 8-15 fps, więc czekanie 20 ms
         * nie ma sensu – nie zdążymy. */

        frame++;
        fps_frames++;
        if ((frame & 0x1F) == 0) {    /* co 32 klatki */
            /* Pomiar fps przez ReadEClock (mikrosekundowy timer Amigi) */
            struct EClockVal ev;
            ULONG eclock_freq = ReadEClock(&ev);
            if (fps_last_tick_s == 0 && fps_last_tick_us == 0) {
                fps_last_tick_s = ev.ev_hi;
                fps_last_tick_us = ev.ev_lo;
            } else {
                /* delta w sekundach (eclock_freq ~709379 na sekundę) */
                ULONG delta_lo = ev.ev_lo - fps_last_tick_us;
                /* uproszczenie: tylko dolny long, do 32 klatek wystarczy */
                ULONG fps_x100 = (fps_frames * eclock_freq * 100) / (delta_lo > 0 ? delta_lo : 1);
                /* Podział czasu klatki w µs = tiki * 1.41 (ECLOCK ~709379 Hz na PAL) */
                char title[220];
                if (sum_n > 0) {
                    ULONG avg_m68k   = (sum_m68k   * 100) / sum_n;
                    ULONG avg_render = (sum_render * 100) / sum_n;
                    ULONG avg_conv   = (sum_conv   * 100) / sum_n;
                    ULONG avg_blit   = (sum_blit   * 100) / sum_n;
                    snprintf(title, sizeof(title),
                        "US fps=%lu.%02lu  M68K=%lu Rend=%lu Conv=%lu Blit=%lu (ticki)",
                        (unsigned long)(fps_x100 / 100),
                        (unsigned long)(fps_x100 % 100),
                        (unsigned long)(avg_m68k / 100),
                        (unsigned long)(avg_render / 100),
                        (unsigned long)(avg_conv / 100),
                        (unsigned long)(avg_blit / 100));
                    dlog("[podzial] frame=%lu fps=%lu.%02lu M68K=%lu R=%lu C=%lu B=%lu ticki\n",
                        (unsigned long)frame,
                        (unsigned long)(fps_x100 / 100), (unsigned long)(fps_x100 % 100),
                        (unsigned long)(avg_m68k / 100), (unsigned long)(avg_render / 100),
                        (unsigned long)(avg_conv / 100), (unsigned long)(avg_blit / 100));
                    sum_m68k = sum_pal = sum_render = sum_conv = sum_blit = 0;
                    sum_n = 0;
                } else {
                    snprintf(title, sizeof(title),
                        "Urban Strike - klatka %lu  fps=%lu.%02lu",
                        (unsigned long)frame,
                        (unsigned long)(fps_x100 / 100),
                        (unsigned long)(fps_x100 % 100));
                }
                SetWindowTitles(win, title, (STRPTR)-1);
                fps_last_tick_s = ev.ev_hi;
                fps_last_tick_us = ev.ev_lo;
                fps_frames = 0;
            }
        }
    }

    if (g_log) fclose(g_log);
    if (win) CloseWindow(win);
    if (screen) {
        if (P96Base) p96CloseScreen(screen);
        else         CloseScreen(screen);
    }
    if (P96Base) CloseLibrary(P96Base);
    close_libs();
    return 0;
}
