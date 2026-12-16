// 캡처 지연(lag) 안전장치와 세션별 리샘플러 탭 수 (플랫폼 독립)
#include "core/lag_guard.h"

#include <algorithm>
#include <cmath>

namespace sm {

namespace {

constexpr int kBaseTaps = 64;
constexpr int kMaxTaps = 256;              // StreamResampler가 받는 최대값
constexpr double kRatioSlack = 0.15;       // 이만큼은 64탭으로 충분하다 (예: 48k -> 44.1k)
constexpr double kDefaultRate = 48000.0;

}  // namespace

int resamplerTapsFor(double inRate, double outRate) {
    if (!(inRate > 0.0) || !(outRate > 0.0) || !std::isfinite(inRate) || !std::isfinite(outRate)) return kBaseTaps;
    const double steps = std::ceil(inRate / outRate - kRatioSlack);
    if (!(steps > 1.0)) return kBaseTaps;
    if (steps >= static_cast<double>(kMaxTaps / kBaseTaps)) return kMaxTaps;
    return kBaseTaps * static_cast<int>(steps);
}

void LagGuard::configure(const LagGuardConfig& cfg) {
    const double rate = (cfg.srcRate > 0.0 && std::isfinite(cfg.srcRate)) ? cfg.srcRate : kDefaultRate;
    const double bufferMs = std::isfinite(cfg.bufferMs) ? cfg.bufferMs : 0.0;
    const int taps = cfg.resamplerTaps > 0 ? cfg.resamplerTaps : 0;
    const double lookaheadMs = static_cast<double>(taps / 2) * 1000.0 / rate;
    minFrames_ = kMinLagMs * rate / 1000.0;
    maxFrames_ = std::max(0.0, bufferMs - lookaheadMs - kMarginMs) * rate / 1000.0;
    enabled_ = true;
    reason_ = LagOffReason::None;
    offValue_ = 0.0;
    offAt_ = 0.0;
    lastLag_ = 0.0;
    haveUnderrunBase_ = false;
    lastUnderruns_ = 0;
    havePrevIncrease_ = false;
    prevIncreaseAt_ = 0.0;
}

double LagGuard::accept(double rawLagFrames, double nowSec) {
    if (!enabled_) return 0.0;
    // NaN은 두 비교가 모두 거짓이라 범위 밖으로 본다
    if (!(rawLagFrames >= minFrames_ && rawLagFrames <= maxFrames_)) {
        disable(LagOffReason::OutOfRange, rawLagFrames, nowSec);
        return 0.0;
    }
    lastLag_ = std::max(0.0, rawLagFrames);
    return lastLag_;
}

void LagGuard::disableForTimestampError(double nowSec) {
    if (enabled_) disable(LagOffReason::TimestampError, 0.0, nowSec);
}

void LagGuard::noteUnderruns(uint64_t underrunsTotal, double nowSec) {
    if (!haveUnderrunBase_ || underrunsTotal < lastUnderruns_) {  // 첫 값이거나 누계가 줄었으면(재설정) 기준만 잡는다
        haveUnderrunBase_ = true;
        lastUnderruns_ = underrunsTotal;
        return;
    }
    if (underrunsTotal == lastUnderruns_) return;
    const uint64_t increase = underrunsTotal - lastUnderruns_;
    lastUnderruns_ = underrunsTotal;
    if (!enabled_) return;
    const bool twiceInWindow = havePrevIncrease_ && nowSec - prevIncreaseAt_ <= kUnderrunWindowSec;
    if (increase >= 2 || twiceInWindow) {
        disable(LagOffReason::Underruns, lastLag_, nowSec);
        return;
    }
    havePrevIncrease_ = true;
    prevIncreaseAt_ = nowSec;
}

void LagGuard::disable(LagOffReason why, double valueFrames, double nowSec) {
    enabled_ = false;
    reason_ = why;
    offValue_ = valueFrames;
    offAt_ = nowSec;
}

}  // namespace sm
