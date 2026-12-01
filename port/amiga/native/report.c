/* Zgłoszenie błędu przez wspólny program WarpReport (MegaDrive_REPORT.md, 1.12.2026).
 *
 * Gra (tykacz, w pauzie) zapisuje pliki user/bugNNN/ i woła us_report_run() z gotowym
 * wierszem polecenia. Osobny proces („Urban Strike report”) robi SystemTags() tego
 * polecenia i czeka na jego koniec – tykacz dalej chodzi (pauza), gra nie stoi
 * w wywołaniu systemu, a WarpReport jest nowym procesem w zwykłym kontekście MMU.
 * Co klatkę tykacz pyta us_report_result().
 */
#include <exec/types.h>
#include <exec/tasks.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/dostags.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include <string.h>

#include "report.h"

extern struct ExecBase *SysBase;

static volatile int s_state = 0;      /* 0 nic, 1 WarpReport działa, 2 skończył */
static volatile long s_rc = 0;
static struct Task *volatile s_task = NULL;
static struct Task *s_parent = NULL;
static BYTE s_signal = -1;
static char s_cmd[1024];

static void report_main(void)
{
    BPTR in = Open((CONST_STRPTR)"NIL:", MODE_OLDFILE);
    long rc = -1;
    if (in) {
        rc = SystemTags((CONST_STRPTR)s_cmd, SYS_Input, (ULONG)in, SYS_Output, 0,
                        NP_StackSize, 16384, TAG_DONE);
        Close(in);
    }
    Forbid();                                  /* rodzic może zwolnić nasz kod po sygnale */
    s_rc = rc;
    s_state = 2;
    s_task = NULL;
    Signal(s_parent, 1UL << s_signal);
}

int us_report_run(const char *cmd)
{
    struct Process *p;
    if (s_state == 1) return 0;
    strncpy(s_cmd, cmd, sizeof s_cmd - 1);
    s_cmd[sizeof s_cmd - 1] = 0;
    if (s_signal < 0) {
        s_parent = FindTask(NULL);
        s_signal = AllocSignal(-1);
        if (s_signal < 0) return 0;
    }
    SetSignal(0, 1UL << s_signal);
    s_state = 1;
    Forbid();
    p = CreateNewProcTags(NP_Entry, (ULONG)report_main, NP_Name, (ULONG)"Urban Strike report",
                          NP_Priority, 0, NP_StackSize, 16384, TAG_DONE);
    if (p) s_task = (struct Task *)p;
    Permit();
    if (!p) { s_state = 0; return 0; }
    return 1;
}

int us_report_result(long *rc)
{
    if (s_state != 2) return 0;
    *rc = s_rc;
    s_state = 0;
    return 1;
}

int us_report_busy(void) { return s_state == 1; }

/* Ctrl-C do procesów CLI, które wykonują WarpReport (okno zgłoszenia otwarte) */
static void break_warpreport(void)
{
    LONG n, max;
    Forbid();
    max = MaxCli();
    for (n = 1; n <= max; n++) {
        struct Process *pr = FindCliProc((ULONG)n);
        struct CommandLineInterface *cli;
        const UBYTE *b;
        int len, i, s = 0;
        if (!pr || !(cli = (struct CommandLineInterface *)BADDR(pr->pr_CLI))) continue;
        b = (const UBYTE *)BADDR(cli->cli_CommandName);
        if (!b || !b[0]) continue;
        len = b[0];
        for (i = 1; i <= len; i++) if (b[i] == ':' || b[i] == '/') s = i;
        if (len - s == 10 && strncmp((const char *)b + s + 1, "WarpReport", 10) == 0)
            Signal((struct Task *)pr, SIGBREAKF_CTRL_C);
    }
    Permit();
}

/* Koniec gry: zamknąć okno zgłoszenia (Ctrl-C) i poczekać na koniec procesu
   (z zadania, które go zaczęło), najwyżej ok. 10 s. */
void us_report_quit(void)
{
    int i;
    if (s_signal < 0) return;
    for (i = 0; s_task && i < 500; i++) {
        if (i % 50 == 0) break_warpreport();
        Delay(1);
    }
    if (!s_task) FreeSignal(s_signal);         /* proces jeszcze działa: sygnał zostaje (wyciek lepszy niż zły sygnał) */
    s_signal = -1;
}
