/* port/pc/md_audio.h – wierna emulacja toru dźwięku Mega Drive na PC
 * (Z80 + YM2612 Nuked-OPN2 + PSG SN76489). Tylko wzorzec i narzędzie do
 * nagrywania; na Amidze gra odtwarza gotowe próbki.
 */
#ifndef MD_AUDIO_H
#define MD_AUDIO_H

#include <stdint.h>
#include <stddef.h>

/* Włącza emulację: przepina md.z80_mem na 64 KB pamięć Z80, rejestruje haki
   YM/PSG/sterowania w md/. Wołać po md_init(). */
void md_audio_init(const uint8_t *rom, size_t rom_size);

/* Jedna linia obrazu (1/313 klatki PAL): Z80 ~227 cykli, YM ~3,4 próbki. */
void md_audio_line(void);
/* Przeplot drobny: po każdym kawałku pracy 68k (liczba wykonanych cykli 68k). */
void md_audio_run(int m68k_cycles);

/* Początek VBlank: linia INT Z80 (IM1 → RST 38h), trzymana ~1 linię. */
void md_audio_vblank(void);

/* Zapis WAV (16-bit stereo, 52 781 Hz). */
int  md_audio_wav_open(const char *path);
void md_audio_wav_close(void);

/* Statystyki do logu. */
extern uint32_t md_audio_z80_insns, md_audio_ym_writes, md_audio_psg_writes, md_audio_ym_samples;
extern int32_t  md_audio_peak;
extern uint32_t md_audio_dac_writes, md_audio_dac_enable;
void md_audio_prof_dump(void);

#endif
