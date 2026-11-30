/* Zgłoszenie błędu na serwer gier (AmigaOS), wzór: OpenDUNE port/src/os/report_amiga.c
 * (po Settlers amiga_report.c). Protokół: AmigaGAMES/GAME_SERVER.md.
 *
 * E-mail i opis gracza, opis Amigi i pliki zgłoszenia (F10: bugNNN.*) wysyła
 * osobny proces („Urban Strike report”, priorytet 1). Gra nie czeka: zaczyna
 * wysyłkę i co klatkę pyta o wynik (us_report_result).
 *
 * Na łączu: RELAY "REPORT 1 <wersja> F10", "FIELD <klucz> <wartość>" (email,
 * text, machine), dla każdego pliku "FILE <nazwa> <rozmiar>" i jego bajty w
 * ramkach RELAY_DATA (6), "DONE"; serwer odpowiada "REPORTED <nr>" albo
 * "ERR <powód>".
 *
 * Własna baza bsdsocket.library (baza biblioteki należy do zadania, które ją
 * otworzyło).
 */
#define SocketBase ReportSocketBase

#include <exec/types.h>
#include <exec/tasks.h>
#include <exec/execbase.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/bsdsocket.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/filio.h>
#include <sys/errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <netdb.h>

#include <stdio.h>
#include <string.h>

#include "report.h"

extern struct ExecBase *SysBase;
struct Library *ReportSocketBase = NULL;

enum { F_RELAY = 5, F_RELAY_DATA = 6 };
#define NET_PROTOCOL 1
#define STEP_MS 20000                 /* każdy krok (połączenie, kawałek, odpowiedź) w tym czasie */

static volatile int s_state = 0;      /* 0 nic, 1 wysyłka, 2 gotowe */
static int s_ok;
static char s_result[64];
static struct Task *volatile s_task = NULL;
static struct Task *s_parent = NULL;
static BYTE s_signal = -1;
static volatile int s_quit = 0;

static char s_host[64], s_version[24], s_email[96], s_text[1100], s_machine[200];
static int s_port, s_files;
static char s_file[US_REPORT_MAX_FILES][160];

static long s_fd = -1;

/* milisekundy z DateStamp (w procesie wysyłki koszt bez znaczenia) */
static ULONG ms_now(void)
{
    struct DateStamp ds;
    DateStamp(&ds);
    return (ULONG)ds.ds_Days * 86400000UL + (ULONG)ds.ds_Minute * 60000UL + (ULONG)ds.ds_Tick * 20UL;
}

static void wait_fd(int write, ULONG end)
{
    fd_set set;
    struct timeval tv;
    ULONG sigs = SIGBREAKF_CTRL_C;
    LONG left = (LONG)(end - ms_now());
    if (left <= 0) return;
    if (left > 200) left = 200;
    FD_ZERO(&set);
    FD_SET(s_fd, &set);
    tv.tv_secs = 0;
    tv.tv_micro = (ULONG)left * 1000;
    WaitSelect(s_fd + 1, write ? NULL : &set, write ? &set : NULL, NULL, &tv, &sigs);
    if (sigs & SIGBREAKF_CTRL_C) s_quit = 1;
}

static int send_all(const UBYTE *buf, int len)
{
    ULONG end = ms_now() + STEP_MS;
    int sent = 0;
    while (sent < len) {
        long n = send(s_fd, (UBYTE *)buf + sent, len - sent, 0);
        if (n > 0) { sent += (int)n; end = ms_now() + STEP_MS; continue; }
        if (n < 0 && Errno() != EWOULDBLOCK) return 0;
        if (s_quit || (LONG)(end - ms_now()) <= 0) return 0;
        wait_fd(1, end);
    }
    return 1;
}

static int frame(int type, const void *data, int len)
{
    UBYTE b[2 + 250];
    if (len > 250) len = 250;
    b[0] = (UBYTE)(1 + len);
    b[1] = (UBYTE)type;
    memcpy(b + 2, data, len);
    return send_all(b, 2 + len);
}

static int line_out(const char *line) { return frame(F_RELAY, line, (int)strlen(line)); }

/* "FIELD klucz wartość" kawałkami do 200 znaków (serwer je skleja) */
static int field(const char *key, const char *value)
{
    char line[230];
    int len = (int)strlen(value), pos = 0;
    do {
        int n = len - pos > 200 ? 200 : len - pos;
        snprintf(line, sizeof line, "FIELD %s %.*s", key, n, value + pos);
        if (!line_out(line)) return 0;
        pos += n;
    } while (pos < len);
    return 1;
}

static const char *base_name(const char *path)
{
    const char *b = path, *p;
    for (p = path; *p; p++) if (*p == ':' || *p == '/') b = p + 1;
    return b;
}

/* Plik w ramkach RELAY_DATA po 240 B, 32 ramki na jedno send (Settlers 0.131:
   jedno send na ramkę czekało na każde potwierdzenie). */
#define FILE_FRAMES 32
static UBYTE s_out[FILE_FRAMES * 242];

static int file_out(const char *path)
{
    BPTR fh = Open((CONST_STRPTR)path, MODE_OLDFILE);
    LONG size, n;
    char line[160];
    UBYTE buf[240];
    int out = 0;
    if (!fh) return 1;                         /* nie ma – nic do wysłania */
    Seek(fh, 0, OFFSET_END);
    size = Seek(fh, 0, OFFSET_BEGINNING);
    if (size < 0) size = 0;
    snprintf(line, sizeof line, "FILE %s %ld", base_name(path), (long)size);
    if (!line_out(line)) { Close(fh); return 0; }
    while (size > 0 && (n = Read(fh, buf, sizeof buf)) > 0) {
        if (n > size) n = size;
        s_out[out] = (UBYTE)(1 + n);
        s_out[out + 1] = F_RELAY_DATA;
        memcpy(s_out + out + 2, buf, n);
        out += 2 + (int)n;
        size -= n;
        if (out > (int)sizeof s_out - 242) {
            if (!send_all(s_out, out)) { Close(fh); return 0; }
            out = 0;
        }
    }
    if (out > 0 && !send_all(s_out, out)) { Close(fh); return 0; }
    Close(fh);
    memset(buf, 0, sizeof buf);                /* plik krótszy niż podał: reszta zerami */
    while (size > 0) {
        n = size > 240 ? 240 : size;
        if (!frame(F_RELAY_DATA, buf, (int)n)) return 0;
        size -= n;
    }
    return 1;
}

static void set_result(int ok, const char *text)
{
    s_ok = ok;
    strncpy(s_result, text, sizeof s_result - 1);
    s_result[sizeof s_result - 1] = 0;
}

static void report_do(void)
{
    struct sockaddr_in to;
    struct hostent *he;
    long one = 1, r, err = 0, sndbuf = 32768;
    socklen_t elen = sizeof err;
    ULONG end;
    char line[160];
    UBYTE answer[256];
    int len = 0, i;

    set_result(0, "THE GAME SERVER DID NOT ANSWER.");
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(s_port);
    to.sin_addr.s_addr = inet_addr((STRPTR)s_host);
    if (to.sin_addr.s_addr == INADDR_NONE) {
        he = gethostbyname((STRPTR)s_host);
        if (!he || !he->h_addr_list[0]) { set_result(0, "GAME SERVER NOT FOUND."); return; }
        memcpy(&to.sin_addr, he->h_addr_list[0], sizeof to.sin_addr);
    }
    s_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (s_fd < 0) return;
    IoctlSocket(s_fd, FIONBIO, (char *)&one);
    setsockopt(s_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    setsockopt(s_fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof sndbuf);
    end = ms_now() + STEP_MS;
    r = connect(s_fd, (struct sockaddr *)&to, sizeof to);
    if (r < 0 && Errno() != EINPROGRESS) goto done;
    if (r < 0) {
        for (;;) {
            fd_set set;
            struct timeval tv;
            if (s_quit || (LONG)(end - ms_now()) <= 0) goto done;
            wait_fd(1, end);
            FD_ZERO(&set);
            FD_SET(s_fd, &set);
            tv.tv_secs = 0; tv.tv_micro = 0;
            if (WaitSelect(s_fd + 1, NULL, &set, NULL, &tv, NULL) > 0) break;
        }
        getsockopt(s_fd, SOL_SOCKET, SO_ERROR, &err, &elen);
        if (err != 0) goto done;
    }
    set_result(0, "SENDING STOPPED.");
    snprintf(line, sizeof line, "REPORT %d %s F10", NET_PROTOCOL, s_version);
    if (!line_out(line)) goto done;
    if (!field("email", s_email) || !field("text", s_text) || !field("machine", s_machine)) goto done;
    for (i = 0; i < s_files; i++) if (!file_out(s_file[i])) goto done;
    if (!line_out("DONE")) goto done;
    end = ms_now() + STEP_MS;                  /* odpowiedź: jedna ramka RELAY */
    while (len < 2 || len < 1 + answer[0]) {
        long n = recv(s_fd, answer + len, sizeof answer - 1 - len, 0);
        if (n > 0) { len += (int)n; continue; }
        if (n == 0 || Errno() != EWOULDBLOCK) break;
        if (s_quit || (LONG)(end - ms_now()) <= 0) break;
        wait_fd(0, end);
    }
    if (len >= 2 && len >= 1 + answer[0] && answer[1] == F_RELAY) {
        int n = answer[0] - 1;
        answer[2 + n] = 0;
        if (strncmp((char *)answer + 2, "REPORTED ", 9) == 0) set_result(1, (char *)answer + 11);
        else if (strncmp((char *)answer + 2, "ERR ", 4) == 0) set_result(0, (char *)answer + 6);
    }
done:
    CloseSocket(s_fd);
    s_fd = -1;
}

static void report_main(void)
{
    ReportSocketBase = OpenLibrary((CONST_STRPTR)"bsdsocket.library", 4);
    if (ReportSocketBase) {
        report_do();
        CloseLibrary(ReportSocketBase);
        ReportSocketBase = NULL;
    } else set_result(0, "NO TCP/IP STACK (BSDSOCKET.LIBRARY).");
    Forbid();                                  /* rodzic może zwolnić nasz kod po sygnale */
    s_state = 2;
    s_task = NULL;
    Signal(s_parent, 1UL << s_signal);
}

static void copy_str(char *dst, int size, const char *src)
{
    strncpy(dst, src ? src : "", size - 1);
    dst[size - 1] = 0;
}

int us_report_send(const char *host, int port, const char *version, const char *email,
                   const char *text, const char *machine, const char *const *files, int nfiles)
{
    struct Process *p;
    int i;
    if (s_state == 1) return 0;
    copy_str(s_host, sizeof s_host, host);
    copy_str(s_version, sizeof s_version, version);
    copy_str(s_email, sizeof s_email, email);
    copy_str(s_text, sizeof s_text, text);
    copy_str(s_machine, sizeof s_machine, machine);
    s_port = port > 0 ? port : 6810;
    s_files = nfiles > US_REPORT_MAX_FILES ? US_REPORT_MAX_FILES : nfiles;
    for (i = 0; i < s_files; i++) copy_str(s_file[i], sizeof s_file[i], files[i]);
    if (s_signal < 0) {
        s_parent = FindTask(NULL);
        s_signal = AllocSignal(-1);
        if (s_signal < 0) return 0;
    }
    SetSignal(0, 1UL << s_signal);
    s_quit = 0;
    s_state = 1;
    Forbid();
    /* priorytet 1, nad grą: przy 0 zajęta gra zostawiała mu tak mało czasu, że
       786 KB szło 4 minuty (Settlers) */
    p = CreateNewProcTags(NP_Entry, (ULONG)report_main, NP_Name, (ULONG)"Urban Strike report",
                          NP_Priority, 1, NP_StackSize, 16384, TAG_DONE);
    if (p) s_task = (struct Task *)p;
    Permit();
    if (!p) { s_state = 0; return 0; }
    return 1;
}

int us_report_result(char *text, int size, int *ok)
{
    if (s_state != 2) return 0;
    strncpy(text, s_result, size - 1);
    text[size - 1] = 0;
    *ok = s_ok;
    s_state = 0;
    return 1;
}

int us_report_busy(void) { return s_state == 1; }

int us_report_network(void)
{
    /* stos TCP/IP działa: jego bsdsocket.library w pamięci (bez otwierania) */
    struct Node *lib;
    Forbid();
    lib = FindName(&SysBase->LibList, (CONST_STRPTR)"bsdsocket.library");
    Permit();
    return lib != NULL;
}

/* Koniec gry: zatrzymać wysyłkę i poczekać na koniec procesu (wołać z zadania,
   które ją zaczęło). */
void us_report_quit(void)
{
    if (s_signal < 0) return;
    if (s_task) { s_quit = 1; Signal((struct Task *)s_task, SIGBREAKF_CTRL_C); }
    while (s_task) Wait(1UL << s_signal);
    FreeSignal(s_signal);
    s_signal = -1;
}
