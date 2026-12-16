#pragma once
// 캡처 지연(lag) 안전장치와 세션별 리샘플러 탭 수 (플랫폼 독립. 엔진과 테스트 시뮬레이터가 함께 쓴다)
//
// 파이프라인은 total = buffered + lag를 목표 채움에 맞춘다. 그래서 lag를 실제보다 크게 재면 실제로
// 쌓아 두는 버퍼가 그만큼 줄어 끊긴다 (루프백 타임스탬프의 기준은 장치마다 확인되지 않았다).
// LagGuard는 세션마다 다음 규칙으로 lag를 쓸지 정한다. 한번 끄면 그 세션 내내 lag 0이다.
//   1. 측정값이 [-5ms, 상한] 밖이면 끈다 (NaN 포함).
//      상한 = max(0, bufferMs - lookaheadMs - 2ms), lookaheadMs = (taps / 2) / srcRate.
//      lag가 상한보다 크면 버퍼에 실제로 남는 소리가 리샘플러 lookahead + 2ms보다 적어진다.
//   2. 타임스탬프 오류가 나면 끈다.
//   3. lag를 쓰는 동안 파이프라인 모자람이 10초 안에 두 번 늘면 끈다 (측정이 치우쳐 있다는 증상).
// lag 0으로 도는 것은 시뮬레이션에서 늘 끊김이 없었고 지연만 수 ms 는다.
// 할당·잠금·로그 없음 (오디오 루프에서 부른다).
#include <cstdint>

namespace sm {

// 원본 -> 대상 표본율 비율에 맞춘 리샘플러 탭 수 (짝수, 64..256).
// 64 x ceil(inRate / outRate - 0.15): 많이 내릴수록 탭을 늘려 통과대역과 앨리어싱 억제를 지킨다.
// lookahead(taps/2 입력 프레임)는 시간으로 거의 같다. 비율이 1.15 이하이거나 값이 이상하면 64.
int resamplerTapsFor(double inRate, double outRate);

enum class LagOffReason { None, TimestampError, OutOfRange, Underruns };

struct LagGuardConfig {
    double srcRate = 48000.0;  // 원본 표본율 (Hz). 0 이하나 NaN이면 48000으로 본다
    double bufferMs = 20.0;    // 파이프라인 목표 채움 (LatencyTargets::bufferMs). NaN이면 0
    int resamplerTaps = 64;    // 리샘플러 탭 수 (음수면 0)
};

class LagGuard {
public:
    static constexpr double kMinLagMs = -5.0;           // 이보다 작으면 측정 기준이 다르다고 보고 끈다
    static constexpr double kMarginMs = 2.0;            // 상한에서 lookahead 말고 더 남길 여유
    static constexpr double kUnderrunWindowSec = 10.0;  // 모자람 두 번이 이 시간 안에 나면 끈다

    // 세션 시작마다 부른다. 켜진 상태로 시작하고 모자람 기준값도 새로 잡는다.
    void configure(const LagGuardConfig& cfg);

    // 측정한 lag(입력 프레임, 자르기 전 값)를 받아 render에 넘길 lag를 돌려준다.
    // 꺼져 있으면 0. 범위 밖이면 이번에 끄고 0. 범위 안이면 max(0, raw).
    double accept(double rawLagFrames, double nowSec);

    // 캡처 타임스탬프 오류: 이번 세션은 끈다.
    void disableForTimestampError(double nowSec);

    // 파이프라인 모자람 누계(PipelineStats::underruns)를 매 주기 알린다. 첫 호출 값은 기준값이다.
    void noteUnderruns(uint64_t underrunsTotal, double nowSec);

    bool enabled() const { return enabled_; }
    LagOffReason offReason() const { return reason_; }
    // 끈 순간의 값 (프레임): OutOfRange는 그 측정값, Underruns는 그때 쓰던 lag, TimestampError는 0
    double offValueFrames() const { return offValue_; }
    double offAtSec() const { return offAt_; }  // 끈 순간 (호출한 쪽의 시간 기준)
    double minFrames() const { return minFrames_; }
    double maxFrames() const { return maxFrames_; }

private:
    void disable(LagOffReason why, double valueFrames, double nowSec);

    double minFrames_ = -240.0;
    double maxFrames_ = 0.0;
    bool enabled_ = true;
    LagOffReason reason_ = LagOffReason::None;
    double offValue_ = 0.0;
    double offAt_ = 0.0;
    double lastLag_ = 0.0;             // 마지막으로 돌려준 lag (프레임)
    bool haveUnderrunBase_ = false;    // 모자람 기준값을 받았는지
    uint64_t lastUnderruns_ = 0;
    bool havePrevIncrease_ = false;    // 앞선 모자람 증가가 있었는지
    double prevIncreaseAt_ = 0.0;
};

}  // namespace sm
