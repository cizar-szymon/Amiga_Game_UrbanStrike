/* Numer wydania Urban Strike dla Amigi: jeden dla gry (UrbanStrikeNative)
   i okna startowego (Urban Strike). Każda kompilacja dla graczy podnosi numer
   (PORTING_PLAN faza 5: 0.xx beta, 1.xx wydania). tools/make_release.sh
   czyta go stąd i sprawdza $VER w obu programach. */
#ifndef US_VERSION
#define US_VERSION "0.3"
#define US_DATE    "01.12.2026"
#endif
