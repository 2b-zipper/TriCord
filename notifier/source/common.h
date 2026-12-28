// TriCord Notifier: shared helpers (SD card files through FS:USER, log).
#ifndef NOTIFIER_COMMON_H
#define NOTIFIER_COMMON_H

#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NOTIFIER_DIR        "/3ds/TriCord/notifier"
#define NOTIFIER_LOG        NOTIFIER_DIR "/notifier.log"
#define NOTIFIER_SESSION    NOTIFIER_DIR "/session.bin"    // written by TriCord (console-key encrypted)
#define NOTIFIER_STATE      NOTIFIER_DIR "/state.txt"      // what was already seen
#define NOTIFIER_INBOX      NOTIFIER_DIR "/inbox.txt"      // notifications for TriCord to pick up
#define NOTIFIER_HEARTBEAT  NOTIFIER_DIR "/app_running"    // TriCord writes osGetTime() here while it runs
#define NOTIFIER_READ_FLAG  NOTIFIER_DIR "/read"           // TriCord: "everything was read", turns the light off
#define NOTIFIER_OFF        NOTIFIER_DIR "/off"            // exists while the user turned the notifier off
#define NOTIFIER_STATUS     NOTIFIER_DIR "/status.txt"     // what the notifier is doing (shown in TriCord)
#define NOTIFIER_TEST       NOTIFIER_DIR "/test"           // TriCord asks for a test notification
#define NOTIFIER_OPEN_LIST  NOTIFIER_DIR "/open_list"      // the list asked to open TriCord on its notifications

void        Log(const char *format, ...) __attribute__((format(printf, 1, 2)));
void        Log_Trim(void);

// Whole small files. ReadFile adds a terminating 0 (capacity includes it).
bool        File_Read(const char *path, char *buffer, u32 capacity, u32 *length);
bool        File_Write(const char *path, const void *data, u32 length);
bool        File_Append(const char *path, const char *text);
bool        File_Exists(const char *path);
void        File_Delete(const char *path);
void        File_MakeDirs(void);

// UTF-8 to what the overlay's font has (printable ASCII): accents dropped, emoji removed,
// <:name:id> -> :name:, <@id> -> @, newlines -> spaces. out holds at most capacity - 1 chars.
void        Text_ToAscii(const char *in, char *out, size_t capacity);

// Snowflakes are decimal strings: compares them as numbers.
int         Snowflake_Compare(const char *a, const char *b);

#endif
