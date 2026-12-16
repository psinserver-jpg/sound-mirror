#pragma once
// WASAPI 미러 엔진: 원본 장치 루프백 캡처 -> MirrorPipeline -> 대상 장치 렌더
// 오디오 스레드 하나에서 돌고, 장치가 바뀌거나 오류가 나면 저절로 다시 연결한다.
// public 메서드는 GUI 스레드에서 부른다.
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <string>

#include "core/latency.h"

namespace sm {

enum class EngineState { Stopped, Starting, Running, Waiting, Error };

enum class EngineCode {
    None,
    NoTarget,
    TargetMissing,
    SourceMissing,
    NoDefaultDevice,
    SameDevice,
    DeviceChanged,
    DeviceInUse,
    AudioServiceDown,
    TargetTimeout,
    UnsupportedFormat,
    OtherError,
};

struct EngineConfig {
    bool followDefaultSource = true;
    std::wstring sourceId;  // followDefaultSource가 false일 때만 사용
    std::wstring targetId;
    float volume = 1.0f;    // 0..1
    LatencyMode latency = LatencyMode::Normal;
};

struct EngineStatus {
    EngineState state = EngineState::Stopped;
    EngineCode code = EngineCode::None;
    std::wstring message;     // 대기·오류일 때 사용자에게 보여 줄 한국어 문구 (engineCodeMessage)
    std::wstring sourceName;  // 지금 쓰는 원본 장치 이름
    std::wstring targetName;
    double latencyMs = 0;     // 대상 쪽 추가 지연 추정
    uint64_t glitches = 0;    // 시작 후 끊김 누계 (underrun + overflow + discontinuity)
    double driftPpm = 0;
};

// 계획서 '화면 문구' 표의 엔진 문구. OtherError는 hr을 "0x%08X"로 넣는다. None은 L"".
std::wstring engineCodeMessage(EngineCode code, HRESULT hr);

class MirrorEngine {
public:
    MirrorEngine();
    ~MirrorEngine();  // stop()을 부른다
    MirrorEngine(const MirrorEngine&) = delete;
    MirrorEngine& operator=(const MirrorEngine&) = delete;

    // 오디오 스레드를 시작한다. 이미 실행 중이면 stop() 후 새 설정으로 다시 시작한다.
    void start(const EngineConfig& cfg);
    // 페이드아웃 후 스레드를 끝낸다. 최대 5초 기다리고, 넘으면 기록만 남기고 돌아온다.
    void stop();
    bool isActive() const;

    // 실행 중 볼륨 변경 (다음 렌더 주기부터)
    void setVolume(float linear);
    // 장치 목록·기본 장치가 바뀌었을 때 GUI가 부른다. 엔진이 경로를 다시 판단한다.
    void notifyDevicesChanged();

    EngineStatus status() const;

private:
    // --- private 멤버는 구현에 맞게 바꿔도 된다 ---
    static unsigned __stdcall threadEntry(void* self);
    void threadMain();

    HANDLE thread_ = nullptr;
    HANDLE stopEvent_ = nullptr;
    HANDLE wakeEvent_ = nullptr;
    EngineConfig cfg_;
    std::atomic<float> volume_{1.0f};
    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    EngineStatus status_;
};

}  // namespace sm
