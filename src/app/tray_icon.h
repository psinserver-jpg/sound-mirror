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
    // NIM_ADD를 해 본다. 이미 있으면(NIM_ADD 실패) NIM_MODIFY로 맞춘다. 결과를 added_에 적는다.
    bool tryAdd();
    // 추가에 실패한 뒤 다시 해 볼 때 너무 자주 하지 않도록 2초 간격을 둔다
    bool retryDue() const;

    NOTIFYICONDATAW nid_{};    // 창·ID·콜백·아이콘·툴팁 (다시 추가할 때 그대로 쓴다)
    std::wstring tip_;         // 마지막으로 받은 툴팁 (같은 글이면 셸을 부르지 않는다)
    bool wanted_ = false;      // add() 뒤 remove() 전: 아이콘이 있어야 하는 상태
    bool added_ = false;       // 알림 영역에 실제로 들어가 있는지
    ULONGLONG lastTryTick_ = 0;
};

}  // namespace sm
