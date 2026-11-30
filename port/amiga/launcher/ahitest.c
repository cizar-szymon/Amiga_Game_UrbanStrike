/* ahitest – czy ahi.device (jednostka 0) oddaje bufory CMD_WRITE?
 * Wysyła 0,5 s tonu 440 Hz (8-bit stereo, 22030 Hz), czeka na odpowiedź
 * najwyżej 3 s, wypisuje czas. Dwie próby: bez ahir_Link i z ahir_Link. */
#include <exec/exec.h>
#include <devices/ahi.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <stdio.h>
#include <string.h>

#define RATE 22030
#define N (RATE / 2)

int main(void)
{
    struct MsgPort *port = CreateMsgPort();
    struct AHIRequest *r = port ? (struct AHIRequest *)CreateIORequest(port, sizeof(struct AHIRequest)) : NULL;
    BYTE *buf = AllocMem(N * 2, MEMF_PUBLIC | MEMF_CLEAR);
    if (!r || !buf) { printf("brak pamieci\n"); return 20; }
    for (int i = 0; i < N; i++) {                   /* prostokąt 440 Hz, cicho */
        BYTE v = ((i * 440 * 2 / RATE) & 1) ? 40 : -40;
        buf[2 * i] = v; buf[2 * i + 1] = v;
    }
    r->ahir_Version = 4;
    BYTE err = OpenDevice((STRPTR)AHINAME, AHI_DEFAULT_UNIT, (struct IORequest *)r, 0);
    if (err) { printf("OpenDevice ahi.device: blad %d\n", err); return 20; }
    printf("ahi.device otwarte (jednostka 0)\n");
    for (int t = 0; t < 2; t++) {
        r->ahir_Std.io_Command = CMD_WRITE;
        r->ahir_Std.io_Data = buf;
        r->ahir_Std.io_Length = N * 2;
        r->ahir_Std.io_Offset = 0;
        r->ahir_Type = AHIST_S8S;
        r->ahir_Frequency = RATE;
        r->ahir_Volume = 0x10000;
        r->ahir_Position = 0x8000;
        r->ahir_Link = NULL;
        SendIO((struct IORequest *)r);
        int waited = 0;
        while (!CheckIO((struct IORequest *)r) && waited < 150) { Delay(1); waited++; }
        if (CheckIO((struct IORequest *)r)) {
            WaitIO((struct IORequest *)r);
            printf("proba %d: oddany po %d ms, io_Error %d, io_Actual %ld\n", t + 1, waited * 20,
                   r->ahir_Std.io_Error, (long)r->ahir_Std.io_Actual);
        } else {
            printf("proba %d: BRAK odpowiedzi w 3 s – AbortIO\n", t + 1);
            AbortIO((struct IORequest *)r); WaitIO((struct IORequest *)r);
        }
    }
    /* Próba 3: schemat gry – 3 żądania po 20 ms połączone ahir_Link, uzupełniane przez 2 s */
    {
        struct AHIRequest *q[3]; BYTE *qb[3]; int busy[3] = {0, 0, 0};
        struct AHIRequest *last = NULL;
        int done = 0;
        for (int b = 0; b < 3; b++) {
            q[b] = (struct AHIRequest *)CreateIORequest(port, sizeof(struct AHIRequest));
            *q[b] = *r;
            q[b]->ahir_Std.io_Message.mn_ReplyPort = port;
            qb[b] = AllocMem(880, MEMF_PUBLIC | MEMF_CLEAR);
            for (int i = 0; i < 440; i++) { BYTE v = ((i / 25) & 1) ? 30 : -30; qb[b][2*i] = v; qb[b][2*i+1] = v; }
        }
        for (int t = 0; t < 100; t++) {
            struct Message *m;
            while ((m = GetMsg(port))) for (int b = 0; b < 3; b++) if ((struct Message *)q[b] == m) { busy[b] = 0; done++; }
            for (int b = 0; b < 3; b++) {
                if (busy[b]) continue;
                q[b]->ahir_Std.io_Command = CMD_WRITE; q[b]->ahir_Std.io_Data = qb[b];
                q[b]->ahir_Std.io_Length = 880; q[b]->ahir_Std.io_Offset = 0;
                q[b]->ahir_Type = AHIST_S8S; q[b]->ahir_Frequency = RATE;
                q[b]->ahir_Volume = 0x10000; q[b]->ahir_Position = 0x8000; q[b]->ahir_Link = last;
                SendIO((struct IORequest *)q[b]); last = q[b]; busy[b] = 1;
            }
            Delay(1);
        }
        printf("proba 3 (3 x 20 ms z ahir_Link, 2 s): oddanych %d (oczekiwane ok. 100)\n", done);
        for (int b = 0; b < 3; b++) {
            if (busy[b]) { AbortIO((struct IORequest *)q[b]); WaitIO((struct IORequest *)q[b]); }
            DeleteIORequest((struct IORequest *)q[b]); FreeMem(qb[b], 880);
        }
    }
    CloseDevice((struct IORequest *)r);
    DeleteIORequest((struct IORequest *)r);
    FreeMem(buf, N * 2);
    DeleteMsgPort(port);
    return 0;
}
