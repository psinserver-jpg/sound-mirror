// 입력 채널 -> 출력 채널 행렬 (다운믹스·업믹스, 플랫폼 독립)
// 규칙은 docs/superpowers/plans/2026-12-16-sound-mirror.md Task 3을 따른다.
// 규칙대로 채운 뒤 출력 행마다 |이득| 합을 구해, 최댓값이 1 + 1e-6을 넘으면 행렬 전체에 -3dB를 곱한다
// (5.1 -> 스테레오는 합 2.414, 7.1 -> 스테레오는 3.121이라 그대로 두면 큰 장면에서 출력 변환이
//  하드 클리핑한다). 줄인 뒤에도 1을 넘는 피크는 파이프라인 리미터가 maxRowGain()을 보고 누른다.
// 메모리 할당은 configure()에서만 한다. process()는 오디오 스레드에서 할당 없이 돈다.
#include "core/channel_map.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "core/audio_format.h"

namespace sm {

namespace {

// 한 채널을 두 곳에 나눌 때의 이득 (1/√2, -3dB). 다운믹스 행렬 전체를 줄일 때도 쓴다
constexpr float kMinus3dB = 0.70710678f;
// 위쪽 가운데·뒤 가운데 채널을 FL·FR에 반씩 줄 때의 이득
constexpr float kHalf = 0.5f;
// 출력 행의 |이득| 합이 1보다 이만큼 넘어야 '더해진다'고 본다 (1/K 평균의 float 반올림은 넘지 않는다)
constexpr double kUnitySlack = 1e-6;

// 행 우선 행렬에서 (출력 outCh, 입력 inCh) 칸의 번호
inline size_t cellIndex(size_t outCh, size_t inCh, size_t inCount) { return outCh * inCount + inCh; }

// 채널마다 위치 비트를 정한다. 채널 i의 위치는 mask에서 아래부터 i번째로 켜진 비트다.
// 켜진 비트가 채널 수보다 모자라면 남은 채널은 위치 없음(0), 남는 비트는 무시한다.
std::vector<uint32_t> channelPositions(uint32_t mask, uint16_t channels) {
    std::vector<uint32_t> pos(static_cast<size_t>(channels), 0u);
    uint32_t rest = mask;
    for (size_t ch = 0; ch < pos.size() && rest != 0u; ++ch) {
        pos[ch] = rest & (~rest + 1u);  // 가장 낮은 켜진 비트
        rest &= rest - 1u;              // 그 비트를 끈다
    }
    return pos;
}

// positions에서 위치 bit를 가진 채널 번호. 없으면 -1.
// 위치 없음(0)은 위치로 찾지 않는다 (그 경우는 '같은 번호' 규칙으로만 잇는다).
int findChannel(const std::vector<uint32_t>& positions, uint32_t bit) {
    if (bit == 0u) return -1;
    for (size_t ch = 0; ch < positions.size(); ++ch) {
        if (positions[ch] == bit) return static_cast<int>(ch);
    }
    return -1;
}

// 계획서 Task 3 규칙대로 행렬 m(출력 x 입력, 행 우선, 0으로 시작)을 채운다. identity면 true.
// 채널 수는 inPos·outPos의 길이다.
bool fillByRules(std::vector<float>& m, const std::vector<uint32_t>& inPos, const std::vector<uint32_t>& outPos) {
    const size_t inN = inPos.size();
    const size_t outN = outPos.size();

    // (출력 outCh, 입력 inCh) 칸에 이득을 쓴다
    const auto setGain = [&m, inN](size_t outCh, size_t inCh, float g) { m[cellIndex(outCh, inCh, inN)] = g; };
    // 출력에 그 위치가 있는지
    const auto has = [&outPos](uint32_t bit) { return findChannel(outPos, bit) >= 0; };
    // 출력의 target 위치에 이득을 쓴다. 대상 채널이 출력에 없으면 그 항목은 버린다
    const auto put = [&outPos, &setGain](uint32_t target, size_t inCh, float g) {
        const int outCh = findChannel(outPos, target);
        if (outCh >= 0) setGain(static_cast<size_t>(outCh), inCh, g);
    };
    // 두 위치가 모두 출력에 있을 때만 쌍(FL·FR, BL·BR, SL·SR)이 있다고 본다
    const auto hasPair = [&has](uint32_t a, uint32_t b) { return has(a) && has(b); };

    // 1. 입출력 위치 순서가 완전히 같으면 identity (위치 없음 채널도 같은 자리에 있어야 한다)
    if (inN == outN && inPos == outPos) {
        for (size_t ch = 0; ch < inN; ++ch) setGain(ch, ch, 1.0f);
        return true;
    }
    if (inN == 0u || outN == 0u) return false;  // 섞을 것이 없다

    // 2. 입력이 1채널 (입력 위치는 보지 않는다)
    if (inN == 1u) {
        if (hasPair(kSpeakerFL, kSpeakerFR)) {
            put(kSpeakerFL, 0, 1.0f);
            put(kSpeakerFR, 0, 1.0f);
        } else if (has(kSpeakerFC)) {
            put(kSpeakerFC, 0, 1.0f);
        } else {
            setGain(0, 0, 1.0f);
        }
        return false;
    }

    // 3. 출력이 1채널: LFE가 아닌 입력 K개(위치 없음 채널 포함)를 각각 1/K로 섞는다
    if (outN == 1u) {
        size_t k = 0;
        for (const uint32_t p : inPos) {
            if (p != kSpeakerLFE) ++k;
        }
        if (k == 0u) return false;
        const float g = 1.0f / static_cast<float>(k);
        for (size_t ch = 0; ch < inN; ++ch) {
            if (inPos[ch] != kSpeakerLFE) setGain(0, ch, g);
        }
        return false;
    }

    // 4. 입력 채널마다 위치에 따라 보낼 곳을 정한다
    for (size_t ch = 0; ch < inN; ++ch) {
        const uint32_t p = inPos[ch];
        if (p == 0u) {
            // 위치 없음: 같은 번호의 출력도 위치 없음이면 1.0, 아니면 버린다
            if (ch < outN && outPos[ch] == 0u) setGain(ch, ch, 1.0f);
            continue;
        }
        // 출력에 같은 위치가 있으면 그대로 보낸다
        const int same = findChannel(outPos, p);
        if (same >= 0) {
            setGain(static_cast<size_t>(same), ch, 1.0f);
            continue;
        }
        switch (p) {
            case kSpeakerFC:
                // 가운데: FL·FR에 나눠 보낸다. 그 쌍이 없으면 출력 0번에 그대로
                if (hasPair(kSpeakerFL, kSpeakerFR)) {
                    put(kSpeakerFL, ch, kMinus3dB);
                    put(kSpeakerFR, ch, kMinus3dB);
                } else {
                    setGain(0, ch, 1.0f);
                }
                break;
            case kSpeakerLFE:
                break;  // 저음 전용 채널은 버린다
            case kSpeakerBL:
                if (has(kSpeakerSL)) {
                    put(kSpeakerSL, ch, 1.0f);
                } else {
                    put(kSpeakerFL, ch, kMinus3dB);
                }
                break;
            case kSpeakerBR:
                if (has(kSpeakerSR)) {
                    put(kSpeakerSR, ch, 1.0f);
                } else {
                    put(kSpeakerFR, ch, kMinus3dB);
                }
                break;
            case kSpeakerSL:
                if (has(kSpeakerBL)) {
                    put(kSpeakerBL, ch, 1.0f);
                } else {
                    put(kSpeakerFL, ch, kMinus3dB);
                }
                break;
            case kSpeakerSR:
                if (has(kSpeakerBR)) {
                    put(kSpeakerBR, ch, 1.0f);
                } else {
                    put(kSpeakerFR, ch, kMinus3dB);
                }
                break;
            case kSpeakerBC:
                // 뒤 가운데: BL·BR -> SL·SR -> FL·FR 순서로 있는 쌍을 쓴다
                if (hasPair(kSpeakerBL, kSpeakerBR)) {
                    put(kSpeakerBL, ch, kMinus3dB);
                    put(kSpeakerBR, ch, kMinus3dB);
                } else if (hasPair(kSpeakerSL, kSpeakerSR)) {
                    put(kSpeakerSL, ch, kMinus3dB);
                    put(kSpeakerSR, ch, kMinus3dB);
                } else {
                    put(kSpeakerFL, ch, kHalf);
                    put(kSpeakerFR, ch, kHalf);
                }
                break;
            case kSpeakerFLC:
                put(kSpeakerFL, ch, 1.0f);
                break;
            case kSpeakerFRC:
                put(kSpeakerFR, ch, 1.0f);
                break;
            case kSpeakerTFL:
            case kSpeakerTBL:
                put(kSpeakerFL, ch, kMinus3dB);
                break;
            case kSpeakerTFR:
            case kSpeakerTBR:
                put(kSpeakerFR, ch, kMinus3dB);
                break;
            case kSpeakerTC:
            case kSpeakerTFC:
            case kSpeakerTBC:
                put(kSpeakerFL, ch, kHalf);
                put(kSpeakerFR, ch, kHalf);
                break;
            default:
                // FL·FR처럼 따로 정한 곳이 없는 위치(정의되지 않은 비트 포함)는 버린다
                break;
        }
    }
    return false;
}

// 출력 행마다 |이득| 합을 구해 가장 큰 값을 돌려준다 (행이나 열이 없으면 0)
double maxRowSum(const std::vector<float>& m, size_t outN, size_t inN) {
    double best = 0.0;
    for (size_t o = 0; o < outN; ++o) {
        double sum = 0.0;
        for (size_t i = 0; i < inN; ++i) sum += std::fabs(static_cast<double>(m[cellIndex(o, i, inN)]));
        best = std::max(best, sum);
    }
    return best;
}

}  // namespace

void ChannelMapper::configure(uint16_t inCount, uint32_t inMask, uint16_t outCount, uint32_t outMask) {
    in_ = inCount;
    out_ = outCount;
    const size_t inN = inCount;
    const size_t outN = outCount;
    m_.assign(outN * inN, 0.0f);  // 출력 행렬은 0으로 시작

    // mask가 0이면 채널 수의 기본 배치로 본다
    const std::vector<uint32_t> inPos = channelPositions(inMask != 0u ? inMask : defaultChannelMask(inCount), inCount);
    const std::vector<uint32_t> outPos =
        channelPositions(outMask != 0u ? outMask : defaultChannelMask(outCount), outCount);
    identity_ = fillByRules(m_, inPos, outPos);

    // 다운믹스로 한 출력에 여러 채널이 더해져 |이득| 합이 1을 넘으면 행렬 전체를 -3dB 줄인다.
    // identity·업믹스(합 1)와 모노로 평균(1/K씩, 합 1)은 그대로 둔다
    double rowGain = maxRowSum(m_, outN, inN);
    if (rowGain > 1.0 + kUnitySlack) {
        for (float& g : m_) g *= kMinus3dB;
        rowGain = maxRowSum(m_, outN, inN);
    }
    maxRowGain_ = static_cast<float>(rowGain);
}

float ChannelMapper::gain(uint16_t outCh, uint16_t inCh) const {
    if (outCh >= out_ || inCh >= in_) return 0.0f;  // 범위 밖
    return m_[cellIndex(outCh, inCh, in_)];
}

void ChannelMapper::process(const float* in, float* out, size_t frames) const {
    if (frames == 0u || in == nullptr || out == nullptr) return;
    const size_t inN = in_;
    const size_t outN = out_;
    if (identity_) {
        std::memcpy(out, in, frames * inN * sizeof(float));
        return;
    }
    if (inN == 0u) {
        std::fill(out, out + frames * outN, 0.0f);  // 받을 입력이 없으면 무음
        return;
    }
    const float* gains = m_.data();
    for (size_t f = 0; f < frames; ++f) {
        const float* x = in + f * inN;
        float* y = out + f * outN;
        for (size_t o = 0; o < outN; ++o) {
            const float* row = gains + o * inN;
            float acc = 0.0f;
            for (size_t i = 0; i < inN; ++i) {
                // 0인 칸(버린 채널)은 계산에 넣지 않는다. 그 입력이 NaN이어도 이 출력으로 새지 않는다
                if (row[i] != 0.0f) acc += row[i] * x[i];
            }
            y[o] = acc;
        }
    }
}

}  // namespace sm
