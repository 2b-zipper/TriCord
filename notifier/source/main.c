// TriCord Notifier: a background sysmodule that Luma3DS loads from /luma/sysmodules/0004013000DC0D02.cxi
// when TriCord starts it. It keeps checking Discord while TriCord is closed (HOME Menu, games, other apps):
//   - every minute or so: recent mentions and DMs with a new message (discord.c, HTTPS in https.c)
//   - something new: the notification light pulses blue, a banner shows over the game, a HOME Menu
//     notification is added (it can start TriCord), and it is kept in inbox.txt for TriCord's screen
//   - in a game, the hotkey (L + R + Down unless changed in TriCord's settings) pauses it and lists the
//     notifications; A closes the game and opens TriCord
// It stays idle while TriCord runs (TriCord does all of that itself then).
//
// Built on 3DS Achievements' tracker (github.com/LiamTrader43/3ds-Achievements, GPLv3): the overlay,
// the heap, the Luma kernel calls and the way the menu pauses the game come from there.

#include <3ds.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "discord.h"
#include "heap.h"
#include "https.h"
#include "overlay.h"
#include "ui.h"
#include "autostart_files.h"

#define TICK_NS             (100 * 1000 * 1000LL)
#define NOTIF_TERMINATE     0x100           // PM asks sysmodules to exit (shutdown)
#define PROCESS_TITLE_ID    0x10001         // Luma svcGetProcessInfo extension
#define APP_CHECK_MS        3000            // is TriCord running? (while the notifier watches)
#define APP_CHECK_RUNNING_MS 8000           // ... and while it runs: the notifier only sleeps then
#define FILE_CHECK_MS       6000            // off / test files on the SD card
#define APP_ALIVE_MS        90000           // TriCord's heartbeat is rewritten every 30 s
#define NET_MEMORY          (260 * 1024)    // sockets' buffer (128 KB) + TLS (~80 KB) + margin, while checking
#define STATUS_EVERY_MS     120000          // status.txt is rewritten sooner only when something changed
#define IDLE_AFTER_MS       (15 * 60 * 1000)    // nothing new for that long: checks twice as rare
#define MAX_BACKOFF_MS      180000          // longest wait between checks after failures
#define MAX_NOTES           12

extern char *fake_heap_start, *fake_heap_end;
extern u32 __ctru_heap, __ctru_heap_size, __ctru_linear_heap, __ctru_linear_heap_size;
extern u32 __stacksize__;

// TLS handshakes (ECDHE + ECDSA P-384) run on the main thread: a roomier stack than libctru's 32 KB.
u32 __stacksize__ = 48 * 1024;

// As 3DS Achievements' tracker: only the main thread's stack at start, no linear heap; heap.c grows the
// heap a page at a time, and never past what leaves HEAP_RESERVE to the system modules.
void __system_allocateHeaps(void)
{
    u32 address;
    Result res = svcControlMemory(&address, HEAP_BASE, 0, __stacksize__, MEMOP_ALLOC, MEMPERM_READ | MEMPERM_WRITE);
    (void)res;
    __ctru_heap = HEAP_BASE;
    __ctru_heap_size = __stacksize__;
    __ctru_linear_heap = 0;
    __ctru_linear_heap_size = 0;
    fake_heap_start = (char *)HEAP_BASE;
    fake_heap_end = fake_heap_start + __stacksize__;
    mappableInit(OS_MAP_AREA_BEGIN, OS_MAP_AREA_END);
}

// A background module only opens what it needs (srvGetServiceHandle blocks on a service that isn't
// registered yet, so the optional ones are opened later, non-blocking).
void __appInit(void)
{
    srvInit();
    fsInit();
}

void __appExit(void)
{
    fsExit();
    srvExit();
}

bool hidShouldUseIrrst(void)
{
    return false;
}

static bool IsApplication(u32 pid, u64 *titleId)
{
    Handle process;
    s64    tid;

    if (R_FAILED(svcOpenProcess(&process, pid)))
        return false;
    Result res = svcGetProcessInfo(&tid, process, PROCESS_TITLE_ID);
    svcCloseHandle(process);
    *titleId = (u64)tid;
    return R_SUCCEEDED(res) && ((u64)tid >> 32) == 0x00040000;
}

static bool FindApplication(u32 *pid, u64 *titleId)
{
    static u32 last;
    u32 pids[64];
    s32 count;

    if (last != 0 && IsApplication(last, titleId))
    {
        *pid = last;
        return true;
    }
    last = 0;
    if (R_FAILED(svcGetProcessList(&count, pids, 64)))
        return false;
    for (s32 i = 0; i < count; i++)
        if (IsApplication(pids[i], titleId))
        {
            *pid = last = pids[i];
            return true;
        }
    return false;
}

// The HOME Menu's process (title 00040030 0000xx02, one per region).
static bool FindHomeMenu(u32 *pid, u64 *titleId)
{
    static const u32 HOME_LOW[] = { 0x00008202, 0x00008F02, 0x00009802, 0x0000A102, 0x0000A902, 0x0000B102 };
    u32 pids[64];
    s32 count;
    if (R_FAILED(svcGetProcessList(&count, pids, 64)))
        return false;
    for (s32 i = 0; i < count; i++)
    {
        Handle process;
        s64 tid;
        if (R_FAILED(svcOpenProcess(&process, pids[i])))
            continue;
        Result res = svcGetProcessInfo(&tid, process, PROCESS_TITLE_ID);
        svcCloseHandle(process);
        if (R_FAILED(res) || ((u64)tid >> 32) != 0x00040030)
            continue;
        for (size_t k = 0; k < sizeof(HOME_LOW) / sizeof(HOME_LOW[0]); k++)
            if ((u32)tid == HOME_LOW[k])
            {
                *pid = pids[i];
                *titleId = (u64)tid;
                return true;
            }
    }
    return false;
}

// TriCord writes osGetTime() to app_running every 30 s while it runs (CIA or .3dsx alike).
static bool TriCordRunning(const Session *s)
{
    char text[32];
    u32 length = 0;
    u32 pid;
    u64 tid;

    if (s->appTitleId != 0 && FindApplication(&pid, &tid) && tid == s->appTitleId)
        return true;
    if (!File_Read(NOTIFIER_HEARTBEAT, text, sizeof(text), &length) || length == 0)
        return false;
    u64 beat = strtoull(text, NULL, 10);
    u64 now = osGetTime();
    return beat <= now && now - beat < APP_ALIVE_MS;
}


// status.txt: what TriCord's Notifications screen shows about the notifier ("key=value" lines).
static struct
{
    u64         started;
    const char *state;          // idle_app, watching, no_session, refused
    u64         lastCheck;      // osGetTime() of the last check, 0 = none yet
    const char *lastResult;     // ok, offline, refused, rate_limited, failed, no_memory, no_network
    u32         freeKb;
    int         received;       // notifications since start
    u64         written;
} g_status = { 0, "idle_app", 0, "none", 0, 0, 0 };

static const char *s_writtenResult = "none";

static void WriteStatus(void)
{
    char text[320];
    u64 now = osGetTime();
    int n = snprintf(text, sizeof(text),
                     "now=%llu\nstarted=%llu\nstate=%s\nlast_check=%llu\nlast_result=%s\nfree_kb=%lu\nreceived=%d\n"
                     "hotkey=%03lX\n",
                     (unsigned long long)now, (unsigned long long)g_status.started, g_status.state,
                     (unsigned long long)g_status.lastCheck, g_status.lastResult, (unsigned long)g_status.freeKb,
                     g_status.received, (unsigned long)Ui_Hotkey());
    File_Write(NOTIFIER_STATUS, text, (u32)n);
    g_status.written = now;
    s_writtenResult = g_status.lastResult;
}

// After a check that found nothing: the SD card is only written to when the outcome changed (or now and then).
static void WriteStatusIfNeeded(u64 now)
{
    if (strcmp(g_status.lastResult, s_writtenResult) != 0 || now < g_status.written ||
        now - g_status.written >= STATUS_EVERY_MS)
        WriteStatus();
}

// Time to the next check: the interval TriCord asked for; twice that when nothing was new for a long while;
// and longer after failures (no network, server errors), so a broken link isn't hammered.
static u64 PollDelayMs(const Session *s, u64 now, u64 lastNews, int failures)
{
    u64 base = (u64)s->pollSeconds * 1000;
    u64 delay = base;
    if (failures > 0)
    {
        delay = base << (failures < 3 ? failures : 3);
        if (delay > MAX_BACKOFF_MS)
            delay = MAX_BACKOFF_MS;
        if (delay < base)
            delay = base;
    }
    else if (now - lastNews >= IDLE_AFTER_MS)
    {
        delay = base * 2;
        if (delay > MAX_BACKOFF_MS && delay > base)
            delay = base > MAX_BACKOFF_MS ? base : MAX_BACKOFF_MS;
    }
    return delay;
}

static void SetState(const char *state)
{
    if (strcmp(g_status.state, state) != 0)
    {
        g_status.state = state;
        WriteStatus();
    }
}

// Notifications found (or the test one): inbox, light, HOME Menu, banner.
static void Deliver(Note *notes, int count, const Session *session)
{
    for (int i = count - 1; i >= 0; i--)
        Inbox_Add(&notes[i]);      // oldest first: the inbox keeps the newest on top
    g_status.received += count;
    Log("%d new notification(s)", count);
    // HOME Menu notifications first: the system sets the light for them, ours goes on top afterwards.
    for (int i = 0; i < count && i < 3; i++)
        Ui_HomeNotification(&notes[i], session->appTitleId);
    Ui_Light(true);
    if (Ui_GameInFront())
        Ui_Banner(&notes[0], Inbox_Unread());
    WriteStatus();
}

// ---- Start with the console (TriCord's setting, autostart_files.h) -------------------------------

#define ERRDISP_TITLE_ID    0x0004003000008A02ULL

// The system is up: an application, a system application or an applet (the HOME Menu) runs. ErrDisp,
// an applet too, doesn't count. (As 3DS Achievements' tracker.)
static bool SystemUp(void)
{
    u32 pids[64];
    s32 count;

    if (R_FAILED(svcGetProcessList(&count, pids, 64)))
        return true;        // can't tell: nothing to guard
    for (s32 i = 0; i < count; i++)
    {
        Handle process;
        s64    tid;
        if (R_FAILED(svcOpenProcess(&process, pids[i])))
            continue;
        Result res = svcGetProcessInfo(&tid, process, PROCESS_TITLE_ID);
        svcCloseHandle(process);
        u32 high = (u32)((u64)tid >> 32);
        if (R_SUCCEEDED(res) && (high == 0x00040000 || high == 0x00040010 || high == 0x00040030) &&
            ((u64)tid & ~0xF0000000ULL) != ERRDISP_TITLE_ID)
            return true;
    }
    return false;
}

static void DeleteFolder(const char *path)
{
    FS_Archive sd;
    if (R_SUCCEEDED(FSUSER_OpenArchive(&sd, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""))))
    {
        FSUSER_DeleteDirectory(sd, fsMakePath(PATH_ASCII, path));   // only if empty
        FSUSER_CloseArchive(sd);
    }
}

// Turns the setting off: removes TriCord's copy of the host's exheader (only if the notifier is first in
// its list) and the record, and tells TriCord why.
static void AutostartOff(void)
{
    char               text[256], path[64];
    u32                length = 0;
    unsigned long long host = 0;

    if (File_Read(AUTOSTART_RECORD, text, sizeof(text), &length))
    {
        const char *at = strstr(text, "host ");
        if (at != NULL)
            host = strtoull(at + 5, NULL, 16);
    }
    if (host != 0)
    {
        Handle file;
        u64    first = 0;
        u32    read = 0;
        snprintf(path, sizeof(path), AUTOSTART_TITLES "/%016llX/exheader.bin", host);
        if (R_SUCCEEDED(FSUSER_OpenFileDirectly(&file, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""),
                                                fsMakePath(PATH_ASCII, path), FS_OPEN_READ, 0)))
        {
            FSFILE_Read(file, &read, AUTOSTART_DEPS_OFFSET, &first, sizeof(first));
            FSFILE_Close(file);
            if (read == sizeof(first) && first == NOTIFIER_TID)
            {
                File_Delete(path);
                snprintf(path, sizeof(path), AUTOSTART_TITLES "/%016llX", host);
                DeleteFolder(path);
                Log("autostart: removed " AUTOSTART_TITLES "/%016llX/exheader.bin", host);
            }
        }
    }
    File_Delete(AUTOSTART_RECORD);
    File_Append(AUTOSTART_FAILED, "a start of the 3DS that started the notifier didn't reach the HOME Menu\n");
}

// Started by the console (nothing runs yet): if the last start that started it never reached the HOME
// Menu, maybe because of it, the setting is turned off and the notifier leaves (false). Otherwise this
// start is marked, and the notifier waits for the HOME Menu (no network, no light before that).
static bool BootGuard(Handle notification, bool canStop)
{
    if (SystemUp())
        return true;        // started by TriCord
    Log("autostart: started with the console");
    if (File_Exists(AUTOSTART_TRY))
    {
        Log("autostart: the last start that started the notifier didn't reach the HOME Menu: turned off");
        AutostartOff();
        File_Delete(AUTOSTART_TRY);
        return false;
    }
    bool marked = File_Write(AUTOSTART_TRY, "1\n", 2);
    while (!SystemUp())
    {
        if (canStop && svcWaitSynchronization(notification, 500 * 1000 * 1000LL) == 0)
        {
            u32 id = 0;
            srvReceiveNotification(&id);
            if (id == NOTIF_TERMINATE)
                return false;
        }
        else if (!canStop)
            svcSleepThread(500 * 1000 * 1000LL);
    }
    if (marked)
        File_Delete(AUTOSTART_TRY);
    Log("autostart: the HOME Menu is up");
    if (File_Exists(NOTIFIER_OFF))
    {
        Log("autostart: turned off in TriCord: leaving");
        return false;
    }
    // Let the HOME Menu finish starting (and connect to the internet) before the first check.
    svcSleepThread(8000 * 1000 * 1000LL);
    return true;
}

// The list's "Open TriCord": an application jump through the HOME Menu (Ui_OpenApp). If the system
// refuses it, or TriCord isn't up a few seconds later, the banner says how to open it by hand.
static void OpenTriCord(const Session *session)
{
    if (session->appTitleId == 0)
    {
        Overlay_Show("TriCord", "Ouvre TriCord depuis le Homebrew Launcher / open it from the Homebrew Launcher",
                     "", 6000);
        return;
    }
    Result res = Ui_OpenApp(session->appTitleId);
    bool started = false;
    for (int i = 0; R_SUCCEEDED(res) && i < 40 && !started; i++)
    {
        u32 pid;
        u64 tid;
        svcSleepThread(250 * 1000 * 1000LL);
        started = FindApplication(&pid, &tid) && tid == session->appTitleId;
    }
    if (started)
    {
        Log("TriCord started");
        return;
    }
    Log("TriCord didn't start (%08lX): showing the way by hand", res);
    Overlay_Show("TriCord", "HOME > Fermer le jeu > TriCord  /  HOME > Close > TriCord", "", 6000);
}

int main(void)
{
    Handle  notification = 0;
    Session session;
    Note    notes[MAX_NOTES];
    bool    baseline = true;        // the first check only learns what is there
    bool    appWasRunning = true;   // TriCord started us
    bool    appRunning = true;
    bool    stopped = false;        // token refused: wait for a new session file
    bool    loggedHomeHotkey = false;
    u64     nextPoll = 0, nextAppCheck = 0, nextSession = 0, nextFileCheck = 0;
    u64     lastNews = osGetTime();     // last notification, or TriCord closing
    int     failures = 0;               // checks that failed one after the other

    File_MakeDirs();
    Log_Trim();
    Heap_Init();
    g_status.started = osGetTime();
    g_status.freeKb = Heap_SystemFree() / 1024;
    Log("notifier started: %lu KB free for system modules", (unsigned long)g_status.freeKb);
    Result res = srvEnableNotification(&notification);
    if (R_SUCCEEDED(res))
        res = srvSubscribe(NOTIF_TERMINATE);
    bool canStop = R_SUCCEEDED(res);
    if (!BootGuard(notification, canStop))
    {
        Log("notifier stopping");
        if (notification != 0)
            svcCloseHandle(notification);
        return 0;
    }

    Inbox_Load();
    Session_Load(&session);
    Ui_LoadHotkey();
    Log("session: %s, TriCord title %016llX, hotkey %03lX", session.valid ? "ok" : "none",
        (unsigned long long)session.appTitleId, (unsigned long)Ui_Hotkey());
    WriteStatus();

    while (true)
    {
        // The hotkey and the light need a quick tick, but only when TriCord is closed: while it runs, the
        // notifier sleeps until the next look at it (a termination request still wakes it at once).
        s64 waitNs = TICK_NS;
        if (appRunning)
        {
            u64 t = osGetTime();
            s64 leftMs = nextAppCheck > t ? (s64)(nextAppCheck - t) : 0;
            waitNs = (leftMs > 100 ? leftMs : 100) * 1000000LL;
        }
        if (!canStop)
            svcSleepThread(waitNs);
        else if (svcWaitSynchronization(notification, waitNs) == 0)
        {
            u32 id = 0;
            srvReceiveNotification(&id);
            if (id == NOTIF_TERMINATE)
                break;
        }
        u64 now = osGetTime();

        if (now >= nextAppCheck)
        {
            const bool filesDue = now >= nextFileCheck;
            if (filesDue)
            {
                nextFileCheck = now + FILE_CHECK_MS;
                if (File_Exists(NOTIFIER_OFF))
                {
                    Log("turned off in TriCord: leaving");
                    break;
                }
            }
            appRunning = TriCordRunning(&session);
            nextAppCheck = now + (appRunning ? APP_CHECK_RUNNING_MS : APP_CHECK_MS);
            if (appWasRunning && !appRunning)
            {
                // TriCord closed: it imported the inbox and may have logged into another account.
                Inbox_Reload();
                Session_Load(&session);
                Ui_LoadHotkey();     // may have been changed in TriCord's settings
                stopped = false;
                baseline = true;
                lastNews = now;
                failures = 0;
                nextPoll = now + 5000;
                if (File_Exists(NOTIFIER_READ_FLAG))
                    File_Delete(NOTIFIER_READ_FLAG);
                // A short blue flash says "I'm watching"; the light stays on if something is unread.
                if (Inbox_Unread() > 0)
                    Ui_Light(true);
                else
                {
                    Ui_Light(false);
                    Ui_Flash();
                }
                Log("TriCord closed: watching (%s, title %016llX, hotkey %03lX)",
                    session.valid ? "logged in" : "no session", (unsigned long long)session.appTitleId,
                    (unsigned long)Ui_Hotkey());
                SetState(session.valid ? "watching" : "no_session");
            }
            else if (!appWasRunning && appRunning)
            {
                Ui_LedRelease();
                Log("TriCord opened: idle");
                SetState("idle_app");
            }
            appWasRunning = appRunning;

            // TriCord's "Test" button: a fake notification through the whole path.
            if (!appRunning && filesDue && File_Exists(NOTIFIER_TEST))
            {
                File_Delete(NOTIFIER_TEST);
                Note test;
                memset(&test, 0, sizeof(test));
                snprintf(test.messageId, sizeof(test.messageId), "test%llu", (unsigned long long)now);
                snprintf(test.author, sizeof(test.author), "TriCord");
                snprintf(test.text, sizeof(test.text), "Test : le module de notifications fonctionne / it works");
                test.direct = true;
                Log("test notification");
                Deliver(&test, 1, &session);
            }
            if (now >= g_status.written && now - g_status.written >= STATUS_EVERY_MS)
                WriteStatus();
        }
        if (appRunning)
            continue;
        Ui_LedTick();

        // The hotkey: the list, over the game or the HOME Menu (paused the same way while it shows).
        if (Ui_HotkeyHeld())
        {
            u32 pid = 0, active = 0;
            u64 tid = 0;
            Handle target;
            bool known = Ui_ActiveApplet(&active);
            bool home = known && active == APPID_HOMEMENU;
            bool found = home ? FindHomeMenu(&pid, &tid) : (!known || active == APPID_APPLICATION) && FindApplication(&pid, &tid);
            if (!found)
            {
                if (!loggedHomeHotkey)
                    Log("hotkey held, nothing to show it over (applet %03lX)", (unsigned long)active);
                loggedHomeHotkey = true;
            }
            else if (R_SUCCEEDED(svcOpenProcess(&target, pid)))
            {
                Log("hotkey: list over %016llX%s", (unsigned long long)tid, home ? " (HOME Menu)" : "");
                bool open = Ui_Menu(target, home);
                svcCloseHandle(target);
                loggedHomeHotkey = false;
                if (open)
                    OpenTriCord(&session);
            }
            else
                Log("hotkey: process %lu can't be opened", (unsigned long)pid);
        }

        if (!session.valid || stopped)
        {
            if (now >= nextSession)
            {
                nextSession = now + 60000;
                if (Session_Load(&session))
                {
                    stopped = false;
                    nextPoll = now;
                    SetState("watching");
                }
            }
            continue;
        }
        if (now < nextPoll)
            continue;
        nextPoll = now + PollDelayMs(&session, now, lastNews, failures);

        g_status.lastCheck = now;
        g_status.freeKb = Heap_SystemFree() / 1024;
        if (Heap_SystemFree() < NET_MEMORY + HEAP_RESERVE)
        {
            Log("check skipped: only %lu KB free", (unsigned long)g_status.freeKb);
            g_status.lastResult = "no_memory";
            WriteStatusIfNeeded(now);
            continue;
        }
        int count = 0;
        PollResult result = POLL_FAILED;
        bool netOk = Net_Begin();
        if (netOk)
        {
            result = Discord_Poll(&session, baseline, notes, MAX_NOTES, &count);
            Net_End();
        }
        Heap_Trim();
        switch (result)
        {
        case POLL_OK:
            baseline = false;
            failures = 0;
            g_status.lastResult = "ok";
            break;
        case POLL_OFFLINE:
            failures++;
            g_status.lastResult = "offline";
            break;
        case POLL_UNAUTHORIZED:
            Log("token refused: open TriCord to log in again");
            stopped = true;
            g_status.lastResult = "refused";
            SetState("refused");
            break;
        case POLL_RATE_LIMITED:
            nextPoll = now + (u64)session.pollSeconds * 4000;
            g_status.lastResult = "rate_limited";
            break;
        default:
            failures++;
            g_status.lastResult = netOk ? "failed" : "no_network";
            break;
        }
        if (count > 0)
            lastNews = osGetTime();
        // The check itself takes seconds (a handshake): the next one is counted from its end.
        if (result != POLL_RATE_LIMITED && result != POLL_UNAUTHORIZED)
            nextPoll = osGetTime() + PollDelayMs(&session, osGetTime(), lastNews, failures);
        if (count > 0)
            Deliver(notes, count, &session);
        else
            WriteStatusIfNeeded(now);
    }

    Log("notifier stopping");
    if (notification != 0)
        svcCloseHandle(notification);
    return 0;
}
