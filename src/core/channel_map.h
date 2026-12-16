#pragma once
// 입력 채널 -> 출력 채널 행렬 (다운믹스·업믹스, 플랫폼 독립)
// 규칙은 docs/superpowers/plans/2026-12-16-sound-mirror.md Task 3 참고. 정규화는 하지 않는다.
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

    // interleaved. in은 frames*inChannels, out은 frames*outChannels. 서로 겹치면 안 된다.
    void process(const float* in, float* out, size_t frames) const;

private:
    uint16_t in_ = 0;
    uint16_t out_ = 0;
    bool identity_ = false;
    std::vector<float> m_;  // out_ x in_ (행 우선)
};

}  // namespace sm
