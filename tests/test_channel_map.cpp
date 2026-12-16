// 입력 -> 출력 채널 행렬(channel_map) 테스트
// 행렬은 [출력][입력] 순서로 적는다. 채널 순서는 mask에서 켜진 비트를 아래부터 센 순서다.
//   0x3   스테레오 : FL FR
//   0x3F  5.1      : FL FR FC LFE BL BR
//   0x60F 5.1(옆)  : FL FR FC LFE SL SR
//   0x63F 7.1      : FL FR FC LFE BL BR SL SR
//   0x13F 6.1      : FL FR FC LFE BL BR BC
// 다운믹스로 한 출력의 |이득| 합이 1을 넘는 행렬은 규칙대로 적은 행렬에 scaled(..., kDownmix)를 씌워 적는다.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include "core/audio_format.h"
#include "core/channel_map.h"
#include "test_framework.h"

namespace {

// 계획서의 ".7071"은 0.70710678(1/√2, -3dB)을 줄여 쓴 것이다.
// 0.7071을 그대로 쓰면 channel_map_process_mixes의 기대값이 약 5e-6 달라져 허용 오차 1e-6을 넘는다.
constexpr double kH = 0.70710678;
constexpr double kTol = 1e-6;
// 출력 한 채널의 |이득| 합이 1을 넘으면(다운믹스로 소리가 더해지면) 행렬 전체에 곱하는 값 (-3dB)
constexpr double kDownmix = 0.70710678;

using Matrix = std::vector<std::vector<double>>;  // want[출력][입력]

// 행렬의 모든 칸에 s를 곱한다
Matrix scaled(Matrix m, double s) {
    for (std::vector<double>& row : m) {
        for (double& v : row) v *= s;
    }
    return m;
}

// 이득 행렬 전체를 기대값과 비교한다. 다른 칸은 stderr에 적고 false를 돌려준다.
bool matrixIs(const sm::ChannelMapper& m, const Matrix& want) {
    const size_t outN = m.outChannels();
    const size_t inN = m.inChannels();
    if (want.size() != outN) {
        std::fprintf(stderr, "    outChannels %u, expected %u\n", static_cast<unsigned>(outN),
                     static_cast<unsigned>(want.size()));
        return false;
    }
    bool ok = true;
    for (size_t o = 0; o < outN; ++o) {
        if (want[o].size() != inN) {
            std::fprintf(stderr, "    row %u: inChannels %u, expected %u\n", static_cast<unsigned>(o),
                         static_cast<unsigned>(inN), static_cast<unsigned>(want[o].size()));
            return false;
        }
        for (size_t i = 0; i < inN; ++i) {
            const double got = static_cast<double>(m.gain(static_cast<uint16_t>(o), static_cast<uint16_t>(i)));
            if (!(std::fabs(got - want[o][i]) <= kTol)) {
                std::fprintf(stderr, "    gain(out %u, in %u) = %.9f, expected %.9f\n", static_cast<unsigned>(o),
                             static_cast<unsigned>(i), got, want[o][i]);
                ok = false;
            }
        }
    }
    return ok;
}

// 두 매퍼의 행렬이 칸마다 정확히 같은지 본다
bool sameMatrix(const sm::ChannelMapper& a, const sm::ChannelMapper& b) {
    if (a.inChannels() != b.inChannels() || a.outChannels() != b.outChannels()) return false;
    const size_t outN = a.outChannels();
    const size_t inN = a.inChannels();
    for (size_t o = 0; o < outN; ++o) {
        for (size_t i = 0; i < inN; ++i) {
            const uint16_t oc = static_cast<uint16_t>(o);
            const uint16_t ic = static_cast<uint16_t>(i);
            if (!(a.gain(oc, ic) == b.gain(oc, ic))) return false;
        }
    }
    return true;
}

// 표본 배열이 기대값과 tol 안에서 같은지 본다. 다른 표본은 stderr에 적는다.
bool samplesAre(const float* got, const std::vector<double>& want, double tol) {
    bool ok = true;
    for (size_t k = 0; k < want.size(); ++k) {
        const double g = static_cast<double>(got[k]);
        if (!(std::fabs(g - want[k]) <= tol)) {
            std::fprintf(stderr, "    sample %u = %.9f, expected %.9f\n", static_cast<unsigned>(k), g, want[k]);
            ok = false;
        }
    }
    return ok;
}

}  // namespace

SM_TEST(channel_map_identity_stereo) {
    sm::ChannelMapper m;
    m.configure(2, 0x3u, 2, 0x3u);
    CHECK(m.isIdentity());
    CHECK_EQ(static_cast<int>(m.inChannels()), 2);
    CHECK_EQ(static_cast<int>(m.outChannels()), 2);
    CHECK(matrixIs(m, {{1, 0}, {0, 1}}));

    // 그대로 복사한다 (1을 넘는 값도 자르지 않는다. 클리핑은 출력 변환 몫)
    const float in[8] = {0.1f, -0.2f, 0.3f, -0.4f, 1.5f, -1.5f, 0.0f, 0.75f};
    float out[9] = {9.0f, 9.0f, 9.0f, 9.0f, 9.0f, 9.0f, 9.0f, 9.0f, 9.0f};
    m.process(in, out, 4);
    bool copied = true;
    for (size_t k = 0; k < 8; ++k) copied = copied && out[k] == in[k];
    CHECK(copied);
    CHECK_EQ(out[8], 9.0f);  // frames x channels 밖은 건드리지 않는다

    // mask 0은 기본 배치(스테레오는 0x3)라서 역시 identity
    sm::ChannelMapper d;
    d.configure(2, 0, 2, 0);
    CHECK(d.isIdentity());
    // 채널 수보다 많이 켜진 비트는 무시한다: 2채널 0x3F의 위치도 FL FR
    d.configure(2, 0x3Fu, 2, 0x3u);
    CHECK(d.isIdentity());
    // 7.1끼리도 identity (mask 0 = 0x63F)
    d.configure(8, 0, 8, 0x63Fu);
    CHECK(d.isIdentity());
}

SM_TEST(channel_map_mono_to_stereo) {
    sm::ChannelMapper m;
    m.configure(1, 0, 2, 0);
    CHECK(!m.isIdentity());
    CHECK_EQ(m.gain(0, 0), 1.0f);
    CHECK_EQ(m.gain(1, 0), 1.0f);

    const float in[3] = {0.5f, -0.25f, 1.0f};
    float out[6] = {9.0f, 9.0f, 9.0f, 9.0f, 9.0f, 9.0f};
    m.process(in, out, 3);
    CHECK(samplesAre(out, {0.5, 0.5, -0.25, -0.25, 1.0, 1.0}, 0.0));
}

SM_TEST(channel_map_stereo_to_mono) {
    sm::ChannelMapper m;
    m.configure(2, 0, 1, 0);
    CHECK(!m.isIdentity());
    CHECK_EQ(m.gain(0, 0), 0.5f);
    CHECK_EQ(m.gain(0, 1), 0.5f);

    const float in[4] = {0.4f, 0.2f, -1.0f, 1.0f};
    float out[2] = {9.0f, 9.0f};
    m.process(in, out, 2);
    CHECK(samplesAre(out, {0.3, 0.0}, kTol));
}

SM_TEST(channel_map_51_to_stereo) {
    sm::ChannelMapper m;
    m.configure(6, 0x3Fu, 2, 0x3u);
    CHECK(!m.isIdentity());
    // FL = FL + FC·0.7071 + BL·0.7071, FR = FR + FC·0.7071 + BR·0.7071. LFE는 버린다.
    // 한 출력의 합이 2.414라서 행렬 전체를 -3dB 줄인다
    CHECK(matrixIs(m, scaled({
                                 {1, 0, kH, 0, kH, 0},
                                 {0, 1, kH, 0, 0, kH},
                             },
                             kDownmix)));
}

SM_TEST(channel_map_71_to_stereo) {
    // 7.1 가상 서라운드 헤드셋 -> 2채널 캡쳐보드
    sm::ChannelMapper m;
    m.configure(8, 0x63Fu, 2, 0x3u);
    CHECK(!m.isIdentity());
    // FL = FL + (FC + BL + SL)·0.7071, FR = FR + (FC + BR + SR)·0.7071. LFE는 0.
    // 한 출력의 합이 3.121이라서 행렬 전체를 -3dB 줄인다
    CHECK(matrixIs(m, scaled({
                                 {1, 0, kH, 0, kH, 0, kH, 0},
                                 {0, 1, kH, 0, 0, kH, 0, kH},
                             },
                             kDownmix)));
    CHECK_EQ(m.gain(0, 3), 0.0f);
    CHECK_EQ(m.gain(1, 3), 0.0f);

    // 옆 채널에만 있는 소리도 같은 쪽에서 들린다. LFE는 섞이지 않는다
    const float in[8] = {0.0f, 0.0f, 0.0f, 0.8f, 0.0f, 0.0f, 0.5f, -0.25f};
    float out[2] = {9.0f, 9.0f};
    m.process(in, out, 1);
    CHECK(samplesAre(out, {0.5 * kH * kDownmix, -0.25 * kH * kDownmix}, kTol));
}

SM_TEST(channel_map_stereo_to_71) {
    sm::ChannelMapper m;
    m.configure(2, 0x3u, 8, 0x63Fu);
    CHECK(!m.isIdentity());
    // 업믹스는 하지 않는다: FL->FL, FR->FR만 1이고 나머지는 모두 0
    CHECK(matrixIs(m, {{1, 0}, {0, 1}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}}));

    // 받을 것이 없는 채널도 0으로 덮어쓴다 (출력 버퍼에 남은 값이 새지 않는다)
    const float in[4] = {0.25f, -0.5f, 0.75f, -1.0f};
    float out[17];
    for (float& v : out) v = 9.0f;
    m.process(in, out, 2);
    CHECK(samplesAre(out, {0.25, -0.5, 0, 0, 0, 0, 0, 0, 0.75, -1.0, 0, 0, 0, 0, 0, 0}, 0.0));
    CHECK_EQ(out[16], 9.0f);
}

SM_TEST(channel_map_51_to_51side) {
    sm::ChannelMapper m;
    m.configure(6, 0x3Fu, 6, 0x60Fu);
    // 위치가 달라서 identity는 아니다 (BL BR -> SL SR)
    CHECK(!m.isIdentity());
    CHECK_EQ(m.gain(4, 4), 1.0f);  // BL -> SL
    CHECK_EQ(m.gain(5, 5), 1.0f);  // BR -> SR
    CHECK(matrixIs(m, {
                          {1, 0, 0, 0, 0, 0},
                          {0, 1, 0, 0, 0, 0},
                          {0, 0, 1, 0, 0, 0},
                          {0, 0, 0, 1, 0, 0},  // 출력에 LFE가 있으니 그대로
                          {0, 0, 0, 0, 1, 0},
                          {0, 0, 0, 0, 0, 1},
                      }));

    // 반대 방향(SL SR -> BL BR)도 1.0
    m.configure(6, 0x60Fu, 6, 0x3Fu);
    CHECK(!m.isIdentity());
    CHECK_EQ(m.gain(4, 4), 1.0f);  // SL -> BL
    CHECK_EQ(m.gain(5, 5), 1.0f);  // SR -> BR
}

SM_TEST(channel_map_unassigned_channels) {
    sm::ChannelMapper m;
    // 4채널에 mask 0x3: 채널 2·3은 위치 없음. 같은 번호의 출력도 위치 없음이면 1.0
    m.configure(4, 0x3u, 4, 0x3u);
    CHECK_EQ(m.gain(2, 2), 1.0f);
    CHECK_EQ(m.gain(3, 3), 1.0f);
    CHECK(matrixIs(m, {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}));

    // 같은 번호의 출력이 위치 있는 채널(FC)이면 버린다. 출력: FL FR FC (위치 없음)
    m.configure(4, 0x3u, 4, 0x7u);
    CHECK(!m.isIdentity());
    CHECK(matrixIs(m, {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 1}}));

    // 같은 번호의 출력이 없어도 버린다. 출력: FL FR (위치 없음)
    m.configure(4, 0x3u, 3, 0x3u);
    CHECK(matrixIs(m, {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}));

    // 위치 있는 입력(FC)은 위치 없는 출력으로 가지 않는다. 입력: FL FR FC (위치 없음)
    // FL 합이 1.707이라 전체(위치 없는 채널끼리의 1.0 포함)를 -3dB 줄인다
    m.configure(4, 0x7u, 4, 0x3u);
    CHECK(!m.isIdentity());
    CHECK(matrixIs(m, scaled({{1, 0, kH, 0}, {0, 1, kH, 0}, {0, 0, 0, 0}, {0, 0, 0, 1}}, kDownmix)));
}

SM_TEST(channel_map_process_mixes) {
    sm::ChannelMapper m;
    m.configure(6, 0x3Fu, 2, 0x3u);
    // 프레임 2개, 각각 FL FR FC LFE BL BR. 다운믹스라 결과 전체가 -3dB
    const float in[12] = {0.1f, 0.2f, 0.4f, 0.9f, 0.3f, 0.5f, -0.2f, 0.05f, -0.1f, -0.9f, 0.6f, -0.3f};
    float out[5] = {9.0f, 9.0f, 9.0f, 9.0f, 9.0f};
    m.process(in, out, 2);
    CHECK_NEAR(out[0], (0.1 + 0.4 * kH + 0.3 * kH) * kDownmix, 1e-6);
    CHECK_NEAR(out[1], (0.2 + 0.4 * kH + 0.5 * kH) * kDownmix, 1e-6);
    CHECK_NEAR(out[2], (-0.2 - 0.1 * kH + 0.6 * kH) * kDownmix, 1e-6);
    CHECK_NEAR(out[3], (0.05 - 0.1 * kH - 0.3 * kH) * kDownmix, 1e-6);
    CHECK_EQ(out[4], 9.0f);
}

SM_TEST(channel_map_max_row_gain) {
    // 출력 행마다 |이득| 합의 최댓값 (-3dB를 곱한 뒤). 파이프라인은 이 값이 1을 넘을 때만 리미터를 건다
    sm::ChannelMapper m;
    m.configure(6, 0x3Fu, 2, 0x3u);
    CHECK_NEAR(m.maxRowGain(), (1.0 + 2.0 * kH) * kDownmix, 1e-6);  // 2.414 x 0.7071 = 1.707
    m.configure(8, 0x63Fu, 2, 0x3u);
    CHECK_NEAR(m.maxRowGain(), (1.0 + 3.0 * kH) * kDownmix, 1e-6);  // 3.121 x 0.7071 = 2.207
    m.configure(8, 0x63Fu, 6, 0x3Fu);
    CHECK_NEAR(m.maxRowGain(), 2.0 * kDownmix, 1e-6);  // BL + SL -> BL
    // identity는 그대로 1
    m.configure(2, 0x3u, 2, 0x3u);
    CHECK(m.isIdentity());
    CHECK_EQ(m.maxRowGain(), 1.0f);
    m.configure(8, 0, 8, 0);
    CHECK_EQ(m.maxRowGain(), 1.0f);

    // 합이 1을 넘지 않으면(업믹스, 모노로 평균, 자리만 바꿈) 줄이지 않는다
    m.configure(1, 0, 2, 0);
    CHECK_NEAR(m.maxRowGain(), 1.0, 1e-6);
    CHECK_EQ(m.gain(0, 0), 1.0f);
    m.configure(2, 0x3u, 8, 0x63Fu);
    CHECK_NEAR(m.maxRowGain(), 1.0, 1e-6);
    CHECK_EQ(m.gain(0, 0), 1.0f);
    m.configure(2, 0, 1, 0);
    CHECK_NEAR(m.maxRowGain(), 1.0, 1e-6);
    CHECK_EQ(m.gain(0, 0), 0.5f);
    m.configure(8, 0x63Fu, 1, 0);  // 1/7씩 7개: float로 더해도 1 + 1e-6을 넘지 않는다
    CHECK_NEAR(m.maxRowGain(), 1.0, 1e-6);
    CHECK_NEAR(m.gain(0, 0), 1.0 / 7.0, 1e-7);
    m.configure(6, 0x3Fu, 6, 0x60Fu);
    CHECK_NEAR(m.maxRowGain(), 1.0, 1e-6);
    CHECK_EQ(m.gain(4, 4), 1.0f);

    // 섞을 것이 없으면 0 (설정 전, 입력 0채널, 출력 0채널)
    sm::ChannelMapper fresh;
    CHECK_EQ(fresh.maxRowGain(), 0.0f);
    m.configure(0, 0, 2, 0);
    CHECK_EQ(m.maxRowGain(), 0.0f);
    m.configure(2, 0, 0, 0);
    CHECK_EQ(m.maxRowGain(), 0.0f);
}

// ---- 계획서 목록 밖의 보강 테스트 ----

SM_TEST(channel_map_mask_zero_uses_default) {
    sm::ChannelMapper a;
    sm::ChannelMapper b;
    a.configure(6, 0, 2, 0);
    b.configure(6, 0x3Fu, 2, 0x3u);
    CHECK(sameMatrix(a, b));
    a.configure(8, 0, 6, 0);
    b.configure(8, 0x63Fu, 6, 0x3Fu);
    CHECK(sameMatrix(a, b));
    a.configure(1, 0, 8, 0);
    b.configure(1, sm::kSpeakerFC, 8, 0x63Fu);
    CHECK(sameMatrix(a, b));
}

SM_TEST(channel_map_mono_input_rules) {
    sm::ChannelMapper m;
    // 출력에 FL·FR이 있으면 둘 다 1.0 (FC가 있어도)
    m.configure(1, 0, 6, 0x3Fu);
    CHECK(matrixIs(m, {{1}, {1}, {0}, {0}, {0}, {0}}));
    // FL·FR이 없으면 FC에 1.0. 출력: FC LFE
    m.configure(1, 0, 2, 0xCu);
    CHECK(matrixIs(m, {{1}, {0}}));
    // FC도 없으면 출력 0번에 1.0. 출력: BL BR
    m.configure(1, 0, 2, 0x30u);
    CHECK(matrixIs(m, {{1}, {0}}));
    // 입력 위치와 상관없이 1채널이면 이 규칙을 쓴다 (LFE 하나짜리도)
    m.configure(1, sm::kSpeakerLFE, 2, 0x3u);
    CHECK(matrixIs(m, {{1}, {1}}));
    // 모노끼리 위치가 같으면 identity
    m.configure(1, 0, 1, 0);
    CHECK(m.isIdentity());
    CHECK(matrixIs(m, {{1}}));
    // 모노끼리 위치가 달라도 그대로 보낸다 (FL -> FC)
    m.configure(1, sm::kSpeakerFL, 1, 0);
    CHECK(!m.isIdentity());
    CHECK(matrixIs(m, {{1}}));
}

SM_TEST(channel_map_downmix_to_mono) {
    sm::ChannelMapper m;
    // LFE를 뺀 입력 K개를 1/K씩
    m.configure(6, 0x3Fu, 1, 0);
    CHECK(matrixIs(m, {{0.2, 0.2, 0.2, 0, 0.2, 0.2}}));
    const double s = 1.0 / 7.0;
    m.configure(8, 0x63Fu, 1, 0);
    CHECK(matrixIs(m, {{s, s, s, 0, s, s, s, s}}));
    // 위치 없는 채널도 LFE가 아니므로 함께 섞는다
    const double t = 1.0 / 3.0;
    m.configure(3, 0x3u, 1, 0);
    CHECK(matrixIs(m, {{t, t, t}}));
    // 출력 1채널의 위치는 상관없다
    m.configure(2, 0x3u, 1, sm::kSpeakerFL);
    CHECK(matrixIs(m, {{0.5, 0.5}}));

    // 5.1 한 프레임 -> (FL + FR + FC + BL + BR) / 5
    m.configure(6, 0x3Fu, 1, 0);
    const float in[6] = {0.5f, 0.25f, -0.5f, 1.0f, 0.75f, 0.0f};
    float out[1] = {9.0f};
    m.process(in, out, 1);
    CHECK_NEAR(out[0], (0.5 + 0.25 - 0.5 + 0.75 + 0.0) / 5.0, kTol);
}

SM_TEST(channel_map_71_to_51) {
    sm::ChannelMapper m;
    // 7.1 -> 5.1(뒤): BL BR은 그대로, SL->BL, SR->BR 1.0. BL 합이 2라서 전체를 -3dB 줄인다
    m.configure(8, 0x63Fu, 6, 0x3Fu);
    CHECK(matrixIs(m, scaled({
                                 {1, 0, 0, 0, 0, 0, 0, 0},
                                 {0, 1, 0, 0, 0, 0, 0, 0},
                                 {0, 0, 1, 0, 0, 0, 0, 0},
                                 {0, 0, 0, 1, 0, 0, 0, 0},
                                 {0, 0, 0, 0, 1, 0, 1, 0},
                                 {0, 0, 0, 0, 0, 1, 0, 1},
                             },
                             kDownmix)));
    // 7.1 -> 5.1(옆): SL SR은 그대로, BL->SL, BR->SR 1.0. 역시 -3dB
    m.configure(8, 0x63Fu, 6, 0x60Fu);
    CHECK(matrixIs(m, scaled({
                                 {1, 0, 0, 0, 0, 0, 0, 0},
                                 {0, 1, 0, 0, 0, 0, 0, 0},
                                 {0, 0, 1, 0, 0, 0, 0, 0},
                                 {0, 0, 0, 1, 0, 0, 0, 0},
                                 {0, 0, 0, 0, 1, 0, 1, 0},
                                 {0, 0, 0, 0, 0, 1, 0, 1},
                             },
                             kDownmix)));
    // 5.1 -> 7.1: 같은 위치로만 보내고 SL SR은 비워 둔다 (업믹스 안 함)
    m.configure(6, 0x3Fu, 8, 0x63Fu);
    CHECK(matrixIs(m, {
                          {1, 0, 0, 0, 0, 0},
                          {0, 1, 0, 0, 0, 0},
                          {0, 0, 1, 0, 0, 0},
                          {0, 0, 0, 1, 0, 0},
                          {0, 0, 0, 0, 1, 0},
                          {0, 0, 0, 0, 0, 1},
                          {0, 0, 0, 0, 0, 0},
                          {0, 0, 0, 0, 0, 0},
                      }));
}

SM_TEST(channel_map_back_center_fallbacks) {
    sm::ChannelMapper m;
    // 6.1 기본 배치(0x13F): FL FR FC LFE BL BR BC
    // 출력에 BL·BR이 있으면 BC는 BL·BR에 각 0.7071. BL 합이 1.707이라 전체를 -3dB 줄인다
    m.configure(7, 0, 8, 0x63Fu);
    CHECK(matrixIs(m, scaled({
                                 {1, 0, 0, 0, 0, 0, 0},
                                 {0, 1, 0, 0, 0, 0, 0},
                                 {0, 0, 1, 0, 0, 0, 0},
                                 {0, 0, 0, 1, 0, 0, 0},
                                 {0, 0, 0, 0, 1, 0, kH},
                                 {0, 0, 0, 0, 0, 1, kH},
                                 {0, 0, 0, 0, 0, 0, 0},
                                 {0, 0, 0, 0, 0, 0, 0},
                             },
                             kDownmix)));
    // BL·BR이 없고 SL·SR이 있으면 SL·SR에 각 0.7071 (BL->SL, BR->SR도 함께). 역시 -3dB
    m.configure(7, 0, 6, 0x60Fu);
    CHECK(matrixIs(m, scaled({
                                 {1, 0, 0, 0, 0, 0, 0},
                                 {0, 1, 0, 0, 0, 0, 0},
                                 {0, 0, 1, 0, 0, 0, 0},
                                 {0, 0, 0, 1, 0, 0, 0},
                                 {0, 0, 0, 0, 1, 0, kH},
                                 {0, 0, 0, 0, 0, 1, kH},
                             },
                             kDownmix)));
    // 둘 다 없으면 FL·FR에 각 0.5. 역시 -3dB
    m.configure(7, 0, 2, 0x3u);
    CHECK(matrixIs(m, scaled({
                                 {1, 0, kH, 0, kH, 0, 0.5},
                                 {0, 1, kH, 0, 0, kH, 0.5},
                             },
                             kDownmix)));
}

SM_TEST(channel_map_wide_and_top_to_stereo) {
    // 채널 순서: FL FR FLC FRC TC TFL TFC TFR TBL TBC TBR
    const uint32_t mask = sm::kSpeakerFL | sm::kSpeakerFR | sm::kSpeakerFLC | sm::kSpeakerFRC | sm::kSpeakerTC |
                          sm::kSpeakerTFL | sm::kSpeakerTFC | sm::kSpeakerTFR | sm::kSpeakerTBL | sm::kSpeakerTBC |
                          sm::kSpeakerTBR;
    sm::ChannelMapper m;
    m.configure(11, mask, 2, 0x3u);
    // 합이 1을 넘는 다운믹스라 -3dB (줄인 뒤에도 합은 4.18. 남는 피크는 파이프라인 리미터 몫)
    CHECK(matrixIs(m, scaled({
                                 {1, 0, 1, 0, 0.5, kH, 0.5, 0, kH, 0.5, 0},
                                 {0, 1, 0, 1, 0.5, 0, 0.5, kH, 0, 0.5, kH},
                             },
                             kDownmix)));
}

SM_TEST(channel_map_many_channels_default_mask) {
    // 9채널 이상은 하위 n비트: 10채널 0x3FF = FL FR FC LFE BL BR FLC FRC BC SL
    sm::ChannelMapper m;
    m.configure(10, 0, 2, 0);
    CHECK(matrixIs(m, scaled({
                                 {1, 0, kH, 0, kH, 0, 1, 0, 0.5, kH},
                                 {0, 1, kH, 0, 0, kH, 0, 1, 0.5, 0},
                             },
                             kDownmix)));
}

SM_TEST(channel_map_missing_targets_are_dropped) {
    sm::ChannelMapper m;
    // 대상 채널이 출력에 없으면 그 항목은 버린다
    // 7.1 -> FC LFE: 앞·뒤·옆 채널은 갈 곳이 없다 (합이 1이라 줄이지 않는다)
    m.configure(8, 0x63Fu, 2, 0xCu);
    CHECK(matrixIs(m, {
                          {0, 0, 1, 0, 0, 0, 0, 0},
                          {0, 0, 0, 1, 0, 0, 0, 0},
                      }));
    // 5.1 -> BL BR: FC는 FL·FR이 없어 출력 0번(BL)에 1.0. FL FR LFE는 버린다. BL 합이 2라 -3dB
    m.configure(6, 0x3Fu, 2, 0x30u);
    CHECK(matrixIs(m, scaled({
                                 {0, 0, 1, 0, 1, 0},
                                 {0, 0, 0, 0, 0, 1},
                             },
                             kDownmix)));
}

SM_TEST(channel_map_partial_pairs) {
    // FL·FR, BL·BR, SL·SR은 둘 다 출력에 있을 때만 쌍으로 쓴다
    // (계획서의 'FL·FR이 있으면', 'FL·FR이 없으면', 'BL·BR ... 없으면'을 쌍 단위로 읽은 것)
    sm::ChannelMapper m;
    // 모노 -> FL FC: FR이 없어 FC에 1.0
    m.configure(1, 0, 2, 0x5u);
    CHECK(matrixIs(m, {{0}, {1}}));
    // 5.1 -> FL BL: FC는 FL·FR 쌍이 없어 출력 0번(FL)에 1.0. FR과 BR은 갈 곳이 없어 버린다. FL 합이 2라 -3dB
    m.configure(6, 0x3Fu, 2, 0x11u);
    CHECK(matrixIs(m, scaled({
                                 {1, 0, 1, 0, 0, 0},
                                 {0, 0, 0, 0, 1, 0},
                             },
                             kDownmix)));
    // 6.1 -> FL FR BL SL SR (0x613): BC는 BL·BR 쌍이 없어 SL·SR에 각 0.7071. BR은 SR로. FL 합이 1.707이라 -3dB
    m.configure(7, 0, 5, 0x613u);
    CHECK(matrixIs(m, scaled({
                                 {1, 0, kH, 0, 0, 0, 0},
                                 {0, 1, kH, 0, 0, 0, 0},
                                 {0, 0, 0, 0, 1, 0, 0},
                                 {0, 0, 0, 0, 0, 0, kH},
                                 {0, 0, 0, 0, 0, 1, kH},
                             },
                             kDownmix)));
}

SM_TEST(channel_map_dropped_channel_does_not_leak) {
    // 0인 칸(버린 채널)은 계산에 넣지 않는다. 그 채널이 NaN이어도 다른 출력이 깨지지 않는다
    sm::ChannelMapper m;
    m.configure(6, 0x3Fu, 2, 0x3u);
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float in[6] = {0.1f, 0.2f, 0.0f, qnan, 0.0f, 0.0f};
    float out[2] = {9.0f, 9.0f};
    m.process(in, out, 1);
    CHECK_NEAR(out[0], 0.1 * kDownmix, 1e-7);  // NaN이면 비교가 거짓이라 여기서 걸린다
    CHECK_NEAR(out[1], 0.2 * kDownmix, 1e-7);
}

SM_TEST(channel_map_reconfigure_and_bounds) {
    sm::ChannelMapper m;
    // 설정 전에는 채널 0개, 이득은 모두 0
    CHECK_EQ(static_cast<int>(m.inChannels()), 0);
    CHECK_EQ(static_cast<int>(m.outChannels()), 0);
    CHECK(!m.isIdentity());
    CHECK_EQ(m.gain(0, 0), 0.0f);

    m.configure(6, 0x3Fu, 2, 0x3u);
    // 범위 밖은 0
    CHECK_EQ(m.gain(2, 0), 0.0f);
    CHECK_EQ(m.gain(0, 6), 0.0f);
    const uint16_t big = std::numeric_limits<uint16_t>::max();
    CHECK_EQ(m.gain(big, big), 0.0f);

    // 다시 설정하면 이전 행렬이 남지 않는다
    m.configure(2, 0x3u, 2, 0x3u);
    CHECK(m.isIdentity());
    CHECK(matrixIs(m, {{1, 0}, {0, 1}}));
    m.configure(2, 0x3u, 1, 0);
    CHECK(!m.isIdentity());
    CHECK(matrixIs(m, {{0.5, 0.5}}));

    // 입력 0채널이면 출력은 무음으로 채운다
    m.configure(0, 0, 2, 0);
    CHECK(!m.isIdentity());
    const float src[2] = {0.5f, 0.5f};
    float out[7] = {9.0f, 9.0f, 9.0f, 9.0f, 9.0f, 9.0f, 9.0f};
    m.process(src, out, 3);
    CHECK(samplesAre(out, {0, 0, 0, 0, 0, 0}, 0.0));
    CHECK_EQ(out[6], 9.0f);
    // 출력 0채널이면 아무것도 쓰지 않는다
    m.configure(2, 0, 0, 0);
    out[0] = 9.0f;
    m.process(src, out, 1);
    CHECK_EQ(out[0], 9.0f);
}
