// 저장된 장치를 이름으로 다시 찾기 (플랫폼 독립)
#include "core/device_match.h"

#include <cstddef>
#include <unordered_set>
#include <utility>

#include "core/text_util.h"

namespace sm {

namespace {

constexpr wchar_t kIdSeparator = L'|';  // 설정 파일에서 ID를 잇는 글자 (엔드포인트 ID에는 없다)

// ID가 목록에 있는지 (ASCII 대소문자 무시)
bool containsId(const std::vector<std::wstring>& ids, const std::wstring& id) {
    for (const std::wstring& candidate : ids) {
        if (equalsIgnoreCase(candidate, id)) return true;
    }
    return false;
}

// 장치가 활성 목록에 있는지 (ASCII 대소문자 무시). 빈 ID는 없는 것으로 본다.
bool isActive(const std::vector<NamedDevice>& active, const std::wstring& id) {
    if (id.empty()) return false;
    for (const NamedDevice& d : active) {
        if (equalsIgnoreCase(d.id, id)) return true;
    }
    return false;
}

// 옮겨 꽂은 저장 장치일 수 있는 이름인지: ID와 이름이 있고, 정규화한 이름이 wanted(정규화한 저장 이름)와 같다
bool hasWantedName(const NamedDevice& d, const std::wstring& wanted) {
    return !d.id.empty() && !d.name.empty() && equalsIgnoreCase(normalizeDeviceName(d.name), wanted);
}

// kMaxDevicePeers를 넘으면 앞쪽(오래된 것)부터 버린다. 버렸으면 true.
bool keepRecent(std::vector<std::wstring>* ids) {
    if (ids->size() <= kMaxDevicePeers) return false;
    const std::size_t drop = ids->size() - kMaxDevicePeers;
    ids->erase(ids->begin(), ids->begin() + static_cast<std::ptrdiff_t>(drop));
    return true;
}

bool isBlank(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'\v' || c == L'\f'; }

std::wstring trimBlank(const std::wstring& s) {
    std::size_t begin = 0;
    std::size_t end = s.size();
    while (begin < end && isBlank(s[begin])) ++begin;
    while (end > begin && isBlank(s[end - 1])) --end;
    return s.substr(begin, end - begin);
}

// 대소문자 무시 중복 확인용 키: ASCII 대문자만 소문자로 (equalsIgnoreCase와 같은 기준)
std::wstring caseKey(const std::wstring& s) {
    std::wstring key = s;
    for (wchar_t& c : key) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return key;
}

}  // namespace

std::wstring normalizeDeviceName(const std::wstring& name) {
    std::wstring out;
    out.reserve(name.size());
    std::size_t i = 0;
    while (i < name.size()) {
        const wchar_t c = name[i];
        out.push_back(c);
        ++i;
        if (c != L'(') continue;
        std::size_t digitsEnd = i;
        while (digitsEnd < name.size() && name[digitsEnd] >= L'0' && name[digitsEnd] <= L'9') ++digitsEnd;
        if (digitsEnd > i && digitsEnd + 1 < name.size() && name[digitsEnd] == L'-' && name[digitsEnd + 1] == L' ') {
            i = digitsEnd + 2;  // "숫자- "를 건너뛴다
        }
    }
    return out;
}

bool notePeers(std::vector<std::wstring>* peers, const std::vector<NamedDevice>& active, const std::wstring& savedId) {
    if (peers == nullptr || !isActive(active, savedId)) return false;
    bool changed = false;
    for (const NamedDevice& d : active) {
        if (d.id.empty() || equalsIgnoreCase(d.id, savedId) || containsId(*peers, d.id)) continue;
        peers->push_back(d.id);
        changed = true;
    }
    if (keepRecent(peers)) changed = true;
    return changed;
}

std::vector<std::wstring> peersFromActive(const std::vector<NamedDevice>& active, const std::wstring& savedId) {
    std::vector<std::wstring> peers;
    notePeers(&peers, active, savedId);
    return peers;
}

int findMovedDevice(const std::vector<NamedDevice>& active, const std::wstring& savedId, const std::wstring& savedName,
                    const std::wstring& otherId, const std::vector<std::wstring>& peers) {
    // 함께 본 기록이 없으면 이름이 같은 장치가 옮겨 꽂은 그 장치인지 쌍둥이인지 구별할 수 없다
    if (savedId.empty() || savedName.empty() || peers.empty() || isActive(active, savedId)) return -1;
    const std::wstring wanted = normalizeDeviceName(savedName);
    int found = -1;
    for (std::size_t i = 0; i < active.size(); ++i) {
        if (!hasWantedName(active[i], wanted) || containsId(peers, active[i].id)) continue;
        if (found >= 0) return -1;  // 둘 이상이면 어느 것인지 모르므로 바꾸지 않는다
        found = static_cast<int>(i);
    }
    if (found < 0) return -1;
    // 다른 칸의 장치면 원본 = 대상이 된다. savedId는 목록에 없으므로 찾은 장치는 저절로 savedId와도 다르다.
    if (!otherId.empty() && equalsIgnoreCase(active[static_cast<std::size_t>(found)].id, otherId)) return -1;
    return found;
}

bool sameNameDeviceElsewhere(const std::vector<NamedDevice>& active, const std::wstring& savedId,
                             const std::wstring& savedName, const std::wstring& excludeId,
                             const std::vector<std::wstring>& peers) {
    if (savedId.empty() || savedName.empty() || isActive(active, savedId)) return false;
    const std::wstring wanted = normalizeDeviceName(savedName);
    for (const NamedDevice& d : active) {
        if (!hasWantedName(d, wanted) || containsId(peers, d.id)) continue;
        if (!excludeId.empty() && equalsIgnoreCase(d.id, excludeId)) continue;
        return true;
    }
    return false;
}

std::wstring joinDeviceIds(const std::vector<std::wstring>& ids) {
    std::wstring out;
    for (const std::wstring& id : ids) {
        if (id.empty()) continue;
        if (!out.empty()) out.push_back(kIdSeparator);
        out += id;
    }
    return out;
}

std::vector<std::wstring> splitDeviceIds(const std::wstring& text) {
    std::vector<std::wstring> ids;
    // 대소문자 무시로 이미 본 ID. 손으로 고친 큰 파일이어도 한 번만 훑도록 집합으로 확인한다.
    std::unordered_set<std::wstring> seen;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find(kIdSeparator, start);
        if (end == std::wstring::npos) end = text.size();
        std::wstring id = trimBlank(text.substr(start, end - start));
        if (!id.empty() && seen.insert(caseKey(id)).second) ids.push_back(std::move(id));  // 처음 것만 남긴다
        start = end + 1;
    }
    keepRecent(&ids);
    return ids;
}

}  // namespace sm
