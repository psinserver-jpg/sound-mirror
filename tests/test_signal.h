#pragma once
// 테스트용 신호 도우미 (헤더 전용). 리샘플러(Task 4)와 파이프라인(Task 6) 테스트가 함께 쓴다.
// - makeSine: 모든 채널이 같은 사인인 interleaved float 신호
// - fitSine:  정밀 사인 맞춤. 주파수를 2단계(0.01Hz 거친 격자 -> 황금분할)로 찾고 SNR을 잰다
// - rms:      한 채널의 RMS
// - peakAbs:  한 채널의 |x| 최댓값 (모든 표본은 channels = 1, frames = 표본 수로 부른다)
// 사용 예: SineFit f = fitSine(out.data(), frames, 2, 0, 1000.0, 48000.0);  // f.snrDb, f.freq
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace test_signal_detail {

constexpr double kTwoPi = 6.283185307179586476925286766559;

// sin(w * (n - center)), cos(w * (n - center))를 n = 0, 1, 2, ... 순서로 만든다.
// 회전 점화식으로 빠르게 만들고, 256 표본마다 정확한 값으로 다시 맞춰 오차가 쌓이지 않게 한다.
class Oscillator {
public:
    Oscillator(double w, double center)
        : w_(w), center_(center), cosW_(std::cos(w)), sinW_(std::sin(w)) {
        seek(0);
    }

    double s = 0.0;  // 지금 표본의 sin
    double c = 1.0;  // 지금 표본의 cos

    void next() {
        ++n_;
        if ((n_ & 255u) == 0) {
            seek(n_);
            return;
        }
        const double ns = s * cosW_ + c * sinW_;
        const double nc = c * cosW_ - s * sinW_;
        s = ns;
        c = nc;
    }

private:
    void seek(size_t n) {
        n_ = n;
        const double ph = w_ * (static_cast<double>(n) - center_);
        s = std::sin(ph);
        c = std::cos(ph);
    }

    double w_;
    double center_;
    double cosW_;
    double sinW_;
    size_t n_ = 0;
};

// 3x3 연립방정식 (첨가 행렬 m의 4번째 열이 우변). 부분 피벗 가우스 소거.
// 거의 특이하면 false.
inline bool solve3(double m[3][4], double out[3]) {
    double scale = 0.0;
    for (int i = 0; i < 3; ++i) scale = std::fmax(scale, std::fabs(m[i][i]));
    if (!(scale > 0.0)) return false;
    for (int col = 0; col < 3; ++col) {
        int piv = col;
        for (int r = col + 1; r < 3; ++r) {
            if (std::fabs(m[r][col]) > std::fabs(m[piv][col])) piv = r;
        }
        if (!(std::fabs(m[piv][col]) > scale * 1e-12)) return false;
        if (piv != col) {
            for (int k = 0; k < 4; ++k) std::swap(m[col][k], m[piv][k]);
        }
        for (int r = col + 1; r < 3; ++r) {
            const double f = m[r][col] / m[col][col];
            for (int k = col; k < 4; ++k) m[r][k] -= f * m[col][k];
        }
    }
    for (int r = 2; r >= 0; --r) {
        double v = m[r][3];
        for (int k = r + 1; k < 3; ++k) v -= m[r][k] * out[k];
        out[r] = v / m[r][r];
    }
    return true;
}

// 한 주파수에서 a*sin + b*cos + dc 를 최소제곱으로 맞춘 결과
struct FitAt {
    double a = 0.0;
    double b = 0.0;
    double dc = 0.0;
    double residual = 0.0;    // sum (x - a*sin - b*cos - dc)^2
    double sineEnergy = 0.0;  // sum (a*sin + b*cos)^2
};

// x[n * stride] (n = 0..frames-1)에 freq(Hz) 사인을 double 최소제곱으로 맞춘다.
// 시간 원점은 구간 가운데라서 정규 방정식이 잘 풀린다.
// 잔차는 정규 방정식으로 줄여 계산하지 않고 표본마다 직접 더한다 (높은 SNR에서도 정확하다).
inline FitAt fitAt(const float* x, size_t frames, size_t stride, double freq, double rate) {
    FitAt r;
    const double w = kTwoPi * freq / rate;
    const double center = 0.5 * static_cast<double>(frames - 1);

    // 1) 정규 방정식 합
    double sss = 0.0, scc = 0.0, ssc = 0.0, ss = 0.0, sc = 0.0;
    double sxs = 0.0, sxc = 0.0, sx = 0.0;
    {
        Oscillator osc(w, center);
        for (size_t n = 0; n < frames; ++n) {
            const double v = static_cast<double>(x[n * stride]);
            sss += osc.s * osc.s;
            scc += osc.c * osc.c;
            ssc += osc.s * osc.c;
            ss += osc.s;
            sc += osc.c;
            sxs += v * osc.s;
            sxc += v * osc.c;
            sx += v;
            osc.next();
        }
    }

    // 2) [a b dc] 풀기. 특이하면 사인 없이 평균만 맞춘다
    double m[3][4] = {{sss, ssc, ss, sxs}, {ssc, scc, sc, sxc}, {ss, sc, static_cast<double>(frames), sx}};
    double sol[3] = {0.0, 0.0, 0.0};
    if (solve3(m, sol)) {
        r.a = sol[0];
        r.b = sol[1];
        r.dc = sol[2];
    } else {
        r.dc = sx / static_cast<double>(frames);
    }

    // 3) 잔차 에너지와 맞춘 사인 에너지를 직접 계산
    Oscillator osc(w, center);
    for (size_t n = 0; n < frames; ++n) {
        const double model = r.a * osc.s + r.b * osc.c;
        const double e = static_cast<double>(x[n * stride]) - model - r.dc;
        r.residual += e * e;
        r.sineEnergy += model * model;
        osc.next();
    }
    return r;
}

}  // namespace test_signal_detail

// 모든 채널이 같은 사인: x[n] = amp * sin(2*pi*freq*n/rate). 길이는 frames * channels.
inline std::vector<float> makeSine(double freq, double rate, size_t frames, uint16_t channels, float amp) {
    const size_t nch = channels;
    std::vector<float> out(frames * nch, 0.0f);
    if (!(rate > 0.0)) return out;
    for (size_t n = 0; n < frames; ++n) {
        // 위상(주기 단위)의 소수 부분만 써서 긴 신호에서도 정밀도를 지킨다
        const double cycles = freq * static_cast<double>(n) / rate;
        const double frac = cycles - std::floor(cycles);
        const float v = static_cast<float>(static_cast<double>(amp) * std::sin(test_signal_detail::kTwoPi * frac));
        for (size_t c = 0; c < nch; ++c) out[n * nch + c] = v;
    }
    return out;
}

struct SineFit {
    double freq = 0.0;       // 찾은 주파수 (Hz)
    double amplitude = 0.0;  // sqrt(a^2 + b^2)
    double snrDb = 0.0;      // 10*log10(맞춘 사인 에너지 / 잔차 에너지). 직류(dc)는 잡음으로 치지 않는다
};

// x: interleaved float (channels 채널), ch 채널의 frames 프레임에 사인을 맞춘다.
//   1. freqGuess +-0.5Hz를 0.01Hz 간격으로 거칠게 찾는다.
//   2. 가장 좋은 점 +-0.01Hz 구간을 황금분할 탐색으로 폭 1e-7Hz까지 좁힌다.
//   3. 각 주파수에서 double 최소제곱으로 a*sin + b*cos + c를 맞추고, 잔차 에너지가 가장 작은 주파수를 고른다.
//   4. snrDb = 10*log10(맞춘 사인 에너지 / 잔차 에너지), amplitude = sqrt(a^2 + b^2).
// 0.01Hz 격자만 쓰면 1초 구간에서 측정 한계가 약 40dB라서, 2단계 정밀 탐색이 꼭 필요하다.
// 사인이 전혀 없으면 snrDb = -400, 잔차가 정확히 0이면 snrDb = 400.
inline SineFit fitSine(const float* x, size_t frames, uint16_t channels, uint16_t ch, double freqGuess,
                       double rate) {
    SineFit out;
    out.freq = freqGuess;
    out.snrDb = -400.0;
    if (x == nullptr || frames < 4 || channels == 0 || ch >= channels || !(rate > 0.0)) return out;

    const float* base = x + ch;
    const size_t stride = channels;
    auto residualAt = [&](double f) {
        return test_signal_detail::fitAt(base, frames, stride, f, rate).residual;
    };

    // 1단계: 거친 격자
    double bestF = freqGuess;
    double bestR = residualAt(freqGuess);
    for (int i = -50; i <= 50; ++i) {
        if (i == 0) continue;
        const double f = freqGuess + 0.01 * i;
        const double r = residualAt(f);
        if (r < bestR) {
            bestR = r;
            bestF = f;
        }
    }

    // 2단계: 황금분할 탐색
    const double invPhi = 0.5 * (std::sqrt(5.0) - 1.0);
    double lo = bestF - 0.01;
    double hi = bestF + 0.01;
    double x1 = hi - invPhi * (hi - lo);
    double x2 = lo + invPhi * (hi - lo);
    double r1 = residualAt(x1);
    double r2 = residualAt(x2);
    for (int iter = 0; iter < 200 && hi - lo > 1e-7; ++iter) {
        if (r1 <= r2) {
            hi = x2;
            x2 = x1;
            r2 = r1;
            x1 = hi - invPhi * (hi - lo);
            r1 = residualAt(x1);
        } else {
            lo = x1;
            x1 = x2;
            r1 = r2;
            x2 = lo + invPhi * (hi - lo);
            r2 = residualAt(x2);
        }
    }
    if (r1 < bestR) {
        bestR = r1;
        bestF = x1;
    }
    if (r2 < bestR) {
        bestR = r2;
        bestF = x2;
    }

    const test_signal_detail::FitAt fit = test_signal_detail::fitAt(base, frames, stride, bestF, rate);
    out.freq = bestF;
    out.amplitude = std::sqrt(fit.a * fit.a + fit.b * fit.b);
    if (!(fit.sineEnergy > 0.0)) {
        out.snrDb = -400.0;
    } else if (!(fit.residual > 0.0)) {
        out.snrDb = 400.0;
    } else {
        out.snrDb = 10.0 * std::log10(fit.sineEnergy / fit.residual);
    }
    return out;
}

// ch 채널의 RMS (frames 프레임)
inline double rms(const float* x, size_t frames, uint16_t channels, uint16_t ch) {
    if (x == nullptr || frames == 0 || channels == 0 || ch >= channels) return 0.0;
    const size_t nch = channels;
    double sum = 0.0;
    for (size_t n = 0; n < frames; ++n) {
        const double v = static_cast<double>(x[n * nch + ch]);
        sum += v * v;
    }
    return std::sqrt(sum / static_cast<double>(frames));
}

// ch 채널의 |x| 최댓값 (frames 프레임). NaN이 있으면 NaN을 돌려준다 (비교 검사에서 걸리게)
inline double peakAbs(const float* x, size_t frames, uint16_t channels, uint16_t ch) {
    if (x == nullptr || frames == 0 || channels == 0 || ch >= channels) return 0.0;
    const size_t nch = channels;
    double peak = 0.0;
    for (size_t n = 0; n < frames; ++n) {
        const double a = std::fabs(static_cast<double>(x[n * nch + ch]));
        if (std::isnan(a)) return a;
        if (a > peak) peak = a;
    }
    return peak;
}
