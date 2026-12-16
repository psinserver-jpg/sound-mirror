// 사용자 설정 <-> SoundMirror.ini ([SoundMirror] 섹션)
#include "win/settings.h"

#include <windows.h>

#include <algorithm>
#include <string>
#include <utility>

#include "core/device_match.h"
#include "core/ini_file.h"
#include "core/text_util.h"
#include "win/log.h"

namespace sm {
namespace {

const char kSection[] = "SoundMirror";
constexpr char kUtf8Bom[] = "\xEF\xBB\xBF";
constexpr LONGLONG kMaxIniBytes = 1024 * 1024;  // 이보다 큰 설정 파일은 깨진 것으로 보고 읽지 않는다

constexpr int kMinLatency = static_cast<int>(LatencyMode::Low);
constexpr int kMaxLatency = static_cast<int>(LatencyMode::Stable);

constexpr int kReadRetries = 3;      // 읽기에 실패하면 이만큼 더 읽어 본다 (백신·동기화 프로그램이 잠깐 잡고 있는 경우)
constexpr DWORD kReadRetryMs = 200;  // 다시 읽기 간격

// 파일 전체를 읽는다. 실패하면 false이고 *error에 원인을 넣는다: CreateFileW·GetFileSizeEx·ReadFile의
// GetLastError 값(없으면 ERROR_FILE_NOT_FOUND, 폴더가 없으면 ERROR_PATH_NOT_FOUND), 너무 크면 ERROR_FILE_TOO_LARGE.
bool readWholeFile(const std::wstring& path, std::string* out, DWORD* error) {
    *error = ERROR_SUCCESS;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        *error = GetLastError();
        return false;
    }

    bool ok = false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size)) {
        *error = GetLastError();
    } else if (size.QuadPart < 0 || size.QuadPart > kMaxIniBytes) {
        *error = ERROR_FILE_TOO_LARGE;
    } else {
        std::string data(static_cast<size_t>(size.QuadPart), '\0');
        size_t total = 0;
        ok = true;
        while (total < data.size()) {
            DWORD got = 0;
            if (!ReadFile(file, &data[total], static_cast<DWORD>(data.size() - total), &got, nullptr)) {
                *error = GetLastError();  // CloseHandle 전에 받아 둔다
                ok = false;
                break;
            }
            if (got == 0) break;  // 그사이 파일이 줄었다
            total += got;
        }
        if (ok) {
            data.resize(total);
            *out = std::move(data);
        }
    }
    CloseHandle(file);
    return ok;
}

// 메모장에서 '유니코드'(UTF-16 LE, BOM FF FE)로 저장한 파일도 읽을 수 있게 UTF-8로 바꾼다
std::string toUtf8Text(const std::string& bytes) {
    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF &&
        static_cast<unsigned char>(bytes[1]) == 0xFE) {
        std::wstring wide;
        wide.reserve((bytes.size() - 2) / 2);
        for (size_t i = 2; i + 1 < bytes.size(); i += 2) {
            const unsigned low = static_cast<unsigned char>(bytes[i]);
            const unsigned high = static_cast<unsigned char>(bytes[i + 1]);
            wide.push_back(static_cast<wchar_t>(low | (high << 8)));
        }
        return toUtf8(wide);
    }
    return bytes;
}

bool writeAll(HANDLE file, const std::string& text) {
    const char* data = text.data();
    size_t left = text.size();
    while (left > 0) {
        const DWORD chunk = left > 0x10000000u ? 0x10000000u : static_cast<DWORD>(left);
        DWORD written = 0;
        if (!WriteFile(file, data, chunk, &written, nullptr) || written == 0) return false;
        data += written;
        left -= written;
    }
    return true;
}

}  // namespace

AppSettings loadSettings(const std::wstring& iniPath, bool* readFailed) {
    if (readFailed) *readFailed = false;
    AppSettings s;  // 기본값
    if (iniPath.empty()) return s;

    // 없는 파일만 처음 실행으로 본다. 그 밖의 실패를 '없음'과 똑같이 다루면 기본값으로 시작했다가
    // 다음 저장 때 실제 설정을 덮어쓴다.
    std::string bytes;
    for (int attempt = 0;; ++attempt) {
        DWORD error = ERROR_SUCCESS;
        if (readWholeFile(iniPath, &bytes, &error)) break;
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return s;
        logLine(L"설정 파일을 읽지 못함 (%d/%d번째, 오류 %lu): %ls", attempt + 1, kReadRetries + 1, error,
                iniPath.c_str());
        if (attempt >= kReadRetries) {
            logLine(L"설정 파일을 끝내 읽지 못해 기본값으로 시작함 (덮어쓰기 전에 원본을 보관한다)");
            if (readFailed) *readFailed = true;
            return s;
        }
        Sleep(kReadRetryMs);
    }

    IniFile ini;
    ini.parse(toUtf8Text(bytes));

    // 없는 키나 이상한 값은 getBool/getInt의 fallback(=기본값)이 된다
    s.followDefaultSource = ini.getBool(kSection, "FollowDefaultSource", s.followDefaultSource);
    s.sourceId = fromUtf8(ini.get(kSection, "SourceId", ""));
    s.sourceName = fromUtf8(ini.get(kSection, "SourceName", ""));
    s.sourcePeers = splitDeviceIds(fromUtf8(ini.get(kSection, "SourcePeers", "")));
    s.targetId = fromUtf8(ini.get(kSection, "TargetId", ""));
    s.targetName = fromUtf8(ini.get(kSection, "TargetName", ""));
    s.targetPeers = splitDeviceIds(fromUtf8(ini.get(kSection, "TargetPeers", "")));
    s.volumePercent = std::clamp(ini.getInt(kSection, "Volume", s.volumePercent), 0, 100);
    s.latency = static_cast<LatencyMode>(
        std::clamp(ini.getInt(kSection, "Latency", static_cast<int>(s.latency)), kMinLatency, kMaxLatency));
    s.startOnLaunch = ini.getBool(kSection, "StartOnLaunch", s.startOnLaunch);
    s.trayHintShown = ini.getBool(kSection, "TrayHintShown", s.trayHintShown);

    // 고정 원본인데 ID가 비어 있으면 쓸 수 없는 설정이므로 기본 장치 따라가기로 되돌린다
    if (!s.followDefaultSource && s.sourceId.empty()) s.followDefaultSource = true;
    return s;
}

bool saveSettings(const std::wstring& iniPath, const AppSettings& s) {
    if (iniPath.empty()) return false;

    IniFile ini;
    ini.setBool(kSection, "FollowDefaultSource", s.followDefaultSource);
    ini.set(kSection, "SourceId", toUtf8(s.sourceId));
    ini.set(kSection, "SourceName", toUtf8(s.sourceName));
    ini.set(kSection, "SourcePeers", toUtf8(joinDeviceIds(s.sourcePeers)));
    ini.set(kSection, "TargetId", toUtf8(s.targetId));
    ini.set(kSection, "TargetName", toUtf8(s.targetName));
    ini.set(kSection, "TargetPeers", toUtf8(joinDeviceIds(s.targetPeers)));
    ini.setInt(kSection, "Volume", std::clamp(s.volumePercent, 0, 100));
    ini.setInt(kSection, "Latency", std::clamp(static_cast<int>(s.latency), kMinLatency, kMaxLatency));
    ini.setBool(kSection, "StartOnLaunch", s.startOnLaunch);
    ini.setBool(kSection, "TrayHintShown", s.trayHintShown);

    // BOM을 붙여 오래된 메모장에서도 한국어 장치 이름이 깨지지 않게 한다 (parse는 BOM을 허용한다)
    const std::string text = std::string(kUtf8Bom) + ini.serialize();

    // 임시 파일에 다 쓰고 디스크에 내린 뒤 한 번에 바꿔치기한다 (도중에 꺼져도 원래 파일이 남는다)
    const std::wstring tempPath = iniPath + L".tmp";
    HANDLE file = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        logLine(L"설정 저장 실패: 임시 파일을 만들 수 없음 %ls (오류 %lu)", tempPath.c_str(), error);
        return false;
    }

    bool ok = writeAll(file, text) && FlushFileBuffers(file) != FALSE;
    DWORD error = 0;
    if (!ok) error = GetLastError();
    if (!CloseHandle(file) && ok) {
        ok = false;
        error = GetLastError();
    }
    if (ok && !MoveFileExW(tempPath.c_str(), iniPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ok = false;
        error = GetLastError();
    }
    if (!ok) {
        DeleteFileW(tempPath.c_str());
        logLine(L"설정 저장 실패: %ls (오류 %lu)", iniPath.c_str(), error);
    }
    return ok;
}

}  // namespace sm
