#pragma once
// 입력 FIFO를 내장한 윈도우드 싱크 스트리밍 리샘플러 (플랫폼 독립)
// - 샘플레이트 변환과 클럭 보정(비율 미세 조정)을 한 번에 한다
// - 메모리 할당은 configure()에서만 한다 (오디오 스레드에서 안전)
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sm {

struct ResamplerConfig {
    uint16_t channels = 2;
    double inRate = 48000;
    double outRate = 48000;
    size_t capacityFrames = 48000;  // 읽기 위치 이후에 쌓아 둘 수 있는 최대 입력 프레임
    int taps = 64;                  // 짝수, 8..256
    int phases = 512;               // 계수 표 위상 수
    double kaiserBeta = 8.6;
    double cutoff = 0.91;           // 입력 나이퀴스트 대비 비율. 실제 값은 cutoff * min(1, outRate/inRate)
};

class StreamResampler {
public:
    // 계수 표와 버퍼를 만든 뒤 reset()
    void configure(const ResamplerConfig& cfg);
    // 버퍼를 비우고(과거 taps/2 프레임은 무음), 위상 0, adjust 0
    void reset();

    // 저장한 프레임 수를 돌려준다 (capacity를 넘는 부분은 버린다)
    size_t push(const float* in, size_t frames);
    size_t pushSilence(size_t frames);

    // 만든 출력 프레임 수 (입력이 모자라면 frames보다 적다)
    size_t pull(float* out, size_t frames);

    // 끝 프레임 - 읽기 위치 (분수). 출력은 bufferedFrames() > taps/2 인 동안 만들 수 있다
    double bufferedFrames() const;
    // 읽기 위치를 frames만큼 앞으로 옮긴다 (bufferedFrames보다 많이는 가지 않는다)
    void discard(size_t frames);

    // 입력을 (1 + adjust)배 빠르게 소비한다. [-0.01, 0.01]로 자른다
    void setRatioAdjust(double adjust);
    double ratioAdjust() const { return adjust_; }
    double nominalStep() const { return step_; }  // inRate / outRate
    uint16_t channels() const { return cfg_.channels; }
    // 출력 하나를 만들려면 읽기 위치 뒤로 이만큼 입력이 더 있어야 한다 (lookahead)
    int filterDelayFrames() const { return cfg_.taps / 2; }
    size_t capacityFrames() const { return cfg_.capacityFrames; }

private:
    // --- 아래 private 멤버는 구현에 맞게 바꿔도 된다 (public API는 바꾸지 말 것) ---
    void buildTable();
    // 앞쪽에 더는 필요 없는 프레임이 버퍼의 절반을 넘으면 memmove로 당기고 그만큼 pos_에서 뺀다
    void compactFront();
    // 지금 더 저장할 수 있는 프레임 수 (floor(pos_)부터 capacity까지, 물리 버퍼 한계 포함)
    size_t roomFrames() const;
    // push/pushSilence 공통. in이 nullptr이면 무음을 쓴다
    size_t write(const float* in, size_t frames);

    ResamplerConfig cfg_{};     // configure에서 범위를 맞춘 설정
    bool ready_ = false;        // 올바른 설정으로 configure 됐는지 (아니면 push/pull은 0)
    double step_ = 1.0;
    double adjust_ = 0.0;
    std::vector<float> table_;  // (phases + 1) x taps
    std::vector<float> coef_;   // pull에서 위상 보간한 계수 (taps)
    std::vector<float> buf_;    // 선형 입력 버퍼 (프레임 x 채널)
    size_t bufFrames_ = 0;      // buf_ 용량(프레임)
    size_t end_ = 0;            // 다음에 쓸 프레임 위치
    double pos_ = 0.0;          // 다음 출력의 분수 입력 위치 (버퍼 인덱스 기준)
};

}  // namespace sm
