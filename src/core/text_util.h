#pragma once
// 문자열 도우미 (플랫폼 독립). wchar_t가 16비트(윈도우)든 32비트(Mac/Linux)든 동작한다.
#include <string>

namespace sm {

// wstring -> UTF-8. 16비트 wchar_t에서는 서로게이트 쌍을 합쳐서 변환하고, 짝 없는 서로게이트는 U+FFFD
std::string toUtf8(const std::wstring& w);

// UTF-8 -> wstring. 잘못된 바이트열은 U+FFFD. 16비트 wchar_t에서는 BMP 밖 문자를 서로게이트 쌍으로
std::wstring fromUtf8(const std::string& s);

// ASCII 범위만 대소문자를 무시하고 비교
bool equalsIgnoreCase(const std::wstring& a, const std::wstring& b);

// 자동 실행 명령: L"\"" + exePath + L"\" --tray"
std::wstring makeAutostartCommand(const std::wstring& exePath);

// 명령줄에서 exe 경로만 꺼낸다. 따옴표로 시작하면 다음 따옴표까지, 아니면 첫 공백 전까지.
// 앞쪽 공백은 무시한다. 빈 문자열이면 빈 문자열.
std::wstring extractExePath(const std::wstring& commandLine);

// 시각을 붙인 설정 파일 보관 경로: iniPath + ".YYYYMMDD-HHMMSS.bak" (연도는 4자리, 나머지는 2자리로 앞을 0으로 채운다.
// 자릿수보다 큰 값은 자르지 않는다). 예: "C:\SM\SoundMirror.ini", 2026-12-17 09:05:07
//   -> "C:\SM\SoundMirror.ini.20261217-090507.bak"
std::wstring timestampedBackupPath(const std::wstring& iniPath, unsigned year, unsigned month, unsigned day,
                                   unsigned hour, unsigned minute, unsigned second);

}  // namespace sm
