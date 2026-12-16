#pragma once
// 장치 추가·제거·상태 변경·기본 장치 변경을 창에 알린다 (IMMNotificationClient 구현)
// 출력 장치에 관한 알림만 보낸다: 입력(캡처) 장치의 추가·제거·상태 변경은 엔드포인트 ID 접두어로 거른다.
// 콜백은 별도 스레드에서 오므로 PostMessageW만 하고, 콜백 안에서 열거자를 부르지 않는다.
#include <windows.h>
#include <mmdeviceapi.h>

#include <atomic>

namespace sm {

class DeviceNotifier final : public IMMNotificationClient {
public:
    // 만들고 RegisterEndpointNotificationCallback까지 한다. 성공하면 *out에 참조 1개.
    static HRESULT create(IMMDeviceEnumerator* e, HWND hwnd, UINT msg, DeviceNotifier** out);

    // 등록을 해제한다. 여러 번 불러도 된다. Release 전에 부를 것.
    void unregister();

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    // IMMNotificationClient
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR deviceId, DWORD newState) override;
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR deviceId) override;
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR deviceId) override;
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR defaultDeviceId) override;
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR deviceId, const PROPERTYKEY key) override;

private:
    DeviceNotifier(IMMDeviceEnumerator* e, HWND hwnd, UINT msg);
    ~DeviceNotifier();
    void notify();

    // --- private 멤버는 구현에 맞게 바꿔도 된다 ---
    std::atomic<ULONG> ref_{1};
    IMMDeviceEnumerator* enumerator_ = nullptr;  // AddRef해서 보관
    HWND hwnd_ = nullptr;
    UINT msg_ = 0;
    bool registered_ = false;
};

}  // namespace sm
