// 프로그램 시작점: 인자 해석, 중복 실행 막기, 앱 실행
#include <windows.h>
#include <shellapi.h>

#include <string>

#include "app/main_window.h"
#include "core/text_util.h"

namespace {

// main_window.cpp의 kMsgShowWindow와 같은 값: 이미 떠 있는 창에 "창을 보여 달라"고 알린다
constexpr UINT kMsgShowWindow = WM_APP + 3;
constexpr wchar_t kMutexName[] = L"Local\\SoundMirror.SingleInstance.6F2A9C1E";
constexpr wchar_t kMainClassName[] = L"SoundMirrorMainWnd";  // app.rc의 CLASS와 같다

// "--tray" -> startHidden, "--smoke-test" -> smokeTest. 모르는 인자는 무시한다.
sm::LaunchOptions parseArguments() {
    sm::LaunchOptions opts;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return opts;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (sm::equalsIgnoreCase(arg, L"--tray")) {
            opts.startHidden = true;
        } else if (sm::equalsIgnoreCase(arg, L"--smoke-test")) {
            opts.smokeTest = true;
        }
    }
    LocalFree(argv);
    return opts;
}

// 이미 실행 중인 SoundMirror의 창을 앞으로 띄운다.
// 앞선 실행이 막 시작돼 창이 아직 없을 수 있으므로 최대 3초 동안 찾아 본다.
void showExistingInstance() {
    HWND hwnd = nullptr;
    for (int i = 0; i < 30; ++i) {
        hwnd = FindWindowW(kMainClassName, nullptr);
        if (hwnd) break;
        Sleep(100);
    }
    if (!hwnd) return;

    // 지금은 이 프로세스가 앞에 나올 권리를 가졌으므로, 그 권리를 기존 프로세스에 넘긴다
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != 0) AllowSetForegroundWindow(pid);

    // 기존 프로세스가 응답하지 않아도 여기서 멈추지 않도록 시간 제한을 둔다
    DWORD_PTR result = 0;
    SendMessageTimeoutW(hwnd, kMsgShowWindow, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 5000, &result);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    const sm::LaunchOptions opts = parseArguments();

    HANDLE mutex = nullptr;
    if (!opts.smokeTest) {
        SetLastError(ERROR_SUCCESS);
        mutex = CreateMutexW(nullptr, FALSE, kMutexName);
        const DWORD error = GetLastError();
        // 이미 있으면 ERROR_ALREADY_EXISTS. 권한이 달라 열지 못해도(ERROR_ACCESS_DENIED) 누군가 실행 중이다.
        const bool alreadyRunning = (mutex != nullptr && error == ERROR_ALREADY_EXISTS) ||
                                    (mutex == nullptr && error == ERROR_ACCESS_DENIED);
        if (alreadyRunning) {
            // 자동 실행(--tray)으로 겹쳐 뜬 경우에는 창을 띄우지 않고 조용히 끝낸다
            if (!opts.startHidden) showExistingInstance();
            if (mutex) CloseHandle(mutex);
            return 0;
        }
        // 뮤텍스를 만들지 못한 그 밖의 경우에는 중복 확인 없이 그냥 실행한다
    }

    const int exitCode = sm::runApp(instance, opts);

    // 뮤텍스는 프로그램이 끝날 때까지 쥐고 있는다
    if (mutex) CloseHandle(mutex);
    return exitCode;
}
