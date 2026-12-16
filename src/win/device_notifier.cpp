// 장치 추가·제거·상태 변경·기본 장치 변경을 창에 알린다 (IMMNotificationClient 구현)
// 콜백은 오디오 서비스 쪽 스레드에서 오므로 PostMessageW만 한다. 콜백 안에서 열거자나 IMMEndpoint를 부르면
// 교착될 수 있어 장치 정보는 메시지를 받은 쪽(GUI 스레드)이 다시 읽는다.
// 입력(캡처) 장치의 추가·제거·상태 변경은 출력 경로와 상관없으므로 엔드포인트 ID 접두어만 보고 거른다.
#include "win/device_notifier.h"

#include <new>

namespace sm {

namespace {

wchar_t asciiLower(wchar_t c) { return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c; }

// text가 prefix로 시작하는지 (ASCII만 대소문자 무시). text가 nullptr이면 false.
bool startsWithIgnoreCase(LPCWSTR text, const wchar_t* prefix) {
    if (text == nullptr) return false;
    for (; *prefix != L'\0'; ++prefix, ++text) {
        if (asciiLower(*text) != asciiLower(*prefix)) return false;  // text가 먼저 끝나면 L'\0'에서 달라진다
    }
    return true;
}

// 엔드포인트 ID가 출력 장치의 것일 수 있는지. 윈도우의 엔드포인트 ID는 "{0.0.0.00000000}.{GUID}"(출력),
// "{0.0.1.00000000}.{GUID}"(입력) 꼴이다. 입력으로 확인될 때만 false이고, 모르는 형식은 알리는 쪽(true)으로 둔다.
// 콜백 안이라 장치를 조회(IMMEndpoint::GetDataFlow 등)하지 않고 문자열만 본다.
bool mayBeRenderEndpoint(LPCWSTR deviceId) {
    if (startsWithIgnoreCase(deviceId, L"{0.0.0.")) return true;   // 출력
    if (startsWithIgnoreCase(deviceId, L"{0.0.1.")) return false;  // 입력: 거른다
    return true;
}

}  // namespace

HRESULT DeviceNotifier::create(IMMDeviceEnumerator* e, HWND hwnd, UINT msg, DeviceNotifier** out) {
    if (out == nullptr) return E_POINTER;
    *out = nullptr;
    if (e == nullptr) return E_INVALIDARG;

    DeviceNotifier* notifier = new (std::nothrow) DeviceNotifier(e, hwnd, msg);  // 참조 1
    if (notifier == nullptr) return E_OUTOFMEMORY;

    const HRESULT hr = e->RegisterEndpointNotificationCallback(notifier);
    if (FAILED(hr)) {
        notifier->Release();  // 등록 전이므로 바로 지워진다
        return hr;
    }
    notifier->registered_ = true;
    *out = notifier;  // 호출한 쪽이 참조 1개를 가진다
    return S_OK;
}

DeviceNotifier::DeviceNotifier(IMMDeviceEnumerator* e, HWND hwnd, UINT msg) : enumerator_(e), hwnd_(hwnd), msg_(msg) {
    enumerator_->AddRef();
}

DeviceNotifier::~DeviceNotifier() {
    // 정상 흐름에서는 unregister() 뒤에 마지막 Release가 오므로 여기서는 할 일이 없다
    unregister();
    if (enumerator_ != nullptr) {
        enumerator_->Release();
        enumerator_ = nullptr;
    }
}

void DeviceNotifier::unregister() {
    if (!registered_) return;
    registered_ = false;
    enumerator_->UnregisterEndpointNotificationCallback(this);
}

void DeviceNotifier::notify() {
    // 창이 이미 없어졌으면 PostMessageW가 실패할 뿐이다
    if (hwnd_ != nullptr) PostMessageW(hwnd_, msg_, 0, 0);
}

// --- IUnknown ---

HRESULT STDMETHODCALLTYPE DeviceNotifier::QueryInterface(REFIID riid, void** ppv) {
    if (ppv == nullptr) return E_POINTER;
    if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IMMNotificationClient))) {
        *ppv = static_cast<IMMNotificationClient*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE DeviceNotifier::AddRef() {
    return ++ref_;
}

ULONG STDMETHODCALLTYPE DeviceNotifier::Release() {
    const ULONG remaining = --ref_;
    if (remaining == 0) delete this;
    return remaining;
}

// --- IMMNotificationClient ---

// 추가·제거·상태 변경은 입력 장치 것이면 알리지 않는다 (출력 장치 목록과 엔진 경로에 상관없다)
HRESULT STDMETHODCALLTYPE DeviceNotifier::OnDeviceStateChanged(LPCWSTR deviceId, DWORD /*newState*/) {
    if (mayBeRenderEndpoint(deviceId)) notify();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DeviceNotifier::OnDeviceAdded(LPCWSTR deviceId) {
    if (mayBeRenderEndpoint(deviceId)) notify();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DeviceNotifier::OnDeviceRemoved(LPCWSTR deviceId) {
    if (mayBeRenderEndpoint(deviceId)) notify();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DeviceNotifier::OnDefaultDeviceChanged(EDataFlow flow, ERole /*role*/,
                                                                LPCWSTR /*defaultDeviceId*/) {
    // 출력 장치의 기본값이 바뀔 때만 알린다 (입력 장치 변경은 상관없다)
    if (flow == eRender) notify();
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DeviceNotifier::OnPropertyValueChanged(LPCWSTR /*deviceId*/, const PROPERTYKEY /*key*/) {
    // 이름 변경 등 속성 변경은 무시한다 (자주 오고 경로 판단과 상관없다)
    return S_OK;
}

}  // namespace sm
