// smtest: SoundMirror 종단 간 테스트 도구 (콘솔 프로그램, wmain)
//
// CI의 윈도우 러너(가상 오디오 장치)나 실제 PC에서 엔진을 진짜 장치로 돌려 본다.
//   smtest list
//       활성 출력 장치마다 번호 | 이름 | 기본 여부 | mix 형식 | 하드웨어 볼륨 여부
//   smtest e2e --source <번호|이름 일부> --target <번호|이름 일부> [--seconds 8] [--latency low|normal|stable]
//       원본에 997Hz 톤을 재생하고 엔진을 돌린 뒤, 대상 장치를 루프백으로 녹음해 진폭·끊김·SNR을 판정한다.
//       엔진이 DeviceInUse로 Running에 이르지 못하면 대상에 평범한 렌더 스트림을 따로 열어 원인을 가린다.
//   smtest same-device --device <번호|이름 일부>
//       원본=대상으로 시작하면 2초 안에 Waiting/SameDevice가 되고, 하울링(루프백 소리)이 없어야 한다.
//   smtest volume-probe --source <…> --target <…>
//       원본 장치 볼륨(1.0, 0.5)에 따라 대상에서 잰 레벨이 얼마나 바뀌는지 출력한다 (정보용).
//   공통 선택 인자: --log <파일>  엔진 기록(logLine)을 그 파일에 남긴다.
//
// 종료 코드: 0 통과, 1 실패, 2 준비 실패(장치 없음, 인자 오류 등),
//            3 건너뜀(드라이버가 원본·대상 두 출력 장치를 동시에 열지 못해 이 조합으로는 시험할 수 없음).
//            volume-probe는 인자 오류가 아니면 0이다 (건너뛰면 3).
// 출력은 CI 로그가 깨지지 않게 ASCII 영어로만 한다 (장치 이름의 ASCII 밖 글자는 '?'로 바꾼다).
//
// 장치 형식이 무엇이든(float/정수, 채널 수, 샘플레이트) 동작하도록 톤 재생과 녹음은 각 장치의
// 공유 모드 mix 형식을 그대로 쓰고, 변환은 코어의 toFloat/fromFloat로 한다.
#include <windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <avrt.h>
#include <process.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <limits>
#include <string>
#include <vector>

#include "core/audio_format.h"
#include "core/channel_map.h"
#include "core/latency.h"
#include "core/text_util.h"
#include "win/com_ptr.h"
#include "win/log.h"
#include "win/mirror_engine.h"
#include "win/wasapi_util.h"

namespace {

using sm::ComPtr;

// ---------------------------------------------------------------- 상수

constexpr int kExitPass = 0;
constexpr int kExitFail = 1;
constexpr int kExitSetup = 2;
constexpr int kExitSkip = 3;  // 건너뜀: 드라이버가 원본·대상 두 장치를 동시에 열지 못한다 (SoundMirror 실패 아님)

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

constexpr double kToneHz = 997.0;        // 1kHz·샘플레이트와 딱 맞아떨어지지 않게 고른 시험 톤
constexpr double kToneAmp = 0.25;        // 원본 모든 채널에 재생하는 진폭 (대상 채널이 넘치면 줄인다)
constexpr double kMaxExpectedAmp = 0.5;  // 대상 채널이 받는 톤 진폭의 상한 (다운믹스 합이 커도 잘리지 않게)
constexpr double kSeedAmp = 0.05;        // same-device: 하울링을 일으킬 씨앗 소리의 진폭
constexpr double kSeedSeconds = 0.3;     // same-device: 씨앗 소리 길이 (그 뒤로는 무음을 계속 낸다)

constexpr REFERENCE_TIME kToneBufferHns = 1000000;      // 톤 렌더 버퍼 100ms
constexpr REFERENCE_TIME kCaptureBufferHns = 10000000;  // 루프백 녹음 버퍼 1초 (폴링이 늦어도 넘치지 않게)
constexpr REFERENCE_TIME kProbeBufferHns = 1000000;     // DeviceInUse 진단용 렌더 버퍼 100ms

constexpr double kRunTimeoutSec = 10.0;       // 엔진이 Running이 되기를 기다리는 최대 시간
constexpr double kSettleSec = 1.5;            // Running 뒤 녹음 시작 전까지 기다리는 시간
constexpr double kPrerollSec = 0.1;           // 루프백 녹음 맨 앞은 분석에서 뺀다
constexpr double kNoDataTimeoutSec = 3.0;     // 루프백 패킷이 이만큼 안 오면 녹음 실패
constexpr double kSameDeviceDeadlineSec = 2.0;
constexpr double kVolumeChangeWaitSec = 0.5;  // volume-probe: 볼륨을 바꾼 뒤 엔진 지연을 지나 녹음할 때까지
constexpr double kProbeRecordSec = 1.0;

// 판정 기준 (계획서 Task 10)
constexpr double kAmpTolDb = 1.5;        // 100ms 블록 진폭: 기대값 ±1.5dB
constexpr double kDropoutRatio = 0.5;    // 10ms 블록 RMS가 기대 RMS의 50% 아래면 끊김
constexpr double kMinSnrDb = 40.0;       // 사인 맞춤 SNR 하한
constexpr double kHowlRmsLimit = 1e-4;   // same-device 루프백 RMS 상한

// 사인 맞춤 설정
constexpr double kBlockSec = 0.1;              // 진폭·SNR 판정 블록 100ms
constexpr double kDropoutBlockSec = 0.01;      // 끊김 검사 창 10ms (1표본씩 밀며 본다)
constexpr double kFreqSearchHalfRange = 8.0;   // 997Hz ± 8Hz (클럭 보정 최대 0.5% + 장치 클럭 오차)
constexpr double kGoldenTolHz = 1e-7;          // 황금분할 탐색을 멈추는 구간 폭
constexpr int kGoldenMaxIter = 200;
constexpr double kWholeFitMaxSteps = 400.0;    // 전체 구간 맞춤(정보용) 거친 격자 최대 개수
constexpr double kWholeFitWorkBudget = 3e8;    // 전체 구간 맞춤: 격자 개수 x 표본 수 상한 (정보용이라 시간 제한)
constexpr size_t kReseedInterval = 4096;       // 회전 점화식을 이 간격마다 sin/cos로 다시 맞춘다

constexpr DWORD kFlagDiscontinuity = static_cast<DWORD>(AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY);
constexpr DWORD kFlagSilent = static_cast<DWORD>(AUDCLNT_BUFFERFLAGS_SILENT);

// Ctrl+C가 오면 켠다. 기다리는 곳마다 확인해서 정리(볼륨 되돌리기 등)를 마치고 끝낸다.
std::atomic<bool> g_abort{false};

BOOL WINAPI onConsoleCtrl(DWORD ctrlType) {
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT) {
        g_abort.store(true);
        return TRUE;
    }
    return FALSE;
}

// ---------------------------------------------------------------- 시간·문자열 도우미

double nowSeconds() {
    static const double frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return static_cast<double>(f.QuadPart);
    }();
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return static_cast<double>(counter.QuadPart) / frequency;
}

// 콘솔 출력용: ASCII 인쇄 문자만 남기고, 줄바꿈·탭은 공백, 나머지는 '?'
std::string ascii(const std::wstring& text) {
    std::string out;
    out.reserve(text.size());
    for (wchar_t wc : text) {
        const unsigned long code = static_cast<unsigned long>(wc);
        if (code == 0x0D || code == 0x0A || code == 0x09) {
            out.push_back(' ');
        } else if (code >= 0x20 && code < 0x7F) {
            out.push_back(static_cast<char>(code));
        } else {
            out.push_back('?');
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// "0x88890004 AUDCLNT_E_DEVICE_INVALIDATED" 같은 HRESULT 설명 (ASCII)
std::string hrString(HRESULT hr) { return ascii(sm::hrText(hr)); }

void printError(const char* what, HRESULT hr) { std::printf("ERROR: %s: %s\n", what, hrString(hr).c_str()); }

std::wstring lowerAscii(const std::wstring& text) {
    std::wstring out = text;
    for (wchar_t& wc : out) {
        if (wc >= L'A' && wc <= L'Z') wc = static_cast<wchar_t>(wc - L'A' + L'a');
    }
    return out;
}

double toDb(double linear) { return 20.0 * std::log10(std::max(linear, 1e-12)); }

double medianOf(std::vector<double> values) {
    if (values.empty()) return 0.0;
    const size_t mid = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(mid), values.end());
    return values[mid];
}

const char* sampleTypeName(sm::SampleType type) {
    switch (type) {
        case sm::SampleType::Float32: return "float32";
        case sm::SampleType::Int16: return "int16";
        case sm::SampleType::Int24: return "int24";
        case sm::SampleType::Int32: return "int32";
    }
    return "?";
}

const char* stateName(sm::EngineState state) {
    switch (state) {
        case sm::EngineState::Stopped: return "Stopped";
        case sm::EngineState::Starting: return "Starting";
        case sm::EngineState::Running: return "Running";
        case sm::EngineState::Waiting: return "Waiting";
        case sm::EngineState::Error: return "Error";
    }
    return "?";
}

const char* codeName(sm::EngineCode code) {
    switch (code) {
        case sm::EngineCode::None: return "None";
        case sm::EngineCode::NoTarget: return "NoTarget";
        case sm::EngineCode::TargetMissing: return "TargetMissing";
        case sm::EngineCode::SourceMissing: return "SourceMissing";
        case sm::EngineCode::NoDefaultDevice: return "NoDefaultDevice";
        case sm::EngineCode::SameDevice: return "SameDevice";
        case sm::EngineCode::DeviceChanged: return "DeviceChanged";
        case sm::EngineCode::DeviceInUse: return "DeviceInUse";
        case sm::EngineCode::AudioServiceDown: return "AudioServiceDown";
        case sm::EngineCode::TargetTimeout: return "TargetTimeout";
        case sm::EngineCode::UnsupportedFormat: return "UnsupportedFormat";
        case sm::EngineCode::OtherError: return "OtherError";
    }
    return "?";
}

const char* latencyName(sm::LatencyMode mode) {
    switch (mode) {
        case sm::LatencyMode::Low: return "low";
        case sm::LatencyMode::Normal: return "normal";
        case sm::LatencyMode::Stable: return "stable";
    }
    return "?";
}

std::string describeFormat(const sm::StreamFormat& f) {
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%u Hz / %u ch / %s / mask 0x%X", static_cast<unsigned>(f.sampleRate),
                  static_cast<unsigned>(f.channels), sampleTypeName(f.sampleType),
                  static_cast<unsigned>(f.channelMask));
    return buf;
}

// ---------------------------------------------------------------- 인자

struct Options {
    std::wstring command;
    std::wstring source;
    std::wstring target;
    std::wstring device;
    double seconds = 8.0;
    sm::LatencyMode latency = sm::LatencyMode::Normal;
    std::wstring logPath;
};

void printUsage() {
    std::printf(
        "usage:\n"
        "  smtest list\n"
        "  smtest e2e --source <index|name part> --target <index|name part> [--seconds 8] "
        "[--latency low|normal|stable]\n"
        "  smtest same-device --device <index|name part>\n"
        "  smtest volume-probe --source <index|name part> --target <index|name part>\n"
        "  option for every command: --log <file>  (engine log lines go to this file)\n"
        "  index = number shown by 'smtest list'; name part matches case-insensitively\n"
        "exit code: 0 pass, 1 fail, 2 setup failure,\n"
        "  3 skipped (the driver cannot run the source and target at the same time,\n"
        "    e.g. two endpoints of one virtual cable; not a SoundMirror failure)\n"
        "  volume-probe: 0 unless arguments are wrong (3 when skipped)\n");
}

bool parseOptions(int argc, wchar_t** argv, Options* opt) {
    if (argc < 2) return false;
    opt->command = lowerAscii(argv[1]);
    for (int i = 2; i < argc; ++i) {
        const std::wstring key = lowerAscii(argv[i]);
        if (i + 1 >= argc) {
            std::printf("ERROR: option '%s' needs a value\n", ascii(key).c_str());
            return false;
        }
        ++i;
        const std::wstring value = argv[i];
        if (key == L"--source") {
            opt->source = value;
        } else if (key == L"--target") {
            opt->target = value;
        } else if (key == L"--device") {
            opt->device = value;
        } else if (key == L"--seconds") {
            wchar_t* end = nullptr;
            const double parsed = std::wcstod(value.c_str(), &end);
            if (end == value.c_str() || *end != L'\0' || !(parsed >= 1.0 && parsed <= 120.0)) {
                std::printf("ERROR: --seconds must be a number from 1 to 120\n");
                return false;
            }
            opt->seconds = parsed;
        } else if (key == L"--latency") {
            const std::wstring mode = lowerAscii(value);
            if (mode == L"low") {
                opt->latency = sm::LatencyMode::Low;
            } else if (mode == L"normal") {
                opt->latency = sm::LatencyMode::Normal;
            } else if (mode == L"stable") {
                opt->latency = sm::LatencyMode::Stable;
            } else {
                std::printf("ERROR: --latency must be low, normal or stable\n");
                return false;
            }
        } else if (key == L"--log") {
            opt->logPath = value;
        } else {
            std::printf("ERROR: unknown option '%s'\n", ascii(key).c_str());
            return false;
        }
    }

    // 명령별 필수 인자
    if (opt->command == L"list") return true;
    if (opt->command == L"e2e" || opt->command == L"volume-probe") {
        if (opt->source.empty() || opt->target.empty()) {
            std::printf("ERROR: %s needs --source and --target\n", ascii(opt->command).c_str());
            return false;
        }
        return true;
    }
    if (opt->command == L"same-device") {
        if (opt->device.empty()) {
            std::printf("ERROR: same-device needs --device\n");
            return false;
        }
        return true;
    }
    std::printf("ERROR: unknown command '%s'\n", ascii(opt->command).c_str());
    return false;
}

// ---------------------------------------------------------------- 장치

struct DeviceSet {
    ComPtr<IMMDeviceEnumerator> enumerator;
    std::vector<sm::RenderDeviceInfo> devices;  // smtest list의 번호 순서
    std::wstring defaultId;
};

bool loadDevices(DeviceSet* set) {
    const HRESULT hr = sm::createDeviceEnumerator(set->enumerator.put());
    if (FAILED(hr)) {
        printError("cannot create the device enumerator", hr);
        return false;
    }
    set->devices = sm::listActiveRenderDevices(set->enumerator.get());
    set->defaultId = sm::defaultRenderDeviceId(set->enumerator.get());
    if (set->devices.empty()) {
        std::printf("ERROR: no active render devices\n");
        return false;
    }
    return true;
}

// 번호(smtest list의 순서) 또는 이름 일부(ASCII 대소문자 무시)로 장치를 고른다.
// 이름이 정확히 같은 장치가 있으면 그것을, 아니면 이름 일부가 맞는 장치가 하나일 때만 고른다. 못 고르면 -1.
int selectDevice(const std::vector<sm::RenderDeviceInfo>& devices, const std::wstring& spec, const char* role) {
    bool allDigits = !spec.empty() && spec.size() <= 6;
    for (wchar_t wc : spec) {
        if (wc < L'0' || wc > L'9') allDigits = false;
    }
    if (allDigits) {
        const unsigned long index = std::wcstoul(spec.c_str(), nullptr, 10);
        if (index < devices.size()) return static_cast<int>(index);
    }
    const std::wstring needle = lowerAscii(spec);
    for (size_t i = 0; i < devices.size(); ++i) {
        if (lowerAscii(devices[i].name) == needle) return static_cast<int>(i);
    }
    int found = -1;
    int matches = 0;
    for (size_t i = 0; i < devices.size(); ++i) {
        if (lowerAscii(devices[i].name).find(needle) != std::wstring::npos) {
            if (found < 0) found = static_cast<int>(i);
            ++matches;
        }
    }
    if (matches == 1) return found;
    if (matches == 0) {
        std::printf("ERROR: no %s device matches '%s' (see 'smtest list')\n", role, ascii(spec).c_str());
    } else {
        std::printf("ERROR: %s '%s' matches %d devices; use the index from 'smtest list'\n", role,
                    ascii(spec).c_str(), matches);
    }
    return -1;
}

struct MixInfo {
    HRESULT hr = E_FAIL;     // GetMixFormat까지의 결과
    bool supported = false;  // toStreamFormat으로 해석했는지
    sm::StreamFormat format{};
    unsigned tag = 0;
    unsigned bits = 0;
    unsigned channels = 0;
    unsigned rate = 0;
};

// 장치의 공유 모드 mix 형식 (엔진과 이 도구가 실제로 쓰는 형식)
MixInfo readMixFormat(IMMDevice* device) {
    MixInfo info;
    ComPtr<IAudioClient> client;
    info.hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.put()));
    if (FAILED(info.hr)) return info;
    WAVEFORMATEX* wf = nullptr;
    info.hr = client->GetMixFormat(&wf);
    if (FAILED(info.hr)) return info;
    if (wf == nullptr) {
        info.hr = E_POINTER;
        return info;
    }
    info.tag = static_cast<unsigned>(wf->wFormatTag);
    info.bits = static_cast<unsigned>(wf->wBitsPerSample);
    info.channels = static_cast<unsigned>(wf->nChannels);
    info.rate = static_cast<unsigned>(wf->nSamplesPerSec);
    info.supported = sm::toStreamFormat(wf, &info.format);
    CoTaskMemFree(wf);
    return info;
}

std::string describeMix(const MixInfo& mix) {
    if (FAILED(mix.hr)) return "mix format unavailable (" + hrString(mix.hr) + ")";
    if (mix.supported) return describeFormat(mix.format);
    char buf[160];
    std::snprintf(buf, sizeof(buf), "unsupported mix format (tag 0x%04X, %u bits, %u ch, %u Hz)", mix.tag, mix.bits,
                  mix.channels, mix.rate);
    return buf;
}

void printDevice(const char* role, int index, const sm::RenderDeviceInfo& info, const MixInfo& mix) {
    std::printf("  %s: [%d] %s | %s\n", role, index, ascii(info.name).c_str(), describeMix(mix).c_str());
}

// ---------------------------------------------------------------- 톤 진폭

// 원본 모든 채널에 같은 톤을 낼 때 대상 채널이 받는 이득 (채널 매핑 행의 합).
// 채널 배치가 같으면 1이고, 5.1 -> 스테레오처럼 다운믹스하면 1보다 클 수 있다.
struct ToneGains {
    double row0 = 0.0;     // 대상 0번 채널 (판정하는 채널)
    double rowPeak = 0.0;  // 대상 채널 가운데 가장 큰 값
};

ToneGains toneGainsFor(const sm::StreamFormat& src, const sm::StreamFormat& dst) {
    sm::ChannelMapper mapper;
    mapper.configure(src.channels, src.channelMask, dst.channels, dst.channelMask);
    ToneGains gains;
    for (uint16_t outCh = 0; outCh < mapper.outChannels(); ++outCh) {
        double sum = 0.0;
        for (uint16_t inCh = 0; inCh < mapper.inChannels(); ++inCh) {
            sum += static_cast<double>(mapper.gain(outCh, inCh));
        }
        if (outCh == 0) gains.row0 = sum;
        gains.rowPeak = std::max(gains.rowPeak, sum);
    }
    return gains;
}

// 톤 진폭: 어느 대상 채널도 kMaxExpectedAmp를 넘지 않게 줄인다.
// 16채널 -> 2채널처럼 행 합이 크면 0.25 그대로는 대상에서 잘려 판정할 수 없다.
// 0번 채널이 아니라 가장 큰 채널에 맞추는 것은, 다른 채널이 넘쳐 출력 리미터가 걸려도
// 판정하는 0번 채널이 함께 줄지 않게 하려는 것이다 (보통은 0번 채널이 가장 크다).
double toneAmpFor(const ToneGains& gains) {
    return gains.rowPeak > 0.0 ? std::min(kToneAmp, kMaxExpectedAmp / gains.rowPeak) : kToneAmp;
}

// ---------------------------------------------------------------- 장치 볼륨

// 장치 마스터 볼륨(스칼라·음소거)을 읽고 바꾼다. 바꾼 적이 있으면 restore()나 소멸자에서 원래대로 되돌린다.
class EndpointVolume {
public:
    EndpointVolume() = default;
    EndpointVolume(const EndpointVolume&) = delete;
    EndpointVolume& operator=(const EndpointVolume&) = delete;
    ~EndpointVolume() { restore(); }

    HRESULT open(IMMDevice* device) {
        HRESULT hr = device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                      reinterpret_cast<void**>(volume_.put()));
        if (SUCCEEDED(hr)) hr = volume_->GetMasterVolumeLevelScalar(&originalScalar_);
        if (SUCCEEDED(hr)) hr = volume_->GetMute(&originalMute_);
        if (FAILED(hr)) {
            volume_.reset();
            return hr;
        }
        DWORD support = 0;
        hardwareKnown_ = SUCCEEDED(volume_->QueryHardwareSupport(&support));
        hardwareVolume_ = hardwareKnown_ && (support & ENDPOINT_HARDWARE_SUPPORT_VOLUME) != 0;
        return S_OK;
    }

    // 스칼라를 바꾸고 음소거를 푼다
    HRESULT set(float scalar) {
        if (!volume_) return E_POINTER;
        changed_ = true;
        HRESULT hr = volume_->SetMasterVolumeLevelScalar(scalar, nullptr);
        if (SUCCEEDED(hr) && originalMute_) hr = volume_->SetMute(FALSE, nullptr);
        return hr;
    }

    void restore() {
        if (!volume_ || !changed_) return;
        volume_->SetMasterVolumeLevelScalar(originalScalar_, nullptr);
        volume_->SetMute(originalMute_, nullptr);
        changed_ = false;
    }

    // 지금 장치가 알려 주는 마스터 볼륨(dB). 못 읽으면 0
    double currentDb() const {
        float db = 0.0f;
        if (volume_ && FAILED(volume_->GetMasterVolumeLevel(&db))) db = 0.0f;
        return static_cast<double>(db);
    }

    float originalScalar() const { return originalScalar_; }
    bool originalMute() const { return originalMute_ != FALSE; }
    const char* hardwareText() const { return hardwareKnown_ ? (hardwareVolume_ ? "yes" : "no") : "unknown"; }

private:
    ComPtr<IAudioEndpointVolume> volume_;
    float originalScalar_ = 1.0f;
    BOOL originalMute_ = FALSE;
    bool hardwareKnown_ = false;
    bool hardwareVolume_ = false;
    bool changed_ = false;
};

std::string describeVolume(IMMDevice* device) {
    EndpointVolume volume;
    const HRESULT hr = volume.open(device);
    if (FAILED(hr)) return "hw volume: unknown (" + hrString(hr) + ")";
    char buf[160];
    std::snprintf(buf, sizeof(buf), "hw volume: %s (level %.0f%%, %s)", volume.hardwareText(),
                  static_cast<double>(volume.originalScalar()) * 100.0, volume.originalMute() ? "muted" : "not muted");
    return buf;
}

// 시험하는 동안 장치 볼륨을 100%로 하고 음소거를 푼다 (vol이 소멸하거나 restore()하면 되돌아간다).
// 소프트웨어 볼륨 장치는 루프백 레벨이 장치 볼륨을 따라가므로, 기대 진폭을 맞추려면 필요하다.
void normalizeVolume(const char* role, IMMDevice* device, EndpointVolume* vol) {
    HRESULT hr = vol->open(device);
    if (SUCCEEDED(hr)) hr = vol->set(1.0f);
    if (FAILED(hr)) {
        std::printf("  warning: cannot set %s volume to 100%% (%s); measured level may differ\n", role,
                    hrString(hr).c_str());
        return;
    }
    std::printf("  %s volume %.0f%%%s -> 100%% during the test (restored afterwards), hw volume %s\n", role,
                static_cast<double>(vol->originalScalar()) * 100.0, vol->originalMute() ? " (muted)" : "",
                vol->hardwareText());
}

// ---------------------------------------------------------------- 톤 재생 (이벤트 방식 렌더 스레드)

// 장치의 mix 형식으로 모든 채널에 같은 사인을 재생한다.
// burstSeconds > 0이면 그만큼만 톤을 내고, 그 뒤로는 무음을 계속 써서 루프백 패킷이 끊기지 않게 한다.
class ToneRenderer {
public:
    ToneRenderer() = default;
    ToneRenderer(const ToneRenderer&) = delete;
    ToneRenderer& operator=(const ToneRenderer&) = delete;
    ~ToneRenderer() { stop(); }

    // 스레드를 띄우고 재생이 시작될 때까지 기다린다. 실패하면 그 HRESULT
    HRESULT start(const std::wstring& deviceId, double freqHz, double amplitude, double burstSeconds) {
        stop();
        deviceId_ = deviceId;
        freqHz_ = freqHz;
        amplitude_ = amplitude;
        burstSeconds_ = burstSeconds;
        burstFrames_ = 0;
        framesWritten_ = 0;
        phase_ = 0.0;
        startHr_ = E_FAIL;
        runHr_.store(S_OK);
        stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        readyEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (stopEvent_ == nullptr || readyEvent_ == nullptr) {
            const HRESULT hr = HRESULT_FROM_WIN32(GetLastError());
            stop();
            return hr;
        }
        const uintptr_t handle = _beginthreadex(nullptr, 0, &ToneRenderer::threadEntry, this, 0, nullptr);
        if (handle == 0) {
            stop();
            return E_FAIL;
        }
        thread_ = reinterpret_cast<HANDLE>(handle);
        if (WaitForSingleObject(readyEvent_, 10000) != WAIT_OBJECT_0) {
            stop();
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        }
        if (FAILED(startHr_)) {
            const HRESULT hr = startHr_;
            stop();
            return hr;
        }
        return S_OK;
    }

    void stop() {
        if (thread_ != nullptr) {
            SetEvent(stopEvent_);
            WaitForSingleObject(thread_, INFINITE);
            CloseHandle(thread_);
            thread_ = nullptr;
        }
        if (stopEvent_ != nullptr) {
            CloseHandle(stopEvent_);
            stopEvent_ = nullptr;
        }
        if (readyEvent_ != nullptr) {
            CloseHandle(readyEvent_);
            readyEvent_ = nullptr;
        }
    }

    // 재생 도중 오류로 멈췄으면 그 HRESULT, 아니면 S_OK
    HRESULT runError() const { return runHr_.load(); }

private:
    static unsigned __stdcall threadEntry(void* self) {
        static_cast<ToneRenderer*>(self)->threadMain();
        return 0;
    }

    void threadMain() {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        DWORD taskIndex = 0;
        HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);  // 실패해도 계속
        HANDLE renderEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HRESULT hr = FAILED(comHr) ? comHr : S_OK;
        if (SUCCEEDED(hr) && renderEvent == nullptr) hr = HRESULT_FROM_WIN32(GetLastError());
        {
            ComPtr<IMMDeviceEnumerator> enumerator;
            ComPtr<IMMDevice> device;
            ComPtr<IAudioClient> client;
            ComPtr<IAudioRenderClient> render;
            UINT32 bufferFrames = 0;
            if (SUCCEEDED(hr)) hr = sm::createDeviceEnumerator(enumerator.put());
            if (SUCCEEDED(hr)) hr = sm::getDeviceById(enumerator.get(), deviceId_, device.put());
            if (SUCCEEDED(hr)) {
                hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                      reinterpret_cast<void**>(client.put()));
            }
            if (SUCCEEDED(hr)) {
                WAVEFORMATEX* mix = nullptr;
                hr = client->GetMixFormat(&mix);
                if (SUCCEEDED(hr)) {
                    if (mix == nullptr || !sm::toStreamFormat(mix, &format_)) {
                        hr = AUDCLNT_E_UNSUPPORTED_FORMAT;
                    } else {
                        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                                kToneBufferHns, 0, mix, nullptr);
                    }
                    CoTaskMemFree(mix);
                }
            }
            if (SUCCEEDED(hr)) hr = client->SetEventHandle(renderEvent);
            if (SUCCEEDED(hr)) hr = client->GetBufferSize(&bufferFrames);
            if (SUCCEEDED(hr)) {
                hr = client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(render.put()));
            }
            if (SUCCEEDED(hr)) {
                scratch_.assign(static_cast<size_t>(bufferFrames) * static_cast<size_t>(format_.channels), 0.0f);
                if (burstSeconds_ > 0.0) {
                    burstFrames_ = static_cast<uint64_t>(burstSeconds_ * static_cast<double>(format_.sampleRate) + 0.5);
                }
                hr = writeFrames(render.get(), bufferFrames);  // 시작 전에 버퍼를 채워 둔다
            }
            if (SUCCEEDED(hr)) hr = client->Start();
            startHr_ = hr;
            SetEvent(readyEvent_);

            if (SUCCEEDED(hr)) {
                HANDLE waits[2] = {stopEvent_, renderEvent};
                for (;;) {
                    const DWORD w = WaitForMultipleObjects(2, waits, FALSE, 2000);
                    if (w == WAIT_OBJECT_0) break;
                    HRESULT loopHr = S_OK;
                    if (w == WAIT_OBJECT_0 + 1) {
                        // 버퍼의 빈 자리를 모두 채운다 (스레드가 조금 늦어도 끊기지 않게)
                        UINT32 padding = 0;
                        loopHr = client->GetCurrentPadding(&padding);
                        if (SUCCEEDED(loopHr) && padding < bufferFrames) {
                            loopHr = writeFrames(render.get(), bufferFrames - padding);
                        }
                    } else if (w == WAIT_TIMEOUT) {
                        loopHr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);  // 장치가 이벤트를 주지 않는다
                    } else {
                        loopHr = HRESULT_FROM_WIN32(GetLastError());
                    }
                    if (FAILED(loopHr)) {
                        runHr_.store(loopHr);
                        break;
                    }
                }
                client->Stop();
            }
        }
        if (renderEvent != nullptr) CloseHandle(renderEvent);
        if (mmcss != nullptr) AvRevertMmThreadCharacteristics(mmcss);
        if (SUCCEEDED(comHr)) CoUninitialize();
    }

    HRESULT writeFrames(IAudioRenderClient* render, UINT32 frames) {
        if (frames == 0) return S_OK;
        BYTE* data = nullptr;
        const HRESULT hr = render->GetBuffer(frames, &data);
        if (FAILED(hr)) return hr;
        synthesize(scratch_.data(), frames);
        sm::fromFloat(scratch_.data(), format_.sampleType, data,
                      static_cast<size_t>(frames) * static_cast<size_t>(format_.channels));
        return render->ReleaseBuffer(frames, 0);
    }

    // 위상이 이어지는 사인 (위상은 주기 단위 0..1로 들고 있어 오래 돌아도 정밀도가 떨어지지 않는다)
    void synthesize(float* dst, UINT32 frames) {
        const double step = freqHz_ / static_cast<double>(format_.sampleRate);
        const size_t channels = format_.channels;
        for (UINT32 i = 0; i < frames; ++i) {
            float value = 0.0f;
            if (burstFrames_ == 0 || framesWritten_ < burstFrames_) {
                value = static_cast<float>(amplitude_ * std::sin(kTwoPi * phase_));
            }
            phase_ += step;
            if (phase_ >= 1.0) phase_ -= 1.0;
            ++framesWritten_;
            float* frame = dst + static_cast<size_t>(i) * channels;
            for (size_t c = 0; c < channels; ++c) frame[c] = value;
        }
    }

    HANDLE thread_ = nullptr;
    HANDLE stopEvent_ = nullptr;
    HANDLE readyEvent_ = nullptr;
    std::wstring deviceId_;
    double freqHz_ = kToneHz;
    double amplitude_ = kToneAmp;
    double burstSeconds_ = 0.0;
    uint64_t burstFrames_ = 0;  // 0이면 계속 톤
    uint64_t framesWritten_ = 0;
    double phase_ = 0.0;
    sm::StreamFormat format_{};
    std::vector<float> scratch_;
    HRESULT startHr_ = E_FAIL;  // 스레드가 readyEvent_ 전에 쓰고, start()는 그 뒤에 읽는다
    std::atomic<HRESULT> runHr_{S_OK};
};

// ---------------------------------------------------------------- 기다리기

// seconds 동안 약 10ms마다 poll()을 부르며 기다린다. Ctrl+C로 중단되면 false.
template <class Poll>
bool waitSeconds(double seconds, Poll&& poll) {
    const double until = nowSeconds() + seconds;
    for (;;) {
        poll();
        if (g_abort.load()) return false;
        if (nowSeconds() >= until) return true;
        Sleep(10);
    }
}

// 엔진이 Running이 될 때까지 최대 timeoutSec 기다린다. last에는 마지막으로 읽은 상태
bool waitForRunning(sm::MirrorEngine& engine, double timeoutSec, sm::EngineStatus* last) {
    const double until = nowSeconds() + timeoutSec;
    for (;;) {
        *last = engine.status();
        if (last->state == sm::EngineState::Running) return true;
        if (g_abort.load() || nowSeconds() >= until) return false;
        Sleep(10);
    }
}

// ---------------------------------------------------------------- DeviceInUse 진단

// 진단 단계 하나의 결과를 출력하고 엔진 기록에도 남긴다
void printProbeStep(const wchar_t* label, const wchar_t* step, HRESULT hr) {
    if (hr == S_OK) {
        std::printf("    %-28s: ok\n", ascii(step).c_str());
    } else {
        std::printf("    %-28s: %s\n", ascii(step).c_str(), hrString(hr).c_str());
    }
    sm::logLine(L"smtest: probe (%ls) %ls: %ls", label, step, sm::hrText(hr).c_str());
}

// 장치에 평범한 공유 모드 렌더 스트림을 열고 시작해 본다: Activate -> GetMixFormat -> Initialize(SHARED, 0, 100ms)
// -> Start. 단계마다 결과를 출력하고, 처음 실패한 단계의 HRESULT를 돌려준다 (모두 되면 S_OK).
// 버퍼에 아무것도 쓰지 않고 시작하므로 무음이 나가고, 시작되면 바로 멈추고 닫는다.
HRESULT probeRenderStream(IMMDevice* device, const wchar_t* label) {
    std::printf("  %s:\n", ascii(label).c_str());
    ComPtr<IAudioClient> client;
    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.put()));
    printProbeStep(label, L"Activate(IAudioClient)", hr);
    if (FAILED(hr)) return hr;
    WAVEFORMATEX* mix = nullptr;
    hr = client->GetMixFormat(&mix);
    if (SUCCEEDED(hr) && mix == nullptr) hr = E_POINTER;
    printProbeStep(label, L"GetMixFormat", hr);
    if (FAILED(hr)) return hr;
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, kProbeBufferHns, 0, mix, nullptr);
    CoTaskMemFree(mix);
    printProbeStep(label, L"Initialize(shared, 100 ms)", hr);
    if (FAILED(hr)) return hr;
    hr = client->Start();
    printProbeStep(label, L"Start", hr);
    if (FAILED(hr)) return hr;
    client->Stop();
    return S_OK;
}

// 엔진이 DeviceInUse로 Running에 이르지 못했을 때 원인을 가린다. 엔진을 멈춘 뒤에 부른다
// (다시 시도하는 엔진의 스트림이 끼지 않게). 원본에서 톤이 도는 채로 대상에 평범한 렌더 스트림을 열어 본다.
// - 대상도 AUDCLNT_E_DEVICE_IN_USE: 드라이버가 두 장치를 동시에 열지 못한다 (예: VB-CABLE의 두 출력 장치는
//   케이블 하나라 한쪽만 열린다). 톤을 멈추고 대상만 한 번 더 열어 설명을 고른 뒤 true (건너뜀).
// - 대상이 열리거나 다른 오류: SoundMirror 쪽 문제일 수 있으므로 false (실패로 둔다).
bool deviceInUseIsDriverLimit(IMMDevice* target, ToneRenderer* tone) {
    std::printf("diagnosis: the engine reported DeviceInUse; opening a plain shared-mode render stream on the "
                "target\n");
    sm::logLine(L"smtest: DeviceInUse diagnosis - plain shared-mode render stream on the target");
    const HRESULT withTone = probeRenderStream(target, L"target while the source tone plays");
    if (withTone != AUDCLNT_E_DEVICE_IN_USE) {
        if (SUCCEEDED(withTone)) {
            std::printf("  the target opens while the source plays, so DeviceInUse came from SoundMirror's own "
                        "streams (see the engine log)\n");
        } else {
            std::printf("  the target failed with another error, so the cause of DeviceInUse is unclear\n");
        }
        return false;
    }
    tone->stop();
    const HRESULT alone = probeRenderStream(target, L"target with the source tone stopped");
    if (SUCCEEDED(alone)) {
        std::printf("SKIP: this driver cannot run both endpoints at the same time. The target opens alone but not "
                    "while the source plays (for example two endpoints of one virtual cable), so the copy path "
                    "cannot be tested with this device pair. This is not a SoundMirror failure.\n");
    } else if (alone == AUDCLNT_E_DEVICE_IN_USE) {
        std::printf("SKIP: the target is in use even with the source tone stopped; another program may hold it in "
                    "exclusive mode. The copy path cannot be tested with this device pair.\n");
    } else {
        std::printf("SKIP: the target is in use while the source plays, and with the source tone stopped it failed "
                    "with %s. The copy path cannot be tested with this device pair.\n",
                    hrString(alone).c_str());
    }
    sm::logLine(L"smtest: skipped - the target cannot be opened while the source plays");
    return true;
}

// ---------------------------------------------------------------- 루프백 녹음

struct Recording {
    sm::StreamFormat format{};
    std::vector<float> ch0;        // 0번 채널 (앞부분을 버린 뒤)
    double sumSquares = 0.0;       // 같은 구간 모든 채널의 제곱합
    uint64_t sampleCount = 0;      // 같은 구간 모든 채널 표본 수
    uint64_t packets = 0;
    uint64_t silentPackets = 0;
    uint64_t discontinuities = 0;  // 첫 패킷 뒤의 DATA_DISCONTINUITY (녹음 쪽이 놓친 데이터)
};

// 장치를 공유 모드 루프백으로 (prerollSeconds + seconds)초 녹음하고 앞의 prerollSeconds는 버린다.
// 폴링 방식이다 (루프백 + 이벤트 방식은 윈도우 버전에 따라 이벤트가 오지 않는다).
// 패킷이 kNoDataTimeoutSec 동안 오지 않으면 HRESULT_FROM_WIN32(ERROR_TIMEOUT), Ctrl+C면 E_ABORT.
template <class Poll>
HRESULT recordLoopback(IMMDevice* device, double seconds, double prerollSeconds, Poll&& poll, Recording* rec) {
    ComPtr<IAudioClient> client;
    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.put()));
    if (FAILED(hr)) return hr;
    WAVEFORMATEX* mix = nullptr;
    hr = client->GetMixFormat(&mix);
    if (FAILED(hr)) return hr;
    if (mix == nullptr || !sm::toStreamFormat(mix, &rec->format)) {
        CoTaskMemFree(mix);
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    }
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, kCaptureBufferHns, 0, mix, nullptr);
    CoTaskMemFree(mix);
    if (FAILED(hr)) return hr;
    UINT32 bufferFrames = 0;
    hr = client->GetBufferSize(&bufferFrames);
    if (FAILED(hr)) return hr;
    ComPtr<IAudioCaptureClient> capture;
    hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(capture.put()));
    if (FAILED(hr)) return hr;

    const size_t channels = rec->format.channels;
    const double rate = static_cast<double>(rec->format.sampleRate);
    const size_t skipFrames = static_cast<size_t>(prerollSeconds * rate + 0.5);
    const size_t wantFrames = static_cast<size_t>(seconds * rate + 0.5);
    rec->ch0.clear();
    rec->ch0.reserve(wantFrames);
    std::vector<float> scratch(static_cast<size_t>(bufferFrames) * channels);
    size_t skipped = 0;
    bool firstPacket = true;

    hr = client->Start();
    if (FAILED(hr)) return hr;
    double lastDataAt = nowSeconds();
    while (rec->ch0.size() < wantFrames) {
        poll();
        if (g_abort.load()) {
            hr = E_ABORT;
            break;
        }
        UINT32 next = 0;
        hr = capture->GetNextPacketSize(&next);
        if (FAILED(hr)) break;
        if (next == 0) {
            if (nowSeconds() - lastDataAt > kNoDataTimeoutSec) {
                hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
                break;
            }
            Sleep(5);
            continue;
        }
        BYTE* data = nullptr;
        UINT32 frames = 0;
        DWORD flags = 0;
        hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
        if (FAILED(hr)) break;
        if (hr == AUDCLNT_S_BUFFER_EMPTY) {  // 잠근 패킷이 없으므로 ReleaseBuffer도 하지 않는다
            hr = S_OK;
            continue;
        }
        lastDataAt = nowSeconds();
        ++rec->packets;
        if ((flags & kFlagDiscontinuity) != 0 && !firstPacket) ++rec->discontinuities;
        firstPacket = false;
        const size_t samples = static_cast<size_t>(frames) * channels;
        if (samples > scratch.size()) scratch.resize(samples);
        if ((flags & kFlagSilent) != 0 || data == nullptr) {
            ++rec->silentPackets;
            std::fill(scratch.begin(), scratch.begin() + static_cast<std::ptrdiff_t>(samples), 0.0f);
        } else {
            sm::toFloat(data, rec->format.sampleType, scratch.data(), samples);
        }
        for (size_t i = 0; i < frames && rec->ch0.size() < wantFrames; ++i) {
            if (skipped < skipFrames) {
                ++skipped;
                continue;
            }
            const float* frame = scratch.data() + i * channels;
            rec->ch0.push_back(frame[0]);
            for (size_t c = 0; c < channels; ++c) {
                rec->sumSquares += static_cast<double>(frame[c]) * static_cast<double>(frame[c]);
            }
            rec->sampleCount += channels;
        }
        hr = capture->ReleaseBuffer(frames);
        if (FAILED(hr)) break;
    }
    client->Stop();
    return hr;
}

// ---------------------------------------------------------------- 사인 맞춤 (tests/test_signal.h와 같은 방법, 독립 구현)

struct LsqFit {
    double a = 0.0;          // sin 계수
    double b = 0.0;          // cos 계수
    double c = 0.0;          // 직류
    double residual = 0.0;   // 잔차 에너지
    double signal = 0.0;     // 맞춘 사인 에너지 (직류 제외)
};

// x[0..n)에 주파수 freq의 a·sin + b·cos + c를 double 최소제곱으로 맞춘다.
LsqFit fitAtFrequency(const float* x, size_t n, double rate, double freq) {
    LsqFit fit;
    const double w = kTwoPi * freq / rate;
    const double cosW = std::cos(w);
    const double sinW = std::sin(w);
    double sss = 0.0, scc = 0.0, ssc = 0.0, ss = 0.0, sc = 0.0;
    double sxs = 0.0, sxc = 0.0, sx = 0.0, sxx = 0.0;
    size_t k = 0;
    while (k < n) {
        // 회전 점화식의 반올림 오차가 쌓이지 않게 일정 간격마다 sin/cos를 새로 구한다
        const size_t chunkEnd = std::min(n, k + kReseedInterval);
        double s = std::sin(w * static_cast<double>(k));
        double co = std::cos(w * static_cast<double>(k));
        for (; k < chunkEnd; ++k) {
            const double v = static_cast<double>(x[k]);
            sss += s * s;
            scc += co * co;
            ssc += s * co;
            ss += s;
            sc += co;
            sxs += v * s;
            sxc += v * co;
            sx += v;
            sxx += v * v;
            const double sNext = s * cosW + co * sinW;
            co = co * cosW - s * sinW;
            s = sNext;
        }
    }
    const double nn = static_cast<double>(n);
    // 정규방정식 [sss ssc ss; ssc scc sc; ss sc n]·[a b c] = [sxs sxc sx] 를 크라메르 공식으로 푼다
    const double m11 = scc * nn - sc * sc;
    const double m12 = ssc * nn - sc * ss;
    const double m13 = ssc * sc - scc * ss;
    const double det = sss * m11 - ssc * m12 + ss * m13;
    if (!(std::fabs(det) > 0.0)) {
        fit.residual = sxx;
        return fit;
    }
    fit.a = (sxs * m11 - ssc * (sxc * nn - sc * sx) + ss * (sxc * sc - scc * sx)) / det;
    fit.b = (sss * (sxc * nn - sc * sx) - sxs * m12 + ss * (ssc * sx - sxc * ss)) / det;
    fit.c = (sss * (scc * sx - sxc * sc) - ssc * (ssc * sx - sxc * ss) + sxs * m13) / det;
    // 최소제곱 해에서 잔차 = x·x - β·(Xᵀx)
    fit.residual = std::max(0.0, sxx - (fit.a * sxs + fit.b * sxc + fit.c * sx));
    fit.signal = fit.a * fit.a * sss + fit.b * fit.b * scc + 2.0 * fit.a * fit.b * ssc;
    return fit;
}

double snrDbOf(const LsqFit& fit) {
    if (!(fit.signal > 0.0)) return -200.0;
    const double residualFloor = fit.signal * 1e-20;  // 잔차가 0이면 200dB로 본다
    return 10.0 * std::log10(fit.signal / std::max(fit.residual, residualFloor));
}

struct SineFit {
    double freq = 0.0;
    double amplitude = 0.0;
    double snrDb = 0.0;
};

// 정밀 사인 맞춤:
//  1) [fLo, fHi]를 step 간격 격자로 거칠게 찾는다 (step은 주엽 폭 1/T보다 충분히 작게).
//  2) 가장 좋은 점 ±step 구간을 황금분할 탐색으로 폭 kGoldenTolHz까지 좁힌다.
//  3) 각 주파수에서 a·sin + b·cos + c를 맞추고 잔차 에너지가 가장 작은 주파수를 고른다.
//  snrDb = 10·log10(맞춘 사인 에너지 / 잔차 에너지), amplitude = sqrt(a² + b²)
SineFit fitSine(const float* x, size_t n, double rate, double fLo, double fHi, double step) {
    SineFit out;
    if (n < 16 || !(step > 0.0) || !(fHi >= fLo)) return out;
    double bestF = fLo;
    double bestRes = std::numeric_limits<double>::infinity();
    const int count = static_cast<int>(std::floor((fHi - fLo) / step + 0.5));
    for (int i = 0; i <= count; ++i) {
        const double f = fLo + step * static_cast<double>(i);
        const double r = fitAtFrequency(x, n, rate, f).residual;
        if (r < bestRes) {
            bestRes = r;
            bestF = f;
        }
    }
    const double invPhi = 0.6180339887498949;  // (sqrt(5) - 1) / 2
    double lo = bestF - step;
    double hi = bestF + step;
    double f1 = hi - invPhi * (hi - lo);
    double f2 = lo + invPhi * (hi - lo);
    double r1 = fitAtFrequency(x, n, rate, f1).residual;
    double r2 = fitAtFrequency(x, n, rate, f2).residual;
    for (int iter = 0; iter < kGoldenMaxIter && hi - lo > kGoldenTolHz; ++iter) {
        if (r1 < r2) {
            hi = f2;
            f2 = f1;
            r2 = r1;
            f1 = hi - invPhi * (hi - lo);
            r1 = fitAtFrequency(x, n, rate, f1).residual;
        } else {
            lo = f1;
            f1 = f2;
            r1 = r2;
            f2 = lo + invPhi * (hi - lo);
            r2 = fitAtFrequency(x, n, rate, f2).residual;
        }
    }
    out.freq = 0.5 * (lo + hi);
    LsqFit fit = fitAtFrequency(x, n, rate, out.freq);
    if (fit.residual > bestRes) {  // 이론상 없지만, 격자 최솟값보다 나빠지면 그쪽을 쓴다
        out.freq = bestF;
        fit = fitAtFrequency(x, n, rate, bestF);
    }
    out.amplitude = std::sqrt(fit.a * fit.a + fit.b * fit.b);
    out.snrDb = snrDbOf(fit);
    return out;
}

struct BlockResult {
    double startSec = 0.0;
    SineFit fit;
};

// 100ms 블록마다 정밀 사인 맞춤.
// 블록이 짧아서 클럭 보정이 비율을 천천히 바꾸는 동안의 주파수 변화(최대 수백 ppm)가 SNR에 거의 안 들어가고,
// 짧은 끊김·튐은 그 블록의 SNR을 크게 떨어뜨린다.
std::vector<BlockResult> fitBlocks(const std::vector<float>& x, double rate) {
    std::vector<BlockResult> blocks;
    const size_t len = static_cast<size_t>(std::lround(kBlockSec * rate));
    if (len < 16) return blocks;
    const double step = 0.05 / kBlockSec;  // 주엽 폭(1/T = 10Hz)의 5%
    for (size_t start = 0; start + len <= x.size(); start += len) {
        BlockResult block;
        block.startSec = static_cast<double>(start) / rate;
        block.fit = fitSine(x.data() + start, len, rate, kToneHz - kFreqSearchHalfRange,
                            kToneHz + kFreqSearchHalfRange, step);
        blocks.push_back(block);
    }
    return blocks;
}

struct ToneAnalysis {
    size_t blocks = 0;
    double ampMeanLinear = 0.0;
    double ampMinDb = 0.0;  // 기대 진폭 대비
    double ampMaxDb = 0.0;
    size_t ampBadBlocks = 0;
    double ampWorstDb = 0.0;
    double ampWorstAtSec = 0.0;
    double snrMinDb = 0.0;
    double snrMedianDb = 0.0;
    double snrWorstAtSec = 0.0;
    double freqMin = 0.0;
    double freqMax = 0.0;
    double freqMedian = 0.0;
    size_t dropoutWindows = 0;
    size_t dropoutEvents = 0;
    double firstDropoutSec = -1.0;
    double wholeFreq = 0.0;  // 전체 구간 한 번에 맞춤 (정보용)
    double wholeSnrDb = 0.0;
};

ToneAnalysis analyzeTone(const std::vector<float>& x, double rate, double expectedAmp) {
    ToneAnalysis res;
    const std::vector<BlockResult> blocks = fitBlocks(x, rate);
    res.blocks = blocks.size();
    if (blocks.empty()) return res;

    std::vector<double> snrs;
    std::vector<double> freqs;
    double ampSum = 0.0;
    double worstAbs = -1.0;
    res.ampMinDb = std::numeric_limits<double>::infinity();
    res.ampMaxDb = -std::numeric_limits<double>::infinity();
    res.snrMinDb = std::numeric_limits<double>::infinity();
    for (const BlockResult& block : blocks) {
        const double db = toDb(block.fit.amplitude / expectedAmp);
        if (std::fabs(db) > kAmpTolDb) ++res.ampBadBlocks;
        if (std::fabs(db) > worstAbs) {
            worstAbs = std::fabs(db);
            res.ampWorstDb = db;
            res.ampWorstAtSec = block.startSec;
        }
        res.ampMinDb = std::min(res.ampMinDb, db);
        res.ampMaxDb = std::max(res.ampMaxDb, db);
        ampSum += block.fit.amplitude;
        if (block.fit.snrDb < res.snrMinDb) {
            res.snrMinDb = block.fit.snrDb;
            res.snrWorstAtSec = block.startSec;
        }
        snrs.push_back(block.fit.snrDb);
        freqs.push_back(block.fit.freq);
    }
    res.ampMeanLinear = ampSum / static_cast<double>(blocks.size());
    res.snrMedianDb = medianOf(snrs);
    res.freqMedian = medianOf(freqs);
    res.freqMin = *std::min_element(freqs.begin(), freqs.end());
    res.freqMax = *std::max_element(freqs.begin(), freqs.end());

    // 10ms 구간 RMS가 기대 RMS의 50% 아래로 떨어진 횟수.
    // 고정 10ms 블록만 보면 두 블록에 걸친 끊김(최대 약 15ms)을 놓치므로, 10ms 창을 1표본씩 밀며 본다.
    // 고정 블록은 모두 이 창들 안에 들어 있어 고정 블록이 잡는 끊김은 모두 잡는다.
    // 연달아 걸린 창은 끊김 한 번으로 센다.
    const size_t len10 = static_cast<size_t>(std::lround(kDropoutBlockSec * rate));
    const double rmsLimit = kDropoutRatio * expectedAmp / std::sqrt(2.0);
    if (len10 > 0 && x.size() >= len10) {
        double energy = 0.0;
        bool inDropout = false;
        for (size_t start = 0; start + len10 <= x.size(); ++start) {
            if (start % len10 == 0) {
                // 더하고 빼기를 오래 하면 반올림 오차가 쌓이므로 고정 블록 경계마다 정확히 다시 더한다
                energy = 0.0;
                for (size_t i = start; i < start + len10; ++i) {
                    energy += static_cast<double>(x[i]) * static_cast<double>(x[i]);
                }
            } else {
                const double in = static_cast<double>(x[start + len10 - 1]);
                const double out = static_cast<double>(x[start - 1]);
                energy += in * in - out * out;
            }
            ++res.dropoutWindows;
            const bool low = std::sqrt(std::max(0.0, energy) / static_cast<double>(len10)) < rmsLimit;
            if (low && !inDropout) {
                if (res.dropoutEvents == 0) res.firstDropoutSec = static_cast<double>(start) / rate;
                ++res.dropoutEvents;
            }
            inDropout = low;
        }
    }

    // 전체 구간을 한 주파수로 맞춘 SNR (정보용). 클럭 보정이 비율을 천천히 바꾸면 여기서는 낮게 나온다.
    // 긴 녹음에서 너무 오래 걸리지 않게 격자 개수를 표본 수에 맞춰 줄인다.
    const double total = static_cast<double>(x.size()) / rate;
    const double lo = res.freqMin - 2.0 / total;
    const double hi = res.freqMax + 2.0 / total;
    const double maxSteps =
        std::min(kWholeFitMaxSteps, std::max(20.0, kWholeFitWorkBudget / static_cast<double>(x.size())));
    double step = 0.1 / total;
    if ((hi - lo) / step > maxSteps) step = (hi - lo) / maxSteps;
    const SineFit whole = fitSine(x.data(), x.size(), rate, lo, hi, step);
    res.wholeFreq = whole.freq;
    res.wholeSnrDb = whole.snrDb;
    return res;
}

// 100ms 블록 진폭의 중앙값 (블록이 없으면 0)
double medianBlockAmplitude(const std::vector<float>& x, double rate) {
    const std::vector<BlockResult> blocks = fitBlocks(x, rate);
    std::vector<double> amps;
    amps.reserve(blocks.size());
    for (const BlockResult& block : blocks) amps.push_back(block.fit.amplitude);
    return medianOf(amps);
}

const char* mark(bool ok) { return ok ? "[pass]" : "[FAIL]"; }

// ---------------------------------------------------------------- smtest list

int cmdList() {
    DeviceSet set;
    if (!loadDevices(&set)) return kExitSetup;
    std::printf("active render devices: %llu\n", static_cast<unsigned long long>(set.devices.size()));
    std::printf("index | name | default | mix format (rate / channels / sample type / mask) | hardware volume\n");
    for (size_t i = 0; i < set.devices.size(); ++i) {
        const sm::RenderDeviceInfo& info = set.devices[i];
        ComPtr<IMMDevice> device;
        const HRESULT hr = sm::getDeviceById(set.enumerator.get(), info.id, device.put());
        std::string formatText;
        std::string volumeText;
        if (SUCCEEDED(hr)) {
            formatText = describeMix(readMixFormat(device.get()));
            volumeText = describeVolume(device.get());
        } else {
            formatText = "cannot open device (" + hrString(hr) + ")";
            volumeText = "hw volume: unknown";
        }
        const bool isDefault = !set.defaultId.empty() && sm::equalsIgnoreCase(info.id, set.defaultId);
        std::printf("%llu | %s | %s | %s | %s\n", static_cast<unsigned long long>(i), ascii(info.name).c_str(),
                    isDefault ? "default" : "-", formatText.c_str(), volumeText.c_str());
        std::printf("    id: %s\n", ascii(info.id).c_str());
    }
    return kExitPass;
}

// ---------------------------------------------------------------- smtest e2e

int cmdE2e(const Options& opt) {
    std::printf("smtest e2e\n");
    DeviceSet set;
    if (!loadDevices(&set)) return kExitSetup;
    const int srcIndex = selectDevice(set.devices, opt.source, "source");
    const int dstIndex = selectDevice(set.devices, opt.target, "target");
    if (srcIndex < 0 || dstIndex < 0) return kExitSetup;
    const sm::RenderDeviceInfo& src = set.devices[static_cast<size_t>(srcIndex)];
    const sm::RenderDeviceInfo& dst = set.devices[static_cast<size_t>(dstIndex)];
    if (sm::equalsIgnoreCase(src.id, dst.id)) {
        std::printf("ERROR: source and target are the same device (use 'smtest same-device' for that)\n");
        return kExitSetup;
    }
    ComPtr<IMMDevice> srcDev;
    ComPtr<IMMDevice> dstDev;
    HRESULT hr = sm::getDeviceById(set.enumerator.get(), src.id, srcDev.put());
    if (SUCCEEDED(hr)) hr = sm::getDeviceById(set.enumerator.get(), dst.id, dstDev.put());
    if (FAILED(hr)) {
        printError("cannot open device", hr);
        return kExitSetup;
    }
    const MixInfo srcMix = readMixFormat(srcDev.get());
    const MixInfo dstMix = readMixFormat(dstDev.get());
    printDevice("source", srcIndex, src, srcMix);
    printDevice("target", dstIndex, dst, dstMix);
    if (!srcMix.supported || !dstMix.supported) {
        std::printf("ERROR: a mix format is unavailable or unsupported\n");
        return kExitSetup;
    }

    // 원본 모든 채널에 같은 톤을 내므로, 대상 0번 채널에는 채널 매핑 0번 행의 합만큼 들어간다.
    // (채널 배치가 같으면 1이라 기대 진폭은 0.25. 5.1 -> 스테레오처럼 다운믹스하면 더 커질 수 있다)
    // 합이 커도 대상에서 잘리지 않게 톤 진폭을 줄이므로, 판정할 수 없는 것은 0번 채널에 아무것도 안 갈 때뿐이다.
    const ToneGains gains = toneGainsFor(srcMix.format, dstMix.format);
    const double toneAmp = toneAmpFor(gains);
    const double expectedAmp = toneAmp * gains.row0;
    std::printf("  tone %.0f Hz amplitude %.4f on every source channel; expected at target ch0 %.4f "
                "(channel map gain %.4f)\n",
                kToneHz, toneAmp, expectedAmp, gains.row0);
    if (gains.rowPeak > gains.row0) {
        std::printf("  largest target channel gain %.4f (tone lowered so no target channel exceeds %.2f)\n",
                    gains.rowPeak, kMaxExpectedAmp);
    }
    std::printf("  latency %s, record %.1f s after %.1f s settle\n", latencyName(opt.latency), opt.seconds,
                kSettleSec);
    if (!(gains.row0 > 0.0)) {
        std::printf("ERROR: with these channel layouts target ch0 gets nothing from the source; cannot judge\n");
        return kExitSetup;
    }

    // 선언 순서가 정리 순서의 반대다: 엔진 -> 톤 -> 볼륨 되돌리기
    EndpointVolume srcVolume;
    EndpointVolume dstVolume;
    normalizeVolume("source", srcDev.get(), &srcVolume);
    normalizeVolume("target", dstDev.get(), &dstVolume);

    ToneRenderer tone;
    hr = tone.start(src.id, kToneHz, toneAmp, 0.0);
    if (FAILED(hr)) {
        printError("cannot play the tone on the source device", hr);
        return kExitSetup;
    }

    sm::MirrorEngine engine;
    sm::EngineConfig cfg;
    cfg.followDefaultSource = false;
    cfg.sourceId = src.id;
    cfg.targetId = dst.id;
    cfg.volume = 1.0f;
    cfg.latency = opt.latency;
    const double startedAt = nowSeconds();
    engine.start(cfg);
    sm::EngineStatus status;
    if (!waitForRunning(engine, kRunTimeoutSec, &status)) {
        if (g_abort.load()) {
            std::printf("aborted\n");
            return kExitFail;
        }
        std::printf("%s engine did not reach Running within %.0f s (state %s, code %s)\n", mark(false),
                    kRunTimeoutSec, stateName(status.state), codeName(status.code));
        if (status.code == sm::EngineCode::DeviceInUse) {
            engine.stop();
            if (deviceInUseIsDriverLimit(dstDev.get(), &tone)) {
                std::printf("RESULT: SKIP\n");
                return kExitSkip;
            }
        }
        if (opt.logPath.empty()) {
            std::printf("  hint: add --log <file> to keep the engine log (HRESULT details)\n");
        } else {
            std::printf("  engine log: %s\n", ascii(opt.logPath).c_str());
        }
        std::printf("RESULT: FAIL\n");
        return kExitFail;
    }
    const double runningAt = nowSeconds();
    std::printf("engine running after %.2f s\n", runningAt - startedAt);

    // Running이 된 뒤로 끝까지 Running인지 본다 (처음 벗어난 순간을 기록)
    bool leftRunning = false;
    sm::EngineState leftState = sm::EngineState::Running;
    sm::EngineCode leftCode = sm::EngineCode::None;
    double leftAtSec = 0.0;
    sm::EngineStatus latest = status;
    auto monitor = [&]() {
        latest = engine.status();
        if (!leftRunning && latest.state != sm::EngineState::Running) {
            leftRunning = true;
            leftState = latest.state;
            leftCode = latest.code;
            leftAtSec = nowSeconds() - runningAt;
        }
    };
    if (!waitSeconds(kSettleSec, monitor)) {
        std::printf("aborted\n");
        return kExitFail;
    }
    const uint64_t glitchesBefore = latest.glitches;
    std::printf("recording target loopback for %.1f s...\n", opt.seconds);
    Recording rec;
    hr = recordLoopback(dstDev.get(), opt.seconds, kPrerollSec, monitor, &rec);
    monitor();
    const sm::EngineStatus endStatus = latest;
    const HRESULT toneHr = tone.runError();

    // 분석 전에 모두 멈추고 볼륨을 되돌린다
    engine.stop();
    tone.stop();
    dstVolume.restore();
    srcVolume.restore();

    if (g_abort.load()) {
        std::printf("aborted\n");
        return kExitFail;
    }
    if (FAILED(toneHr)) {
        printError("the tone renderer on the source stopped during the test", toneHr);
        return kExitSetup;
    }
    if (FAILED(hr)) {
        printError("recording the target loopback failed", hr);
        if (hr == HRESULT_FROM_WIN32(ERROR_TIMEOUT)) {
            // 엔진은 Running인데 대상에 아무것도 렌더하지 않았다
            std::printf("%s target produced no loopback data while the engine was %s\n", mark(false),
                        stateName(endStatus.state));
            std::printf("RESULT: FAIL\n");
            return kExitFail;
        }
        return kExitSetup;
    }

    const double rate = static_cast<double>(rec.format.sampleRate);
    std::printf("analyzing %llu frames at %u Hz (target loopback %s)...\n",
                static_cast<unsigned long long>(rec.ch0.size()), static_cast<unsigned>(rec.format.sampleRate),
                describeFormat(rec.format).c_str());
    const ToneAnalysis an = analyzeTone(rec.ch0, rate, expectedAmp);

    const bool ampOk = an.blocks > 0 && an.ampBadBlocks == 0;
    const bool dropOk = an.dropoutWindows > 0 && an.dropoutEvents == 0;
    const bool snrOk = an.blocks > 0 && an.snrMinDb >= kMinSnrDb;
    const bool runOk = !leftRunning;
    const bool pass = ampOk && dropOk && snrOk && runOk;

    std::printf("report:\n");
    std::printf("  engine latency      : %.1f ms\n", endStatus.latencyMs);
    std::printf("  engine glitches     : %llu total, %llu during recording\n",
                static_cast<unsigned long long>(endStatus.glitches),
                static_cast<unsigned long long>(endStatus.glitches - std::min(endStatus.glitches, glitchesBefore)));
    std::printf("  engine drift        : %+.1f ppm\n", endStatus.driftPpm);
    std::printf("  measured amplitude  : %.4f = %.2f dBFS (expected %.4f = %.2f dBFS); "
                "100 ms blocks %+.2f..%+.2f dB vs expected\n",
                an.ampMeanLinear, toDb(an.ampMeanLinear), expectedAmp, toDb(expectedAmp), an.ampMinDb, an.ampMaxDb);
    std::printf("  snr (100 ms blocks) : min %.1f dB at %.2f s, median %.1f dB\n", an.snrMinDb, an.snrWorstAtSec,
                an.snrMedianDb);
    std::printf("  snr (whole, info)   : %.1f dB at %.4f Hz (one frequency over %.1f s; slow drift correction "
                "lowers this)\n",
                an.wholeSnrDb, an.wholeFreq, static_cast<double>(rec.ch0.size()) / rate);
    std::printf("  frequency           : median %.4f Hz, blocks %.4f..%.4f Hz\n", an.freqMedian, an.freqMin,
                an.freqMax);
    std::printf("  recorder            : %llu packets, %llu silent, %llu discontinuities\n",
                static_cast<unsigned long long>(rec.packets), static_cast<unsigned long long>(rec.silentPackets),
                static_cast<unsigned long long>(rec.discontinuities));
    if (rec.discontinuities > 0) {
        std::printf("  note: the recorder itself lost data; failures below may come from the measurement\n");
    }
    std::printf("checks:\n");
    std::printf("  %s amplitude of every 100 ms block within +-%.1f dB (%llu blocks, %llu outside, worst %+.2f dB "
                "at %.2f s)\n",
                mark(ampOk), kAmpTolDb, static_cast<unsigned long long>(an.blocks),
                static_cast<unsigned long long>(an.ampBadBlocks), an.ampWorstDb, an.ampWorstAtSec);
    if (an.dropoutEvents > 0) {
        std::printf("  %s 10 ms windows below %.0f%% of expected rms: %llu dropouts (first at %.2f s; "
                    "%llu sliding windows checked)\n",
                    mark(dropOk), kDropoutRatio * 100.0, static_cast<unsigned long long>(an.dropoutEvents),
                    an.firstDropoutSec, static_cast<unsigned long long>(an.dropoutWindows));
    } else {
        std::printf("  %s 10 ms windows below %.0f%% of expected rms: 0 dropouts (%llu sliding windows checked)\n",
                    mark(dropOk), kDropoutRatio * 100.0, static_cast<unsigned long long>(an.dropoutWindows));
    }
    std::printf("  %s sine fit snr >= %.0f dB in every 100 ms block (min %.1f dB)\n", mark(snrOk), kMinSnrDb,
                an.snrMinDb);
    if (runOk) {
        std::printf("  %s engine state Running until the end\n", mark(runOk));
    } else {
        std::printf("  %s engine left Running %.2f s after start (state %s, code %s)\n", mark(runOk), leftAtSec,
                    stateName(leftState), codeName(leftCode));
    }
    std::printf("RESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? kExitPass : kExitFail;
}

// ---------------------------------------------------------------- smtest same-device

int cmdSameDevice(const Options& opt) {
    std::printf("smtest same-device\n");
    DeviceSet set;
    if (!loadDevices(&set)) return kExitSetup;
    const int index = selectDevice(set.devices, opt.device, "device");
    if (index < 0) return kExitSetup;
    const sm::RenderDeviceInfo& info = set.devices[static_cast<size_t>(index)];
    ComPtr<IMMDevice> device;
    HRESULT hr = sm::getDeviceById(set.enumerator.get(), info.id, device.put());
    if (FAILED(hr)) {
        printError("cannot open device", hr);
        return kExitSetup;
    }
    const MixInfo mix = readMixFormat(device.get());
    printDevice("device", index, info, mix);
    if (!mix.supported) {
        std::printf("ERROR: the mix format is unavailable or unsupported\n");
        return kExitSetup;
    }
    // 엔진이 잘못해서 같은 장치를 돌리면, 0.3초 씨앗 소리가 되먹임되어 계속 남는다.
    // 볼륨이 낮은 소프트웨어 볼륨 장치에서는 되먹임이 금방 잦아들 수 있어 100%로 맞춘다.
    std::printf("  seed tone %.0f Hz amplitude %.2f for %.1f s, then silence; loopback must stay below rms %.0e\n",
                kToneHz, kSeedAmp, kSeedSeconds, kHowlRmsLimit);
    EndpointVolume volume;
    normalizeVolume("device", device.get(), &volume);

    ToneRenderer seed;
    sm::MirrorEngine engine;
    sm::EngineConfig cfg;
    cfg.followDefaultSource = false;
    cfg.sourceId = info.id;
    cfg.targetId = info.id;
    cfg.volume = 1.0f;
    cfg.latency = opt.latency;
    const double startedAt = nowSeconds();
    engine.start(cfg);

    bool reached = false;
    double reachedAtSec = -1.0;
    bool everRunning = false;
    sm::EngineStatus latest;
    auto poll = [&]() {
        latest = engine.status();
        if (latest.state == sm::EngineState::Running) everRunning = true;
        if (!reached && latest.state == sm::EngineState::Waiting && latest.code == sm::EngineCode::SameDevice) {
            reached = true;
            reachedAtSec = nowSeconds() - startedAt;
        }
    };

    // 엔진이 (잘못) 세션을 열었다면 그 뒤에 씨앗 소리가 들어가도록 잠깐 기다린다
    if (!waitSeconds(0.3, poll)) {
        std::printf("aborted\n");
        return kExitFail;
    }
    hr = seed.start(info.id, kToneHz, kSeedAmp, kSeedSeconds);
    if (FAILED(hr)) {
        printError("cannot play the seed tone on the device", hr);
        return kExitSetup;
    }
    const double seedAt = nowSeconds();
    // 2초 기한까지 상태를 본다
    while (!reached && nowSeconds() - startedAt < kSameDeviceDeadlineSec) {
        poll();
        if (g_abort.load()) break;
        Sleep(10);
    }
    // 씨앗 소리가 끝나고 충분히 지난 뒤(씨앗 시작 + 1초)부터 1초 동안 루프백을 녹음한다
    if (!waitSeconds(std::max(0.0, seedAt + 1.0 - nowSeconds()), poll)) {
        std::printf("aborted\n");
        return kExitFail;
    }
    Recording rec;
    hr = recordLoopback(device.get(), 1.0, 0.0, poll, &rec);
    poll();
    const sm::EngineStatus endStatus = latest;
    const HRESULT seedHr = seed.runError();
    engine.stop();
    seed.stop();
    volume.restore();

    if (g_abort.load()) {
        std::printf("aborted\n");
        return kExitFail;
    }
    if (FAILED(seedHr)) {
        printError("the seed renderer stopped during the test", seedHr);
        return kExitSetup;
    }
    if (FAILED(hr)) {
        printError("recording the device loopback failed", hr);
        return kExitSetup;
    }
    const double rmsAll =
        rec.sampleCount > 0 ? std::sqrt(rec.sumSquares / static_cast<double>(rec.sampleCount)) : 0.0;
    // poll은 기한 뒤에도 돌므로, 기한 안에 SameDevice가 됐는지는 시각으로 따로 본다
    const bool inTime = reached && reachedAtSec <= kSameDeviceDeadlineSec;
    const bool stateOk = inTime && !everRunning;
    const bool quietOk = rmsAll < kHowlRmsLimit;
    const bool pass = stateOk && quietOk;

    std::printf("report:\n");
    std::printf("  final engine state  : %s, code %s\n", stateName(endStatus.state), codeName(endStatus.code));
    std::printf("  loopback rms        : %.3e (%.1f dBFS) over %llu samples, %llu packets\n", rmsAll, toDb(rmsAll),
                static_cast<unsigned long long>(rec.sampleCount), static_cast<unsigned long long>(rec.packets));
    std::printf("checks:\n");
    if (reached) {
        std::printf("  %s Waiting/SameDevice within %.0f s (reached after %.2f s)%s\n", mark(stateOk),
                    kSameDeviceDeadlineSec, reachedAtSec,
                    everRunning ? ", but the engine was Running at some point" : "");
    } else {
        std::printf("  %s Waiting/SameDevice within %.0f s (last state %s, code %s)%s\n", mark(stateOk),
                    kSameDeviceDeadlineSec, stateName(endStatus.state), codeName(endStatus.code),
                    everRunning ? ", engine was Running" : "");
    }
    std::printf("  %s no howling: loopback rms %.3e < %.0e\n", mark(quietOk), rmsAll, kHowlRmsLimit);
    std::printf("RESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? kExitPass : kExitFail;
}

// ---------------------------------------------------------------- smtest volume-probe

// 원본 장치 볼륨이 루프백(=대상으로 가는 소리)에 영향을 주는지 잰다. 정보용이라 인자 오류가 아니면 0으로 끝난다.
// 다만 드라이버가 두 장치를 동시에 열지 못해 잴 수 없으면 e2e처럼 3(건너뜀)으로 끝난다.
int cmdVolumeProbe(const Options& opt) {
    std::printf("smtest volume-probe (informational, exits 0; 3 when the device pair cannot run together)\n");
    DeviceSet set;
    if (!loadDevices(&set)) return kExitPass;
    const int srcIndex = selectDevice(set.devices, opt.source, "source");
    const int dstIndex = selectDevice(set.devices, opt.target, "target");
    if (srcIndex < 0 || dstIndex < 0) return kExitPass;
    const sm::RenderDeviceInfo& src = set.devices[static_cast<size_t>(srcIndex)];
    const sm::RenderDeviceInfo& dst = set.devices[static_cast<size_t>(dstIndex)];
    if (sm::equalsIgnoreCase(src.id, dst.id)) {
        std::printf("ERROR: source and target are the same device\n");
        return kExitPass;
    }
    ComPtr<IMMDevice> srcDev;
    ComPtr<IMMDevice> dstDev;
    HRESULT hr = sm::getDeviceById(set.enumerator.get(), src.id, srcDev.put());
    if (SUCCEEDED(hr)) hr = sm::getDeviceById(set.enumerator.get(), dst.id, dstDev.put());
    if (FAILED(hr)) {
        printError("cannot open device", hr);
        return kExitPass;
    }
    const MixInfo srcMix = readMixFormat(srcDev.get());
    const MixInfo dstMix = readMixFormat(dstDev.get());
    printDevice("source", srcIndex, src, srcMix);
    printDevice("target", dstIndex, dst, dstMix);

    // e2e와 같은 톤 진폭: 다운믹스 합이 커도 대상 채널이 넘치지 않게 줄인다.
    // 넘쳐서 잘리면 볼륨 1.0의 레벨이 낮게 재져 두 측정의 차이가 틀어진다. 형식을 모르면 기본 진폭으로 둔다
    // (그때는 엔진도 시작하지 못한다).
    double toneAmp = kToneAmp;
    if (srcMix.supported && dstMix.supported) {
        const ToneGains gains = toneGainsFor(srcMix.format, dstMix.format);
        if (!(gains.row0 > 0.0)) {
            std::printf("target ch0 gets nothing from the source with these channel layouts; nothing to measure\n");
            return kExitPass;
        }
        toneAmp = toneAmpFor(gains);
        std::printf("  tone %.0f Hz amplitude %.4f on every source channel (target ch0 channel map gain %.4f)\n",
                    kToneHz, toneAmp, gains.row0);
    }

    EndpointVolume srcVolume;
    hr = srcVolume.open(srcDev.get());
    if (FAILED(hr)) {
        printError("cannot open the source endpoint volume", hr);
        return kExitPass;
    }
    std::printf("  source endpoint     : hw volume %s, level %.0f%% (%.2f dB), %s\n", srcVolume.hardwareText(),
                static_cast<double>(srcVolume.originalScalar()) * 100.0, srcVolume.currentDb(),
                srcVolume.originalMute() ? "muted" : "not muted");
    // 대상 볼륨은 두 측정에 똑같이 들어가 차이에는 영향이 없지만, 음소거면 잴 수 없으니 100%로 둔다
    EndpointVolume dstVolume;
    normalizeVolume("target", dstDev.get(), &dstVolume);

    ToneRenderer tone;
    hr = tone.start(src.id, kToneHz, toneAmp, 0.0);
    if (FAILED(hr)) {
        printError("cannot play the tone on the source device", hr);
        return kExitPass;
    }
    sm::MirrorEngine engine;
    sm::EngineConfig cfg;
    cfg.followDefaultSource = false;
    cfg.sourceId = src.id;
    cfg.targetId = dst.id;
    cfg.volume = 1.0f;
    cfg.latency = sm::LatencyMode::Normal;
    engine.start(cfg);
    sm::EngineStatus status;
    if (!waitForRunning(engine, kRunTimeoutSec, &status)) {
        std::printf("engine did not reach Running (state %s, code %s); nothing to measure\n",
                    stateName(status.state), codeName(status.code));
        if (!g_abort.load() && status.code == sm::EngineCode::DeviceInUse) {
            engine.stop();
            if (deviceInUseIsDriverLimit(dstDev.get(), &tone)) {
                std::printf("RESULT: SKIP\n");
                return kExitSkip;
            }
        }
        return kExitPass;
    }
    auto idle = [] {};
    if (!waitSeconds(kSettleSec, idle)) {
        std::printf("aborted\n");
        return kExitPass;
    }

    const float scalars[2] = {1.0f, 0.5f};
    double levelsDb[2] = {0.0, 0.0};
    double endpointDb[2] = {0.0, 0.0};
    bool measured[2] = {false, false};
    for (int i = 0; i < 2; ++i) {
        hr = srcVolume.set(scalars[i]);
        if (FAILED(hr)) {
            printError("cannot set the source volume", hr);
            break;
        }
        if (!waitSeconds(kVolumeChangeWaitSec, idle)) break;
        endpointDb[i] = srcVolume.currentDb();
        Recording rec;
        hr = recordLoopback(dstDev.get(), kProbeRecordSec, 0.0, idle, &rec);
        if (FAILED(hr)) {
            printError("recording the target loopback failed", hr);
            break;
        }
        const double amp = medianBlockAmplitude(rec.ch0, static_cast<double>(rec.format.sampleRate));
        levelsDb[i] = toDb(amp);
        measured[i] = true;
        std::printf("  source volume %.2f (endpoint %+.2f dB): target level %.2f dBFS (amplitude %.4f)\n",
                    static_cast<double>(scalars[i]), endpointDb[i], levelsDb[i], amp);
    }
    engine.stop();
    tone.stop();
    srcVolume.restore();
    dstVolume.restore();
    std::printf("  source volume restored to %.0f%% (%s)\n", static_cast<double>(srcVolume.originalScalar()) * 100.0,
                srcVolume.originalMute() ? "muted" : "not muted");

    if (measured[0] && measured[1]) {
        const double diff = levelsDb[1] - levelsDb[0];
        std::printf("level difference (source volume 0.50 vs 1.00): %+.2f dB (endpoint volume change %+.2f dB)\n",
                    diff, endpointDb[1] - endpointDb[0]);
        if (std::fabs(diff) < 0.5) {
            std::printf("interpretation: the copy does not follow the source volume\n");
        } else {
            std::printf("interpretation: the copy follows the source volume (volume applied before loopback)\n");
        }
    } else {
        std::printf("level difference: not measured\n");
    }
    std::printf("RESULT: INFO\n");
    return kExitPass;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // CI 로그에 바로 보이게
    SetConsoleCtrlHandler(onConsoleCtrl, TRUE);
    if (argc >= 2) {
        const std::wstring first = lowerAscii(argv[1]);
        if (first == L"help" || first == L"--help" || first == L"-h" || first == L"/?") {
            printUsage();
            return kExitPass;
        }
    }
    Options opt;
    if (!parseOptions(argc, argv, &opt)) {
        printUsage();
        return kExitSetup;
    }
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(comHr)) {
        printError("CoInitializeEx failed", comHr);
        return kExitSetup;
    }
    if (!opt.logPath.empty()) sm::logOpen(opt.logPath);
    sm::logLine(L"smtest %ls: start", opt.command.c_str());

    int rc = kExitSetup;
    if (opt.command == L"list") {
        rc = cmdList();
    } else if (opt.command == L"e2e") {
        rc = cmdE2e(opt);
    } else if (opt.command == L"same-device") {
        rc = cmdSameDevice(opt);
    } else if (opt.command == L"volume-probe") {
        rc = cmdVolumeProbe(opt);
    }

    sm::logLine(L"smtest %ls: exit code %d", opt.command.c_str(), rc);
    sm::logClose();
    CoUninitialize();
    return rc;
}
