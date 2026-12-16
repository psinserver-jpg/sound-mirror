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
    uint64_t glitches = 0;    // 시작 후 끊김 누계 (underrun + overflow + discontinuity. 원본이 빠진 뒤의 underrun은 뺀다)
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
    // 스레드 한 번 실행분이 쓰는 모든 상태(설정 복사본, stop·wake·render 이벤트, 볼륨, SRWLOCK으로 보호하는
    // 상태 스냅샷)와 오디오 스레드 코드. 정의는 mirror_engine.cpp에 있다.
    // 엔진과 스레드가 참조 수로 함께 소유한다. 그래서 stop()이 5초를 기다려도 끝나지 않은 스레드가
    // 나중에 끝나더라도 이미 사라졌을 수 있는 엔진 객체를 건드리지 않는다.
    struct Run;
    static unsigned __stdcall threadEntry(void* run);

    HANDLE thread_ = nullptr;  // 지금 오디오 스레드 (없으면 nullptr). GUI 스레드만 바꾼다
    Run* run_ = nullptr;       // start()부터 stop()까지 유지. GUI 스레드만 바꾼다
};

}  // namespace sm
