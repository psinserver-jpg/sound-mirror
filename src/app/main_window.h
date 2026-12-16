#pragma once
// 메인 창(대화상자)과 앱 실행
#include <windows.h>

namespace sm {

struct LaunchOptions {
    bool startHidden = false;  // "--tray": 창 없이 트레이로 시작
    bool smokeTest = false;    // "--smoke-test": 창을 만들고 3초 뒤 종료 (CI 확인용)
};

// 창을 만들고 메시지 루프를 돌린다. 종료 코드를 돌려준다.
int runApp(HINSTANCE instance, const LaunchOptions& opts);

}  // namespace sm
