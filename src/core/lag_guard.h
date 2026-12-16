#pragma once
// 캡처 지연(lag) 안전장치와 세션별 리샘플러 탭 수 (플랫폼 독립. 엔진과 테스트 시뮬레이터가 함께 쓴다)
//
// 파이프라인은 total = buffered + lag를 목표 채움(설정 목표 bufferMs + 리샘플러 lookahead)에 맞춘다.
// 그래서 lag를 실제보다 크게 재면 실제로 쌓아 두는 버퍼가 그만큼 줄어 끊긴다
// (루프백 타임스탬프의 기준은 장치마다 확인되지 않았다).
// LagGuard는 세션마다 다음 규칙으로 lag를 쓸지 정한다. 한번 끄면 그 세션 내내 lag 0이다.
//   1. 측정값이 [-5ms, 상한] 밖이면 끈다 (NaN 포함). 처음 측정 기간에도 똑같이 검사한다.
//      상한 = max(0, bufferMs - 2ms). lookahead는 파이프라인 목표에 따로 더해지므로 빼지 않는다.
//      lag가 상한 이하이면 버퍼에 실제로 남는 소리가 리샘플러 lookahead + 2ms 이상이다.
//   2. 타임스탬프 오류가 나면 끈다.
//   3. lag를 쓰는 동안 파이프라인 모자람이 10초 안에 두 번 늘면 끈다 (측정이 치우쳐 있다는 증상).
// 처음 측정 기간: 첫 accept부터 1초 동안은 범위만 검사하고 lag 0을 돌려준다 (그동안의 모자람도 세지 않는다).
//   세션을 시작하자마자 lag를 쓰면 흐름이 버퍼를 lag만큼 덜 쌓은 채 시작하고, 곧이어 범위 밖 값을 보고 끄면
//   total이 그만큼 줄어 모자란다. 측정 기간 동안 흐름은 lag 없이 목표만큼 쌓아 시작하고, 기간이 지나 lag를
//   쓰기 시작하면 total이 목표보다 커질 뿐이라 제어기가 천천히 줄인다 (끊기지 않는다).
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
    double bufferMs = 20.0;    // 설정 목표 채움 (LatencyTargets::bufferMs. 파이프라인 목표에서 lookahead를 뺀 값). NaN이면 0
};

class LagGuard {
public:
    static constexpr double kMinLagMs = -5.0;           // 이보다 작으면 측정 기준이 다르다고 보고 끈다
    static constexpr double kMarginMs = 2.0;            // lag가 상한일 때 버퍼에 lookahead 위로 남는 여유
    static constexpr double kUnderrunWindowSec = 10.0;  // 모자람 두 번이 이 시간 안에 나면 끈다
    static constexpr double kProbationSec = 1.0;        // 처음 측정 기간 (첫 accept부터, 이 동안은 lag 0)

    // 세션 시작마다 부른다. 켜진 상태로 시작하고 모자람 기준값과 처음 측정 기간도 새로 잡는다.
    void configure(const LagGuardConfig& cfg);

    // 측정한 lag(입력 프레임, 자르기 전 값)를 받아 render에 넘길 lag를 돌려준다.
    // 꺼져 있으면 0. 범위 밖이면 이번에 끄고 0 (처음 측정 기간에도 같다).
    // 범위 안이면 처음 측정 기간(첫 accept부터 kProbationSec 전까지)에는 0, 그 뒤로는 max(0, raw).
    // nowSec가 NaN이면 측정 기간이 끝났다고 보지 않는다.
    double accept(double rawLagFrames, double nowSec);

    // 캡처 타임스탬프 오류: 이번 세션은 끈다.
    void disableForTimestampError(double nowSec);

    // 파이프라인 모자람 누계(PipelineStats::underruns)를 매 주기 알린다. 첫 호출 값은 기준값이다.
    // 기준값은 늘 따라가지만, 증가는 lag를 실제로 쓰는 동안(켜져 있고 측정 기간이 지난 뒤)만 센다.
    void noteUnderruns(uint64_t underrunsTotal, double nowSec);

    bool enabled() const { return enabled_; }
    // 측정 기간을 지나 lag를 쓰기 시작했는지 (진단용. 그 뒤에 꺼도 true로 남는다)
    bool applied() const { return applied_; }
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
    double lastLag_ = 0.0;             // 마지막으로 받은 범위 안 lag의 max(0, raw) (프레임). 적용 뒤에는 돌려준 값
    bool probing_ = false;             // 처음 측정 기간을 시작했는지 (첫 accept를 받았는지)
    double probeStartSec_ = 0.0;       // 첫 accept 시각
    bool applied_ = false;             // 측정 기간을 지나 lag를 쓰기 시작했는지
    bool haveUnderrunBase_ = false;    // 모자람 기준값을 받았는지
    uint64_t lastUnderruns_ = 0;
    bool havePrevIncrease_ = false;    // 앞선 모자람 증가가 있었는지
    double prevIncreaseAt_ = 0.0;
};

}  // namespace sm
