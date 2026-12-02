/* Urban Strike – okno startowe (GadTools). Projekt: docs/LAUNCHER.md.
 *
 * Okno na Workbenchu: dźwięk (Paula/AHI, prawdziwy śmigłowiec), sterowanie
 * (klawiatura z własnym układem, joystick 1/2 przyciski, pad CD32). „Graj”
 * zapisuje ustawienia (PROGDIR:UrbanStrike.prefs) i uruchamia
 * PROGDIR:UrbanStrikeNative z opcjami asynchronicznie i kończy pracę (użytkownik 1.12.2026).
 * Język według systemu (locale.library): polski bez znaków diakrytycznych
 * (czcionki Workbencha mają Latin-1, jak w WARP HUB), inaczej angielski.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <libraries/gadtools.h>
#include <libraries/locale.h>
#include <graphics/text.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/gadtools.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#include <dos/var.h>
#include <proto/locale.h>
#include <libraries/lowlevel.h>
#include <proto/lowlevel.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

struct IntuitionBase *IntuitionBase = NULL;
struct GfxBase       *GfxBase = NULL;
struct Library       *GadToolsBase = NULL;
struct LocaleBase    *LocaleBase = NULL;

#include "../version.h"
/* $VER programu z ikoną = wersja wydania (WARP HUB czyta ją z głównego programu) */
static const char vers[] __attribute__((used)) = "$VER: UrbanStrike " US_VERSION " (" US_DATE ")";

/* ------------------------------------------------------------------ teksty */
enum { T_TITLE, T_SOUND, T_OUTPUT, T_ROTOR, T_ROTOR_NOTE, T_CONTROL, T_DEVICE, T_ACTION, T_KEY,
       T_CHANGE, T_NEXTW, T_PORT, T_HUD, T_PLAY, T_SAVE, T_QUIT, T_PRESS, T_NOTE, T_NOGAME,
       T_DEFAULT, T_PRESSPAD, T_NOROM, T_COUNT };
static const char *txt_pl[T_COUNT] = {
    "Urban Strike - ustawienia", "Dzwiek", "Wyjscie:", "Nowe efekty: prawdziwy dzwiek smiglowca",
    "(wylaczone = dzwiek wirnika z Mega Drive)", "Sterowanie", "Urzadzenie:", "Dzialanie", "Klawisz",
    "Zmien", "Zmiana broni", "Port:", "Pokazuj bron w rogu", "Graj", "Zapisz", "Wyjdz",
    "Nacisnij klawisz...", "P = pauza, Esc = koniec. Obraz zawsze AUTO.",
    "Nie mozna uruchomic gry (UrbanStrikeNative).", "Domyslne", "Nacisnij przycisk...",
    "Brak ROM-u gry.\nWloz zrzut kartridza Urban Strike (USA, Europe)\njako rom/urbanstrike.md (2 MB) - patrz doc/Install.txt." };
static const char *txt_en[T_COUNT] = {
    "Urban Strike - settings", "Sound", "Output:", "New effects: real helicopter sound",
    "(off = rotor sound of the Mega Drive)", "Controls", "Device:", "Action", "Key",
    "Change", "Next weapon", "Port:", "Show weapon in corner", "Play", "Save", "Quit",
    "Press a key...", "P = pause, Esc = quit. Display always AUTO.",
    "Cannot start the game (UrbanStrikeNative).", "Default", "Press a button...",
    "The game ROM is missing.\nPut your dump of the Urban Strike (USA, Europe) cartridge\nas rom/urbanstrike.md (2 MB) - see doc/Install.txt." };
static const char **T = txt_en;

/* Działania pod nazwami z gry, bez przycisków Segi (użytkownik 2.12.2026): kierunki to lot
   (pieszo: chód), A działko, B rakiety Hydra, C pociski Hellfire, Start mapa i stan misji. */
static const char *act_pl[9] = { "Ruch w gore", "Ruch w dol", "Ruch w lewo", "Ruch w prawo", "Dzialko",
                                 "Rakiety Hydra", "Pociski Hellfire", "Mapa i stan misji", "Pauza" };
static const char *act_en[9] = { "Move up", "Move down", "Move left", "Move right", "Chain gun",
                                 "Hydra rockets", "Hellfire missiles", "Map and mission status", "Pause" };
static const char **ACT = act_en;

static STRPTR dev_pl[] = { "Klawiatura", "Joystick, 1 przycisk", "Joystick 2 przyciski: 1 strzal + 2 zmiana",
                           "Joystick 2 przyciski: 1 Gun + 2 Hellfire/Hydra", "Pad CD32", NULL };
static STRPTR dev_en[] = { "Keyboard", "Joystick, 1 button", "Joystick 2 buttons: 1 Fire + 2 Change",
                           "Joystick 2 buttons: 1 Gun + 2 Hellfire/Hydra", "CD32 pad", NULL };
static STRPTR port_pl[] = { "Port 2 (joystick)", "Port 1 (mysz)", NULL };
static STRPTR port_en[] = { "Port 2 (joystick)", "Port 1 (mouse)", NULL };
static STRPTR out_lbl[] = { "Paula", "AHI", NULL };
static const char *ctl_opt[5] = { "KEYBOARD", "JOY1", "JOY2B", "JOY2A", "CD32" };   /* kolejność jak w menu */
/* przyciski pada CD32 (indeksy w PADBTN): 0 czerwony, 1 niebieski, 2 zielony, 3 żółty, 4 Play, 5 L, 6 R */
static const char *padname_pl[7] = { "Czerwony", "Niebieski", "Zielony", "Zolty", "Play", "L", "R" };
static const char *padname_en[7] = { "Red", "Blue", "Green", "Yellow", "Play", "L", "R" };
static const ULONG padbit[7] = { JPF_BUTTON_RED, JPF_BUTTON_BLUE, JPF_BUTTON_GREEN, JPF_BUTTON_YELLOW,
                                 JPF_BUTTON_PLAY, JPF_BUTTON_REVERSE, JPF_BUTTON_FORWARD };
static const UBYTE def_keys[10] = { 0x4C, 0x4D, 0x4F, 0x4E, 0x31, 0x32, 0x33, 0x37, 0x19, 0x40 };
static const UBYTE def_pad[5] = { 0, 1, 2, 4, 3 };     /* A czerwony, B niebieski, C zielony, mapa Play, pauza żółty */

/* ---------------------------------------------------------------- ustawienia */
static struct {
    int ahi, rotor_real, control, port, hud;
    UBYTE keys[10];                               /* 0-8 działania, 9 zmiana broni */
    UBYTE pad[5];                                 /* pad CD32: przycisk dla działań 4-8 */
} P = { 0, 1, 0, 0, 1, { 0x4C, 0x4D, 0x4F, 0x4E, 0x31, 0x32, 0x33, 0x37, 0x19, 0x40 }, { 0, 1, 2, 4, 3 } };

#define PREFS_FILE "PROGDIR:UrbanStrike.prefs"

static void prefs_load(void)
{
    FILE *f = fopen(PREFS_FILE, "r");
    char line[160];
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(line, "SOUND")) P.ahi = !strncmp(v, "AHI", 3);
        else if (!strcmp(line, "ROTOR")) P.rotor_real = !strncmp(v, "REAL", 4);
        else if (!strcmp(line, "CONTROL")) {
            for (int i = 0; i < 5; i++) if (!strncmp(v, ctl_opt[i], strlen(ctl_opt[i]))
                                             && (v[strlen(ctl_opt[i])] < ' ')) P.control = i;
        }
        else if (!strcmp(line, "JOYPORT")) P.port = (atoi(v) == 0) ? 1 : 0;
        else if (!strcmp(line, "WEAPONHUD")) P.hud = atoi(v) != 0;
        else if (!strcmp(line, "KEYS")) {
            char *s = v;
            for (int a = 0; a < 9; a++) {
                P.keys[a] = (UBYTE)strtoul(s, NULL, 16);
                s = strchr(s, ','); if (!s) break; s++;
            }
        }
        else if (!strcmp(line, "KEY_NEXTWEAPON")) P.keys[9] = (UBYTE)strtoul(v, NULL, 16);
        else if (!strcmp(line, "PADBTN")) {
            char *s = v;
            for (int a = 0; a < 5; a++) {
                int b = atoi(s); if (b >= 0 && b < 7) P.pad[a] = (UBYTE)b;
                s = strchr(s, ','); if (!s) break; s++;
            }
        }
    }
    fclose(f);
}

static void prefs_save(void)
{
    FILE *f = fopen(PREFS_FILE, "w");
    if (!f) return;
    fprintf(f, "SOUND=%s\nROTOR=%s\nCONTROL=%s\nJOYPORT=%d\nWEAPONHUD=%d\n",
            P.ahi ? "AHI" : "PAULA", P.rotor_real ? "REAL" : "MD", ctl_opt[P.control],
            P.port ? 0 : 1, P.hud);
    fprintf(f, "KEYS=%02X,%02X,%02X,%02X,%02X,%02X,%02X,%02X,%02X\nKEY_NEXTWEAPON=%02X\n",
            P.keys[0], P.keys[1], P.keys[2], P.keys[3], P.keys[4], P.keys[5], P.keys[6],
            P.keys[7], P.keys[8], P.keys[9]);
    fprintf(f, "PADBTN=%d,%d,%d,%d,%d\n", P.pad[0], P.pad[1], P.pad[2], P.pad[3], P.pad[4]);
    fclose(f);
}

/* ------------------------------------------------------- nazwy klawiszy */
static const struct { UBYTE code; const char *name; } keynames[] = {
    {0x00,"`"},{0x01,"1"},{0x02,"2"},{0x03,"3"},{0x04,"4"},{0x05,"5"},{0x06,"6"},{0x07,"7"},{0x08,"8"},
    {0x09,"9"},{0x0A,"0"},{0x0B,"-"},{0x0C,"="},{0x0D,"\\"},{0x0F,"Num 0"},
    {0x10,"Q"},{0x11,"W"},{0x12,"E"},{0x13,"R"},{0x14,"T"},{0x15,"Y"},{0x16,"U"},{0x17,"I"},{0x18,"O"},
    {0x19,"P"},{0x1A,"["},{0x1B,"]"},{0x1D,"Num 1"},{0x1E,"Num 2"},{0x1F,"Num 3"},
    {0x20,"A"},{0x21,"S"},{0x22,"D"},{0x23,"F"},{0x24,"G"},{0x25,"H"},{0x26,"J"},{0x27,"K"},{0x28,"L"},
    {0x29,";"},{0x2A,"'"},{0x2D,"Num 4"},{0x2E,"Num 5"},{0x2F,"Num 6"},
    {0x31,"Z"},{0x32,"X"},{0x33,"C"},{0x34,"V"},{0x35,"B"},{0x36,"N"},{0x37,"M"},{0x38,","},{0x39,"."},
    {0x3A,"/"},{0x3C,"Num ."},{0x3D,"Num 7"},{0x3E,"Num 8"},{0x3F,"Num 9"},
    {0x40,"Space"},{0x41,"Backspace"},{0x42,"Tab"},{0x43,"Num Enter"},{0x44,"Return"},{0x46,"Del"},
    {0x4A,"Num -"},{0x4C,"Cursor Up"},{0x4D,"Cursor Down"},{0x4E,"Cursor Right"},{0x4F,"Cursor Left"},
    {0x50,"F1"},{0x51,"F2"},{0x52,"F3"},{0x53,"F4"},{0x54,"F5"},{0x55,"F6"},{0x56,"F7"},{0x57,"F8"},
    {0x58,"F9"},{0x59,"F10"},{0x5A,"Num ("},{0x5B,"Num )"},{0x5C,"Num /"},{0x5D,"Num *"},{0x5E,"Num +"},
    {0x5F,"Help"},{0x60,"Left Shift"},{0x61,"Right Shift"},{0x62,"Caps Lock"},{0x63,"Ctrl"},
    {0x64,"Left Alt"},{0x65,"Right Alt"},{0x66,"Left Amiga"},{0x67,"Right Amiga"},
};
static char keybuf[10][24];
static const char *keyname(int a)
{
    UBYTE c = P.keys[a] & 0x7F;
    for (unsigned i = 0; i < sizeof keynames / sizeof keynames[0]; i++)
        if (keynames[i].code == c) { strcpy(keybuf[a], keynames[i].name); return keybuf[a]; }
    sprintf(keybuf[a], "$%02X", c);
    return keybuf[a];
}

/* ------------------------------------------------------------------ okno */
enum { G_OUT = 1, G_ROTOR, G_DEVICE, G_KEY0 = 10, G_CHG0 = 20, G_PORT = 40, G_HUD, G_PLAY, G_SAVE, G_QUIT, G_DEFAULT };
static struct Screen *scr;
static APTR vi;
static struct Gadget *glist, *g_keytxt[10], *g_chg[10], *g_port_g, *g_hud_g, *g_dev_g;
static struct Window *win;
static int waiting = -1;                          /* działanie czekające na klawisz */
static int waiting_pad = 0;                       /* 1 = czeka na przycisk pada CD32 */
static ULONG pad_prev = 0;
struct Library *LowLevelBase = NULL;
static void draw_lamps(int force);
static const char *padname(int a) { return (T == txt_pl ? padname_pl : padname_en)[P.pad[a - 4]]; }

/* Lampki przy wierszach (podgląd na żywo, 30.11.2026): świeci działanie, które
   gracz właśnie naciska (klawisz, joystick, pad), niebieska = broń wybrana
   dla joysticka (zmiana jak w grze). */
static WORD row_y[10];
static UBYTE lamp_key[10], lamp_joy[10], lamp_shown[10];
static int sel_weapon = 0;                        /* 0 A, 1 B, 2 C – jak g_weapon w grze */
static ULONG joy_prev = 0;
static int weapon_mode(void) { return P.control >= 1 && P.control <= 3; }
/* jak gra: misja zaczyna się z działkiem (GUN = A); JOY2A ma działko pod
   przyciskiem 1, drugi zaczyna od Hellfire (C) */
static void sel_reset(void) { sel_weapon = (P.control == 3) ? 2 : 0; }
static void sel_next(void)
{
    if (P.control == 3) sel_weapon = (sel_weapon == 2) ? 1 : 2;   /* JOY2A: przycisk 2 = C/B (Hellfire/Hydra) */
    else sel_weapon = (sel_weapon + 1) % 3;
}
static void draw_lamps(int force)
{
    struct RastPort *rp = win->RPort;
    for (int a = 0; a < 10; a++) {
        UBYTE st = (lamp_key[a] || lamp_joy[a]) ? 2 : (weapon_mode() && a == 4 + sel_weapon) ? 3 : 0;
        if (!force && st == lamp_shown[a]) continue;
        lamp_shown[a] = st;
        int x = 12, y = row_y[a] + 2;
        SetAPen(rp, st == 2 ? 2 : st == 3 ? 3 : 0);
        RectFill(rp, x, y, x + 7, y + 6);
        SetAPen(rp, 1);
        Move(rp, x, y); Draw(rp, x + 7, y); Draw(rp, x + 7, y + 6); Draw(rp, x, y + 6); Draw(rp, x, y);
    }
}

/* Odczyt joysticka / pada w oknie: lampki działań według trybu (jak input_joy w grze). */
struct Library *LowLevelBase;
static void poll_joy(void)
{
    memset(lamp_joy, 0, sizeof lamp_joy);
    if (P.control == 0 || !LowLevelBase) return;
    ULONG st = ReadJoyPort(P.port ? 0 : 1);
    ULONG rise = st & ~joy_prev; joy_prev = st;
    lamp_joy[0] = (st & JPF_JOY_UP) != 0;   lamp_joy[1] = (st & JPF_JOY_DOWN) != 0;
    lamp_joy[2] = (st & JPF_JOY_LEFT) != 0; lamp_joy[3] = (st & JPF_JOY_RIGHT) != 0;
    int red = (st & JPF_BUTTON_RED) != 0, blue = (st & JPF_BUTTON_BLUE) != 0;
    switch (P.control) {
    case 1: if (red) lamp_joy[4 + sel_weapon] = 1; break;                       /* JOY1 */
    case 2: if (red) lamp_joy[4 + sel_weapon] = 1;                              /* JOY2B */
            if (blue) lamp_joy[9] = 1;
            if (rise & JPF_BUTTON_BLUE) sel_next();
            break;
    case 3: if (red) lamp_joy[4] = 1; if (blue) lamp_joy[4 + sel_weapon] = 1; break;   /* JOY2A: 1 = Gun (A) */
    case 4: for (int k = 0; k < 5; k++) if (st & padbit[P.pad[k]]) lamp_joy[4 + k] = 1; break;
    }
}
static void open_lowlevel(void)
{
    if (P.control == 0) return;
    if (!LowLevelBase) LowLevelBase = OpenLibrary("lowlevel.library", 40);
    if (LowLevelBase)
        SetJoyPortAttrs(P.port ? 0 : 1, SJA_Type, P.control == 4 ? SJA_TYPE_GAMECTLR : SJA_TYPE_JOYSTK, TAG_DONE);
}
static WORD sec_y[3];                             /* ramki sekcji (y, do DrawBevelBox) */
static WORD sec_h[3];
static WORD win_w, row_h, lx;

/* Pole przy działaniu: czym je uruchamia wybrany tryb sterowania (użytkownik 2.12.2026);
   *edit = 1, gdy klawisz / przycisk pada można zmienić. */
static const char *field_text(int a, int *edit)
{
    int pl = T == txt_pl;
    const char *b1 = pl ? "Przycisk 1" : "Button 1", *b2 = pl ? "Przycisk 2" : "Button 2";
    *edit = 1;
    switch (P.control) {
    case 0: return keyname(a);                                       /* klawiatura */
    case 4:                                                          /* pad CD32 */
        if (a < 4) { *edit = 0; return pl ? "Krzyzak" : "D-pad"; }
        if (a < 9) return padname(a);
        *edit = 0; return "-";
    default:                                                         /* joystick */
        if (a < 4) { *edit = 0; return "Joystick"; }
        if (a >= 4 && a <= 6) {
            *edit = 0;
            if (P.control == 3) return a == 4 ? b1 : b2;             /* 1 działko, 2 Hellfire/Hydra */
            return b1;                                               /* wybrana broń */
        }
        if (a == 9 && P.control == 2) { *edit = 0; return b2; }      /* przycisk 2 = zmiana */
        return keyname(a);                                           /* mapa, pauza, zmiana: klawisz */
    }
}

static void set_disabled(void)
{
    int joy = P.control >= 1 && P.control <= 3;
    int nextw = P.control >= 1 && P.control <= 3;     /* zmiana broni tylko dla joysticka */
    GT_SetGadgetAttrs(g_port_g, win, NULL, GA_Disabled, P.control == 0, TAG_DONE);
    /* napis broni tylko dla joysticka: przy klawiaturze / padzie CD32 pole
       wyłączone i odznaczone (P.hud zostaje na powrót do joysticka) */
    GT_SetGadgetAttrs(g_hud_g, win, NULL, GA_Disabled, !joy, GTCB_Checked, joy && P.hud, TAG_DONE);
    for (int a = 0; a < 10; a++) {
        int edit, off = (a == 9 && !nextw);
        const char *t = field_text(a, &edit);
        GT_SetGadgetAttrs(g_keytxt[a], win, NULL, GA_Disabled, off, GTTX_Text, (ULONG)t, TAG_DONE);
        GT_SetGadgetAttrs(g_chg[a], win, NULL, GA_Disabled, off || !edit, TAG_DONE);
    }
}

static void show_key(int a)
{
    const char *t;
    int edit;
    if (waiting == a) t = waiting_pad ? T[T_PRESSPAD] : T[T_PRESS];
    else t = field_text(a, &edit);
    GT_SetGadgetAttrs(g_keytxt[a], win, NULL, GTTX_Text, (ULONG)t, TAG_DONE);
}

static void draw_frames(void)
{
    struct RastPort *rp = win->RPort;
    for (int i = 0; i < 2; i++)
        DrawBevelBox(rp, 8, sec_y[i], win_w - 16, sec_h[i], GT_VisualInfo, (ULONG)vi, GTBB_Recessed, TRUE, TAG_DONE);
    SetAPen(rp, 1);
    Move(rp, 16, sec_y[0] - 3); Text(rp, T[T_SOUND], strlen(T[T_SOUND]));
    Move(rp, 16, sec_y[1] - 3); Text(rp, T[T_CONTROL], strlen(T[T_CONTROL]));
    Move(rp, 20, sec_y[0] + 6 + rp->TxBaseline);
    Text(rp, T[T_OUTPUT], strlen(T[T_OUTPUT]));
    Move(rp, 20, sec_y[1] + 8 + rp->TxBaseline);
    Text(rp, T[T_DEVICE], strlen(T[T_DEVICE]));
    Move(rp, 16, sec_y[2] + rp->TxBaseline); Text(rp, T[T_NOTE], strlen(T[T_NOTE]));
}

static int open_window(void)
{
    struct TextAttr *ta;
    struct NewGadget ng;
    struct Gadget *g;
    scr = LockPubScreen(NULL);
    if (!scr) return 0;
    vi = GetVisualInfo(scr, TAG_DONE);
    ta = scr->Font;
    int fh = ta->ta_YSize;
    row_h = fh + 6;
    int top = scr->WBorTop + fh + 1;
    lx = 20;
    /* kolumna nazw działań według najdłuższej nazwy (czcionka ekranu); okno najwyżej 640 */
    int lw = 0;
    for (int a = 0; a < 10; a++) {
        const char *t = a < 9 ? ACT[a] : T[T_NEXTW];
        int w = TextLength(&scr->RastPort, (STRPTR)t, strlen(t));
        if (w > lw) lw = w;
    }
    int bw = 140, cw = 92;                        /* kolumna klawisza, przycisk „Zmień” */
    int bx = lx + 12 + lw + 10;                   /* lampka, nazwa, odstęp */
    if (bx < 140) bx = 140;
    win_w = bx + bw + 8 + cw + lx;
    if (win_w < 400) win_w = 400;
    if (win_w > 640) { bw -= win_w - 640; win_w = 640; }

    g = CreateContext(&glist);
    memset(&ng, 0, sizeof ng);
    ng.ng_TextAttr = ta; ng.ng_VisualInfo = vi;

    int y = top + fh + 10;
    sec_y[0] = y - 4;
    ng.ng_LeftEdge = 110; ng.ng_TopEdge = y + 2; ng.ng_Width = 17; ng.ng_Height = fh + 1;
    ng.ng_GadgetText = NULL; ng.ng_GadgetID = G_OUT; ng.ng_Flags = PLACETEXT_RIGHT;
    g = CreateGadget(MX_KIND, g, &ng, GTMX_Labels, (ULONG)out_lbl, GTMX_Active, P.ahi,
                     GTMX_Spacing, 4, TAG_DONE);
    y += 2 * (fh + 5) + 6;
    ng.ng_LeftEdge = lx; ng.ng_TopEdge = y; ng.ng_Width = 26; ng.ng_Height = fh + 4;
    ng.ng_GadgetText = (UBYTE *)T[T_ROTOR]; ng.ng_GadgetID = G_ROTOR; ng.ng_Flags = PLACETEXT_RIGHT;
    g = CreateGadget(CHECKBOX_KIND, g, &ng, GTCB_Checked, P.rotor_real, TAG_DONE);
    y += row_h + 6;
    sec_h[0] = y - sec_y[0];

    y += fh + 10;
    sec_y[1] = y - 4;
    y += fh + 6;                                  /* napis „Urządzenie:” nad menu (draw_frames) */
    ng.ng_LeftEdge = lx; ng.ng_TopEdge = y; ng.ng_Width = win_w - 2 * lx; ng.ng_Height = fh + 6;
    ng.ng_GadgetText = NULL; ng.ng_GadgetID = G_DEVICE; ng.ng_Flags = 0;
    g = g_dev_g = CreateGadget(CYCLE_KIND, g, &ng, GTCY_Labels, (ULONG)(T == txt_pl ? dev_pl : dev_en),
                     GTCY_Active, P.control, TAG_DONE);
    y += row_h + 8;
    for (int a = 0; a < 10; a++) {
        ng.ng_LeftEdge = bx; ng.ng_TopEdge = y; ng.ng_Width = bw; ng.ng_Height = fh + 4;
        ng.ng_GadgetText = (UBYTE *)(a < 9 ? ACT[a] : T[T_NEXTW]); ng.ng_GadgetID = G_KEY0 + a;
        ng.ng_Flags = PLACETEXT_LEFT;
        row_y[a] = y;
        g = g_keytxt[a] = CreateGadget(TEXT_KIND, g, &ng, GTTX_Text, (ULONG)keyname(a), GTTX_Border, TRUE, TAG_DONE);
        ng.ng_LeftEdge = bx + bw + 8; ng.ng_Width = cw; ng.ng_GadgetText = (UBYTE *)T[T_CHANGE];
        ng.ng_GadgetID = G_CHG0 + a; ng.ng_Flags = PLACETEXT_IN;
        g = g_chg[a] = CreateGadget(BUTTON_KIND, g, &ng, TAG_DONE);
        y += row_h;
    }
    y += 4;
    ng.ng_LeftEdge = bx; ng.ng_TopEdge = y; ng.ng_Width = bw + 8 + cw; ng.ng_Height = fh + 6;
    ng.ng_GadgetText = (UBYTE *)T[T_PORT]; ng.ng_GadgetID = G_PORT; ng.ng_Flags = PLACETEXT_LEFT;
    g = g_port_g = CreateGadget(CYCLE_KIND, g, &ng, GTCY_Labels, (ULONG)(T == txt_pl ? port_pl : port_en),
                                GTCY_Active, P.port, TAG_DONE);
    y += row_h + 4;
    ng.ng_LeftEdge = lx; ng.ng_TopEdge = y; ng.ng_Width = 26; ng.ng_Height = fh + 4;
    ng.ng_GadgetText = (UBYTE *)T[T_HUD]; ng.ng_GadgetID = G_HUD; ng.ng_Flags = PLACETEXT_RIGHT;
    g = g_hud_g = CreateGadget(CHECKBOX_KIND, g, &ng, GTCB_Checked, P.hud, TAG_DONE);
    ng.ng_LeftEdge = bx + bw + 8; ng.ng_TopEdge = y; ng.ng_Width = cw; ng.ng_Height = fh + 4;
    ng.ng_GadgetText = (UBYTE *)T[T_DEFAULT]; ng.ng_GadgetID = G_DEFAULT; ng.ng_Flags = PLACETEXT_IN;
    g = CreateGadget(BUTTON_KIND, g, &ng, TAG_DONE);
    y += row_h + 6;
    sec_h[1] = y - sec_y[1];

    y += 6;
    sec_y[2] = y;
    y += fh + 8;
    int bwid = (win_w - 16 - 2 * 12) / 3;
    const int ids[3] = { G_PLAY, G_SAVE, G_QUIT };
    const int tx[3] = { T_PLAY, T_SAVE, T_QUIT };
    for (int i = 0; i < 3; i++) {
        ng.ng_LeftEdge = 8 + i * (bwid + 12); ng.ng_TopEdge = y; ng.ng_Width = bwid; ng.ng_Height = fh + 8;
        ng.ng_GadgetText = (UBYTE *)T[tx[i]]; ng.ng_GadgetID = ids[i]; ng.ng_Flags = PLACETEXT_IN;
        g = CreateGadget(BUTTON_KIND, g, &ng, TAG_DONE);
    }
    y += fh + 8 + 8 + scr->WBorBottom;
    if (!g) return 0;

    win = OpenWindowTags(NULL, WA_Title, (ULONG)T[T_TITLE], WA_Gadgets, (ULONG)glist,
                         WA_Left, (scr->Width - win_w) / 2, WA_Top, (scr->Height - y) / 3,
                         WA_Width, win_w, WA_Height, y,
                         WA_DragBar, TRUE, WA_DepthGadget, TRUE, WA_CloseGadget, TRUE, WA_Activate, TRUE,
                         WA_PubScreen, (ULONG)scr,
                         WA_IDCMP, IDCMP_CLOSEWINDOW | IDCMP_GADGETUP | IDCMP_GADGETDOWN | IDCMP_RAWKEY |
                                   IDCMP_REFRESHWINDOW | IDCMP_INTUITICKS |
                                   MXIDCMP | CYCLEIDCMP | BUTTONIDCMP | CHECKBOXIDCMP,
                         TAG_DONE);
    if (!win) return 0;
    GT_RefreshWindow(win, NULL);
    draw_frames();
    set_disabled();
    memset(lamp_key, 0, sizeof lamp_key);
    sel_reset(); open_lowlevel();
    draw_lamps(1);
    return 1;
}

static void close_window(void)
{
    if (win) { CloseWindow(win); win = NULL; }
    if (glist) { FreeGadgets(glist); glist = NULL; }
    if (vi) { FreeVisualInfo(vi); vi = NULL; }
    if (scr) { UnlockPubScreen(NULL, scr); scr = NULL; }
}

static int run_game(void)
{
    char cmd[768], dir[256] = "";
    /* Pełna ścieżka katalogu gry: „PROGDIR:” w poleceniu dla SystemTags
       rozwiązuje nowa powłoka, nie ten program – wtedy system prosił
       o „volume PROGDIR” (System Request, Amiga 2, 30.11.2026). */
    BPTR pd = GetProgramDir();
    if (!pd || !NameFromLock(pd, (STRPTR)dir, sizeof dir - 2)) strcpy(dir, "PROGDIR:");
    int dl = strlen(dir);
    if (dl && dir[dl - 1] != ':' && dir[dl - 1] != '/') { dir[dl++] = '/'; dir[dl] = 0; }
    /* ROM gracza: rom/urbanstrike.md (albo nazwa z No-Intro), zapas: w szufladzie gry */
    static const char *const romname[3] = { "rom/urbanstrike.md", "rom/Urban Strike (USA, Europe).md", "urbanstrike.md" };
    char rom[300] = "";
    for (int i = 0; i < 3 && !rom[0]; i++) {
        char p[300];
        snprintf(p, sizeof p, "%s%s", dir, romname[i]);
        BPTR l = Lock((STRPTR)p, ACCESS_READ);
        if (!l) continue;
        struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
        if (fib && Examine(l, fib) && fib->fib_DirEntryType < 0 && fib->fib_Size == 2097152) strcpy(rom, p);
        if (fib) FreeDosObject(DOS_FIB, fib);
        UnLock(l);
    }
    if (!rom[0]) return 2;
    snprintf(cmd, sizeof cmd,
             "\"%sUrbanStrikeNative\" \"%s\" bootstart 20000000 2000000000 NODEAD Z80FLAG "
             "TRACE=none CLUT \"SOUND=%ssounds\" SNDOUT=%s ROTOR=%s CONTROL=%s "
             "KEYS=%02X,%02X,%02X,%02X,%02X,%02X,%02X,%02X,%02X KEY_NEXTWEAPON=%02X JOYPORT=%d WEAPONHUD=%d "
             "PADBTN=%d,%d,%d,%d,%d",
             dir, rom, dir, P.ahi ? "AHI" : "PAULA", P.rotor_real ? "REAL" : "MD", ctl_opt[P.control],
             P.keys[0], P.keys[1], P.keys[2], P.keys[3], P.keys[4], P.keys[5], P.keys[6], P.keys[7], P.keys[8],
             P.keys[9], P.port ? 0 : 1, P.hud, P.pad[0], P.pad[1], P.pad[2], P.pad[3], P.pad[4]);
    /* Gra startuje asynchronicznie, a okno startowe się zamyka (użytkownik 1.12.2026).
       Osobne uchwyty NIL: na wejście i wyjście – przy SYS_Asynch zamyka je system,
       gdy gra się skończy; tu tylko wtedy, gdy nie wystartowała. */
    BPTR nin = Open("NIL:", MODE_OLDFILE), nout = Open("NIL:", MODE_NEWFILE);
    if (!nin || !nout) { if (nin) Close(nin); if (nout) Close(nout); return 0; }
    LONG rc = SystemTags(cmd, SYS_Input, (ULONG)nin, SYS_Output, (ULONG)nout, SYS_Asynch, TRUE,
                         NP_StackSize, 65536, TAG_DONE);
    if (rc == -1) { Close(nin); Close(nout); return 0; }
    return 1;
}

int main(void)
{
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    GadToolsBase = OpenLibrary("gadtools.library", 39);
    LocaleBase = (struct LocaleBase *)OpenLibrary("locale.library", 38);
    if (!IntuitionBase || !GfxBase || !GadToolsBase) goto out;
    if (LocaleBase) {
        struct Locale *loc = OpenLocale(NULL);
        if (loc) {
            const char *n = (const char *)loc->loc_LanguageName;
            if (n && (n[0] == 'p' || n[0] == 'P') && (n[1] == 'o' || n[1] == 'O')) { T = txt_pl; ACT = act_pl; }
            CloseLocale(loc);
        }
    }
    prefs_load();

    for (;;) {
        if (!open_window()) break;
        int done = 0, play = 0;
        {   /* test bez myszy: zmienna ENV:UrbanStrikeAutoPlay = od razu „Graj” (bez zapisu ustawień) */
            char ap[8];
            if (GetVar((STRPTR)"UrbanStrikeAutoPlay", (STRPTR)ap, sizeof ap, GVF_GLOBAL_ONLY) > 0 && run_game() == 1) done = 1;
        }
        while (!done) {
            /* Ctrl-C (AmiAgent stop, Break) zamyka okno jak gadżet zamknięcia */
            ULONG got = Wait((1UL << win->UserPort->mp_SigBit) | SIGBREAKF_CTRL_C);
            if (got & SIGBREAKF_CTRL_C) { done = 1; break; }
            struct IntuiMessage *m;
            while ((m = GT_GetIMsg(win->UserPort))) {
                ULONG cls = m->Class; UWORD code = m->Code;
                struct Gadget *gad = (struct Gadget *)m->IAddress;
                GT_ReplyIMsg(m);
                if (cls == IDCMP_REFRESHWINDOW) {
                    GT_BeginRefresh(win); draw_frames(); draw_lamps(1); GT_EndRefresh(win, TRUE);
                } else if (cls == IDCMP_CLOSEWINDOW) done = 1;
                else if (cls == IDCMP_RAWKEY && waiting >= 0 && !(code & 0x80)) {
                    int a = waiting; waiting = -1;
                    if ((code & 0x7F) != 0x45 && !waiting_pad) P.keys[a] = (UBYTE)(code & 0x7F);   /* Esc = anuluj */
                    waiting_pad = 0;
                    show_key(a);
                } else if (cls == IDCMP_RAWKEY && waiting < 0) {
                    int down = !(code & 0x80), k = code & 0x7F;
                    for (int a = 0; a < 10; a++) {
                        if (P.keys[a] != k) continue;
                        if (a < 4 && P.control != 0) continue;           /* kierunki z urządzenia */
                        lamp_key[a] = (UBYTE)down;
                        if (a == 9 && down && (P.control == 1 || P.control == 3)) sel_next();
                    }
                    draw_lamps(0);
                } else if (cls == IDCMP_INTUITICKS && waiting < 0) {
                    poll_joy(); draw_lamps(0);
                } else if (cls == IDCMP_INTUITICKS && waiting >= 0 && waiting_pad && LowLevelBase) {
                    ULONG st = ReadJoyPort(P.port ? 0 : 1);   /* przycisk pada: nowo wciśnięty */
                    ULONG rise = st & ~pad_prev; pad_prev = st;
                    for (int b = 0; b < 7; b++) if (rise & padbit[b]) {
                        int a = waiting; waiting = -1; waiting_pad = 0;
                        P.pad[a - 4] = (UBYTE)b; show_key(a);
                        break;
                    }
                } else if (cls == IDCMP_GADGETUP || cls == IDCMP_GADGETDOWN) {
                    int id = gad->GadgetID;
                    if (id == G_OUT) P.ahi = code;
                    else if (id == G_ROTOR) P.rotor_real = (gad->Flags & GFLG_SELECTED) != 0;
                    /* Listy (cycle) tylko przy GADGETUP i z wartością odczytaną z gadżetu
                       (2.12.2026, Amiga 2: pola trybu „1 Gun + 2 Hellfire/Hydra” przy napisie
                       „1 Fire + 2 Change” – zdarzenie listy z innym kodem niż pokazana pozycja,
                       np. przy rozwijanej liście cycle w OS 3.2 zamkniętej bez wyboru). */
                    else if (id == G_DEVICE && cls == IDCMP_GADGETUP) {
                        LONG act = P.control;
                        GT_GetGadgetAttrs(g_dev_g, win, NULL, GTCY_Active, (ULONG)&act, TAG_DONE);
                        if (act >= 0 && act <= 4) P.control = (int)act;
                        set_disabled(); sel_reset(); open_lowlevel();
                        memset(lamp_key, 0, sizeof lamp_key); draw_lamps(1);
                    }
                    else if (id == G_PORT && cls == IDCMP_GADGETUP) {
                        LONG act = P.port;
                        GT_GetGadgetAttrs(g_port_g, win, NULL, GTCY_Active, (ULONG)&act, TAG_DONE);
                        P.port = (act == 1); open_lowlevel();
                    }
                    else if (id == G_HUD) P.hud = (gad->Flags & GFLG_SELECTED) != 0;
                    else if (id >= G_CHG0 && id < G_CHG0 + 10) {
                        if (waiting >= 0) { int o = waiting; waiting = -1; waiting_pad = 0; show_key(o); }
                        waiting = id - G_CHG0;
                        if (P.control == 4 && waiting >= 4 && waiting <= 8) {   /* pad CD32: czekaj na przycisk */
                            if (!LowLevelBase) LowLevelBase = OpenLibrary("lowlevel.library", 40);
                            if (LowLevelBase) {
                                SetJoyPortAttrs(P.port ? 0 : 1, SJA_Type, SJA_TYPE_GAMECTLR, TAG_DONE);
                                pad_prev = ReadJoyPort(P.port ? 0 : 1);
                                waiting_pad = 1;
                            }
                        }
                        show_key(waiting);
                    }
                    else if (id == G_DEFAULT) {
                        memcpy(P.keys, def_keys, sizeof P.keys);
                        memcpy(P.pad, def_pad, sizeof P.pad);
                        P.hud = 1; P.port = 0; waiting = -1; waiting_pad = 0;
                        GT_SetGadgetAttrs(g_hud_g, win, NULL, GTCB_Checked, 1, TAG_DONE);
                        GT_SetGadgetAttrs(g_port_g, win, NULL, GTCY_Active, 0, TAG_DONE);
                        for (int a = 4; a < 10; a++) show_key(a);
                        set_disabled();
                    }
                    else if (id == G_SAVE) prefs_save();
                    else if (id == G_PLAY) {
                        /* Play: gra startuje asynchronicznie, a program startowy się
                           zamyka (użytkownik 1.12.2026; wcześniej okno czekało w czasie
                           gry z zajętym wskaźnikiem). Brak ROM-u albo gra nie ruszyła:
                           requester, okno zostaje. */
                        prefs_save();
                        int ok = run_game();
                        waiting = -1; waiting_pad = 0;
                        if (ok != 1) {                        /* 0 nie ruszyła, 2 brak ROM-u */
                            struct EasyStruct es = { sizeof(struct EasyStruct), 0, (UBYTE *)"Urban Strike",
                                                     (UBYTE *)T[ok == 2 ? T_NOROM : T_NOGAME], (UBYTE *)"OK" };
                            EasyRequestArgs(win, &es, NULL, NULL);
                            ActivateWindow(win);
                            break;                            /* gra nie ruszyła – okno zostaje */
                        }
                        done = 1;                             /* gra ruszyła: koniec programu startowego */
                        break;
                    }
                    else if (id == G_QUIT) done = 1;
                }
            }
        }
        close_window();
        if (!play) break;
        int r = run_game();
        if (r != 1) {
            struct EasyStruct es = { sizeof(struct EasyStruct), 0, (UBYTE *)"Urban Strike",
                                     (UBYTE *)T[r == 2 ? T_NOROM : T_NOGAME], (UBYTE *)"OK" };
            EasyRequestArgs(NULL, &es, NULL, NULL);
        }
    }
out:
    close_window();
    if (LowLevelBase) {
        SetJoyPortAttrs(P.port ? 0 : 1, SJA_Reinitialize, TRUE, TAG_DONE);
        CloseLibrary(LowLevelBase);
    }
    if (LocaleBase) CloseLibrary((struct Library *)LocaleBase);
    if (GadToolsBase) CloseLibrary(GadToolsBase);
    if (GfxBase) CloseLibrary((struct Library *)GfxBase);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
    return 0;
}
