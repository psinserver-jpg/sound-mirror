#pragma once
// SoundMirror version: the one place to change it. ASCII only (app.rc includes this file and
// rc.exe and windres read it in different code pages).
// Change the five lines below together. If they disagree, the build stops (static_assert at the end):
//   SM_VERSION_STR must be "MAJOR.MINOR.PATCH" and SM_VERSION_FILE_STR must be SM_VERSION_STR + ".0".
// - app.rc builds FILEVERSION / PRODUCTVERSION from MAJOR / MINOR / PATCH and the FileVersion /
//   ProductVersion strings from SM_VERSION_FILE_STR. The startup log line uses SM_VERSION_STR.
// - .github/workflows/release.yml reads the five lines with regexes such as
//   #define\s+SM_VERSION_STR\s+"([0-9.]+)" and #define\s+SM_VERSION_MAJOR\s+(\d+)
//   and checks the same two rules before building, so keep each line in this exact form.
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

// Compile-time check that the five lines above agree. rc.exe and windres never see this block,
// so the # stringizing stays out of the resource compiler. main_window.cpp and
// tools/check_win_headers.cpp include this header: make win, make check-win-headers and the
// MSVC build all stop on a mismatch.
#define SM_VERSION_STRINGIZE2_(x) #x
#define SM_VERSION_STRINGIZE_(x) SM_VERSION_STRINGIZE2_(x)
namespace sm_version_check {
// True when the two C strings are equal (one return statement, so it is constexpr in C++11 too).
constexpr bool sameText(const char* a, const char* b) { return *a == *b && (*a == '\0' || sameText(a + 1, b + 1)); }
static_assert(sameText(SM_VERSION_STR,
                       SM_VERSION_STRINGIZE_(SM_VERSION_MAJOR) "." SM_VERSION_STRINGIZE_(SM_VERSION_MINOR) "."
                           SM_VERSION_STRINGIZE_(SM_VERSION_PATCH)),
              "SM_VERSION_STR must be MAJOR.MINOR.PATCH");
static_assert(sameText(SM_VERSION_FILE_STR, SM_VERSION_STR ".0"), "SM_VERSION_FILE_STR must be SM_VERSION_STR.0");
}  // namespace sm_version_check
#endif
