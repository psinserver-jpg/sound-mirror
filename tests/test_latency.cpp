// 지연 설정 -> 버퍼·렌더 목표(latency) 테스트
#include <limits>

#include "core/latency.h"
#include "test_framework.h"

SM_TEST(latency_targets_presets) {
    const sm::LatencyTargets normal = sm::computeLatencyTargets(sm::LatencyMode::Normal, 10.0, 10.0);
    CHECK_NEAR(normal.bufferMs, 20.0, 1e-12);
    CHECK_NEAR(normal.renderMs, 25.0, 1e-12);

    const sm::LatencyTargets low = sm::computeLatencyTargets(sm::LatencyMode::Low, 10.0, 10.0);
    CHECK_NEAR(low.bufferMs, 15.0, 1e-12);  // max(10, 10 + 5)
    CHECK_NEAR(low.renderMs, 15.0, 1e-12);  // max(15, 10 x 1.5)

    const sm::LatencyTargets stable = sm::computeLatencyTargets(sm::LatencyMode::Stable, 10.0, 10.0);
    CHECK_NEAR(stable.bufferMs, 40.0, 1e-12);
    CHECK_NEAR(stable.renderMs, 50.0, 1e-12);

    CHECK_NEAR(sm::computeLatencyTargets(sm::LatencyMode::Normal, 10.0, 20.0).renderMs, 30.0, 1e-12);
}

SM_TEST(latency_targets_follow_device_periods) {
    // 장치 주기가 길면 프리셋보다 커진다
    const sm::LatencyTargets low = sm::computeLatencyTargets(sm::LatencyMode::Low, 20.0, 30.0);
    CHECK_NEAR(low.bufferMs, 25.0, 1e-12);
    CHECK_NEAR(low.renderMs, 45.0, 1e-12);
    // 주기가 짧으면 프리셋 그대로
    const sm::LatencyTargets stable = sm::computeLatencyTargets(sm::LatencyMode::Stable, 3.0, 3.0);
    CHECK_NEAR(stable.bufferMs, 40.0, 1e-12);
    CHECK_NEAR(stable.renderMs, 50.0, 1e-12);
    // 주기를 모르면(NaN) 프리셋
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const sm::LatencyTargets unknown = sm::computeLatencyTargets(sm::LatencyMode::Normal, nan, nan);
    CHECK_NEAR(unknown.bufferMs, 20.0, 1e-12);
    CHECK_NEAR(unknown.renderMs, 25.0, 1e-12);
}

SM_TEST(latency_unknown_mode_is_normal) {
    // 범위 밖 값(깨진 설정 등)은 보통으로 본다
    const sm::LatencyTargets t = sm::computeLatencyTargets(static_cast<sm::LatencyMode>(7), 10.0, 10.0);
    CHECK_NEAR(t.bufferMs, 20.0, 1e-12);
    CHECK_NEAR(t.renderMs, 25.0, 1e-12);
}

SM_TEST(frames_to_write) {
    CHECK_EQ(sm::framesToWrite(1200, 300, 1920), 900u);
    CHECK_EQ(sm::framesToWrite(1200, 1300, 1920), 0u);
    CHECK_EQ(sm::framesToWrite(3000, 300, 1920), 1620u);
    CHECK_EQ(sm::framesToWrite(1200, 2000, 1920), 0u);
    // 경계값
    CHECK_EQ(sm::framesToWrite(1200, 1200, 1920), 0u);
    CHECK_EQ(sm::framesToWrite(1200, 1920, 1920), 0u);
    CHECK_EQ(sm::framesToWrite(1920, 0, 1920), 1920u);
    CHECK_EQ(sm::framesToWrite(0, 0, 1920), 0u);
    CHECK_EQ(sm::framesToWrite(1200, 0, 0), 0u);
    CHECK_EQ(sm::framesToWrite(0xFFFFFFFFu, 0, 0xFFFFFFFFu), 0xFFFFFFFFu);
}
