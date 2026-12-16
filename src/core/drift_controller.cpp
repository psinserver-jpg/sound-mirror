// 버퍼 채움 -> 리샘플 비율 보정 (PI 제어). 알고리즘은 계획서 Task 5.
//
//   dt    = elapsedFrames / sampleRate
//   f    += (1 - exp(-dt / filterSeconds)) * (fill - f)       채움 저역 통과
//   e     = (f - targetFrames) / sampleRate                   오차(초). 양수면 너무 많이 쌓임
//   integ += e * dt
//   adj   = (e + integ / integralSeconds) / correctSeconds    양수면 입력을 더 빨리 소비
//   adj를 +-maxAdjust로 자르고, 잘린 방향으로 늘어난 이번 integ 증가분은 버린다 (anti-windup)
//
// 오디오 스레드에서 부른다. 할당·잠금 없음. adjust가 NaN이 되면 리샘플러 위치가 망가지므로
// 잘못된 설정·입력이 오디오 경로로 퍼지지 않게 막는다 (코어는 예외를 던지지 않는다).
#include "core/drift_controller.h"

#include <cmath>

namespace sm {

void DriftController::configure(const DriftConfig& cfg) {
    cfg_ = cfg;
    // 잘못된 값은 안전한 값으로 바꿔 둔다.
    // - sampleRate가 0 이하·NaN·Inf이면 0으로 두고, update는 아무것도 하지 않는다(adjust 0 유지).
    // - filterSeconds·integralSeconds·correctSeconds가 0 이하·NaN이면 각각
    //   필터 없음·적분 없음·보정 없음으로 다룬다(update 참고).
    if (!(cfg_.sampleRate > 0.0) || !std::isfinite(cfg_.sampleRate)) cfg_.sampleRate = 0.0;
    if (!std::isfinite(cfg_.targetFrames)) cfg_.targetFrames = 0.0;
    if (!(cfg_.maxAdjust >= 0.0)) cfg_.maxAdjust = 0.0;  // NaN·음수
    // reset 전에 update해도 튀지 않게, 목표 채움에서 출발한 상태로 둔다
    reset(cfg_.targetFrames);
}

void DriftController::reset(double currentFill) {
    filtered_ = std::isfinite(currentFill) ? currentFill : cfg_.targetFrames;
    integral_ = 0.0;
    adjust_ = 0.0;
}

double DriftController::resetFill(double currentFill) {
    // 넘침·멈춤으로 채움이 한 번에 바뀌어도 두 장치의 클럭 차이는 그대로다.
    // 적분을 지우면 그 차이를 처음부터 다시 배우느라(적분 시간 상수 60초) 채움이 한동안 처진다.
    filtered_ = std::isfinite(currentFill) ? currentFill : cfg_.targetFrames;
    double adj = piOutput(errorSeconds(), integral_);
    if (adj > cfg_.maxAdjust) adj = cfg_.maxAdjust;
    if (adj < -cfg_.maxAdjust) adj = -cfg_.maxAdjust;
    adjust_ = adj;
    return adj;
}

double DriftController::errorSeconds() const {
    if (!(cfg_.sampleRate > 0.0)) return 0.0;
    return (filtered_ - cfg_.targetFrames) / cfg_.sampleRate;
}

double DriftController::piOutput(double e, double integral) const {
    if (!(cfg_.correctSeconds > 0.0)) return 0.0;
    const double integralTerm = cfg_.integralSeconds > 0.0 ? integral / cfg_.integralSeconds : 0.0;
    return (e + integralTerm) / cfg_.correctSeconds;
}

double DriftController::update(double fill, double elapsedFrames) {
    // 시간이 흐르지 않았거나(0 이하) 값이 NaN·Inf이면 아무것도 바꾸지 않는다
    if (!(elapsedFrames > 0.0) || !std::isfinite(elapsedFrames) || !std::isfinite(fill) ||
        !(cfg_.sampleRate > 0.0)) {
        return adjust_;
    }
    const double dt = elapsedFrames / cfg_.sampleRate;  // 초

    // 1) 채움 저역 통과. 1 - exp(-x)는 x가 작을 때 정밀하도록 -expm1(-x)로 계산한다
    const double alpha = cfg_.filterSeconds > 0.0 ? -std::expm1(-dt / cfg_.filterSeconds) : 1.0;
    filtered_ += alpha * (fill - filtered_);

    // 2) 오차(초)
    const double e = errorSeconds();

    // 3) 적분은 후보만 만들고, 자르기 결과를 본 뒤 반영한다
    const double integralStep = e * dt;
    const double integral = integral_ + integralStep;

    // 4) PI
    double adj = piOutput(e, integral);

    // 5) 자르기와 anti-windup: 잘린 방향으로 적분이 더 쌓이지 않게 이번 증가분을 버린다.
    //    반대 방향 증가분(적분이 풀리는 쪽)은 그대로 반영한다.
    bool keepIntegral = true;
    if (adj > cfg_.maxAdjust) {
        adj = cfg_.maxAdjust;
        keepIntegral = integralStep <= 0.0;
    } else if (adj < -cfg_.maxAdjust) {
        adj = -cfg_.maxAdjust;
        keepIntegral = integralStep >= 0.0;
    }
    if (keepIntegral) integral_ = integral;

    adjust_ = adj;
    return adj;
}

}  // namespace sm
