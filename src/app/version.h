#pragma once
// SoundMirror version: the one place to change it. ASCII only (app.rc includes this file and
// rc.exe and windres read it in different code pages).
// - app.rc builds FILEVERSION / PRODUCTVERSION and the FileVersion / ProductVersion strings from these.
// - .github/workflows/release.yml reads SM_VERSION_STR with the regex #define\s+SM_VERSION_STR\s+"([0-9.]+)"
//   so keep that line in this exact form.
// - app.manifest keeps its own assemblyIdentity version (1.0.0.0) on purpose.

#define SM_VERSION_MAJOR 1
#define SM_VERSION_MINOR 0
#define SM_VERSION_PATCH 0
#define SM_VERSION_STR "1.0.0"
#define SM_VERSION_FILE_STR "1.0.0.0"

#ifndef RC_INVOKED
// Wide copy of SM_VERSION_STR for the code (L"1.0.0"), made by token pasting like TEXT().
// Not needed by the resource compiler, so it is hidden from it.
#define SM_VERSION_WIDEN2_(s) L##s
#define SM_VERSION_WIDEN_(s) SM_VERSION_WIDEN2_(s)
#define SM_VERSION_WSTR SM_VERSION_WIDEN_(SM_VERSION_STR)
#endif
