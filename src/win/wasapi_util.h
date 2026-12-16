#pragma once
// WASAPI 도우미: 장치 목록·이름·기본 장치·형식 해석
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

#include <string>
#include <vector>

#include "core/audio_format.h"

namespace sm {

// WAVE_FORMAT_IEEE_FLOAT(32비트) -> Float32
// WAVE_FORMAT_PCM 16/24/32 -> Int16/Int24/Int32
// WAVE_FORMAT_EXTENSIBLE: SubFormat이 IEEE_FLOAT 또는 PCM이면 wBitsPerSample(컨테이너) 기준으로 위와 같고,
//                         channelMask는 dwChannelMask. (비확장 형식은 mask 0)
// 그 외 형식이면 false.
bool toStreamFormat(const WAVEFORMATEX* wf, StreamFormat* out);

struct RenderDeviceInfo {
    std::wstring id;
    std::wstring name;
};

// CoCreateInstance(MMDeviceEnumerator). 호출한 스레드는 COM이 초기화돼 있어야 한다.
HRESULT createDeviceEnumerator(IMMDeviceEnumerator** out);

// 활성(DEVICE_STATE_ACTIVE) 출력 장치. 열거 순서 그대로.
std::vector<RenderDeviceInfo> listActiveRenderDevices(IMMDeviceEnumerator* e);

// GetDefaultAudioEndpoint(eRender, eConsole)의 ID. 없거나 실패하면 L"".
std::wstring defaultRenderDeviceId(IMMDeviceEnumerator* e);

HRESULT getDeviceById(IMMDeviceEnumerator* e, const std::wstring& id, IMMDevice** out);

// IMMDevice::GetId. 실패하면 L"".
std::wstring deviceIdOf(IMMDevice* d);

// PKEY_Device_FriendlyName. 실패하면 L"".
std::wstring deviceFriendlyName(IMMDevice* d);

// GetDevicePeriod의 기본 주기(ms). 실패하면 10.0.
double devicePeriodMs(IAudioClient* c);

}  // namespace sm
