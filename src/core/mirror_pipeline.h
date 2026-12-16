#pragma once
// 캡처 패킷 -> 렌더 버퍼 (플랫폼 독립)
// 형식 변환, 채널 매핑, 리샘플링, 클럭 보정, priming·넘침·모자람 처리, 볼륨 램프, 통계를 맡는다.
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
    double targetBufferMs = 20.0;  // 목표 채움 (입력 기준 ms)
    double maxExtraMs = 200.0;     // 목표보다 이만큼 더 쌓이면 재동기화
    int resamplerTaps = 64;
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
    PipelineConfig cfg_{};
    ChannelMapper mapper_;
    StreamResampler resampler_;
    DriftController drift_;
    std::vector<float> convBuf_;  // 입력 float (입력 채널)
    std::vector<float> mapBuf_;   // 채널 매핑 결과 (출력 채널)
    std::vector<float> outBuf_;   // 렌더용 float (출력 채널)
    double targetFrames_ = 0;
    double maxExtraFrames_ = 0;
    bool flowing_ = false;
    bool resyncRequested_ = false;
    float volume_ = 1.0f;
    float volumeTarget_ = 1.0f;
    size_t fadeInTotal_ = 0;
    size_t fadeInPos_ = 0;
    PipelineStats stats_{};
    bool configured_ = false;
};

}  // namespace sm
