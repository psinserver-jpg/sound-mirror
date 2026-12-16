// 미러 파이프라인(MirrorPipeline) 테스트 (계획서 Task 6)
// - 앞쪽: 시뮬레이터 없이 push·render를 직접 번갈아 부르는 단위 테스트
// - 뒤쪽: pipeline_sim의 장시간 시뮬레이션 (두 장치 클럭 차이, 무음, 패킷 끊김, 멈춤)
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
constexpr double kFillTolMs = 12.0;   // 시뮬레이션 채움 범위: 목표 +-12ms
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

    // 흐름은 이번 render가 꺼낼 양(480)을 빼고도 목표(960)가 남을 때 시작한다. 그 전에는 무음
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

    // 1440이 쌓이면 시작한다: 꺼낸 뒤 목표(20ms)가 남고, 5ms 페이드인이라 첫 표본은 0
    p.pushCapture(tone.next(480).data(), 480, false);
    p.render(out.data(), 480);
    CHECK(p.stats().flowing);
    CHECK_EQ(out[0], 0.0f);
    CHECK_NEAR(p.bufferedMs(), kTargetMs, 1e-9);
    CHECK_NEAR(p.stats().bufferedMs, kTargetMs, 1e-9);  // 제어기는 꺼낸 뒤 total로 시작한다
    CHECK_EQ(p.stats().driftPpm, 0.0);
    const double level = rms(out.data() + 240 * 2, 240, 2, 0);
    CHECK_NEAR(level, 0.5 / std::sqrt(2.0), 0.02);
    CHECK_EQ(p.stats().underruns, uint64_t{0});

    // lag가 있으면 그만큼 일찍 시작하고, 넘는 만큼은 버려 total = 목표에서 시작한다
    MirrorPipeline q;
    CHECK(q.configure(stereoConfig()));
    q.pushCapture(tone.next(960).data(), 960, false);
    q.render(out.data(), 480, 600.0);  // total = 960 + 600, 꺼낸 뒤 1080 -> 120 버림
    CHECK(q.stats().flowing);
    CHECK_NEAR(q.bufferedMs() * 48.0 + 600.0, 960.0, 1.0);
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
    CHECK_BETWEEN(p.bufferedMs(), kTargetMs - 12.0, kTargetMs + 1.0);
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
    CHECK_BETWEEN(p.bufferedMs(), kTargetMs - 12.0, kTargetMs + 1.0);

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
    CHECK_BETWEEN(p.bufferedMs(), kTargetMs - 1.0, kTargetMs + 1.0);
}

SM_TEST(pipeline_push_drops_oldest_when_full) {
    PipelineConfig cfg = stereoConfig();
    cfg.maxPacketFrames = 4800;  // capacity = 960 + 9600 + 4800 + 64 = 15424
    MirrorPipeline p;
    CHECK(p.configure(cfg));
    // render 없이 계속 쌓으면 capacity에서 멈추고 (가장 오래된 것을 버림) 넘침은 render 때 센다
    std::vector<float> in(4800 * 2, 0.25f);
    for (int i = 0; i < 10; ++i) p.pushCapture(in.data(), 4800, false);
    CHECK_BETWEEN(p.bufferedMs(), 15424.0 / 48.0 - 100.0, 15424.0 / 48.0);
    CHECK_EQ(p.stats().overflows, uint64_t{0});
    // 패킷이 maxPacketFrames보다 커도 나눠서 받는다
    std::vector<float> large(12000 * 2, 0.25f);
    p.reset();
    p.pushCapture(large.data(), 12000, false);
    CHECK_NEAR(p.bufferedMs(), 250.0, 1e-9);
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
        ToneFeeder tone(1000.0, kRate, 2, 0.5f);
        p.pushCapture(tone.next(1440).data(), 1440, false);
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
