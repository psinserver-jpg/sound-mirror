// DriftController 테스트 (계획서 Task 5)
// 시험 모델: 10ms마다 채움이 두 장치의 클럭 차이(drift)만큼 늘고, 보정(adjust)만큼 준다.
//   fill += 48000 * dt * (drift - adjust)
#include <algorithm>
#include <cmath>
#include <limits>

#include "core/drift_controller.h"
#include "test_framework.h"

using sm::DriftConfig;
using sm::DriftController;

namespace {

constexpr double kRate = 48000.0;            // 채움을 재는 입력 프레임 레이트
constexpr double kTarget = 960.0;            // 목표 채움 (20ms)
constexpr double kStepFrames = 480.0;        // update 간격 10ms (입력 프레임)
constexpr double kDt = kStepFrames / kRate;  // 0.01초
constexpr double kMaxAdjust = 0.005;         // DriftConfig 기본값

// 기본 설정으로 만들고 목표 채움에서 출발한다
DriftController makeController() {
    DriftConfig cfg;
    cfg.sampleRate = kRate;
    cfg.targetFrames = kTarget;
    DriftController c;
    c.configure(cfg);
    c.reset(kTarget);
    return c;
}

int stepsFor(double seconds) { return static_cast<int>(std::lround(seconds / kDt)); }

struct LoopResult {
    double fill = 0.0;                // 끝 채움
    double adjust = 0.0;              // 끝 adjust
    double lateMaxFillError = 0.0;    // 마지막 1분 동안 |fill - 목표| 최댓값
    double lateMaxAdjustError = 0.0;  // 마지막 1분 동안 |adjust - drift| 최댓값
};

// 닫힌 루프: 목표 채움, adjust 0에서 출발해 seconds초 동안 돌린다
LoopResult runClosedLoop(double drift, double seconds) {
    DriftController c = makeController();
    const int steps = stepsFor(seconds);
    const int lateFrom = steps - stepsFor(60.0);
    LoopResult r;
    double fill = kTarget;
    double adj = 0.0;
    for (int i = 0; i < steps; ++i) {
        fill += kRate * kDt * (drift - adj);
        adj = c.update(fill, kStepFrames);
        if (i >= lateFrom) {
            r.lateMaxFillError = std::max(r.lateMaxFillError, std::fabs(fill - kTarget));
            r.lateMaxAdjustError = std::max(r.lateMaxAdjustError, std::fabs(adj - drift));
        }
    }
    r.fill = fill;
    r.adjust = adj;
    return r;
}

// 채움을 목표에 고정하고 update를 계속할 때, |adjust|가 threshold 아래로 내려오기까지 걸린 시간(초).
// limitSeconds 안에 못 내려오면 -1.
double secondsUntilBelow(DriftController& c, double threshold, double limitSeconds) {
    const int steps = stepsFor(limitSeconds);
    for (int i = 1; i <= steps; ++i) {
        if (std::fabs(c.update(kTarget, kStepFrames)) < threshold) return static_cast<double>(i) * kDt;
    }
    return -1.0;
}

}  // namespace

SM_TEST(drift_zero_error_zero_adjust) {
    DriftController c = makeController();
    int nonZero = 0;
    for (int i = 0; i < stepsFor(60.0); ++i) {
        if (c.update(kTarget, kStepFrames) != 0.0) ++nonZero;
    }
    CHECK_EQ(nonZero, 0);
    CHECK_EQ(c.adjust(), 0.0);
    CHECK_EQ(c.filteredFill(), kTarget);
}

SM_TEST(drift_converges_positive) {
    const LoopResult r = runClosedLoop(200e-6, 600.0);
    CHECK_NEAR(r.fill, kTarget, 48.0);
    CHECK_NEAR(r.adjust, 200e-6, 2e-5);
    // 끝 순간만이 아니라 마지막 1분 내내 수렴해 있어야 한다 (계속 흔들리지 않음)
    CHECK_NEAR(r.lateMaxFillError, 0.0, 48.0);
    CHECK_NEAR(r.lateMaxAdjustError, 0.0, 2e-5);
}

SM_TEST(drift_converges_negative) {
    const LoopResult r = runClosedLoop(-150e-6, 600.0);
    CHECK_NEAR(r.fill, kTarget, 48.0);
    CHECK_NEAR(r.adjust, -150e-6, 2e-5);
    CHECK_NEAR(r.lateMaxFillError, 0.0, 48.0);
    CHECK_NEAR(r.lateMaxAdjustError, 0.0, 2e-5);
}

SM_TEST(drift_clamped) {
    DriftController c = makeController();
    // 1초(48000프레임)만큼 넘친 상태: 비례항만으로도 0.1이라 +maxAdjust로 잘린다
    c.reset(kTarget + 48000.0);
    CHECK_EQ(c.update(kTarget + 48000.0, kStepFrames), kMaxAdjust);
    CHECK_EQ(c.adjust(), kMaxAdjust);
    // 채움을 목표로 두면 15초 안에 0.001 아래로 내려온다.
    // 잘린 동안 적분이 쌓였다면(anti-windup 없음) 적분항만으로도 0.001을 넘어서 내려오지 못한다.
    const double t = secondsUntilBelow(c, 0.001, 15.0);
    CHECK(t > 0.0);
    CHECK(t <= 15.0);
}

SM_TEST(drift_clamped_negative) {
    // drift_clamped의 반대 방향: 모자란 쪽으로 잘리고, 같은 방식으로 풀려야 한다
    DriftController c = makeController();
    c.reset(kTarget - 48000.0);
    CHECK_EQ(c.update(kTarget - 48000.0, kStepFrames), -kMaxAdjust);
    CHECK_EQ(c.adjust(), -kMaxAdjust);
    const double t = secondsUntilBelow(c, 0.001, 15.0);
    CHECK(t > 0.0);
    CHECK(t <= 15.0);
}

SM_TEST(drift_filter_time_constant) {
    // 채움이 계단처럼 바뀌면 필터된 채움은 시간 상수 filterSeconds(2초)로 따라간다.
    // 2초 뒤에는 계단의 1 - e^-1, 4초 뒤에는 1 - e^-2만큼 움직여 있어야 한다.
    DriftController c = makeController();
    for (int i = 0; i < stepsFor(2.0); ++i) c.update(kTarget + 100.0, kStepFrames);
    CHECK_NEAR(c.filteredFill() - kTarget, 100.0 * (1.0 - std::exp(-1.0)), 1e-9);
    for (int i = 0; i < stepsFor(2.0); ++i) c.update(kTarget + 100.0, kStepFrames);
    CHECK_NEAR(c.filteredFill() - kTarget, 100.0 * (1.0 - std::exp(-2.0)), 1e-9);
}

SM_TEST(drift_pi_gains) {
    // 오차가 일정하게 유지될 때(필터가 이미 그 채움에 있음) PI 이득의 뜻을 확인한다.
    // - 비례항은 e / correctSeconds: 오차 0.01초면 0.01 / 10 = 0.001
    // - 적분항은 integralSeconds(60초) 동안 쌓이면 비례항과 같아진다: 60초 뒤 adjust = 0.002
    // (수렴 테스트만으로는 이득이 몇 배 틀려도 기준 안에 들어올 수 있어서 따로 본다)
    DriftController c = makeController();
    const double fill = kTarget + 0.01 * kRate;
    c.reset(fill);
    CHECK_NEAR(c.update(fill, kStepFrames), 0.001, 2e-7);  // 첫 적분 몫 1.7e-7 포함
    for (int i = 1; i < stepsFor(60.0); ++i) c.update(fill, kStepFrames);
    CHECK_NEAR(c.adjust(), 0.002, 1e-9);
}

SM_TEST(drift_reset) {
    // configure 직후에는 목표 채움에서 출발한 상태다
    DriftConfig cfg;
    cfg.targetFrames = 1500.0;
    DriftController fresh;
    fresh.configure(cfg);
    CHECK_EQ(fresh.adjust(), 0.0);
    CHECK_EQ(fresh.filteredFill(), 1500.0);

    // 보정이 걸린 상태(필터가 목표를 벗어나 있고 적분·adjust가 0이 아님)를 만든 뒤 reset
    DriftController c = makeController();
    double fill = kTarget;
    double adj = 0.0;
    for (int i = 0; i < stepsFor(30.0); ++i) {
        fill += kRate * kDt * (300e-6 - adj);
        adj = c.update(fill, kStepFrames);
    }
    CHECK(c.adjust() != 0.0);
    c.reset(1234.5);
    CHECK_EQ(c.adjust(), 0.0);
    CHECK_EQ(c.filteredFill(), 1234.5);
    // 적분도 0이 됐다면, 목표 그대로인 채움에서 adjust는 정확히 0이다
    c.reset(kTarget);
    CHECK_EQ(c.update(kTarget, kStepFrames), 0.0);
}

SM_TEST(drift_ignores_bad_input) {
    // NaN·Inf 측정값이나 0 이하 경과 시간(시간이 흐르지 않음)은 상태를 바꾸지 않는다.
    // 같은 입력을 받는 두 제어기 중 하나에만 이런 값을 섞어도 결과가 비트 단위로 똑같아야 한다.
    const double nanValue = std::numeric_limits<double>::quiet_NaN();
    const double infValue = std::numeric_limits<double>::infinity();
    DriftController a = makeController();
    DriftController b = makeController();
    double fill = kTarget + 200.0;
    int mismatches = 0;
    for (int i = 0; i < stepsFor(20.0); ++i) {
        if (i % 100 == 7) {
            const double before = b.adjust();
            const double beforeFill = b.filteredFill();
            CHECK_EQ(b.update(nanValue, kStepFrames), before);
            CHECK_EQ(b.update(infValue, kStepFrames), before);
            CHECK_EQ(b.update(-infValue, kStepFrames), before);
            CHECK_EQ(b.update(fill, nanValue), before);
            CHECK_EQ(b.update(fill, infValue), before);
            CHECK_EQ(b.update(fill, -kStepFrames), before);
            CHECK_EQ(b.update(fill + 5000.0, 0.0), before);
            CHECK_EQ(b.filteredFill(), beforeFill);
        }
        const double adjA = a.update(fill, kStepFrames);
        const double adjB = b.update(fill, kStepFrames);
        if (adjA != adjB || a.filteredFill() != b.filteredFill()) ++mismatches;
        fill += kRate * kDt * (100e-6 - adjA);
    }
    CHECK_EQ(mismatches, 0);
    CHECK(std::isfinite(b.adjust()));
    CHECK(std::isfinite(b.filteredFill()));

    // reset에 NaN이 오면 목표 채움에서 출발한다
    b.reset(nanValue);
    CHECK_EQ(b.filteredFill(), kTarget);
    CHECK_EQ(b.adjust(), 0.0);
}

// resetFill: 채움만 다시 맞추고, 지금까지 배운 클럭 차이(적분)는 그대로 둔다.
// 파이프라인이 넘침·다시 맞추기·흐름 재시작 뒤에 쓴다 (같은 두 장치라 클럭 차이는 그대로다).
SM_TEST(drift_reset_fill_keeps_learned_rate) {
    constexpr double kDrift = 200e-6;
    // 10분 동안 +200ppm을 배운다
    DriftController c = makeController();
    double fill = kTarget;
    double adj = 0.0;
    for (int i = 0; i < stepsFor(600.0); ++i) {
        fill += kRate * kDt * (kDrift - adj);
        adj = c.update(fill, kStepFrames);
    }
    CHECK_NEAR(adj, kDrift, 2e-5);

    // 멈춤 뒤 채움을 목표로 잘라 냈다고 보고 다시 맞춘다
    const double resumed = c.resetFill(kTarget);
    CHECK_EQ(c.filteredFill(), kTarget);
    CHECK_EQ(resumed, c.adjust());
    CHECK_NEAR(resumed, kDrift, 2e-5);  // 배운 비율로 바로 이어 간다

    // 이어서 1분 동안 채움이 목표 근처에 머문다 (reset이었다면 비율 0에서 다시 배우느라 처진다)
    fill = kTarget;
    adj = resumed;
    double worstWithFill = 0.0;
    for (int i = 0; i < stepsFor(60.0); ++i) {
        fill += kRate * kDt * (kDrift - adj);
        adj = c.update(fill, kStepFrames);
        worstWithFill = std::max(worstWithFill, std::fabs(fill - kTarget));
    }
    CHECK(worstWithFill <= 5.0);  // 0.1ms 안

    // 비교: 같은 상황에서 reset은 비율을 0부터 다시 배운다
    DriftController d = makeController();
    d.reset(kTarget);
    fill = kTarget;
    adj = 0.0;
    double worstWithReset = 0.0;
    for (int i = 0; i < stepsFor(60.0); ++i) {
        fill += kRate * kDt * (kDrift - adj);
        adj = d.update(fill, kStepFrames);
        worstWithReset = std::max(worstWithReset, std::fabs(fill - kTarget));
    }
    CHECK(worstWithReset > 40.0);  // 약 1ms 넘게 처진다

    // 잘린 값을 넘지 않고, NaN이면 목표 채움에서 다시 맞춘다
    const double nanValue = std::numeric_limits<double>::quiet_NaN();
    c.resetFill(nanValue);
    CHECK_EQ(c.filteredFill(), kTarget);
    CHECK(std::fabs(c.adjust()) <= kMaxAdjust);
    // 채움이 목표보다 많으면 비례항도 바로 반영한다 (update와 같은 식)
    const double high = c.resetFill(kTarget + 4800.0);  // +100ms
    CHECK_NEAR(high, kMaxAdjust, 1e-12);
}
