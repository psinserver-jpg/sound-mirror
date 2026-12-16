// 실행 파일 위치와 설정·기록 파일을 둘 폴더
#include "win/paths.h"

#include <windows.h>
#include <shlobj.h>

#include <cwchar>
#include <iterator>
#include <string>
#include <vector>

namespace sm {
namespace {

// 윈도우 경로의 최대 길이(\\?\ 경로 포함)는 32767자다
constexpr size_t kMaxPathChars = 32768;

// 끝의 \ 또는 / 를 지운다 (드라이브 루트 "C:\"는 "C:"가 된다)
std::wstring withoutTrailingSlash(std::wstring path) {
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    return path;
}

bool isDirectory(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

// dir 안에 파일을 새로 만들 수 있는지 본다. 만든 파일은 핸들을 닫을 때 지워진다.
bool canCreateFileIn(const std::wstring& dir) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        wchar_t name[64];
        std::swprintf(name, std::size(name), L"\\SoundMirror-write-test-%lu-%d.tmp", GetCurrentProcessId(), attempt);
        const std::wstring probe = dir + name;
        // FILE_FLAG_DELETE_ON_CLOSE에는 DELETE 권한이 필요하므로 함께 요청한다
        HANDLE file = CreateFileW(probe.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
            return true;
        }
        // 같은 이름이 남아 있으면 다른 이름으로 다시, 그 밖의 실패(권한 없음 등)는 쓸 수 없는 폴더
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) return false;
    }
    return false;
}

std::wstring environmentVariable(const wchar_t* name) {
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);  // 끝 NUL 포함 길이
    if (needed == 0) return std::wstring();
    std::vector<wchar_t> buffer(static_cast<size_t>(needed) + 1, L'\0');
    const DWORD got = GetEnvironmentVariableW(name, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (got == 0 || got >= buffer.size()) return std::wstring();
    return std::wstring(buffer.data(), got);
}

// %LOCALAPPDATA% (예: C:\Users\이름\AppData\Local). 못 구하면 빈 문자열
std::wstring localAppDataDirectory() {
    PWSTR raw = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_LocalAppData, static_cast<DWORD>(KF_FLAG_DEFAULT), nullptr, &raw);
    std::wstring dir;
    if (SUCCEEDED(hr) && raw != nullptr) dir = raw;
    CoTaskMemFree(raw);  // 성공·실패와 상관없이 해제해야 한다 (nullptr도 괜찮다)
    if (dir.empty()) dir = environmentVariable(L"LOCALAPPDATA");
    return withoutTrailingSlash(dir);
}

std::wstring computeDataDirectory() {
    const std::wstring exeDir = exeDirectory();
    if (!exeDir.empty() && canCreateFileIn(exeDir)) return exeDir;

    // exe 폴더에 쓸 수 없으면(Program Files 등) %LOCALAPPDATA%\SoundMirror
    const std::wstring local = localAppDataDirectory();
    if (!local.empty()) {
        const std::wstring dir = local + L"\\SoundMirror";
        CreateDirectoryW(dir.c_str(), nullptr);  // 이미 있으면 실패하지만 상관없다
        if (isDirectory(dir)) return dir;
    }
    // 마지막 수단: 쓸 수 없더라도 exe 폴더 (설정 저장·기록만 실패하고 프로그램은 돈다)
    return exeDir;
}

}  // namespace

std::wstring exePath() {
    std::vector<wchar_t> buffer(MAX_PATH);
    while (buffer.size() <= 2 * kMaxPathChars) {
        const DWORD n = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (n == 0) return std::wstring();
        // 버퍼가 모자라면 n == 버퍼 크기(잘림)이므로 늘려서 다시 부른다
        if (n < buffer.size()) return std::wstring(buffer.data(), n);
        buffer.resize(buffer.size() * 2);
    }
    return std::wstring();
}

std::wstring exeDirectory() {
    const std::wstring path = exePath();
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return std::wstring();
    return withoutTrailingSlash(path.substr(0, slash));
}

std::wstring dataDirectory() {
    // 처음 한 번만 계산한다 (C++11 이후 함수 안 static 초기화는 스레드 안전)
    static const std::wstring dir = computeDataDirectory();
    return dir;
}

}  // namespace sm
