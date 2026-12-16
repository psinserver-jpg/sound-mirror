#pragma once
// 기록 파일 (스레드 안전). 오디오 스레드 루프 안에서는 부르지 않는다.
#include <windows.h>

#include <string>

namespace sm {

// 파일이 1MB를 넘으면 path + L".old"로 바꾸고 새로 시작한다. 새 파일은 UTF-8 BOM으로 시작한다.
void logOpen(const std::wstring& path);
void logClose();

// "[YYYY-MM-DD HH:MM:SS.mmm] " + 본문 + "\r\n"을 UTF-8로 쓰고 바로 flush.
// 파일이 열려 있지 않으면 아무것도 하지 않는다. 형식은 vswprintf와 같다.
void logLine(const wchar_t* fmt, ...);

// logOpen에 넘긴 경로 (열지 않았으면 빈 문자열)
const std::wstring& logFilePath();

// "0x88890004 AUDCLNT_E_DEVICE_INVALIDATED" 처럼 코드와 이름. 모르는 코드는 FormatMessageW 결과.
std::wstring hrText(HRESULT hr);

}  // namespace sm
