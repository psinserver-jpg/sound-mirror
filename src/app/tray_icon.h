#pragma once
// 알림 영역(트레이) 아이콘 래퍼
#include <windows.h>
#include <shellapi.h>

#include <string>

namespace sm {

class TrayIcon {
public:
    // 아이콘을 추가한다. callbackMsg로 마우스 이벤트가 온다 (lParam = 마우스 메시지).
    bool add(HWND hwnd, UINT callbackMsg, HICON icon, const std::wstring& tip);
    void setTip(const std::wstring& tip);
    void showBalloon(const std::wstring& title, const std::wstring& text);
    // 탐색기가 다시 시작됐을 때(TaskbarCreated) 다시 추가
    void readd();
    void remove();

private:
    // --- private 멤버는 구현에 맞게 바꿔도 된다 ---
    NOTIFYICONDATAW nid_{};
    bool added_ = false;
};

}  // namespace sm
