#pragma once
// 원본·대상 장치를 무엇으로 할지 결정한다 (플랫폼 독립, 테스트 가능하게 분리)
#include <string>
#include <vector>

namespace sm {

enum class RouteStatus { Ok, NoTarget, TargetMissing, NoDefaultDevice, SourceMissing, SameDevice };

struct RouteDecision {
    RouteStatus status = RouteStatus::NoTarget;
    std::wstring sourceId;  // 결정된 원본(followDefault면 defaultId). Ok가 아니어도 아는 만큼 채운다
    std::wstring targetId;
};

// 판정 순서:
//  1) targetId가 비었으면 NoTarget
//  2) targetId가 activeIds에 없으면 TargetMissing
//  3) followDefault: defaultId가 비었으면 NoDefaultDevice
//     아니면: sourceId가 비었거나 activeIds에 없으면 SourceMissing
//  4) 원본과 대상 ID가 같으면 SameDevice
//  5) 그 외 Ok
// ID 비교는 모두 ASCII 대소문자 무시.
RouteDecision decideRoute(bool followDefault, const std::wstring& sourceId, const std::wstring& defaultId,
                          const std::wstring& targetId, const std::vector<std::wstring>& activeIds);

}  // namespace sm
