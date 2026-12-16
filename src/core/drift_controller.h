#pragma once
// 버퍼 채움 -> 리샘플 비율 보정 (PI 제어, 플랫폼 독립)
// 두 장치의 클럭이 조금씩 다르면 버퍼가 천천히 늘거나 준다. 이를 비율 미세 조정으로 맞춘다.

namespace sm {

struct DriftConfig {
    double sampleRate = 48000;     // 채움을 재는 단위(입력 프레임)의 레이트
    double targetFrames = 960;     // 목표 채움
    double filterSeconds = 2.0;    // 채움 측정 저역 통과 시간 상수
    double correctSeconds = 10.0;  // 비례항: 오차를 이 시간 안에 없애는 속도
    double integralSeconds = 60.0; // 적분 시간 상수
    double maxAdjust = 0.005;      // +-0.5%
};

class DriftController {
public:
    void configure(const DriftConfig& cfg);
    // 필터를 currentFill로, 적분 0, adjust 0
    void reset(double currentFill);
    // 필터만 currentFill로 다시 맞춘다. 적분(지금까지 배운 클럭 차이)은 그대로 두고,
    // 그 상태로 adjust를 다시 계산해 돌려준다(update와 같은 식, +-maxAdjust로 자름).
    // 같은 두 장치 사이에서 넘침·다시 맞추기·흐름 재시작이 있을 때 쓴다.
    double resetFill(double currentFill);

    // fill: 지금 채움(입력 프레임), elapsedFrames: 지난 호출 뒤 흐른 시간(입력 프레임 단위)
    // 새 adjust를 돌려준다. 알고리즘은 계획서 Task 5 참고.
    double update(double fill, double elapsedFrames);

    double adjust() const { return adjust_; }
    double filteredFill() const { return filtered_; }

private:
    // --- private 멤버는 구현에 맞게 바꿔도 된다 ---
    // 지금 필터값의 오차(초). sampleRate가 잘못됐으면 0
    double errorSeconds() const;
    // PI 출력(자르기 전): (e + integral / integralSeconds) / correctSeconds
    double piOutput(double e, double integral) const;

    DriftConfig cfg_{};
    double filtered_ = 0.0;
    double integral_ = 0.0;
    double adjust_ = 0.0;
};

}  // namespace sm
