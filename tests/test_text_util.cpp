// 문자열 도우미(text_util) 테스트: UTF-8 변환, 대소문자 무시 비교, 자동 실행 명령
#include <cstdint>
#include <initializer_list>
#include <string>

#include "core/text_util.h"
#include "test_framework.h"

namespace {

// "소리 동시 출력 🎧"의 UTF-8 바이트 (마지막은 4바이트 이모지 U+1F3A7)
const char kSoundUtf8[] =
    "\xEC\x86\x8C\xEB\xA6\xAC \xEB\x8F\x99\xEC\x8B\x9C \xEC\xB6\x9C\xEB\xA0\xA5 \xF0\x9F\x8E\xA7";

// 코드 단위 목록으로 wstring을 만든다 (BMP 안의 값만 쓴다)
std::wstring units(std::initializer_list<uint32_t> list) {
    std::wstring w;
    for (const uint32_t u : list) w.push_back(static_cast<wchar_t>(u));
    return w;
}

uint32_t unitAt(const std::wstring& w, size_t i) { return static_cast<uint32_t>(w[i]); }

}  // namespace

SM_TEST(text_utf8_roundtrip) {
    const std::wstring w = L"소리 동시 출력 🎧";
    // 소스 파일이 UTF-8로 읽혔는지 먼저 확인한다 (MSVC는 /utf-8 필요)
    CHECK_EQ(unitAt(w, 0), 0xC18Cu);
    CHECK_EQ(unitAt(w, 2), 0x20u);
    if constexpr (sizeof(wchar_t) == 2) {
        CHECK_EQ(w.size(), static_cast<size_t>(11));
        CHECK_EQ(unitAt(w, 9), 0xD83Cu);
        CHECK_EQ(unitAt(w, 10), 0xDFA7u);
    } else {
        CHECK_EQ(w.size(), static_cast<size_t>(10));
        CHECK_EQ(unitAt(w, 9), 0x1F3A7u);
    }

    const std::string u = sm::toUtf8(w);
    CHECK_EQ(u, std::string(kSoundUtf8));
    CHECK_EQ(sm::fromUtf8(u), w);
    CHECK_EQ(sm::fromUtf8(std::string(kSoundUtf8)), w);

    CHECK_EQ(sm::toUtf8(std::wstring()), std::string());
    CHECK_EQ(sm::fromUtf8(std::string()), std::wstring());
    CHECK_EQ(sm::toUtf8(L"abc"), std::string("abc"));
    CHECK_EQ(sm::fromUtf8("abc"), std::wstring(L"abc"));
}

SM_TEST(text_utf8_all_lengths) {
    // 1·2·3·4바이트 경계값이 왕복된다
    const char kText[] = "\x7F" "\xC2\x80" "\xDF\xBF" "\xE0\xA0\x80" "\xEF\xBF\xBF" "\xF0\x90\x80\x80"
                         "\xF4\x8F\xBF\xBF";
    const std::string s(kText);
    const std::wstring w = sm::fromUtf8(s);
    if constexpr (sizeof(wchar_t) == 2) {
        CHECK_EQ(w, units({0x7F, 0x80, 0x7FF, 0x800, 0xFFFF, 0xD800, 0xDC00, 0xDBFF, 0xDFFF}));
    } else {
        std::wstring expect = units({0x7F, 0x80, 0x7FF, 0x800, 0xFFFF});
        const uint32_t high[2] = {0x10000u, 0x10FFFFu};
        for (const uint32_t c : high) expect.push_back(static_cast<wchar_t>(c));
        CHECK_EQ(w, expect);
    }
    CHECK_EQ(sm::toUtf8(w), s);

    // NUL 문자도 그대로 지나간다
    const std::string withNul("a\0b", 3);
    CHECK_EQ(sm::fromUtf8(withNul), std::wstring(L"a\0b", 3));
    CHECK_EQ(sm::toUtf8(std::wstring(L"a\0b", 3)), withNul);
}

SM_TEST(text_utf16_surrogates) {
    // 서로게이트 쌍은 하나의 문자로 합친다 (16비트 wchar_t의 표현)
    CHECK_EQ(sm::toUtf8(units({0xD83C, 0xDFA7})), std::string("\xF0\x9F\x8E\xA7"));
    // 짝 없는 서로게이트는 U+FFFD
    CHECK_EQ(sm::toUtf8(units({'a', 0xD800, 'b'})), std::string("a\xEF\xBF\xBD" "b"));
    CHECK_EQ(sm::toUtf8(units({'a', 0xDC00, 'b'})), std::string("a\xEF\xBF\xBD" "b"));
    CHECK_EQ(sm::toUtf8(units({0xD83C})), std::string("\xEF\xBF\xBD"));
    CHECK_EQ(sm::toUtf8(units({0xDFA7, 0xD83C})), std::string("\xEF\xBF\xBD\xEF\xBF\xBD"));
    CHECK_EQ(sm::toUtf8(units({0xD83C, 0xD83C, 0xDFA7})), std::string("\xEF\xBF\xBD\xF0\x9F\x8E\xA7"));
    if constexpr (sizeof(wchar_t) == 4) {
        // 32비트 wchar_t에서 유니코드 범위를 넘는 값도 U+FFFD
        uint32_t big = 0x110000u;
        std::wstring w;
        w.push_back(static_cast<wchar_t>(big));
        CHECK_EQ(sm::toUtf8(w), std::string("\xEF\xBF\xBD"));
    }
}

SM_TEST(text_utf8_invalid_bytes) {
    const uint32_t r = 0xFFFDu;
    // 혼자 있는 이어짐 바이트, 쓰지 않는 첫 바이트
    CHECK_EQ(sm::fromUtf8("a\x80" "b"), units({'a', r, 'b'}));
    CHECK_EQ(sm::fromUtf8("\xFF"), units({r}));
    CHECK_EQ(sm::fromUtf8("\xF5\x80"), units({r, r}));
    // 너무 긴 표현(overlong)
    CHECK_EQ(sm::fromUtf8("\xC0\xAF"), units({r, r}));
    CHECK_EQ(sm::fromUtf8("\xE0\x80\xAF"), units({r, r, r}));
    // 서로게이트를 UTF-8로 쓴 것
    CHECK_EQ(sm::fromUtf8("\xED\xA0\x80"), units({r, r, r}));
    // U+10FFFF 초과
    CHECK_EQ(sm::fromUtf8("\xF4\x90\x80\x80"), units({r, r, r, r}));
    // 중간에 끊긴 문자는 U+FFFD 하나로 바꾸고, 끊은 바이트부터 다시 읽는다
    CHECK_EQ(sm::fromUtf8("\xE6\x97"), units({r}));
    CHECK_EQ(sm::fromUtf8("\xE6\x97" "A"), units({r, 'A'}));
    CHECK_EQ(sm::fromUtf8("\xF0\x9F\x8E" "\xC3\xA9"), units({r, 0xE9}));
}

SM_TEST(autostart_command_quotes_path) {
    CHECK_EQ(sm::makeAutostartCommand(L"C:\\게임 폴더\\SoundMirror.exe"),
             std::wstring(L"\"C:\\게임 폴더\\SoundMirror.exe\" --tray"));
}

SM_TEST(autostart_extract_path) {
    CHECK_EQ(sm::extractExePath(L"\"C:\\A B\\x.exe\" --tray"), std::wstring(L"C:\\A B\\x.exe"));
    CHECK_EQ(sm::extractExePath(L"C:\\x.exe --tray"), std::wstring(L"C:\\x.exe"));
    CHECK(sm::equalsIgnoreCase(L"C:\\X.EXE", L"c:\\x.exe"));

    // 만든 명령에서 다시 꺼내면 원래 경로
    const std::wstring path = L"C:\\게임 폴더\\SoundMirror.exe";
    CHECK_EQ(sm::extractExePath(sm::makeAutostartCommand(path)), path);
    // 앞쪽 공백 무시, 빈 문자열, 닫는 따옴표가 없을 때, 인자가 없을 때
    CHECK_EQ(sm::extractExePath(L"   \"C:\\A B\\x.exe\""), std::wstring(L"C:\\A B\\x.exe"));
    CHECK_EQ(sm::extractExePath(L" \tC:\\x.exe"), std::wstring(L"C:\\x.exe"));
    CHECK_EQ(sm::extractExePath(L"C:\\x.exe\t--tray"), std::wstring(L"C:\\x.exe"));
    CHECK_EQ(sm::extractExePath(L""), std::wstring());
    CHECK_EQ(sm::extractExePath(L"    "), std::wstring());
    CHECK_EQ(sm::extractExePath(L"\"C:\\no end"), std::wstring(L"C:\\no end"));
    CHECK_EQ(sm::extractExePath(L"\"\" --tray"), std::wstring());
}

SM_TEST(text_timestamped_backup_path) {
    // ini 경로 + ".YYYYMMDD-HHMMSS.bak", 2자리 값은 앞을 0으로 채운다
    CHECK_EQ(sm::timestampedBackupPath(L"C:\\게임 폴더\\SoundMirror.ini", 2026, 12, 17, 9, 5, 7),
             std::wstring(L"C:\\게임 폴더\\SoundMirror.ini.20261217-090507.bak"));
    CHECK_EQ(sm::timestampedBackupPath(L"SoundMirror.ini", 2027, 1, 2, 23, 59, 59),
             std::wstring(L"SoundMirror.ini.20270102-235959.bak"));
    CHECK_EQ(sm::timestampedBackupPath(L"a.ini", 2026, 10, 31, 0, 0, 0), std::wstring(L"a.ini.20261031-000000.bak"));
    // 연도도 4자리로 채우고, 자릿수보다 큰 값은 자르지 않는다
    CHECK_EQ(sm::timestampedBackupPath(L"a.ini", 999, 1, 1, 1, 1, 1), std::wstring(L"a.ini.09990101-010101.bak"));
    CHECK_EQ(sm::timestampedBackupPath(L"a.ini", 12345, 1, 1, 100, 1, 1), std::wstring(L"a.ini.123450101-1000101.bak"));
    // 경로가 비어도 붙이기만 한다
    CHECK_EQ(sm::timestampedBackupPath(L"", 2026, 1, 1, 0, 0, 0), std::wstring(L".20260101-000000.bak"));
}

SM_TEST(text_equals_ignore_case_ascii_only) {
    CHECK(sm::equalsIgnoreCase(L"", L""));
    CHECK(sm::equalsIgnoreCase(L"{0.0.0.00000000}.{ABCDEF}", L"{0.0.0.00000000}.{abcdef}"));
    CHECK(!sm::equalsIgnoreCase(L"abc", L"abd"));
    CHECK(!sm::equalsIgnoreCase(L"abc", L"abcd"));
    CHECK(!sm::equalsIgnoreCase(L"abcd", L"abc"));
    // ASCII 밖의 대소문자는 무시하지 않는다 (U+00C4 / U+00E4)
    CHECK(!sm::equalsIgnoreCase(L"\u00C4", L"\u00E4"));
    // 글자 사이의 거리가 32인 기호는 대소문자가 아니다 ('@'와 '`', '['와 '{')
    CHECK(!sm::equalsIgnoreCase(L"@", L"`"));
    CHECK(!sm::equalsIgnoreCase(L"[", L"{"));
    CHECK(sm::equalsIgnoreCase(L"\uAC8C\uC784", L"\uAC8C\uC784"));
}
