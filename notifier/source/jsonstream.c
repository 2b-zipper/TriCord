#include "jsonstream.h"

#include <string.h>

enum { S_VALUE, S_STRING, S_ESCAPE, S_UNICODE, S_LITERAL };

void JsonStream_Init(JsonStream *js, JsonValueFn onValue, JsonObjectFn onObject, void *user)
{
    memset(js, 0, sizeof(*js));
    js->onValue = onValue;
    js->onObject = onObject;
    js->user = user;
    js->state = S_VALUE;
}

const char *JsonStream_Key(const JsonStream *js, int depth)
{
    if (depth < 1 || depth > js->depth || depth > JSON_MAX_DEPTH)
        return "";
    return js->keys[depth];
}

static void Append(JsonStream *js, char c)
{
    if (js->len < JSON_VALUE_MAX - 1)
        js->buf[js->len++] = c;
}

static void AppendUtf8(JsonStream *js, unsigned cp)
{
    if (cp < 0x80)
        Append(js, (char)cp);
    else if (cp < 0x800)
    {
        Append(js, (char)(0xC0 | (cp >> 6)));
        Append(js, (char)(0x80 | (cp & 0x3F)));
    }
    else if (cp < 0x10000)
    {
        Append(js, (char)(0xE0 | (cp >> 12)));
        Append(js, (char)(0x80 | ((cp >> 6) & 0x3F)));
        Append(js, (char)(0x80 | (cp & 0x3F)));
    }
    else
    {
        Append(js, (char)(0xF0 | (cp >> 18)));
        Append(js, (char)(0x80 | ((cp >> 12) & 0x3F)));
        Append(js, (char)(0x80 | ((cp >> 6) & 0x3F)));
        Append(js, (char)(0x80 | (cp & 0x3F)));
    }
}

// A complete scalar (string, number, true/false/null): a key or a value.
static void Scalar(JsonStream *js, bool isString)
{
    js->buf[js->len] = '\0';
    bool inObject = js->depth > 0 && js->containers[js->depth] == '{';
    if (inObject && js->expectKey && isString)
    {
        strncpy(js->keys[js->depth], js->buf, JSON_KEY_MAX - 1);
        js->keys[js->depth][JSON_KEY_MAX - 1] = '\0';
        js->expectKey = false;
    }
    else
    {
        if (js->depth > 0 && js->containers[js->depth] == '[')
            js->keys[js->depth][0] = '\0';
        if (js->onValue != NULL)
            js->onValue(js, js->depth, js->depth > 0 ? js->keys[js->depth] : "", js->buf, isString);
    }
    js->len = 0;
}

static void Open(JsonStream *js, char container)
{
    if (js->depth > 0 && js->containers[js->depth] == '[')
        js->keys[js->depth][0] = '\0';
    if (js->depth >= JSON_MAX_DEPTH)
    {
        js->error = true;
        return;
    }
    if (container == '{' && js->onObject != NULL)
        js->onObject(js, js->depth, true);
    js->depth++;
    js->containers[js->depth] = container;
    js->keys[js->depth][0] = '\0';
    js->expectKey = container == '{';
}

static void Close(JsonStream *js)
{
    if (js->depth == 0)
    {
        js->error = true;
        return;
    }
    char container = js->containers[js->depth];
    js->depth--;
    if (container == '{' && js->onObject != NULL)
        js->onObject(js, js->depth, false);
    js->expectKey = false;
}

static int HexDigit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void JsonStream_Feed(JsonStream *js, const char *data, size_t length)
{
    for (size_t i = 0; i < length && !js->error; i++)
    {
        char c = data[i];
        switch (js->state)
        {
        case S_STRING:
            if (c == '"')
            {
                js->state = S_VALUE;
                Scalar(js, true);
            }
            else if (c == '\\')
                js->state = S_ESCAPE;
            else
                Append(js, c);
            break;
        case S_ESCAPE:
            js->state = S_STRING;
            switch (c)
            {
            case 'n': Append(js, '\n'); break;
            case 't': Append(js, '\t'); break;
            case 'r': Append(js, '\r'); break;
            case 'b': case 'f': break;
            case 'u':
                js->state = S_UNICODE;
                js->unicode = 0;
                js->unicodeDigits = 0;
                break;
            default: Append(js, c); break;     // \" \\ \/
            }
            break;
        case S_UNICODE:
        {
            int d = HexDigit(c);
            if (d < 0)
            {
                js->state = S_STRING;
                break;
            }
            js->unicode = (js->unicode << 4) | (unsigned)d;
            if (++js->unicodeDigits == 4)
            {
                js->state = S_STRING;
                unsigned cp = js->unicode;
                if (cp >= 0xD800 && cp <= 0xDBFF)
                    js->highSurrogate = cp;     // the low half follows as another \u
                else if (cp >= 0xDC00 && cp <= 0xDFFF && js->highSurrogate != 0)
                {
                    AppendUtf8(js, 0x10000 + ((js->highSurrogate - 0xD800) << 10) + (cp - 0xDC00));
                    js->highSurrogate = 0;
                }
                else
                {
                    AppendUtf8(js, cp);
                    js->highSurrogate = 0;
                }
            }
            break;
        }
        case S_LITERAL:
            if (c == ',' || c == '}' || c == ']' || c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == ':')
            {
                js->state = S_VALUE;
                Scalar(js, false);
                i--;    // the delimiter is handled as structure
            }
            else
                Append(js, c);
            break;
        default:    // S_VALUE: structure and whitespace
            switch (c)
            {
            case '{': Open(js, '{'); break;
            case '[': Open(js, '['); break;
            case '}': case ']': Close(js); break;
            case '"':
                js->state = S_STRING;
                js->len = 0;
                break;
            case ',':
                if (js->depth > 0 && js->containers[js->depth] == '{')
                    js->expectKey = true;
                break;
            case ':': case ' ': case '\n': case '\r': case '\t':
                break;
            default:
                js->state = S_LITERAL;
                js->len = 0;
                Append(js, c);
                break;
            }
            break;
        }
    }
}
