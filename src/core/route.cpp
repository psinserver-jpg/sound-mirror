// 원본·대상 장치를 무엇으로 할지 결정한다 (플랫폼 독립)
#include "core/route.h"

#include "core/text_util.h"

namespace sm {

namespace {

// 장치 ID가 활성 목록에 있는지 (ASCII 대소문자 무시)
bool containsId(const std::vector<std::wstring>& ids, const std::wstring& id) {
    for (const std::wstring& candidate : ids) {
        if (equalsIgnoreCase(candidate, id)) return true;
    }
    return false;
}

}  // namespace

RouteDecision decideRoute(bool followDefault, const std::wstring& sourceId, const std::wstring& defaultId,
                          const std::wstring& targetId, const std::vector<std::wstring>& activeIds) {
    RouteDecision d;
    // Ok가 아니어도 아는 만큼 채운다
    d.sourceId = followDefault ? defaultId : sourceId;
    d.targetId = targetId;

    // 1) 보낼 장치를 아직 고르지 않음
    if (targetId.empty()) {
        d.status = RouteStatus::NoTarget;
        return d;
    }
    // 2) 보낼 장치가 연결되어 있지 않음
    if (!containsId(activeIds, targetId)) {
        d.status = RouteStatus::TargetMissing;
        return d;
    }
    // 3) 원본 확인: 기본 장치를 따라가면 기본 장치가 있어야 하고, 고정 원본이면 연결되어 있어야 한다
    if (followDefault) {
        if (defaultId.empty()) {
            d.status = RouteStatus::NoDefaultDevice;
            return d;
        }
    } else if (sourceId.empty() || !containsId(activeIds, sourceId)) {
        d.status = RouteStatus::SourceMissing;
        return d;
    }
    // 4) 같은 장치를 루프백으로 잡아 다시 내보내면 하울링이 나므로 멈춘다
    if (equalsIgnoreCase(d.sourceId, targetId)) {
        d.status = RouteStatus::SameDevice;
        return d;
    }
    // 5) 그 외
    d.status = RouteStatus::Ok;
    return d;
}

}  // namespace sm
