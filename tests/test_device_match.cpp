// 저장된 장치를 이름으로 다시 찾기(device_match) 테스트:
// 이름 정규화, 함께 연결된 장치(peers) 기록, 옮겨 꽂은 장치 찾기, 상태 줄 안내 판단, 설정 파일용 ID 목록
#include <cstddef>
#include <string>
#include <vector>

#include "core/device_match.h"
#include "core/ini_file.h"
#include "core/text_util.h"
#include "test_framework.h"

namespace {

using sm::NamedDevice;
using Ids = std::vector<std::wstring>;
using Devices = std::vector<NamedDevice>;

// 캡쳐보드 A를 다른 포트에 꽂으면 윈도우가 새 장치 A2로 본다. B는 같은 모델의 다른 캡쳐보드(쌍둥이)다.
const wchar_t kCapA[] = L"{0.0.0.00000000}.{cap-a}";
const wchar_t kCapA2[] = L"{0.0.0.00000000}.{cap-a2}";
const wchar_t kCapB[] = L"{0.0.0.00000000}.{cap-b}";
const wchar_t kEar[] = L"{0.0.0.00000000}.{ear}";  // 이어폰
const wchar_t kMon[] = L"{0.0.0.00000000}.{mon}";  // 모니터 스피커

const wchar_t kCapName[] = L"디지털 오디오 인터페이스 (USB Capture)";
const wchar_t kCapName2[] = L"디지털 오디오 인터페이스 (2- USB Capture)";  // 정규화하면 kCapName과 같다
const wchar_t kEarName[] = L"헤드폰 (Realtek(R) Audio)";
const wchar_t kMonName[] = L"DELL U2720Q (NVIDIA High Definition Audio)";

// ASCII 대문자로 (ID 대소문자 무시 확인용)
std::wstring upper(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& c : out) {
        if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - L'a' + L'A');
    }
    return out;
}

// i번째 ID. 범위 밖이면 빈 문자열 (구현이 틀려도 테스트가 죽지 않고 실패로 보이게)
std::wstring at(const Ids& ids, std::size_t i) { return i < ids.size() ? ids[i] : std::wstring(); }
std::wstring last(const Ids& ids) { return ids.empty() ? std::wstring() : ids.back(); }

// 실패했을 때 읽기 쉽게 ID 목록을 한 줄로 (joinDeviceIds를 시험하는 테스트와 섞이지 않게 따로 만든다)
std::wstring list(const Ids& ids) {
    std::wstring out;
    for (const std::wstring& id : ids) {
        if (!out.empty()) out += L", ";
        out += id;
    }
    return out;
}

}  // namespace

// ---- 이름 정규화 ----

SM_TEST(device_normalize_name) {
    // device_match.h 주석의 예
    CHECK_EQ(sm::normalizeDeviceName(L"스피커(2- USB Audio Device)"), std::wstring(L"스피커(USB Audio Device)"));
    CHECK_EQ(sm::normalizeDeviceName(L"Speakers (12- USB Audio Device)"), std::wstring(L"Speakers (USB Audio Device)"));
    CHECK_EQ(sm::normalizeDeviceName(L"헤드폰 (3- Realtek(R) Audio)"), std::wstring(L"헤드폰 (Realtek(R) Audio)"));
    CHECK_EQ(sm::normalizeDeviceName(L"스피커(USB Audio Device)"), std::wstring(L"스피커(USB Audio Device)"));
    CHECK_EQ(sm::normalizeDeviceName(L"스피커(2-USB Audio Device)"), std::wstring(L"스피커(2-USB Audio Device)"));
    CHECK_EQ(sm::normalizeDeviceName(L"스피커(- USB)"), std::wstring(L"스피커(- USB)"));
    CHECK_EQ(sm::normalizeDeviceName(L"스피커(2 USB)"), std::wstring(L"스피커(2 USB)"));
    CHECK_EQ(sm::normalizeDeviceName(L"2- 스피커"), std::wstring(L"2- 스피커"));
    CHECK_EQ(sm::normalizeDeviceName(L"스피커 2- USB"), std::wstring(L"스피커 2- USB"));
    CHECK_EQ(sm::normalizeDeviceName(L"스피커(2- "), std::wstring(L"스피커("));
    CHECK_EQ(sm::normalizeDeviceName(L""), std::wstring());
    // '('마다 본다
    CHECK_EQ(sm::normalizeDeviceName(L"A (1- B) (22- C)"), std::wstring(L"A (B) (C)"));
    CHECK_EQ(sm::normalizeDeviceName(kCapName2), std::wstring(kCapName));
}

// ---- peers 기록 ----

SM_TEST(device_note_peers_basic) {
    const Devices active = {{kEar, kEarName}, {kCapA, kCapName}, {kCapB, kCapName2}};
    Ids peers;
    // 저장된 장치 자신은 빼고 목록 순서대로 뒤에 더한다
    CHECK(sm::notePeers(&peers, active, kCapA));
    CHECK_EQ(list(peers), list({kEar, kCapB}));
    // 이미 있는 장치만 보이면 바뀌지 않는다
    CHECK(!sm::notePeers(&peers, active, kCapA));
    CHECK_EQ(list(peers), list({kEar, kCapB}));
    // 새로 함께 보인 장치만 뒤에 더한다. 지금 빠진 장치(B)도 잊지 않고, 있던 장치의 자리는 그대로다
    const Devices later = {{kMon, kMonName}, {kCapA, kCapName}, {kEar, kEarName}};
    CHECK(sm::notePeers(&peers, later, kCapA));
    CHECK_EQ(list(peers), list({kEar, kCapB, kMon}));
    // 저장된 장치만 연결돼 있으면 더할 것이 없다
    CHECK(!sm::notePeers(&peers, {{kCapA, kCapName}}, kCapA));
    CHECK_EQ(list(peers), list({kEar, kCapB, kMon}));
}

SM_TEST(device_note_peers_ignore_case) {
    // 저장된 ID와 대소문자만 다른 활성 ID는 저장된 장치 자신이다
    Ids peers;
    CHECK(sm::notePeers(&peers, {{upper(kCapA), kCapName}, {kEar, kEarName}}, kCapA));
    CHECK_EQ(list(peers), list({kEar}));
    // peers에 대소문자만 다르게 있는 ID는 더하지 않는다
    peers = {upper(kEar)};
    CHECK(sm::notePeers(&peers, {{kEar, kEarName}, {kCapA, kCapName}, {kCapB, kCapName2}}, kCapA));
    CHECK_EQ(list(peers), list({upper(kEar), kCapB}));
    CHECK(!sm::notePeers(&peers, {{kEar, kEarName}, {upper(kCapB), kCapName2}, {kCapA, kCapName}}, kCapA));
    CHECK_EQ(list(peers), list({upper(kEar), kCapB}));
    // 활성 목록 안에서 대소문자만 다른 ID가 겹쳐도 한 번만 더한다
    peers.clear();
    CHECK(sm::notePeers(&peers, {{kCapA, kCapName}, {kMon, kMonName}, {upper(kMon), kMonName}}, kCapA));
    CHECK_EQ(list(peers), list({kMon}));
}

SM_TEST(device_note_peers_limit) {
    Ids peers;
    for (int i = 0; i < 32; ++i) peers.push_back(L"{old-" + std::to_wstring(i) + L"}");
    CHECK_EQ(peers.size(), sm::kMaxDevicePeers);
    // 한도(32)를 넘으면 오래된 앞쪽부터 버린다
    CHECK(sm::notePeers(&peers, {{kCapA, kCapName}, {kEar, kEarName}, {kCapB, kCapName2}}, kCapA));
    CHECK_EQ(peers.size(), sm::kMaxDevicePeers);
    CHECK_EQ(at(peers, 0), std::wstring(L"{old-2}"));
    CHECK_EQ(at(peers, 30), std::wstring(kEar));
    CHECK_EQ(last(peers), std::wstring(kCapB));
    // 활성 장치가 한도보다 많아도 뒤쪽 32개만 남는다
    Devices many = {{kCapA, kCapName}};
    for (int i = 0; i < 40; ++i) many.push_back({L"{new-" + std::to_wstring(i) + L"}", L"장치"});
    Ids fresh;
    CHECK(sm::notePeers(&fresh, many, kCapA));
    CHECK_EQ(fresh.size(), sm::kMaxDevicePeers);
    CHECK_EQ(at(fresh, 0), std::wstring(L"{new-8}"));
    CHECK_EQ(last(fresh), std::wstring(L"{new-39}"));
}

SM_TEST(device_note_peers_needs_saved_device) {
    Ids peers = {kEar};
    // 저장된 장치가 지금 연결돼 있지 않으면 함께 있었다고 할 수 없다
    CHECK(!sm::notePeers(&peers, {{kEar, kEarName}, {kCapB, kCapName2}}, kCapA));
    CHECK_EQ(list(peers), list({kEar}));
    // 저장된 장치가 없음(빈 ID), 활성 목록이 빔
    CHECK(!sm::notePeers(&peers, {{kEar, kEarName}, {kCapB, kCapName2}}, L""));
    CHECK(!sm::notePeers(&peers, {}, kCapA));
    CHECK_EQ(list(peers), list({kEar}));
}

SM_TEST(device_peers_from_active) {
    const Devices active = {{kEar, kEarName}, {kCapA, kCapName}, {kCapB, kCapName2}};
    // 사용자가 직접 고르면 지금 함께 연결된 장치가 새 peers다
    CHECK_EQ(list(sm::peersFromActive(active, kCapA)), list({kEar, kCapB}));
    CHECK_EQ(list(sm::peersFromActive(active, upper(kCapA))), list({kEar, kCapB}));
    // 고른 장치가 목록에 없거나 비었으면 함께 본 장치가 없다
    CHECK(sm::peersFromActive(active, kMon).empty());
    CHECK(sm::peersFromActive(active, L"").empty());
    CHECK(sm::peersFromActive({{kCapA, kCapName}}, kCapA).empty());
}

// ---- 옮겨 꽂은 장치 찾기 ----

SM_TEST(device_find_moved_port_change) {
    // A를 다른 포트에 꽂아 A2가 됐다. 쌍둥이 B는 A와 함께 연결돼 있던 적이 있어 peers에 있으므로 후보가 아니다.
    const Ids peers = {kEar, kCapB};
    const Devices active = {{kEar, kEarName}, {kCapB, kCapName2}, {kCapA2, kCapName2}};
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, peers), 2);
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, L"", peers), 2);  // 다른 칸이 비어 있어도
    // 이름은 정규화한 뒤 대소문자 무시로 비교한다
    CHECK_EQ(sm::findMovedDevice({{kEar, kEarName}, {kCapA2, L"디지털 오디오 인터페이스 (3- usb capture)"}}, kCapA,
                                 kCapName, kEar, {kEar}),
             1);
    // peers에 대소문자만 다르게 있어도 빠진다
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, {kEar, upper(kCapB)}), 2);
}

SM_TEST(device_find_moved_twin_only) {
    // A가 잠깐 빠졌고 쌍둥이 B만 있다. B는 A와 함께 연결돼 있던 적이 있으니 옮겨 꽂은 A가 아니다.
    const Devices active = {{kEar, kEarName}, {kCapB, kCapName2}};
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, {kEar, kCapB}), -1);
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, {upper(kCapB)}), -1);
}

SM_TEST(device_find_moved_needs_peers) {
    // 저장된 장치를 함께 본 기록이 없으면 옮겨 꽂은 장치인지 쌍둥이인지 모르므로 바꾸지 않는다
    const Devices active = {{kEar, kEarName}, {kCapA2, kCapName2}};
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, {}), -1);
    // 같은 목록이라도 기록이 있으면 찾는다
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, {kEar}), 1);
}

SM_TEST(device_find_moved_two_candidates) {
    // peers에 없는 같은 이름 장치가 둘이면 어느 것인지 모른다
    const Devices active = {{kEar, kEarName}, {kCapA2, kCapName2}, {kCapB, kCapName}};
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, {kEar}), -1);
    // 하나가 peers에 있으면 남은 하나다
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, {kEar, kCapB}), 1);
}

SM_TEST(device_find_moved_other_slot) {
    // 하나뿐인 후보가 다른 칸의 장치면 원본 = 대상이 되므로 바꾸지 않는다 (대소문자 무시)
    const Devices active = {{kEar, kEarName}, {kCapA2, kCapName2}};
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kCapA2, {kEar}), -1);
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, upper(kCapA2), {kEar}), -1);
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, {kEar}), 1);
}

SM_TEST(device_find_moved_saved_active_or_empty) {
    // 저장된 장치가 연결돼 있으면 찾지 않는다 (대소문자 무시)
    const Devices active = {{kEar, kEarName}, {kCapA, kCapName}, {kCapA2, kCapName2}};
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, {kEar}), -1);
    CHECK_EQ(sm::findMovedDevice(active, upper(kCapA), kCapName, kEar, {kEar}), -1);
    // 저장된 ID나 이름이 비면 찾지 않는다
    const Devices moved = {{kEar, kEarName}, {kCapA2, kCapName2}};
    CHECK_EQ(sm::findMovedDevice(moved, L"", kCapName, kEar, {kEar}), -1);
    CHECK_EQ(sm::findMovedDevice(moved, kCapA, L"", kEar, {kEar}), -1);
    // 이름이 다르거나 없는 장치는 후보가 아니다
    CHECK_EQ(sm::findMovedDevice(moved, kCapA, L"다른 캡쳐보드", kEar, {kEar}), -1);
    CHECK_EQ(sm::findMovedDevice({{kEar, kEarName}, {kCapA2, L""}}, kCapA, kCapName, kEar, {kEar}), -1);
}

// ---- 상태 줄 안내 판단 ----

SM_TEST(device_same_name_elsewhere) {
    const Devices active = {{kEar, kEarName}, {kCapB, kCapName2}};
    // 쌍둥이 B는 peers에 있으니 세지 않는다 (대소문자 무시)
    CHECK(!sm::sameNameDeviceElsewhere(active, kCapA, kCapName, L"", {kEar, kCapB}));
    CHECK(!sm::sameNameDeviceElsewhere(active, kCapA, kCapName, L"", {upper(kCapB)}));
    // peers에 없으면 센다
    CHECK(sm::sameNameDeviceElsewhere(active, kCapA, kCapName, L"", {kEar}));
    // excludeId(다른 칸에 직접 고른 장치)는 세지 않는다 (대소문자 무시)
    CHECK(!sm::sameNameDeviceElsewhere(active, kCapA, kCapName, upper(kCapB), {kEar}));
    CHECK(sm::sameNameDeviceElsewhere(active, kCapA, kCapName, kEar, {kEar}));
    // peers가 비면 모두 센다 (쌍둥이인지 알 수 없으니 다시 고르게 한다). excludeId는 그래도 뺀다
    CHECK(sm::sameNameDeviceElsewhere(active, kCapA, kCapName, L"", {}));
    CHECK(!sm::sameNameDeviceElsewhere(active, kCapA, kCapName, kCapB, {}));
    // 같은 이름 장치가 둘이면 하나만 빠져도 남은 것을 센다
    const Devices two = {{kEar, kEarName}, {kCapB, kCapName2}, {kCapA2, kCapName2}};
    CHECK(sm::sameNameDeviceElsewhere(two, kCapA, kCapName, L"", {kEar, kCapB}));
    CHECK(!sm::sameNameDeviceElsewhere(two, kCapA, kCapName, kCapA2, {kEar, kCapB}));
}

SM_TEST(device_same_name_elsewhere_false_cases) {
    const Devices active = {{kEar, kEarName}, {kCapB, kCapName2}};
    // 저장된 장치가 연결돼 있거나(대소문자 무시) 저장된 ID가 비었으면 false
    CHECK(!sm::sameNameDeviceElsewhere({{kCapA, kCapName}, {kCapB, kCapName2}}, kCapA, kCapName, L"", {}));
    CHECK(!sm::sameNameDeviceElsewhere({{upper(kCapA), kCapName}, {kCapB, kCapName2}}, kCapA, kCapName, L"", {}));
    CHECK(!sm::sameNameDeviceElsewhere(active, L"", kCapName, L"", {}));
    // 같은 이름 장치가 없거나, 저장된 이름이 비었거나, 이름 없는 장치뿐이면 false
    CHECK(!sm::sameNameDeviceElsewhere(active, kCapA, L"다른 캡쳐보드", L"", {}));
    CHECK(!sm::sameNameDeviceElsewhere(active, kCapA, L"", L"", {}));
    CHECK(!sm::sameNameDeviceElsewhere({{kEar, kEarName}, {kCapB, L""}}, kCapA, kCapName, L"", {}));
}

// ---- 화면이 부르는 순서대로 이어 본 경우 ----

SM_TEST(device_match_twin_then_port_move) {
    Ids peers;
    // 1) 이어폰, 캡쳐보드 A, 쌍둥이 B가 함께 연결돼 있다
    Devices active = {{kEar, kEarName}, {kCapA, kCapName}, {kCapB, kCapName2}};
    CHECK(sm::notePeers(&peers, active, kCapA));
    // 2) A가 잠깐 빠졌다: B로 바꾸지 않고, '같은 이름' 안내도 띄우지 않는다
    active = {{kEar, kEarName}, {kCapB, kCapName2}};
    CHECK(!sm::notePeers(&peers, active, kCapA));
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, peers), -1);
    CHECK(!sm::sameNameDeviceElsewhere(active, kCapA, kCapName, L"", peers));
    // 3) A를 다른 포트에 꽂아 A2가 됐다 (그 순간 B는 빠져 있다): A2로 다시 연결한다
    active = {{kEar, kEarName}, {kCapA2, kCapName2}};
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kEar, peers), 1);
    // 다시 연결한 뒤에는 옛 peers를 두고 새 ID로 더한다: 빠져 있던 B를 잊지 않고, 옛 ID A는 넣지 않는다
    CHECK(!sm::notePeers(&peers, active, kCapA2));
    CHECK_EQ(list(peers), list({kEar, kCapB}));
    // 4) A2가 빠지고 B가 돌아와도 B로 바꾸지 않는다
    active = {{kEar, kEarName}, {kCapB, kCapName2}};
    CHECK_EQ(sm::findMovedDevice(active, kCapA2, kCapName2, kEar, peers), -1);
    // 5) 원래 포트로 되돌려 다시 A가 되면 A로 다시 연결한다
    active = {{kEar, kEarName}, {kCapA, kCapName}, {kCapB, kCapName2}};
    CHECK_EQ(sm::findMovedDevice(active, kCapA2, kCapName2, kEar, peers), 1);
}

SM_TEST(device_match_default_is_twin) {
    // 원본은 '기본 장치 따라가기'이고 지금 기본 장치가 쌍둥이 B다. 대상 A가 빠져도 B는 A와 함께 연결돼 있던 적이
    // 있으니 다시 연결하지 않고, '같은 이름' 안내도 띄우지 않는다 (예전에는 B를 세어 안내가 잘못 떴다).
    Ids targetPeers;
    CHECK(sm::notePeers(&targetPeers, {{kCapB, kCapName2}, {kCapA, kCapName}}, kCapA));
    const Devices active = {{kCapB, kCapName2}};
    CHECK_EQ(sm::findMovedDevice(active, kCapA, kCapName, kCapB, targetPeers), -1);
    CHECK(!sm::sameNameDeviceElsewhere(active, kCapA, kCapName, L"", targetPeers));
}

SM_TEST(device_match_fixed_source_twin) {
    // 원본은 USB 동글 E1(고정), 대상은 같은 모델 동글 E2다. 둘은 서로의 peers에 있다.
    const wchar_t kE1[] = L"{0.0.0.00000000}.{dongle-1}";
    const wchar_t kE2[] = L"{0.0.0.00000000}.{dongle-2}";
    const wchar_t kDongle[] = L"스피커 (USB Audio Device)";
    const wchar_t kDongle2[] = L"스피커 (2- USB Audio Device)";
    Devices active = {{kE1, kDongle}, {kE2, kDongle2}, {kMon, kMonName}};
    Ids sourcePeers;
    Ids targetPeers;
    CHECK(sm::notePeers(&sourcePeers, active, kE1));
    CHECK(sm::notePeers(&targetPeers, active, kE2));
    // 원본 E1이 빠지면 E2(대상이자 peers)로 바꾸지 않고, 안내도 원본이 없다는 엔진 문구 그대로다
    active = {{kE2, kDongle2}, {kMon, kMonName}};
    CHECK_EQ(sm::findMovedDevice(active, kE1, kDongle, kE2, sourcePeers), -1);
    CHECK(!sm::sameNameDeviceElsewhere(active, kE1, kDongle, kE2, sourcePeers));
    // 대상 E2가 빠져도 원본 E1으로 바꾸지 않는다
    active = {{kE1, kDongle}, {kMon, kMonName}};
    CHECK_EQ(sm::findMovedDevice(active, kE2, kDongle2, kE1, targetPeers), -1);
    CHECK(!sm::sameNameDeviceElsewhere(active, kE2, kDongle2, kE1, targetPeers));
    // E1을 다른 포트에 꽂아 E3이 되면 원본은 E3으로 다시 연결한다
    const wchar_t kE3[] = L"{0.0.0.00000000}.{dongle-3}";
    active = {{kE2, kDongle2}, {kE3, L"스피커 (3- USB Audio Device)"}, {kMon, kMonName}};
    CHECK_EQ(sm::findMovedDevice(active, kE1, kDongle, kE2, sourcePeers), 1);
}

// ---- 설정 파일용 ID 목록 ----

SM_TEST(device_ids_join_split_roundtrip) {
    const Ids ids = {kEar, kCapB, kMon};
    const std::wstring text = sm::joinDeviceIds(ids);
    CHECK_EQ(text, std::wstring(kEar) + L"|" + kCapB + L"|" + kMon);
    CHECK_EQ(list(sm::splitDeviceIds(text)), list(ids));
    // 하나, 없음
    CHECK_EQ(sm::joinDeviceIds({kEar}), std::wstring(kEar));
    CHECK_EQ(list(sm::splitDeviceIds(kEar)), list({kEar}));
    CHECK_EQ(sm::joinDeviceIds({}), std::wstring());
    CHECK(sm::splitDeviceIds(L"").empty());
    // 빈 ID는 쓰지 않는다
    CHECK_EQ(sm::joinDeviceIds({L"", kEar, L"", kMon, L""}), std::wstring(kEar) + L"|" + kMon);
    // 실제 엔드포인트 ID 모양
    const Ids real = {L"{0.0.0.00000000}.{4e2c0a6f-9e5b-4b8c-8d1f-2a7b3c9d0e1f}",
                      L"{0.0.0.00000000}.{b1a2c3d4-0000-4000-8000-123456789abc}"};
    CHECK_EQ(list(sm::splitDeviceIds(sm::joinDeviceIds(real))), list(real));
}

SM_TEST(device_ids_split_cleans) {
    // 항목마다 앞뒤 공백을 자르고 빈 항목을 버린다
    CHECK_EQ(list(sm::splitDeviceIds(L"  a | b\t|| |c  |")), list({L"a", L"b", L"c"}));
    CHECK_EQ(list(sm::splitDeviceIds(L"|a|")), list({L"a"}));
    CHECK(sm::splitDeviceIds(L" | |\t").empty());
    CHECK(sm::splitDeviceIds(L"|").empty());
    // 대소문자만 다른 중복은 처음 것만 남긴다
    CHECK_EQ(list(sm::splitDeviceIds(L"{AB}|{cd}|{ab}|{CD}| {ef} |{Ab}")), list({L"{AB}", L"{cd}", L"{ef}"}));
}

SM_TEST(device_ids_split_limit) {
    // 한도(32)를 넘으면 뒤쪽(최근) 32개를 남긴다
    std::wstring text;
    for (int i = 0; i < 40; ++i) {
        if (i > 0) text += L"|";
        text += L"{id-" + std::to_wstring(i) + L"}";
    }
    const Ids ids = sm::splitDeviceIds(text);
    CHECK_EQ(ids.size(), sm::kMaxDevicePeers);
    CHECK_EQ(at(ids, 0), std::wstring(L"{id-8}"));
    CHECK_EQ(last(ids), std::wstring(L"{id-39}"));
    // 한도 안이면 그대로 왕복한다
    CHECK_EQ(list(sm::splitDeviceIds(sm::joinDeviceIds(ids))), list(ids));
    // 중복과 빈 항목을 버린 뒤에 센다: 서로 다른 ID가 32개면 하나도 버리지 않는다
    std::wstring withDuplicates = L"{id-0}| |{ID-0}";
    for (int i = 1; i < 32; ++i) withDuplicates += L"|{id-" + std::to_wstring(i) + L"}||{ID-" + std::to_wstring(i) + L"}";
    const Ids kept = sm::splitDeviceIds(withDuplicates);
    CHECK_EQ(kept.size(), sm::kMaxDevicePeers);
    CHECK_EQ(at(kept, 0), std::wstring(L"{id-0}"));
    CHECK_EQ(last(kept), std::wstring(L"{id-31}"));
}

SM_TEST(device_ids_ini_roundtrip) {
    // 설정 파일에 쓰는 그대로(실제 엔드포인트 ID 모양 32개, 약 1.8KB) IniFile로 왕복한다. IniFile에는 값 길이 제한이
    // 없고, 설정 파일 전체 크기 제한(1MB)에는 한참 못 미친다.
    Ids ids;
    for (int i = 0; i < 32; ++i) {
        ids.push_back(L"{0.0.0.00000000}.{4e2c0a6f-9e5b-4b8c-8d1f-2a7b3c9d" + std::to_wstring(1000 + i) + L"}");
    }
    const std::string value = sm::toUtf8(sm::joinDeviceIds(ids));
    CHECK_EQ(value.size(), static_cast<std::size_t>(32 * 56 - 1));
    sm::IniFile ini;
    ini.set("SoundMirror", "TargetPeers", value);
    sm::IniFile back;
    CHECK(back.parse(ini.serialize()));
    CHECK_EQ(list(sm::splitDeviceIds(sm::fromUtf8(back.get("SoundMirror", "TargetPeers", "")))), list(ids));
    // 키가 없으면(예전 버전 설정 파일) 빈 목록이다
    CHECK(sm::splitDeviceIds(sm::fromUtf8(back.get("SoundMirror", "SourcePeers", ""))).empty());
}
