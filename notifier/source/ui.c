#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "overlay.h"

// Luma3DS kernel extension (csvc.s).
Result svcCustomBackdoor(void *func, ...);
Result svcControlProcess(Handle process, u32 op, u32 varg2, u32 varg3);
Result svcControlService(u32 op, Handle *out, const char *name);
#define PROCESSOP_SCHEDULE_THREADS  5       // lock (1) / unlock (0) all of a process's threads

// PAD (physical 0x10146000) at its IO virtual address; notifier.rsf maps 0x1EC00000-0x1ECFFFFF.
#define PAD_REG             (*(vu32 *)0x1EC46000u)
#define TICK_NS             (16 * 1000 * 1000LL)
#define REDRAW_MS           100

#define WIDTH       320
#define HEIGHT      240
#define HEADER_H    22
#define ROW_H       47
#define ROWS        4
#define FOOTER_Y    (HEADER_H + ROWS * ROW_H + 2)

static const Rgb WHITE = { 255, 255, 255 };
static const Rgb BLURPLE = { 88, 101, 242 };
static const Rgb GREY = { 150, 152, 160 };
static const Rgb LIGHT = { 210, 212, 218 };
static const Rgb PANEL = { 43, 45, 49 };
static const Rgb HEADER = { 30, 31, 34 };

static u32        g_hotkey = HOTKEY_DEFAULT;
static InboxEntry g_inbox[INBOX_MAX];
static int        g_inboxCount;
// One buffer for reading and writing inbox.txt (never both at once).
static char       g_inboxText[INBOX_MAX * (NOTE_TEXT_MAX + NOTE_NAME_MAX + 100)];

// ---- inbox ---------------------------------------------------------------------------------------

static void Clean(char *s)
{
    for (; *s; s++)
        if (*s == '\t' || *s == '\n' || *s == '\r')
            *s = ' ';
}

static void SaveInbox(void)
{
    char *text = g_inboxText;
    const size_t textSize = sizeof(g_inboxText);
    int n = 0;
    for (int i = 0; i < g_inboxCount && n < (int)textSize - 400; i++)
    {
        const Note *e = &g_inbox[i].note;
        n += snprintf(text + n, textSize - n, "%d\t%s\t%s\t%s\t%d\t%s\t%s\n", g_inbox[i].read ? 1 : 0,
                      e->messageId, e->channelId, e->guildId, e->direct ? 1 : 0, e->author, e->text);
    }
    File_Write(NOTIFIER_INBOX, text, (u32)n);
}

void Inbox_Load(void)
{
    char *text = g_inboxText;
    const size_t textSize = sizeof(g_inboxText);
    u32 length = 0;
    g_inboxCount = 0;
    if (!File_Read(NOTIFIER_INBOX, text, textSize, &length))
        return;
    char *save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line != NULL && g_inboxCount < INBOX_MAX;
         line = strtok_r(NULL, "\n", &save))
    {
        char *fields[7] = { 0 };
        int f = 0;
        for (char *p = line; f < 7; f++)
        {
            fields[f] = p;
            char *tab = strchr(p, '\t');
            if (tab == NULL)
            {
                f++;
                break;
            }
            *tab = '\0';
            p = tab + 1;
        }
        if (f < 7)
            continue;
        InboxEntry *e = &g_inbox[g_inboxCount++];
        memset(e, 0, sizeof(*e));
        e->read = fields[0][0] == '1';
        snprintf(e->note.messageId, sizeof(e->note.messageId), "%s", fields[1]);
        snprintf(e->note.channelId, sizeof(e->note.channelId), "%s", fields[2]);
        snprintf(e->note.guildId, sizeof(e->note.guildId), "%s", fields[3]);
        e->note.direct = fields[4][0] == '1';
        snprintf(e->note.author, sizeof(e->note.author), "%s", fields[5]);
        snprintf(e->note.text, sizeof(e->note.text), "%s", fields[6]);
    }
}

void Inbox_Reload(void)
{
    Inbox_Load();
}

void Inbox_Add(const Note *n)
{
    for (int i = 0; i < g_inboxCount; i++)
        if (strcmp(g_inbox[i].note.messageId, n->messageId) == 0)
            return;
    // Newest first; the oldest falls off.
    if (g_inboxCount == INBOX_MAX)
        g_inboxCount--;
    memmove(&g_inbox[1], &g_inbox[0], g_inboxCount * sizeof(InboxEntry));
    g_inbox[0].note = *n;
    g_inbox[0].read = false;
    Clean(g_inbox[0].note.author);
    Clean(g_inbox[0].note.text);
    g_inboxCount++;
    SaveInbox();
}

void Inbox_MarkAllRead(void)
{
    for (int i = 0; i < g_inboxCount; i++)
        g_inbox[i].read = true;
    SaveInbox();
}

int Inbox_Unread(void)
{
    int n = 0;
    for (int i = 0; i < g_inboxCount; i++)
        n += !g_inbox[i].read;
    return n;
}

// ---- light, applet, buttons ----------------------------------------------------------------------

// ---- notification light (the way 3DS Recorder drives it) -----------------------------------------
//
// ptm:sysm SetInfoLEDPattern first: the system's news module sets the light that way, and its 24
// sessions are shared. mcu::HWC has a single session that the HOME Menu, a battery patch or another
// module may hold; it is only opened for a moment when ptm refuses.
// Measured by 3DS Recorder on an Old 3DS: a pattern played once (loop delay 0xFF) is too fast to see,
// so every signal here is a looping pattern that the notifier itself turns off later (Ui_LedTick).
// The light is the system's too (a StreetPass or HOME Menu notification puts its own and turns it
// off): while something is unread, it is written again every 16 s, the length of the breath.

#define LED_KEEP_MS     16000
#define FLASH_MS        1500

static bool s_ptmOk;
static u64  s_ledWritten;   // osGetTime() of the last write
static u64  s_flashUntil;   // a steady flash runs until then
static bool s_breathing;    // the unread light is on

static void LedWrite(const InfoLedPattern *p)
{
    if (!s_ptmOk)
    {
        srvSetBlockingPolicy(true);
        s_ptmOk = R_SUCCEEDED(ptmSysmInit());
        srvSetBlockingPolicy(false);
    }
    if (s_ptmOk)
    {
        u32 *ipc = getThreadCommandBuffer();
        ipc[0] = IPC_MakeHeader(0x801, 25, 0);     // PTMSYSM:SetInfoLEDPattern
        memcpy(&ipc[1], p, sizeof(*p));
        Result rc = svcSendSyncRequest(*ptmSysmGetSessionHandle());
        if (R_SUCCEEDED(rc))
            rc = (Result)ipc[1];
        if (R_SUCCEEDED(rc))
        {
            s_ledWritten = osGetTime();
            return;
        }
        Log("light: ptm:sysm %08lX, trying mcu::HWC", rc);
    }
    Handle session = 0;
    srvSetBlockingPolicy(true);     // a taken port fails at once instead of blocking
    Result res = srvGetServiceHandle(&session, "mcu::HWC");
    for (int i = 0; R_FAILED(res) && i < 3; i++)
    {
        svcSleepThread(2 * 1000 * 1000);
        res = srvGetServiceHandle(&session, "mcu::HWC");
    }
    srvSetBlockingPolicy(false);
    if (R_FAILED(res))
        res = svcControlService(0, &session, "mcu::HWC");   // Luma: share the session someone holds
    if (R_SUCCEEDED(res))
    {
        u32 *ipc = getThreadCommandBuffer();
        ipc[0] = IPC_MakeHeader(0xA, 25, 0);       // MCUHWC:SetInfoLedPattern
        memcpy(&ipc[1], p, sizeof(*p));
        res = svcSendSyncRequest(session);
        if (R_SUCCEEDED(res))
            res = (Result)ipc[1];
        svcCloseHandle(session);
    }
    if (R_SUCCEEDED(res))
        s_ledWritten = osGetTime();
    else
        Log("light: mcu::HWC %08lX", res);
}

static void LedSolid(u8 r, u8 g, u8 b)
{
    InfoLedPattern p;
    memset(&p, 0, sizeof(p));
    p.delay = 0x10;
    p.smoothing = 0;
    p.loopDelay = 0;
    memset(p.redPattern, r, 32);
    memset(p.greenPattern, g, 32);
    memset(p.bluePattern, b, 32);
    LedWrite(&p);
}

// Slow blue breath: 32 steps of 8/16 s (16 s), as 3DS Recorder's recording light.
static void LedBreath(void)
{
    InfoLedPattern p;
    memset(&p, 0, sizeof(p));
    p.delay = 0x08;
    p.smoothing = 0x40;
    p.loopDelay = 0;
    for (u32 i = 0; i < 32; i++)
    {
        const u32 t = i <= 16 ? i : 32 - i;   // 0..16..0
        p.bluePattern[i] = (u8)(8 + t * 247 / 16);
        p.greenPattern[i] = (u8)(t * 40 / 16);
    }
    LedWrite(&p);
}

void Ui_Light(bool on)
{
    s_breathing = on;
    s_flashUntil = 0;
    if (on)
        LedBreath();
    else
        LedSolid(0, 0, 0);
}

void Ui_Flash(void)
{
    s_flashUntil = osGetTime() + FLASH_MS;
    LedSolid(0, 0, 0xFF);
}

void Ui_LedTick(void)
{
    u64 now = osGetTime();
    if (s_flashUntil != 0)
    {
        if (now < s_flashUntil)
            return;
        s_flashUntil = 0;
        if (s_breathing)
            LedBreath();
        else
            LedSolid(0, 0, 0);
        return;
    }
    if (s_breathing && now - s_ledWritten >= LED_KEEP_MS)
        LedBreath();
}


bool Ui_ActiveApplet(u32 *active)
{
    static const char *const names[] = { "APT:A", "APT:U", "APT:S" };
    Handle apt = 0;

    *active = 0;
    srvSetBlockingPolicy(true);     // fail rather than wait when a port is full
    for (u32 i = 0; i < 3 && apt == 0; i++)
        if (R_FAILED(srvGetServiceHandle(&apt, names[i])))
            apt = 0;
    srvSetBlockingPolicy(false);
    if (apt == 0)
        return false;

    // GetAppletManInfo(APTPOS_NONE): [5] is the active applet.
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(0x5, 1, 0);
    cmd[1] = (u32)APTPOS_NONE;
    Result res = svcSendSyncRequest(apt);
    if (R_SUCCEEDED(res))
        res = (Result)cmd[1];
    if (R_SUCCEEDED(res))
        *active = cmd[5];
    svcCloseHandle(apt);
    return R_SUCCEEDED(res);
}

bool Ui_GameInFront(void)
{
    u32 active = 0;
    return !Ui_ActiveApplet(&active) || active == APPID_APPLICATION;   // unknown: as Achievements, a game
}

// The buttons, active low, read straight from the PAD register mapped by notifier.rsf's IORegisterMapping
// (as 3DS Recorder: no kernel call needed).
u32 Ui_Buttons(void)
{
    return ~PAD_REG & 0xFFFu;
}

bool Ui_HotkeyHeld(void)
{
    return (Ui_Buttons() & g_hotkey) == g_hotkey;
}

u32 Ui_Hotkey(void)
{
    return g_hotkey;
}

void Ui_LoadHotkey(void)
{
    char text[32];
    u32 length = 0;
    u32 keys = 0;
    if (File_Read(HOTKEY_PATH, text, sizeof(text), &length) && length > 0)
        keys = (u32)strtoul(text, NULL, 16) & 0xFFF;
    int count = __builtin_popcount(keys);
    u32 wanted = (count >= 2 && count <= 4) ? keys : HOTKEY_DEFAULT;
    if (wanted != g_hotkey)
        Log("hotkey: %03lX", (unsigned long)wanted);
    g_hotkey = wanted;
}

// ---- banner and HOME Menu ------------------------------------------------------------------------

void Ui_Banner(const Note *n, int unread)
{
    char title[96], text[160], right[16], author[NOTE_NAME_MAX];
    Text_ToAscii(n->author, author, sizeof(author));
    snprintf(title, sizeof(title), "TriCord - %s%s", author[0] ? author : "Discord", n->direct ? " (DM)" : "");
    Text_ToAscii(n->text, text, sizeof(text));
    snprintf(right, sizeof(right), unread > 1 ? "%d" : "", unread);
    Overlay_Show(title, text, right, 5000);
}

void Ui_HomeNotification(const Note *n, u64 appTitleId)
{
    u16 title[32], message[256];
    char head[96], body[300];

    snprintf(head, sizeof(head), "%s", n->author[0] ? n->author : "TriCord");
    snprintf(body, sizeof(body), "%s%s\n\nTriCord", n->direct ? "(DM) " : "", n->text);
    memset(title, 0, sizeof(title));
    memset(message, 0, sizeof(message));
    ssize_t tl = utf8_to_utf16(title, (const u8 *)head, 31);
    ssize_t ml = utf8_to_utf16(message, (const u8 *)body, 255);
    if (tl < 0 || ml < 0)
        return;
    if (tl > 31)
        tl = 31;
    if (ml > 255)
        ml = 255;

    srvSetBlockingPolicy(true);
    Result res = newsInit();
    srvSetBlockingPolicy(false);
    if (R_FAILED(res))
    {
        Log("news: %08lX", res);
        return;
    }
    res = NEWS_AddNotification(title, (u32)tl, message, (u32)ml, NULL, 0, false);
    u32 total = 0;
    NotificationHeader header;
    // Ties it to TriCord so the Notifications applet can start it (checked to be ours first).
    if (R_SUCCEEDED(res) && appTitleId != 0 && R_SUCCEEDED(NEWS_GetTotalNotifications(&total)) && total > 0 &&
        R_SUCCEEDED(NEWS_GetNotificationHeader(total - 1, &header)) &&
        memcmp(header.title, title, (size_t)tl * sizeof(u16)) == 0)
    {
        header.processID = appTitleId;
        header.jumpParam = 0;
        NEWS_SetNotificationHeader(total - 1, &header);
    }
    newsExit();
    if (R_FAILED(res))
        Log("news add: %08lX", res);
}


// ---- the list ------------------------------------------------------------------------------------

static void Draw(int selected, int scroll, bool confirm, bool home)
{
    static OverlayItem items[OVERLAY_MAX_ITEMS];
    static char lines[ROWS * 3 + 4][120];
    int n = 0, l = 0;
    int unread = Inbox_Unread();

    items[n++] = (OverlayItem){ 0, 0, WIDTH, HEIGHT, PANEL, NULL, NULL, 0, 0 };
    items[n++] = (OverlayItem){ 0, 0, WIDTH, HEADER_H, HEADER, NULL, NULL, 0, 0 };
    snprintf(lines[l], sizeof(lines[l]), unread > 0 ? "TriCord - Notifications (%d)" : "TriCord - Notifications",
             unread);
    items[n++] = (OverlayItem){ 8, 4, 0, 0, WHITE, lines[l++], NULL, 0, 0 };

    if (confirm)
    {
        items[n++] = (OverlayItem){ 16, 70, WIDTH - 32, 100, HEADER, NULL, NULL, 0, 0 };
        items[n++] = (OverlayItem){ 16, 70, WIDTH - 32, 100, BLURPLE, NULL, NULL, 2, 8 };
        // TriCord is started the way an application jumps to another (APT, Ui_OpenApp): the HOME Menu
        // closes the game and starts TriCord itself, so HOME and "Close" keep working afterwards.
        // Never NS_RebootToTitle: a title booted that way has no HOME Menu, quitting it froze the console.
        items[n++] = (OverlayItem){ 28, 80, 0, 0, WHITE, "Ouvrir TriCord / Open TriCord ?", NULL, 0, 0 };
        items[n++] = (OverlayItem){ 28, 100, 0, 0, LIGHT,
                                    home ? "Un jeu suspendu sera ferme" : "Le jeu sera ferme (sauvegarde !)", NULL, 0, 0 };
        items[n++] = (OverlayItem){ 28, 114, 0, 0, LIGHT,
                                    home ? "A suspended game is closed" : "The game will close (save first!)", NULL, 0, 0 };
        items[n++] = (OverlayItem){ 28, 132, 0, 0, GREY, "TriCord s'ouvre sur ces notifications", NULL, 0, 0 };
        items[n++] = (OverlayItem){ 28, 150, 0, 0, BLURPLE, "A: ouvrir / open     B: retour / back", NULL, 0, 0 };
        Overlay_DrawScreen(items, n);
        return;
    }

    if (g_inboxCount == 0)
        items[n++] = (OverlayItem){ 20, 100, 0, 0, GREY, "Aucune notification / No notifications", NULL, 0, 0 };
    for (int r = 0; r < ROWS && scroll + r < g_inboxCount; r++)
    {
        const InboxEntry *e = &g_inbox[scroll + r];
        int y = HEADER_H + 2 + r * ROW_H;
        char author[NOTE_NAME_MAX], text[NOTE_TEXT_MAX];
        Text_ToAscii(e->note.author, author, sizeof(author));
        Text_ToAscii(e->note.text, text, sizeof(text));
        if (!e->read)
            items[n++] = (OverlayItem){ 4, (s16)(y + 7), 4, 4, BLURPLE, NULL, NULL, 0, 0 };
        snprintf(lines[l], sizeof(lines[l]), "%s%s", author, e->note.direct ? "  (DM)" : "");
        items[n++] = (OverlayItem){ 12, (s16)(y + 2), 0, 0, e->read ? LIGHT : WHITE, lines[l++], NULL, 0, 0 };
        // the text on two lines
        int fit = Overlay_TextFit(text, WIDTH - 24);
        int len = (int)strlen(text);
        int cut = fit;
        if (fit < len)
            while (cut > 0 && text[cut] != ' ')
                cut--;
        if (cut <= 0)
            cut = fit;
        snprintf(lines[l], sizeof(lines[l]), "%.*s", cut, text);
        items[n++] = (OverlayItem){ 12, (s16)(y + 16), 0, 0, GREY, lines[l++], NULL, 0, 0 };
        if (cut < len)
        {
            const char *rest = text + cut;
            while (*rest == ' ')
                rest++;
            Overlay_Ellipsize(lines[l], sizeof(lines[l]), rest, WIDTH - 24);
            items[n++] = (OverlayItem){ 12, (s16)(y + 29), 0, 0, GREY, lines[l++], NULL, 0, 0 };
        }
        if (scroll + r == selected)
            items[n++] = (OverlayItem){ 2, (s16)y, WIDTH - 4, ROW_H - 2, WHITE, NULL, NULL, 2, 8 };
    }
    items[n++] = (OverlayItem){ 0, FOOTER_Y, WIDTH, HEIGHT - FOOTER_Y, HEADER, NULL, NULL, 0, 0 };
    items[n++] = (OverlayItem){ 8, (s16)(FOOTER_Y + 5), 0, 0, BLURPLE,
                                "A: ouvrir TriCord  X: tout lu  B: fermer",
                                NULL, 0, 0 };
    Overlay_DrawScreen(items, n);
}

bool Ui_Menu(Handle game, bool home)
{
    bool open = false;
    if (R_FAILED(svcControlProcess(game, PROCESSOP_SCHEDULE_THREADS, 1, 0)))
    {
        Log("menu: could not pause %s", home ? "the HOME Menu" : "the game");
        return false;
    }

    int  selected = 0, scroll = 0;
    bool confirm = false, closeArmed = false, redraw = true;
    u32  previous = Ui_Buttons();     // the hotkey itself is not a press
    u64  lastDraw = 0, repeatAt = 0;
    u32  lastBuffer = 0;

    while (true)
    {
        u32 held = Ui_Buttons();
        u32 pressed = held & ~previous;
        u64 now = osGetTime();
        previous = held;

        if (!(held & (KEY_B | KEY_SELECT)))
            closeArmed = true;
        if (confirm)
        {
            if (pressed & KEY_A)
            {
                // TriCord opens on its Notifications screen next time (if within 10 minutes).
                char stamp[24];
                int len = snprintf(stamp, sizeof(stamp), "%llu", (unsigned long long)osGetTime());
                File_Write(NOTIFIER_OPEN_LIST, stamp, (u32)len);
                open = true;
                break;
            }
            if (pressed & KEY_B)
            {
                confirm = false;
                redraw = true;
            }
        }
        else
        {
            if (closeArmed && (pressed & (KEY_B | KEY_SELECT)))
                break;
            if ((pressed & KEY_A) && (held & g_hotkey) != g_hotkey)
            {
                confirm = true;
                redraw = true;
            }
            if (pressed & KEY_X)
            {
                Inbox_MarkAllRead();
                Ui_Light(false);
                redraw = true;
            }
            int move = 0;
            if (pressed & (KEY_DUP | KEY_DDOWN))
            {
                move = (pressed & KEY_DDOWN) ? 1 : -1;
                repeatAt = now + 400;
            }
            else if ((held & (KEY_DUP | KEY_DDOWN)) && repeatAt != 0 && now >= repeatAt && !(held & KEY_L))
            {
                move = (held & KEY_DDOWN) ? 1 : -1;
                repeatAt = now + 90;
            }
            if (move != 0 && g_inboxCount > 0 && !((held & g_hotkey) == g_hotkey))
            {
                selected += move;
                selected = selected < 0 ? 0 : selected >= g_inboxCount ? g_inboxCount - 1 : selected;
                if (selected < scroll)
                    scroll = selected;
                if (selected >= scroll + ROWS)
                    scroll = selected - ROWS + 1;
                redraw = true;
            }
        }

        u32 buffer = Overlay_Buffer();
        if (redraw || buffer != lastBuffer || now - lastDraw >= REDRAW_MS)
        {
            Draw(selected, scroll, confirm, home);
            redraw = false;
            lastBuffer = buffer;
            lastDraw = now;
        }
        svcSleepThread(TICK_NS);
    }

    // Keeps the buttons that closed the menu from reaching the game.
    while (Ui_Buttons() != 0)
        svcSleepThread(TICK_NS);
    svcControlProcess(game, PROCESSOP_SCHEDULE_THREADS, 0, 0);
    return open;
}

void Ui_LedRelease(void)
{
    s_breathing = false;
    s_flashUntil = 0;
}

// ---- opening TriCord -----------------------------------------------------------------------------

static Result AptRequest(const u32 *request, int words)
{
    static const char *const names[] = { "APT:U", "APT:A", "APT:S" };
    Handle apt = 0;

    srvSetBlockingPolicy(true);     // a full port fails at once instead of blocking
    for (u32 i = 0; i < 3 && apt == 0; i++)
        if (R_FAILED(srvGetServiceHandle(&apt, names[i])))
            apt = 0;
    srvSetBlockingPolicy(false);
    if (apt == 0)
        return MAKERESULT(RL_STATUS, RS_OUTOFRESOURCE, RM_APPLICATION, RD_NOT_FOUND);
    u32 *ipc = getThreadCommandBuffer();
    memcpy(ipc, request, (size_t)words * sizeof(u32));
    Result res = svcSendSyncRequest(apt);
    if (R_SUCCEEDED(res))
        res = (Result)ipc[1];
    svcCloseHandle(apt);
    return res;
}

// What FBI does to launch a title: PrepareToDoApplicationJump then DoApplicationJump. APT hands the jump to
// the HOME Menu, which closes the running application (it gets the usual "closing" signal, as with
// HOME > Close) and starts TriCord as if its icon had been touched: HOME keeps working in TriCord.
Result Ui_OpenApp(u64 titleId)
{
    static u8 param[0x300];
    static u8 hmac[0x20];
    u32 cmd[8];

    if (titleId == 0)
        return MAKERESULT(RL_PERMANENT, RS_NOTSUPPORTED, RM_APPLICATION, RD_NOT_IMPLEMENTED);
    cmd[0] = IPC_MakeHeader(0x31, 4, 0);       // PrepareToDoApplicationJump(flags, title ID, media type)
    cmd[1] = 0;                                 // flags 0: the title given here
    cmd[2] = (u32)titleId;
    cmd[3] = (u32)(titleId >> 32);
    cmd[4] = MEDIATYPE_SD;
    Result res = AptRequest(cmd, 5);
    if (R_FAILED(res))
    {
        Log("open TriCord: PrepareToDoApplicationJump %08lX", res);
        return res;
    }
    memset(param, 0, sizeof(param));
    memset(hmac, 0, sizeof(hmac));
    cmd[0] = IPC_MakeHeader(0x32, 2, 4);       // DoApplicationJump(parameter, HMAC)
    cmd[1] = sizeof(param);
    cmd[2] = sizeof(hmac);
    cmd[3] = IPC_Desc_StaticBuffer(sizeof(param), 0);
    cmd[4] = (u32)param;
    cmd[5] = IPC_Desc_StaticBuffer(sizeof(hmac), 2);
    cmd[6] = (u32)hmac;
    res = AptRequest(cmd, 7);
    Log("open TriCord %016llX: DoApplicationJump %08lX", (unsigned long long)titleId, res);
    return res;
}
