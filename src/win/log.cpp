// 기록 파일 (스레드 안전, 1MB 회전, UTF-8)
//
// 형식 문자열 주의: 컴파일러마다 vswprintf의 "%s" 해석이 다르다
// (MSVC는 wchar_t*, mingw의 C99 printf는 char*). wide 문자열은 항상 "%ls"로 넘긴다.
#include "win/log.h"

#include <cstdarg>
#include <cstdint>
#include <cwchar>
#include <iterator>
#include <string>
#include <vector>

#include "core/text_util.h"

namespace sm {
namespace {

constexpr long long kMaxLogBytes = 1024LL * 1024LL;  // 이 크기를 넘으면 회전
constexpr char kUtf8Bom[] = "\xEF\xBB\xBF";
constexpr DWORD kUtf8BomBytes = 3;

// SRWLOCK은 상수 초기화되므로 정적 초기화 순서 문제가 없다
SRWLOCK g_lock = SRWLOCK_INIT;
HANDLE g_file = nullptr;  // 열린 기록 파일(없으면 nullptr), g_lock으로 보호
long long g_size = 0;     // 지금 파일 크기(바이트), g_lock으로 보호

// 종료 중(다른 정적 객체 소멸자)에 기록해도 안전하도록 일부러 해제하지 않는다
std::wstring& pathStorage() {
    static std::wstring* path = new std::wstring();
    return *path;
}

class ExclusiveLock {
public:
    explicit ExclusiveLock(SRWLOCK* lock) : lock_(lock) { AcquireSRWLockExclusive(lock_); }
    ~ExclusiveLock() { ReleaseSRWLockExclusive(lock_); }
    ExclusiveLock(const ExclusiveLock&) = delete;
    ExclusiveLock& operator=(const ExclusiveLock&) = delete;

private:
    SRWLOCK* lock_;
};

// 파일 크기. 없거나 읽을 수 없으면 0
long long fileSizeOf(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
    const unsigned long long size =
        (static_cast<unsigned long long>(data.nFileSizeHigh) << 32) | static_cast<unsigned long long>(data.nFileSizeLow);
    return static_cast<long long>(size);
}

// 핸들 전체에 바이트를 쓴다. 다 쓰면 true
bool writeAll(HANDLE file, const char* data, size_t size) {
    while (size > 0) {
        const DWORD chunk = size > 0x10000000u ? 0x10000000u : static_cast<DWORD>(size);
        DWORD written = 0;
        if (!WriteFile(file, data, chunk, &written, nullptr) || written == 0) return false;
        data += written;
        size -= written;
    }
    return true;
}

// g_lock을 잡은 상태에서만 부른다
void closeLocked() {
    if (g_file != nullptr) {
        CloseHandle(g_file);
        g_file = nullptr;
    }
    g_size = 0;
}

// g_lock을 잡은 상태에서만 부른다. 1MB를 넘은 파일은 .old로 바꾸고 새로 연다.
void openLocked() {
    const std::wstring& path = pathStorage();
    if (path.empty()) return;

    bool truncate = false;
    if (fileSizeOf(path) > kMaxLogBytes) {
        const std::wstring oldPath = path + L".old";
        if (!MoveFileExW(path.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            // 이름을 못 바꾸면(.old를 다른 프로그램이 잡고 있는 등) 내용을 비우고 새로 시작한다
            truncate = true;
        }
    }

    // FILE_APPEND_DATA만 요청하면 모든 쓰기가 파일 끝에 붙는다(바이트 그대로, 변환 없음).
    // 다른 프로그램(메모장 등)이 읽거나 지울 수 있게 공유한다. 자식 프로세스에는 상속되지 않는다.
    const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    HANDLE file = INVALID_HANDLE_VALUE;
    if (truncate) {
        file = CreateFileW(path.c_str(), FILE_APPEND_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES, share, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (file == INVALID_HANDLE_VALUE) {
        file = CreateFileW(path.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES, share, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (file == INVALID_HANDLE_VALUE) return;  // 기록 없이 계속한다

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) size.QuadPart = 0;
    g_file = file;
    g_size = static_cast<long long>(size.QuadPart);

    if (g_size == 0) {
        // 새 파일은 UTF-8 BOM으로 시작한다 (메모장 등에서 한국어가 깨지지 않게)
        if (writeAll(g_file, kUtf8Bom, kUtf8BomBytes)) g_size = kUtf8BomBytes;
    }
}

// vswprintf로 본문을 만든다. 버퍼가 모자라면 키워서 다시 시도한다.
std::wstring formatBody(const wchar_t* fmt, va_list args) {
    size_t capacity = 512;
    for (int attempt = 0; attempt < 4; ++attempt) {
        std::vector<wchar_t> buffer(capacity);
        va_list copy;
        va_copy(copy, args);
        const int n = std::vswprintf(buffer.data(), buffer.size(), fmt, copy);
        va_end(copy);
        // 잘리면 MSVC는 음수, 일부 구현은 필요한 길이를 돌려준다. 둘 다 다시 시도한다.
        if (n >= 0 && static_cast<size_t>(n) < buffer.size()) {
            return std::wstring(buffer.data(), static_cast<size_t>(n));
        }
        capacity *= 8;  // 512 -> 4096 -> 32768 -> 262144
    }
    // 끝까지 실패하면(형식 오류 등) 형식 문자열을 그대로 남긴다
    return std::wstring(L"(형식 오류) ") + fmt;
}

struct HrName {
    uint32_t code;
    const wchar_t* name;
};

// 값은 audioclient.h / winerror.h의 정의와 같다
const HrName kHrNames[] = {
    {0x00000000u, L"S_OK"},
    {0x00000001u, L"S_FALSE"},
    {0x08890001u, L"AUDCLNT_S_BUFFER_EMPTY"},
    {0x08890002u, L"AUDCLNT_S_THREAD_ALREADY_REGISTERED"},
    {0x08890003u, L"AUDCLNT_S_POSITION_STALLED"},
    {0x88890001u, L"AUDCLNT_E_NOT_INITIALIZED"},
    {0x88890002u, L"AUDCLNT_E_ALREADY_INITIALIZED"},
    {0x88890003u, L"AUDCLNT_E_WRONG_ENDPOINT_TYPE"},
    {0x88890004u, L"AUDCLNT_E_DEVICE_INVALIDATED"},
    {0x88890005u, L"AUDCLNT_E_NOT_STOPPED"},
    {0x88890006u, L"AUDCLNT_E_BUFFER_TOO_LARGE"},
    {0x88890007u, L"AUDCLNT_E_OUT_OF_ORDER"},
    {0x88890008u, L"AUDCLNT_E_UNSUPPORTED_FORMAT"},
    {0x88890009u, L"AUDCLNT_E_INVALID_SIZE"},
    {0x8889000Au, L"AUDCLNT_E_DEVICE_IN_USE"},
    {0x8889000Bu, L"AUDCLNT_E_BUFFER_OPERATION_PENDING"},
    {0x8889000Cu, L"AUDCLNT_E_THREAD_NOT_REGISTERED"},
    {0x8889000Eu, L"AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED"},
    {0x8889000Fu, L"AUDCLNT_E_ENDPOINT_CREATE_FAILED"},
    {0x88890010u, L"AUDCLNT_E_SERVICE_NOT_RUNNING"},
    {0x88890011u, L"AUDCLNT_E_EVENTHANDLE_NOT_EXPECTED"},
    {0x88890012u, L"AUDCLNT_E_EXCLUSIVE_MODE_ONLY"},
    {0x88890013u, L"AUDCLNT_E_BUFDURATION_PERIOD_NOT_EQUAL"},
    {0x88890014u, L"AUDCLNT_E_EVENTHANDLE_NOT_SET"},
    {0x88890015u, L"AUDCLNT_E_INCORRECT_BUFFER_SIZE"},
    {0x88890016u, L"AUDCLNT_E_BUFFER_SIZE_ERROR"},
    {0x88890017u, L"AUDCLNT_E_CPUUSAGE_EXCEEDED"},
    {0x88890018u, L"AUDCLNT_E_BUFFER_ERROR"},
    {0x88890019u, L"AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED"},
    {0x88890020u, L"AUDCLNT_E_INVALID_DEVICE_PERIOD"},
    {0x88890021u, L"AUDCLNT_E_INVALID_STREAM_FLAG"},
    {0x88890022u, L"AUDCLNT_E_ENDPOINT_OFFLOAD_NOT_CAPABLE"},
    {0x88890023u, L"AUDCLNT_E_OUT_OF_OFFLOAD_RESOURCES"},
    {0x88890024u, L"AUDCLNT_E_OFFLOAD_MODE_ONLY"},
    {0x88890025u, L"AUDCLNT_E_NONOFFLOAD_MODE_ONLY"},
    {0x88890026u, L"AUDCLNT_E_RESOURCES_INVALIDATED"},
    {0x88890027u, L"AUDCLNT_E_RAW_MODE_UNSUPPORTED"},
    {0x88890028u, L"AUDCLNT_E_ENGINE_PERIODICITY_LOCKED"},
    {0x88890029u, L"AUDCLNT_E_ENGINE_FORMAT_LOCKED"},
    {0x88890030u, L"AUDCLNT_E_HEADTRACKING_ENABLED"},
    {0x88890040u, L"AUDCLNT_E_HEADTRACKING_UNSUPPORTED"},
    {0x80004001u, L"E_NOTIMPL"},
    {0x80004002u, L"E_NOINTERFACE"},
    {0x80004003u, L"E_POINTER"},
    {0x80004004u, L"E_ABORT"},
    {0x80004005u, L"E_FAIL"},
    {0x8000FFFFu, L"E_UNEXPECTED"},
    {0x80070005u, L"E_ACCESSDENIED"},
    {0x80070006u, L"E_HANDLE"},
    {0x8007000Eu, L"E_OUTOFMEMORY"},
    {0x80070057u, L"E_INVALIDARG"},
    {0x80070490u, L"E_NOTFOUND"},
    {0x800401F0u, L"CO_E_NOTINITIALIZED"},
    {0x80010106u, L"RPC_E_CHANGED_MODE"},
    {0x80040154u, L"REGDB_E_CLASSNOTREG"},
};

}  // namespace

void logOpen(const std::wstring& path) {
    ExclusiveLock lock(&g_lock);
    closeLocked();
    pathStorage() = path;
    openLocked();
}

void logClose() {
    ExclusiveLock lock(&g_lock);
    closeLocked();
}

void logLine(const wchar_t* fmt, ...) {
    if (fmt == nullptr) return;

    // 본문 만들기는 잠금 밖에서 한다
    va_list args;
    va_start(args, fmt);
    const std::wstring body = formatBody(fmt, args);
    va_end(args);

    ExclusiveLock lock(&g_lock);
    if (g_file == nullptr) return;  // 열기 실패 또는 닫힘: 무시

    // 시각은 잠금 안에서 찍어 줄 순서와 시각 순서가 같게 한다
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t stamp[48];
    std::swprintf(stamp, std::size(stamp), L"[%04u-%02u-%02u %02u:%02u:%02u.%03u] ", static_cast<unsigned>(st.wYear),
                  static_cast<unsigned>(st.wMonth), static_cast<unsigned>(st.wDay), static_cast<unsigned>(st.wHour),
                  static_cast<unsigned>(st.wMinute), static_cast<unsigned>(st.wSecond),
                  static_cast<unsigned>(st.wMilliseconds));

    std::wstring line = stamp;
    line += body;
    line += L"\r\n";
    const std::string utf8 = toUtf8(line);

    // WriteFile은 버퍼 없이 바로 OS로 넘어가므로 따로 flush할 필요가 없다
    if (!writeAll(g_file, utf8.data(), utf8.size())) return;
    g_size += static_cast<long long>(utf8.size());

    if (g_size > kMaxLogBytes) {
        // 회전: 닫고 .old로 바꾼 뒤 새 파일을 연다
        closeLocked();
        openLocked();
    }
}

const std::wstring& logFilePath() {
    // logOpen은 프로그램 시작 때 한 번 부른다고 보고 잠금 없이 참조를 돌려준다
    return pathStorage();
}

std::wstring hrText(HRESULT hr) {
    const uint32_t code = static_cast<uint32_t>(hr);
    wchar_t head[16];
    std::swprintf(head, std::size(head), L"0x%08X", static_cast<unsigned>(code));
    std::wstring text = head;

    for (const HrName& entry : kHrNames) {
        if (entry.code == code) {
            text += L' ';
            text += entry.name;
            return text;
        }
    }

    // 모르는 코드는 시스템 설명(윈도우 언어)으로
    wchar_t message[1024];
    DWORD len = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                               static_cast<DWORD>(code), 0, message, static_cast<DWORD>(std::size(message)), nullptr);
    if (len >= std::size(message)) len = 0;
    // 끝의 줄바꿈·공백을 지운다
    while (len > 0 && (message[len - 1] == L'\r' || message[len - 1] == L'\n' || message[len - 1] == L' ' ||
                       message[len - 1] == L'\t')) {
        --len;
    }
    if (len > 0) {
        text += L' ';
        text.append(message, len);
    }
    return text;
}

}  // namespace sm
