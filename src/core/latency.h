#pragma once
// 지연 설정 -> 버퍼·렌더 목표 (플랫폼 독립)
#include <cstdint>

namespace sm {

enum class LatencyMode : int { Low = 0, Normal = 1, Stable = 2 };

struct LatencyTargets {
    double bufferMs;  // 링버퍼(리샘플러 입력) 목표 채움
    double renderMs;  // 대상 장치 렌더 버퍼에 유지할 양
};

// 프리셋(ms): Low {10, 15}, Normal {20, 25}, Stable {40, 50}
// bufferMs = max(프리셋, srcPeriodMs + 5), renderMs = max(프리셋, dstPeriodMs * 1.5)
LatencyTargets computeLatencyTargets(LatencyMode mode, double srcPeriodMs, double dstPeriodMs);

// 이번 렌더 이벤트에 쓸 프레임 수: min(bufferFrames - padding, max(0, targetFrames - padding)).
// padding >= bufferFrames 이면 0.
uint32_t framesToWrite(uint32_t targetFrames, uint32_t paddingFrames, uint32_t bufferFrames);

}  // namespace sm
