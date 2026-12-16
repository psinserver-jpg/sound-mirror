#pragma once
// 미러 파이프라인 장시간 시뮬레이터 (테스트 전용, 계획서 Task 6)
// 원본 장치(캡처 패킷)와 대상 장치(렌더 이벤트·소비)를 각자의 클럭으로 흉내 내고,
// 그 사이에서 MirrorPipeline을 엔진(Task 8)과 같은 순서로 부른다.
//
// - 캡처 패킷 i는 원본 프레임 [i*N, (i+1)*N)을 담는다 (N = srcPeriodMs * inRate / 1000).
//   시작 시각 start_i = i * srcPeriod / (1 + srcPpm*1e-6), 끝 시각 end_i = start_{i+1}.
//   내용은 원본 시간축에서 위상이 이어지는 톤이다.
// - 패킷은 burst개씩 묶여 온다. 묶음은 마지막 패킷의 end + U(0, jitterMs)에 한꺼번에 도착한다
//   (burst 1이면 패킷마다 end_i + U(0, jitterMs)).
// - 렌더 이벤트 k는 k * dstPeriod / (1 + dstPpm*1e-6) + U(0, jitterMs)에 일어난다.
// - 대상 장치는 시작할 때 renderTargetFrames만큼 무음을 써 둔 상태이고,
//   t * outRate * (1 + dstPpm*1e-6)로 소비한다. 모자라면 굶은 것으로 센다.
// - 이벤트 처리: 도착한 패킷 push -> 굶었으면 noteDiscontinuity -> lag 계산 -> render
//   -> (useLagGuard면) LagGuard::noteUnderruns
// - lag는 엔진 식으로 잰다: raw = (t - 마지막 패킷 첫 프레임의 보고 시각) x inRate - 그 패킷 프레임 수.
//   보고 시각은 start_i - lagBiasMs다. useLagGuard면 엔진처럼 LagGuard::accept(raw, t)
//   (처음 측정 기간 1초는 0), 아니면 max(0, raw)를 render에 넘긴다.
// - 지터는 seed로 만든 결정적 의사난수다.
#include <cstdint>
#include <vector>

#include "core/lag_guard.h"
#include "core/mirror_pipeline.h"

struct SimEvent {
    double startSec;  // [startSec, endSec) 구간
    double endSec;
    enum Kind {
        SilentPackets,  // 이 구간에 끝나는 패킷은 silent 플래그로 보낸다
        NoPackets,      // 이 구간에 끝나는 패킷은 오지 않는다
        RenderStall     // 이 구간의 렌더 이벤트는 건너뛴다 (오디오 스레드 멈춤)
    } kind;
};

struct SimSpec {
    sm::PipelineConfig cfg;
    double srcPpm = 0, dstPpm = 0;            // 실제 시간 대비 장치 클럭 오차
    double srcPeriodMs = 10, dstPeriodMs = 10;
    double jitterMs = 1.0;                    // 패킷 도착과 렌더 이벤트의 늦음 U(0, jitterMs)
    double renderTargetMs = 25;               // 대상 장치 버퍼에 유지할 양
    double renderBufferMs = 50;               // 대상 장치 버퍼 크기
    double seconds = 60;
    bool useCaptureLag = true;                // false면 lag 0
    double lagBiasMs = 0;                     // 보고된 패킷 타임스탬프가 실제보다 이만큼 이르다 (측정 lag가 그만큼 크다)
    int burst = 1;                            // 패킷이 burst개씩 묶여, 묶음의 마지막 패킷이 도착할 때 한꺼번에 도착한다
    bool useLagGuard = false;                 // true면 엔진처럼 sm::LagGuard로 lag를 거른다
                                              // ({inRate, cfg.targetBufferMs}, 처음 1초는 lag 0)
    std::vector<SimEvent> events;
    double toneHz = 1000;
    float toneAmp = 0.25f;
    double statsFromSec = 2.0;                // SimResult의 횟수·채움 범위는 이 시각 이후만
    double recordFromSec = -1;                // 0 이상이고 recordSeconds > 0이면 출력을 기록
    double recordSeconds = 0;
    uint32_t seed = 1;
};

struct SimResult {
    // statsFromSec 이후 늘어난 수
    uint64_t underruns = 0, overflows = 0, discontinuities = 0, deviceStarved = 0;
    // statsFromSec 이후 매 render 직후 bufferedMs() 즉시값의 범위 (그런 render가 없으면 0)
    double minBufferedMs = 0, maxBufferedMs = 0;
    // [recordFromSec, recordFromSec + recordSeconds) 동안 render한 출력 (float, interleaved, 출력 채널)
    std::vector<float> recorded;
    sm::PipelineStats finalStats;
    // lag 상태 (useLagGuard일 때만): 끝났을 때 꺼져 있었는지, 끈 이유와 시각(초)
    bool lagOff = false;
    sm::LagOffReason lagOffReason = sm::LagOffReason::None;
    double lagOffAtSec = 0;
    // lag를 쓴 적이 있는지: useLagGuard면 처음 측정 기간을 지나 쓰기 시작했는지(LagGuard::applied),
    // 아니면 useCaptureLag (처음부터 쓴다)
    bool lagApplied = false;
    // 엔진 식으로 잰 lag(자르기 전)의 범위 (ms, 시뮬레이션 전체, 진단용. 잰 적이 없으면 0)
    double minRawLagMs = 0, maxRawLagMs = 0;
};

// spec.cfg로 파이프라인을 만들어 seconds초를 흉내 낸다. configure가 실패하면 빈 결과.
SimResult runSim(const SimSpec& spec);
