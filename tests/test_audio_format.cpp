// 샘플 형식 기술과 장치 바이트 <-> float 변환(audio_format) 테스트
#include <cstdint>
#include <limits>

#include "core/audio_format.h"
#include "test_framework.h"

namespace {

// 리틀 엔디언 3바이트를 부호 없는 24비트 값으로 읽는다
uint32_t read24(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16);
}

}  // namespace

SM_TEST(format_int16_roundtrip) {
    const int16_t in[3] = {-32768, 0, 32767};
    float f[3] = {9.0f, 9.0f, 9.0f};
    sm::toFloat(in, sm::SampleType::Int16, f, 3);
    CHECK_EQ(f[0], -1.0f);
    CHECK_EQ(f[1], 0.0f);
    CHECK_EQ(f[2], 32767.0f / 32768.0f);

    const float src[3] = {-1.0f, 0.5f, 1.5f};
    int16_t out[3] = {1, 1, 1};
    sm::fromFloat(src, sm::SampleType::Int16, out, 3);
    CHECK_EQ(out[0], -32767);
    CHECK_EQ(out[1], 16384);  // 16383.5 -> 반올림
    CHECK_EQ(out[2], 32767);  // 1.5는 1로 잘린다
}

SM_TEST(format_int16_rounding_and_clip) {
    // 반올림은 0에서 먼 쪽으로: -16383.5 -> -16384
    const float src[5] = {-0.5f, -1.5f, 0.0f, 1.0f / 32767.0f, -1.0f / 32767.0f};
    int16_t out[5] = {1, 1, 1, 1, 1};
    sm::fromFloat(src, sm::SampleType::Int16, out, 5);
    CHECK_EQ(out[0], -16384);
    CHECK_EQ(out[1], -32767);  // -1.5는 -1로 잘린다
    CHECK_EQ(out[2], 0);
    CHECK_EQ(out[3], 1);
    CHECK_EQ(out[4], -1);
}

SM_TEST(format_int24_sign_extension) {
    const uint8_t in[9] = {0x00, 0x00, 0x80, 0xFF, 0xFF, 0x7F, 0xFF, 0xFF, 0xFF};
    float f[3] = {9.0f, 9.0f, 9.0f};
    sm::toFloat(in, sm::SampleType::Int24, f, 3);
    CHECK_EQ(f[0], -1.0f);
    CHECK_EQ(f[1], 8388607.0f / 8388608.0f);
    CHECK_EQ(f[2], -1.0f / 8388608.0f);  // 0xFFFFFF = -1

    const float src[4] = {0.5f, -1.0f, -0.5f, 1.0f};
    uint8_t out[12] = {};
    sm::fromFloat(src, sm::SampleType::Int24, out, 4);
    CHECK_EQ(read24(out), 0x400000u);      // 4194303.5 -> 4194304
    CHECK_EQ(read24(out + 3), 0x800001u);  // -8388607
    CHECK_EQ(read24(out + 6), 0xC00000u);  // -4194303.5 -> -4194304
    CHECK_EQ(read24(out + 9), 0x7FFFFFu);  // 8388607
}

SM_TEST(format_int32_scaling) {
    const int32_t in[3] = {std::numeric_limits<int32_t>::min(), 0, std::numeric_limits<int32_t>::max()};
    float f[3] = {9.0f, 9.0f, 9.0f};
    sm::toFloat(in, sm::SampleType::Int32, f, 3);
    CHECK_EQ(f[0], -1.0f);
    CHECK_EQ(f[1], 0.0f);
    CHECK_NEAR(f[2], 1.0, 1e-7);

    const float src[5] = {1.0f, -1.0f, 0.5f, 2.0f, -2.0f};
    int32_t out[5] = {1, 1, 1, 1, 1};
    sm::fromFloat(src, sm::SampleType::Int32, out, 5);
    CHECK_EQ(out[0], 2147483647);
    CHECK_EQ(out[1], -2147483647);
    CHECK_EQ(out[2], 1073741824);  // 1073741823.5 -> 반올림
    CHECK_EQ(out[3], 2147483647);
    CHECK_EQ(out[4], -2147483647);
}

SM_TEST(format_float_nan_and_clip) {
    const float src[4] = {std::numeric_limits<float>::quiet_NaN(), 2.0f, -3.0f, 0.25f};
    float out[4] = {9.0f, 9.0f, 9.0f, 9.0f};
    sm::fromFloat(src, sm::SampleType::Float32, out, 4);
    CHECK_EQ(out[0], 0.0f);
    CHECK_EQ(out[1], 1.0f);
    CHECK_EQ(out[2], -1.0f);
    CHECK_EQ(out[3], 0.25f);

    const float inf[2] = {std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()};
    float outInf[2] = {9.0f, 9.0f};
    sm::fromFloat(inf, sm::SampleType::Float32, outInf, 2);
    CHECK_EQ(outInf[0], 0.0f);
    CHECK_EQ(outInf[1], 0.0f);
}

SM_TEST(format_int_output_non_finite_is_zero) {
    // 정수 출력에서도 NaN·Inf는 0으로 본다 (정수 변환의 미정의 동작을 피한다)
    const float src[3] = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                          -std::numeric_limits<float>::infinity()};
    int16_t o16[3] = {1, 1, 1};
    sm::fromFloat(src, sm::SampleType::Int16, o16, 3);
    CHECK_EQ(o16[0], 0);
    CHECK_EQ(o16[1], 0);
    CHECK_EQ(o16[2], 0);

    uint8_t o24[9] = {1, 1, 1, 1, 1, 1, 1, 1, 1};
    sm::fromFloat(src, sm::SampleType::Int24, o24, 3);
    CHECK_EQ(read24(o24), 0u);
    CHECK_EQ(read24(o24 + 3), 0u);
    CHECK_EQ(read24(o24 + 6), 0u);

    int32_t o32[3] = {1, 1, 1};
    sm::fromFloat(src, sm::SampleType::Int32, o32, 3);
    CHECK_EQ(o32[0], 0);
    CHECK_EQ(o32[1], 0);
    CHECK_EQ(o32[2], 0);
}

SM_TEST(format_float_input_copies_and_sanitizes) {
    // Float32 입력은 그대로 복사한다(1을 넘어도 자르지 않는다). NaN·Inf만 0으로 바꾼다.
    const float src[5] = {0.25f, -1.5f, 3.0f, std::numeric_limits<float>::quiet_NaN(),
                          -std::numeric_limits<float>::infinity()};
    float out[5] = {9.0f, 9.0f, 9.0f, 9.0f, 9.0f};
    sm::toFloat(src, sm::SampleType::Float32, out, 5);
    CHECK_EQ(out[0], 0.25f);
    CHECK_EQ(out[1], -1.5f);
    CHECK_EQ(out[2], 3.0f);
    CHECK_EQ(out[3], 0.0f);
    CHECK_EQ(out[4], 0.0f);
}

SM_TEST(format_zero_count_touches_nothing) {
    const int16_t in[1] = {1234};
    float f[1] = {9.0f};
    sm::toFloat(in, sm::SampleType::Int16, f, 0);
    CHECK_EQ(f[0], 9.0f);
    int16_t out[1] = {77};
    sm::fromFloat(f, sm::SampleType::Int16, out, 0);
    CHECK_EQ(out[0], 77);
}

SM_TEST(format_default_masks) {
    CHECK_EQ(sm::defaultChannelMask(1), 0x4u);
    CHECK_EQ(sm::defaultChannelMask(2), 0x3u);
    CHECK_EQ(sm::defaultChannelMask(3), 0x7u);
    CHECK_EQ(sm::defaultChannelMask(4), 0x33u);
    CHECK_EQ(sm::defaultChannelMask(5), 0x37u);
    CHECK_EQ(sm::defaultChannelMask(6), 0x3Fu);
    CHECK_EQ(sm::defaultChannelMask(7), 0x13Fu);
    CHECK_EQ(sm::defaultChannelMask(8), 0x63Fu);
    CHECK_EQ(sm::defaultChannelMask(10), 0x3FFu);
    CHECK_EQ(sm::defaultChannelMask(0), 0u);
    CHECK_EQ(sm::defaultChannelMask(31), 0x7FFFFFFFu);
    CHECK_EQ(sm::defaultChannelMask(32), 0xFFFFFFFFu);
    CHECK_EQ(sm::defaultChannelMask(40), 0xFFFFFFFFu);

    CHECK_EQ(sm::bytesPerFrame(sm::StreamFormat{48000, 8, 0, sm::SampleType::Int24}), 24u);
    CHECK_EQ(sm::bytesPerFrame(sm::StreamFormat{44100, 2, 0, sm::SampleType::Int16}), 4u);
    CHECK_EQ(sm::bytesPerFrame(sm::StreamFormat{48000, 2, 0, sm::SampleType::Float32}), 8u);
    CHECK_EQ(sm::bytesPerFrame(sm::StreamFormat{48000, 6, 0x3F, sm::SampleType::Int32}), 24u);
    CHECK_EQ(sm::bytesPerSample(sm::SampleType::Float32), 4u);
    CHECK_EQ(sm::bytesPerSample(sm::SampleType::Int16), 2u);
    CHECK_EQ(sm::bytesPerSample(sm::SampleType::Int24), 3u);
    CHECK_EQ(sm::bytesPerSample(sm::SampleType::Int32), 4u);

    CHECK_EQ(sm::effectiveChannelMask(sm::StreamFormat{48000, 8, 0, sm::SampleType::Float32}), 0x63Fu);
    CHECK_EQ(sm::effectiveChannelMask(sm::StreamFormat{48000, 8, 0x60Fu, sm::SampleType::Float32}), 0x60Fu);
}
