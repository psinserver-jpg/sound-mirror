// 원본·대상 장치 결정(route) 테스트
#include <string>
#include <vector>

#include "core/route.h"
#include "test_framework.h"

namespace {

const wchar_t kEar[] = L"{0.0.0.00000000}.{11111111-aaaa}";  // 이어폰
const wchar_t kCap[] = L"{0.0.0.00000000}.{22222222-bbbb}";  // 캡쳐보드
const wchar_t kMon[] = L"{0.0.0.00000000}.{33333333-cccc}";  // 모니터 스피커
const wchar_t kGone[] = L"{0.0.0.00000000}.{44444444-dddd}";  // 지금은 없는 장치

std::vector<std::wstring> activeIds() { return {kEar, kCap, kMon}; }

}  // namespace

SM_TEST(route_no_target) {
    const sm::RouteDecision d = sm::decideRoute(true, L"", kEar, L"", activeIds());
    CHECK_EQ(d.status, sm::RouteStatus::NoTarget);
    CHECK_EQ(d.sourceId, std::wstring(kEar));  // 아는 만큼은 채운다
    CHECK_EQ(d.targetId, std::wstring());
    // 대상이 비었으면 다른 문제가 있어도 NoTarget이 먼저다
    CHECK_EQ(sm::decideRoute(true, L"", L"", L"", {}).status, sm::RouteStatus::NoTarget);
    CHECK_EQ(sm::decideRoute(false, kGone, kEar, L"", activeIds()).status, sm::RouteStatus::NoTarget);
}

SM_TEST(route_target_missing) {
    const sm::RouteDecision d = sm::decideRoute(true, L"", kEar, kGone, activeIds());
    CHECK_EQ(d.status, sm::RouteStatus::TargetMissing);
    CHECK_EQ(d.targetId, std::wstring(kGone));
    CHECK_EQ(d.sourceId, std::wstring(kEar));
    // 장치 목록이 비어 있을 때도
    CHECK_EQ(sm::decideRoute(true, L"", kEar, kCap, {}).status, sm::RouteStatus::TargetMissing);
    // 대상이 없으면 기본 장치가 없거나 원본이 없어도 TargetMissing이 먼저다
    CHECK_EQ(sm::decideRoute(true, L"", L"", kGone, activeIds()).status, sm::RouteStatus::TargetMissing);
    CHECK_EQ(sm::decideRoute(false, kGone, kEar, kGone, activeIds()).status, sm::RouteStatus::TargetMissing);
}

SM_TEST(route_follow_default_ok) {
    // followDefault면 저장된 sourceId는 쓰지 않고 defaultId가 원본이 된다
    const sm::RouteDecision d = sm::decideRoute(true, kMon, kEar, kCap, activeIds());
    CHECK_EQ(d.status, sm::RouteStatus::Ok);
    CHECK_EQ(d.sourceId, std::wstring(kEar));
    CHECK_EQ(d.targetId, std::wstring(kCap));
    const sm::RouteDecision e = sm::decideRoute(true, kGone, kEar, kCap, activeIds());
    CHECK_EQ(e.status, sm::RouteStatus::Ok);
    CHECK_EQ(e.sourceId, std::wstring(kEar));
}

SM_TEST(route_follow_default_none) {
    const sm::RouteDecision d = sm::decideRoute(true, kEar, L"", kCap, activeIds());
    CHECK_EQ(d.status, sm::RouteStatus::NoDefaultDevice);
    CHECK_EQ(d.sourceId, std::wstring());
    CHECK_EQ(d.targetId, std::wstring(kCap));
}

SM_TEST(route_same_device_when_default_is_target) {
    // 윈도우 기본 출력이 대상 장치로 바뀌면 하울링을 막기 위해 SameDevice
    const sm::RouteDecision d = sm::decideRoute(true, L"", kCap, kCap, activeIds());
    CHECK_EQ(d.status, sm::RouteStatus::SameDevice);
    CHECK_EQ(d.sourceId, std::wstring(kCap));
    CHECK_EQ(d.targetId, std::wstring(kCap));
}

SM_TEST(route_fixed_source_missing) {
    const sm::RouteDecision d = sm::decideRoute(false, kGone, kEar, kCap, activeIds());
    CHECK_EQ(d.status, sm::RouteStatus::SourceMissing);
    CHECK_EQ(d.sourceId, std::wstring(kGone));
    CHECK_EQ(d.targetId, std::wstring(kCap));
    // 원본이 비었을 때도 SourceMissing. 고정 원본이면 기본 장치 유무는 따지지 않는다
    CHECK_EQ(sm::decideRoute(false, L"", kEar, kCap, activeIds()).status, sm::RouteStatus::SourceMissing);
    CHECK_EQ(sm::decideRoute(false, kGone, L"", kCap, activeIds()).status, sm::RouteStatus::SourceMissing);
}

SM_TEST(route_fixed_source_ok) {
    // 고정 원본이면 기본 장치가 대상과 같아도 상관없다
    const sm::RouteDecision d = sm::decideRoute(false, kMon, kCap, kCap, activeIds());
    CHECK_EQ(d.status, sm::RouteStatus::Ok);
    CHECK_EQ(d.sourceId, std::wstring(kMon));
    CHECK_EQ(d.targetId, std::wstring(kCap));
    // 기본 장치가 없어도 고정 원본이면 Ok
    CHECK_EQ(sm::decideRoute(false, kMon, L"", kCap, activeIds()).status, sm::RouteStatus::Ok);
    // 고정 원본과 대상이 같으면 SameDevice
    CHECK_EQ(sm::decideRoute(false, kCap, kEar, kCap, activeIds()).status, sm::RouteStatus::SameDevice);
}

SM_TEST(route_ids_compare_ignore_case) {
    const std::vector<std::wstring> ids = {L"{A}", L"{B}"};
    // 목록에 있는지 볼 때도, 같은 장치인지 볼 때도 대소문자를 무시한다
    CHECK_EQ(sm::decideRoute(false, L"{A}", L"", L"{a}", ids).status, sm::RouteStatus::SameDevice);
    CHECK_EQ(sm::decideRoute(true, L"", L"{b}", L"{B}", ids).status, sm::RouteStatus::SameDevice);
    CHECK_EQ(sm::decideRoute(false, L"{a}", L"", L"{b}", ids).status, sm::RouteStatus::Ok);
    CHECK_EQ(sm::decideRoute(false, L"{c}", L"", L"{b}", ids).status, sm::RouteStatus::SourceMissing);
    CHECK_EQ(sm::decideRoute(false, L"{a}", L"", L"{c}", ids).status, sm::RouteStatus::TargetMissing);
}
