// 샘플 형식 기술과 장치 바이트 <-> float 변환 (플랫폼 독립)
// 오디오 스레드에서 부르므로 메모리를 할당하지 않는다.
#include "core/audio_format.h"

#include <cmath>
#include <cstring>

namespace sm {

namespace {

// 정수 -> float 입력 배율 (2의 거듭제곱이라 곱셈은 정확하다)
constexpr float kInScale16 = 1.0f / 32768.0f;
constexpr float kInScale24 = 1.0f / 8388608.0f;
constexpr float kInScale32 = 1.0f / 2147483648.0f;

// float -> 정수 출력 배율
constexpr double kOutScale16 = 32767.0;
constexpr double kOutScale24 = 8388607.0;
constexpr double kOutScale32 = 2147483647.0;

// 출력 직전 정리: NaN·Inf는 0, 나머지는 [-1,1]로 자른다.
// NaN을 정수로 바꾸면 미정의 동작이므로 정수 출력에도 똑같이 쓴다.
inline float sanitizeOutput(float x) {
    if (!std::isfinite(x)) return 0.0f;
    if (x > 1.0f) return 1.0f;
    if (x < -1.0f) return -1.0f;
    return x;
}

// 0에서 먼 쪽으로 반올림한다. x는 이미 int32 범위 안이다(최대 ±2147483647.0).
inline int32_t roundHalfAwayFromZero(double x) {
    return static_cast<int32_t>(x < 0.0 ? x - 0.5 : x + 0.5);
}

}  // namespace

uint32_t bytesPerSample(SampleType t) {
    switch (t) {
        case SampleType::Float32:
            return 4;
        case SampleType::Int16:
            return 2;
        case SampleType::Int24:
            return 3;
        case SampleType::Int32:
            return 4;
    }
    return 0;  // 알 수 없는 형식
}

uint32_t bytesPerFrame(const StreamFormat& f) {
    return static_cast<uint32_t>(f.channels) * bytesPerSample(f.sampleType);
}

uint32_t defaultChannelMask(uint16_t channels) {
    switch (channels) {
        case 1:
            return kSpeakerFC;
        case 2:
            return kSpeakerFL | kSpeakerFR;
        case 3:
            return kSpeakerFL | kSpeakerFR | kSpeakerFC;
        case 4:
            return kSpeakerFL | kSpeakerFR | kSpeakerBL | kSpeakerBR;
        case 5:
            return kSpeakerFL | kSpeakerFR | kSpeakerFC | kSpeakerBL | kSpeakerBR;
        case 6:
            return kSpeakerFL | kSpeakerFR | kSpeakerFC | kSpeakerLFE | kSpeakerBL | kSpeakerBR;
        case 7:
            return kSpeakerFL | kSpeakerFR | kSpeakerFC | kSpeakerLFE | kSpeakerBL | kSpeakerBR | kSpeakerBC;
        case 8:
            return kSpeakerFL | kSpeakerFR | kSpeakerFC | kSpeakerLFE | kSpeakerBL | kSpeakerBR | kSpeakerSL |
                   kSpeakerSR;
        default:
            break;
    }
    // 그 외에는 하위 n비트 (32채널 이상이면 32비트 전부)
    if (channels >= 32) return 0xFFFFFFFFu;
    return (1u << channels) - 1u;
}

uint32_t effectiveChannelMask(const StreamFormat& f) {
    return f.channelMask != 0u ? f.channelMask : defaultChannelMask(f.channels);
}

void toFloat(const void* src, SampleType type, float* dst, size_t sampleCount) {
    if (sampleCount == 0u || src == nullptr || dst == nullptr) return;
    const unsigned char* p = static_cast<const unsigned char*>(src);
    switch (type) {
        case SampleType::Float32:
            // 그대로 복사한다(1을 넘는 값도 출력 변환에서 자른다). NaN·Inf만 0으로 바꿔
            // 리샘플러 과거값이 오염되지 않게 한다.
            for (size_t i = 0; i < sampleCount; ++i) {
                float v = 0.0f;
                std::memcpy(&v, p + i * 4, 4);
                dst[i] = std::isfinite(v) ? v : 0.0f;
            }
            return;
        case SampleType::Int16:
            for (size_t i = 0; i < sampleCount; ++i) {
                int16_t v = 0;
                std::memcpy(&v, p + i * 2, 2);
                dst[i] = static_cast<float>(v) * kInScale16;
            }
            return;
        case SampleType::Int24:
            // 3바이트 리틀 엔디언. 바이트로 직접 조립하고 23번 비트로 부호를 확장한다.
            for (size_t i = 0; i < sampleCount; ++i) {
                const unsigned char* s = p + i * 3;
                const uint32_t u = static_cast<uint32_t>(s[0]) | (static_cast<uint32_t>(s[1]) << 8) |
                                   (static_cast<uint32_t>(s[2]) << 16);
                int32_t v = static_cast<int32_t>(u);
                if ((u & 0x800000u) != 0u) v -= 0x1000000;
                dst[i] = static_cast<float>(v) * kInScale24;
            }
            return;
        case SampleType::Int32:
            for (size_t i = 0; i < sampleCount; ++i) {
                int32_t v = 0;
                std::memcpy(&v, p + i * 4, 4);
                dst[i] = static_cast<float>(v) * kInScale32;
            }
            return;
    }
    // 알 수 없는 형식은 무음
    for (size_t i = 0; i < sampleCount; ++i) dst[i] = 0.0f;
}

void fromFloat(const float* src, SampleType type, void* dst, size_t sampleCount) {
    if (sampleCount == 0u || src == nullptr || dst == nullptr) return;
    unsigned char* p = static_cast<unsigned char*>(dst);
    switch (type) {
        case SampleType::Float32:
            for (size_t i = 0; i < sampleCount; ++i) {
                const float v = sanitizeOutput(src[i]);
                std::memcpy(p + i * 4, &v, 4);
            }
            return;
        case SampleType::Int16:
            for (size_t i = 0; i < sampleCount; ++i) {
                const double x = static_cast<double>(sanitizeOutput(src[i])) * kOutScale16;
                const int16_t v = static_cast<int16_t>(roundHalfAwayFromZero(x));
                std::memcpy(p + i * 2, &v, 2);
            }
            return;
        case SampleType::Int24:
            // float로 곱하면 큰 값에서 1 LSB 오차가 생길 수 있어 double로 계산한다.
            for (size_t i = 0; i < sampleCount; ++i) {
                const double x = static_cast<double>(sanitizeOutput(src[i])) * kOutScale24;
                const uint32_t u = static_cast<uint32_t>(roundHalfAwayFromZero(x));  // 2의 보수
                unsigned char* d = p + i * 3;
                d[0] = static_cast<unsigned char>(u & 0xFFu);
                d[1] = static_cast<unsigned char>((u >> 8) & 0xFFu);
                d[2] = static_cast<unsigned char>((u >> 16) & 0xFFu);
            }
            return;
        case SampleType::Int32:
            for (size_t i = 0; i < sampleCount; ++i) {
                const double x = static_cast<double>(sanitizeOutput(src[i])) * kOutScale32;
                const int32_t v = roundHalfAwayFromZero(x);
                std::memcpy(p + i * 4, &v, 4);
            }
            return;
    }
    // 알 수 없는 형식은 바이트 크기를 모르므로 아무것도 쓰지 않는다
}

}  // namespace sm
