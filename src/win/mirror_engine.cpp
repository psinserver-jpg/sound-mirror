// WASAPI 미러 엔진 구현
//
// 오디오 스레드 하나가 다음을 되풀이한다.
//   1. 장치 목록과 기본 장치를 읽어 decideRoute로 원본·대상을 정한다. 안 되면 Waiting으로 기다린다.
//   2. 세션: 원본 루프백 캡처 + 원본 무음 유지 렌더 + 대상 이벤트 방식 렌더를 열고, 렌더 이벤트마다
//      캡처 비우기 -> 캡처 지연 계산 -> 무음 유지 채우기 -> 대상 쓰기 -> 상태 갱신을 한다.
//   3. 세션이 오류로 끝나면 HRESULT에 따라 상태를 바꾸고 기다렸다가 다시 시도한다.
//
// 오디오 루프(세션의 렌더 이벤트 처리) 안에서는 메모리 할당, 파일 쓰기(로그), 기다리는 잠금을 하지 않는다.
// 루프 안에서 생긴 일(캡처 지연 끔, 무음 유지 실패)은 Session에 적어 두었다가 세션을 닫을 때 기록한다.
// 예외: 장치 변경 알림(wake)을 받았을 때만 장치 목록을 다시 읽는다(드문 경로라 할당을 허용).
#include "win/mirror_engine.h"

#include <windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#include <avrt.h>
#include <process.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "core/audio_format.h"
#include "core/latency.h"
#include "core/mirror_pipeline.h"
#include "core/route.h"
#include "core/text_util.h"
#include "win/com_ptr.h"
#include "win/log.h"
#include "win/wasapi_util.h"

namespace sm {

namespace {

// ---- 상수 ----
constexpr double kHnsPerMs = 10000.0;                    // REFERENCE_TIME은 100ns 단위
constexpr REFERENCE_TIME kLoopbackBufferHns = 10000000;  // 원본 루프백 캡처 버퍼 1초
constexpr REFERENCE_TIME kKeepAliveBufferHns = 1000000;  // 원본 무음 유지 렌더 버퍼 100ms
constexpr double kMinRenderBufferMs = 40.0;              // 대상 렌더 버퍼 = max(2 x renderMs, 40ms)
constexpr double kMaxExtraMs = 200.0;                    // 파이프라인: 목표보다 이만큼 더 쌓이면 넘침 처리
constexpr int kResamplerTaps = 64;
constexpr size_t kMaxPacketFrames = 48000;
constexpr DWORD kRenderWaitMs = 2000;   // 이 시간 동안 렌더 이벤트가 없으면 TargetTimeout
constexpr DWORD kRouteRetryMs = 1000;   // 경로가 안 될 때 다시 판단하는 간격
constexpr DWORD kStopWaitMs = 5000;     // stop()이 스레드 종료를 기다리는 최대 시간
constexpr DWORD kExceptionRetryMs = 2000;
constexpr double kFadeOutPlayedMs = 30.0;      // 정지 신호 뒤 새로 쓴 소리를 장치가 이만큼 재생할 때까지 렌더 (램프 20ms + 여유)
constexpr double kFadeOutLimitMs = 100.0;      // 페이드아웃 기본 한도. 정지 순간 이미 큐에 있던 양만큼 늘린다
constexpr double kFadeOutLimitMaxMs = 300.0;   // 페이드아웃 절대 한도
constexpr int kMaxPacketsPerPeriod = 256;      // 한 주기에 꺼낼 캡처 패킷 상한 (드라이버 이상 대비)
constexpr double kLagMinSeconds = -0.005;      // 캡처 지연 허용 범위 [-5ms, 0.5초]
constexpr double kLagMaxSeconds = 0.5;
constexpr unsigned kFailLogEvery = 100;        // 같은 오류가 이어지면 이 횟수마다 한 번만 기록

constexpr DWORD kFlagDiscontinuity = static_cast<DWORD>(AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY);
constexpr DWORD kFlagSilent = static_cast<DWORD>(AUDCLNT_BUFFERFLAGS_SILENT);
constexpr DWORD kFlagTimestampError = static_cast<DWORD>(AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR);

// ---- 작은 도우미 ----

float clampVolume(float v) {
    if (!(v >= 0.0f)) return 0.0f;  // NaN도 0으로
    return v > 1.0f ? 1.0f : v;
}

REFERENCE_TIME msToHns(double ms) { return std::llround(ms * kHnsPerMs); }  // REFERENCE_TIME == long long

HRESULT lastErrorHr() {
    const DWORD err = GetLastError();
    return err != 0 ? HRESULT_FROM_WIN32(err) : E_FAIL;
}

int64_t qpcCounter() {
    LARGE_INTEGER c{};
    QueryPerformanceCounter(&c);
    return c.QuadPart;
}

int64_t qpcFrequency() {
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    return f.QuadPart > 0 ? f.QuadPart : 1;
}

// QPC 값 -> 100ns 단위. GetBuffer의 pu64QPCPosition과 같은 단위다.
// counter x 10^7이 넘치지 않게 몫과 나머지를 따로 계산한다.
int64_t qpcToHns(int64_t counter, int64_t freq) {
    const int64_t whole = counter / freq;
    const int64_t rest = counter % freq;
    return whole * 10000000 + rest * 10000000 / freq;
}

double qpcSeconds(int64_t ticks, int64_t freq) { return static_cast<double>(ticks) / static_cast<double>(freq); }

// 0x%08X (printf 계열의 %s/%ls 차이를 피하려고 직접 만든다)
std::wstring hex8(uint32_t v) {
    static const wchar_t kDigits[] = L"0123456789ABCDEF";
    std::wstring s(8, L'0');
    for (int i = 7; i >= 0; --i) {
        s[static_cast<size_t>(i)] = kDigits[v & 0xFu];
        v >>= 4;
    }
    return s;
}

const wchar_t* sampleTypeName(SampleType t) {
    switch (t) {
        case SampleType::Float32: return L"Float32";
        case SampleType::Int16: return L"Int16";
        case SampleType::Int24: return L"Int24";
        case SampleType::Int32: return L"Int32";
    }
    return L"?";
}

std::wstring formatText(const StreamFormat& f) {
    return std::to_wstring(f.sampleRate) + L"Hz " + std::to_wstring(f.channels) + L"ch " +
           sampleTypeName(f.sampleType) + L" mask 0x" + hex8(effectiveChannelMask(f));
}

// 해석하지 못한 mix 형식을 기록하기 위한 설명
std::wstring waveFormatText(const WAVEFORMATEX* wf) {
    if (wf == nullptr) return L"(형식 없음)";
    std::wstring s = L"tag 0x" + hex8(wf->wFormatTag) + L", " + std::to_wstring(wf->nSamplesPerSec) + L"Hz, " +
                     std::to_wstring(wf->nChannels) + L"ch, " + std::to_wstring(wf->wBitsPerSample) + L"bit";
    if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        s += L", sub 0x" + hex8(static_cast<uint32_t>(ext->SubFormat.Data1)) + L", valid " +
             std::to_wstring(ext->Samples.wValidBitsPerSample) + L"bit";
    }
    return s;
}

const wchar_t* routeStatusName(RouteStatus st) {
    switch (st) {
        case RouteStatus::Ok: return L"Ok";
        case RouteStatus::NoTarget: return L"NoTarget";
        case RouteStatus::TargetMissing: return L"TargetMissing";
        case RouteStatus::NoDefaultDevice: return L"NoDefaultDevice";
        case RouteStatus::SourceMissing: return L"SourceMissing";
        case RouteStatus::SameDevice: return L"SameDevice";
    }
    return L"?";
}

EngineCode codeForRoute(RouteStatus st) {
    switch (st) {
        case RouteStatus::Ok: return EngineCode::None;
        case RouteStatus::NoTarget: return EngineCode::NoTarget;
        case RouteStatus::TargetMissing: return EngineCode::TargetMissing;
        case RouteStatus::NoDefaultDevice: return EngineCode::NoDefaultDevice;
        case RouteStatus::SourceMissing: return EngineCode::SourceMissing;
        case RouteStatus::SameDevice: return EngineCode::SameDevice;
    }
    return EngineCode::OtherError;
}

// 장치가 빠졌거나 스트림을 다시 만들어야 하는 오류
bool isDeviceGone(HRESULT hr) {
    return hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_RESOURCES_INVALIDATED ||
           hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

// 대상 렌더 이벤트가 2초 동안 오지 않았을 때 세션을 끝내는 코드
HRESULT targetTimeoutHr() { return HRESULT_FROM_WIN32(ERROR_TIMEOUT); }

// 세션이 오류로 끝났을 때 보여 줄 상태와 다시 시도하기 전 기다릴 시간
struct FailurePlan {
    EngineState state;
    EngineCode code;
    DWORD waitMs;
};

FailurePlan planForFailure(HRESULT hr) {
    if (isDeviceGone(hr)) return FailurePlan{EngineState::Waiting, EngineCode::DeviceChanged, 300};
    if (hr == AUDCLNT_E_DEVICE_IN_USE) return FailurePlan{EngineState::Error, EngineCode::DeviceInUse, 2000};
    if (hr == AUDCLNT_E_SERVICE_NOT_RUNNING) return FailurePlan{EngineState::Error, EngineCode::AudioServiceDown, 2000};
    if (hr == AUDCLNT_E_UNSUPPORTED_FORMAT) return FailurePlan{EngineState::Error, EngineCode::UnsupportedFormat, 2000};
    if (hr == targetTimeoutHr()) return FailurePlan{EngineState::Waiting, EngineCode::TargetTimeout, 300};
    return FailurePlan{EngineState::Error, EngineCode::OtherError, 2000};
}

// RAII: SRWLOCK 잠금 (오디오 루프 밖에서만 쓴다. 루프 안에서는 TryAcquire)
class SharedLock {
public:
    explicit SharedLock(SRWLOCK* l) : l_(l) { AcquireSRWLockShared(l_); }
    ~SharedLock() { ReleaseSRWLockShared(l_); }
    SharedLock(const SharedLock&) = delete;
    SharedLock& operator=(const SharedLock&) = delete;

private:
    SRWLOCK* l_;
};

class ExclusiveLock {
public:
    explicit ExclusiveLock(SRWLOCK* l) : l_(l) { AcquireSRWLockExclusive(l_); }
    ~ExclusiveLock() { ReleaseSRWLockExclusive(l_); }
    ExclusiveLock(const ExclusiveLock&) = delete;
    ExclusiveLock& operator=(const ExclusiveLock&) = delete;

private:
    SRWLOCK* l_;
};

struct CoTaskMemDeleter {
    void operator()(void* p) const { CoTaskMemFree(p); }
};
using MixFormatPtr = std::unique_ptr<WAVEFORMATEX, CoTaskMemDeleter>;

enum class WaitResult { Stop, Wake, Timeout };
enum class SessionEnd { Stopped, RouteChanged, Failed };
enum class LagOff { None, TimestampError, OutOfRange };

struct SessionOutcome {
    SessionEnd end;
    HRESULT hr;
    const wchar_t* step;  // 실패한 단계 (문자열 리터럴)
};

struct RouteInfo {
    RouteDecision decision;
    std::wstring sourceName;  // 장치 목록에서 찾은 이름 (못 찾으면 빈 문자열)
    std::wstring targetName;
};

// 세션 하나(원본·대상 장치 한 쌍)의 COM 객체와 오디오 루프 상태. 오디오 스레드만 쓴다.
struct Session {
    Session() = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() { stopStreams(); }

    // 스트림을 모두 멈춘다. 여러 번 불러도 되고, 시작하지 않은 스트림의 Stop은 아무 일도 하지 않는다.
    // Release는 소멸할 때 ComPtr가 선언의 역순(서비스 -> 클라이언트 -> 장치)으로 한다.
    void stopStreams() {
        if (dstClient) dstClient->Stop();
        if (srcClient) srcClient->Stop();
        if (keepClient) keepClient->Stop();
    }

    ComPtr<IMMDevice> srcDev;
    ComPtr<IMMDevice> dstDev;
    ComPtr<IAudioClient> srcClient;  // 원본 루프백 캡처
    ComPtr<IAudioCaptureClient> capture;
    ComPtr<IAudioClient> keepClient;  // 원본 무음 유지 렌더 (없을 수 있음)
    ComPtr<IAudioRenderClient> keepRender;
    ComPtr<IAudioClient> dstClient;  // 대상 이벤트 방식 렌더
    ComPtr<IAudioRenderClient> render;
    MirrorPipeline pipeline;  // 모든 할당은 configure()에서 (세션 열 때)

    StreamFormat srcFmt;
    StreamFormat dstFmt;
    double srcRate = 48000.0;
    double dstRate = 48000.0;
    UINT32 dstBufFrames = 0;
    UINT32 renderTargetFrames = 0;
    UINT32 keepBufFrames = 0;
    bool keepAlive = false;        // 이번 주기에도 무음 유지 스트림을 채우는지
    HRESULT keepAliveHr = S_OK;    // 루프 안에서 무음 유지가 실패한 코드 (세션을 닫을 때 기록)

    // 시간
    int64_t qpcFreq = 1;
    int64_t startCounter = 0;  // 스트림을 시작한 순간의 QPC

    // 캡처 패킷과 캡처 지연
    bool firstPacket = true;
    bool haveTimestamp = false;   // lastQpc가 유효한지
    UINT64 lastQpc = 0;           // 마지막 패킷 첫 프레임의 QPC (100ns 단위)
    UINT32 lastPacketFrames = 0;  // 마지막 패킷 프레임 수
    bool lagEnabled = true;       // false면 이번 세션은 lag 0
    LagOff lagOff = LagOff::None;
    double lagOffValue = 0.0;     // 끈 순간의 lag (프레임)
    double lagOffAtSec = 0.0;     // 끈 순간 (세션 시작 기준 초)
    unsigned lagSamples = 0;      // 진단용: 계산한 lag(자르기 전 값)의 횟수와 범위 (프레임)
    double lagRawMin = 0.0;
    double lagRawMax = 0.0;

    // 대상 렌더
    bool firstRenderEvent = true;
    bool fadingOut = false;       // 정지 페이드아웃 중이면 사용자 볼륨을 적용하지 않는다
    float appliedVolume = 1.0f;
    UINT32 lastPadding = 0;       // 마지막 주기에서 쓰기 전 padding
    UINT32 lastWritten = 0;       // 마지막 주기에서 쓴 프레임 수

    // 상태: 첫 렌더 주기를 마치면 Running으로 바꾼다. 루프 안에서 할당하지 않으려고
    // 이름은 세션을 열 때 여기 만들어 두고, 잠금 안에서는 swap만 한다.
    bool runningPublished = false;
    std::wstring sourceName;
    std::wstring targetName;
    std::wstring retiredMessage;  // 비어 있다. 지난 상태 문구와 바꿔치기하고, 세션이 끝날 때 풀린다

    const wchar_t* failStep = L"";  // 실패한 단계 (문자열 리터럴)
};

// 이번 세션은 캡처 지연을 0으로 쓴다. 루프 안에서 부르므로 기록은 세션을 닫을 때 한다.
void disableLag(Session& s, LagOff why, double lagFrames) {
    s.lagEnabled = false;
    s.lagOff = why;
    s.lagOffValue = lagFrames;
    s.lagOffAtSec = qpcSeconds(qpcCounter() - s.startCounter, s.qpcFreq);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// 화면 문구
// ---------------------------------------------------------------------------------------------

std::wstring engineCodeMessage(EngineCode code, HRESULT hr) {
    switch (code) {
        case EngineCode::None: return std::wstring();
        case EngineCode::NoTarget: return L"보낼 장치를 골라 주세요.";
        case EngineCode::TargetMissing: return L"보낼 장치가 연결되어 있지 않아요. 연결되면 자동으로 시작해요.";
        case EngineCode::SourceMissing: return L"원본 장치가 연결되어 있지 않아요. 연결되면 자동으로 시작해요.";
        case EngineCode::NoDefaultDevice: return L"윈도우 기본 출력 장치가 없어요.";
        case EngineCode::SameDevice: return L"원본과 보낼 장치가 같아요. 서로 다른 장치를 골라 주세요.";
        case EngineCode::DeviceChanged: return L"장치가 바뀌어서 다시 연결하는 중…";
        case EngineCode::DeviceInUse: return L"다른 프로그램이 장치를 독점하고 있어요. 잠시 후 다시 시도해요.";
        case EngineCode::AudioServiceDown: return L"윈도우 오디오 서비스가 꺼져 있어요. 잠시 후 다시 시도해요.";
        case EngineCode::TargetTimeout: return L"보낼 장치가 응답하지 않아요. 다시 연결하는 중…";
        case EngineCode::UnsupportedFormat: return L"이 장치의 소리 형식은 지원하지 않아요.";
        case EngineCode::OtherError:
            return L"오류가 났어요 (코드 0x" + hex8(static_cast<uint32_t>(hr)) + L"). 잠시 후 다시 시도해요.";
    }
    return std::wstring();
}

// ---------------------------------------------------------------------------------------------
// 스레드 한 번 실행분의 상태와 오디오 스레드 코드
// ---------------------------------------------------------------------------------------------

struct MirrorEngine::Run {
    Run() = default;
    Run(const Run&) = delete;
    Run& operator=(const Run&) = delete;
    ~Run() {
        if (stopEvent_) CloseHandle(stopEvent_);
        if (wakeEvent_) CloseHandle(wakeEvent_);
        if (renderEvent_) CloseHandle(renderEvent_);
    }

    void addRef() { refs_.fetch_add(1, std::memory_order_relaxed); }
    // 마지막 참조면 스스로 지운다 (엔진 몫 1 + 스레드 몫 1)
    void release() {
        if (refs_.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this;
    }

    // ---- GUI 스레드와 함께 쓰는 것 ----
    std::atomic<long> refs_{1};
    HANDLE stopEvent_ = nullptr;    // 자동 리셋. stop()이 켠다
    HANDLE wakeEvent_ = nullptr;    // 자동 리셋. notifyDevicesChanged()가 켠다
    HANDLE renderEvent_ = nullptr;  // 자동 리셋. 대상 IAudioClient::SetEventHandle
    EngineConfig cfg_;              // 스레드를 띄우기 전에 정하고, 그 뒤로는 읽기만 한다
    std::atomic<float> volume_{1.0f};
    mutable SRWLOCK lock_ = SRWLOCK_INIT;
    EngineStatus status_;           // lock_으로 보호한다

    // ---- 오디오 스레드만 쓰는 것 ----
    bool stopRequested_ = false;    // stop 이벤트를 받았다 (자동 리셋이라 따로 기억한다)
    uint64_t glitchBase_ = 0;       // 끝난 세션들의 끊김 누계
    HRESULT lastFailHr_ = S_OK;     // 같은 오류가 이어질 때 기록을 줄이려고 기억한다
    const wchar_t* lastFailStep_ = nullptr;
    unsigned failRepeat_ = 0;
    bool routeLogged_ = false;      // 같은 대기 이유를 매번 기록하지 않으려고 기억한다
    RouteDecision lastRoute_;

    EngineStatus snapshot() const;
    void setState(EngineState state, EngineCode code, HRESULT hr, std::wstring sourceName, std::wstring targetName);
    void publishLevels(Session& s, UINT32 queuedFrames);

    void threadMain();
    void serviceLoop();
    WaitResult waitControl(DWORD ms);
    bool pollStop();
    RouteInfo decide(IMMDeviceEnumerator* e) const;

    SessionOutcome runSession(IMMDeviceEnumerator* e, const RouteInfo& route);
    HRESULT openSession(IMMDeviceEnumerator* e, const RouteInfo& route, Session& s);
    void openKeepAlive(Session& s, const WAVEFORMATEX* mix);
    SessionOutcome pumpSession(IMMDeviceEnumerator* e, const RouteInfo& route, Session& s);
    HRESULT processPeriod(Session& s);
    void fadeOutForStop(Session& s);
    void closeSession(Session& s, const SessionOutcome& outcome);

    void logFailure(HRESULT hr, const wchar_t* step);
    void logRouteWaiting(const RouteDecision& d);
};

EngineStatus MirrorEngine::Run::snapshot() const {
    SharedLock guard(&lock_);
    return status_;
}

// 상태를 바꾼다 (오디오 루프 밖에서만). 문자열은 잠금 밖에서 만들고, 잠금 안에서는 swap만 한다.
void MirrorEngine::Run::setState(EngineState state, EngineCode code, HRESULT hr, std::wstring sourceName,
                                 std::wstring targetName) {
    std::wstring message = engineCodeMessage(code, hr);
    ExclusiveLock guard(&lock_);
    status_.state = state;
    status_.code = code;
    status_.message.swap(message);
    status_.sourceName.swap(sourceName);
    status_.targetName.swap(targetName);
    status_.latencyMs = 0;
    status_.driftPpm = 0;
    status_.glitches = glitchBase_;
}

// 오디오 루프 안에서 상태를 갱신한다. 기다리지 않는다: GUI가 읽는 중이면 다음 주기에 한다.
// 세션의 첫 갱신 때 Running으로 바꾼다. 문자열은 swap만 하므로 할당·해제가 없다.
void MirrorEngine::Run::publishLevels(Session& s, UINT32 queuedFrames) {
    const PipelineStats st = s.pipeline.stats();
    if (!TryAcquireSRWLockExclusive(&lock_)) return;
    const bool becameRunning = !s.runningPublished;
    if (becameRunning) {
        status_.state = EngineState::Running;
        status_.code = EngineCode::None;
        status_.message.swap(s.retiredMessage);  // 빈 문자열이 들어가고, 지난 문구는 세션이 들고 있다가 푼다
        status_.sourceName.swap(s.sourceName);
        status_.targetName.swap(s.targetName);
        s.runningPublished = true;
    }
    status_.latencyMs = st.bufferedMs + static_cast<double>(queuedFrames) * 1000.0 / s.dstRate;
    status_.glitches = glitchBase_ + st.underruns + st.overflows + st.discontinuities;
    status_.driftPpm = st.driftPpm;
    ReleaseSRWLockExclusive(&lock_);
    if (becameRunning) {
        // 소리가 다시 흐르니 오류·대기 기록 줄이기 상태를 지운다
        lastFailHr_ = S_OK;
        lastFailStep_ = nullptr;
        failRepeat_ = 0;
        routeLogged_ = false;
    }
}

// stop·wake 이벤트를 ms까지 기다린다
WaitResult MirrorEngine::Run::waitControl(DWORD ms) {
    if (stopRequested_) return WaitResult::Stop;
    const HANDLE handles[2] = {stopEvent_, wakeEvent_};
    const DWORD w = WaitForMultipleObjects(2, handles, FALSE, ms);
    if (w == WAIT_OBJECT_0) {
        stopRequested_ = true;
        return WaitResult::Stop;
    }
    if (w == WAIT_OBJECT_0 + 1) return WaitResult::Wake;
    if (w == WAIT_TIMEOUT) return WaitResult::Timeout;
    // WAIT_FAILED: 우리 이벤트 핸들이 망가졌다는 뜻이라 더 돌 수 없다. 바쁜 반복을 막으려고 스레드를 끝낸다.
    // 화면에는 오류를 남긴다 (스레드가 없는데 지난 상태가 그대로 보이지 않게).
    const HRESULT hr = lastErrorHr();
    logLine(L"엔진: WaitForMultipleObjects 실패 (%ls), 오디오 스레드를 끝냄", hrText(hr).c_str());
    setState(EngineState::Error, EngineCode::OtherError, hr, std::wstring(), std::wstring());
    stopRequested_ = true;
    return WaitResult::Stop;
}

// 기다리지 않고 stop 신호만 확인한다
bool MirrorEngine::Run::pollStop() {
    if (!stopRequested_ && WaitForSingleObject(stopEvent_, 0) == WAIT_OBJECT_0) stopRequested_ = true;
    return stopRequested_;
}

// 장치 목록과 기본 장치로 경로를 정한다 (할당이 있으므로 오디오 루프의 정상 경로에서는 부르지 않는다)
RouteInfo MirrorEngine::Run::decide(IMMDeviceEnumerator* e) const {
    const std::vector<RenderDeviceInfo> devices = listActiveRenderDevices(e);
    std::vector<std::wstring> ids;
    ids.reserve(devices.size());
    for (const RenderDeviceInfo& d : devices) ids.push_back(d.id);
    const std::wstring defaultId = defaultRenderDeviceId(e);

    RouteInfo info;
    info.decision = decideRoute(cfg_.followDefaultSource, cfg_.sourceId, defaultId, cfg_.targetId, ids);
    for (const RenderDeviceInfo& d : devices) {
        if (!info.decision.sourceId.empty() && equalsIgnoreCase(d.id, info.decision.sourceId)) info.sourceName = d.name;
        if (!info.decision.targetId.empty() && equalsIgnoreCase(d.id, info.decision.targetId)) info.targetName = d.name;
    }
    return info;
}

void MirrorEngine::Run::threadMain() {
    // 스레드마다 COM을 초기화한다 (MTA). 성공(S_OK·S_FALSE)했을 때만 끝에서 CoUninitialize.
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool comReady = SUCCEEDED(hrCom);

    // MMCSS 'Pro Audio'. 실패해도 계속한다 (스레드 우선순위만 올린다).
    DWORD taskIndex = 0;  // 처음 등록할 때는 0이어야 한다
    const HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    if (mmcss == nullptr) {
        const HRESULT hrMmcss = lastErrorHr();
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        logLine(L"엔진: MMCSS 'Pro Audio' 등록 실패 (%ls). 스레드 우선순위만 올리고 계속함", hrText(hrMmcss).c_str());
    }
    logLine(L"엔진: 오디오 스레드 시작 (MMCSS %ls)", mmcss != nullptr ? L"Pro Audio" : L"없음");

    if (!comReady) {
        logLine(L"엔진: CoInitializeEx 실패 (%ls)", hrText(hrCom).c_str());
        setState(EngineState::Error, EngineCode::OtherError, hrCom, std::wstring(), std::wstring());
        while (waitControl(INFINITE) != WaitResult::Stop) {
        }
    } else {
        while (!stopRequested_) {
            // serviceLoop 안의 COM 객체는 모두 그 안에서 풀리므로 CoUninitialize보다 먼저 정리된다.
            try {
                serviceLoop();
            } catch (...) {
                // 메모리 부족 같은 예외로 앱이 죽지 않게 한다. 잠시 뒤 처음부터 다시 시도한다.
                logLine(L"엔진: 예외로 세션을 정리하고 다시 시도함");
                setState(EngineState::Error, EngineCode::OtherError, E_OUTOFMEMORY, std::wstring(), std::wstring());
                waitControl(kExceptionRetryMs);
            }
        }
    }

    if (mmcss != nullptr) AvRevertMmThreadCharacteristics(mmcss);
    if (comReady) CoUninitialize();
    logLine(L"엔진: 오디오 스레드 끝");
}

// 바깥 루프: 경로 판단 -> 세션 -> (오류면) 기다렸다가 다시. stop 신호를 받으면 돌아온다.
void MirrorEngine::Run::serviceLoop() {
    while (!stopRequested_) {
        // 열거자는 매번 새로 만든다 (오디오 서비스가 다시 시작돼도 오래된 객체를 쓰지 않게).
        ComPtr<IMMDeviceEnumerator> enumerator;
        const HRESULT hrEnum = createDeviceEnumerator(enumerator.put());
        if (FAILED(hrEnum)) {
            const FailurePlan plan = planForFailure(hrEnum);
            setState(plan.state, plan.code, hrEnum, std::wstring(), std::wstring());
            logFailure(hrEnum, L"장치 열거자 만들기");
            waitControl(plan.waitMs);
            continue;
        }

        const RouteInfo route = decide(enumerator.get());
        if (route.decision.status != RouteStatus::Ok) {
            setState(EngineState::Waiting, codeForRoute(route.decision.status), S_OK, route.sourceName,
                     route.targetName);
            logRouteWaiting(route.decision);
            waitControl(kRouteRetryMs);  // stop이나 wake가 오면 바로 깬다
            continue;
        }

        const SessionOutcome outcome = runSession(enumerator.get(), route);
        if (stopRequested_) break;
        if (outcome.end == SessionEnd::RouteChanged) {
            // 경로가 바뀌었으면 기다리지 않고 바로 다시 판단한다
            setState(EngineState::Waiting, EngineCode::DeviceChanged, S_OK, route.sourceName, route.targetName);
            continue;
        }
        if (outcome.end == SessionEnd::Failed) {
            const FailurePlan plan = planForFailure(outcome.hr);
            setState(plan.state, plan.code, outcome.hr, route.sourceName, route.targetName);
            logFailure(outcome.hr, outcome.step);
            waitControl(plan.waitMs);  // 기다리는 동안 wake가 오면 즉시 다시 시도한다
        }
    }
}

SessionOutcome MirrorEngine::Run::runSession(IMMDeviceEnumerator* e, const RouteInfo& route) {
    if (pollStop()) return SessionOutcome{SessionEnd::Stopped, S_OK, L""};
    Session s;
    const HRESULT hrOpen = openSession(e, route, s);
    if (FAILED(hrOpen)) return SessionOutcome{SessionEnd::Failed, hrOpen, s.failStep};
    const SessionOutcome outcome = pumpSession(e, route, s);
    closeSession(s, outcome);
    return outcome;
}

// 세션을 연다: 원본 루프백 -> 원본 무음 유지 -> 대상 렌더 -> 파이프라인 -> 시작.
// 실패하면 HRESULT를 돌려주고 s.failStep에 단계를 남긴다. 정리는 Session 소멸자가 한다.
HRESULT MirrorEngine::Run::openSession(IMMDeviceEnumerator* e, const RouteInfo& route, Session& s) {
    const RouteDecision& d = route.decision;
    HRESULT hr = getDeviceById(e, d.sourceId, s.srcDev.put());
    if (FAILED(hr)) {
        s.failStep = L"원본 장치 열기 (GetDevice)";
        return hr;
    }
    hr = getDeviceById(e, d.targetId, s.dstDev.put());
    if (FAILED(hr)) {
        s.failStep = L"대상 장치 열기 (GetDevice)";
        return hr;
    }

    // ---- 1) 원본 루프백 캡처: 공유 모드, LOOPBACK, 버퍼 1초 ----
    hr = s.srcDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(s.srcClient.put()));
    if (FAILED(hr)) {
        s.failStep = L"원본 Activate(IAudioClient)";
        return hr;
    }
    WAVEFORMATEX* rawSrcMix = nullptr;
    hr = s.srcClient->GetMixFormat(&rawSrcMix);
    const MixFormatPtr srcMix(rawSrcMix);
    if (FAILED(hr)) {
        s.failStep = L"원본 GetMixFormat";
        return hr;
    }
    if (!toStreamFormat(srcMix.get(), &s.srcFmt)) {
        logLine(L"엔진: 원본 장치의 소리 형식을 해석하지 못함 (%ls)", waveFormatText(srcMix.get()).c_str());
        s.failStep = L"원본 형식 해석";
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    }
    const double srcPeriodMs = devicePeriodMs(s.srcClient.get());
    hr = s.srcClient->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, kLoopbackBufferHns, 0,
                                 srcMix.get(), nullptr);
    if (FAILED(hr)) {
        s.failStep = L"원본 루프백 Initialize";
        return hr;
    }
    hr = s.srcClient->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(s.capture.put()));
    if (FAILED(hr)) {
        s.failStep = L"원본 GetService(IAudioCaptureClient)";
        return hr;
    }

    // ---- 2) 원본 무음 유지: 아무 소리가 없어도 루프백 패킷이 끊기지 않게 (실패해도 계속) ----
    openKeepAlive(s, srcMix.get());

    // ---- 3) 대상 렌더: 공유 모드, 이벤트 방식, 버퍼 max(2 x renderMs, 40ms) ----
    hr = s.dstDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(s.dstClient.put()));
    if (FAILED(hr)) {
        s.failStep = L"대상 Activate(IAudioClient)";
        return hr;
    }
    WAVEFORMATEX* rawDstMix = nullptr;
    hr = s.dstClient->GetMixFormat(&rawDstMix);
    const MixFormatPtr dstMix(rawDstMix);
    if (FAILED(hr)) {
        s.failStep = L"대상 GetMixFormat";
        return hr;
    }
    if (!toStreamFormat(dstMix.get(), &s.dstFmt)) {
        logLine(L"엔진: 대상 장치의 소리 형식을 해석하지 못함 (%ls)", waveFormatText(dstMix.get()).c_str());
        s.failStep = L"대상 형식 해석";
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    }
    const double dstPeriodMs = devicePeriodMs(s.dstClient.get());
    const LatencyTargets targets = computeLatencyTargets(cfg_.latency, srcPeriodMs, dstPeriodMs);
    const double dstBufferMs = (std::max)(2.0 * targets.renderMs, kMinRenderBufferMs);
    hr = s.dstClient->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, msToHns(dstBufferMs), 0,
                                 dstMix.get(), nullptr);
    if (FAILED(hr)) {
        s.failStep = L"대상 렌더 Initialize";
        return hr;
    }
    ResetEvent(renderEvent_);  // 지난 세션에서 남은 신호를 지운다
    hr = s.dstClient->SetEventHandle(renderEvent_);
    if (FAILED(hr)) {
        s.failStep = L"대상 SetEventHandle";
        return hr;
    }
    hr = s.dstClient->GetBufferSize(&s.dstBufFrames);
    if (FAILED(hr)) {
        s.failStep = L"대상 GetBufferSize";
        return hr;
    }
    hr = s.dstClient->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(s.render.put()));
    if (FAILED(hr)) {
        s.failStep = L"대상 GetService(IAudioRenderClient)";
        return hr;
    }

    // ---- 4) 파이프라인 ----
    PipelineConfig pc;
    pc.input = s.srcFmt;
    pc.output = s.dstFmt;
    pc.targetBufferMs = targets.bufferMs;
    pc.maxExtraMs = kMaxExtraMs;
    pc.resamplerTaps = kResamplerTaps;
    pc.maxPacketFrames = kMaxPacketFrames;
    if (!s.pipeline.configure(pc)) {
        s.failStep = L"파이프라인 설정";
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    }
    s.appliedVolume = volume_.load(std::memory_order_relaxed);
    s.pipeline.setVolume(s.appliedVolume);
    s.srcRate = static_cast<double>(s.srcFmt.sampleRate);
    s.dstRate = static_cast<double>(s.dstFmt.sampleRate);
    const double wantFrames = std::floor(targets.renderMs * s.dstRate / 1000.0 + 0.5);
    s.renderTargetFrames =
        static_cast<UINT32>((std::min)((std::max)(wantFrames, 1.0), static_cast<double>(s.dstBufFrames)));

    // 대상 버퍼에 무음 renderTargetFrames를 먼저 써 둔다 (시작 직후 굶지 않게)
    BYTE* prefill = nullptr;
    hr = s.render->GetBuffer(s.renderTargetFrames, &prefill);
    if (FAILED(hr)) {
        s.failStep = L"대상 GetBuffer (처음 무음)";
        return hr;
    }
    hr = s.render->ReleaseBuffer(s.renderTargetFrames, kFlagSilent);
    if (FAILED(hr)) {
        s.failStep = L"대상 ReleaseBuffer (처음 무음)";
        return hr;
    }

    // ---- 이름과 기록: 스트림을 시작하기 전에 한다 (시작한 뒤 기록하느라 처음 무음을 다 써 버리지 않게) ----
    s.sourceName = deviceFriendlyName(s.srcDev.get());
    if (s.sourceName.empty()) s.sourceName = route.sourceName;
    s.targetName = deviceFriendlyName(s.dstDev.get());
    if (s.targetName.empty()) s.targetName = route.targetName;
    logLine(L"엔진: 세션 시작 - 원본 \"%ls\" [%ls], 대상 \"%ls\" [%ls]", s.sourceName.c_str(), d.sourceId.c_str(),
            s.targetName.c_str(), d.targetId.c_str());
    logLine(L"엔진: 원본 %ls, 주기 %.2f ms / 대상 %ls, 주기 %.2f ms", formatText(s.srcFmt).c_str(), srcPeriodMs,
            formatText(s.dstFmt).c_str(), dstPeriodMs);
    logLine(L"엔진: 목표 버퍼 %.1f ms, 렌더 목표 %.1f ms (%u프레임), 대상 버퍼 %u프레임 (요청 %.1f ms), 무음 유지 %ls",
            targets.bufferMs, targets.renderMs, static_cast<unsigned>(s.renderTargetFrames),
            static_cast<unsigned>(s.dstBufFrames), dstBufferMs, s.keepAlive ? L"켬" : L"끔");

    // ---- 무음 유지 -> 캡처 -> 대상 순서로 시작 ----
    // 상태는 첫 렌더 주기를 마친 뒤 Running으로 바뀐다 (publishLevels). 이벤트가 오지 않는 장치라면
    // 지난 대기·오류 문구가 그대로 남아 있어야 하기 때문이다.
    HRESULT hrKeepStart = S_OK;
    if (s.keepAlive) {
        hrKeepStart = s.keepClient->Start();
        if (FAILED(hrKeepStart)) s.keepAlive = false;
    }
    hr = s.srcClient->Start();
    if (FAILED(hr)) {
        s.failStep = L"원본 루프백 Start";
        return hr;
    }
    hr = s.dstClient->Start();
    if (FAILED(hr)) {
        s.failStep = L"대상 렌더 Start";
        return hr;
    }
    s.qpcFreq = qpcFrequency();
    s.startCounter = qpcCounter();
    // 무음 유지 Start 실패는 세션을 닫을 때 기록한다 (이미 스트림이 돌고 있으므로)
    if (FAILED(hrKeepStart)) s.keepAliveHr = hrKeepStart;
    return S_OK;
}

// 원본 장치에 무음 렌더 스트림을 연다 (공유 모드, 버퍼 100ms, 전체를 SILENT로 채움).
// 실패하면 기록만 남기고 무음 유지 없이 진행한다.
void MirrorEngine::Run::openKeepAlive(Session& s, const WAVEFORMATEX* mix) {
    const wchar_t* step = L"Activate(IAudioClient)";
    HRESULT hr =
        s.srcDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(s.keepClient.put()));
    if (SUCCEEDED(hr)) {
        step = L"Initialize";
        hr = s.keepClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, kKeepAliveBufferHns, 0, mix, nullptr);
    }
    if (SUCCEEDED(hr)) {
        step = L"GetBufferSize";
        hr = s.keepClient->GetBufferSize(&s.keepBufFrames);
    }
    if (SUCCEEDED(hr)) {
        step = L"GetService(IAudioRenderClient)";
        hr = s.keepClient->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(s.keepRender.put()));
    }
    if (SUCCEEDED(hr)) {
        step = L"GetBuffer";
        BYTE* silence = nullptr;
        hr = s.keepRender->GetBuffer(s.keepBufFrames, &silence);
        if (SUCCEEDED(hr)) {
            step = L"ReleaseBuffer";
            hr = s.keepRender->ReleaseBuffer(s.keepBufFrames, kFlagSilent);
        }
    }
    if (FAILED(hr)) {
        logLine(L"엔진: 원본 무음 유지 스트림을 열지 못해 이 단계 없이 진행 (%ls: %ls)", step, hrText(hr).c_str());
        s.keepRender.reset();
        s.keepClient.reset();
        s.keepBufFrames = 0;
        s.keepAlive = false;
        return;
    }
    s.keepAlive = true;
}

// 오디오 루프: stop·wake·render 이벤트를 2초까지 기다리며 렌더 주기를 처리한다.
SessionOutcome MirrorEngine::Run::pumpSession(IMMDeviceEnumerator* e, const RouteInfo& route, Session& s) {
    const HANDLE events[3] = {stopEvent_, wakeEvent_, renderEvent_};
    for (;;) {
        const DWORD w = WaitForMultipleObjects(3, events, FALSE, kRenderWaitMs);
        if (w == WAIT_OBJECT_0 + 2) {
            const HRESULT hrPeriod = processPeriod(s);
            if (FAILED(hrPeriod)) return SessionOutcome{SessionEnd::Failed, hrPeriod, s.failStep};
            continue;
        }
        if (w == WAIT_OBJECT_0) {
            stopRequested_ = true;
            fadeOutForStop(s);
            return SessionOutcome{SessionEnd::Stopped, S_OK, L""};
        }
        if (w == WAIT_OBJECT_0 + 1) {
            // 장치 변경 알림: 경로를 다시 판단한다. 드문 경로라 여기서만 할당(장치 목록)을 허용한다.
            const RouteInfo latest = decide(e);
            const bool same = latest.decision.status == RouteStatus::Ok &&
                              equalsIgnoreCase(latest.decision.sourceId, route.decision.sourceId) &&
                              equalsIgnoreCase(latest.decision.targetId, route.decision.targetId);
            if (!same) return SessionOutcome{SessionEnd::RouteChanged, S_OK, L""};
            continue;
        }
        if (w == WAIT_TIMEOUT) {
            return SessionOutcome{SessionEnd::Failed, targetTimeoutHr(), L"대상 렌더 이벤트가 2초 동안 오지 않음"};
        }
        return SessionOutcome{SessionEnd::Failed, lastErrorHr(), L"WaitForMultipleObjects"};
    }
}

// 렌더 이벤트 한 번 처리. 할당·로그·기다리는 잠금 없음.
HRESULT MirrorEngine::Run::processPeriod(Session& s) {
    // ---- 1) 캡처 비우기: GetNextPacketSize -> GetBuffer -> pushCapture -> ReleaseBuffer 반복 ----
    UINT32 nextFrames = 0;
    HRESULT hr = s.capture->GetNextPacketSize(&nextFrames);
    if (FAILED(hr)) {
        s.failStep = L"원본 GetNextPacketSize";
        return hr;
    }
    for (int count = 0; nextFrames != 0 && count < kMaxPacketsPerPeriod; ++count) {
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        UINT64 qpcPosition = 0;  // 패킷 첫 프레임을 장치가 기록한 시각 (QPC, 100ns 단위)
        hr = s.capture->GetBuffer(&data, &frames, &flags, nullptr, &qpcPosition);
        if (FAILED(hr)) {
            s.failStep = L"원본 GetBuffer";
            return hr;
        }
        if (hr == AUDCLNT_S_BUFFER_EMPTY) break;  // 꺼낸 패킷이 없으므로 ReleaseBuffer도 하지 않는다
        if (frames > 0) {
            // 세션의 첫 패킷은 시작 때문에 DISCONTINUITY가 붙는 일이 흔하므로 세지 않는다
            if ((flags & kFlagDiscontinuity) != 0 && !s.firstPacket) s.pipeline.noteDiscontinuity();
            const bool silent = (flags & kFlagSilent) != 0 || data == nullptr;
            s.pipeline.pushCapture(data, frames, silent);
            s.firstPacket = false;
            if ((flags & kFlagTimestampError) != 0 || qpcPosition == 0) {
                if (s.lagEnabled) disableLag(s, LagOff::TimestampError, 0.0);
            } else {
                s.haveTimestamp = true;
                s.lastQpc = qpcPosition;
                s.lastPacketFrames = frames;
            }
        }
        hr = s.capture->ReleaseBuffer(frames);
        if (FAILED(hr)) {
            s.failStep = L"원본 ReleaseBuffer";
            return hr;
        }
        hr = s.capture->GetNextPacketSize(&nextFrames);
        if (FAILED(hr)) {
            s.failStep = L"원본 GetNextPacketSize";
            return hr;
        }
    }

    // ---- 2) 캡처 지연: 원본이 이미 재생했지만 아직 패킷으로 오지 않은 양 (입력 프레임) ----
    //   lag = (now - 마지막 패킷 첫 프레임 시각) x srcRate / 10^7 - 그 패킷 프레임 수. 음수는 0.
    double lagFrames = 0.0;
    if (s.lagEnabled && s.haveTimestamp) {
        const int64_t nowHns = qpcToHns(qpcCounter(), s.qpcFreq);
        const double sinceFirstFrameHns = static_cast<double>(nowHns - static_cast<int64_t>(s.lastQpc));
        const double raw = sinceFirstFrameHns * s.srcRate / 1e7 - static_cast<double>(s.lastPacketFrames);
        // 진단용 범위 기록 (루프백 타임스탬프의 기준이 장치마다 맞는지 기록 파일로 확인하려는 것)
        if (s.lagSamples == 0 || raw < s.lagRawMin) s.lagRawMin = raw;
        if (s.lagSamples == 0 || raw > s.lagRawMax) s.lagRawMax = raw;
        ++s.lagSamples;
        if (raw < kLagMinSeconds * s.srcRate || raw > kLagMaxSeconds * s.srcRate) {
            disableLag(s, LagOff::OutOfRange, raw);
        } else {
            lagFrames = (std::max)(0.0, raw);
        }
    }

    // ---- 3) 원본 무음 유지: 버퍼 빈 곳을 SILENT로 채운다 ----
    if (s.keepAlive) {
        UINT32 keepPadding = 0;
        HRESULT hrKeep = s.keepClient->GetCurrentPadding(&keepPadding);
        if (SUCCEEDED(hrKeep) && keepPadding < s.keepBufFrames) {
            const UINT32 fill = s.keepBufFrames - keepPadding;
            BYTE* silence = nullptr;
            hrKeep = s.keepRender->GetBuffer(fill, &silence);
            if (SUCCEEDED(hrKeep)) hrKeep = s.keepRender->ReleaseBuffer(fill, kFlagSilent);
        }
        if (FAILED(hrKeep)) {
            if (isDeviceGone(hrKeep)) {
                s.failStep = L"원본 무음 유지 스트림";
                return hrKeep;
            }
            // 무음 유지는 없어도 동작한다. 이번 세션에서는 끄고, 기록은 세션을 닫을 때 한다.
            s.keepAlive = false;
            s.keepAliveHr = hrKeep;
        }
    }

    // ---- 4) 대상 쓰기 ----
    UINT32 padding = 0;
    hr = s.dstClient->GetCurrentPadding(&padding);
    if (FAILED(hr)) {
        s.failStep = L"대상 GetCurrentPadding";
        return hr;
    }
    // 첫 이벤트가 아닌데 큐가 비었으면 장치가 굶은 것이다 (소리가 이미 끊겼다)
    if (!s.firstRenderEvent && padding == 0) s.pipeline.noteDiscontinuity();
    s.firstRenderEvent = false;

    if (!s.fadingOut) {
        const float wanted = volume_.load(std::memory_order_relaxed);
        // 바뀌었는지만 본다. 둘 다 clampVolume을 거친 같은 값에서 오므로 정확히 비교해도 된다.
        if (wanted != s.appliedVolume) {
            s.pipeline.setVolume(wanted);  // 파이프라인이 20ms 램프로 바꾼다
            s.appliedVolume = wanted;
        }
    }

    const UINT32 toWrite = framesToWrite(s.renderTargetFrames, padding, s.dstBufFrames);
    if (toWrite > 0) {
        BYTE* out = nullptr;
        hr = s.render->GetBuffer(toWrite, &out);
        if (FAILED(hr)) {
            s.failStep = L"대상 GetBuffer";
            return hr;
        }
        s.pipeline.render(out, toWrite, lagFrames);
        hr = s.render->ReleaseBuffer(toWrite, 0);
        if (FAILED(hr)) {
            s.failStep = L"대상 ReleaseBuffer";
            return hr;
        }
    }
    s.lastPadding = padding;
    s.lastWritten = toWrite;

    // ---- 5) 상태 ----
    publishLevels(s, padding + toWrite);
    return S_OK;
}

// stop 신호를 받았을 때: 볼륨을 0으로 내리고(20ms 램프), 정지 신호 뒤에 쓴 소리를 장치가 30ms 이상
// 재생할 때까지 렌더를 이어 간 뒤 돌아온다. 정지 순간 큐에 있던 소리가 먼저 재생되므로, 쓴 양만 세면
// 램프가 재생되기 전에 Stop해서 '퍽' 소리가 날 수 있다. 그래서 '쓴 양 - 쓰기 전 padding'(= 재생된 새 소리)을 본다.
void MirrorEngine::Run::fadeOutForStop(Session& s) {
    if (!s.pipeline.stats().flowing) return;  // 소리가 나가고 있지 않으면 큐에는 무음뿐이다
    s.fadingOut = true;
    s.pipeline.setVolume(0.0f);

    UINT32 queued = 0;
    if (FAILED(s.dstClient->GetCurrentPadding(&queued))) queued = 0;
    const double limitMs =
        (std::min)(kFadeOutLimitMaxMs, kFadeOutLimitMs + static_cast<double>(queued) * 1000.0 / s.dstRate);
    const double needFrames = kFadeOutPlayedMs * s.dstRate / 1000.0;
    const int64_t begin = qpcCounter();
    double written = 0.0;
    for (;;) {
        const double leftMs = limitMs - qpcSeconds(qpcCounter() - begin, s.qpcFreq) * 1000.0;
        if (leftMs <= 0.0) break;
        if (WaitForSingleObject(renderEvent_, static_cast<DWORD>(std::ceil(leftMs))) != WAIT_OBJECT_0) break;
        const double writtenBefore = written;
        if (FAILED(processPeriod(s))) break;
        written += static_cast<double>(s.lastWritten);
        if (writtenBefore - static_cast<double>(s.lastPadding) >= needFrames) break;
    }
}

// 세션을 닫는다: 스트림을 먼저 멈추고, 끊김 누계를 더하고, 루프 안에서 미뤄 둔 일을 기록한다.
void MirrorEngine::Run::closeSession(Session& s, const SessionOutcome& outcome) {
    s.stopStreams();
    const PipelineStats st = s.pipeline.stats();
    glitchBase_ += st.underruns + st.overflows + st.discontinuities;

    const wchar_t* reason = L"오류";
    switch (outcome.end) {
        case SessionEnd::Stopped: reason = L"중지"; break;
        case SessionEnd::RouteChanged: reason = L"장치 경로 바뀜"; break;
        case SessionEnd::Failed: reason = L"오류"; break;
    }
    logLine(L"엔진: 세션 끝 (%ls) - %.1f초, 모자람 %u회, 넘침 %u회, 불연속 %u회, 보정 %.1f ppm", reason,
            qpcSeconds(qpcCounter() - s.startCounter, s.qpcFreq), static_cast<unsigned>(st.underruns),
            static_cast<unsigned>(st.overflows), static_cast<unsigned>(st.discontinuities), st.driftPpm);
    if (s.lagSamples > 0) {
        logLine(L"엔진: 캡처 지연 측정 %u회, 범위 %.2f ~ %.2f ms", s.lagSamples, s.lagRawMin * 1000.0 / s.srcRate,
                s.lagRawMax * 1000.0 / s.srcRate);
    }
    if (s.lagOff == LagOff::TimestampError) {
        logLine(L"엔진: 캡처 타임스탬프 오류가 있어 세션 %.1f초부터 캡처 지연을 0으로 씀", s.lagOffAtSec);
    } else if (s.lagOff == LagOff::OutOfRange) {
        logLine(L"엔진: 캡처 지연 %.1f ms가 허용 범위 밖이라 세션 %.1f초부터 캡처 지연을 0으로 씀",
                s.lagOffValue * 1000.0 / s.srcRate, s.lagOffAtSec);
    }
    if (FAILED(s.keepAliveHr)) {
        logLine(L"엔진: 원본 무음 유지 스트림이 실패해 이 세션에서는 껐음 (%ls)", hrText(s.keepAliveHr).c_str());
    }
}

// 같은 오류가 이어지면 처음 한 번과 kFailLogEvery번마다만 기록한다
void MirrorEngine::Run::logFailure(HRESULT hr, const wchar_t* step) {
    const bool same = hr == lastFailHr_ && lastFailStep_ != nullptr && std::wcscmp(step, lastFailStep_) == 0;
    if (same) {
        ++failRepeat_;
        if (failRepeat_ % kFailLogEvery == 0) {
            logLine(L"엔진: 같은 오류가 %u번 이어짐 - %ls (%ls)", failRepeat_ + 1, step, hrText(hr).c_str());
        }
        return;
    }
    lastFailHr_ = hr;
    lastFailStep_ = step;
    failRepeat_ = 0;
    logLine(L"엔진: 오류 - %ls (%ls)", step, hrText(hr).c_str());
}

// 대기 이유가 바뀔 때만 기록한다
void MirrorEngine::Run::logRouteWaiting(const RouteDecision& d) {
    if (routeLogged_ && d.status == lastRoute_.status && d.sourceId == lastRoute_.sourceId &&
        d.targetId == lastRoute_.targetId) {
        return;
    }
    routeLogged_ = true;
    lastRoute_ = d;
    logLine(L"엔진: 대기 - %ls (원본 [%ls], 대상 [%ls])", routeStatusName(d.status), d.sourceId.c_str(),
            d.targetId.c_str());
}

// ---------------------------------------------------------------------------------------------
// MirrorEngine (GUI 스레드)
// ---------------------------------------------------------------------------------------------

MirrorEngine::MirrorEngine() = default;

MirrorEngine::~MirrorEngine() { stop(); }

void MirrorEngine::start(const EngineConfig& cfg) {
    stop();

    Run* run = new (std::nothrow) Run();
    if (run == nullptr) {
        logLine(L"엔진: 메모리가 모자라 시작하지 못함");
        return;
    }
    const float volume = clampVolume(cfg.volume);
    run->cfg_ = cfg;
    run->volume_.store(volume, std::memory_order_relaxed);
    run->status_.state = EngineState::Starting;
    // 자동 리셋 이벤트 세 개. 실패 코드는 바로 받아 둔다 (기록하면서 GetLastError가 바뀔 수 있다).
    HRESULT hrEvents = S_OK;
    HANDLE* const slots[3] = {&run->stopEvent_, &run->wakeEvent_, &run->renderEvent_};
    for (HANDLE* slot : slots) {
        *slot = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (*slot == nullptr && SUCCEEDED(hrEvents)) hrEvents = lastErrorHr();
    }
    run_ = run;

    logLine(L"엔진: 시작 - 원본 %ls, 대상 [%ls], 지연 설정 %d, 볼륨 %.2f",
            cfg.followDefaultSource ? L"(윈도우 기본 출력 장치)" : cfg.sourceId.c_str(), cfg.targetId.c_str(),
            static_cast<int>(cfg.latency), static_cast<double>(volume));

    if (FAILED(hrEvents)) {
        run->setState(EngineState::Error, EngineCode::OtherError, hrEvents, std::wstring(), std::wstring());
        logLine(L"엔진: 이벤트를 만들지 못함 (%ls)", hrText(hrEvents).c_str());
        return;
    }

    run->addRef();  // 스레드 몫
    const uintptr_t handle = _beginthreadex(nullptr, 0, &MirrorEngine::threadEntry, run, 0, nullptr);
    if (handle == 0) {
        const HRESULT hr = lastErrorHr();
        run->release();  // 스레드 몫을 되돌린다
        run->setState(EngineState::Error, EngineCode::OtherError, hr, std::wstring(), std::wstring());
        logLine(L"엔진: 오디오 스레드를 만들지 못함 (%ls)", hrText(hr).c_str());
        return;
    }
    thread_ = reinterpret_cast<HANDLE>(handle);
}

void MirrorEngine::stop() {
    if (run_ == nullptr) return;
    if (thread_ != nullptr) {
        SetEvent(run_->stopEvent_);
        const DWORD waited = WaitForSingleObject(thread_, kStopWaitMs);
        if (waited != WAIT_OBJECT_0) {
            // 스레드는 자기 몫의 참조를 들고 있으므로, 나중에 끝나면 스스로 정리한다
            logLine(L"엔진: 오디오 스레드가 %u ms 안에 끝나지 않아 기다리지 않고 돌아감",
                    static_cast<unsigned>(kStopWaitMs));
        }
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    run_->release();
    run_ = nullptr;
    logLine(L"엔진: 중지");
}

bool MirrorEngine::isActive() const { return run_ != nullptr; }

void MirrorEngine::setVolume(float linear) {
    if (run_ != nullptr) run_->volume_.store(clampVolume(linear), std::memory_order_relaxed);
}

void MirrorEngine::notifyDevicesChanged() {
    if (run_ != nullptr && run_->wakeEvent_ != nullptr) SetEvent(run_->wakeEvent_);
}

EngineStatus MirrorEngine::status() const {
    if (run_ == nullptr) return EngineStatus{};
    return run_->snapshot();
}

unsigned __stdcall MirrorEngine::threadEntry(void* run) {
    Run* self = static_cast<Run*>(run);
    self->threadMain();
    self->release();  // 스레드 몫. 엔진이 이미 놓았으면 여기서 지워진다
    return 0;
}

}  // namespace sm
