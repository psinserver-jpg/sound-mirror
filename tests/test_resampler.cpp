// 스트리밍 리샘플러(StreamResampler) 테스트 (계획서 Task 4)
// 사인 신호의 SNR은 test_signal.h의 fitSine(0.01Hz 격자 -> 황금분할 정밀 주파수 탐색)으로 잰다.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <sstream>
#include <vector>

#include "core/lag_guard.h"
#include "core/resampler.h"
#include "test_framework.h"
#include "test_signal.h"

using sm::ResamplerConfig;
using sm::StreamResampler;

// a >= b 인지 검사하고, 아니면 두 값을 보여 준다
#define CHECK_AT_LEAST(a, b)                                                             \
    do {                                                                                 \
        const double sm_al_a_ = static_cast<double>(a);                                  \
        const double sm_al_b_ = static_cast<double>(b);                                  \
        if (!(sm_al_a_ >= sm_al_b_)) {                                                   \
            std::ostringstream sm_al_os_;                                                \
            sm_al_os_.precision(10);                                                     \
            sm_al_os_ << "CHECK_AT_LEAST(" #a ", " #b ") : " << sm_al_a_ << " < "       \
                      << sm_al_b_;                                                       \
            ::sm_test::reportFailure(__FILE__, __LINE__, sm_al_os_.str());               \
        }                                                                                \
    } while (0)

namespace {

constexpr double kMinSnrDb = 75.0;  // 계획서 기준

ResamplerConfig makeConfig(double inRate, double outRate, uint16_t channels) {
    ResamplerConfig cfg;
    cfg.channels = channels;
    cfg.inRate = inRate;
    cfg.outRate = outRate;
    return cfg;
}

// 결정적 의사난수 (xorshift32)
struct Rng {
    uint32_t state;
    uint32_t next() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
    // [lo, hi] 범위의 정수
    size_t range(size_t lo, size_t hi) { return lo + static_cast<size_t>(next()) % (hi - lo + 1); }
};

// 나온 출력을 out 뒤에 붙인다
void append(std::vector<float>& out, const std::vector<float>& tmp, size_t frames, size_t nch) {
    out.insert(out.end(), tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(frames * nch));
}

// 입력 전체를 chunk 프레임씩 push하고, 그때마다 나올 수 있는 출력을 모두 pull한다.
std::vector<float> runStream(StreamResampler& rs, const std::vector<float>& in, size_t chunk) {
    const size_t nch = rs.channels();
    const size_t total = in.size() / nch;
    const size_t block = 1024;
    std::vector<float> out;
    out.reserve(2 * in.size() + block * nch);
    std::vector<float> tmp(block * nch);
    size_t done = 0;
    while (done < total) {
        const size_t n = std::min(chunk, total - done);
        const size_t stored = rs.push(in.data() + done * nch, n);
        done += stored;
        size_t got = 0;
        do {
            got = rs.pull(tmp.data(), block);
            append(out, tmp, got, nch);
        } while (got == block);
        if (stored == 0) break;  // 더 넣을 수 없으면 멈춘다 (무한 반복 방지)
    }
    return out;
}

// 스테레오 사인(진폭 0.5) 2초를 inRate -> outRate로 흘리고, 출력 0.5초 뒤 1초 구간을 맞춘다.
struct SnrResult {
    SineFit left;
    SineFit right;
};

SnrResult measureSine(double inRate, double outRate, double adjust, double toneHz = 1000.0) {
    StreamResampler rs;
    rs.configure(makeConfig(inRate, outRate, 2));
    rs.setRatioAdjust(adjust);
    const std::vector<float> in = makeSine(toneHz, inRate, static_cast<size_t>(2.0 * inRate), 2, 0.5f);
    const std::vector<float> out = runStream(rs, in, 480);
    SnrResult r;
    r.left.snrDb = -400.0;
    r.right.snrDb = -400.0;
    const size_t skip = static_cast<size_t>(0.5 * outRate);
    const size_t len = static_cast<size_t>(outRate);
    CHECK(out.size() / 2 >= skip + len);
    if (out.size() / 2 < skip + len) return r;
    // 출력 주파수 = toneHz x (1 + adjust): 입력을 (1 + adjust)배 빨리 읽기 때문
    const double expectHz = toneHz * (1.0 + adjust);
    r.left = fitSine(out.data() + skip * 2, len, 2, 0, expectHz, outRate);
    r.right = fitSine(out.data() + skip * 2, len, 2, 1, expectHz, outRate);
    return r;
}

// 사인 톤을 cfg(스테레오)로 흘린 뒤 출력 0.5초 뒤 1초 구간의 RMS / 입력 RMS (dB)
double passGainDb(const ResamplerConfig& cfg, double toneHz) {
    StreamResampler rs;
    rs.configure(cfg);
    const std::vector<float> in = makeSine(toneHz, cfg.inRate, static_cast<size_t>(2.0 * cfg.inRate), 2, 0.5f);
    const std::vector<float> out = runStream(rs, in, 480);
    const size_t skip = static_cast<size_t>(0.5 * cfg.outRate);
    const size_t len = static_cast<size_t>(cfg.outRate);
    CHECK(out.size() / 2 >= skip + len);
    if (out.size() / 2 < skip + len) return 0.0;
    const double level = rms(out.data() + skip * 2, len, 2, 0);
    return 20.0 * std::log10(std::max(level, 1e-30) / (0.5 / std::sqrt(2.0)));
}

// 기본 설정(taps 64)으로 사인 톤을 inRate -> outRate로 흘린 뒤의 이득 (dB)
double passGainDb(double inRate, double outRate, double toneHz) {
    return passGainDb(makeConfig(inRate, outRate, 2), toneHz);
}

// 엔진·파이프라인과 같은 리샘플러 설정: 탭 수는 세션마다 resamplerTapsFor(inRate, outRate)로 정하고,
// 나머지(cutoff 0.91, Kaiser beta 8.6, 위상 512)는 MirrorPipeline::configure처럼 기본값을 쓴다
ResamplerConfig sessionConfig(double inRate, double outRate) {
    ResamplerConfig cfg = makeConfig(inRate, outRate, 2);
    cfg.taps = sm::resamplerTapsFor(inRate, outRate);
    return cfg;
}

void checkSnrResult(const SnrResult& r, double expectHz) {
    CHECK_AT_LEAST(r.left.snrDb, kMinSnrDb);
    CHECK_AT_LEAST(r.right.snrDb, kMinSnrDb);
    CHECK_NEAR(r.left.freq, expectHz, 1e-4);
    CHECK_NEAR(r.right.freq, expectHz, 1e-4);
    CHECK_NEAR(r.left.amplitude, 0.5, 1e-3);
    CHECK_NEAR(r.right.amplitude, 0.5, 1e-3);
}

}  // namespace

// ---------------------------------------------------------------------------
// 계획서 Step 1 테스트
// ---------------------------------------------------------------------------

SM_TEST(resampler_dc_gain_is_one) {
    const double rates[3][2] = {{48000.0, 48000.0}, {44100.0, 48000.0}, {48000.0, 44100.0}};
    for (const auto& rate : rates) {
        StreamResampler rs;
        rs.configure(makeConfig(rate[0], rate[1], 2));
        const std::vector<float> in(9600 * 2, 0.5f);
        const std::vector<float> out = runStream(rs, in, 480);
        const size_t frames = out.size() / 2;
        const size_t edge = static_cast<size_t>(2 * rs.filterDelayFrames());  // taps 프레임
        CHECK(frames > 2 * edge + 8000);
        double worst = 0.0;
        for (size_t n = edge; n + edge < frames; ++n) {
            for (size_t c = 0; c < 2; ++c) {
                worst = std::max(worst, std::fabs(static_cast<double>(out[n * 2 + c]) - 0.5));
            }
        }
        CHECK_NEAR(worst, 0.0, 1e-4);
    }
}

SM_TEST(resampler_sine_snr_same_rate_with_adjust) {
    const SnrResult r = measureSine(48000.0, 48000.0, 1e-4);
    checkSnrResult(r, 1000.0 * (1.0 + 1e-4));
}

SM_TEST(resampler_sine_snr_44k_to_48k) {
    const SnrResult r = measureSine(44100.0, 48000.0, 0.0);
    checkSnrResult(r, 1000.0);
}

SM_TEST(resampler_sine_snr_48k_to_44k) {
    const SnrResult r = measureSine(48000.0, 44100.0, 0.0);
    checkSnrResult(r, 1000.0);
}

SM_TEST(resampler_frame_accounting) {
    StreamResampler rs;
    rs.configure(makeConfig(44100.0, 48000.0, 2));
    const std::vector<float> src = makeSine(1000.0, 44100.0, 700, 2, 0.25f);  // 조각 내용 (값은 상관없다)
    std::vector<float> out(1000 * 2);
    Rng rng{0x12345678u};
    const size_t totalIn = 441000;
    size_t pushed = 0;
    size_t produced = 0;
    size_t shortPushes = 0;
    while (pushed < totalIn) {
        const size_t n = std::min(rng.range(1, 700), totalIn - pushed);
        const size_t stored = rs.push(src.data(), n);
        if (stored != n) ++shortPushes;
        pushed += stored;
        for (;;) {
            const size_t want = rng.range(1, 1000);
            const size_t got = rs.pull(out.data(), want);
            produced += got;
            if (got < want) break;
        }
        if (stored == 0) break;  // 안전장치
    }
    CHECK_EQ(shortPushes, size_t{0});
    CHECK_EQ(pushed, totalIn);
    CHECK_NEAR(static_cast<double>(produced), 480000.0, 64.0);
    // 정확한 회계: 만든 수 x step + 남은 양 = 넣은 양
    CHECK_NEAR(static_cast<double>(produced) * rs.nominalStep() + rs.bufferedFrames(),
               static_cast<double>(totalIn), 1e-4);
    // 다 뽑은 뒤 남은 양은 (taps/2 - step, taps/2]
    const double half = static_cast<double>(rs.filterDelayFrames());
    CHECK(rs.bufferedFrames() <= half);
    CHECK(rs.bufferedFrames() > half - rs.nominalStep());
}

SM_TEST(resampler_buffered_frames) {
    StreamResampler rs;
    rs.configure(makeConfig(48000.0, 48000.0, 2));
    CHECK_NEAR(rs.bufferedFrames(), 0.0, 1e-12);
    const std::vector<float> in(100 * 2, 0.1f);
    CHECK_EQ(rs.push(in.data(), 100), size_t{100});
    CHECK_NEAR(rs.bufferedFrames(), 100.0, 1e-9);

    // 비율 1에서 k개를 만들면 100 - k. 출력은 bufferedFrames() > taps/2 인 동안만 나온다
    const double half = static_cast<double>(rs.filterDelayFrames());
    float frame[2] = {0.0f, 0.0f};
    size_t k = 0;
    size_t wrongGate = 0;      // 남은 양과 출력 여부가 맞지 않은 횟수
    size_t wrongBuffered = 0;  // 남은 양이 100 - k가 아닌 횟수
    for (;;) {
        const double before = rs.bufferedFrames();
        const size_t got = rs.pull(frame, 1);
        if ((got == 1) != (before > half)) ++wrongGate;
        if (got == 0) break;
        ++k;
        if (std::fabs(rs.bufferedFrames() - (100.0 - static_cast<double>(k))) > 1e-9) ++wrongBuffered;
    }
    CHECK_EQ(wrongGate, size_t{0});
    CHECK_EQ(wrongBuffered, size_t{0});
    CHECK_EQ(k, static_cast<size_t>(100 - rs.filterDelayFrames()));
    CHECK_NEAR(rs.bufferedFrames(), half, 1e-9);

    // 비율이 1이 아니고 adjust가 있어도 같은 규칙이다 (44.1k -> 48k, adjust +0.003)
    StreamResampler up;
    up.configure(makeConfig(44100.0, 48000.0, 2));
    up.setRatioAdjust(0.003);
    size_t wrongUp = 0;
    size_t madeUp = 0;
    for (int round = 0; round < 20; ++round) {
        CHECK_EQ(up.push(in.data(), 37), size_t{37});
        for (;;) {
            const double before = up.bufferedFrames();
            const size_t got = up.pull(frame, 1);
            if ((got == 1) != (before > half)) ++wrongUp;
            if (got == 0) break;
            ++madeUp;
        }
    }
    CHECK_EQ(wrongUp, size_t{0});
    CHECK(madeUp > 700);
}

SM_TEST(resampler_capacity_limit) {
    ResamplerConfig cfg = makeConfig(48000.0, 48000.0, 2);
    cfg.capacityFrames = 1000;
    StreamResampler rs;
    rs.configure(cfg);
    CHECK_EQ(rs.capacityFrames(), size_t{1000});
    const std::vector<float> in(1500 * 2, 0.1f);
    CHECK_EQ(rs.push(in.data(), 1500), size_t{1000});
    CHECK_NEAR(rs.bufferedFrames(), 1000.0, 1e-9);
    CHECK_EQ(rs.push(in.data(), 1), size_t{0});
    CHECK_EQ(rs.pushSilence(5), size_t{0});
    // 10프레임을 만들면 10프레임 자리가 생긴다
    std::vector<float> out(400 * 2);
    CHECK_EQ(rs.pull(out.data(), 10), size_t{10});
    CHECK_EQ(rs.pushSilence(25), size_t{10});
    CHECK_NEAR(rs.bufferedFrames(), 1000.0, 1e-9);
    // reset 하면 다시 capacity만큼 들어간다 (무음도 같다)
    rs.reset();
    CHECK_EQ(rs.pushSilence(1500), size_t{1000});

    // 분수 위치(44.1k -> 48k)에서도 저장량 = min(n, floor(capacity - buffered))이고,
    // bufferedFrames()는 capacity를 넘지 않는다. 버퍼 당기기(memmove)도 여러 번 일어난다.
    StreamResampler frac;
    ResamplerConfig fracCfg = makeConfig(44100.0, 48000.0, 2);
    fracCfg.capacityFrames = 1000;
    frac.configure(fracCfg);
    Rng rng{0xC0FFEEu};
    size_t wrongStored = 0;
    size_t overCapacity = 0;
    size_t pushedTotal = 0;
    for (int round = 0; round < 2000; ++round) {
        const size_t n = rng.range(1, 400);
        const double before = frac.bufferedFrames();
        const size_t expect = std::min(n, static_cast<size_t>(std::max(0.0, std::floor(1000.0 - before))));
        const size_t stored = frac.push(in.data(), n);
        if (stored != expect) ++wrongStored;
        pushedTotal += stored;
        if (frac.bufferedFrames() > 1000.0 + 1e-9) ++overCapacity;
        frac.pull(out.data(), rng.range(1, 400));
    }
    CHECK_EQ(wrongStored, size_t{0});
    CHECK_EQ(overCapacity, size_t{0});
    CHECK(pushedTotal > 100000);
}

SM_TEST(resampler_discard) {
    StreamResampler rs;
    rs.configure(makeConfig(48000.0, 48000.0, 2));
    // 램프 입력: 프레임 i의 값은 0.001 * i
    std::vector<float> in(300 * 2);
    for (size_t i = 0; i < 300; ++i) {
        const float v = static_cast<float>(0.001 * static_cast<double>(i));
        in[i * 2] = v;
        in[i * 2 + 1] = v;
    }
    CHECK_EQ(rs.push(in.data(), 300), size_t{300});
    CHECK_NEAR(rs.bufferedFrames(), 300.0, 1e-9);
    rs.discard(50);
    CHECK_NEAR(rs.bufferedFrames(), 250.0, 1e-9);
    // 버린 뒤 첫 출력은 입력 프레임 50 자리다 (그 앞 과거값도 그대로 쓴다)
    float frame[2] = {0.0f, 0.0f};
    CHECK_EQ(rs.pull(frame, 1), size_t{1});
    CHECK_NEAR(frame[0], 0.050, 1e-4);
    CHECK_NEAR(frame[1], 0.050, 1e-4);
    CHECK_NEAR(rs.bufferedFrames(), 249.0, 1e-9);
    rs.discard(1000);
    CHECK_NEAR(rs.bufferedFrames(), 0.0, 1e-12);
    rs.discard(10);  // 비어 있으면 그대로
    CHECK_NEAR(rs.bufferedFrames(), 0.0, 1e-12);
    CHECK_EQ(rs.push(in.data(), 40), size_t{40});
    CHECK_NEAR(rs.bufferedFrames(), 40.0, 1e-9);

    // 분수 위치에서는 소수 부분을 그대로 두고 앞으로 간다 (44.1k -> 48k)
    StreamResampler up;
    up.configure(makeConfig(44100.0, 48000.0, 2));
    CHECK_EQ(up.push(in.data(), 300), size_t{300});
    std::vector<float> out(10 * 2);
    CHECK_EQ(up.pull(out.data(), 10), size_t{10});
    const double before = up.bufferedFrames();
    CHECK_NEAR(before, 300.0 - 10.0 * up.nominalStep(), 1e-9);
    up.discard(50);
    CHECK_NEAR(up.bufferedFrames(), before - 50.0, 1e-9);
}

SM_TEST(resampler_latency) {
    for (int taps : {16, 64}) {
        ResamplerConfig cfg = makeConfig(48000.0, 48000.0, 2);
        cfg.taps = taps;
        StreamResampler rs;
        rs.configure(cfg);
        CHECK_EQ(rs.filterDelayFrames(), taps / 2);
        std::vector<float> in(100 * 2, 0.0f);
        in[0] = 1.0f;
        in[1] = 1.0f;
        CHECK_EQ(rs.push(in.data(), 100), size_t{100});
        std::vector<float> out(200 * 2, 0.0f);
        const size_t made = rs.pull(out.data(), 200);
        CHECK_EQ(made, static_cast<size_t>(100 - rs.filterDelayFrames()));
        // 절댓값 최댓값 위치는 출력 0번 (출력 위치 = 입력 위치, 추가 지연 없음)
        for (size_t c = 0; c < 2; ++c) {
            size_t peak = 0;
            for (size_t n = 1; n < made; ++n) {
                if (std::fabs(out[n * 2 + c]) > std::fabs(out[peak * 2 + c])) peak = n;
            }
            CHECK_EQ(peak, size_t{0});
        }
        CHECK(out[0] > 0.5f);
    }
}

// ---------------------------------------------------------------------------
// 추가 테스트
// ---------------------------------------------------------------------------

SM_TEST(resampler_accessors_and_adjust_clamp) {
    StreamResampler rs;
    rs.configure(makeConfig(44100.0, 48000.0, 6));
    CHECK_EQ(rs.channels(), uint16_t{6});
    CHECK_NEAR(rs.nominalStep(), 44100.0 / 48000.0, 1e-15);
    CHECK_EQ(rs.filterDelayFrames(), 32);
    CHECK_EQ(rs.capacityFrames(), size_t{48000});
    CHECK_NEAR(rs.ratioAdjust(), 0.0, 0.0);
    rs.setRatioAdjust(0.002);
    CHECK_NEAR(rs.ratioAdjust(), 0.002, 1e-15);
    rs.setRatioAdjust(0.5);
    CHECK_NEAR(rs.ratioAdjust(), 0.01, 1e-15);
    rs.setRatioAdjust(-0.5);
    CHECK_NEAR(rs.ratioAdjust(), -0.01, 1e-15);
    rs.reset();
    CHECK_NEAR(rs.ratioAdjust(), 0.0, 0.0);
    // 홀수 taps는 짝수로 맞춘다
    ResamplerConfig odd = makeConfig(48000.0, 48000.0, 2);
    odd.taps = 15;
    rs.configure(odd);
    CHECK_EQ(rs.filterDelayFrames(), 8);
}

SM_TEST(resampler_dc_gain_exact_with_row_normalization) {
    // 계수 표의 행 합을 1로 맞추면 직류 이득은 float 반올림 수준(실측 2.4e-7)까지 정확하다.
    // 정규화를 빼면 진폭 0.5에서 taps 64는 약 6e-6, taps 16은 약 4e-5 벗어나서 여기서 잡힌다.
    const double rates[3][2] = {{48000.0, 48000.0}, {44100.0, 48000.0}, {48000.0, 44100.0}};
    for (int taps : {16, 64}) {
        for (const auto& rate : rates) {
            ResamplerConfig cfg = makeConfig(rate[0], rate[1], 2);
            cfg.taps = taps;
            StreamResampler rs;
            rs.configure(cfg);
            rs.setRatioAdjust(3e-4);  // 위상이 모든 행을 고루 지나가게
            const std::vector<float> in(9600 * 2, 0.5f);
            const std::vector<float> out = runStream(rs, in, 480);
            const size_t frames = out.size() / 2;
            const size_t edge = static_cast<size_t>(taps);
            CHECK(frames > 2 * edge + 8000);
            double worst = 0.0;
            for (size_t n = edge; n + edge < frames; ++n) {
                worst = std::max(worst, std::fabs(static_cast<double>(out[n * 2]) - 0.5));
            }
            CHECK_NEAR(worst, 0.0, 2e-6);
        }
    }
}

SM_TEST(resampler_sine_snr_high_frequency) {
    // 15kHz 고음에서도 75dB 이상. 위상 표 두 행 선형 보간이 빠지면 약 58dB로 떨어진다
    // (1kHz 테스트만으로는 보간이 없어도 약 83dB라 잡히지 않는다).
    checkSnrResult(measureSine(44100.0, 48000.0, 0.0, 15000.0), 15000.0);
    checkSnrResult(measureSine(48000.0, 44100.0, 0.0, 15000.0), 15000.0);
}

SM_TEST(resampler_downsampling_rejects_above_output_nyquist) {
    // 다운샘플에서는 차단 주파수가 cutoff x outRate/inRate로 내려가야 한다.
    // 출력 나이퀴스트(22.05kHz / 24kHz)보다 높은 톤은 접혀 들어오지 않게 60dB 넘게 줄어야 한다 (실측 약 90dB).
    CHECK_AT_LEAST(-passGainDb(48000.0, 44100.0, 23000.0), 60.0);  // 줄어든 dB
    CHECK_AT_LEAST(-passGainDb(96000.0, 48000.0, 26000.0), 60.0);
    // 통과 대역 톤은 그대로 (0dB)
    CHECK_NEAR(passGainDb(48000.0, 44100.0, 15000.0), 0.0, 0.01);
}

SM_TEST(resampler_high_rate_to_48k_with_session_taps) {
    // (리뷰 DSP-4) 96k·192k·384k 원본을 48k로 내릴 때 엔진·파이프라인처럼 탭 수를 resamplerTapsFor로
    // 늘리면(128·256·256) 18kHz까지 통과대역이 0.5dB 안이고, 출력 나이퀴스트(24kHz) 위의 톤이 접혀
    // 들어온 소리(192k: 26kHz -> 22kHz, 384k: 30kHz -> 18kHz)는 -60dB 아래다.
    // (64탭 고정이면 192k에서 18kHz가 0.5dB 넘게 깎이고 26kHz가 충분히 줄지 않는다)
    struct Case {
        double inRate;
        int expectTaps;
        double aliasHz;  // 출력 나이퀴스트 위의 시험 톤. 48k로 내리면 48000 - aliasHz로 접힌다
    };
    const Case cases[3] = {{96000.0, 128, 26000.0}, {192000.0, 256, 26000.0}, {384000.0, 256, 30000.0}};
    const double passHz[6] = {1000.0, 5000.0, 10000.0, 15000.0, 17000.0, 18000.0};
    for (const Case& c : cases) {
        const ResamplerConfig cfg = sessionConfig(c.inRate, 48000.0);
        CHECK_EQ(cfg.taps, c.expectTaps);
        double worstPass = 0.0;  // 통과대역에서 0dB와 가장 많이 다른 값 (dB)
        for (const double hz : passHz) {
            const double g = passGainDb(cfg, hz);
            if (std::fabs(g) > std::fabs(worstPass)) worstPass = g;
            CHECK_AT_LEAST(g, -0.5);  // 깎이는 양 0.5dB 이하
            CHECK_AT_LEAST(0.5, g);   // 키우지도 않는다
        }
        const double alias = passGainDb(cfg, c.aliasHz);
        CHECK_AT_LEAST(-alias, 60.0);  // 줄어든 dB
        std::ostringstream os;
        os.precision(4);
        os << "    info resampler " << c.inRate / 1000.0 << "k -> 48k, taps " << cfg.taps << ": passband worst "
           << worstPass << " dB (to 18kHz), alias " << c.aliasHz / 1000.0 << "kHz " << alias << " dB";
        std::printf("%s\n", os.str().c_str());
    }
}

SM_TEST(resampler_ratio_adjust_changes_consumption) {
    // adjust만큼 입력을 빨리(또는 늦게) 쓴다: 만든 수 x (1 + adjust) + 남은 양 = 넣은 양
    for (double adj : {0.01, -0.01, 0.0}) {
        StreamResampler rs;
        rs.configure(makeConfig(48000.0, 48000.0, 2));
        rs.setRatioAdjust(adj);
        const std::vector<float> in(10000 * 2, 0.0f);
        CHECK_EQ(rs.push(in.data(), 10000), size_t{10000});
        std::vector<float> out(20000 * 2);
        const size_t made = rs.pull(out.data(), 20000);
        CHECK_NEAR(static_cast<double>(made) * (1.0 + adj) + rs.bufferedFrames(), 10000.0, 1e-6);
        CHECK_NEAR(static_cast<double>(made), (10000.0 - 32.0) / (1.0 + adj), 1.0);
    }
}

SM_TEST(resampler_compaction_keeps_continuity) {
    // capacity를 작게 잡아 버퍼 당기기(memmove)가 자주 일어나게 해도 사인이 깨끗해야 한다
    ResamplerConfig cfg = makeConfig(44100.0, 48000.0, 2);
    cfg.capacityFrames = 1500;
    StreamResampler rs;
    rs.configure(cfg);
    rs.setRatioAdjust(-2e-4);
    const std::vector<float> in = makeSine(1000.0, 44100.0, 2 * 44100, 2, 0.5f);
    const std::vector<float> out = runStream(rs, in, 256);
    CHECK(out.size() / 2 >= 72000);
    if (out.size() / 2 < 72000) return;
    const SineFit fit = fitSine(out.data() + 24000 * 2, 48000, 2, 0, 1000.0 * (1.0 - 2e-4), 48000.0);
    CHECK_AT_LEAST(fit.snrDb, kMinSnrDb);
    CHECK_NEAR(fit.freq, 1000.0 * (1.0 - 2e-4), 1e-4);
}

SM_TEST(resampler_random_chunks_stay_clean) {
    // 채움이 0 ~ capacity 사이를 크게 오르내려도(버퍼 당기기 포함) 출력 사인이 깨끗해야 한다
    ResamplerConfig cfg = makeConfig(48000.0, 44100.0, 2);
    cfg.capacityFrames = 1200;
    StreamResampler rs;
    rs.configure(cfg);
    rs.setRatioAdjust(3e-4);
    const size_t inFrames = 3 * 48000;
    const std::vector<float> in = makeSine(1000.0, 48000.0, inFrames, 2, 0.5f);
    std::vector<float> out;
    out.reserve(2 * inFrames);
    std::vector<float> tmp(400 * 2);
    Rng rng{0xBEEFu};
    size_t done = 0;
    size_t shortPushes = 0;
    for (int iter = 0; iter < 1000000 && done < inFrames; ++iter) {
        // 50번마다 '채우기'(조금 꺼냄)와 '비우기'(많이 꺼냄)를 바꾼다
        const bool filling = (iter / 50) % 2 == 0;
        const size_t n = std::min(rng.range(1, 400), inFrames - done);
        if (rs.bufferedFrames() + static_cast<double>(n) <= static_cast<double>(rs.capacityFrames())) {
            const size_t stored = rs.push(in.data() + done * 2, n);
            if (stored != n) ++shortPushes;
            done += stored;
        }
        const size_t got = rs.pull(tmp.data(), rng.range(1, filling ? size_t{100} : size_t{400}));
        append(out, tmp, got, 2);
    }
    for (;;) {
        const size_t got = rs.pull(tmp.data(), 400);
        append(out, tmp, got, 2);
        if (got < 400) break;
    }
    CHECK_EQ(shortPushes, size_t{0});
    CHECK_EQ(done, inFrames);
    CHECK(out.size() / 2 >= 22050 + 44100);
    if (out.size() / 2 < 22050 + 44100) return;
    const double expectHz = 1000.0 * (1.0 + 3e-4);
    const SineFit fit = fitSine(out.data() + 22050 * 2, 44100, 2, 1, expectHz, 44100.0);
    CHECK_AT_LEAST(fit.snrDb, kMinSnrDb);
    CHECK_NEAR(fit.freq, expectHz, 1e-4);
}

SM_TEST(resampler_channels_are_independent) {
    // 3채널: 0번은 사인, 1번은 0, 2번은 0.25 고정. 서로 섞이면 안 된다
    StreamResampler rs;
    rs.configure(makeConfig(44100.0, 48000.0, 3));
    const size_t frames = 44100;
    const std::vector<float> sine = makeSine(1000.0, 44100.0, frames, 1, 0.5f);
    std::vector<float> in(frames * 3);
    for (size_t i = 0; i < frames; ++i) {
        in[i * 3] = sine[i];
        in[i * 3 + 1] = 0.0f;
        in[i * 3 + 2] = 0.25f;
    }
    const std::vector<float> out = runStream(rs, in, 441);
    const size_t outFrames = out.size() / 3;
    CHECK(outFrames > 40000);
    if (outFrames <= 40000) return;
    double maxCh1 = 0.0;
    double worstCh2 = 0.0;
    for (size_t n = 0; n < outFrames; ++n) {
        maxCh1 = std::max(maxCh1, std::fabs(static_cast<double>(out[n * 3 + 1])));
        if (n >= 64) worstCh2 = std::max(worstCh2, std::fabs(static_cast<double>(out[n * 3 + 2]) - 0.25));
    }
    CHECK_NEAR(maxCh1, 0.0, 0.0);
    CHECK_NEAR(worstCh2, 0.0, 1e-4);
    const SineFit fit = fitSine(out.data() + 4800 * 3, 24000, 3, 0, 1000.0, 48000.0);
    CHECK_AT_LEAST(fit.snrDb, kMinSnrDb);
}

SM_TEST(resampler_invalid_config_is_inert) {
    float buf[8] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    StreamResampler none;  // configure 전
    CHECK_EQ(none.push(buf, 2), size_t{0});
    CHECK_EQ(none.pull(buf, 2), size_t{0});
    CHECK_NEAR(none.bufferedFrames(), 0.0, 0.0);

    StreamResampler noChannels;
    noChannels.configure(makeConfig(48000.0, 48000.0, 0));
    CHECK_EQ(noChannels.push(buf, 2), size_t{0});
    CHECK_EQ(noChannels.pushSilence(2), size_t{0});
    CHECK_EQ(noChannels.pull(buf, 2), size_t{0});

    StreamResampler noRate;
    noRate.configure(makeConfig(0.0, 48000.0, 2));
    CHECK_EQ(noRate.push(buf, 2), size_t{0});
    CHECK_EQ(noRate.pull(buf, 2), size_t{0});
    CHECK_NEAR(noRate.bufferedFrames(), 0.0, 0.0);
}

// ---------------------------------------------------------------------------
// test_signal.h 도우미 자체 검사
// ---------------------------------------------------------------------------

SM_TEST(signal_make_sine_and_rms) {
    const std::vector<float> x = makeSine(1000.0, 48000.0, 48000, 2, 0.5f);
    CHECK_EQ(x.size(), size_t{96000});
    CHECK_EQ(x[0], 0.0f);
    CHECK_EQ(x[2 * 12], x[2 * 12 + 1]);  // 모든 채널이 같다
    CHECK_NEAR(x[2 * 12], 0.5, 1e-7);      // 1kHz @48k에서 12번째 표본은 위상 pi/2
    CHECK_NEAR(rms(x.data(), 48000, 2, 0), 0.5 / std::sqrt(2.0), 1e-6);
    CHECK_NEAR(rms(x.data(), 48000, 2, 1), 0.5 / std::sqrt(2.0), 1e-6);
}

SM_TEST(signal_fit_sine_finds_frequency_precisely) {
    // 0.01Hz 격자 사이(1000.0037Hz)에 있는 사인도 정밀 탐색으로 정확히 찾아야 한다.
    // 격자만 쓰면 주파수 오차 때문에 SNR이 약 43dB에서 막힌다.
    const std::vector<float> x = makeSine(1000.0037, 48000.0, 48000, 2, 0.3f);
    const SineFit fit = fitSine(x.data(), 48000, 2, 1, 1000.0, 48000.0);
    CHECK_NEAR(fit.freq, 1000.0037, 1e-5);
    CHECK_NEAR(fit.amplitude, 0.3, 1e-6);
    CHECK_AT_LEAST(fit.snrDb, 120.0);
}

SM_TEST(signal_fit_sine_measures_known_noise) {
    // 진폭 0.5 사인에 -80dB(진폭 0.5e-4) 방해 사인을 더하면 SNR은 80dB여야 한다
    std::vector<float> x = makeSine(1000.0, 48000.0, 48000, 1, 0.5f);
    const std::vector<float> noise = makeSine(1234.5, 48000.0, 48000, 1, 0.5e-4f);
    for (size_t i = 0; i < x.size(); ++i) x[i] += noise[i];
    const SineFit fit = fitSine(x.data(), 48000, 1, 0, 1000.2, 48000.0);
    CHECK_NEAR(fit.freq, 1000.0, 1e-3);
    CHECK_NEAR(fit.amplitude, 0.5, 1e-5);
    CHECK_NEAR(fit.snrDb, 80.0, 0.5);
}
