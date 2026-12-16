// 지연 설정 -> 버퍼·렌더 목표 (플랫폼 독립)
#include "core/latency.h"

#include <algorithm>

namespace sm {

LatencyTargets computeLatencyTargets(LatencyMode mode, double srcPeriodMs, double dstPeriodMs) {
    // 프리셋(ms). 범위 밖 값은 보통(Normal)으로 본다
    double presetBufferMs = 20.0;
    double presetRenderMs = 25.0;
    switch (mode) {
        case LatencyMode::Low:
            presetBufferMs = 10.0;
            presetRenderMs = 15.0;
            break;
        case LatencyMode::Normal:
            break;
        case LatencyMode::Stable:
            presetBufferMs = 40.0;
            presetRenderMs = 50.0;
            break;
    }
    // 장치 주기가 길면 그만큼 여유를 더 둔다. 주기가 NaN이면 비교가 거짓이라 프리셋이 남는다
    LatencyTargets t{};
    t.bufferMs = std::max(presetBufferMs, srcPeriodMs + 5.0);
    t.renderMs = std::max(presetRenderMs, dstPeriodMs * 1.5);
    return t;
}

uint32_t framesToWrite(uint32_t targetFrames, uint32_t paddingFrames, uint32_t bufferFrames) {
    if (paddingFrames >= bufferFrames) return 0u;
    const uint32_t space = bufferFrames - paddingFrames;  // 버퍼 빈자리
    const uint32_t wanted = targetFrames > paddingFrames ? targetFrames - paddingFrames : 0u;  // 목표까지 모자란 양
    return std::min(space, wanted);
}

}  // namespace sm
