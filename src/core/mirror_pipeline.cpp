// 캡처 패킷 -> 렌더 버퍼 구현 (계획서 Task 6)
//
// 용어 (모두 입력 프레임 단위)
// - buffered = resampler.bufferedFrames()
// - lag      = render 인자 captureLagFrames를 [0, maxPacketFrames]로 자른 값.
//              원본 장치가 이미 재생했지만 아직 캡처 패킷으로 오지 않은 양
// - total    = buffered + lag. 클럭 보정은 total로 한다 (패킷 주기 톱니가 없다)
// - need     = 이번 render가 꺼낼 입력 프레임 수 (frames x nominalStep x (1 + adjust))
// - 목표     = targetBufferMs + 리샘플러 lookahead(taps/2). pull 뒤 total을 목표에 맞추고, 다음 pull에는
//              need + lookahead가 있어야 하므로 targetBufferMs가 그대로 패킷 지터를 견디는 여유가 된다.
//              (targetBufferMs만 목표로 삼으면 여유가 targetBufferMs - lookahead뿐이다. 8kHz 입력은 64탭
//               lookahead가 4ms라 '짧게'(15ms)에서 패킷이 묶여 오면 끊겼다)
//
// 클럭 보정 제어기는 pull 뒤의 total을 잰다 (5번). 그래서 흐름 시작·넘침·다시 맞추기도
// "이번 render가 need만큼 꺼낸 뒤 total = 목표"가 되게 맞추고, 제어기 필터도 그 값으로 다시 맞춘다.
// 이때 제어기가 배운 클럭 차이(적분)는 지우지 않는다 (같은 두 장치라 차이는 그대로다.
//  지우면 적분 시간 상수 60초 동안 다시 배우느라 채움이 비례항만큼 처진다).
// (계획서 그대로 pull 전 값으로 맞추면 render 한 번 분량(보통 10ms, 장치가 굶은 뒤에는 25ms)이
//  모자라서, 멈춤 뒤 곧바로 underrun이 나고 제어기가 가짜 오차로 출발한다.)
//
// render 순서
//   1. 흐르는 중이면 먼저 확인한다
//      - buffered > 목표 + 여유: overflows++, total - need = 목표가 되게 버림, 5ms 페이드인, 리미터 이득 1,
//        제어기 다시 시작
//      - 아니고 다시 맞추기 요청: total - need > 목표 + 5ms이면 위와 같이 맞춤. 요청은 지운다
//      (render가 멈췄다 오면 그동안 리미터가 돌지 않아 멈추기 전에 눌린 이득이 그대로 있다)
//   2. priming 중이면: total - need >= 목표(그리고 이번 render를 채울 만큼 buffered)일 때 시작.
//      넘는 만큼은 버리고, 5ms 페이드인, 리미터 이득 1, 제어기 다시 시작. 아니면 무음
//      (priming 동안에는 리미터가 돌지 않아 underrun 때 눌린 이득이 멈춰 있다)
//      리미터 이득 1은 1·2 모두 startFadeIn이 맞춘다 (페이드인은 늘 끊긴 뒤 새로 시작하는 소리다)
//   3. pull. 모자라면 underrun: 끝 2ms 페이드아웃, 나머지 0, priming으로
//   4. 페이드인 -> 볼륨 램프 -> (다운믹스일 때) 피크 리미터 -> 출력 형식 변환
//   5. 아직 흐르면 drift.update(pull 뒤 buffered + lag, produced x nominalStep)
//      (1·2에서 맞췄으면 update 대신 drift.resetFill(pull 뒤 buffered + lag): 배운 비율로 이어 간다)
//
// 메모리 할당은 configure()에서만 한다. push·render는 할당·잠금 없이 돈다.
#include "core/mirror_pipeline.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sm {

namespace {

constexpr double kTolMs = 5.0;           // 다시 맞추기 허용 오차
constexpr double kFadeInMs = 5.0;        // 흐름 시작·넘침·다시 맞추기 뒤 페이드인
constexpr double kFadeOutMs = 2.0;       // underrun 직전 페이드아웃
constexpr double kVolumeRampMs = 20.0;   // 볼륨 선형 램프
constexpr double kRenderChunkMs = 250.0; // render 한 번에 변환하는 최대 길이 (넘으면 나눠 처리)
constexpr size_t kMinRenderChunkFrames = 1024;
constexpr double kMaxRateRatio = 1024.0;  // 리샘플러가 받아들이는 inRate/outRate 범위
constexpr double kMaxCapacityFrames = 9.0e15;  // double -> size_t 변환이 안전한 범위
constexpr double kLimiterCeiling = 0.98;    // 다운믹스 피크 리미터 상한 (출력 변환이 자르기 전에 누른다)
constexpr double kLimiterReleaseSec = 0.080;  // 리미터 이득이 1로 돌아가는 시간 상수
constexpr double kUnityGainSlack = 1e-6;  // 채널 매핑 행 이득이 1보다 이만큼 커야 리미터를 켠다

// ms -> 프레임 (반올림, 최소 1)
size_t msToFrames(double ms, double rate) {
    const double frames = std::floor(ms * rate / 1000.0 + 0.5);
    return frames < 1.0 ? size_t{1} : static_cast<size_t>(frames);
}

bool validFormat(const StreamFormat& f) {
    return f.channels > 0 && f.sampleRate > 0 && bytesPerSample(f.sampleType) > 0;
}

bool finiteNonNegative(double v) { return std::isfinite(v) && v >= 0.0; }

}  // namespace

bool MirrorPipeline::configure(const PipelineConfig& cfg) {
    cfg_ = cfg;
    configured_ = false;
    stats_ = PipelineStats{};
    flowing_ = false;
    resyncRequested_ = false;
    fadeInTotal_ = 0;
    fadeInPos_ = 0;
    finishVolumeRamp();
    limiterOn_ = false;
    limiterGain_ = 1.0;
    limiterRelease_ = 0.0;

    if (!validFormat(cfg.input) || !validFormat(cfg.output)) return false;
    if (!finiteNonNegative(cfg.targetBufferMs) || !finiteNonNegative(cfg.maxExtraMs)) return false;
    if (cfg.maxPacketFrames == 0) return false;

    const double inRate = static_cast<double>(cfg.input.sampleRate);
    const double outRate = static_cast<double>(cfg.output.sampleRate);
    const double ratio = inRate / outRate;
    if (ratio > kMaxRateRatio || ratio < 1.0 / kMaxRateRatio) return false;

    const double baseTargetFrames = cfg.targetBufferMs * inRate / 1000.0;  // 설정 목표 (lookahead 제외)
    maxExtraFrames_ = cfg.maxExtraMs * inRate / 1000.0;
    tolFrames_ = kTolMs * inRate / 1000.0;
    maxLagFrames_ = static_cast<double>(cfg.maxPacketFrames);

    // 입력 채널 -> 출력 채널 (mask 0은 기본 배치로 해석된다)
    mapper_.configure(cfg.input.channels, cfg.input.channelMask, cfg.output.channels, cfg.output.channelMask);
    // 다운믹스로 한 출력에 더해지는 이득 합이 1을 넘을 때만 리미터를 건다 (identity·업믹스는 그대로)
    limiterOn_ = static_cast<double>(mapper_.maxRowGain()) > 1.0 + kUnityGainSlack;
    limiterRelease_ = 1.0 - std::exp(-1.0 / (kLimiterReleaseSec * outRate));

    // 리샘플러: 출력 채널 수, capacity >= 목표 채움 + 넘침 여유 + 패킷 하나 + taps.
    // 목표 채움의 lookahead(taps/2)는 리샘플러가 탭 수를 맞춘 뒤(짝수, 8..256)에 정해진다.
    // 설정한 탭 수로 먼저 잡고, 리샘플러가 탭 수를 늘렸으면(0이나 홀수) 맞춘 탭 수로 한 번 더 잡는다.
    ResamplerConfig rc;
    rc.channels = cfg.output.channels;
    rc.inRate = inRate;
    rc.outRate = outRate;
    rc.taps = cfg.resamplerTaps;
    const int capacityTaps = std::max(cfg.resamplerTaps, 0);
    if (!configureResampler(rc, baseTargetFrames, capacityTaps)) return false;
    const int taps = 2 * resampler_.filterDelayFrames();
    if (taps > capacityTaps && !configureResampler(rc, baseTargetFrames, taps)) return false;
    // 받아들였는지는 무음 한 프레임을 넣어 보고 확인한 뒤 되돌린다.
    if (resampler_.pushSilence(1) != 1) return false;
    resampler_.reset();
    // 목표 채움 = 설정 목표 + lookahead. pull 뒤 total을 여기에 맞추면 다음 pull(need + lookahead)에도
    // 설정 목표만큼 여유가 남는다 (설정 목표만 맞추면 실제 여유는 설정 목표 - lookahead뿐이다)
    targetFrames_ = baseTargetFrames + static_cast<double>(resampler_.filterDelayFrames());

    DriftConfig dc;
    dc.sampleRate = inRate;
    dc.targetFrames = targetFrames_;
    drift_.configure(dc);
    resetDrift(targetFrames_);

    const size_t inCh = cfg.input.channels;
    const size_t outCh = cfg.output.channels;
    convBuf_.assign(mapper_.isIdentity() ? size_t{0} : cfg.maxPacketFrames * inCh, 0.0f);
    mapBuf_.assign(cfg.maxPacketFrames * outCh, 0.0f);
    renderChunkFrames_ = std::max(kMinRenderChunkFrames, msToFrames(kRenderChunkMs, outRate));
    outBuf_.assign(renderChunkFrames_ * outCh, 0.0f);

    inFrameBytes_ = bytesPerFrame(cfg.input);
    outFrameBytes_ = bytesPerFrame(cfg.output);
    fadeInFrames_ = msToFrames(kFadeInMs, outRate);
    fadeOutFrames_ = msToFrames(kFadeOutMs, outRate);
    volumeRampFrames_ = msToFrames(kVolumeRampMs, outRate);
    configured_ = true;
    return true;
}

void MirrorPipeline::reset() {
    resampler_.reset();
    resetDrift(targetFrames_);
    flowing_ = false;
    resyncRequested_ = false;
    fadeInTotal_ = 0;
    fadeInPos_ = 0;
    finishVolumeRamp();
    limiterGain_ = 1.0;
}

void MirrorPipeline::setVolume(float linear) {
    float v = linear;
    if (!(v > 0.0f)) v = 0.0f;  // 음수·NaN
    if (v > 1.0f) v = 1.0f;
    if (v == volumeTarget_) return;  // 같은 값을 매 주기 불러도 램프를 다시 시작하지 않는다
    volumeTarget_ = v;
    if (!configured_ || !flowing_) {
        // 무음을 내는 중이면 클릭이 날 일이 없으니 바로 바꾼다
        finishVolumeRamp();
        return;
    }
    volumeRampLeft_ = volumeRampFrames_;
    volumeStep_ = (static_cast<double>(v) - volume_) / static_cast<double>(volumeRampFrames_);
}

void MirrorPipeline::pushCapture(const void* data, size_t frames, bool silent) {
    if (!configured_ || frames == 0) return;
    if (data == nullptr) silent = true;
    const unsigned char* src = static_cast<const unsigned char*>(data);
    const size_t inCh = cfg_.input.channels;
    size_t done = 0;
    while (done < frames) {
        const size_t n = std::min(frames - done, cfg_.maxPacketFrames);
        makeRoom(n);
        if (silent) {
            resampler_.pushSilence(n);
        } else {
            const unsigned char* p = src + done * inFrameBytes_;
            if (mapper_.isIdentity()) {
                toFloat(p, cfg_.input.sampleType, mapBuf_.data(), n * inCh);
            } else {
                toFloat(p, cfg_.input.sampleType, convBuf_.data(), n * inCh);
                mapper_.process(convBuf_.data(), mapBuf_.data(), n);
            }
            resampler_.push(mapBuf_.data(), n);
        }
        done += n;
    }
}

void MirrorPipeline::noteDiscontinuity() {
    ++stats_.discontinuities;
    resyncRequested_ = true;
}

void MirrorPipeline::render(void* out, size_t frames, double captureLagFrames) {
    if (out == nullptr || frames == 0) return;
    if (!configured_) {
        // 형식을 믿을 수 없으면 출력 형식 크기만큼 0을 쓴다 (채널 0개면 0바이트)
        std::memset(out, 0, frames * static_cast<size_t>(bytesPerFrame(cfg_.output)));
        return;
    }
    double lag = captureLagFrames;
    if (!(lag > 0.0)) lag = 0.0;  // 음수·NaN
    if (lag > maxLagFrames_) lag = maxLagFrames_;

    // 흐름 시작·넘침·다시 맞추기 뒤에는 클럭 보정 제어기의 필터를 이번 render가 끝난 뒤의 total로 맞춘다.
    // 제어기는 늘 pull 뒤의 total을 재므로, 같은 시점의 값으로 맞춰야 가짜 오차가 생기지 않는다.
    // 맞춘 render는 비율 보정 없이(adjust 0) 꺼내고, 5번에서 배운 비율로 다시 시작한다.
    bool restartDrift = false;

    // 1. 흐르는 중이면 먼저 확인한다
    if (flowing_) {
        const double buffered = resampler_.bufferedFrames();
        if (buffered > targetFrames_ + maxExtraFrames_) {
            // 넘침: 이번 render 뒤 total이 목표가 되게 앞쪽을 버린다
            ++stats_.overflows;
            restartDrift = true;
            resampler_.setRatioAdjust(0.0);  // 이번 render는 보정 없이 꺼낸다 (5번에서 다시 정함)
            trimToTarget(lag, inputNeededFor(frames));
            startFadeIn();
            resyncRequested_ = false;
        } else if (resyncRequested_) {
            // 소리가 이미 끊긴 순간이라 한 번 더 건너뛰어도 티가 안 난다
            if (buffered + lag - inputNeededFor(frames) > targetFrames_ + tolFrames_) {
                restartDrift = true;
                resampler_.setRatioAdjust(0.0);
                trimToTarget(lag, inputNeededFor(frames));
                startFadeIn();
            }
            resyncRequested_ = false;
        }
    }

    // 2. priming 중이면, 이번 render가 꺼낸 뒤에도 total이 목표 이상 남을 때 흐름을 시작한다
    if (!flowing_) {
        const double buffered = resampler_.bufferedFrames();
        const double need = static_cast<double>(frames) * resampler_.nominalStep();  // 시작하면 adjust 0
        const double lookahead = static_cast<double>(resampler_.filterDelayFrames());
        if (buffered + lag - need >= targetFrames_ && buffered >= need + lookahead) {
            flowing_ = true;
            restartDrift = true;
            resampler_.setRatioAdjust(0.0);
            trimToTarget(lag, need);  // 넘는 만큼(render 한 주기 이하)은 버려 목표 지연에서 시작한다
            startFadeIn();
            resyncRequested_ = false;
        } else {
            std::memset(out, 0, frames * outFrameBytes_);
            finishVolumeRamp();
            return;
        }
    }

    // 3~4. 꺼내기 -> 페이드인 -> 볼륨 -> 출력 형식. 긴 요청은 renderChunkFrames_씩 나눈다
    const size_t outCh = cfg_.output.channels;
    unsigned char* dst = static_cast<unsigned char*>(out);
    float* buf = outBuf_.data();
    size_t produced = 0;
    bool starved = false;
    size_t left = frames;
    while (left > 0) {
        const size_t chunk = std::min(left, renderChunkFrames_);
        size_t got = 0;
        if (!starved) {
            got = resampler_.pull(buf, chunk);
            produced += got;
            if (got < chunk) {
                // 모자람: 끝을 짧게 줄이고 나머지는 무음, priming으로 돌아간다
                starved = true;
                ++stats_.underruns;
                fadeOutTail(buf, got);
                flowing_ = false;
            }
        }
        if (got < chunk) std::fill(buf + got * outCh, buf + chunk * outCh, 0.0f);
        applyGains(buf, chunk);
        if (limiterOn_) applyLimiter(buf, chunk);
        fromFloat(buf, cfg_.output.sampleType, dst, chunk * outCh);
        dst += chunk * outFrameBytes_;
        left -= chunk;
    }

    // 5. 클럭 보정 (total = pull 뒤 buffered + lag)
    if (flowing_) {
        const double total = resampler_.bufferedFrames() + lag;
        if (restartDrift) {
            resampler_.setRatioAdjust(drift_.resetFill(total));
        } else {
            const double elapsed = static_cast<double>(produced) * resampler_.nominalStep();
            resampler_.setRatioAdjust(drift_.update(total, elapsed));
        }
    }
}

PipelineStats MirrorPipeline::stats() const {
    PipelineStats s = stats_;
    s.flowing = configured_ && flowing_;
    if (configured_) {
        const double frames = flowing_ ? drift_.filteredFill() : resampler_.bufferedFrames();
        s.bufferedMs = frames * 1000.0 / static_cast<double>(cfg_.input.sampleRate);
    } else {
        s.bufferedMs = 0.0;
    }
    s.driftPpm = drift_.adjust() * 1e6;
    return s;
}

double MirrorPipeline::bufferedMs() const {
    if (!configured_) return 0.0;
    return resampler_.bufferedFrames() * 1000.0 / static_cast<double>(cfg_.input.sampleRate);
}

bool MirrorPipeline::configureResampler(const ResamplerConfig& base, double baseTargetFrames, int taps) {
    const double capacity = std::ceil(baseTargetFrames + static_cast<double>(taps / 2) + maxExtraFrames_) +
                            static_cast<double>(cfg_.maxPacketFrames) + static_cast<double>(taps);
    if (!(capacity < kMaxCapacityFrames)) return false;
    ResamplerConfig rc = base;
    rc.capacityFrames = static_cast<size_t>(capacity);
    resampler_.configure(rc);
    // 리샘플러가 capacity를 줄였으면(한계 초과) 실패
    return resampler_.capacityFrames() >= rc.capacityFrames;
}

double MirrorPipeline::inputNeededFor(size_t frames) const {
    return static_cast<double>(frames) * resampler_.nominalStep() * (1.0 + resampler_.ratioAdjust());
}

void MirrorPipeline::trimToTarget(double lag, double need) {
    const double buffered = resampler_.bufferedFrames();
    const double lookahead = static_cast<double>(resampler_.filterDelayFrames());
    // lag이 비정상적으로 커도 이번 render는 채울 수 있게 need + lookahead는 남긴다
    discardInput(std::min(buffered + lag - need - targetFrames_, buffered - need - lookahead));
}

void MirrorPipeline::discardInput(double frames) {
    // 소수점 아래는 버리지 않는다 (요청보다 더 버리면 이번 render가 한 프레임 모자랄 수 있다)
    if (!(frames >= 1.0)) return;
    resampler_.discard(static_cast<size_t>(frames));
}

void MirrorPipeline::makeRoom(size_t frames) {
    // 저장할 수 있는 양 = floor(capacity - buffered)
    const double room =
        std::floor(static_cast<double>(resampler_.capacityFrames()) - resampler_.bufferedFrames());
    const double shortBy = static_cast<double>(frames) - room;
    if (shortBy > 0.0) resampler_.discard(static_cast<size_t>(shortBy));
}

void MirrorPipeline::resetDrift(double totalFrames) {
    drift_.reset(totalFrames);
    resampler_.setRatioAdjust(drift_.adjust());
}

void MirrorPipeline::startFadeIn() {
    fadeInTotal_ = fadeInFrames_;
    fadeInPos_ = 0;
    // 페이드인은 늘 끊긴 뒤 새로 시작하는 소리다 (흐름 시작, 넘침, 다시 맞추기). 리미터도 새로 시작한다.
    // 그 전 이득은 끊기기 전 소리로 눌린 값이다 (priming이나 render가 멈춘 동안에는 리미터가 돌지 않아 그대로 남는다).
    // 이어 가면 새 소리가 처음 수백 ms 눌린다. 공격은 프레임 단위로 바로 걸리므로 1에서 시작해도 상한을 넘지 않는다
    limiterGain_ = 1.0;
}

void MirrorPipeline::finishVolumeRamp() {
    volume_ = static_cast<double>(volumeTarget_);
    volumeStep_ = 0.0;
    volumeRampLeft_ = 0;
}

void MirrorPipeline::applyGains(float* buf, size_t frames) {
    const size_t nch = cfg_.output.channels;
    size_t i = 0;
    // 페이드인이나 볼륨 램프가 진행 중인 프레임은 하나씩 이득을 계산한다
    for (; i < frames && (fadeInPos_ < fadeInTotal_ || volumeRampLeft_ > 0); ++i) {
        double g = 1.0;
        if (fadeInPos_ < fadeInTotal_) {
            g = static_cast<double>(fadeInPos_) / static_cast<double>(fadeInTotal_);
            ++fadeInPos_;
        }
        if (volumeRampLeft_ > 0) {
            --volumeRampLeft_;
            volume_ = volumeRampLeft_ == 0 ? static_cast<double>(volumeTarget_) : volume_ + volumeStep_;
        }
        const float gain = static_cast<float>(g * volume_);
        float* f = buf + i * nch;
        for (size_t c = 0; c < nch; ++c) f[c] *= gain;
    }
    // 나머지는 일정한 볼륨
    if (i < frames && volume_ != 1.0) {
        const float gain = static_cast<float>(volume_);
        for (size_t k = i * nch; k < frames * nch; ++k) buf[k] *= gain;
    }
}

void MirrorPipeline::applyLimiter(float* buf, size_t frames) {
    const size_t nch = cfg_.output.channels;
    double g = limiterGain_;
    for (size_t i = 0; i < frames; ++i) {
        float* f = buf + i * nch;
        // 이 프레임의 피크 (NaN은 비교에서 빠진다. 출력 변환이 0으로 바꾼다)
        double peak = 0.0;
        for (size_t c = 0; c < nch; ++c) {
            const double a = std::fabs(static_cast<double>(f[c]));
            if (a > peak) peak = a;
        }
        // 상한을 넘으면 그 프레임부터 바로 누른다 (무한대는 출력 변환이 자르게 두고 이득은 그대로)
        if (peak * g > kLimiterCeiling && std::isfinite(peak)) g = kLimiterCeiling / peak;
        if (g < 1.0) {
            for (size_t c = 0; c < nch; ++c) f[c] = static_cast<float>(static_cast<double>(f[c]) * g);
        }
        // 1 쪽으로 천천히 돌아간다
        g += (1.0 - g) * limiterRelease_;
    }
    limiterGain_ = g;
}

void MirrorPipeline::fadeOutTail(float* buf, size_t produced) const {
    const size_t m = std::min(produced, fadeOutFrames_);
    if (m == 0) return;
    const size_t nch = cfg_.output.channels;
    const size_t first = produced - m;
    for (size_t j = 0; j < m; ++j) {
        // (m-1)/m 에서 0까지 선형으로 줄인다. 마지막 프레임이 0이라 뒤의 무음과 이어진다
        const float g = static_cast<float>(static_cast<double>(m - 1 - j) / static_cast<double>(m));
        float* f = buf + (first + j) * nch;
        for (size_t c = 0; c < nch; ++c) f[c] *= g;
    }
}

}  // namespace sm
