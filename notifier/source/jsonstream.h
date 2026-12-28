// Streaming JSON reader: bytes in, events out, in constant memory (the DM list of a busy account
// is hundreds of KB, more than this sysmodule can hold). Only what the notifier needs: keys and
// scalar values with their depth and the key of each enclosing level.
#ifndef NOTIFIER_JSONSTREAM_H
#define NOTIFIER_JSONSTREAM_H

#include <stdbool.h>
#include <stddef.h>

#define JSON_MAX_DEPTH  12
#define JSON_KEY_MAX    32
#define JSON_VALUE_MAX  600     // longer strings are cut (message contents are shown cut anyway)

typedef struct JsonStream JsonStream;

// depth: 1 = inside the top-level container. keys[d] = the key of the value at depth d ("" in arrays).
typedef void (*JsonValueFn)(JsonStream *js, int depth, const char *key, const char *value, bool isString);
// An object starts (open = true) or ends at depth (the depth of its members is depth + 1).
typedef void (*JsonObjectFn)(JsonStream *js, int depth, bool open);

struct JsonStream
{
    JsonValueFn  onValue;
    JsonObjectFn onObject;
    void        *user;
    // state
    int     depth;
    char    containers[JSON_MAX_DEPTH + 1];     // '{' or '['
    char    keys[JSON_MAX_DEPTH + 1][JSON_KEY_MAX];
    bool    expectKey;
    int     state;
    char    buf[JSON_VALUE_MAX];
    int     len;
    unsigned unicode;
    int     unicodeDigits;
    unsigned highSurrogate;
    bool    error;
};

void JsonStream_Init(JsonStream *js, JsonValueFn onValue, JsonObjectFn onObject, void *user);
void JsonStream_Feed(JsonStream *js, const char *data, size_t length);
// The key of an enclosing level (1..depth), "" if out of range.
const char *JsonStream_Key(const JsonStream *js, int depth);

#endif
