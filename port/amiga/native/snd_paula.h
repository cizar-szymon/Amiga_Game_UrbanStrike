/* snd_paula.h – dźwięk Urban Strike na Amidze, wariant tani: nagrane próbki
 * (tools/snd_record.py + snd_convert.py) odtwarzane przez Paulę (audio.device),
 * programowy mikser w tykaczu. Zastępuje bibliotekę dźwięku gry ($1135A).
 */
#ifndef SND_PAULA_H
#define SND_PAULA_H

#include <exec/types.h>
#include <stdint.h>

/* Wczytanie index.txt i plików .snd z katalogu (np. "PROGDIR:sounds").
   Zwraca liczbę wczytanych próbek (0 = brak dźwięku). Wołać przed grą. */
int  snd_load(const char *dir);
void snd_free(void);

/* Paula: otwierane i zamykane W PROCESIE TYKACZA (żądania audio.device są
   przypisane do portu procesu). snd_tick() co tyknięcie: miksuje do wolnych
   buforów. */
int  snd_paula_open(int pal);
void snd_tick(void);
void snd_paula_close(void);
ULONG snd_wait_mask(void);
extern ULONG snd_stat_ahi_done, snd_stat_ahi_first, snd_stat_ahi_last;       /* dodatkowe sygnały, na które czeka proces dźwięku (AHI) */
/* Proces do obudzenia z przerwania AUD0 (Paula wzięła bufor); NULL = nikt. */
extern volatile ULONG snd_irq_seq, snd_proc_seen_seq, snd_now_tick;
extern ULONG snd_ur_late, snd_ur_ontime, snd_ur_ring[32];
extern int   snd_ur_n;
struct Task;
void snd_set_wake(struct Task *t, ULONG mask);

/* API gry (fn z d0.w, argumenty d1-d4): wołane z kontekstu gry przez thunk
   asm us_snd_api_asm (bus_err_asm.s). Zwraca d0 (0 = OK). */
ULONG us_snd_api_c(ULONG fn, ULONG d1, ULONG d2, ULONG d3, ULONG d4);

/* Statystyki do logu. */
extern ULONG snd_stat_play, snd_stat_stop, snd_stat_missing, snd_stat_underrun, snd_stat_ticks;
extern ULONG snd_loaded_bytes;
extern ULONG snd_stat_peak, snd_stat_voiceblocks, snd_stat_started;
extern ULONG snd_stat_irq, snd_stat_queued;
extern UWORD snd_missing[32];      /* (zestaw << 8) | id: brak w paczce albo z innego zestawu */
extern int   snd_missing_n;
extern BYTE *snd_dump_buf;
extern ULONG snd_dump_len, snd_dump_max;
extern int   snd_cur_set;
typedef struct { UWORD fn; ULONG v, count, first; } snd_call_t;
#define SND_CALLS_MAX 160
extern snd_call_t snd_calls[SND_CALLS_MAX];
extern int        snd_calls_n;
extern ULONG snd_stat_mix_us, snd_stat_mix_max_us, snd_stat_mix_n;
extern int   snd_rotor_vol;      /* głośność wirnika w % (100 = jak na Mega Drive) */
extern int   snd_rotor_set;      /* 9 = wirnik MD, 10 = prawdziwe nagranie (ROTOR=REAL) */
extern volatile int snd_paused;  /* pauza gry: mikser daje ciszę */
extern ULONG snd_stat_rotor_on, snd_stat_rotor_pp;
extern int   snd_use_ahi;       /* 1 = najpierw ahi.device (domyślnie), 0 = tylko Paula */

#endif
