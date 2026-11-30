/* Łatki kodu i danych Urban Strike (ROM rewizji 00, SHA-1 897a8f6a…),
   wspólne dla wersji PC (Musashi) i Amigi (kod natywny). Każda łatka
   sprawdza najpierw oczekiwaną wartość pod adresem; gdy się nie zgadza,
   nic nie zmienia i zwraca 0.

   us_patch_no_buttons – ekran OPTIONS bez pozycji BUTTONS (przypisanie
   broni do A/B/C), decyzja użytkownika 30.11.2026: przyciski i klawisze
   ustawia okno startowe portu, więc przypisanie w grze zostaje domyślne
   ($FF10AC = 0: w grze A = Hellfire, B = Hydra, C = działko; port w misji
   zamienia A i C, więc gracz ma A = GUN, B = HYDRA, C = HELLFIRE –
   decyzja użytkownika 30.11.2026).

   Menu OPTIONS ($1CB6): lista pozycji $7CB1E = słowo (największy numer
   pozycji) + rekordy [typ, x, y, napis, wartości…] rozdzielone $FF;
   wartości pozycji w tablicy długich słów od $FF10AC (BUTTONS, CONTROL
   $FF10B0, JOYSTICK $FF10B4). Rysowanie $2EBA, zmiana wartości $2EFC,
   numer pozycji kursora $FF045A, największy $FF045B.
   Łatka: lista zaczyna się od CONTROL (nowe słowo „1” na miejscu końca
   ostatniego wiersza BUTTONS i separatora, $7CB62), tablica wartości od
   $FF10B0, CONTROL i JOYSTICK przesunięte w górę na miejsce BUTTONS,
   bez rysowania nazw broni ($1D2C). Wiersz kursora 0 to teraz CONTROL;
   kod, który przy wierszu 0 przerysowuje nazwy broni ($1EC2), działa
   tylko po zmianie $FF10AC, a ta już nie następuje. */
#ifndef US_PATCHES_H
#define US_PATCHES_H

#include <stdint.h>

static uint32_t us_rd32(const uint8_t *r, uint32_t a)
{
    return ((uint32_t)r[a] << 24) | ((uint32_t)r[a + 1] << 16) | ((uint32_t)r[a + 2] << 8) | r[a + 3];
}
static void us_wr32(uint8_t *r, uint32_t a, uint32_t v)
{
    r[a] = (uint8_t)(v >> 24); r[a + 1] = (uint8_t)(v >> 16); r[a + 2] = (uint8_t)(v >> 8); r[a + 3] = (uint8_t)v;
}

/* Zwraca 1 po nałożeniu, 0 gdy ROM nie pasuje (nic nie zmienione). */
static int us_patch_no_buttons(uint8_t *rom)
{
    static const struct { uint32_t addr, old, new_; } p32[] = {
        { 0x1CFA, 0x0007CB1E, 0x0007CB62 },   /* movea.l #lista,a2 (wejście do OPTIONS) */
        { 0x2F2E, 0x0007CB1E, 0x0007CB62 },   /* movea.l #lista,a2 (przerysowanie pozycji) */
        { 0x1CF4, 0x00FF10AC, 0x00FF10B0 },   /* movea.l #wartości,a1 */
        { 0x2F12, 0x00FF10AC, 0x00FF10B0 },   /* movea.l #wartości,a0 (zmiana wartości) */
        { 0x2F28, 0x00FF10AC, 0x00FF10B0 },   /* movea.l #wartości,a1 */
        { 0x1D2C, 0x6100F33A, 0x4E714E71 },   /* bsr.w $1068 (nazwy broni) → nop nop */
    };
    static const struct { uint32_t addr; uint8_t old, new_; } p8[] = {
        { 0x7CB62, 0x00, 0x00 },              /* słowo $0001: liczba pozycji - 1 */
        { 0x7CB63, 0xFF, 0x01 },
        { 0x7CB66, 0x0E, 0x07 },              /* CONTROL: y 14 → 7 */
        { 0x7CB96, 0x12, 0x0B },              /* JOYSTICK: y 18 → 11 */
    };
    unsigned i;
    for (i = 0; i < sizeof p32 / sizeof p32[0]; i++)
        if (us_rd32(rom, p32[i].addr) != p32[i].old) return 0;
    for (i = 0; i < sizeof p8 / sizeof p8[0]; i++)
        if (rom[p8[i].addr] != p8[i].old) return 0;
    if (rom[0x7CB64] != 0x00 || rom[0x7CB65] != 0x05 || rom[0x7CB94] != 0x00 || rom[0x7CB95] != 0x05)
        return 0;                              /* rekordy CONTROL / JOYSTICK: typ 0, x 5 */
    for (i = 0; i < sizeof p32 / sizeof p32[0]; i++) us_wr32(rom, p32[i].addr, p32[i].new_);
    for (i = 0; i < sizeof p8 / sizeof p8[0]; i++) rom[p8[i].addr] = p8[i].new_;
    return 1;
}

/* us_patch_joystick_label – pozycja JOYSTICK w OPTIONS pokazuje sterowanie
   wybrane w oknie startowym portu (decyzja użytkownika 30.11.2026), czcionką
   gry. Oba napisy wartości („3 BUTTON” $7CBA5, „6 BUTTON” $7CBB1, po 8 znaków)
   dostają ten sam tekst txt (do 8 znaków, dopełniony spacjami), więc zmiana
   strzałką nic nie pokazuje; HAL i tak zeruje wartość $FF10B4 (pad
   3-przyciskowy). */
static int us_patch_joystick_label(uint8_t *rom, const char *txt)
{
    static const uint32_t at[2] = { 0x7CBA5, 0x7CBB1 };
    static const char old[2][9] = { "3 BUTTON", "6 BUTTON" };
    int i, k, n = 0;
    for (i = 0; i < 2; i++) {
        for (k = 0; k < 8; k++) if (rom[at[i] + k] != (uint8_t)old[i][k]) return 0;
        if (rom[at[i] + 8] != 0) return 0;
    }
    while (txt[n] && n < 8) n++;
    for (i = 0; i < 2; i++)
        for (k = 0; k < 8; k++) rom[at[i] + k] = (uint8_t)(k < n ? txt[k] : ' ');
    return 1;
}

#endif
