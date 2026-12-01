/* Zgłoszenie błędu: uruchomienie wspólnego programu WarpReport (report.c). */
#ifndef US_REPORT_H
#define US_REPORT_H

int  us_report_run(const char *cmd);      /* 1 = proces wystartował */
int  us_report_result(long *rc);          /* 1 = WarpReport skończył (raz); rc jego kod powrotu, -1 = nie dało się uruchomić */
int  us_report_busy(void);
void us_report_quit(void);                /* koniec gry: Ctrl-C do WarpReport i czekanie */

#endif
