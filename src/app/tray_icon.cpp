// 알림 영역(트레이) 아이콘 래퍼
// - NOTIFYICON 버전은 기본(0)을 쓴다. 그래서 콜백 메시지의 lParam이 곧 마우스 메시지다(헤더 설명과 같다).
// - 로그인 직후처럼 작업 표시줄이 아직 없으면 추가가 실패할 수 있다. 그때는 TaskbarCreated(readd)나
//   다음 setTip 호출 때 다시 추가해 본다.
#include "app/tray_icon.h"

#include <cstddef>

namespace sm {
namespace {

constexpr UINT kIconId = 1;
constexpr ULONGLONG kRetryIntervalMs = 2000;

// 고정 길이 버퍼에 잘라 넣는다. 끝에서 서로게이트 쌍이 반으로 잘리지 않게 한다.
template <std::size_t N>
void copyText(wchar_t (&dst)[N], const std::wstring& src) {
    std::size_t n = src.size() < N - 1 ? src.size() : N - 1;
    if (n > 0 && n < src.size()) {
        const wchar_t last = src[n - 1];
        if (last >= 0xD800 && last <= 0xDBFF) --n;  // 짝을 잃는 앞쪽 서로게이트는 버린다
    }
    for (std::size_t i = 0; i < n; ++i) dst[i] = src[i];
    dst[n] = L'\0';
}

}  // namespace

bool TrayIcon::add(HWND hwnd, UINT callbackMsg, HICON icon, const std::wstring& tip) {
    if (added_) {
        // 다시 부르면 이전 아이콘을 지우고 새 값으로 추가한다
        Shell_NotifyIconW(NIM_DELETE, &nid_);
        added_ = false;
    }
    nid_ = NOTIFYICONDATAW{};
    nid_.cbSize = static_cast<DWORD>(sizeof(nid_));
    nid_.hWnd = hwnd;
    nid_.uID = kIconId;
    nid_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid_.uCallbackMessage = callbackMsg;
    nid_.hIcon = icon;
    copyText(nid_.szTip, tip);
    tip_ = tip;
    wanted_ = true;
    return tryAdd();
}

void TrayIcon::setTip(const std::wstring& tip) {
    if (!wanted_) return;
    if (added_ && tip == tip_) return;  // 바뀐 게 없으면 셸을 부르지 않는다

    tip_ = tip;
    copyText(nid_.szTip, tip);
    if (!added_) {
        // 아직 아이콘이 없다(작업 표시줄이 늦게 뜬 경우 등). 가끔 다시 추가해 본다.
        if (retryDue()) tryAdd();
        return;
    }
    NOTIFYICONDATAW mod = nid_;
    mod.uFlags = NIF_TIP;
    if (!Shell_NotifyIconW(NIM_MODIFY, &mod)) {
        // 탐색기가 사라졌을 수 있다. 다음 호출 때 다시 추가해 본다.
        added_ = false;
    }
}

void TrayIcon::showBalloon(const std::wstring& title, const std::wstring& text) {
    if (!wanted_) return;
    if (!added_) tryAdd();  // 풍선은 드물게 쓰므로 간격과 상관없이 바로 다시 해 본다
    if (!added_) return;

    NOTIFYICONDATAW info = nid_;
    info.uFlags = NIF_INFO;
    copyText(info.szInfoTitle, title);
    copyText(info.szInfo, text);
    info.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &info);
}

void TrayIcon::readd() {
    if (!wanted_) return;
    // 탐색기가 다시 시작되면 예전 아이콘은 사라진 상태다. 그대로 다시 추가한다.
    added_ = false;
    tryAdd();
}

void TrayIcon::remove() {
    if (wanted_ || added_) {
        // NIM_ADD가 시간 초과로 실패했지만 실제로는 들어간 경우도 있으므로 항상 지워 본다
        Shell_NotifyIconW(NIM_DELETE, &nid_);
    }
    added_ = false;
    wanted_ = false;
}

bool TrayIcon::tryAdd() {
    lastTryTick_ = GetTickCount64();
    NOTIFYICONDATAW data = nid_;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    if (Shell_NotifyIconW(NIM_ADD, &data)) {
        added_ = true;
    } else {
        // 같은 아이콘이 이미 있으면 NIM_ADD는 실패한다 (예: 탐색기는 그대로인데 TaskbarCreated가 온 경우)
        added_ = Shell_NotifyIconW(NIM_MODIFY, &data) != FALSE;
    }
    return added_;
}

bool TrayIcon::retryDue() const {
    return GetTickCount64() - lastTryTick_ >= kRetryIntervalMs;
}

}  // namespace sm
