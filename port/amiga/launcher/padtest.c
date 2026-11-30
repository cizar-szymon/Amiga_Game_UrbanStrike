/* padtest – stan joysticka / pada CD32 przez lowlevel.library (ReadJoyPort).
 * Użycie: padtest [port] [sekundy]   (port 1 = port joysticka, domyślnie 20 s)
 * Wypisuje każdą zmianę: typ urządzenia, kierunki, przyciski. */
#include <exec/types.h>
#include <libraries/lowlevel.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/lowlevel.h>
#include <stdio.h>
#include <stdlib.h>

struct Library *LowLevelBase = NULL;

int main(int argc, char **argv)
{
    int port = argc > 1 ? atoi(argv[1]) : 1;
    int secs = argc > 2 ? atoi(argv[2]) : 20;
    LowLevelBase = OpenLibrary("lowlevel.library", 40);
    if (!LowLevelBase) { printf("brak lowlevel.library\n"); return 20; }
    if (argc > 3) SetJoyPortAttrs(port, SJA_Type, SJA_TYPE_GAMECTLR, TAG_DONE);   /* wymuś pad CD32 */
    ULONG prev = 0xFFFFFFFFUL;
    printf("port %d, %d s – naciskaj przyciski\n", port, secs);
    for (int t = 0; t < secs * 50; t++) {
        ULONG st = ReadJoyPort(port);
        if (st != prev) {
            ULONG ty = st & JP_TYPE_MASK;
            printf("%3d.%02d s  %s ", t / 50, (t % 50) * 2,
                   ty == JP_TYPE_GAMECTLR ? "PAD-CD32" : ty == JP_TYPE_JOYSTK ? "JOYSTICK" :
                   ty == JP_TYPE_MOUSE ? "MYSZ" : ty == JP_TYPE_NOTAVAIL ? "BRAK" : "NIEZNANY");
            if (st & JPF_JOY_UP) printf("GORA ");
            if (st & JPF_JOY_DOWN) printf("DOL ");
            if (st & JPF_JOY_LEFT) printf("LEWO ");
            if (st & JPF_JOY_RIGHT) printf("PRAWO ");
            if (st & JPF_BUTTON_RED) printf("CZERWONY ");
            if (st & JPF_BUTTON_BLUE) printf("NIEBIESKI ");
            if (st & JPF_BUTTON_GREEN) printf("ZIELONY ");
            if (st & JPF_BUTTON_YELLOW) printf("ZOLTY ");
            if (st & JPF_BUTTON_PLAY) printf("PLAY ");
            if (st & JPF_BUTTON_REVERSE) printf("L ");
            if (st & JPF_BUTTON_FORWARD) printf("R ");
            printf("\n");
            prev = st;
        }
        Delay(1);
    }
    SetJoyPortAttrs(port, SJA_Reinitialize, TRUE, TAG_DONE);
    CloseLibrary(LowLevelBase);
    return 0;
}
