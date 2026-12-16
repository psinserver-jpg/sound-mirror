#pragma once
// 기록 파일 (스레드 안전). 오디오 스레드 루프 안에서는 부르지 않는다.
#include <windows.h>

#include <string>

namespace sm {

// 파일이 1MB를 넘으면 path + L".old"로 바꾸고 새로 시작한다. 새 파일은 UTF-8 BOM으로 시작한다.
// 프로그램 시작 때 한 번만 부른다 (logFilePath()가 잠그지 않고 참조를 돌려주기 때문).
void logOpen(const std::wstring& path);
void logClose();

// "[YYYY-MM-DD HH:MM:SS.mmm] " + 본문 + "\r\n"을 UTF-8로 쓰고 바로 flush.
// 파일이 열려 있지 않으면 아무것도 하지 않는다. 형식은 vswprintf와 같다.
// mingw(C99 방식)와 MSVC에서 똑같이 동작하도록 wide 문자열은 꼭 %ls, DWORD는 %lu, LONG은 %ld로 쓴다
// (%s만 쓰면 mingw에서 char*로 읽혀 글자가 깨진다).
void logLine(const wchar_t* fmt, ...);

// logOpen에 넘긴 경로 (열지 않았으면 빈 문자열)
const std::wstring& logFilePath();

// "0x88890004 AUDCLNT_E_DEVICE_INVALIDATED" 처럼 코드와 이름. 모르는 코드는 FormatMessageW 결과.
std::wstring hrText(HRESULT hr);

}  // namespace sm
