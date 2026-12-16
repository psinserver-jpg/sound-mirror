#pragma once
// 샘플 형식 기술과 장치 바이트 <-> float 변환 (플랫폼 독립)
#include <cstddef>
#include <cstdint>

namespace sm {

// 윈도우 SPEAKER_* 비트와 같은 값
enum SpeakerBit : uint32_t {
    kSpeakerFL = 0x1,
    kSpeakerFR = 0x2,
    kSpeakerFC = 0x4,
    kSpeakerLFE = 0x8,
    kSpeakerBL = 0x10,
    kSpeakerBR = 0x20,
    kSpeakerFLC = 0x40,
    kSpeakerFRC = 0x80,
    kSpeakerBC = 0x100,
    kSpeakerSL = 0x200,
    kSpeakerSR = 0x400,
    kSpeakerTC = 0x800,
    kSpeakerTFL = 0x1000,
    kSpeakerTFC = 0x2000,
    kSpeakerTFR = 0x4000,
    kSpeakerTBL = 0x8000,
    kSpeakerTBC = 0x10000,
    kSpeakerTBR = 0x20000,
};

// Int24 = 3바이트 packed(리틀 엔디언), Int32 = 32비트 컨테이너(유효 24비트도 여기에 해당)
enum class SampleType { Float32, Int16, Int24, Int32 };

struct StreamFormat {
    uint32_t sampleRate = 48000;
    uint16_t channels = 2;
    uint32_t channelMask = 0;  // 0이면 defaultChannelMask(channels)로 해석
    SampleType sampleType = SampleType::Float32;
};

// 4, 2, 3, 4
uint32_t bytesPerSample(SampleType t);
// channels * bytesPerSample
uint32_t bytesPerFrame(const StreamFormat& f);
// 1:0x4 2:0x3 3:0x7 4:0x33 5:0x37 6:0x3F 7:0x13F 8:0x63F, 그 외에는 하위 n비트
uint32_t defaultChannelMask(uint16_t channels);
// channelMask가 0이면 defaultChannelMask(channels), 아니면 channelMask
uint32_t effectiveChannelMask(const StreamFormat& f);

// 장치 바이트 -> float(-1..1). sampleCount = 프레임 수 x 채널 수
// 배율: Int16 1/32768, Int24 1/8388608, Int32 1/2147483648
void toFloat(const void* src, SampleType type, float* dst, size_t sampleCount);

// float -> 장치 바이트.
// 정수형: [-1,1]로 자른 뒤 32767 / 8388607 / 2147483647을 곱해 반올림(Int32는 double로 계산)
// Float32: NaN·Inf는 0으로 바꾸고 [-1,1]로 자른다
void fromFloat(const float* src, SampleType type, void* dst, size_t sampleCount);

}  // namespace sm
