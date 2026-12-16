#pragma once
// 저장된 장치를 이름으로 다시 찾기 (플랫폼 독립, 테스트 가능하게 분리)
//
// 같은 장치를 다른 USB 포트나 그래픽카드의 다른 HDMI 출력에 꽂으면 엔드포인트 ID가 바뀐다. 저장된 ID가 활성 목록에
// 없을 때 이름이 같은 장치로 다시 연결하려면, 그 장치가 '옮겨 꽂은 그 장치'인지 '이름만 같은 다른 장치'(같은 모델
// USB 동글 둘, 같은 모델 모니터 둘의 HDMI 오디오, 캡쳐보드 EDID 패스스루 등)인지 구별해야 한다.
// peers = 저장된 장치와 동시에 활성이었던 적이 있는 장치 ID들 (오래된 것부터). 저장된 장치와 함께 연결돼 있었으니
// 옮겨 꽂은 그 장치일 수 없다. 원본과 대상이 따로 가진다.
// ID 비교는 모두 ASCII 대소문자 무시 (equalsIgnoreCase).
#include <cstddef>
#include <string>
#include <vector>

namespace sm {

struct NamedDevice {
    std::wstring id;
    std::wstring name;
};

// 장치 이름에서 윈도우가 같은 종류의 장치를 구별하려고 붙이는 번호를 뗀다.
// 같은 장치를 다른 USB 포트나 그래픽카드의 다른 HDMI 출력에 꽂으면 엔드포인트 ID가 바뀌고 이 번호도
// 생기거나 바뀔 수 있어서, 저장된 장치를 이름으로 다시 찾을 때 쓴다. 비교는 대소문자 무시(ASCII)로 한다.
// '(' 바로 뒤의 "숫자- "(숫자 1개 이상, '-', 공백 1개)만 지운다. '('마다 본다.
//   "스피커(2- USB Audio Device)"     -> "스피커(USB Audio Device)"
//   "Speakers (12- USB Audio Device)" -> "Speakers (USB Audio Device)"  (두 자리 번호)
//   "헤드폰 (3- Realtek(R) Audio)"    -> "헤드폰 (Realtek(R) Audio)"    (안쪽 "(R)"은 번호가 아니다)
//   "스피커(USB Audio Device)"        -> 그대로 (번호 없음)
//   "스피커(2-USB Audio Device)"      -> 그대로 ('-' 뒤에 공백이 없으면 장치 이름의 일부로 본다)
//   "스피커(- USB)", "스피커(2 USB)"   -> 그대로 (숫자나 '-'가 없다)
//   "2- 스피커", "스피커 2- USB"      -> 그대로 ('(' 바로 뒤가 아니다)
//   "스피커(2- "                       -> "스피커("  (끝에서 잘린 이름)
//   ""                                 -> ""
std::wstring normalizeDeviceName(const std::wstring& name);

// 장치마다 기억하는 peers의 최대 개수. 넘으면 오래된 앞쪽부터 버린다.
constexpr std::size_t kMaxDevicePeers = 32;

// 장치 목록을 새로 읽을 때 부른다. savedId가 active에 있으면 나머지 활성 ID 가운데 peers에 없는 것을
// active 순서대로 peers 뒤에 더한다. 이미 있는 ID의 자리는 그대로 둔다. kMaxDevicePeers를 넘으면 앞쪽부터 버린다.
// savedId가 비었거나 active에 없으면 아무것도 하지 않는다 (함께 있었다고 할 수 없다). 바뀌었으면 true.
bool notePeers(std::vector<std::wstring>* peers, const std::vector<NamedDevice>& active, const std::wstring& savedId);

// 사용자가 장치를 직접 고를 때의 새 peers: 빈 목록에 notePeers를 한 것과 같다
// (active에서 savedId를 뺀 ID들. savedId가 비었거나 active에 없으면 빈 목록).
std::vector<std::wstring> peersFromActive(const std::vector<NamedDevice>& active, const std::wstring& savedId);

// 저장된 장치(savedId)를 옮겨 꽂아 ID가 바뀐 장치를 active에서 찾는다. 찾으면 그 인덱스, 못 찾으면 -1.
// -1: savedId나 savedName이 비었다, savedId가 active에 있다, peers가 비었다 (저장된 장치를 함께 본 기록이 없어
//     이름만 같은 다른 장치와 구별할 수 없다).
// 후보: ID와 이름이 비지 않았고 정규화한 이름이 savedName과 같으며(대소문자 무시) peers에 없는 활성 장치.
// 후보가 정확히 하나이고 그 장치가 otherId(다른 칸의 장치. 비었으면 비교하지 않는다)가 아니면 그 인덱스.
// 후보가 없거나 둘 이상이면 어느 것인지 모르므로 -1이다.
int findMovedDevice(const std::vector<NamedDevice>& active, const std::wstring& savedId, const std::wstring& savedName,
                    const std::wstring& otherId, const std::vector<std::wstring>& peers);

// 상태 줄 안내용: 저장된 장치(savedId)가 active에 없는데, 옮겨 꽂은 그 장치일 수 있는 같은 이름의 장치가 있는지.
// savedId나 savedName이 비었거나 savedId가 active에 있으면 false. findMovedDevice의 후보와 같은 장치(정규화한 이름이
// 같고 peers에 없는 활성 장치) 가운데 excludeId(다른 칸에 직접 고른 장치. 비었으면 빼지 않는다)가 아닌 것이 있으면 true.
// peers가 비면 excludeId 말고는 같은 이름 장치를 모두 센다 (쌍둥이인지 알 수 없으니 사용자가 다시 고르게 한다).
bool sameNameDeviceElsewhere(const std::vector<NamedDevice>& active, const std::wstring& savedId,
                             const std::wstring& savedName, const std::wstring& excludeId,
                             const std::vector<std::wstring>& peers);

// 설정 파일 저장용. 장치 ID를 '|'로 잇는다 (엔드포인트 ID에는 '|'가 없다). 빈 ID는 건너뛴다.
std::wstring joinDeviceIds(const std::vector<std::wstring>& ids);

// joinDeviceIds의 반대. '|'로 나눠 항목마다 앞뒤 공백을 자르고, 빈 항목을 버리고, 대소문자 무시로 중복을 버리고
// (처음 것을 남긴다), kMaxDevicePeers를 넘으면 뒤쪽(최근) kMaxDevicePeers개를 남긴다.
std::vector<std::wstring> splitDeviceIds(const std::wstring& text);

}  // namespace sm
