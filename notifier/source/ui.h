// What the notifier shows: the notification light, a banner over the game, HOME Menu notifications,
// and the list opened with the hotkey in a game (adapted from 3DS Achievements' menu.c, GPLv3).
#ifndef NOTIFIER_UI_H
#define NOTIFIER_UI_H

#include <3ds.h>
#include <stdbool.h>

#include "common.h"
#include "discord.h"

// The buttons that open the list in a game: L + R + Down unless TriCord's settings chose others
// (hotkey.txt: the buttons as a hex mask of KEY_*, 2 to 4 of the 12 buttons).
#define HOTKEY_DEFAULT  (KEY_L | KEY_R | KEY_DDOWN)
#define HOTKEY_PATH     NOTIFIER_DIR "/hotkey.txt"
#define INBOX_MAX       30

typedef struct
{
    Note note;
    bool read;
} InboxEntry;

// The inbox shared with TriCord (inbox.txt): loaded at start, kept in memory, rewritten on change.
void Inbox_Load(void);
void Inbox_Add(const Note *n);
void Inbox_MarkAllRead(void);
int  Inbox_Unread(void);
void Inbox_Reload(void);    // TriCord ran (and imported / cleared it)

void Ui_Light(bool on);
// One short blue flash (the notifier took over, or a test): plays once, the light is off afterwards.
void Ui_Flash(void);
// Every loop: ends a flash, and writes the unread light again now and then (the system may have replaced it).
void Ui_LedTick(void);
// TriCord runs: it owns the light now (nothing is written until Ui_Light / Ui_Flash).
void Ui_LedRelease(void);
// The game is the active applet (not the HOME Menu).
bool Ui_GameInFront(void);
// Banner across the top of the bottom screen, ~5 s (blocks).
void Ui_Banner(const Note *n, int unread);
void Ui_HomeNotification(const Note *n, u64 appTitleId);
u32  Ui_Buttons(void);
bool Ui_HotkeyHeld(void);
// Reads hotkey.txt (the default when missing or not 2 to 4 buttons).
void Ui_LoadHotkey(void);
u32  Ui_Hotkey(void);
// The active applet (APPID_APPLICATION, APPID_HOMEMENU...), false if APT can't be asked.
bool Ui_ActiveApplet(u32 *active);
// The list, over the paused game or HOME Menu (process: its handle; home: it is the HOME Menu).
// True when the user asked to open TriCord (the process runs again by then: see Ui_OpenApp).
bool Ui_Menu(Handle process, bool home);
// Starts TriCord through the HOME Menu, as an application jump (the running game is closed first).
Result Ui_OpenApp(u64 titleId);

#endif
