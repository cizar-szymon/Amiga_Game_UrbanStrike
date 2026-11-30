/* Zgłoszenie błędu na serwer gier (report.c). */
#ifndef US_REPORT_H
#define US_REPORT_H

#define US_REPORT_MAX_FILES 4

int  us_report_send(const char *host, int port, const char *version, const char *email,
                    const char *text, const char *machine, const char *const *files, int nfiles);
int  us_report_result(char *text, int size, int *ok);   /* 1 = gotowe (raz) */
int  us_report_busy(void);
int  us_report_network(void);                           /* stos TCP/IP działa */
void us_report_quit(void);

#endif
