// 미러 파이프라인 장시간 시뮬레이터 구현 (테스트 전용, 계획서 Task 6). 설명은 pipeline_sim.h 참고.
#include "pipeline_sim.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

#include "core/audio_format.h"
#include "core/lag_guard.h"
#include "core/latency.h"

namespace {

constexpr double kTwoPi = 6.283185307179586476925286766559;
constexpr double kMaxU32 = 4294967295.0;

// 결정적 의사난수 (splitmix64). 표준 분포 클래스는 구현마다 결과가 달라서 쓰지 않는다
class SimRng {
public:
    explicit SimRng(uint64_t seed) : state_(seed) {}

    // [0, 1) 균등 분포
    double uniform() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }

private:
    uint64_t next() {
        state_ += 0x9E3779B97F4A7C15ull;
        uint64_t z = state_;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }

    uint64_t state_;
};

// t가 kind 구간 [startSec, endSec) 안에 있는지
bool inEvent(const std::vector<SimEvent>& events, SimEvent::Kind kind, double t) {
    for (const SimEvent& e : events) {
        if (e.kind == kind && t >= e.startSec && t < e.endSec) return true;
    }
    return false;
}

// 원본 프레임 firstFrame부터 frames개의 톤 (모든 채널 같은 값): amp * sin(2*pi * cyclesPerFrame * m).
// 패킷 첫 위상은 정확히 계산하고, 패킷 안에서는 회전 점화식으로 빠르게 만든다.
void fillTone(float* out, uint64_t firstFrame, size_t frames, size_t channels, double cyclesPerFrame, double amp) {
    const double startCycles = cyclesPerFrame * static_cast<double>(firstFrame);
    const double phase = kTwoPi * (startCycles - std::floor(startCycles));
    const double w = kTwoPi * cyclesPerFrame;
    const double cw = std::cos(w);
    const double sw = std::sin(w);
    double s = std::sin(phase);
    double c = std::cos(phase);
    for (size_t n = 0; n < frames; ++n) {
        const float v = static_cast<float>(amp * s);
        for (size_t ch = 0; ch < channels; ++ch) out[n * channels + ch] = v;
        const double ns = s * cw + c * sw;
        const double nc = c * cw - s * sw;
        s = ns;
        c = nc;
    }
}

// ms -> 프레임 (반올림, [0, UINT32_MAX])
uint32_t msToFrames(double ms, double rate) {
    const double f = std::floor(ms * rate / 1000.0 + 0.5);
    if (!(f > 0.0)) return 0u;
    if (f > kMaxU32) return 0xFFFFFFFFu;
    return static_cast<uint32_t>(f);
}

}  // namespace

SimResult runSim(const SimSpec& spec) {
    SimResult result;
    sm::MirrorPipeline pipe;
    if (!pipe.configure(spec.cfg)) return result;

    const sm::StreamFormat& inFmt = spec.cfg.input;
    const sm::StreamFormat& outFmt = spec.cfg.output;
    const double inRate = static_cast<double>(inFmt.sampleRate);
    const double outRate = static_cast<double>(outFmt.sampleRate);
    const size_t inCh = inFmt.channels;
    const size_t outCh = outFmt.channels;
    const double srcScale = 1.0 + spec.srcPpm * 1e-6;  // 원본 클럭 / 실제 시간
    const double dstScale = 1.0 + spec.dstPpm * 1e-6;  // 대상 클럭 / 실제 시간
    const double jitterSec = std::max(0.0, spec.jitterMs) / 1000.0;
    const double biasSec = spec.lagBiasMs / 1000.0;
    if (!(srcScale > 0.0) || !(dstScale > 0.0) || !(spec.dstPeriodMs > 0.0) || !std::isfinite(biasSec)) return result;
    const uint64_t burst = static_cast<uint64_t>(std::max(1, spec.burst));

    // 캡처 패킷: 패킷 i는 원본 프레임 [i*N, (i+1)*N), 시작 시각 i * N / (inRate * srcScale)
    const size_t packetFrames = std::max<size_t>(1, msToFrames(spec.srcPeriodMs, inRate));
    const double packetSec = static_cast<double>(packetFrames) / (inRate * srcScale);
    const double cyclesPerFrame = spec.toneHz / inRate;
    std::vector<float> packetFloat(packetFrames * inCh, 0.0f);
    std::vector<unsigned char> packetBytes(packetFrames * sm::bytesPerFrame(inFmt), 0);

    // 렌더 이벤트와 대상 장치
    const double renderPeriodSec = spec.dstPeriodMs / 1000.0 / dstScale;
    const uint32_t renderTargetFrames = msToFrames(spec.renderTargetMs, outRate);
    const uint32_t renderBufferFrames = msToFrames(spec.renderBufferMs, outRate);
    std::vector<unsigned char> renderBytes(static_cast<size_t>(renderBufferFrames) * sm::bytesPerFrame(outFmt), 0);
    std::vector<float> renderFloat(static_cast<size_t>(renderBufferFrames) * outCh, 0.0f);

    const bool recording = spec.recordFromSec >= 0.0 && spec.recordSeconds > 0.0;
    const double recordEndSec = spec.recordFromSec + spec.recordSeconds;
    if (recording) {
        result.recorded.reserve(static_cast<size_t>(std::ceil(spec.recordSeconds * outRate * dstScale)) * outCh +
                                renderFloat.size());
    }

    // 패킷 도착과 렌더 이벤트는 서로 다른 난수열을 쓴다 (한쪽 설정이 다른 쪽 지터를 바꾸지 않게)
    SimRng packetRng(static_cast<uint64_t>(spec.seed) * 2u);
    SimRng renderRng(static_cast<uint64_t>(spec.seed) * 2u + 1u);

    // 캡처 지연 안전장치 (엔진과 같은 설정)
    const bool guardOn = spec.useCaptureLag && spec.useLagGuard;
    sm::LagGuard guard;
    if (guardOn) guard.configure(sm::LagGuardConfig{inRate, spec.cfg.targetBufferMs});

    // 패킷은 burst개씩 묶음으로 온다. 묶음은 마지막 패킷의 끝 + U(0, jitter)에 도착한다
    uint64_t nextPacket = 0;  // 다음에 도착할 패킷 번호 (늘 묶음의 첫 패킷)
    double nextArrival = static_cast<double>(burst) * packetSec + jitterSec * packetRng.uniform();
    bool anyPushed = false;
    double lastPushedStart = 0.0;  // 마지막으로 push한 패킷 첫 프레임의 실제 시각
    double minRawLag = std::numeric_limits<double>::infinity();
    double maxRawLag = -std::numeric_limits<double>::infinity();

    double written = static_cast<double>(renderTargetFrames);  // 시작할 때 무음을 써 둔 상태
    double consumedShift = 0.0;                                 // 굶은 동안 당긴 소비 기준

    bool statsStarted = false;
    sm::PipelineStats base;
    double minMs = std::numeric_limits<double>::infinity();
    double maxMs = -std::numeric_limits<double>::infinity();

    for (uint64_t k = 0;; ++k) {
        const double t = static_cast<double>(k) * renderPeriodSec + jitterSec * renderRng.uniform();
        if (t >= spec.seconds) break;
        if (inEvent(spec.events, SimEvent::RenderStall, t)) continue;  // 오디오 스레드가 멈춤
        if (!statsStarted && t >= spec.statsFromSec) {
            statsStarted = true;
            base = pipe.stats();
        }

        // 1. 그때까지 도착한 묶음의 패킷을 모두 push한다 (순서대로)
        while (nextArrival <= t) {
            for (uint64_t j = 0; j < burst; ++j, ++nextPacket) {
                const double start = static_cast<double>(nextPacket) * packetSec;
                const double end = static_cast<double>(nextPacket + 1) * packetSec;
                if (inEvent(spec.events, SimEvent::NoPackets, end)) continue;
                const bool silent = inEvent(spec.events, SimEvent::SilentPackets, end);
                if (!silent) {
                    fillTone(packetFloat.data(), nextPacket * packetFrames, packetFrames, inCh, cyclesPerFrame,
                             static_cast<double>(spec.toneAmp));
                    sm::fromFloat(packetFloat.data(), inFmt.sampleType, packetBytes.data(), packetFrames * inCh);
                }
                pipe.pushCapture(packetBytes.data(), packetFrames, silent);
                anyPushed = true;
                lastPushedStart = start;
            }
            nextArrival = static_cast<double>(nextPacket + burst) * packetSec + jitterSec * packetRng.uniform();
        }

        // 2. 대상 장치가 굶었으면 (엔진과 같이) 불연속을 알리고, 소비 기준을 당겨 padding = 0
        const double consumed = t * outRate * dstScale - consumedShift;
        double padding = written - consumed;
        if (padding < 0.0) {
            if (statsStarted) ++result.deviceStarved;
            consumedShift -= padding;
            padding = 0.0;
            pipe.noteDiscontinuity();
        }

        // 3. 캡처 지연 (엔진 식): (지금 - 마지막 패킷 첫 프레임의 보고 시각) x inRate - 그 패킷 프레임 수.
        //    보고 시각은 실제보다 lagBiasMs 이르다. 안전장치를 쓰면 엔진처럼 거른다
        double lag = 0.0;
        if (spec.useCaptureLag && anyPushed) {
            const double raw = (t - (lastPushedStart - biasSec)) * inRate - static_cast<double>(packetFrames);
            minRawLag = std::min(minRawLag, raw);
            maxRawLag = std::max(maxRawLag, raw);
            lag = guardOn ? guard.accept(raw, t) : std::max(0.0, raw);
        }

        // 4. 렌더
        const uint32_t paddingFrames = static_cast<uint32_t>(std::min(std::floor(padding), kMaxU32));
        const uint32_t n = sm::framesToWrite(renderTargetFrames, paddingFrames, renderBufferFrames);
        pipe.render(renderBytes.data(), n, lag);
        written += static_cast<double>(n);
        if (guardOn) guard.noteUnderruns(pipe.stats().underruns, t);

        if (recording && n > 0 && t >= spec.recordFromSec && t < recordEndSec) {
            const size_t count = static_cast<size_t>(n) * outCh;
            sm::toFloat(renderBytes.data(), outFmt.sampleType, renderFloat.data(), count);
            result.recorded.insert(result.recorded.end(), renderFloat.begin(),
                                   renderFloat.begin() + static_cast<std::ptrdiff_t>(count));
        }
        if (statsStarted) {
            const double ms = pipe.bufferedMs();
            minMs = std::min(minMs, ms);
            maxMs = std::max(maxMs, ms);
        }
    }

    result.finalStats = pipe.stats();
    if (statsStarted) {
        result.underruns = result.finalStats.underruns - base.underruns;
        result.overflows = result.finalStats.overflows - base.overflows;
        result.discontinuities = result.finalStats.discontinuities - base.discontinuities;
        result.minBufferedMs = minMs;
        result.maxBufferedMs = maxMs;
    }
    if (guardOn && !guard.enabled()) {
        result.lagOff = true;
        result.lagOffReason = guard.offReason();
        result.lagOffAtSec = guard.offAtSec();
    }
    result.lagApplied = guardOn ? guard.applied() : spec.useCaptureLag;
    if (minRawLag <= maxRawLag) {
        result.minRawLagMs = minRawLag * 1000.0 / inRate;
        result.maxRawLagMs = maxRawLag * 1000.0 / inRate;
    }
    return result;
}
