#pragma once
// 입력 채널 -> 출력 채널 행렬 (다운믹스·업믹스, 플랫폼 독립)
// 규칙은 docs/superpowers/plans/2026-12-16-sound-mirror.md Task 3 참고.
// 규칙대로 만든 행렬에서 출력 행마다 |이득| 합을 구해, 가장 큰 값이 1을 넘으면(다운믹스로 여러 채널이
// 한 출력에 더해지면) 행렬 전체에 0.70710678(-3dB)을 곱한다. identity·업믹스·모노로 평균은 그대로다.
// 줄인 뒤에도 합은 1을 넘을 수 있다(5.1 -> 스테레오 1.707, 7.1 -> 스테레오 2.207). 그 값은
// maxRowGain()으로 알리고, 파이프라인이 그때만 피크 리미터를 건다.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sm {

class ChannelMapper {
public:
    // mask가 0이면 defaultChannelMask(channels)로 해석
    void configure(uint16_t inChannels, uint32_t inMask, uint16_t outChannels, uint32_t outMask);

    uint16_t inChannels() const { return in_; }
    uint16_t outChannels() const { return out_; }
    float gain(uint16_t outCh, uint16_t inCh) const;  // 범위 밖이면 0
    bool isIdentity() const { return identity_; }
    // 출력 행마다 |이득| 합의 최댓값 (-3dB를 곱한 뒤). identity는 1, 설정 전이나 섞을 것이 없으면 0
    float maxRowGain() const { return maxRowGain_; }

    // interleaved. in은 frames*inChannels, out은 frames*outChannels. 서로 겹치면 안 된다.
    void process(const float* in, float* out, size_t frames) const;

private:
    uint16_t in_ = 0;
    uint16_t out_ = 0;
    bool identity_ = false;
    float maxRowGain_ = 0.0f;
    std::vector<float> m_;  // out_ x in_ (행 우선)
};

}  // namespace sm
