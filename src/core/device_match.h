#pragma once
// 저장된 장치를 이름으로 다시 찾기 (플랫폼 독립, 테스트 가능하게 분리)
//
// 같은 장치를 다른 USB 포트나 그래픽카드의 다른 HDMI 출력에 꽂으면 엔드포인트 ID가 바뀐다. 저장된 ID가 활성 목록에
// 없을 때 이름이 같은 장치로 다시 연결하려면, 그 장치가 '옮겨 꽂은 그 장치'인지 '이름만 같은 다른 장치'(같은 모델
// USB 동글 둘, 같은 모델 모니터 둘의 HDMI 오디오, 캡쳐보드 EDID 패스스루 등)인지 구별해야 한다.
// peers = 저장된 장치 자신의 ID(연결된 채로 본 적 있음 표시) + 저장된 장치와 동시에 활성이었고 그때 정규화한 이름이
// 저장된 장치와 같았던 장치 ID(쌍둥이)들. 오래된 것부터 둔다. 쌍둥이는 저장된 장치와 함께 연결돼 있었으니 옮겨 꽂은
// 그 장치일 수 없다. 이름이 다른 장치는 넣지 않는다: 옮겨 꽂은 장치의 후보는 이름이 같은 장치뿐이고, 그래픽카드
// HDMI 출력처럼 엔드포인트 ID는 그대로인데 이름이 연결된 디스플레이를 따라 바뀌는 장치는 나중에 옮겨 꽂은 그 장치가
// 될 수 있다. 원본과 대상이 따로 가진다.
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

// 장치마다 기억하는 peers의 최대 개수. 넘으면 notePeers는 저장된 장치 자신과 지금 활성인 장치를 남기고 오래된
// 앞쪽부터 버린다 (splitDeviceIds는 뒤쪽 것을 남긴다).
constexpr std::size_t kMaxDevicePeers = 32;

// 장치 목록을 새로 읽을 때 부른다. 바뀌었으면 true. peers가 nullptr이거나 savedId가 비면 아무것도 하지 않는다.
// 기준 이름 = savedId가 active에 있으면 그 장치의 지금 이름, 없으면 savedName (정규화해서 대소문자 무시로 비교한다).
// 1. 정리: savedId가 아닌 peers 가운데 active에 있고, 이름이 비지 않았고, 그 이름이 기준 이름과 다른 것을 뺀다.
//    그 엔드포인트에 지금 다른 장치가 연결돼 있다는 뜻이다 (HDMI 출력에 다른 모니터 등). savedId가 active에 없어도
//    하고, 기준 이름이 비면 하지 않는다.
// 2. savedId가 active에 없으면 여기서 끝낸다 (함께 있었다고 할 수 없다).
// 3. savedId가 peers에 없으면 뒤에 더한다 (본 적 있음).
// 4. active 순서대로, ID와 이름이 비지 않았고 savedId가 아니며 peers에 없고 이름이 기준 이름과 같은 장치(쌍둥이)를
//    뒤에 더한다. 이미 있는 ID의 자리는 그대로 둔다.
// 5. kMaxDevicePeers를 넘으면 savedId도 아니고 active에도 없는 것을 앞(오래된 것)부터 버리고, 그래도 넘으면
//    savedId가 아닌 것을 앞부터 버린다.
bool notePeers(std::vector<std::wstring>* peers, const std::vector<NamedDevice>& active, const std::wstring& savedId,
               const std::wstring& savedName);

// 사용자가 장치를 직접 고를 때의 새 peers: 빈 목록에 notePeers(savedName은 빈 문자열)를 한 것과 같다.
// savedId가 active에 있으면 [savedId, 함께 연결된 같은 이름 장치들(active 순서)], 없거나 비었으면 빈 목록(본 적 없음).
std::vector<std::wstring> peersFromActive(const std::vector<NamedDevice>& active, const std::wstring& savedId);

// 저장된 장치를 옮겨 꽂은 장치(newId. findMovedDevice가 찾은 것)로 바꾼 뒤 부른다. peers에서 oldId를 빼고(대소문자
// 무시) notePeers(peers, active, newId, active에 있는 newId의 이름)를 한다. 쌍둥이 기록은 그대로 둔다.
// oldId는 옮겨 꽂기 전의 같은 장치라 쌍둥이가 아니다: 장치를 원래 포트로 되돌리면 그 ID로 다시 찾아야 한다.
// peers가 nullptr이면 아무것도 하지 않는다.
void notePeersAfterMove(std::vector<std::wstring>* peers, const std::vector<NamedDevice>& active,
                        const std::wstring& oldId, const std::wstring& newId);

// 저장된 장치(savedId)를 옮겨 꽂아 ID가 바뀐 장치를 active에서 찾는다. 찾으면 그 인덱스, 못 찾으면 -1.
// -1: savedId나 savedName이 비었다, savedId가 active에 있다, savedId가 peers에 없다 (저장된 장치를 연결된 채로 본
//     적이 없어 쌍둥이 기록을 믿을 수 없고, 이름만 같은 다른 장치와 구별할 수 없다).
// 후보: ID와 이름이 비지 않았고 정규화한 이름이 savedName과 같으며(대소문자 무시) peers에 없는(쌍둥이가 아닌) 활성 장치.
// 후보가 정확히 하나이고 그 장치가 otherId(다른 칸의 장치. 비었으면 비교하지 않는다)가 아니면 그 인덱스.
// 후보가 없거나 둘 이상이면 어느 것인지 모르므로 -1이다.
int findMovedDevice(const std::vector<NamedDevice>& active, const std::wstring& savedId, const std::wstring& savedName,
                    const std::wstring& otherId, const std::vector<std::wstring>& peers);

// 상태 줄 안내용: 저장된 장치(savedId)가 active에 없는데, 옮겨 꽂은 그 장치일 수 있는 같은 이름의 장치가 있는지.
// savedId나 savedName이 비었거나 savedId가 active에 있으면 false.
// savedId가 peers에 있으면(본 적 있음) findMovedDevice의 후보와 같은 장치(정규화한 이름이 같고 peers에 없는 활성 장치)
// 가운데 excludeId(다른 칸에 직접 고른 장치. 비었으면 빼지 않는다)가 아닌 것이 있으면 true.
// 본 적 없으면 peers를 보지 않고 excludeId 말고는 같은 이름 장치를 모두 센다 (쌍둥이인지 알 수 없으니 사용자가 다시
// 고르게 한다).
bool sameNameDeviceElsewhere(const std::vector<NamedDevice>& active, const std::wstring& savedId,
                             const std::wstring& savedName, const std::wstring& excludeId,
                             const std::vector<std::wstring>& peers);

// 설정 파일 저장용. 장치 ID를 '|'로 잇는다 (엔드포인트 ID에는 '|'가 없다). 빈 ID는 건너뛴다.
std::wstring joinDeviceIds(const std::vector<std::wstring>& ids);

// joinDeviceIds의 반대. '|'로 나눠 항목마다 앞뒤 공백을 자르고, 빈 항목을 버리고, 대소문자 무시로 중복을 버리고
// (처음 것을 남긴다), kMaxDevicePeers를 넘으면 뒤쪽(최근) kMaxDevicePeers개를 남긴다 (활성 목록을 모르므로
// notePeers처럼 저장된 장치를 가려 남기지 않는다. notePeers가 만든 목록은 한도를 넘지 않는다).
std::vector<std::wstring> splitDeviceIds(const std::wstring& text);

}  // namespace sm
