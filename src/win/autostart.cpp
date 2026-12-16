// 윈도우 켤 때 자동 실행 (HKCU\Software\Microsoft\Windows\CurrentVersion\Run, 값 이름 "SoundMirror")
#include "win/autostart.h"

#include <windows.h>

#include <string>
#include <vector>

#include "core/text_util.h"
#include "win/log.h"
#include "win/paths.h"

namespace sm {
namespace {

const wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
// 작업 관리자 '시작 프로그램' 탭에서 끈 항목이 기록되는 곳. 값(REG_BINARY)의 첫 바이트 홀수 = 사용 안 함
const wchar_t kStartupApprovedKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
const wchar_t kValueName[] = L"SoundMirror";

// REG_SZ(또는 펼친 REG_EXPAND_SZ) 값을 읽는다. 없거나 실패하면 false
bool readRegistryString(HKEY root, const wchar_t* subKey, const wchar_t* name, std::wstring* out) {
    DWORD bytes = 0;
    LSTATUS status = RegGetValueW(root, subKey, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes);
    if (status != ERROR_SUCCESS && status != ERROR_MORE_DATA) return false;

    // 두 번 사이에 값이 바뀌어 ERROR_MORE_DATA가 나면 새 크기로 다시 읽는다
    for (int attempt = 0; attempt < 4; ++attempt) {
        // bytes는 끝 NUL을 포함한 바이트 수. 홀수 크기에도 안전하게 2글자 여유를 둔다
        std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 2, L'\0');
        DWORD size = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
        status = RegGetValueW(root, subKey, name, RRF_RT_REG_SZ, nullptr, buffer.data(), &size);
        if (status == ERROR_SUCCESS) {
            buffer.back() = L'\0';  // RegGetValueW가 NUL로 끝내 주지만 한 번 더 확실히
            *out = buffer.data();   // 첫 NUL까지
            return true;
        }
        if (status != ERROR_MORE_DATA) return false;
        bytes = size;  // 필요한 크기
    }
    return false;
}

// 작업 관리자에서 이 항목을 '사용 안 함'으로 바꿨는지
bool isDisabledInTaskManager() {
    BYTE data[32] = {};
    DWORD size = static_cast<DWORD>(sizeof(data));
    const LSTATUS status =
        RegGetValueW(HKEY_CURRENT_USER, kStartupApprovedKey, kValueName, RRF_RT_REG_BINARY, nullptr, data, &size);
    if (status != ERROR_SUCCESS || size == 0) return false;  // 기록이 없으면 켜진 것으로 본다
    return (data[0] & 0x01) != 0;                          // 02 = 사용, 03 = 사용 안 함
}

// 작업 관리자의 '사용 안 함' 기록을 지운다 (없으면 성공)
bool clearTaskManagerFlag() {
    const LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, kStartupApprovedKey, kValueName);
    return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}

}  // namespace

bool isAutostartEnabled() {
    std::wstring command;
    if (!readRegistryString(HKEY_CURRENT_USER, kRunKey, kValueName, &command)) return false;

    const std::wstring registered = extractExePath(command);
    const std::wstring current = exePath();
    if (registered.empty() || current.empty()) return false;
    // exe를 옮긴 뒤라면 경로가 달라 false (체크가 풀린 것으로 보인다)
    if (!equalsIgnoreCase(registered, current)) return false;
    // 작업 관리자에서 꺼 두었으면 윈도우가 실행하지 않으므로 false
    return !isDisabledInTaskManager();
}

bool setAutostart(bool enable) {
    if (!enable) {
        const LSTATUS status = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kValueName);
        clearTaskManagerFlag();  // 남은 기록 정리 (실패해도 상관없다)
        if (status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return true;
        logLine(L"자동 실행 해제 실패 (오류 %ld)", static_cast<long>(status));
        return false;
    }

    const std::wstring path = exePath();
    if (path.empty()) {
        logLine(L"자동 실행 등록 실패: exe 경로를 알 수 없음");
        return false;
    }
    const std::wstring command = makeAutostartCommand(path);
    // 크기는 끝 NUL을 포함한 바이트 수
    const DWORD bytes = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
    const LSTATUS status = RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kValueName, REG_SZ, command.c_str(), bytes);
    if (status != ERROR_SUCCESS) {
        logLine(L"자동 실행 등록 실패 (오류 %ld)", static_cast<long>(status));
        return false;
    }
    // 예전에 작업 관리자에서 꺼 두었다면 그 기록을 지워야 실제로 실행된다
    if (!clearTaskManagerFlag()) {
        logLine(L"자동 실행 등록: 작업 관리자의 '사용 안 함' 기록을 지우지 못함");
        return false;
    }
    logLine(L"자동 실행 등록: %ls", command.c_str());
    return true;
}

}  // namespace sm
