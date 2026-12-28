#include "common.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static Result OpenFile(Handle *file, const char *path, u32 flags)
{
    return FSUSER_OpenFileDirectly(file, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""), fsMakePath(PATH_ASCII, path),
                                   flags, 0);
}

bool File_Read(const char *path, char *buffer, u32 capacity, u32 *length)
{
    Handle file;
    u64    size = 0;
    u32    read = 0;

    *length = 0;
    if (capacity == 0 || R_FAILED(OpenFile(&file, path, FS_OPEN_READ)))
        return false;
    bool ok = R_SUCCEEDED(FSFILE_GetSize(file, &size));
    if (ok)
    {
        u32 want = size < capacity - 1 ? (u32)size : capacity - 1;
        ok = R_SUCCEEDED(FSFILE_Read(file, &read, 0, buffer, want));
    }
    FSFILE_Close(file);
    buffer[ok ? read : 0] = '\0';
    *length = ok ? read : 0;
    return ok;
}

bool File_Write(const char *path, const void *data, u32 length)
{
    Handle file;
    u32    written = 0;

    if (R_FAILED(OpenFile(&file, path, FS_OPEN_WRITE | FS_OPEN_CREATE)))
        return false;
    bool ok = R_SUCCEEDED(FSFILE_SetSize(file, 0)) &&
              R_SUCCEEDED(FSFILE_Write(file, &written, 0, data, length, FS_WRITE_FLUSH)) && written == length;
    FSFILE_Close(file);
    return ok;
}

bool File_Append(const char *path, const char *text)
{
    Handle file;
    u64    size = 0;
    u32    written = 0;
    u32    length = strlen(text);

    if (R_FAILED(OpenFile(&file, path, FS_OPEN_WRITE | FS_OPEN_CREATE)))
        return false;
    bool ok = R_SUCCEEDED(FSFILE_GetSize(file, &size)) &&
              R_SUCCEEDED(FSFILE_Write(file, &written, size, text, length, FS_WRITE_FLUSH)) && written == length;
    FSFILE_Close(file);
    return ok;
}

bool File_Exists(const char *path)
{
    Handle file;
    if (R_FAILED(OpenFile(&file, path, FS_OPEN_READ)))
        return false;
    FSFILE_Close(file);
    return true;
}

void File_Delete(const char *path)
{
    FS_Archive sd;
    if (R_SUCCEEDED(FSUSER_OpenArchive(&sd, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""))))
    {
        FSUSER_DeleteFile(sd, fsMakePath(PATH_ASCII, path));
        FSUSER_CloseArchive(sd);
    }
}

void File_MakeDirs(void)
{
    static const char *const dirs[] = { "/3ds", "/3ds/TriCord", NOTIFIER_DIR };
    FS_Archive sd;
    if (R_FAILED(FSUSER_OpenArchive(&sd, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""))))
        return;
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        FSUSER_CreateDirectory(sd, fsMakePath(PATH_ASCII, dirs[i]), 0);
    FSUSER_CloseArchive(sd);
}

void Log(const char *format, ...)
{
    char    line[256];
    va_list args;
    int     n = snprintf(line, sizeof(line), "[%8llu] ", (unsigned long long)(osGetTime() / 1000));

    va_start(args, format);
    vsnprintf(line + n, sizeof(line) - n - 2, format, args);
    va_end(args);
    strcat(line, "\n");
    File_Append(NOTIFIER_LOG, line);
}

// Decodes one UTF-8 sequence at *p (advances it); 0xFFFD for a broken one.
static u32 NextCodepoint(const unsigned char **p)
{
    const unsigned char *s = *p;
    u32 cp;
    int extra;

    if (s[0] < 0x80)
    {
        *p += 1;
        return s[0];
    }
    if ((s[0] & 0xE0) == 0xC0) { cp = s[0] & 0x1F; extra = 1; }
    else if ((s[0] & 0xF0) == 0xE0) { cp = s[0] & 0x0F; extra = 2; }
    else if ((s[0] & 0xF8) == 0xF0) { cp = s[0] & 0x07; extra = 3; }
    else { *p += 1; return 0xFFFD; }
    for (int i = 1; i <= extra; i++)
    {
        if ((s[i] & 0xC0) != 0x80)
        {
            *p += i;
            return 0xFFFD;
        }
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *p += extra + 1;
    return cp;
}

static const char *Latin1Ascii(u32 cp)
{
    static const char *const table[64] = {
        "A", "A", "A", "A", "A", "A", "AE", "C", "E", "E", "E", "E", "I", "I", "I", "I",
        "D", "N", "O", "O", "O", "O", "O", "x", "O", "U", "U", "U", "U", "Y", "Th", "ss",
        "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i",
        "d", "n", "o", "o", "o", "o", "o", "/", "o", "u", "u", "u", "u", "y", "th", "y" };
    if (cp >= 0xC0 && cp <= 0xFF)
        return table[cp - 0xC0];
    switch (cp)
    {
    case 0x152: return "OE";
    case 0x153: return "oe";
    case 0x2018: case 0x2019: return "'";
    case 0x201C: case 0x201D: case 0xAB: case 0xBB: return "\"";
    case 0x2013: case 0x2014: return "-";
    case 0x2026: return "...";
    case 0x20AC: return "EUR";
    case 0xA0: return " ";
    default: return NULL;
    }
}

void Text_ToAscii(const char *in, char *out, size_t capacity)
{
    const unsigned char *p = (const unsigned char *)in;
    size_t n = 0;

    if (capacity == 0)
        return;
    while (*p != '\0' && n + 1 < capacity)
    {
        // <:name:id> / <a:name:id> -> :name: ; <@id>, <@!id>, <@&id> -> @ ; <#id> -> #
        if (*p == '<')
        {
            const char *close = strchr((const char *)p, '>');
            if (close != NULL && close - (const char *)p < 64)
            {
                const char *q = (const char *)p + 1;
                if (*q == 'a')
                    q++;
                if (*q == ':')
                {
                    const char *end = strchr(q + 1, ':');
                    if (end != NULL && end < close)
                    {
                        size_t len = end - q + 1;
                        if (n + len < capacity)
                        {
                            memcpy(out + n, q, len);
                            n += len;
                        }
                        p = (const unsigned char *)close + 1;
                        continue;
                    }
                }
                else if (*q == '@' || *q == '#')
                {
                    out[n++] = *q;
                    p = (const unsigned char *)close + 1;
                    continue;
                }
            }
        }
        u32 cp = NextCodepoint(&p);
        const char *repl = NULL;
        char one[2] = { 0, 0 };
        if (cp == '\n' || cp == '\r' || cp == '\t')
            repl = " ";
        else if (cp >= 0x20 && cp < 0x7F)
        {
            one[0] = (char)cp;
            repl = one;
        }
        else
            repl = Latin1Ascii(cp);     // emoji and other scripts are dropped
        if (repl != NULL)
        {
            size_t len = strlen(repl);
            if (n + len >= capacity)
                break;
            memcpy(out + n, repl, len);
            n += len;
        }
    }
    out[n] = '\0';
}

int Snowflake_Compare(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la != lb)
        return la < lb ? -1 : 1;
    return strcmp(a, b);
}

// notifier.log is only appended to: it starts over once it passes 64 KB (checked at start).
void Log_Trim(void)
{
    Handle file;
    u64    size = 0;
    if (R_FAILED(FSUSER_OpenFileDirectly(&file, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""),
                                         fsMakePath(PATH_ASCII, NOTIFIER_LOG), FS_OPEN_READ, 0)))
        return;
    bool big = R_SUCCEEDED(FSFILE_GetSize(file, &size)) && size > 64 * 1024;
    FSFILE_Close(file);
    if (big)
        File_Delete(NOTIFIER_LOG);
}
