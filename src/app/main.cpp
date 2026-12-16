// 프로그램 시작점: 인자 해석, 중복 실행 막기, 앱 실행
#include <windows.h>
#include <shellapi.h>

#include <string>

#include "app/main_window.h"
#include "core/text_util.h"

namespace {

// main_window.cpp의 kMsgShowWindow와 같은 값: 이미 떠 있는 창에 "창을 보여 달라"고 알린다
constexpr UINT kMsgShowWindow = WM_APP + 3;
// kMsgShowWindow의 답 (main_window.cpp와 같은 값). 그 밖의 답(끝내는 중이면 0)은 보이지 않은 것이다
constexpr DWORD_PTR kShowReplyShown = 1;
constexpr wchar_t kMutexName[] = L"Local\\SoundMirror.SingleInstance.6F2A9C1E";
constexpr wchar_t kMainClassName[] = L"SoundMirrorMainWnd";  // app.rc의 CLASS와 같다
// 앞선 실행이 끝내는 중일 때: 뮤텍스를 이 간격으로 다시 만들어 보며 이 시간까지 기다린다
constexpr DWORD kTakeoverRetryMs = 250;
constexpr DWORD kTakeoverWaitMs = 8000;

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

enum class InstanceMutex {
    Owned,           // 새로 만들었다: 이 프로그램이 유일한 실행이다 (*out에 핸들)
    AlreadyRunning,  // 다른 실행이 갖고 있다
    Failed,          // 그 밖의 이유로 만들지 못했다
};

// 단일 실행 뮤텍스를 만들어 본다. Owned일 때만 *out에 핸들을 준다.
// 이미 있으면 받은 핸들을 바로 닫는다: 이 핸들이 남아 있으면 앞선 실행이 끝나도 뮤텍스가 사라지지 않는다.
InstanceMutex createInstanceMutex(HANDLE* out) {
    *out = nullptr;
    SetLastError(ERROR_SUCCESS);
    HANDLE mutex = CreateMutexW(nullptr, FALSE, kMutexName);
    const DWORD error = GetLastError();
    if (mutex != nullptr && error == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return InstanceMutex::AlreadyRunning;
    }
    if (mutex == nullptr) {
        // 권한이 달라 열지 못해도(ERROR_ACCESS_DENIED) 누군가 실행 중이다
        return error == ERROR_ACCESS_DENIED ? InstanceMutex::AlreadyRunning : InstanceMutex::Failed;
    }
    *out = mutex;
    return InstanceMutex::Owned;
}

// 이미 실행 중인 SoundMirror의 창을 앞으로 띄운다. 그 프로그램이 창을 보였다고 답했을 때만 true.
// 앞선 실행이 막 시작돼 창이 아직 없을 수 있으므로 최대 3초 동안 찾아 본다.
// false: 창이 없거나, 응답이 없거나, 그 프로그램이 이미 끝내는 중이라 보이지 않았다고 답했다.
bool showExistingInstance() {
    HWND hwnd = nullptr;
    for (int i = 0; i < 30; ++i) {
        hwnd = FindWindowW(kMainClassName, nullptr);
        if (hwnd) break;
        Sleep(100);
    }
    if (!hwnd) return false;

    // 지금은 이 프로세스가 앞에 나올 권리를 가졌으므로, 그 권리를 기존 프로세스에 넘긴다
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != 0) AllowSetForegroundWindow(pid);

    // 기존 프로세스가 응답하지 않아도 여기서 멈추지 않도록 시간 제한을 둔다
    DWORD_PTR result = 0;
    const LRESULT sent =
        SendMessageTimeoutW(hwnd, kMsgShowWindow, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 5000, &result);
    return sent != 0 && result == kShowReplyShown;
}

// 앞선 실행이 끝나 뮤텍스를 놓을 때까지 kTakeoverRetryMs마다 다시 만들어 본다 (최대 kTakeoverWaitMs).
// Owned면 *out에 핸들. 시간이 다 되면 AlreadyRunning. 핸들은 createInstanceMutex가 정리하므로 새지 않는다.
InstanceMutex waitForPreviousInstance(HANDLE* out) {
    InstanceMutex result = InstanceMutex::AlreadyRunning;
    for (DWORD waited = 0; result == InstanceMutex::AlreadyRunning && waited < kTakeoverWaitMs;
         waited += kTakeoverRetryMs) {
        Sleep(kTakeoverRetryMs);
        result = createInstanceMutex(out);
    }
    return result;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    const sm::LaunchOptions opts = parseArguments();

    HANDLE mutex = nullptr;
    if (!opts.smokeTest) {
        InstanceMutex state = createInstanceMutex(&mutex);
        if (state == InstanceMutex::AlreadyRunning) {
            // 자동 실행(--tray)으로 겹쳐 뜬 경우에는 창을 띄우지 않고 조용히 끝낸다
            if (opts.startHidden) return 0;
            if (showExistingInstance()) return 0;
            // 앞선 실행이 창을 보이지 못했다: 막 끝내는 중이다 (종료 직후 다시 실행한 경우. 뮤텍스는 앞선 실행의
            // runApp이 끝나야 닫힌다). 그 실행이 끝나 뮤텍스가 사라지면 이어서 시작하고, 시간 안에 안 끝나면 그냥 끝낸다.
            state = waitForPreviousInstance(&mutex);
            if (state == InstanceMutex::AlreadyRunning) return 0;
        }
        // Failed: 뮤텍스를 만들지 못한 그 밖의 경우에는 중복 확인 없이 그냥 실행한다
    }

    const int exitCode = sm::runApp(instance, opts);

    // 뮤텍스는 프로그램이 끝날 때까지 쥐고 있는다
    if (mutex) CloseHandle(mutex);
    return exitCode;
}
