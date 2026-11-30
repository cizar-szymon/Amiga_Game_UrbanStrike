/* paulatest – ton testowy 1 kHz przez Paulę, 3 s na każdy sposób:
 *   1) audio.device CMD_WRITE (lewy + prawy)
 *   2) rejestry Pauli wprost (kanały zablokowane przez audio.device)
 * Użycie: paulatest [DEV|REG] – bez argumentu oba po kolei.
 */
#include <exec/exec.h>
#include <exec/memory.h>
#include <devices/audio.h>
#include <hardware/custom.h>
#include <hardware/dmabits.h>
#include <hardware/intbits.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <clib/alib_protos.h>
#include <stdio.h>
#include <string.h>

extern struct Custom custom;
#define LEN 22                                 /* 22 próbki = 1001 Hz przy okresie 161 */

static void tone_dev(BYTE *buf)
{
    static UBYTE ch[] = { 3, 5, 10, 12 };
    struct MsgPort *p = CreateMsgPort();
    struct IOAudio *a = (struct IOAudio *)CreateIORequest(p, sizeof(struct IOAudio));
    a->ioa_Request.io_Message.mn_Node.ln_Pri = 127;
    a->ioa_Data = ch; a->ioa_Length = sizeof ch;
    if (OpenDevice((STRPTR)AUDIONAME, 0, (struct IORequest *)a, 0)) { printf("DEV: OpenDevice błąd %d\n", a->ioa_Request.io_Error); goto out; }
    printf("DEV: kanały %lx, gram 3 s\n", (ULONG)a->ioa_Request.io_Unit);
    a->ioa_Request.io_Command = CMD_WRITE;
    a->ioa_Request.io_Flags = ADIOF_PERVOL;
    a->ioa_Data = (UBYTE *)buf; a->ioa_Length = LEN;
    a->ioa_Period = 161; a->ioa_Volume = 64; a->ioa_Cycles = 3000;   /* 3000 × 22 próbki ≈ 3 s */
    BeginIO((struct IORequest *)a);
    WaitIO((struct IORequest *)a);
    printf("DEV: koniec, błąd %d\n", a->ioa_Request.io_Error);
    CloseDevice((struct IORequest *)a);
out:
    DeleteIORequest((struct IORequest *)a); DeleteMsgPort(p);
}

static void tone_reg(BYTE *buf)
{
    static UBYTE m[] = { 0x0F };
    struct MsgPort *p = CreateMsgPort();
    struct IOAudio *a = (struct IOAudio *)CreateIORequest(p, sizeof(struct IOAudio));
    a->ioa_Request.io_Message.mn_Node.ln_Pri = 127;
    a->ioa_Data = m; a->ioa_Length = 1;
    if (OpenDevice((STRPTR)AUDIONAME, 0, (struct IORequest *)a, 0)) { printf("REG: OpenDevice błąd %d\n", a->ioa_Request.io_Error); goto out; }
    printf("REG: kanały %lx, gram 3 s\n", (ULONG)a->ioa_Request.io_Unit);
    custom.dmacon = DMAF_AUDIO;
    custom.adkcon = 0x00FF;
    for (int k = 0; k < 4; k++) {
        custom.aud[k].ac_ptr = (UWORD *)buf; custom.aud[k].ac_len = LEN / 2;
        custom.aud[k].ac_per = 161; custom.aud[k].ac_vol = 64;
    }
    custom.dmacon = DMAF_SETCLR | DMAF_AUDIO;
    Delay(150);
    custom.dmacon = DMAF_AUDIO;
    for (int k = 0; k < 4; k++) custom.aud[k].ac_vol = 0;
    printf("REG: koniec\n");
    CloseDevice((struct IORequest *)a);
out:
    DeleteIORequest((struct IORequest *)a); DeleteMsgPort(p);
}

int main(int argc, char **argv)
{
    BYTE *buf = AllocMem(LEN, MEMF_CHIP);
    if (!buf) { printf("brak Chip RAM\n"); return 20; }
    for (int i = 0; i < LEN; i++) buf[i] = (i < LEN / 2) ? 100 : -100;   /* prostokąt */
    int dev = 1, reg = 1;
    if (argc > 1 && !strcmp(argv[1], "DEV")) reg = 0;
    if (argc > 1 && !strcmp(argv[1], "REG")) dev = 0;
    if (dev) tone_dev(buf);
    if (dev && reg) Delay(50);
    if (reg) tone_reg(buf);
    FreeMem(buf, LEN);
    return 0;
}
