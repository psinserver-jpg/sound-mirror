#pragma once
// 캡처 패킷 -> 렌더 버퍼 (플랫폼 독립)
// 형식 변환, 채널 매핑, 리샘플링, 클럭 보정, priming·넘침·모자람 처리, 볼륨 램프,
// 다운믹스 피크 리미터, 통계를 맡는다.
// 한 스레드(오디오 스레드)에서만 호출한다. 메모리 할당은 configure()에서만 한다.
#include <cstddef>
#include <cstdint>
#include <vector>

#include "core/audio_format.h"
#include "core/channel_map.h"
#include "core/drift_controller.h"
#include "core/resampler.h"

namespace sm {

struct PipelineConfig {
    StreamFormat input;            // 루프백 캡처 형식
    StreamFormat output;           // 대상 장치 렌더 형식
    // 리샘플러 lookahead 위에 더 둘 목표 채움 (입력 기준 ms). 파이프라인이 맞추는 목표 채움은
    // 이 값 + lookahead(taps/2 입력 프레임)이고, 이 값이 그대로 패킷 지터를 견디는 여유가 된다
    double targetBufferMs = 20.0;
    double maxExtraMs = 200.0;     // 목표보다 이만큼 더 쌓이면 재동기화
    int resamplerTaps = 64;        // 리샘플러가 짝수 8..256으로 맞춘다
    size_t maxPacketFrames = 48000;  // pushCapture 한 번에 처리하는 최대 프레임 (넘으면 나눠 처리)
};

struct PipelineStats {
    uint64_t underruns = 0;        // 흐르던 중에 소리가 모자랐던 횟수
    uint64_t overflows = 0;        // 너무 쌓여서 앞부분을 버린 횟수
    uint64_t discontinuities = 0;  // 캡처 쪽이 알린 불연속 횟수
    double bufferedMs = 0;         // 흐르는 중이면 필터된 채움(캡처 지연 포함), 아니면 지금 채움
    double driftPpm = 0;           // 현재 비율 보정 (ppm)
    bool flowing = false;          // priming이 끝나 소리가 나가는 중
};

class MirrorPipeline {
public:
    // 채널 0개나 샘플레이트 0 같은 잘못된 형식이면 false. 통계도 0으로 초기화한다.
    bool configure(const PipelineConfig& cfg);
    // 통계는 유지하고 버퍼·상태만 초기화 (priming부터 다시)
    void reset();
    // [0,1]로 자른다. 20ms 선형 램프로 바뀐다
    void setVolume(float linear);

    // data: 장치 바이트 그대로 (input 형식). silent면 data를 보지 않고 무음으로 처리.
    // 자리가 모자라면 가장 오래된 것부터 버린다 (넘침은 render에서 센다).
    void pushCapture(const void* data, size_t frames, bool silent);
    // 소리가 이미 끊긴 순간(캡처 불연속, 대상 장치가 굶음)에 부른다.
    // discontinuities++ 하고, 다음 render에서 목표보다 많이 쌓였으면 바로 목표로 맞춘다.
    void noteDiscontinuity();

    // out: 장치 바이트 (output 형식). 항상 frames를 전부 채운다 (모자라면 무음).
    // captureLagFrames: 원본 장치가 이미 재생했지만 아직 캡처 패킷으로 오지 않은 양(입력 프레임).
    //   엔진이 패킷 타임스탬프로 계산한다. 모르면 0. 클럭 보정 측정(buffered + lag)에만 쓴다.
    void render(void* out, size_t frames, double captureLagFrames = 0.0);

    PipelineStats stats() const;
    double bufferedMs() const;  // 지금 버퍼에 있는 양 (lag 제외, 필터 없음)
    const PipelineConfig& config() const { return cfg_; }

private:
    // --- private 멤버는 구현에 맞게 바꿔도 된다 ---
    // 리샘플러를 base 설정에 capacity = ceil(설정 목표 + taps/2 + 넘침 여유) + 패킷 하나 + taps로 configure한다.
    // capacity가 너무 크거나 리샘플러가 줄였으면(한계 초과) false.
    // configure()에서 cfg_와 maxExtraFrames_를 정한 뒤에만 부른다 (할당한다)
    bool configureResampler(const ResamplerConfig& base, double baseTargetFrames, int taps);
    // 이번 render가 꺼낼 출력 frames를 만드는 데 드는 입력 프레임 수 (지금 비율 기준)
    double inputNeededFor(size_t frames) const;
    // 이번 render가 need만큼 꺼낸 뒤 total(= buffered + lag)이 목표가 되도록 앞쪽을 버린다.
    // 이번 render를 채울 만큼(need + lookahead)은 남긴다.
    void trimToTarget(double lag, double need);
    // 리샘플러 앞쪽(가장 오래된 입력)을 frames만큼 버린다 (소수점 아래는 남긴다, 1 미만이면 아무것도 안 함)
    void discardInput(double frames);
    // 저장할 자리가 frames보다 모자라면 가장 오래된 입력부터 버린다 (세지 않는다)
    void makeRoom(size_t frames);
    // 클럭 보정 제어기(배운 비율 포함)와 리샘플러 비율을 함께 초기화한다. configure·reset에서만 쓴다
    void resetDrift(double totalFrames);
    // 5ms 페이드인을 시작하고 리미터 이득을 1로 되돌린다 (흐름 시작, 넘침, 다시 맞추기: 끊긴 뒤 새로 시작하는 소리)
    void startFadeIn();
    // 볼륨 램프를 끝낸 값으로 맞춘다 (무음을 내는 동안에는 램프가 필요 없다)
    void finishVolumeRamp();
    // 페이드인 -> 볼륨 램프 (float 버퍼, 출력 채널, frames 프레임)
    void applyGains(float* buf, size_t frames);
    // 다운믹스 피크 리미터 (float 버퍼, 출력 채널, frames 프레임). 지연 없음, 상한 0.98.
    // 프레임마다 모든 채널 |x|의 최댓값 peak x g가 상한을 넘으면 g = 상한 / peak로 바로 내리고,
    // 그 프레임에 g를 곱한 뒤 g를 시간 상수 80ms로 1 쪽으로 올린다
    void applyLimiter(float* buf, size_t frames);
    // underrun 직전: 마지막 min(produced, 2ms) 프레임을 선형으로 줄인다
    void fadeOutTail(float* buf, size_t produced) const;

    PipelineConfig cfg_{};
    ChannelMapper mapper_;
    StreamResampler resampler_;
    DriftController drift_;
    std::vector<float> convBuf_;  // 입력 float (입력 채널). 채널 매핑이 identity면 쓰지 않는다
    std::vector<float> mapBuf_;   // 채널 매핑 결과 (출력 채널) = 리샘플러 입력
    std::vector<float> outBuf_;   // 렌더용 float (출력 채널), renderChunkFrames_ 프레임
    size_t renderChunkFrames_ = 0;  // render 한 번에 변환하는 최대 출력 프레임 (넘으면 나눠 처리)
    size_t inFrameBytes_ = 0;
    size_t outFrameBytes_ = 0;
    double targetFrames_ = 0;    // 목표 채움 (입력 프레임) = 설정 목표 + 리샘플러 lookahead
    double maxExtraFrames_ = 0;  // 목표보다 이만큼 더 쌓이면 넘침
    double tolFrames_ = 0;       // 다시 맞추기 허용 오차 (5ms)
    double maxLagFrames_ = 0;    // lag 상한 (= maxPacketFrames)
    bool flowing_ = false;
    bool resyncRequested_ = false;
    float volumeTarget_ = 1.0f;     // setVolume으로 받은 값 ([0,1])
    double volume_ = 1.0;           // 지금 곱하는 볼륨
    double volumeStep_ = 0.0;       // 램프 중 프레임당 변화량
    size_t volumeRampLeft_ = 0;     // 남은 램프 프레임
    size_t volumeRampFrames_ = 960; // 20ms (출력 프레임)
    size_t fadeInFrames_ = 240;     // 5ms (출력 프레임)
    size_t fadeOutFrames_ = 96;     // 2ms (출력 프레임)
    size_t fadeInTotal_ = 0;        // 진행 중인 페이드인 길이 (0이면 없음)
    size_t fadeInPos_ = 0;
    bool limiterOn_ = false;        // 채널 매핑이 소리를 더할 때(maxRowGain > 1)만 켠다
    double limiterGain_ = 1.0;      // 리미터 이득 g. configure·reset과 페이드인을 시작할 때(흐름 시작, 넘침, 다시 맞추기) 1
    double limiterRelease_ = 0.0;   // 프레임마다 g += (1 - g) x 이 값 (시간 상수 80ms)
    PipelineStats stats_{};
    bool configured_ = false;
};

}  // namespace sm
