// WASAPI 도우미: 장치 목록·이름·기본 장치·형식 해석
#include "win/wasapi_util.h"

#include <cstdint>
#include <cstring>  // PropVariantInit(memset)
#include <string>
#include <utility>
#include <vector>

#include "win/com_ptr.h"

namespace sm {
namespace {

// WAVE_FORMAT_* 태그 값. 헤더마다(mmreg.h / mmeapi.h) 정의 위치가 달라 직접 둔다.
constexpr WORD kTagPcm = 0x0001;         // WAVE_FORMAT_PCM
constexpr WORD kTagIeeeFloat = 0x0003;   // WAVE_FORMAT_IEEE_FLOAT
constexpr WORD kTagExtensible = 0xFFFE;  // WAVE_FORMAT_EXTENSIBLE

// WAVEFORMATEXTENSIBLE에서 WAVEFORMATEX 뒤에 붙는 부분의 크기(22바이트). cbSize가 이보다 작으면 믿을 수 없다.
constexpr size_t kExtensibleExtraBytes = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
// mmreg.h는 1바이트 정렬이라 이 값이 22여야 한다 (아니면 확장 필드 위치 가정이 틀린 것)
static_assert(sizeof(WAVEFORMATEX) == 18 && kExtensibleExtraBytes == 22, "WAVEFORMATEXTENSIBLE layout");

// KSDATAFORMAT_SUBTYPE_PCM / KSDATAFORMAT_SUBTYPE_IEEE_FLOAT와 같은 값.
// mingw에서는 이 기호가 libksuser에만 있어 링크 목록(ole32 uuid ...)으로는 풀리지 않으므로 직접 정의한다.
const GUID kSubtypePcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
const GUID kSubtypeIeeeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

// PKEY_Device_FriendlyName ({A45C254E-DF1C-4EFD-8020-67D146A850E0}, 14)와 같은 값.
// INITGUID 순서나 라이브러리(uuid.lib)에 기대지 않으려고 직접 정의한다.
const PROPERTYKEY kDeviceFriendlyNameKey = {
    {0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};

// SPEAKER_FRONT_LEFT(0x1) ~ SPEAKER_TOP_BACK_RIGHT(0x20000). 그 위(SPEAKER_RESERVED, SPEAKER_ALL)는 스피커 위치가 아니다.
constexpr uint32_t kSpeakerPositionBits = 0x3FFFF;

// 컨테이너 비트 수 -> 샘플 형식. 지원하지 않으면 false
bool sampleTypeFromBits(bool isFloat, WORD bits, SampleType* type) {
    if (isFloat) {
        if (bits != 32) return false;  // 64비트 double 등은 지원하지 않는다
        *type = SampleType::Float32;
        return true;
    }
    switch (bits) {
    case 16:
        *type = SampleType::Int16;
        return true;
    case 24:
        *type = SampleType::Int24;
        return true;
    case 32:
        *type = SampleType::Int32;
        return true;
    default:
        return false;  // 8비트(부호 없음) 등
    }
}

}  // namespace

bool toStreamFormat(const WAVEFORMATEX* wf, StreamFormat* out) {
    if (wf == nullptr || out == nullptr) return false;
    if (wf->nChannels == 0 || wf->nSamplesPerSec == 0) return false;

    bool isFloat = false;
    uint32_t mask = 0;  // 비확장 형식은 0 (= 채널 수에 맞는 기본 배치)
    switch (wf->wFormatTag) {
    case kTagPcm:
        isFloat = false;
        break;
    case kTagIeeeFloat:
        isFloat = true;
        break;
    case kTagExtensible: {
        if (static_cast<size_t>(wf->cbSize) < kExtensibleExtraBytes) return false;
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        if (IsEqualGUID(ext->SubFormat, kSubtypePcm)) {
            isFloat = false;
        } else if (IsEqualGUID(ext->SubFormat, kSubtypeIeeeFloat)) {
            isFloat = true;
        } else {
            return false;
        }
        // 위치가 아닌 비트를 버린다. 남는 게 없으면 0(기본 배치)이 된다.
        mask = static_cast<uint32_t>(ext->dwChannelMask) & kSpeakerPositionBits;
        break;
    }
    default:
        return false;
    }

    // 컨테이너(wBitsPerSample) 기준으로 형식을 정한다. 32비트 안의 유효 24비트도 Int32다.
    SampleType type = SampleType::Float32;
    if (!sampleTypeFromBits(isFloat, wf->wBitsPerSample, &type)) return false;

    // 한 프레임 크기가 nBlockAlign과 다르면 바이트 계산이 어긋나므로 받지 않는다
    const uint32_t frameBytes =
        static_cast<uint32_t>(wf->nChannels) * static_cast<uint32_t>(wf->wBitsPerSample / 8);
    if (frameBytes != static_cast<uint32_t>(wf->nBlockAlign)) return false;

    StreamFormat format;
    format.sampleRate = static_cast<uint32_t>(wf->nSamplesPerSec);
    format.channels = static_cast<uint16_t>(wf->nChannels);
    format.channelMask = mask;
    format.sampleType = type;
    *out = format;
    return true;
}

HRESULT createDeviceEnumerator(IMMDeviceEnumerator** out) {
    if (out == nullptr) return E_POINTER;
    *out = nullptr;
    return CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IMMDeviceEnumerator),
                            reinterpret_cast<void**>(out));
}

std::vector<RenderDeviceInfo> listActiveRenderDevices(IMMDeviceEnumerator* e) {
    std::vector<RenderDeviceInfo> devices;
    if (e == nullptr) return devices;

    ComPtr<IMMDeviceCollection> collection;
    if (FAILED(e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, collection.put())) || !collection) return devices;

    UINT count = 0;
    if (FAILED(collection->GetCount(&count))) return devices;
    devices.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        if (FAILED(collection->Item(i, device.put())) || !device) continue;
        RenderDeviceInfo info;
        info.id = deviceIdOf(device.get());
        if (info.id.empty()) continue;
        info.name = deviceFriendlyName(device.get());
        devices.push_back(std::move(info));
    }
    return devices;
}

std::wstring defaultRenderDeviceId(IMMDeviceEnumerator* e) {
    if (e == nullptr) return std::wstring();
    ComPtr<IMMDevice> device;
    // 출력 장치가 하나도 없으면 E_NOTFOUND
    if (FAILED(e->GetDefaultAudioEndpoint(eRender, eConsole, device.put())) || !device) return std::wstring();
    return deviceIdOf(device.get());
}

HRESULT getDeviceById(IMMDeviceEnumerator* e, const std::wstring& id, IMMDevice** out) {
    if (out == nullptr) return E_POINTER;
    *out = nullptr;
    if (e == nullptr || id.empty()) return E_INVALIDARG;
    return e->GetDevice(id.c_str(), out);
}

std::wstring deviceIdOf(IMMDevice* d) {
    if (d == nullptr) return std::wstring();
    LPWSTR raw = nullptr;
    std::wstring id;
    if (SUCCEEDED(d->GetId(&raw)) && raw != nullptr) id = raw;
    CoTaskMemFree(raw);  // GetId가 CoTaskMemAlloc으로 준 문자열 (nullptr이어도 괜찮다)
    return id;
}

std::wstring deviceFriendlyName(IMMDevice* d) {
    if (d == nullptr) return std::wstring();
    ComPtr<IPropertyStore> store;
    if (FAILED(d->OpenPropertyStore(STGM_READ, store.put())) || !store) return std::wstring();

    PROPVARIANT value;
    PropVariantInit(&value);
    std::wstring name;
    if (SUCCEEDED(store->GetValue(kDeviceFriendlyNameKey, &value)) && value.vt == VT_LPWSTR &&
        value.pwszVal != nullptr) {
        name = value.pwszVal;
    }
    PropVariantClear(&value);  // 문자열 메모리 해제 (VT_EMPTY여도 괜찮다)
    return name;
}

double devicePeriodMs(IAudioClient* c) {
    if (c == nullptr) return 10.0;
    REFERENCE_TIME defaultPeriod = 0;
    REFERENCE_TIME minimumPeriod = 0;
    if (FAILED(c->GetDevicePeriod(&defaultPeriod, &minimumPeriod)) || defaultPeriod <= 0) return 10.0;
    return static_cast<double>(defaultPeriod) / 10000.0;  // 100ns 단위 -> ms
}

}  // namespace sm
