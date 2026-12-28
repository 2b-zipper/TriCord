// What the notifier asks Discord: recent mentions and DM channels whose last message moved.
#ifndef NOTIFIER_DISCORD_H
#define NOTIFIER_DISCORD_H

#include <3ds.h>
#include <stdbool.h>

#define NOTE_TEXT_MAX   160
#define NOTE_NAME_MAX   48

typedef struct
{
    char messageId[24];
    char channelId[24];
    char guildId[24];
    char author[NOTE_NAME_MAX];     // UTF-8
    char text[NOTE_TEXT_MAX];       // UTF-8
    bool direct;
} Note;

typedef struct
{
    char token[128];
    char userId[24];
    u64  appTitleId;    // TriCord's title ID (0 for the .3dsx): HOME Menu notifications and "open TriCord"
    u32  pollSeconds;
    bool valid;
} Session;

// session.bin, decrypted with the console's own key as TriCord encrypts it.
bool Session_Load(Session *s);

typedef enum { POLL_OK, POLL_OFFLINE, POLL_UNAUTHORIZED, POLL_RATE_LIMITED, POLL_FAILED } PollResult;

// Checks once. New notifications go to notes (at most max); baseline: only remember what is there
// (first check, or the first one after TriCord closed: what arrived while it ran was seen in it).
PollResult Discord_Poll(const Session *s, bool baseline, Note *notes, int max, int *count);

// Forgets what was seen (another account logged in).
void Discord_ResetState(void);

#endif
