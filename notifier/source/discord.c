#include "discord.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common.h"
#include "https.h"
#include "jsonstream.h"

#define HOST            "discord.com"
#define MAX_DMS         120     // DM channels remembered (the most recently active ones)
#define MAX_FETCHED     4       // DMs whose last message is fetched per check

typedef struct
{
    char channelId[24];
    char lastId[24];
} DmState;

// One buffer for reading and writing state.txt.
static char g_stateText[MAX_DMS * 52 + 128];

static struct
{
    bool    loaded;
    char    userId[24];
    char    lastMention[24];
    DmState dms[MAX_DMS];
    int     dmCount;
    bool    dirty;
} g_state;

// ---- session -------------------------------------------------------------------------------------

bool Session_Load(Session *s)
{
    static char data[1040];
    u32 length = 0;

    memset(s, 0, sizeof(*s));
    if (!File_Read(NOTIFIER_SESSION, data, sizeof(data), &length) || length == 0 || length % 16 != 0)
        return false;
    // As TriCord's accounts file: AES-CTR with the console-unique key slot 0x0D, zero IV.
    u8 iv[16] = { 0 };
    if (R_FAILED(psInit()))
        return false;
    Result res = PS_EncryptDecryptAes(length, (u8 *)data, (u8 *)data, PS_ALGORITHM_CTR_ENC, PS_KEYSLOT_0D, iv);
    psExit();
    if (R_FAILED(res))
        return false;
    data[length] = '\0';

    char *save = NULL;
    char *line = strtok_r(data, "\n", &save);
    for (int i = 0; line != NULL; i++, line = strtok_r(NULL, "\n", &save))
    {
        switch (i)
        {
        case 0: snprintf(s->token, sizeof(s->token), "%s", line); break;
        case 1: snprintf(s->userId, sizeof(s->userId), "%s", line); break;
        case 2: s->appTitleId = strtoull(line, NULL, 16); break;
        case 3: s->pollSeconds = (u32)strtoul(line, NULL, 10); break;
        default: break;
        }
    }
    memset(data, 0, sizeof(data));
    if (s->pollSeconds < 30)
        s->pollSeconds = 60;
    s->valid = strlen(s->token) > 20 && s->userId[0] != '\0';
    return s->valid;
}

// ---- state ---------------------------------------------------------------------------------------

static DmState *FindDm(const char *channelId)
{
    for (int i = 0; i < g_state.dmCount; i++)
        if (strcmp(g_state.dms[i].channelId, channelId) == 0)
            return &g_state.dms[i];
    return NULL;
}

static void SetDm(const char *channelId, const char *lastId)
{
    DmState *dm = FindDm(channelId);
    if (dm == NULL)
    {
        if (g_state.dmCount < MAX_DMS)
            dm = &g_state.dms[g_state.dmCount++];
        else
        {
            // Replaces the least recently active one, if this one is more recent.
            dm = &g_state.dms[0];
            for (int i = 1; i < g_state.dmCount; i++)
                if (Snowflake_Compare(g_state.dms[i].lastId, dm->lastId) < 0)
                    dm = &g_state.dms[i];
            if (Snowflake_Compare(lastId, dm->lastId) <= 0)
                return;
        }
        snprintf(dm->channelId, sizeof(dm->channelId), "%s", channelId);
    }
    if (strcmp(dm->lastId, lastId) != 0)
    {
        snprintf(dm->lastId, sizeof(dm->lastId), "%s", lastId);
        g_state.dirty = true;
    }
}

static void LoadState(void)
{
    char *text = g_stateText;
    u32 length = 0;

    g_state.loaded = true;
    if (!File_Read(NOTIFIER_STATE, text, sizeof(g_stateText), &length))
        return;
    char *save = NULL;
    for (char *line = strtok_r(text, "\n", &save); line != NULL; line = strtok_r(NULL, "\n", &save))
    {
        if (line[0] == 'u' && line[1] == ' ')
            snprintf(g_state.userId, sizeof(g_state.userId), "%s", line + 2);
        else if (line[0] == 'm' && line[1] == ' ')
            snprintf(g_state.lastMention, sizeof(g_state.lastMention), "%s", line + 2);
        else if (line[0] == 'd' && line[1] == ' ')
        {
            char *space = strchr(line + 2, ' ');
            if (space != NULL)
            {
                *space = '\0';
                SetDm(line + 2, space + 1);
            }
        }
    }
    g_state.dirty = false;
}

static void SaveState(void)
{
    char *text = g_stateText;
    int n = snprintf(text, sizeof(g_stateText), "u %s\nm %s\n", g_state.userId, g_state.lastMention);
    for (int i = 0; i < g_state.dmCount && n < (int)sizeof(g_stateText) - 60; i++)
        n += snprintf(text + n, sizeof(g_stateText) - n, "d %s %s\n", g_state.dms[i].channelId, g_state.dms[i].lastId);
    if (File_Write(NOTIFIER_STATE, text, (u32)n))
        g_state.dirty = false;
}

void Discord_ResetState(void)
{
    memset(&g_state, 0, sizeof(g_state));
    g_state.loaded = true;
    File_Delete(NOTIFIER_STATE);
}

// ---- parsing -------------------------------------------------------------------------------------

typedef struct
{
    JsonStream js;
    // the message being read (depth 1 objects of the array)
    Note       cur;
    char       authorId[24];
    char       username[NOTE_NAME_MAX];
    // results
    const Session *session;
    Note      *notes;
    int        max;
    int       *count;
    bool       baseline;
    char       newest[24];
    // DM list
    char       type[4];
    char       lastId[24];
    char       recipient[NOTE_NAME_MAX];
    char       pending[MAX_FETCHED][24];
    char       pendingName[MAX_FETCHED][NOTE_NAME_MAX];
    int        pendingCount;
    bool       knewDms;
} Parse;

static void ClearCurrent(Parse *p)
{
    memset(&p->cur, 0, sizeof(p->cur));
    p->authorId[0] = p->username[0] = '\0';
    p->type[0] = p->lastId[0] = p->recipient[0] = '\0';
}

static void AddNote(Parse *p, const Note *n)
{
    if (*p->count >= p->max)
        return;
    for (int i = 0; i < *p->count; i++)
        if (strcmp(p->notes[i].messageId, n->messageId) == 0)
            return;
    p->notes[(*p->count)++] = *n;
}

// Messages (mentions, or a DM's last message): fields at depth 2, the author's at depth 3.
static void MessageValue(JsonStream *js, int depth, const char *key, const char *value, bool isString)
{
    Parse *p = (Parse *)js->user;
    (void)isString;
    if (depth == 2)
    {
        if (strcmp(key, "id") == 0)
            snprintf(p->cur.messageId, sizeof(p->cur.messageId), "%s", value);
        else if (strcmp(key, "channel_id") == 0)
            snprintf(p->cur.channelId, sizeof(p->cur.channelId), "%s", value);
        else if (strcmp(key, "guild_id") == 0 && isString)
            snprintf(p->cur.guildId, sizeof(p->cur.guildId), "%s", value);
        else if (strcmp(key, "content") == 0)
            snprintf(p->cur.text, sizeof(p->cur.text), "%s", value);
    }
    else if (depth == 3 && strcmp(JsonStream_Key(js, 2), "author") == 0)
    {
        if (strcmp(key, "id") == 0)
            snprintf(p->authorId, sizeof(p->authorId), "%s", value);
        else if (strcmp(key, "username") == 0)
            snprintf(p->username, sizeof(p->username), "%s", value);
        else if (strcmp(key, "global_name") == 0 && isString && value[0] != '\0')
            snprintf(p->cur.author, sizeof(p->cur.author), "%s", value);
    }
    else if (depth == 3 && strcmp(JsonStream_Key(js, 2), "attachments") == 0)
    {
        // nothing: the content says "[file]" below when empty
    }
}

static void MessageObject(JsonStream *js, int depth, bool open)
{
    Parse *p = (Parse *)js->user;
    if (depth != 1)
        return;
    if (open)
    {
        ClearCurrent(p);
        return;
    }
    if (p->cur.messageId[0] == '\0' || strcmp(p->authorId, p->session->userId) == 0)
        return;     // our own message
    if (p->cur.author[0] == '\0')
        snprintf(p->cur.author, sizeof(p->cur.author), "%s", p->username);
    if (p->cur.text[0] == '\0')
        snprintf(p->cur.text, sizeof(p->cur.text), "[piece jointe / attachment]");
    if (Snowflake_Compare(p->cur.messageId, p->newest) > 0)
        snprintf(p->newest, sizeof(p->newest), "%s", p->cur.messageId);
    if (!p->baseline && Snowflake_Compare(p->cur.messageId, g_state.lastMention) > 0)
        AddNote(p, &p->cur);
}

// DM channels: fields at depth 2, recipients' at depth 4 (recipients[] objects).
static void ChannelValue(JsonStream *js, int depth, const char *key, const char *value, bool isString)
{
    Parse *p = (Parse *)js->user;
    (void)isString;
    if (depth == 2)
    {
        if (strcmp(key, "id") == 0)
            snprintf(p->cur.channelId, sizeof(p->cur.channelId), "%s", value);
        else if (strcmp(key, "type") == 0)
            snprintf(p->type, sizeof(p->type), "%s", value);
        else if (strcmp(key, "last_message_id") == 0 && isString)
            snprintf(p->lastId, sizeof(p->lastId), "%s", value);
        else if (strcmp(key, "name") == 0 && isString && value[0] != '\0')
            snprintf(p->recipient, sizeof(p->recipient), "%s", value);   // group DM name
    }
    else if (depth == 4 && strcmp(JsonStream_Key(js, 2), "recipients") == 0 && p->recipient[0] == '\0')
    {
        if ((strcmp(key, "global_name") == 0 && isString && value[0] != '\0') || strcmp(key, "username") == 0)
            snprintf(p->recipient, sizeof(p->recipient), "%s", value);
    }
}

static void ChannelObject(JsonStream *js, int depth, bool open)
{
    Parse *p = (Parse *)js->user;
    if (depth != 1)
        return;
    if (open)
    {
        ClearCurrent(p);
        return;
    }
    if (p->cur.channelId[0] == '\0' || p->lastId[0] == '\0' || (strcmp(p->type, "1") != 0 && strcmp(p->type, "3") != 0))
        return;
    DmState *dm = FindDm(p->cur.channelId);
    bool moved = dm != NULL ? Snowflake_Compare(p->lastId, dm->lastId) > 0 : p->knewDms;
    if (moved && !p->baseline && p->pendingCount < MAX_FETCHED)
    {
        snprintf(p->pending[p->pendingCount], 24, "%s", p->cur.channelId);
        snprintf(p->pendingName[p->pendingCount], NOTE_NAME_MAX, "%s", p->recipient);
        p->pendingCount++;
    }
    SetDm(p->cur.channelId, p->lastId);
}

static void FeedJson(const char *data, size_t length, void *user)
{
    JsonStream_Feed((JsonStream *)user, data, length);
}

static PollResult FromStatus(int status)
{
    if (status == 200)
        return POLL_OK;
    if (status == 401 || status == 403)
        return POLL_UNAUTHORIZED;
    if (status == 429)
        return POLL_RATE_LIMITED;
    return POLL_FAILED;
}

PollResult Discord_Poll(const Session *s, bool baseline, Note *notes, int max, int *count)
{
    static Parse p;     // ~3 KB: not on the stack
    char path[96];

    *count = 0;
    if (!g_state.loaded)
        LoadState();
    if (strcmp(g_state.userId, s->userId) != 0)
    {
        // Another account (or the first run): start from what is there now.
        Discord_ResetState();
        snprintf(g_state.userId, sizeof(g_state.userId), "%s", s->userId);
        baseline = true;
    }
    if (!Net_Online())
        return POLL_OFFLINE;

    memset(&p, 0, sizeof(p));
    p.session = s;
    p.notes = notes;
    p.max = max;
    p.count = count;

    // 1. Recent mentions (servers): one request covers all of them.
    p.baseline = baseline || g_state.lastMention[0] == '\0';
    snprintf(p.newest, sizeof(p.newest), "%s", g_state.lastMention);
    JsonStream_Init(&p.js, MessageValue, MessageObject, &p);
    int status = Https_Get(HOST, "/api/v10/users/@me/mentions?limit=10&roles=true&everyone=true", s->token,
                           FeedJson, &p.js);
    if (status != 200)
        return FromStatus(status);
    if (strcmp(p.newest, g_state.lastMention) != 0)
    {
        snprintf(g_state.lastMention, sizeof(g_state.lastMention), "%s", p.newest);
        g_state.dirty = true;
    }
    if (g_state.lastMention[0] == '\0')
    {
        // No mention at all yet: "0" so that the next first one counts as new.
        snprintf(g_state.lastMention, sizeof(g_state.lastMention), "0");
        g_state.dirty = true;
    }

    // 2. DM channels whose last message moved.
    p.baseline = baseline;
    p.knewDms = g_state.dmCount > 0;
    JsonStream_Init(&p.js, ChannelValue, ChannelObject, &p);
    status = Https_Get(HOST, "/api/v10/users/@me/channels", s->token, FeedJson, &p.js);
    if (status != 200)
    {
        if (g_state.dirty)
            SaveState();
        return FromStatus(status);
    }

    // 3. Their last message (who wrote it, what it says).
    for (int i = 0; i < p.pendingCount; i++)
    {
        snprintf(path, sizeof(path), "/api/v10/channels/%s/messages?limit=1", p.pending[i]);
        p.baseline = false;
        // DMs are always new (the mention cursor doesn't apply): compare against "0".
        char savedMention[24];
        snprintf(savedMention, sizeof(savedMention), "%s", g_state.lastMention);
        snprintf(g_state.lastMention, sizeof(g_state.lastMention), "0");
        int before = *count;
        JsonStream_Init(&p.js, MessageValue, MessageObject, &p);
        status = Https_Get(HOST, path, s->token, FeedJson, &p.js);
        snprintf(g_state.lastMention, sizeof(g_state.lastMention), "%s", savedMention);
        for (int k = before; k < *count; k++)
        {
            notes[k].direct = true;
            if (notes[k].author[0] == '\0')
                snprintf(notes[k].author, sizeof(notes[k].author), "%s", p.pendingName[i]);
        }
        if (status == 429)
            break;
    }
    if (g_state.dirty)
        SaveState();
    return POLL_OK;
}
