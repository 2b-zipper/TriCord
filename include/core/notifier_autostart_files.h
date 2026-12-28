// "Start with the console" (TriCord's settings, source/core/notifier_autostart.cpp): shared by TriCord
// and the notifier. Taken from 3DS Achievements (autostart_files.h, GPLv3).
//
// Luma's loader lets a file on the SD card replace a module's exheader, /luma/titles/<module>/exheader.bin
// (only with "Enable game patching" and "Enable loading external FIRMs and modules" on), and pm starts a
// module's dependencies with it. So TriCord copies the exheader of a module started at boot (the host)
// with the notifier first in its dependency list, and the notifier starts with the console.
//
// TriCord keeps a record of it (AUTOSTART_RECORD). The notifier guards the boot: when the console starts
// it, it leaves AUTOSTART_TRY until the HOME Menu is up; if it finds the file left by the last start, that
// boot never got there, so it removes the copy and the record and leaves AUTOSTART_FAILED for TriCord.
// The copy must change if TriCord's copy (source/core/notifier_autostart.cpp) does.
#ifndef NOTIFIER_AUTOSTART_FILES_H
#define NOTIFIER_AUTOSTART_FILES_H

#define NOTIFIER_TID            0x0004013000DC0D02ULL

#define AUTOSTART_RECORD        "/3ds/TriCord/notifier/autostart.txt"   // "host <16 hex digits>": the setting is on
#define AUTOSTART_TRY           "/3ds/TriCord/notifier/autostart_try"   // a boot started the notifier, not up yet
#define AUTOSTART_FAILED        "/3ds/TriCord/notifier/autostart_failed"// the notifier turned the setting off
#define AUTOSTART_TITLES        "/luma/titles"                          // + "/<16 hex digits>/exheader.bin"

#define AUTOSTART_EXHEADER_SIZE 0x400   // ExHeader_Info. Luma's loader stops the console on any other size but 0x800
#define AUTOSTART_DEPS_OFFSET   0x40    // its dependency list: 48 title IDs, 0 after the last

#endif
