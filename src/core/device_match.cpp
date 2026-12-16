// 저장된 장치를 이름으로 다시 찾기 (플랫폼 독립)
#include "core/device_match.h"

#include <algorithm>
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

// 활성 목록에서 ID가 같은 첫 장치 (ASCII 대소문자 무시). 없거나 빈 ID면 nullptr.
const NamedDevice* findActive(const std::vector<NamedDevice>& active, const std::wstring& id) {
    if (id.empty()) return nullptr;
    for (const NamedDevice& d : active) {
        if (equalsIgnoreCase(d.id, id)) return &d;
    }
    return nullptr;
}

// 장치가 활성 목록에 있는지 (ASCII 대소문자 무시). 빈 ID는 없는 것으로 본다.
bool isActive(const std::vector<NamedDevice>& active, const std::wstring& id) {
    return findActive(active, id) != nullptr;
}

// 저장된 장치와 이름이 같은지(옮겨 꽂은 그 장치나 쌍둥이일 수 있는지): ID와 이름이 있고, 정규화한 이름이
// wanted(정규화한 기준 이름)와 같다
bool hasWantedName(const NamedDevice& d, const std::wstring& wanted) {
    return !d.id.empty() && !d.name.empty() && equalsIgnoreCase(normalizeDeviceName(d.name), wanted);
}

// kMaxDevicePeers를 넘으면 앞쪽(오래된 것)부터 버린다 (splitDeviceIds용: 파일에서 읽을 때는 활성 목록이 없다)
void keepRecent(std::vector<std::wstring>* ids) {
    if (ids->size() <= kMaxDevicePeers) return;
    const std::size_t drop = ids->size() - kMaxDevicePeers;
    ids->erase(ids->begin(), ids->begin() + static_cast<std::ptrdiff_t>(drop));
}

// peers를 앞쪽(오래된 것)부터 *excess개가 될 때까지 버린다. savedId는 버리지 않고, keepActive면 지금 활성인 ID도
// 버리지 않는다. 버린 만큼 *excess를 줄인다.
void dropOldestPeers(std::vector<std::wstring>* peers, std::size_t* excess, const std::vector<NamedDevice>& active,
                     const std::wstring& savedId, bool keepActive) {
    auto it = peers->begin();
    while (*excess > 0 && it != peers->end()) {
        if (equalsIgnoreCase(*it, savedId) || (keepActive && isActive(active, *it))) {
            ++it;
        } else {
            it = peers->erase(it);
            --*excess;
        }
    }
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

bool notePeers(std::vector<std::wstring>* peers, const std::vector<NamedDevice>& active, const std::wstring& savedId,
               const std::wstring& savedName) {
    if (peers == nullptr || savedId.empty()) return false;
    const NamedDevice* saved = findActive(active, savedId);
    // 기준 이름: 저장된 장치가 연결돼 있으면 지금 이름, 아니면 저장된 이름
    const std::wstring wanted = normalizeDeviceName(saved != nullptr ? saved->name : savedName);
    bool changed = false;
    // 정리: 쌍둥이로 기록된 장치가 지금 다른 이름으로 연결돼 있으면 뺀다. 그 엔드포인트에 지금 다른 장치가 연결돼
    // 있다는 뜻이다 (HDMI 출력에 다른 모니터 등). 저장된 장치가 빠져 있어도 한다. 이름을 읽지 못한 장치(빈 이름)는
    // 그대로 두고, 기준 이름을 모르면 하지 않는다.
    if (!wanted.empty()) {
        const auto renamed = [&active, &savedId, &wanted](const std::wstring& id) {
            if (equalsIgnoreCase(id, savedId)) return false;
            const NamedDevice* d = findActive(active, id);
            return d != nullptr && !d->name.empty() && !equalsIgnoreCase(normalizeDeviceName(d->name), wanted);
        };
        const auto kept = std::remove_if(peers->begin(), peers->end(), renamed);
        if (kept != peers->end()) {
            peers->erase(kept, peers->end());
            changed = true;
        }
    }
    if (saved == nullptr) return changed;  // 저장된 장치가 없으면 함께 있었다고 할 수 없다
    if (!containsId(*peers, savedId)) {    // 본 적 있음
        peers->push_back(savedId);
        changed = true;
    }
    for (const NamedDevice& d : active) {  // 함께 연결된 같은 이름 장치 = 쌍둥이
        if (!hasWantedName(d, wanted) || equalsIgnoreCase(d.id, savedId) || containsId(*peers, d.id)) continue;
        peers->push_back(d.id);
        changed = true;
    }
    if (peers->size() > kMaxDevicePeers) {
        std::size_t excess = peers->size() - kMaxDevicePeers;
        dropOldestPeers(peers, &excess, active, savedId, true);   // 저장된 장치도, 지금 연결된 장치도 아닌 것부터
        dropOldestPeers(peers, &excess, active, savedId, false);  // 그래도 넘으면 저장된 장치가 아닌 것을
        changed = true;
    }
    return changed;
}

std::vector<std::wstring> peersFromActive(const std::vector<NamedDevice>& active, const std::wstring& savedId) {
    std::vector<std::wstring> peers;
    notePeers(&peers, active, savedId, std::wstring());
    return peers;
}

void notePeersAfterMove(std::vector<std::wstring>* peers, const std::vector<NamedDevice>& active,
                        const std::wstring& oldId, const std::wstring& newId) {
    if (peers == nullptr) return;
    // 옛 ID는 옮겨 꽂기 전의 같은 장치라 쌍둥이가 아니다. 원래 포트로 되돌리면 그 ID로 다시 찾아야 하므로 뺀다.
    const auto isOld = [&oldId](const std::wstring& id) { return equalsIgnoreCase(id, oldId); };
    peers->erase(std::remove_if(peers->begin(), peers->end(), isOld), peers->end());
    const NamedDevice* moved = findActive(active, newId);
    notePeers(peers, active, newId, moved != nullptr ? moved->name : std::wstring());
}

int findMovedDevice(const std::vector<NamedDevice>& active, const std::wstring& savedId, const std::wstring& savedName,
                    const std::wstring& otherId, const std::vector<std::wstring>& peers) {
    // 저장된 장치를 연결된 채로 본 적이 없으면(peers에 저장된 ID가 없으면) 쌍둥이 기록을 믿을 수 없어, 이름이 같은
    // 장치가 옮겨 꽂은 그 장치인지 쌍둥이인지 구별할 수 없다
    if (savedId.empty() || savedName.empty() || !containsId(peers, savedId) || isActive(active, savedId)) return -1;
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
    // 본 적이 없으면 쌍둥이 기록을 믿을 수 없으므로 peers를 보지 않고 같은 이름 장치를 모두 센다
    const bool seen = containsId(peers, savedId);
    for (const NamedDevice& d : active) {
        if (!hasWantedName(d, wanted) || (seen && containsId(peers, d.id))) continue;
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
