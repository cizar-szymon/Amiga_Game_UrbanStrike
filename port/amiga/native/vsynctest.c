/* vsynctest – jak zachowuje się ChangeScreenBuffer na ekranie RTG (Warp)?
 *
 * Ekran intuition OpenScreenTags z trybem P96 320x240x8 (jak gra), dwa
 * ScreenBuffery. Cztery wzorce po 60 zamian, dla każdego: Hz zamian, średni
 * i maks. czas wywołania ChangeScreenBuffer i czekania na dbi_DispMessage:
 *   A) zamiana + czekanie na DispMessage
 *   B) A + 3 ms pracy (jak tykacz gry: kopia klatki)
 *   C) sama zamiana (wiadomości tylko odbierane)
 *   D) C + 3 ms pracy
 *   E) zamiana, praca 3 ms, czekanie na SafeMessage przed rysowaniem
 */
#include <exec/exec.h>
#include <devices/timer.h>
#include <graphics/gfx.h>
#include <intuition/screens.h>
#include <intuition/intuition.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>
#include <libraries/Picasso96.h>
#include <stdio.h>

struct Library *P96Base = NULL;
struct Device  *TimerBase = NULL;
static struct timerequest *g_tr;

static ULONG us_between(struct EClockVal *a, struct EClockVal *b)
{
    return (b->ev_lo - a->ev_lo) * 1000UL / 709UL;
}

static void busy_us(ULONG us)
{
    struct EClockVal a, b;
    ReadEClock(&a);
    do ReadEClock(&b); while (us_between(&a, &b) < us);
}

static int wait_port(struct MsgPort *mp, ULONG timeout_us)
{
    struct EClockVal a, b;
    ReadEClock(&a);
    for (;;) {
        if (GetMsg(mp)) return 1;
        ReadEClock(&b);
        if (us_between(&a, &b) > timeout_us) return 0;
    }
}

int main(int argc, char **argv)
{
    /* jeden wzorzec na uruchomienie: argument A..E; wynik do RAM:vsync_X.txt */
    int only = (argc > 1) ? (argv[1][0] - 'A') : -1;
    if (only < 0 || only > 4) { printf("podaj wzorzec A..E\n"); return 5; }
    char outname[32];
    snprintf(outname, sizeof outname, "RAM:vsync_%c.txt", 'A' + only);
    FILE *out = fopen(outname, "w");
    if (!out) return 20;
    struct MsgPort *port = CreateMsgPort();
    g_tr = port ? (struct timerequest *)CreateIORequest(port, sizeof *g_tr) : NULL;
    if (!g_tr || OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *)g_tr, 0)) {
        printf("timer.device FAIL\n"); return 20;
    }
    TimerBase = g_tr->tr_node.io_Device;
    P96Base = OpenLibrary("Picasso96API.library", 2);
    if (!P96Base) { printf("Picasso96API.library FAIL\n"); return 20; }
    ULONG mode = p96BestModeIDTags(P96BIDTAG_NominalWidth, 320, P96BIDTAG_NominalHeight, 240,
                                   P96BIDTAG_Depth, 8, TAG_DONE);
    struct Screen *s = OpenScreenTags(NULL, SA_DisplayID, mode, SA_Width, 320, SA_Height, 240,
                                      SA_Depth, 8, SA_Quiet, TRUE, SA_ShowTitle, FALSE,
                                      SA_Type, CUSTOMSCREEN, TAG_DONE);
    if (!s) { printf("OpenScreenTags FAIL\n"); return 20; }
    struct MsgPort *dport = CreateMsgPort(), *sport = CreateMsgPort();
    struct ScreenBuffer *sb[2];
    sb[0] = AllocScreenBuffer(s, NULL, SB_SCREEN_BITMAP);
    sb[1] = AllocScreenBuffer(s, NULL, SB_COPY_BITMAP);
    if (!sb[0] || !sb[1] || !dport || !sport) { printf("AllocScreenBuffer FAIL\n"); return 20; }
    for (int i = 0; i < 2; i++) sb[i]->sb_DBufInfo->dbi_DispMessage.mn_ReplyPort = dport;

    static const char *names[5] = {
        "A zamiana + czekanie na Disp", "B A + 3 ms pracy", "C sama zamiana",
        "D C + 3 ms pracy", "E zamiana + 3 ms + czekanie na Safe" };
    int cur = 1;
    fprintf(out, "start %s\n", names[only]); fflush(out);
    for (int pat = only; pat <= only; pat++) {
        for (int i = 0; i < 2; i++)
            sb[i]->sb_DBufInfo->dbi_SafeMessage.mn_ReplyPort = (pat == 4) ? sport : NULL;
        ULONG call_sum = 0, call_max = 0, wait_sum = 0, wait_max = 0, to = 0, fails = 0;
        struct EClockVal a, b, t0, t1, t2;
        int safe_pending = 0;
        for (int i = 0; i < 61; i++) {
            if (i == 1) ReadEClock(&a);
            if (pat == 4 && safe_pending) { if (!wait_port(sport, 100000)) to++; safe_pending = 0; }
            ReadEClock(&t0);
            if (!ChangeScreenBuffer(s, sb[cur])) { fails++; continue; }
            ReadEClock(&t1);
            if (pat == 0 || pat == 1) { if (!wait_port(dport, 100000)) to++; }
            else while (GetMsg(dport)) ;
            if (pat == 4) safe_pending = 1;
            ReadEClock(&t2);
            if (i > 0) {
                ULONG c = us_between(&t0, &t1), w = us_between(&t1, &t2);
                call_sum += c; if (c > call_max) call_max = c;
                wait_sum += w; if (w > wait_max) wait_max = w;
            }
            cur ^= 1;
            if (pat == 1 || pat == 3 || pat == 4) busy_us(3000);
        }
        ReadEClock(&b);
        ULONG us = us_between(&a, &b);
        fprintf(out, "%-36s %lu.%lu Hz | ChangeScreenBuffer %lu/%lu us | czekanie %lu/%lu us | limit czasu %lu, błędów %lu\n",
               names[pat], (unsigned long)(60000000UL / us), (unsigned long)((600000000UL / us) % 10),
               (unsigned long)(call_sum / 60), (unsigned long)call_max,
               (unsigned long)(wait_sum / 60), (unsigned long)wait_max, (unsigned long)to, (unsigned long)fails);
        busy_us(100000);
        while (GetMsg(dport)) ;
        while (GetMsg(sport)) ;
    }
    if (cur == 0) { ChangeScreenBuffer(s, sb[0]); wait_port(dport, 100000); }
    busy_us(50000);
    while (GetMsg(dport)) ;
    while (GetMsg(sport)) ;
    FreeScreenBuffer(s, sb[1]);
    FreeScreenBuffer(s, sb[0]);
    CloseScreen(s);
    DeleteMsgPort(dport); DeleteMsgPort(sport);
    CloseLibrary(P96Base);
    CloseDevice((struct IORequest *)g_tr);
    DeleteIORequest((struct IORequest *)g_tr);
    DeleteMsgPort(port);
    fprintf(out, "koniec\n");
    fclose(out);
    return 0;
}
