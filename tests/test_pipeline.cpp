// 미러 파이프라인(MirrorPipeline) 테스트 (계획서 Task 6)
// - 앞쪽: 시뮬레이터 없이 push·render를 직접 번갈아 부르는 단위 테스트
// - 뒤쪽: pipeline_sim의 장시간 시뮬레이션 (두 장치 클럭 차이, 무음, 패킷 끊김, 멈춤)
// - 끝: 엔진과 같은 설정(지연 모드별 목표, 세션별 탭 수, LagGuard)의 시뮬레이션 (리뷰 DSP-3)
// 사인 신호의 주파수·SNR은 test_signal.h의 fitSine으로 잰다.
// 시뮬레이션 테스트는 진단용으로 측정값 한 줄(info)을 출력한다 (ASCII만).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

#include "core/audio_format.h"
#include "core/lag_guard.h"
#include "core/latency.h"
#include "core/mirror_pipeline.h"
#include "pipeline_sim.h"
#include "test_framework.h"
#include "test_signal.h"

using sm::MirrorPipeline;
using sm::PipelineConfig;
using sm::PipelineStats;
using sm::SampleType;
using sm::StreamFormat;

// lo <= v <= hi 인지 검사하고, 아니면 세 값을 보여 준다
#define CHECK_BETWEEN(v, lo, hi)                                                          \
    do {                                                                                  \
        const double sm_bv_ = static_cast<double>(v);                                     \
        const double sm_blo_ = static_cast<double>(lo);                                   \
        const double sm_bhi_ = static_cast<double>(hi);                                   \
        if (!(sm_bv_ >= sm_blo_ && sm_bv_ <= sm_bhi_)) {                                  \
            std::ostringstream sm_bos_;                                                   \
            sm_bos_.precision(10);                                                        \
            sm_bos_ << "CHECK_BETWEEN(" #v ", " #lo ", " #hi ") : " << sm_bv_             \
                    << " not in [" << sm_blo_ << ", " << sm_bhi_ << "]";                  \
            ::sm_test::reportFailure(__FILE__, __LINE__, sm_bos_.str());                  \
        }                                                                                 \
    } while (0)

namespace {

constexpr double kTargetMs = 20.0;    // 계획서 기본 목표 채움
// 파이프라인이 실제로 맞추는 목표 채움 = 설정 목표 + 리샘플러 lookahead(taps/2 입력 프레임).
// 기본 64탭, 48kHz면 32프레임 = 0.667ms (992프레임 = 20.667ms)
constexpr double kFlowTargetMs = kTargetMs + 32.0 / 48.0;
// 시뮬레이션 채움 범위: 목표 +-12ms. (긴 시뮬레이션은 16탭이라 채움이 lookahead 8프레임(0.17ms)만큼
// 위에서 돈다. 범위가 넓어 기준은 설정 목표 그대로 둔다)
constexpr double kFillTolMs = 12.0;
constexpr double kRate = 48000.0;
constexpr double kTwoPi = 6.283185307179586476925286766559;

// 모든 채널이 같은 톤을 이어서 만든다 (위상이 패킷 사이에서 이어진다)
class ToneFeeder {
public:
    ToneFeeder(double hz, double rate, uint16_t channels, float amp)
        : cyclesPerFrame_(hz / rate), channels_(channels), amp_(amp) {}

    // frames 프레임을 float interleaved로 만든다
    const std::vector<float>& next(size_t frames) {
        buf_.assign(frames * channels_, 0.0f);
        for (size_t n = 0; n < frames; ++n) {
            const double cycles = cyclesPerFrame_ * static_cast<double>(frame_ + n);
            const double v = static_cast<double>(amp_) * std::sin(kTwoPi * (cycles - std::floor(cycles)));
            for (size_t c = 0; c < channels_; ++c) buf_[n * channels_ + c] = static_cast<float>(v);
        }
        frame_ += frames;
        return buf_;
    }

    // 다음 프레임부터 진폭을 바꾼다 (위상은 이어진다)
    void setAmp(float amp) { amp_ = amp; }

private:
    double cyclesPerFrame_;
    size_t channels_;
    float amp_;
    uint64_t frame_ = 0;
    std::vector<float> buf_;
};

// 48kHz Float32 스테레오 -> 같은 형식, 목표 20ms (계획서 기본)
PipelineConfig stereoConfig() {
    PipelineConfig cfg;
    cfg.targetBufferMs = kTargetMs;
    return cfg;
}

// 렌더 결과 한 채널에서 연속 표본 차이의 최댓값 ([from, to) 프레임)
double maxStep(const std::vector<float>& x, size_t channels, size_t ch, size_t from, size_t to) {
    double worst = 0.0;
    for (size_t i = std::max<size_t>(from, 1); i < to; ++i) {
        const double d = static_cast<double>(x[i * channels + ch]) - static_cast<double>(x[(i - 1) * channels + ch]);
        worst = std::max(worst, std::fabs(d));
    }
    return worst;
}

double toDb(double ratio) { return 20.0 * std::log10(std::max(ratio, 1e-30)); }

// 시뮬레이션 진단 한 줄
void printSim(const char* name, const SimResult& r) {
    std::ostringstream os;
    os.setf(std::ios::fixed);
    os.precision(2);
    os << "    info " << name << ": fill " << r.minBufferedMs << ".." << r.maxBufferedMs << " ms, under "
       << r.underruns << ", over " << r.overflows << ", disc " << r.discontinuities << ", starved "
       << r.deviceStarved << " | final: under " << r.finalStats.underruns << ", over " << r.finalStats.overflows
       << ", disc " << r.finalStats.discontinuities << ", buffered " << r.finalStats.bufferedMs << " ms, drift "
       << r.finalStats.driftPpm << " ppm, flowing " << (r.finalStats.flowing ? 1 : 0);
    std::printf("%s\n", os.str().c_str());
    std::fflush(stdout);
}

// 긴 시뮬레이션 공통 설정 (taps 16, 48kHz Float32 스테레오, 목표 20ms)
SimSpec longSim(double seconds) {
    SimSpec s;
    s.cfg = stereoConfig();
    s.cfg.resamplerTaps = 16;
    s.seconds = seconds;
    return s;
}

void checkFillRange(const SimResult& r, double lo, double hi) {
    CHECK_BETWEEN(r.minBufferedMs, lo, hi);
    CHECK_BETWEEN(r.maxBufferedMs, lo, hi);
}

// 48kHz 스테레오 파이프라인을 흐르는 상태로 만든다: 10ms씩 push·render를 흐를 때까지 번갈아 한다
void startFlowing(MirrorPipeline& p, ToneFeeder& tone, std::vector<float>& out) {
    out.assign(480 * 2, 0.0f);
    for (int i = 0; i < 10 && !p.stats().flowing; ++i) {
        p.pushCapture(tone.next(480).data(), 480, false);
        p.render(out.data(), 480);
    }
}

// 48kHz Float32 입력 -> 48kHz Float32 출력 파이프라인에 tone(입력 채널 수와 같아야 한다)을
// 10ms(480프레임)씩 blocks번 push·render하고, 출력을 rec 뒤에 붙인다 (priming 중 무음 포함)
void pumpBlocks(MirrorPipeline& p, ToneFeeder& tone, size_t blocks, std::vector<float>& rec) {
    const size_t outCh = p.config().output.channels;
    std::vector<float> out(480 * outCh);
    for (size_t i = 0; i < blocks; ++i) {
        p.pushCapture(tone.next(480).data(), 480, false);
        p.render(out.data(), 480);
        rec.insert(rec.end(), out.begin(), out.end());
    }
}

// 1kHz @48kHz 사인의 진폭: [from, from + 480) 프레임(정확히 10주기)의 RMS x sqrt2
double toneAmpAt(const std::vector<float>& rec, size_t channels, size_t from) {
    if ((from + 480) * channels > rec.size()) return -1.0;
    return rms(rec.data() + from * channels, 480, static_cast<uint16_t>(channels), 0) * std::sqrt(2.0);
}

// 7.1 -> 스테레오 다운믹스에서 한 출력에 더해지는 이득 합 (-3dB를 곱한 뒤): (1 + 3 x 0.7071) x 0.7071 = 2.207
constexpr double kH = 0.70710678;
constexpr double kRowGain71 = (1.0 + 3.0 * kH) * kH;
constexpr double kLimitCeiling = 0.98;     // 파이프라인 리미터 상한
constexpr double kLimitReleaseSec = 0.080;  // 리미터 이득이 1로 돌아오는 시간 상수

// 7.1(0x63F) Float32 48kHz -> 스테레오 Float32 48kHz, 목표 20ms
PipelineConfig downmix71Config() {
    PipelineConfig cfg = stereoConfig();
    cfg.input = StreamFormat{48000, 8, 0x63F, SampleType::Float32};
    return cfg;
}

// 5.1 -> 스테레오는 LFE를 버리고 (1 + 2 x 0.7071) x 0.7071 = 1.707이 한 출력에 더해진다
constexpr double kRowGain51 = (1.0 + 2.0 * kH) * kH;

// 5.1(0x3F: FL FR FC LFE BL BR) Float32 48kHz -> 스테레오 Float32 48kHz, 목표 20ms
PipelineConfig downmix51Config() {
    PipelineConfig cfg = stereoConfig();
    cfg.input = StreamFormat{48000, 6, 0x3F, SampleType::Float32};
    return cfg;
}

// 5.1 -> 스테레오 파이프라인에 큰 소리(0.9, 출력 피크 1.54)를 1초 흘려 리미터 이득을 0.64까지 눌러 둔다.
// 끊김 없이 흐르는지, 마지막 10ms의 피크가 상한에 붙었는지(이득이 눌렸는지) 확인한다
void pressLimiter51(MirrorPipeline& p, ToneFeeder& tone) {
    tone.setAmp(0.9f);
    std::vector<float> loud;
    pumpBlocks(p, tone, 100, loud);
    CHECK_EQ(p.stats().underruns, uint64_t{0});
    CHECK(p.stats().flowing);
    CHECK(loud.size() >= 480 * 2);
    if (loud.size() < 480 * 2) return;
    const float* last = loud.data() + (loud.size() - 480 * 2);
    CHECK_BETWEEN(peakAbs(last, 480, 2, 0), kLimitCeiling - 0.01, kLimitCeiling + 1e-6);
}

// 엔진과 같은 설정의 시뮬레이션 길이
constexpr double kEngineLikeSeconds = 120.0;

// 엔진과 같은 설정의 시뮬레이션 (원본·대상 주기 10ms, 출력 48kHz Float32 스테레오):
// 지연 모드별 목표(computeLatencyTargets), 대상 렌더 버퍼 max(2 x renderMs, 40ms), 넘침 여유 200ms,
// 세션별 리샘플러 탭 수(resamplerTapsFor), 한 번에 처리하는 최대 패킷 48000프레임,
// 클럭 차이 원본 +60ppm·대상 -40ppm, 캡처 지연 안전장치(LagGuard). 통계는 5초부터
SimSpec engineLikeSim(sm::LatencyMode mode, const StreamFormat& input, double seconds) {
    const sm::LatencyTargets targets = sm::computeLatencyTargets(mode, 10.0, 10.0);
    SimSpec s;
    s.cfg.input = input;
    s.cfg.output = StreamFormat{48000, 2, 0x3, SampleType::Float32};
    s.cfg.targetBufferMs = targets.bufferMs;
    s.cfg.maxExtraMs = 200.0;
    s.cfg.resamplerTaps = sm::resamplerTapsFor(static_cast<double>(input.sampleRate), 48000.0);
    s.cfg.maxPacketFrames = 48000;
    s.renderTargetMs = targets.renderMs;
    s.renderBufferMs = std::max(2.0 * targets.renderMs, 40.0);
    s.srcPpm = 60.0;
    s.dstPpm = -40.0;
    s.useLagGuard = true;
    s.seconds = seconds;
    s.statsFromSec = 5.0;
    return s;
}

// lag 상태 한 낱말 (ASCII)
const char* lagStateText(const SimResult& r) {
    if (!r.lagOff) return "on";
    if (r.lagOffReason == sm::LagOffReason::OutOfRange) return "off-range";
    if (r.lagOffReason == sm::LagOffReason::Underruns) return "off-underruns";
    return "off-other";
}

// 엔진과 같은 설정의 시뮬레이션 진단 한 줄
void printEngineSim(const std::string& name, const SimResult& r) {
    std::ostringstream os;
    os.setf(std::ios::fixed);
    os.precision(2);
    os << "    info engine_like " << name << ": fill " << r.minBufferedMs << ".." << r.maxBufferedMs << " ms, under "
       << r.underruns << ", starved " << r.deviceStarved << ", lag " << lagStateText(r);
    if (r.lagOff) os << " at " << r.lagOffAtSec << " s";
    if (!r.lagApplied) os << " (never applied)";
    os << ", raw lag " << r.minRawLagMs << ".." << r.maxRawLagMs << " ms | final: under " << r.finalStats.underruns
       << ", over " << r.finalStats.overflows << ", buffered " << r.finalStats.bufferedMs << " ms, drift "
       << r.finalStats.driftPpm << " ppm";
    std::printf("%s\n", os.str().c_str());
    std::fflush(stdout);
}

// 엔진과 같은 설정의 시뮬레이션이 끊김 없이 흘렀는지 (모자람 0, 대상 굶음 0, 끝에 흐르는 중). 아니면 실패를 알린다
void checkEngineSimClean(const std::string& name, const SimResult& r, const char* file, int line) {
    if (r.underruns == 0u && r.deviceStarved == 0u && r.finalStats.flowing) return;
    ::sm_test::reportFailure(file, line,
                             "engine_like " + name + ": underruns " + std::to_string(r.underruns) +
                                 ", deviceStarved " + std::to_string(r.deviceStarved) + ", flowing " +
                                 (r.finalStats.flowing ? "1" : "0") + " (expected 0, 0, 1)");
}

}  // namespace

// ---------------------------------------------------------------------------
// 단위 테스트 (시뮬레이터 없음)
// ---------------------------------------------------------------------------

SM_TEST(pipeline_configure_rejects_bad_format) {
    MirrorPipeline p;
    const PipelineConfig good = stereoConfig();
    CHECK(p.configure(good));

    PipelineConfig c = good;
    c.input.channels = 0;
    CHECK(!p.configure(c));
    c = good;
    c.output.channels = 0;
    CHECK(!p.configure(c));
    c = good;
    c.input.sampleRate = 0;
    CHECK(!p.configure(c));
    c = good;
    c.output.sampleRate = 0;
    CHECK(!p.configure(c));
    c = good;
    c.maxPacketFrames = 0;
    CHECK(!p.configure(c));
    c = good;
    c.targetBufferMs = std::nan("");
    CHECK(!p.configure(c));

    // 실패한 뒤에도 render는 요청한 만큼 무음을 쓰고, push는 무시한다
    c = good;
    c.input.sampleRate = 0;
    CHECK(!p.configure(c));
    std::vector<float> in(480 * 2, 0.5f);
    p.pushCapture(in.data(), 480, false);
    std::vector<float> out(480 * 2, 9.0f);
    p.render(out.data(), 480);
    CHECK(std::all_of(out.begin(), out.end(), [](float v) { return v == 0.0f; }));
    CHECK(!p.stats().flowing);
    CHECK_EQ(p.bufferedMs(), 0.0);

    // 다시 올바른 설정이면 통계가 0에서 시작한다
    CHECK(p.configure(good));
    CHECK_EQ(p.stats().underruns, uint64_t{0});
    CHECK_EQ(p.bufferedMs(), 0.0);
}

SM_TEST(pipeline_primes_then_flows) {
    MirrorPipeline p;
    CHECK(p.configure(stereoConfig()));
    ToneFeeder tone(1000.0, kRate, 2, 0.5f);
    std::vector<float> out(480 * 2, 9.0f);
    const auto silent = [&out]() { return std::all_of(out.begin(), out.end(), [](float v) { return v == 0.0f; }); };

    // 목표 채움 = 설정 목표 960 + 리샘플러 lookahead 32(64탭 / 2) = 992프레임.
    // 흐름은 이번 render가 꺼낼 양(480)을 빼고도 목표가 남을 때 시작한다. 그 전에는 무음
    p.pushCapture(tone.next(480).data(), 480, false);
    CHECK_NEAR(p.bufferedMs(), 10.0, 1e-9);
    p.render(out.data(), 480);
    CHECK(silent());
    CHECK(!p.stats().flowing);
    p.pushCapture(tone.next(480).data(), 480, false);
    p.render(out.data(), 480);
    CHECK(silent());
    CHECK(!p.stats().flowing);
    CHECK_NEAR(p.stats().bufferedMs, 20.0, 1e-9);  // priming 중에는 지금 채움
    // 1440이면 꺼낸 뒤 960이라 목표(992)에 lookahead만큼 모자라 아직 무음
    p.pushCapture(tone.next(480).data(), 480, false);
    p.render(out.data(), 480);
    CHECK(silent());
    CHECK(!p.stats().flowing);

    // 1920이 쌓이면 시작한다: 448을 버리고 꺼낸 뒤 목표(992)가 남는다. 5ms 페이드인이라 첫 표본은 0
    p.pushCapture(tone.next(480).data(), 480, false);
    p.render(out.data(), 480);
    CHECK(p.stats().flowing);
    CHECK_EQ(out[0], 0.0f);
    CHECK_NEAR(p.bufferedMs(), kFlowTargetMs, 1e-9);
    CHECK_NEAR(p.stats().bufferedMs, kFlowTargetMs, 1e-9);  // 제어기는 꺼낸 뒤 total로 시작한다
    CHECK_EQ(p.stats().driftPpm, 0.0);
    const double level = rms(out.data() + 240 * 2, 240, 2, 0);
    CHECK_NEAR(level, 0.5 / std::sqrt(2.0), 0.02);
    CHECK_EQ(p.stats().underruns, uint64_t{0});

    // lag가 있으면 그만큼 일찍 시작하고, 넘는 만큼은 버려 total = 목표에서 시작한다
    MirrorPipeline q;
    CHECK(q.configure(stereoConfig()));
    q.pushCapture(tone.next(960).data(), 960, false);
    q.render(out.data(), 480, 600.0);  // total = 960 + 600, 꺼낸 뒤 1080 -> 88 버림
    CHECK(q.stats().flowing);
    CHECK_NEAR(q.bufferedMs() * 48.0 + 600.0, 992.0, 1.0);
}

SM_TEST(pipeline_target_includes_resampler_lookahead) {
    // 목표 채움 = 설정 목표 + 리샘플러 lookahead(taps/2 입력 프레임). pull 뒤 total을 목표에 맞추고, 다음 pull에는
    // need + lookahead가 있어야 하므로, 이렇게 해야 설정 목표가 그대로 패킷 지터를 견디는 여유가 된다.
    // 8kHz 모노 -> 48kHz 스테레오, 64탭: lookahead 32프레임 = 4ms. 짧게(15ms)면 흐르는 중 채움은 19ms다
    // (설정 목표만 맞추면 15ms이고, 실제 여유는 15 - 4 = 11ms뿐이다).
    PipelineConfig cfg;
    cfg.input = StreamFormat{8000, 1, 0, SampleType::Float32};
    cfg.output = StreamFormat{48000, 2, 0x3, SampleType::Float32};
    cfg.targetBufferMs = 15.0;
    cfg.resamplerTaps = 64;
    MirrorPipeline p;
    CHECK(p.configure(cfg));
    ToneFeeder tone(440.0, 8000.0, 1, 0.5f);
    std::vector<float> out(480 * 2);

    // 10ms(입력 80, 출력 480)씩 번갈아 한다. 흐름은 꺼낸 뒤 목표 152(= 120 + 32)가 남을 때 시작한다:
    // 80, 160이 쌓였을 때는 아직 무음이고, 240이면 8을 버리고 시작해 꺼낸 뒤 152가 남는다
    for (int i = 0; i < 2; ++i) {
        p.pushCapture(tone.next(80).data(), 80, false);
        p.render(out.data(), 480);
        CHECK(!p.stats().flowing);
    }
    p.pushCapture(tone.next(80).data(), 80, false);
    p.render(out.data(), 480);
    CHECK(p.stats().flowing);
    CHECK_NEAR(p.bufferedMs(), 19.0, 1e-9);
    CHECK_NEAR(p.stats().bufferedMs, 19.0, 1e-9);

    // 2초 동안 흘려도 render 직후 채움은 19ms에 머물고 끊기지 않는다
    double lo = 1e9;
    double hi = -1e9;
    for (int i = 0; i < 200; ++i) {
        p.pushCapture(tone.next(80).data(), 80, false);
        p.render(out.data(), 480);
        lo = std::min(lo, p.bufferedMs());
        hi = std::max(hi, p.bufferedMs());
    }
    CHECK_EQ(p.stats().underruns, uint64_t{0});
    CHECK(p.stats().flowing);
    CHECK_BETWEEN(lo, 19.0 - 0.01, 19.0 + 0.01);
    CHECK_BETWEEN(hi, 19.0 - 0.01, 19.0 + 0.01);
    CHECK_NEAR(p.stats().bufferedMs, 19.0, 0.01);
}

SM_TEST(pipeline_underrun_fades_out_and_reprimes) {
    MirrorPipeline p;
    CHECK(p.configure(stereoConfig()));
    ToneFeeder tone(1000.0, kRate, 2, 0.5f);
    std::vector<float> out;
    startFlowing(p, tone, out);
    CHECK(p.stats().flowing);

    // 입력 없이 계속 render하면 한 번만 underrun을 세고 priming으로 돌아간다
    bool sawUnderrun = false;
    for (int i = 0; i < 10; ++i) {
        p.render(out.data(), 480);
        if (!sawUnderrun && p.stats().underruns == 1u) {
            sawUnderrun = true;
            // 소리가 끊기는 부분은 끝이 0으로 줄어든다 (출력 마지막 표본은 0)
            CHECK_EQ(out[479 * 2], 0.0f);
        }
    }
    CHECK(sawUnderrun);
    CHECK_EQ(p.stats().underruns, uint64_t{1});
    CHECK(!p.stats().flowing);
    CHECK(std::all_of(out.begin(), out.end(), [](float v) { return v == 0.0f; }));

    // reset은 통계를 유지하고 버퍼만 비운다
    p.pushCapture(tone.next(480).data(), 480, false);
    p.reset();
    CHECK_EQ(p.stats().underruns, uint64_t{1});
    CHECK_EQ(p.bufferedMs(), 0.0);
    CHECK(!p.stats().flowing);
}

SM_TEST(pipeline_overflow_trims_to_target) {
    MirrorPipeline p;
    CHECK(p.configure(stereoConfig()));
    ToneFeeder tone(1000.0, kRate, 2, 0.5f);
    std::vector<float> out;
    startFlowing(p, tone, out);

    // 목표 + 200ms보다 많이 쌓이면 render에서 넘침 한 번을 세고 목표 근처로 줄인다
    const size_t big = 300 * 48;  // 300ms
    p.pushCapture(tone.next(big).data(), big, false);
    p.render(out.data(), 480);
    const PipelineStats s = p.stats();
    CHECK_EQ(s.overflows, uint64_t{1});
    CHECK_EQ(s.underruns, uint64_t{0});
    CHECK(s.flowing);
    CHECK_BETWEEN(p.bufferedMs(), kFlowTargetMs - 12.0, kFlowTargetMs + 1.0);
    // 다음 render에서는 더 세지 않는다
    p.pushCapture(tone.next(480).data(), 480, false);
    p.render(out.data(), 480);
    CHECK_EQ(p.stats().overflows, uint64_t{1});
}

SM_TEST(pipeline_discontinuity_resyncs_to_target) {
    MirrorPipeline p;
    CHECK(p.configure(stereoConfig()));
    ToneFeeder tone(1000.0, kRate, 2, 0.5f);
    std::vector<float> out;
    startFlowing(p, tone, out);

    // 100ms가 더 쌓인 상태에서 불연속을 알리면 다음 render에서 바로 목표로 맞춘다 (넘침은 아님)
    const size_t extra = 100 * 48;
    p.pushCapture(tone.next(extra).data(), extra, false);
    p.noteDiscontinuity();
    p.render(out.data(), 480);
    PipelineStats s = p.stats();
    CHECK_EQ(s.discontinuities, uint64_t{1});
    CHECK_EQ(s.overflows, uint64_t{0});
    CHECK_EQ(s.underruns, uint64_t{0});
    CHECK_BETWEEN(p.bufferedMs(), kFlowTargetMs - 12.0, kFlowTargetMs + 1.0);

    // 목표 근처일 때 불연속은 버리지 않는다 (요청은 한 번 쓰고 지운다)
    p.pushCapture(tone.next(480).data(), 480, false);
    const double before = p.bufferedMs();
    p.noteDiscontinuity();
    p.render(out.data(), 480);
    s = p.stats();
    CHECK_EQ(s.discontinuities, uint64_t{2});
    CHECK_NEAR(p.bufferedMs(), before - 10.0, 0.2);
    CHECK_EQ(s.underruns, uint64_t{0});

    // 대상 장치가 굶은 뒤에는 render가 한 번에 많이(25ms) 꺼낸다. 맞춘 뒤에도 그만큼은 남겨
    // 바로 모자람이 생기지 않아야 한다
    p.pushCapture(tone.next(extra).data(), extra, false);
    p.noteDiscontinuity();
    std::vector<float> big(1200 * 2);
    p.render(big.data(), 1200);
    s = p.stats();
    CHECK_EQ(s.underruns, uint64_t{0});
    CHECK(s.flowing);
    CHECK_BETWEEN(p.bufferedMs(), kFlowTargetMs - 1.0, kFlowTargetMs + 1.0);
}

SM_TEST(pipeline_push_drops_oldest_when_full) {
    PipelineConfig cfg = stereoConfig();
    // capacity = 목표(960 + lookahead 32) + 넘침 여유 9600 + 패킷 하나 4800 + taps 64 = 15456
    cfg.maxPacketFrames = 4800;
    MirrorPipeline p;
    CHECK(p.configure(cfg));
    // render 없이 계속 쌓으면 capacity에서 멈추고 (가장 오래된 것을 버림) 넘침은 render 때 센다.
    // 패킷이 정수 프레임이라 가득 차면 정확히 capacity다
    std::vector<float> in(4800 * 2, 0.25f);
    for (int i = 0; i < 10; ++i) p.pushCapture(in.data(), 4800, false);
    CHECK_NEAR(p.bufferedMs(), 15456.0 / 48.0, 1e-9);
    CHECK_EQ(p.stats().overflows, uint64_t{0});
    // 패킷이 maxPacketFrames보다 커도 나눠서 받는다
    std::vector<float> large(12000 * 2, 0.25f);
    p.reset();
    p.pushCapture(large.data(), 12000, false);
    CHECK_NEAR(p.bufferedMs(), 250.0, 1e-9);
}

SM_TEST(pipeline_lookahead_follows_adjusted_taps) {
    // 리샘플러는 탭 수를 짝수 8..256으로 맞춘다. 목표 채움(설정 목표 + lookahead)과
    // capacity(>= 목표 + 넘침 여유 + 패킷 하나 + taps)는 맞춘 탭 수로 잡아야 한다.
    //   0 -> 8탭: 목표 960 + 4 = 964, capacity = 964 + 9600 + 4800 + 8 = 15372
    //   63 -> 64탭: 목표 992, capacity = 992 + 9600 + 4800 + 64 = 15456
    //   1000 -> 256탭: 목표 960 + 128 = 1088, capacity >= 1088 + 9600 + 4800 + 256 = 15744
    struct Case {
        int taps;
        double targetFrames;
        double minCapacityFrames;
        bool exact;  // capacity가 정확히 최솟값인지 (설정한 탭 수가 맞춘 탭 수보다 크면 더 넉넉하다)
    };
    const Case cases[3] = {{0, 964.0, 15372.0, true}, {63, 992.0, 15456.0, true}, {1000, 1088.0, 15744.0, false}};
    for (const Case& c : cases) {
        PipelineConfig cfg = stereoConfig();
        cfg.resamplerTaps = c.taps;
        cfg.maxPacketFrames = 4800;
        MirrorPipeline p;
        CHECK(p.configure(cfg));
        // 흐름을 시작한 render 뒤 채움 = 목표 (lag 0)
        ToneFeeder tone(1000.0, kRate, 2, 0.5f);
        std::vector<float> out;
        startFlowing(p, tone, out);
        CHECK(p.stats().flowing);
        CHECK_NEAR(p.bufferedMs() * 48.0, c.targetFrames, 1e-6);
        // render 없이 가득 채우면 capacity
        p.reset();
        std::vector<float> in(4800 * 2, 0.25f);
        for (int i = 0; i < 10; ++i) p.pushCapture(in.data(), 4800, false);
        if (c.exact) {
            CHECK_NEAR(p.bufferedMs() * 48.0, c.minCapacityFrames, 1e-6);
        } else {
            CHECK(p.bufferedMs() * 48.0 >= c.minCapacityFrames);
        }
    }
}

SM_TEST(pipeline_integer_output_fills_exactly) {
    // 출력 Int24·Int16: 요청한 프레임 수만큼만 쓰고(뒤쪽 보호 바이트는 그대로), priming 중에는 0
    const SampleType types[2] = {SampleType::Int24, SampleType::Int16};
    for (SampleType type : types) {
        PipelineConfig cfg = stereoConfig();
        cfg.output.sampleType = type;
        MirrorPipeline p;
        CHECK(p.configure(cfg));
        const size_t frameBytes = sm::bytesPerFrame(cfg.output);
        std::vector<unsigned char> out(480 * frameBytes + 16, 0xAB);
        p.render(out.data(), 480);
        CHECK(std::all_of(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(480 * frameBytes),
                          [](unsigned char b) { return b == 0; }));
        CHECK(std::all_of(out.begin() + static_cast<std::ptrdiff_t>(480 * frameBytes), out.end(),
                          [](unsigned char b) { return b == 0xAB; }));
        // 꺼낼 480 + 목표 992(20ms + lookahead 32)가 쌓이면 흐름이 시작한다
        ToneFeeder tone(1000.0, kRate, 2, 0.5f);
        p.pushCapture(tone.next(1472).data(), 1472, false);
        p.render(out.data(), 480);
        CHECK(p.stats().flowing);
        CHECK(std::any_of(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(480 * frameBytes),
                          [](unsigned char b) { return b != 0; }));
        CHECK(std::all_of(out.begin() + static_cast<std::ptrdiff_t>(480 * frameBytes), out.end(),
                          [](unsigned char b) { return b == 0xAB; }));
    }
}

SM_TEST(pipeline_volume_ramp_no_click) {
    MirrorPipeline p;
    CHECK(p.configure(stereoConfig()));
    ToneFeeder tone(1000.0, kRate, 2, 0.5f);
    const size_t block = 480;
    const size_t before = 100;  // 1초 뒤에 볼륨을 바꾼다
    const size_t after = 50;
    std::vector<float> rec;
    rec.reserve((before + after) * block * 2);
    std::vector<float> out(block * 2);
    for (size_t i = 0; i < before + after; ++i) {
        if (i == before) p.setVolume(0.2f);
        p.pushCapture(tone.next(block).data(), block, false);
        p.render(out.data(), block);
        rec.insert(rec.end(), out.begin(), out.end());
    }
    CHECK_EQ(p.stats().underruns, uint64_t{0});
    const size_t change = before * block;  // 볼륨을 바꾼 뒤 첫 출력 프레임
    // 램프 전 정상 구간(0.5~1초)과 바꾼 뒤 100ms의 연속 표본 차이 최댓값
    const double preMax = maxStep(rec, 2, 0, change / 2, change);
    const double rampMax = maxStep(rec, 2, 0, change, change + 4800);
    CHECK(preMax > 0.06);  // 0.5 진폭 1kHz면 약 0.065
    CHECK(rampMax <= preMax + 0.01);
    // 바꾸고 30ms 뒤 진폭은 0.1 (RMS x sqrt2, 100ms 구간)
    const double amp = rms(rec.data() + (change + 1440) * 2, 4800, 2, 0) * std::sqrt(2.0);
    CHECK_NEAR(amp, 0.1, 0.005);
    // 같은 값을 다시 불러도 램프를 다시 시작하지 않는다
    p.setVolume(0.2f);
    p.pushCapture(tone.next(block).data(), block, false);
    p.render(out.data(), block);
    CHECK_NEAR(rms(out.data(), block, 2, 0) * std::sqrt(2.0), 0.1, 0.005);
    // [0,1] 밖의 값은 자른다: -1은 0. 20ms(960프레임) 램프가 끝난 세 번째 블록은 무음
    p.setVolume(-1.0f);
    for (int i = 0; i < 3; ++i) {
        p.pushCapture(tone.next(block).data(), block, false);
        p.render(out.data(), block);
    }
    CHECK_NEAR(rms(out.data(), block, 2, 0), 0.0, 1e-7);
}

SM_TEST(pipeline_44k_int16_stereo_to_48k_float_71) {
    PipelineConfig cfg;
    cfg.input = StreamFormat{44100, 2, 0, SampleType::Int16};
    cfg.output = StreamFormat{48000, 8, 0x63F, SampleType::Float32};
    cfg.targetBufferMs = kTargetMs;
    MirrorPipeline p;
    CHECK(p.configure(cfg));

    const size_t inBlock = 441;
    const size_t outBlock = 480;
    const uint16_t outCh = 8;
    const size_t cycles = 3000;        // 30초
    const size_t measureCycles = 100;  // 마지막 1초를 잰다 (클럭 보정이 자리 잡은 뒤)
    ToneFeeder tone(1000.0, 44100.0, 2, 0.5f);
    std::vector<int16_t> in(inBlock * 2);
    std::vector<float> out(outBlock * outCh);
    std::vector<float> rec;
    rec.reserve(measureCycles * outBlock * outCh);
    for (size_t i = 0; i < cycles; ++i) {
        const std::vector<float>& f = tone.next(inBlock);
        sm::fromFloat(f.data(), SampleType::Int16, in.data(), inBlock * 2);  // 장치 바이트 (Int16)
        p.pushCapture(in.data(), inBlock, false);
        p.render(out.data(), outBlock);
        if (i >= cycles - measureCycles) rec.insert(rec.end(), out.begin(), out.end());
    }
    const PipelineStats s = p.stats();
    CHECK_EQ(s.underruns, uint64_t{0});
    CHECK_EQ(s.overflows, uint64_t{0});
    const size_t frames = rec.size() / outCh;
    const double expect = 0.5 / std::sqrt(2.0);
    CHECK_BETWEEN(toDb(rms(rec.data(), frames, outCh, 0) / expect), -0.2, 0.2);  // FL
    CHECK_BETWEEN(toDb(rms(rec.data(), frames, outCh, 1) / expect), -0.2, 0.2);  // FR
    for (uint16_t ch = 2; ch < outCh; ++ch) CHECK(rms(rec.data(), frames, outCh, ch) < 1e-6);
    const SineFit fit = fitSine(rec.data(), frames, outCh, 0, 1000.0, 48000.0);
    CHECK_NEAR(fit.freq, 1000.0, 0.5);
    std::ostringstream os;
    os.precision(6);
    os << "    info 44k_to_71: freq " << fit.freq << " Hz, snr " << fit.snrDb << " dB, drift " << s.driftPpm
       << " ppm, buffered " << s.bufferedMs << " ms";
    std::printf("%s\n", os.str().c_str());
}

SM_TEST(pipeline_downmix_71_to_stereo_limits_peaks) {
    // 7.1 -> 스테레오 다운믹스는 -3dB로 줄여도 한 출력에 2.207배가 더해진다. 8채널 모두에 같은
    // -6dBFS(0.5) 사인을 넣으면 1.10이 되어, 리미터가 없으면 출력 변환(fromFloat)이 1에서 하드 클리핑한다.
    // 출력 표본은 처음부터 끝까지 모두 리미터 상한(0.98) 안에 있어야 하고, 소리는 나야 한다.
    MirrorPipeline p;
    CHECK(p.configure(downmix71Config()));
    ToneFeeder tone(1000.0, kRate, 8, 0.5f);
    std::vector<float> rec;
    pumpBlocks(p, tone, 200, rec);  // 2초
    CHECK_EQ(p.stats().underruns, uint64_t{0});
    CHECK(p.stats().flowing);
    CHECK(peakAbs(rec.data(), rec.size(), 1, 0) <= kLimitCeiling + 1e-6);

    // 마지막 1초: 피크는 상한까지 눌리고(무음이 아님), 이득이 천천히 돌아와 찌그러짐이 적다
    // (하드 클리핑이면 SNR이 약 26dB)
    const size_t frames = rec.size() / 2;
    CHECK(frames > 48000);
    if (frames <= 48000) return;
    const float* tail = rec.data() + (frames - 48000) * 2;
    for (uint16_t ch = 0; ch < 2; ++ch) {
        CHECK_BETWEEN(peakAbs(tail, 48000, 2, ch), kLimitCeiling - 0.01, kLimitCeiling + 1e-6);
        const SineFit fit = fitSine(tail, 48000, 2, ch, 1000.0, kRate);
        CHECK_BETWEEN(fit.amplitude, kLimitCeiling - 0.01, kLimitCeiling + 1e-3);
        CHECK(fit.snrDb >= 50.0);
        std::ostringstream os;
        os.precision(6);
        os << "    info downmix71_limit ch" << ch << ": amp " << fit.amplitude << ", snr " << fit.snrDb << " dB";
        std::printf("%s\n", os.str().c_str());
    }
}

SM_TEST(pipeline_without_downmix_keeps_peaks) {
    // 다운믹스가 아니면(identity, 모노 -> 스테레오, 스테레오 -> 7.1 업믹스) 리미터를 걸지 않는다.
    // 0.95 사인은 크기 그대로(±0.5%)이고, 0.995 사인도 리미터 상한 0.98로 눌리지 않는다.
    struct Route {
        uint16_t inCh;
        uint32_t inMask;
        uint16_t outCh;
        uint32_t outMask;
    };
    const Route routes[3] = {{2, 0x3u, 2, 0x3u}, {1, 0u, 2, 0x3u}, {2, 0x3u, 8, 0x63Fu}};
    const float amps[2] = {0.95f, 0.995f};
    for (const Route& r : routes) {
        for (const float amp : amps) {
            PipelineConfig cfg = stereoConfig();
            cfg.input = StreamFormat{48000, r.inCh, r.inMask, SampleType::Float32};
            cfg.output = StreamFormat{48000, r.outCh, r.outMask, SampleType::Float32};
            MirrorPipeline p;
            CHECK(p.configure(cfg));
            ToneFeeder tone(1000.0, kRate, r.inCh, amp);
            std::vector<float> rec;
            pumpBlocks(p, tone, 200, rec);
            CHECK_EQ(p.stats().underruns, uint64_t{0});
            const size_t frames = rec.size() / r.outCh;
            CHECK(frames > 48000);
            if (frames <= 48000) continue;
            const float* tail = rec.data() + (frames - 48000) * r.outCh;
            const double a = static_cast<double>(amp);
            // FL: 입력 그대로
            const SineFit fit = fitSine(tail, 48000, r.outCh, 0, 1000.0, kRate);
            CHECK_BETWEEN(fit.amplitude, a * 0.995, a * 1.005);
            CHECK_BETWEEN(peakAbs(tail, 48000, r.outCh, 0), a * 0.995, a * 1.005);
            CHECK(fit.snrDb >= 75.0);
        }
    }
}

SM_TEST(pipeline_downmix_limiter_releases_in_80ms) {
    // 7.1 -> 스테레오. 큰 소리(0.5, 출력 피크 1.10)에서 리미터 이득은 g0 = 0.98 / 1.10 = 0.888까지 내려간다.
    // 작은 소리(0.1, 출력 피크 0.22)로 바뀌면 g는 시간 상수 80ms로 1까지 돌아온다:
    // g(t) = 1 - (1 - g0) x exp(-t / 80ms). 진폭은 10ms(10주기) 창의 RMS로 잰다.
    MirrorPipeline p;
    CHECK(p.configure(downmix71Config()));
    ToneFeeder tone(1000.0, kRate, 8, 0.5f);
    std::vector<float> rec;
    pumpBlocks(p, tone, 50, rec);  // 큰 소리 0.5초
    tone.setAmp(0.1f);
    pumpBlocks(p, tone, 60, rec);  // 작은 소리 0.6초
    CHECK_EQ(p.stats().underruns, uint64_t{0});

    // 큰 소리가 끝난 곳 = 0번 채널에서 |x| > 0.5인 마지막 프레임 (작은 소리의 피크는 0.22)
    const size_t frames = rec.size() / 2;
    size_t last = 0;
    for (size_t n = 0; n < frames; ++n) {
        if (std::fabs(rec[n * 2]) > 0.5f) last = n;
    }
    CHECK(last > 24000);
    const double quiet = 0.1 * kRowGain71;                 // 작은 소리의 리미터 없는 진폭 (0.2207)
    const double g0 = kLimitCeiling / (0.5 * kRowGain71);  // 0.888
    // [from, from + 10ms) 창의 평균 이득 예상값
    const auto expectGain = [g0](double fromSec) {
        double sum = 0.0;
        for (int k = 0; k < 480; ++k) {
            const double t = fromSec + static_cast<double>(k) / kRate;
            sum += 1.0 - (1.0 - g0) * std::exp(-t / kLimitReleaseSec);
        }
        return sum / 480.0;
    };
    const double at5 = toneAmpAt(rec, 2, last + 240) / quiet;     // 5~15ms
    const double at75 = toneAmpAt(rec, 2, last + 3600) / quiet;   // 75~85ms
    const double at400 = toneAmpAt(rec, 2, last + 19200) / quiet;  // 400~410ms
    CHECK_NEAR(at5, expectGain(0.005), 0.005);    // 아직 눌려 있다 (약 0.90)
    CHECK_NEAR(at75, expectGain(0.075), 0.005);   // 약 0.959 (40ms면 0.985, 160ms면 0.93)
    CHECK_NEAR(at400, 1.0, 0.002);                // 다 돌아왔다
    std::ostringstream os;
    os.precision(5);
    os << "    info limiter_release: gain at 5ms " << at5 << " (expect " << expectGain(0.005) << "), 75ms " << at75
       << " (expect " << expectGain(0.075) << "), 400ms " << at400;
    std::printf("%s\n", os.str().c_str());

    // reset 뒤에는 이득 1에서 시작한다. priming 동안에는 리미터가 돌지 않으므로 reset과 흐름 시작이 1로 되돌린다
    // (underrun 뒤 다시 흐를 때, 흐르는 중 다시 맞추기·넘침 뒤는 pipeline_downmix_limiter_restarts_at_unity_after_underrun,
    //  _after_resync, _after_overflow가 본다)
    tone.setAmp(0.5f);
    pumpBlocks(p, tone, 20, rec);  // 다시 눌러 둔다
    p.reset();
    tone.setAmp(0.1f);
    std::vector<float> after;
    pumpBlocks(p, tone, 20, after);
    size_t first = 0;  // 흐름이 다시 시작된 첫 소리 (5ms 페이드인의 시작)
    while (first < after.size() / 2 && after[first * 2] == 0.0f) ++first;
    CHECK(first < 4800);
    CHECK_NEAR(toneAmpAt(after, 2, first + 300) / quiet, 1.0, 0.005);  // 페이드인 뒤 10ms
}

SM_TEST(pipeline_downmix_limiter_restarts_at_unity_after_underrun) {
    // 7.1 -> 스테레오. 큰 소리(0.9, 출력 피크 1.99)가 리미터 이득을 0.49까지 누른 채 패킷이 끊겨 underrun이 난다.
    // priming 동안에는 리미터가 돌지 않아 이득이 멈춰 있으므로, 흐름을 다시 시작할 때 1로 되돌려야 한다.
    // 되돌리지 않으면 다시 시작한 작은 소리(0.1)가 처음 수백 ms 눌린다 (고치기 전: 페이드인 직후 0.61, 300ms 뒤 0.99).
    MirrorPipeline p;
    CHECK(p.configure(downmix71Config()));
    ToneFeeder tone(1000.0, kRate, 8, 0.9f);
    std::vector<float> rec;
    pumpBlocks(p, tone, 100, rec);  // 큰 소리 1초
    CHECK(p.stats().flowing);

    // 패킷 없이 render만 한다. 채움(목표 992 = 960 + lookahead 32)을 다 꺼내면 underrun 1번, priming으로 돌아간다
    std::vector<float> out(480 * 2);
    for (int i = 0; i < 5; ++i) p.render(out.data(), 480);
    CHECK_EQ(p.stats().underruns, uint64_t{1});
    CHECK(!p.stats().flowing);

    // 작은 소리로 다시 흘린다. 꺼낼 480 + 목표 992가 쌓인 render에서 흐름이 다시 시작하고, 그 render의
    // 첫 프레임이 5ms(240프레임) 페이드인의 시작이다. 시작 시점은 lookahead에 따라 달라지므로 계산하지 않고 찾는다
    tone.setAmp(0.1f);
    std::vector<float> after;
    size_t restart = 0;
    bool restarted = false;
    for (int i = 0; i < 40; ++i) {
        const size_t blockStart = after.size() / 2;
        pumpBlocks(p, tone, 1, after);
        if (!restarted && p.stats().flowing) {
            restarted = true;
            restart = blockStart;
        }
    }
    CHECK(restarted);
    CHECK_EQ(p.stats().underruns, uint64_t{1});
    const double quiet = 0.1 * kRowGain71;                            // 작은 소리의 리미터 없는 진폭 (0.2207)
    const double gain = toneAmpAt(after, 2, restart + 300) / quiet;  // 페이드인 뒤 6.25~16.25ms
    CHECK_NEAR(gain, 1.0, 0.005);
    std::ostringstream os;
    os.precision(5);
    os << "    info limiter_restart: gain after fade-in " << gain << ", restart at frame " << restart;
    std::printf("%s\n", os.str().c_str());

    // 큰 소리로 다시 시작해도 이득 1에서 상한을 넘지 않는다 (공격은 프레임 단위로 바로 걸린다)
    for (int i = 0; i < 5; ++i) p.render(out.data(), 480);
    CHECK_EQ(p.stats().underruns, uint64_t{2});
    tone.setAmp(0.9f);
    std::vector<float> loud;
    pumpBlocks(p, tone, 20, loud);
    CHECK(p.stats().flowing);
    CHECK_BETWEEN(peakAbs(loud.data(), loud.size(), 1, 0), kLimitCeiling - 0.01, kLimitCeiling + 1e-6);
}

SM_TEST(pipeline_downmix_limiter_restarts_at_unity_after_resync) {
    // 5.1 -> 스테레오. 큰 소리(0.9)가 리미터 이득을 0.64까지 누른 뒤 render가 멈춘다 (엔진 render 스레드가 멈춰
    // 대상 장치가 굶은 경우). 그동안 작은 소리(0.1)가 100ms 쌓이고 엔진이 noteDiscontinuity를 부르면, 다음 render는
    // 흐르는 채로 목표까지 버리고(다시 맞추기) 5ms 페이드인으로 다시 시작한다. 페이드인은 끊긴 뒤 새로 시작하는
    // 소리라 리미터 이득도 1에서 시작해야 한다. 이어 가면 새 소리가 처음 수백 ms 눌린다
    // (고치기 전: 페이드인 직후 약 0.68, 시간 상수 80ms로 돌아온다).
    MirrorPipeline p;
    CHECK(p.configure(downmix51Config()));
    ToneFeeder tone(1000.0, kRate, 6, 0.9f);
    pressLimiter51(p, tone);

    tone.setAmp(0.1f);
    const size_t queued = 100 * 48;  // 100ms (목표보다 많고 넘침 여유 200ms보다 적다)
    p.pushCapture(tone.next(queued).data(), queued, false);
    p.noteDiscontinuity();
    std::vector<float> after;
    pumpBlocks(p, tone, 1, after);  // 다시 맞추는 render. 첫 프레임이 5ms(240프레임) 페이드인의 시작이다
    const PipelineStats s = p.stats();
    CHECK_EQ(s.discontinuities, uint64_t{1});
    CHECK_EQ(s.overflows, uint64_t{0});
    CHECK_EQ(s.underruns, uint64_t{0});
    CHECK(s.flowing);
    CHECK_BETWEEN(p.bufferedMs(), kFlowTargetMs - 1.0, kFlowTargetMs + 1.0);  // 목표까지 버렸다
    pumpBlocks(p, tone, 2, after);
    const double quiet = 0.1 * kRowGain51;                // 작은 소리의 리미터 없는 진폭 (0.1707)
    const double gain = toneAmpAt(after, 2, 240) / quiet;  // 페이드인이 끝난 바로 뒤 10ms (5~15ms)
    CHECK_NEAR(gain, 1.0, 0.005);
    std::ostringstream os;
    os.precision(5);
    os << "    info limiter_resync: gain after fade-in " << gain;
    std::printf("%s\n", os.str().c_str());

    // 큰 소리로 다시 맞춰도 이득 1에서 상한을 넘지 않는다 (공격은 프레임 단위로 바로 걸린다)
    tone.setAmp(0.9f);
    p.pushCapture(tone.next(queued).data(), queued, false);
    p.noteDiscontinuity();
    std::vector<float> loud;
    pumpBlocks(p, tone, 20, loud);
    CHECK_EQ(p.stats().discontinuities, uint64_t{2});
    CHECK_EQ(p.stats().underruns, uint64_t{0});
    CHECK(p.stats().flowing);
    CHECK_BETWEEN(peakAbs(loud.data(), loud.size(), 1, 0), kLimitCeiling - 0.01, kLimitCeiling + 1e-6);
}

SM_TEST(pipeline_downmix_limiter_restarts_at_unity_after_overflow) {
    // 5.1 -> 스테레오. 다시 맞추기와 같이 큰 소리(0.9)로 리미터 이득을 누른 뒤 render 없이 작은 소리(0.1)가 300ms
    // 쌓이면, 다음 render가 넘침(목표 + 200ms 초과)을 세고 목표까지 버린 뒤 5ms 페이드인으로 다시 시작한다.
    // 이때도 리미터 이득은 1에서 시작해야 한다 (고치기 전: 페이드인 직후 약 0.68).
    MirrorPipeline p;
    CHECK(p.configure(downmix51Config()));
    ToneFeeder tone(1000.0, kRate, 6, 0.9f);
    pressLimiter51(p, tone);

    tone.setAmp(0.1f);
    const size_t queued = 300 * 48;  // 300ms
    p.pushCapture(tone.next(queued).data(), queued, false);
    std::vector<float> after;
    pumpBlocks(p, tone, 1, after);  // 넘침을 세고 맞추는 render. 첫 프레임이 5ms(240프레임) 페이드인의 시작이다
    const PipelineStats s = p.stats();
    CHECK_EQ(s.overflows, uint64_t{1});
    CHECK_EQ(s.discontinuities, uint64_t{0});
    CHECK_EQ(s.underruns, uint64_t{0});
    CHECK(s.flowing);
    CHECK_BETWEEN(p.bufferedMs(), kFlowTargetMs - 1.0, kFlowTargetMs + 1.0);  // 목표까지 버렸다
    pumpBlocks(p, tone, 2, after);
    const double quiet = 0.1 * kRowGain51;                // 작은 소리의 리미터 없는 진폭 (0.1707)
    const double gain = toneAmpAt(after, 2, 240) / quiet;  // 페이드인이 끝난 바로 뒤 10ms (5~15ms)
    CHECK_NEAR(gain, 1.0, 0.005);
    std::ostringstream os;
    os.precision(5);
    os << "    info limiter_overflow: gain after fade-in " << gain;
    std::printf("%s\n", os.str().c_str());

    // 큰 소리로 넘쳐도 이득 1에서 상한을 넘지 않는다 (공격은 프레임 단위로 바로 걸린다)
    tone.setAmp(0.9f);
    p.pushCapture(tone.next(queued).data(), queued, false);
    std::vector<float> loud;
    pumpBlocks(p, tone, 20, loud);
    CHECK_EQ(p.stats().overflows, uint64_t{2});
    CHECK_EQ(p.stats().underruns, uint64_t{0});
    CHECK(p.stats().flowing);
    CHECK_BETWEEN(peakAbs(loud.data(), loud.size(), 1, 0), kLimitCeiling - 0.01, kLimitCeiling + 1e-6);
}

// ---------------------------------------------------------------------------
// 장시간 시뮬레이션 (pipeline_sim)
// ---------------------------------------------------------------------------

SM_TEST(pipeline_steady_state_drift_30min) {
    SimSpec s = longSim(1800.0);
    s.srcPpm = 80.0;
    s.dstPpm = -60.0;
    s.statsFromSec = 120.0;
    const SimResult r = runSim(s);
    printSim("steady_30min", r);
    CHECK_EQ(r.underruns, uint64_t{0});
    CHECK_EQ(r.overflows, uint64_t{0});
    CHECK_EQ(r.discontinuities, uint64_t{0});
    CHECK_EQ(r.deviceStarved, uint64_t{0});
    checkFillRange(r, kTargetMs - kFillTolMs, kTargetMs + kFillTolMs);
}

SM_TEST(pipeline_long_idle_then_tone) {
    SimSpec s = longSim(610.0);
    s.events.push_back(SimEvent{0.0, 600.0, SimEvent::SilentPackets});
    s.toneAmp = 0.25f;
    s.recordFromSec = 600.2;
    s.recordSeconds = 2.0;
    const SimResult r = runSim(s);
    printSim("long_idle", r);
    CHECK_EQ(r.underruns, uint64_t{0});
    CHECK_EQ(r.overflows, uint64_t{0});
    const size_t frames = r.recorded.size() / 2;
    CHECK(frames > 90000);
    const double expect = 0.25 / std::sqrt(2.0);
    CHECK_BETWEEN(toDb(rms(r.recorded.data(), frames, 2, 0) / expect), -0.5, 0.5);
    checkFillRange(r, kTargetMs - kFillTolMs, kTargetMs + kFillTolMs);
}

SM_TEST(pipeline_no_packets_then_resume) {
    SimSpec s = longSim(40.0);
    s.events.push_back(SimEvent{30.0, 35.0, SimEvent::NoPackets});
    const SimResult r = runSim(s);
    printSim("no_packets", r);
    CHECK_EQ(r.underruns, uint64_t{1});
    CHECK(r.finalStats.flowing);
    CHECK_EQ(r.overflows, uint64_t{0});
    CHECK_EQ(r.finalStats.overflows, uint64_t{0});
}

SM_TEST(pipeline_recovers_from_stall) {
    SimSpec s = longSim(70.0);
    s.events.push_back(SimEvent{60.0, 60.3, SimEvent::RenderStall});
    s.statsFromSec = 61.5;
    const SimResult r = runSim(s);
    printSim("stall_300ms", r);
    CHECK_EQ(r.finalStats.overflows, uint64_t{1});
    CHECK_EQ(r.overflows, uint64_t{0});
    checkFillRange(r, kTargetMs - kFillTolMs, kTargetMs + kFillTolMs);
    // (계획서보다 엄격) 넘침을 정리한 render가 굶은 대상 장치를 다시 채워도 모자람이 없어야 한다
    CHECK_EQ(r.finalStats.underruns, uint64_t{0});
}

SM_TEST(pipeline_small_stall_resyncs_immediately) {
    SimSpec s = longSim(70.0);
    s.events.push_back(SimEvent{60.0, 60.1, SimEvent::RenderStall});
    s.statsFromSec = 60.5;
    const SimResult r = runSim(s);
    printSim("stall_100ms", r);
    CHECK_EQ(r.finalStats.overflows, uint64_t{0});
    CHECK(r.finalStats.discontinuities >= 1u);
    checkFillRange(r, kTargetMs - kFillTolMs, kTargetMs + kFillTolMs);
    // (계획서보다 엄격) 다시 맞춘 바로 그 render에서 모자람이 생기면 안 된다
    CHECK_EQ(r.finalStats.underruns, uint64_t{0});
}

SM_TEST(pipeline_keeps_learned_drift_after_stall) {
    // 두 장치의 클럭 차이(400ppm)를 4분 동안 배운 뒤 1초 멈춤이 온다. 다시 맞춘 뒤에도
    // 배운 비율로 이어 가야 채움이 처지지 않는다. (비율을 0부터 다시 배우면 비례항만큼,
    // 약 400ppm x 10초 = 4ms 처진다)
    SimSpec s = longSim(300.0);
    s.srcPpm = -200.0;
    s.dstPpm = 200.0;
    s.events.push_back(SimEvent{240.0, 241.0, SimEvent::RenderStall});
    s.statsFromSec = 241.5;
    const SimResult r = runSim(s);
    printSim("learned_after_stall", r);
    CHECK(r.finalStats.discontinuities + r.finalStats.overflows >= 1u);
    CHECK_EQ(r.finalStats.underruns, uint64_t{0});
    checkFillRange(r, kTargetMs - kFillTolMs, kTargetMs + kFillTolMs);
    CHECK_NEAR(r.finalStats.driftPpm, -400.0, 40.0);
}

SM_TEST(pipeline_startup_robust_across_seeds) {
    // (계획서에 없는 추가 검사) 시작 순간의 패킷·렌더 순서는 지터에 따라 달라진다.
    // seed 하나만 보면 운에 따라 통과할 수 있어서, 여러 seed에서 처음부터 모자람이 없고
    // 2초 뒤 채움이 목표 +-12ms 안인지 본다.
    for (uint32_t seed = 1; seed <= 8; ++seed) {
        SimSpec s = longSim(20.0);
        s.srcPpm = 40.0;
        s.seed = seed;
        const SimResult r = runSim(s);
        CHECK_EQ(r.finalStats.underruns, uint64_t{0});
        CHECK_EQ(r.finalStats.overflows, uint64_t{0});
        checkFillRange(r, kTargetMs - kFillTolMs, kTargetMs + kFillTolMs);
    }
}

SM_TEST(pipeline_without_capture_lag_stays_stable) {
    SimSpec s = longSim(600.0);
    s.useCaptureLag = false;
    s.srcPpm = 150.0;
    s.statsFromSec = 120.0;
    const SimResult r = runSim(s);
    printSim("no_lag", r);
    CHECK_EQ(r.underruns, uint64_t{0});
    CHECK_EQ(r.overflows, uint64_t{0});
    CHECK_EQ(r.deviceStarved, uint64_t{0});
    checkFillRange(r, kTargetMs - 15.0, kTargetMs + 25.0);
}

SM_TEST(pipeline_snr_with_drift) {
    SimSpec s;
    s.cfg = stereoConfig();
    s.cfg.resamplerTaps = 64;
    s.srcPpm = 100.0;
    s.seconds = 62.0;
    s.recordFromSec = 60.0;
    s.recordSeconds = 1.0;
    const SimResult r = runSim(s);
    printSim("snr_drift", r);
    const size_t frames = r.recorded.size() / 2;
    CHECK(frames > 47000);
    // 원본 클럭이 100ppm 빠르므로 대상 장치에서 톤은 1000 x (1 + 100e-6) Hz
    const SineFit fit = fitSine(r.recorded.data(), frames, 2, 0, 1000.0 * (1.0 + 100e-6), kRate);
    std::ostringstream os;
    os.precision(8);
    os << "    info snr_drift: snr " << fit.snrDb << " dB, freq " << fit.freq << " Hz";
    std::printf("%s\n", os.str().c_str());
    CHECK(fit.snrDb >= 60.0);
    CHECK_EQ(r.underruns, uint64_t{0});
}

SM_TEST(pipeline_reports_latency) {
    SimSpec s = longSim(120.0);
    s.srcPpm = 50.0;
    s.dstPpm = -30.0;
    const SimResult r = runSim(s);
    printSim("reports_latency", r);
    CHECK(r.finalStats.flowing);
    CHECK_NEAR(r.finalStats.bufferedMs, kTargetMs, 5.0);
    CHECK_NEAR(r.finalStats.driftPpm, 80.0, 20.0);
}

// ---------------------------------------------------------------------------
// 엔진과 같은 설정의 시뮬레이션 (리뷰 DSP-3, DSP-1의 회귀 테스트)
// lag는 엔진 식((지금 - 마지막 패킷 첫 프레임의 보고 시각) x inRate - 그 패킷 프레임 수)으로 재고
// 엔진처럼 LagGuard를 거친다. 위의 긴 시뮬레이션(taps 16, 이상적인 lag, '보통'만)이 못 잡는
// lag 치우침·묶음 도착을 본다.
// ---------------------------------------------------------------------------

SM_TEST(pipeline_engine_like_no_underruns) {
    // 지연 모드 3가지 x 형식 2가지 x 조건 3가지. 조건:
    //   jitter2 - 패킷 도착·렌더 이벤트 지터 2ms
    //   bias10  - 보고된 패킷 타임스탬프가 실제보다 10ms 이르다 (측정 lag가 10ms 크다), 지터 1ms
    //   burst2  - 패킷이 두 개씩 묶여 한꺼번에 온다, 지터 1ms
    // 기본 seed 하나만 보고, 처음 5초는 세지 않는다 (여러 seed는 아래 startup·low_8k_burst 테스트가 본다).
    // 알려진 한계: 묶음 도착(burst2)은 '짧게'·'보통'에서 seed에 따라 흐름을 시작한 직후(처음 0.5초 안)
    // 모자람이 몇 번 난다 (seed 1~10 가운데 3~4개에서 1~4번). lag를 아예 쓰지 않아도(useCaptureLag = false)
    // seed마다 같은 때 같은 횟수로 나므로 LagGuard 문제가 아니고, 그 뒤 120초까지는 끊기지 않는다.
    // (예전의 low/8k1/burst2 8~9초 무렵 모자람은 목표 채움에 리샘플러 lookahead를 더해 고쳤다)
    struct Mode {
        const char* name;
        sm::LatencyMode mode;
    };
    struct Input {
        const char* name;
        StreamFormat format;
    };
    struct Condition {
        const char* name;
        double jitterMs;
        double biasMs;
        int burst;
    };
    const Mode modes[3] = {
        {"low", sm::LatencyMode::Low}, {"normal", sm::LatencyMode::Normal}, {"stable", sm::LatencyMode::Stable}};
    const Input inputs[2] = {{"48k2", StreamFormat{48000, 2, 0x3, SampleType::Float32}},
                             {"8k1", StreamFormat{8000, 1, 0, SampleType::Float32}}};
    const Condition conditions[3] = {{"jitter2", 2.0, 0.0, 1}, {"bias10", 1.0, 10.0, 1}, {"burst2", 1.0, 0.0, 2}};
    for (const Mode& m : modes) {
        for (const Input& in : inputs) {
            for (const Condition& c : conditions) {
                SimSpec s = engineLikeSim(m.mode, in.format, kEngineLikeSeconds);
                s.jitterMs = c.jitterMs;
                s.lagBiasMs = c.biasMs;
                s.burst = c.burst;
                const SimResult r = runSim(s);
                const std::string name = std::string(m.name) + "/" + in.name + "/" + c.name;
                printEngineSim(name, r);
                checkEngineSimClean(name, r, __FILE__, __LINE__);
            }
        }
    }
}

SM_TEST(pipeline_engine_like_startup_no_underruns) {
    // 처음 측정 기간(LagGuard::kProbationSec)의 회귀 테스트. 보고된 타임스탬프가 10ms 이르면(bias10) 측정 lag가
    // 상한을 넘어 LagGuard가 곧 끈다. 세션을 시작하자마자 lag를 쓰면 흐름이 버퍼를 lag만큼 덜 쌓은 채 시작하고,
    // 끈 순간 total이 그만큼 줄어 모자랐다 (고치기 전: '짧게'·'보통' 모두 seed 1~10 가운데 3, 7, 8, 10에서
    // 처음 1초 안에 1번). 처음 1초는 재기만 하고 lag 0을 쓰므로 시작부터 끊기지 않아야 하고,
    // lag는 측정 기간 안에 꺼져 한 번도 쓰지 않는다.
    struct Mode {
        const char* name;
        sm::LatencyMode mode;
    };
    const Mode modes[2] = {{"low", sm::LatencyMode::Low}, {"normal", sm::LatencyMode::Normal}};
    for (const Mode& m : modes) {
        for (uint32_t seed = 1; seed <= 10; ++seed) {
            SimSpec s = engineLikeSim(m.mode, StreamFormat{48000, 2, 0x3, SampleType::Float32}, 3.0);
            s.jitterMs = 1.0;
            s.lagBiasMs = 10.0;
            s.seed = seed;
            s.statsFromSec = 0.0;
            const SimResult r = runSim(s);
            checkEngineSimClean(std::string(m.name) + "/48k2/bias10/seed" + std::to_string(seed), r, __FILE__,
                                __LINE__);
            CHECK(r.lagOff);
            CHECK(r.lagOffReason == sm::LagOffReason::OutOfRange);
            CHECK(r.lagOffAtSec < sm::LagGuard::kProbationSec);
            CHECK(!r.lagApplied);
        }
    }
}

SM_TEST(pipeline_engine_like_low_8k_burst_across_seeds) {
    // 목표 채움에 리샘플러 lookahead를 더한 것의 회귀 테스트. 8kHz 입력은 lookahead(64탭 / 2 = 32프레임)가 4ms라,
    // 목표가 설정 목표('짧게' 15ms)뿐이면 다음 pull에 실제로 남는 여유가 15 - 4 = 11ms다. 패킷이 두 개씩 묶여
    // 오면(burst2) 렌더 이벤트와 묶음 도착이 지터 안에서 겹치는 동안 여유가 바닥나 끊겼다
    // (고치기 전: seed 1~10 가운데 5~10에서 7~10초 사이에 1번씩). 처음 5초는 보지 않는다
    // (묶음 도착의 시작 모자람은 lag와 무관한 한계다. pipeline_engine_like_no_underruns 참고).
    for (uint32_t seed = 1; seed <= 10; ++seed) {
        SimSpec s = engineLikeSim(sm::LatencyMode::Low, StreamFormat{8000, 1, 0, SampleType::Float32}, 15.0);
        s.jitterMs = 1.0;
        s.burst = 2;
        s.seed = seed;
        const SimResult r = runSim(s);
        checkEngineSimClean("low/8k1/burst2/seed" + std::to_string(seed), r, __FILE__, __LINE__);
    }
}

SM_TEST(pipeline_biased_lag_underruns_without_guard) {
    // 안전장치가 필요한 이유: 보고된 타임스탬프가 10ms 이르면 lag를 10ms 크게 재고, 파이프라인은
    // total = buffered + lag를 목표에 맞추느라 실제 버퍼를 그만큼 덜 쌓아 끊긴다 (보통, 48kHz).
    // 같은 조건에서 안전장치를 켜면 끊김이 없다 (pipeline_engine_like_no_underruns의 normal/48k2/bias10).
    SimSpec s = engineLikeSim(sm::LatencyMode::Normal, StreamFormat{48000, 2, 0x3, SampleType::Float32},
                              kEngineLikeSeconds);
    s.jitterMs = 1.0;
    s.lagBiasMs = 10.0;
    s.useLagGuard = false;
    const SimResult r = runSim(s);
    printEngineSim("normal/48k2/bias10/no-guard", r);
    CHECK(r.underruns > 0u);
    CHECK(r.minRawLagMs >= 9.0);  // bias 10ms가 raw lag에 실렸다 (실측 10.02..20.98ms)
}

SM_TEST(pipeline_lag_guard_after_packet_gap) {
    // 패킷이 5초 동안 오지 않으면 lag가 상한을 넘어 안전장치가 그 세션의 lag를 끈다.
    // 다시 들어온 뒤에는 lag 0으로 흐르고, 공백 때문에 생긴 모자람(1번) 말고는 끊기지 않아야 한다.
    SimSpec s = engineLikeSim(sm::LatencyMode::Normal, StreamFormat{48000, 2, 0x3, SampleType::Float32}, 60.0);
    s.events.push_back(SimEvent{30.0, 35.0, SimEvent::NoPackets});
    s.statsFromSec = 35.0;
    const SimResult r = runSim(s);
    printEngineSim("normal/48k2/gap5s", r);
    CHECK(r.lagOff);
    CHECK(r.lagOffReason == sm::LagOffReason::OutOfRange);
    CHECK_BETWEEN(r.lagOffAtSec, 30.0, 30.1);  // 공백이 시작되고 곧 끈다
    CHECK(r.lagApplied);                       // 그 전에는 처음 측정 기간을 지나 lag를 쓰고 있었다
    CHECK_EQ(r.finalStats.underruns, uint64_t{1});
    CHECK_EQ(r.underruns, uint64_t{0});
    CHECK_EQ(r.deviceStarved, uint64_t{0});
    CHECK(r.finalStats.flowing);
}
