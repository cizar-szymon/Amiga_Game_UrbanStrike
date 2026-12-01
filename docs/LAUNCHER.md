# Okno startowe Urban Strike (projekt, 30.11.2026)

Okno na Workbenchu otwierane przed grą. Gracz wybiera dźwięk i sterowanie, „Graj” uruchamia grę
z odpowiednimi opcjami (asynchronicznie; okno startowe od razu się zamyka – użytkownik 1.12.2026), „Zapisz” zapisuje ustawienia (plik obok gry, `UrbanStrike.prefs`, tekst).
Makieta: `docs/launcher_makieta.png` (lewa: klawiatura, prawa: joystick z 1 przyciskiem).

Obraz nie jest wyborem: zawsze AUTO (ekran 50 Hz → PAL, 60 Hz → NTSC, synchronizacja z odświeżaniem).

## Ile przycisków ma gra

Urban Strike na Mega Drive używa pada 3-przyciskowego: **krzyżak (4 kierunki, skosy jako dwa naraz),
A, B, C i Start – razem 8 wejść**. Pad 6-przyciskowy (X, Y, Z, Mode) nie jest używany.

- A, B, C: trzy bronie śmigłowca, sprawdzone w emulatorze PC (30.11.2026, strzał jednym
  przyciskiem i liczniki na ekranie stanu): **A = rakiety kierowane (MSL, 9 szt.), B = pociski
  rakietowe (RKT, 60), C = działko (GUN, 1000)**. Okno startowe pokazuje te nazwy.
- Start: mapa / stan misji / pauza. Na ekranie mapy A, B, C przełączają strony (MAP, MSSN, STAT).
- Misje pieszo (np. kasyno) używają tych samych przycisków – do sprawdzenia, co robi który.

Na klawiaturze: strzałki, Z, X, C (bronie A, B, C), **M = mapa (Start)**; do tego klawisze portu:
**P = pauza** (drugie naciśnięcie: dalej; gra nie dostaje VBlanków, dźwięk milknie) i Esc = koniec gry.
(Decyzja użytkownika 30.11.2026: mapę otwiera M, P zostaje pauzą jak w standardzie klawiszy.)

## Sekcja „Dźwięk”

| Pole | Opcja gry |
|---|---|
| Wyjście: Paula / AHI | `SNDOUT=PAULA` (domyślnie) / `SNDOUT=AHI` |
| Nowe efekty: prawdziwy dźwięk śmigłowca | `ROTOR=REAL` / `ROTOR=MD` |

## Sekcja „Sterowanie” (menu „Urządzenie”)

| Urządzenie | Działanie |
|---|---|
| Klawiatura | 9 działań, każde z własnym klawiszem („Zmień” → naciśnij klawisz). Domyślnie strzałki, Z, X, C, M (mapa), P (pauza). Esc zawsze kończy grę |
| Joystick, 1 przycisk | przycisk = strzał **wybraną** bronią; zmiana broni A → B → C klawiszem (domyślnie Spacja); mapa klawiszem M |
| Joystick, 2 przyciski (wariant 1) | przycisk 1 = broń A (stała), przycisk 2 = wybrana broń, zmiana klawiszem (Spacja) |
| Joystick, 2 przyciski (wariant 2) | przycisk 1 = strzał wybraną bronią, przycisk 2 = zmiana broni |
| Pad CD32 | czerwony / niebieski / zielony = A / B / C, Play = mapa (Start); żółty, L, R – wolne (np. zmiana broni, pauza) |

Dla joysticka: wybór portu (port 2 = joystick, port 1 = mysz) i opcja „pokazuj wybraną broń
w rogu ekranu” – gra sama składa obraz, więc może dorysować mały znacznik (MSL / RKT / GUN).
Klawiatura działa zawsze obok joysticka (standard klawiszy z `PORTING_PLAN.md`).

### Jak Amiga obsługuje joystick i pad CD32

- `lowlevel.library`, `ReadJoyPort(port)` – raz na klatkę (na prawdziwym sprzęcie odczyt jest
  wolny). Rodzaj urządzenia wykrywa sama: `JP_TYPE_JOYSTK` (joystick) albo `JP_TYPE_GAMECTLR`
  (pad CD32).
- Joystick: przycisk 1 = `JPF_BUTTON_RED`, drugi przycisk (pin 9) = `JPF_BUTTON_BLUE` – działa
  z joystickami 2-przyciskowymi (Sega, Amiga z 2 przyciskami).
- Pad CD32: 7 przycisków – `RED`, `BLUE`, `GREEN`, `YELLOW`, `PLAY`, `FORWARD` (R), `REVERSE` (L).
  Działa na A1200 z Warpem w porcie joysticka; wystarcza na wszystkie przyciski gry bez zmiany broni.

## Jak to trafi do gry

Okno (osobny program „Urban Strike” z ikoną, jak ZodLaunch w ZOD) zapisuje ustawienia i uruchamia
`UrbanStrikeNative` z opcjami, np.
`SNDOUT=PAULA ROTOR=REAL CONTROL=JOY1 KEY_NEXTWEAPON=SPACE KEY_START=M`.
Gra: nowa warstwa wejścia zamiast stałych klawiszy w `tick_frame` (tablica klawisz → przycisk MD,
tryb broni wybieranej dla joysticka, odczyt `ReadJoyPort`).

## Decyzje (użytkownik, 30.11.2026)

- Okno w **GadTools** (każdy AmigaOS 3.x, bez dodatkowych bibliotek).
- **Język według systemu** (`locale.library`: polski, gdy język systemu polski, inaczej angielski).
- **Domyślne urządzenie: klawiatura.**
- Obraz zawsze AUTO (nie ma wyboru w oknie).
- Mapa: klawisz **M**; **P** = pauza (już w grze od 30.11.2026).
