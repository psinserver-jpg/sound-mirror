// 윈도우드 싱크 스트리밍 리샘플러 구현 (계획서 Task 4)
//
// 위치 규칙
// - 위치는 버퍼 안의 입력 프레임 번호다. 출력 표본 하나는 분수 입력 위치 p에서 계산한다.
// - 쓰는 입력 프레임은 i = floor(p) - taps/2 + 1 ... floor(p) + taps/2, 거리는 d = p - i.
// - 출력 하나를 만들려면 floor(p) + taps/2 < end 즉 bufferedFrames() > taps/2 이어야 한다.
// - 출력 하나마다 p += step * (1 + adjust).
//
// 커널: h(d) = fc * sinc(fc*d) * I0(beta*sqrt(1 - (d/(taps/2))^2)) / I0(beta)
// - fc = cutoff * min(1, outRate/inRate)
// - 계수 표는 (phases + 1)행 x taps열. 위상 frac = k/phases마다 만들고 행 합을 1로 맞춘다.
// - 출력 때는 frac * phases 양쪽 두 행을 선형 보간해 쓴다.
//
// 버퍼: 선형 std::vector<float>. 앞쪽(더는 필요 없는 프레임)이 버퍼의 절반을 넘게 비면
// memmove로 당기고 그만큼 p와 end에서 뺀다. 메모리 할당은 configure()에서만 한다.
#include "core/resampler.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sm {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kMaxAdjust = 0.01;  // setRatioAdjust 범위 (+-1%)
constexpr int kMinTaps = 8;
constexpr int kMaxTaps = 256;
constexpr int kMaxPhases = 4096;
constexpr double kMaxBeta = 40.0;    // I0(beta)가 double 범위를 넘지 않게
constexpr double kMinCutoff = 0.01;
// 비정상 설정으로 거대한 할당을 하지 않도록 둔 상한
constexpr size_t kMaxCapacityFrames = size_t{1} << 22;  // 48kHz에서 약 87초
constexpr size_t kMaxBufferSamples = size_t{1} << 27;   // 버퍼 float 개수 (512MB)
constexpr double kMaxStep = 1024.0;                     // inRate/outRate 허용 범위 [1/1024, 1024]

// 0차 1종 변형 베셀 함수 I0(x) (급수 전개). Kaiser 창에 쓴다.
double besselI0(double x) {
    const double q = 0.25 * x * x;  // (x/2)^2
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; k < 1000; ++k) {
        const double kk = static_cast<double>(k);
        term *= q / (kk * kk);
        sum += term;
        if (term <= sum * 1e-17) break;
    }
    return sum;
}

// sin(pi x) / (pi x)
double sinc(double x) {
    if (std::fabs(x) < 1e-12) return 1.0;
    const double px = kPi * x;
    return std::sin(px) / px;
}

}  // namespace

void StreamResampler::configure(const ResamplerConfig& cfg) {
    cfg_ = cfg;
    const ResamplerConfig defaults{};

    // taps: 짝수 8..256, phases: 1..4096, beta: 0..40, cutoff: 0.01..1
    int tapCount = std::clamp(cfg_.taps, kMinTaps, kMaxTaps);
    if (tapCount % 2 != 0) ++tapCount;
    cfg_.taps = tapCount;
    cfg_.phases = std::clamp(cfg_.phases, 1, kMaxPhases);
    if (!std::isfinite(cfg_.kaiserBeta)) cfg_.kaiserBeta = defaults.kaiserBeta;
    cfg_.kaiserBeta = std::clamp(cfg_.kaiserBeta, 0.0, kMaxBeta);
    if (!std::isfinite(cfg_.cutoff)) cfg_.cutoff = defaults.cutoff;
    cfg_.cutoff = std::clamp(cfg_.cutoff, kMinCutoff, 1.0);
    cfg_.capacityFrames = std::min(cfg_.capacityFrames, kMaxCapacityFrames);

    const bool ratesOk = std::isfinite(cfg_.inRate) && std::isfinite(cfg_.outRate) && cfg_.inRate > 0.0 &&
                         cfg_.outRate > 0.0;
    const double step = ratesOk ? cfg_.inRate / cfg_.outRate : 1.0;
    ready_ = cfg_.channels > 0 && ratesOk && step <= kMaxStep && step >= 1.0 / kMaxStep;

    size_t frames = 0;
    if (ready_) {
        // 버퍼 크기 = 2 x (capacity + 여유).
        // 앞쪽이 절반을 넘게 비었을 때만 당겨도 늘 capacity만큼 쓸 자리가 남는다.
        // 여유 = taps(과거·lookahead) + 출력 한 번에 움직이는 최대 거리(비율이 아주 클 때 p가 end를 넘을 수 있다)
        const double maxInc = step * (1.0 + kMaxAdjust);
        const size_t margin = static_cast<size_t>(std::ceil(maxInc)) + static_cast<size_t>(tapCount) + 2;
        frames = 2 * (cfg_.capacityFrames + margin);
        if (frames * static_cast<size_t>(cfg_.channels) > kMaxBufferSamples) ready_ = false;
    }

    adjust_ = 0.0;
    if (!ready_) {
        step_ = 1.0;
        table_.clear();
        coef_.clear();
        buf_.clear();
        bufFrames_ = 0;
        reset();
        return;
    }

    step_ = step;
    buildTable();
    coef_.assign(static_cast<size_t>(tapCount), 0.0f);
    bufFrames_ = frames;
    buf_.assign(bufFrames_ * static_cast<size_t>(cfg_.channels), 0.0f);
    reset();
}

void StreamResampler::buildTable() {
    const int tapCount = cfg_.taps;
    const int half = tapCount / 2;
    const int phaseCount = cfg_.phases;
    const size_t nTaps = static_cast<size_t>(tapCount);
    const double fc = cfg_.cutoff * std::min(1.0, cfg_.outRate / cfg_.inRate);
    const double beta = cfg_.kaiserBeta;
    const double i0Beta = besselI0(beta);

    table_.assign(static_cast<size_t>(phaseCount + 1) * nTaps, 0.0f);
    std::vector<double> row(nTaps, 0.0);
    for (int k = 0; k <= phaseCount; ++k) {
        const double frac = static_cast<double>(k) / static_cast<double>(phaseCount);
        double sum = 0.0;
        for (int j = 0; j < tapCount; ++j) {
            // 열 j는 입력 프레임 floor(p) - taps/2 + 1 + j, 거리 d = p - i
            const double d = static_cast<double>(half - 1 - j) + frac;
            const double t = d / static_cast<double>(half);
            const double w = besselI0(beta * std::sqrt(std::max(0.0, 1.0 - t * t))) / i0Beta;
            const double h = fc * sinc(fc * d) * w;
            row[static_cast<size_t>(j)] = h;
            sum += h;
        }
        // 행 합을 1로 (직류 이득 1)
        const double norm = std::fabs(sum) > 1e-12 ? 1.0 / sum : 1.0;
        float* dst = table_.data() + static_cast<size_t>(k) * nTaps;
        for (size_t j = 0; j < nTaps; ++j) dst[j] = static_cast<float>(row[j] * norm);
    }
}

void StreamResampler::reset() {
    adjust_ = 0.0;
    if (!ready_) {
        end_ = 0;
        pos_ = 0.0;
        return;
    }
    // 읽기 위치 앞 taps/2 프레임은 무음 과거값. 읽기 위치 = 처음 넣을 프레임 자리
    const size_t half = static_cast<size_t>(cfg_.taps / 2);
    std::fill_n(buf_.data(), half * static_cast<size_t>(cfg_.channels), 0.0f);
    end_ = half;
    pos_ = static_cast<double>(half);
}

size_t StreamResampler::push(const float* in, size_t frames) {
    // in이 nullptr이면 무음으로 다룬다
    return write(in, frames);
}

size_t StreamResampler::pushSilence(size_t frames) { return write(nullptr, frames); }

size_t StreamResampler::write(const float* in, size_t frames) {
    if (!ready_ || frames == 0) return 0;
    compactFront();
    const size_t n = std::min(frames, roomFrames());
    if (n == 0) return 0;
    const size_t nch = cfg_.channels;
    float* dst = buf_.data() + end_ * nch;
    if (in != nullptr) {
        std::memcpy(dst, in, n * nch * sizeof(float));
    } else {
        std::fill_n(dst, n * nch, 0.0f);
    }
    end_ += n;
    return n;
}

size_t StreamResampler::roomFrames() const {
    // 읽기 위치가 들어 있는 프레임(floor(pos))부터 capacity 프레임까지 담는다.
    // 그래서 저장 가능량 = floor(capacity - bufferedFrames())이고 bufferedFrames() <= capacity가 늘 성립한다.
    const size_t ip = static_cast<size_t>(pos_);  // pos_ >= 0 이므로 버림 = floor
    const size_t limit = ip + cfg_.capacityFrames;
    const size_t room = limit > end_ ? limit - end_ : 0;
    const size_t physical = bufFrames_ > end_ ? bufFrames_ - end_ : 0;  // 안전장치
    return std::min(room, physical);
}

void StreamResampler::compactFront() {
    const size_t half = static_cast<size_t>(cfg_.taps / 2);
    const size_t ip = static_cast<size_t>(pos_);
    // 다음 출력에 필요한 첫 프레임 = floor(pos) - taps/2 + 1. 그 앞은 다시 읽지 않는다.
    // (비율이 아주 커서 pos가 end를 넘은 경우에는 end 앞까지만 버린다)
    const size_t need = ip + 1 > half ? ip + 1 - half : 0;
    const size_t shift = std::min(need, end_);
    if (shift <= bufFrames_ / 2) return;
    const size_t nch = cfg_.channels;
    std::memmove(buf_.data(), buf_.data() + shift * nch, (end_ - shift) * nch * sizeof(float));
    end_ -= shift;
    pos_ -= static_cast<double>(shift);  // 정수를 빼므로 소수 부분은 정확히 유지된다
}

size_t StreamResampler::pull(float* out, size_t frames) {
    if (!ready_ || out == nullptr || frames == 0) return 0;
    const size_t nch = cfg_.channels;
    const size_t nTaps = static_cast<size_t>(cfg_.taps);
    const size_t half = nTaps / 2;
    const double phaseCount = static_cast<double>(cfg_.phases);
    const size_t lastPhase = static_cast<size_t>(cfg_.phases - 1);
    const double inc = step_ * (1.0 + adjust_);
    // floor(pos) + taps/2 < end 일 때만 만든다 (= pos < end - taps/2, 우변이 정수라 같은 조건)
    const double limit = static_cast<double>(end_) - static_cast<double>(half);
    const float* table = table_.data();
    const float* buf = buf_.data();
    float* coef = coef_.data();

    size_t made = 0;
    while (made < frames && pos_ < limit) {
        const size_t ip = static_cast<size_t>(pos_);
        const double kf = (pos_ - static_cast<double>(ip)) * phaseCount;
        size_t k = static_cast<size_t>(kf);
        if (k > lastPhase) k = lastPhase;
        const float mu = static_cast<float>(kf - static_cast<double>(k));
        // 위상 k, k+1 두 행을 선형 보간
        const float* r0 = table + k * nTaps;
        const float* r1 = r0 + nTaps;
        for (size_t j = 0; j < nTaps; ++j) coef[j] = r0[j] + mu * (r1[j] - r0[j]);
        // ip >= taps/2 - 1 이 늘 성립한다 (reset 때 pos = taps/2, 당길 때도 필요한 프레임은 남긴다)
        const float* src = buf + (ip + 1 - half) * nch;
        float* dst = out + made * nch;
        for (size_t c = 0; c < nch; ++c) {
            const float* s = src + c;
            float acc = 0.0f;
            for (size_t j = 0; j < nTaps; ++j) acc += coef[j] * s[j * nch];
            dst[c] = acc;
        }
        pos_ += inc;
        ++made;
    }
    return made;
}

double StreamResampler::bufferedFrames() const { return static_cast<double>(end_) - pos_; }

void StreamResampler::discard(size_t frames) {
    if (!ready_ || frames == 0) return;
    const double endPos = static_cast<double>(end_);
    if (!(pos_ < endPos)) return;
    pos_ = std::min(pos_ + static_cast<double>(frames), endPos);
}

void StreamResampler::setRatioAdjust(double adjust) {
    if (std::isnan(adjust)) adjust = 0.0;
    adjust_ = std::clamp(adjust, -kMaxAdjust, kMaxAdjust);
}

}  // namespace sm
