// 메인 창(대화상자), 트레이 연동, 설정 저장, 메시지 루프
//
// 대화상자 프로시저 규칙 (DefDlgProcW가 호출한다):
// - 처리한 메시지는 TRUE, 기본 처리가 필요하면 FALSE를 돌려준다.
// - 결과값이 필요한 메시지(WM_QUERYENDSESSION 등)는 DWLP_MSGRESULT에 값을 넣고 TRUE를 돌려준다.
//   단 WM_INITDIALOG(포커스 여부)와 WM_CTLCOLORSTATIC(브러시)은 값을 직접 돌려준다.
#include "app/main_window.h"

#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <cstddef>
#include <cwchar>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "app/resource.h"
#include "app/tray_icon.h"
#include "core/latency.h"
#include "core/text_util.h"
#include "win/autostart.h"
#include "win/com_ptr.h"
#include "win/device_notifier.h"
#include "win/log.h"
#include "win/mirror_engine.h"
#include "win/paths.h"
#include "win/settings.h"
#include "win/wasapi_util.h"

namespace sm {
namespace {

constexpr wchar_t kMainClassName[] = L"SoundMirrorMainWnd";  // app.rc의 CLASS, main.cpp의 FindWindowW와 같다

// 창 메시지
constexpr UINT kMsgTray = WM_APP + 1;            // 트레이 아이콘 마우스 이벤트 (lParam = 마우스 메시지)
constexpr UINT kMsgDevicesChanged = WM_APP + 2;  // DeviceNotifier가 보낸다
constexpr UINT kMsgShowWindow = WM_APP + 3;      // 두 번째로 실행된 프로그램이 보낸다 (main.cpp와 같은 값)

// 타이머
constexpr UINT_PTR kTimerStatus = 1;     // 상태 표시 갱신
constexpr UINT_PTR kTimerDevices = 2;    // 장치 알림을 모아 목록을 한 번에 다시 채운다
constexpr UINT_PTR kTimerSmokeTest = 3;  // --smoke-test 끝내기
constexpr UINT kStatusIntervalMs = 300;
constexpr UINT kDevicesDelayMs = 200;
constexpr UINT kSmokeTestMs = 3000;
constexpr ULONGLONG kDefaultPollMs = 3000;                 // 기본 장치 이름 다시 확인 간격
constexpr ULONGLONG kDeviceAccessRetryMs = 5000;           // 장치 열거자·알림 등록 재시도 간격
constexpr ULONGLONG kSummaryLogMs = 10ULL * 60ULL * 1000ULL;  // 상태 요약 기록 간격

// ---- 화면 문구 (계획서 '화면 문구' 표 그대로) ----
constexpr wchar_t kTextTitle[] = L"SoundMirror - 소리 동시 출력";
constexpr wchar_t kTextSourceLabel[] = L"게임 소리가 나오는 장치 (원본)";
constexpr wchar_t kTextDefaultNowPrefix[] = L"윈도우 기본 출력 장치 (지금: ";  // + 장치 이름 + ")"
constexpr wchar_t kTextDefaultNone[] = L"윈도우 기본 출력 장치 (없음)";
constexpr wchar_t kTextTargetLabel[] = L"같이 소리를 보낼 장치 (캡쳐보드 등)";
constexpr wchar_t kTextTargetPlaceholder[] = L"(장치를 골라 주세요)";
constexpr wchar_t kTextMissingPrefix[] = L"(연결 안 됨) ";  // + 장치 이름
constexpr wchar_t kTextVolumeLabel[] = L"보내는 소리 크기";
constexpr wchar_t kTextVolumeFormat[] = L"%d%%";
constexpr wchar_t kTextLatencyLabel[] = L"지연 설정";
constexpr const wchar_t* kTextLatencyItems[] = {
    L"짧게 (약 0.03초)",      // LatencyMode::Low
    L"보통 (약 0.05초)",      // LatencyMode::Normal
    L"안정적으로 (약 0.1초)",  // LatencyMode::Stable
};
constexpr wchar_t kTextStart[] = L"시작";
constexpr wchar_t kTextStop[] = L"중지";
constexpr wchar_t kTextStateStopped[] = L"멈춤";
constexpr wchar_t kTextStateStarting[] = L"시작하는 중…";
constexpr wchar_t kTextStateRunningFormat[] = L"동작 중 · 지연 약 %.2f초 · 끊김 %llu회";
constexpr wchar_t kTextStartOnLaunch[] = L"프로그램을 켜면 바로 시작";
constexpr wchar_t kTextAutostart[] = L"윈도우 켤 때 자동 실행";
constexpr wchar_t kTextHint[] =
    L"윈도우 소리 출력은 이어폰으로 두고, '같이 소리를 보낼 장치'에서 캡쳐보드를 고르세요. "
    L"소리가 끊기면 지연 설정을 '안정적으로'로 바꿔 보세요.";
constexpr wchar_t kTipRunning[] = L"SoundMirror · 동작 중";
constexpr wchar_t kTipStopped[] = L"SoundMirror · 멈춤";
constexpr wchar_t kTipWaiting[] = L"SoundMirror · 대기 중";
constexpr wchar_t kMenuOpen[] = L"창 열기";
constexpr wchar_t kMenuOpenLog[] = L"기록 파일 열기";
constexpr wchar_t kMenuExit[] = L"종료";
constexpr wchar_t kBalloonTitle[] = L"SoundMirror가 계속 동작 중이에요";
constexpr wchar_t kBalloonText[] =
    L"창을 닫아도 여기서 계속 소리를 보내요. 끄려면 이 아이콘을 오른쪽 클릭하고 '종료'를 누르세요.";

// 콤보 항목 종류
enum class ItemKind {
    FollowDefault,  // 원본 0번: 윈도우 기본 출력 장치 따라가기
    Device,         // 지금 연결된 장치
    Missing,        // 저장된 장치가 지금 없음: "(연결 안 됨) 이름"
    Placeholder,    // 대상 미선택: "(장치를 골라 주세요)"
};

struct ComboItem {
    ItemKind kind;
    std::wstring id;
    std::wstring name;
};

constexpr std::size_t kNoItem = static_cast<std::size_t>(-1);

int latencyIndex(LatencyMode mode) {
    return std::clamp(static_cast<int>(mode), 0, static_cast<int>(std::size(kTextLatencyItems)) - 1);
}

const wchar_t* stateName(EngineState state) {
    switch (state) {
        case EngineState::Stopped: return L"멈춤";
        case EngineState::Starting: return L"시작 중";
        case EngineState::Running: return L"동작 중";
        case EngineState::Waiting: return L"대기";
        case EngineState::Error: return L"오류";
    }
    return L"?";
}

bool isHighContrast() {
    HIGHCONTRASTW hc{};
    hc.cbSize = static_cast<UINT>(sizeof(hc));
    if (!SystemParametersInfoW(SPI_GETHIGHCONTRAST, static_cast<UINT>(sizeof(hc)), &hc, 0)) return false;
    return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

HICON loadAppIcon(HINSTANCE instance, int cx, int cy) {
    // LR_SHARED 없이 불러 크기별로 따로 받는다. 다 쓰면 DestroyIcon 한다.
    return static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR));
}

// 시스템 대화상자 클래스(WC_DIALOG)를 바탕으로 "SoundMirrorMainWnd"를 등록한다.
// 대화상자에 고유 클래스 이름이 있어야 두 번째 실행이 FindWindowW로 창을 찾을 수 있다.
bool registerMainClass(HINSTANCE instance, HICON bigIcon, HICON smallIcon) {
    WNDCLASSEXW wc{};
    wc.cbSize = static_cast<UINT>(sizeof(wc));
    if (!GetClassInfoExW(nullptr, WC_DIALOG, &wc)) {
        logLine(L"대화상자 클래스 정보를 읽지 못함: %ls", hrText(HRESULT_FROM_WIN32(GetLastError())).c_str());
        return false;
    }
    wc.cbSize = static_cast<UINT>(sizeof(wc));
    wc.style &= ~static_cast<UINT>(CS_GLOBALCLASS);
    wc.lpfnWndProc = DefDlgProcW;
    wc.cbWndExtra = (std::max)(wc.cbWndExtra, static_cast<int>(DLGWINDOWEXTRA));
    wc.hInstance = instance;
    wc.hIcon = bigIcon;
    wc.hIconSm = smallIcon;
    wc.lpszMenuName = nullptr;
    wc.lpszClassName = kMainClassName;
    if (!RegisterClassExW(&wc)) {
        logLine(L"창 클래스 등록 실패: %ls", hrText(HRESULT_FROM_WIN32(GetLastError())).c_str());
        return false;
    }
    return true;
}

class MainWindow {
public:
    MainWindow(HINSTANCE instance, const LaunchOptions& opts, std::wstring iniPath, AppSettings settings,
               HICON trayIcon)
        : instance_(instance),
          opts_(opts),
          iniPath_(std::move(iniPath)),
          settings_(std::move(settings)),
          trayIconHandle_(trayIcon) {}

    ~MainWindow() {
        cleanup();
        if (hwnd_) {
            // 메시지 루프가 WM_DESTROY 없이 끝난 경우(GetMessageW 실패 등): 창이 이 객체를 더는 부르지 않게 끊고 없앤다
            SetWindowLongPtrW(hwnd_, DWLP_USER, 0);
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    // 대화상자를 숨긴 채로 만든다 (WM_INITDIALOG까지 끝난다)
    bool create() {
        return CreateDialogParamW(instance_, MAKEINTRESOURCEW(IDD_MAIN), nullptr, &MainWindow::dialogProc,
                                  reinterpret_cast<LPARAM>(this)) != nullptr;
    }

    // 처음 창을 보인다. 프로세스의 첫 ShowWindow라 바로가기의 '최소화' 같은 STARTUPINFO 값이 적용될 수 있다.
    void showInitial() {
        if (!hwnd_) return;
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
    }

    // 창이 파괴된 뒤에는 nullptr (메시지 루프의 IsDialogMessageW용)
    HWND hwnd() const { return hwnd_; }

private:
    static INT_PTR CALLBACK dialogProc(HWND dialog, UINT msg, WPARAM wParam, LPARAM lParam);
    INT_PTR handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    // ---- 메시지 처리 ----
    INT_PTR onInitDialog();
    void onCommand(int id, int code);
    void onVolumeScroll(int code);
    void onTimer(UINT_PTR id);
    void onTrayEvent(UINT mouseMsg);
    void onDevicesChanged();
    INT_PTR onCtlColorStatic(HDC dc, HWND control);
    void onDestroy();

    // ---- 화면 ----
    HWND item(int id) const { return GetDlgItem(hwnd_, id); }
    void setText(int id, const std::wstring& text, std::wstring* shown);
    void initTexts();
    void updateVolumeLabel();
    void updateStatus();
    void syncAutostartCheck();
    void showWindowFront();
    void hideToTray();
    void showTrayMenu();
    void openLogFile();

    // ---- 장치 목록 ----
    void ensureDeviceAccess();
    void retryDeviceAccessIfDue();
    void releaseNotifier();
    void scheduleDeviceRefresh();
    void refreshDevices();
    void logDevicesIfChanged();
    void pollDefaultDevice();
    std::wstring deviceName(const std::wstring& id) const;
    void rememberDeviceNames();
    void fillDeviceCombos();
    void fillCombo(int id, const std::vector<ComboItem>& items, std::size_t selected);
    std::wstring itemText(const ComboItem& entry) const;
    std::wstring defaultItemText() const;
    void updateDefaultItemText();
    void updateDroppedWidth(HWND combo);
    bool isDropped(int id) const;
    bool anyComboDropped() const;
    const ComboItem* selectedItem(int id, const std::vector<ComboItem>& items) const;
    void onComboChanged(int id, int code);
    void applySourceSelection();
    void applyTargetSelection();
    void applyLatencySelection();

    // ---- 엔진·설정 ----
    EngineConfig makeEngineConfig() const;
    void restartEngineIfActive();
    void toggleEngine();
    void onAutostartClicked();
    void saveNow();
    void flushSettings();
    void logSummaryIfDue();
    void cleanup();
    void shutdown();

    HINSTANCE instance_;
    LaunchOptions opts_;
    std::wstring iniPath_;
    AppSettings settings_;
    HICON trayIconHandle_;
    HWND hwnd_ = nullptr;

    MirrorEngine engine_;
    TrayIcon tray_;
    ComPtr<IMMDeviceEnumerator> enumerator_;
    DeviceNotifier* notifier_ = nullptr;  // unregister() 후 Release 해야 해서 직접 관리한다

    std::vector<RenderDeviceInfo> devices_;  // 마지막으로 읽은 활성 출력 장치
    std::wstring defaultId_;
    std::wstring defaultName_;
    // 콤보 항목 데이터에는 이 벡터의 인덱스를 넣는다
    std::vector<ComboItem> sourceItems_;
    std::vector<ComboItem> targetItems_;

    UINT taskbarCreatedMsg_ = 0;
    bool filling_ = false;              // 콤보를 코드로 채우는 중 (선택 알림 무시)
    bool volumeDirty_ = false;          // 볼륨을 바꿨지만 아직 저장 안 함
    bool devicesTimerPending_ = false;
    bool cleanedUp_ = false;
    bool saveFailLogged_ = false;
    bool enumeratorFailLogged_ = false;
    bool notifierFailLogged_ = false;

    // 같은 글을 다시 넣어 깜빡이지 않도록 마지막으로 보인 글을 기억한다
    std::wstring shownStatus_;
    std::wstring shownButton_;
    std::wstring shownDefaultItem_;
    std::wstring loggedDevices_;  // 마지막으로 기록한 장치 목록 (바뀔 때만 기록)

    ULONGLONG lastDefaultPoll_ = 0;
    ULONGLONG lastDeviceAccessTry_ = 0;
    ULONGLONG lastSummaryLog_ = 0;
};

INT_PTR CALLBACK MainWindow::dialogProc(HWND dialog, UINT msg, WPARAM wParam, LPARAM lParam) {
    MainWindow* self = nullptr;
    if (msg == WM_INITDIALOG) {
        self = reinterpret_cast<MainWindow*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = dialog;
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(dialog, DWLP_USER));
    }
    // WM_INITDIALOG 전에 오는 메시지(WM_SETFONT 등)와 파괴 뒤의 메시지는 기본 처리
    if (!self || !self->hwnd_) return FALSE;
    return self->handleMessage(msg, wParam, lParam);
}

INT_PTR MainWindow::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    // 탐색기가 다시 시작되면 트레이 아이콘을 다시 넣는다 (등록 메시지라 switch에 못 쓴다)
    if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
        tray_.readd();
        return TRUE;
    }

    switch (msg) {
        case WM_INITDIALOG:
            return onInitDialog();

        case WM_COMMAND:
            onCommand(LOWORD(wParam), HIWORD(wParam));
            return TRUE;

        case WM_HSCROLL:
            if (reinterpret_cast<HWND>(lParam) == item(IDC_VOLUME)) {
                onVolumeScroll(LOWORD(wParam));
                return TRUE;
            }
            return FALSE;

        case WM_TIMER:
            onTimer(static_cast<UINT_PTR>(wParam));
            return TRUE;

        case WM_CTLCOLORSTATIC:
            return onCtlColorStatic(reinterpret_cast<HDC>(wParam), reinterpret_cast<HWND>(lParam));

        case WM_DPICHANGED:
            // 확대 배율이 바뀌면 글꼴 크기가 달라지므로 펼침 목록 너비를 다시 잰다.
            // 크기 조정 자체는 대화상자 관리자에게 맡긴다 (FALSE).
            scheduleDeviceRefresh();
            return FALSE;

        case WM_CLOSE:
            // 닫기 단추·Alt+F4: 끝내지 않고 트레이로 숨긴다 (TRUE: 기본 처리인 IDCANCEL 보내기를 막는다)
            hideToTray();
            return TRUE;

        case WM_QUERYENDSESSION:
            SetWindowLongPtrW(hwnd_, DWLP_MSGRESULT, TRUE);
            return TRUE;

        case WM_ENDSESSION:
            if (wParam) {
                logLine(L"윈도우 종료(또는 다시 시작 관리자)로 끝냄");
                shutdown();
            }
            return TRUE;

        case WM_DESTROY:
            onDestroy();
            return FALSE;

        case kMsgTray:
            // 기본 버전(0) 알림이므로 lParam이 마우스 메시지다. 상위 비트는 쓰지 않는다.
            onTrayEvent(static_cast<UINT>(LOWORD(lParam)));
            return TRUE;

        case kMsgDevicesChanged:
            onDevicesChanged();
            return TRUE;

        case kMsgShowWindow:
            showWindowFront();
            return TRUE;

        default:
            return FALSE;
    }
}

// ---------------------------------------------------------------------------
// 시작

INT_PTR MainWindow::onInitDialog() {
    initTexts();

    // 볼륨 트랙바 0~100
    HWND volume = item(IDC_VOLUME);
    SendMessageW(volume, TBM_SETRANGEMIN, FALSE, 0);
    SendMessageW(volume, TBM_SETRANGEMAX, FALSE, 100);
    SendMessageW(volume, TBM_SETLINESIZE, 0, 1);
    SendMessageW(volume, TBM_SETPAGESIZE, 0, 10);
    SendMessageW(volume, TBM_SETPOS, TRUE, settings_.volumePercent);
    updateVolumeLabel();

    // 지연 설정
    HWND latency = item(IDC_LATENCY);
    for (const wchar_t* text : kTextLatencyItems) {
        SendMessageW(latency, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
    }
    SendMessageW(latency, CB_SETCURSEL, static_cast<WPARAM>(latencyIndex(settings_.latency)), 0);

    // 체크 상자. 자동 실행은 레지스트리의 실제 상태를 따른다
    CheckDlgButton(hwnd_, IDC_START_ON_LAUNCH, settings_.startOnLaunch ? BST_CHECKED : BST_UNCHECKED);
    syncAutostartCheck();

    // 장치 목록과 변경 알림
    lastDeviceAccessTry_ = GetTickCount64();
    ensureDeviceAccess();
    refreshDevices();

    // 트레이 아이콘. 관리자 권한으로 실행돼도 탐색기·두 번째 실행의 메시지를 받을 수 있게 허용한다
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");
    if (taskbarCreatedMsg_ != 0) ChangeWindowMessageFilterEx(hwnd_, taskbarCreatedMsg_, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(hwnd_, kMsgTray, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(hwnd_, kMsgShowWindow, MSGFLT_ALLOW, nullptr);
    if (!tray_.add(hwnd_, kMsgTray, trayIconHandle_, kTipStopped)) {
        logLine(L"트레이 아이콘 추가 실패 (작업 표시줄이 준비되면 다시 시도)");
    }

    // 타이머
    SetTimer(hwnd_, kTimerStatus, kStatusIntervalMs, nullptr);
    if (opts_.smokeTest) SetTimer(hwnd_, kTimerSmokeTest, kSmokeTestMs, nullptr);
    lastSummaryLog_ = GetTickCount64();

    logLine(L"설정: 원본 %ls, 대상 %ls, 볼륨 %d%%, 지연 %d, 바로 시작 %d",
            settings_.followDefaultSource ? L"(기본 장치 따라가기)" : settings_.sourceName.c_str(),
            settings_.targetId.empty() ? L"(없음)" : settings_.targetName.c_str(), settings_.volumePercent,
            latencyIndex(settings_.latency), settings_.startOnLaunch ? 1 : 0);

    // 엔진: --smoke-test는 시작하지 않는다
    if (!opts_.smokeTest && (settings_.startOnLaunch || opts_.startHidden) && !settings_.targetId.empty()) {
        logLine(L"켜자마자 시작");
        engine_.start(makeEngineConfig());
    }
    updateStatus();

    // TRUE: 시스템이 첫 컨트롤에 포커스를 준다. 트레이로 시작할 때는 숨은 창이 다른 프로그램의
    // 포커스를 가져가지 않도록 FALSE (창을 보일 때 대화상자 관리자가 포커스를 정한다).
    return opts_.startHidden ? FALSE : TRUE;
}

void MainWindow::initTexts() {
    SetWindowTextW(hwnd_, kTextTitle);
    SetDlgItemTextW(hwnd_, IDC_SOURCE_LABEL, kTextSourceLabel);
    SetDlgItemTextW(hwnd_, IDC_TARGET_LABEL, kTextTargetLabel);
    SetDlgItemTextW(hwnd_, IDC_VOLUME_LABEL, kTextVolumeLabel);
    SetDlgItemTextW(hwnd_, IDC_LATENCY_LABEL, kTextLatencyLabel);
    SetDlgItemTextW(hwnd_, IDC_START_ON_LAUNCH, kTextStartOnLaunch);
    SetDlgItemTextW(hwnd_, IDC_AUTOSTART, kTextAutostart);
    SetDlgItemTextW(hwnd_, IDC_HINT, kTextHint);
}

// ---------------------------------------------------------------------------
// 명령

void MainWindow::onCommand(int id, int code) {
    switch (id) {
        case IDC_SOURCE:
        case IDC_TARGET:
        case IDC_LATENCY:
            if (code == CBN_SELCHANGE || code == CBN_CLOSEUP) onComboChanged(id, code);
            break;

        case IDC_START:
            if (code == BN_CLICKED) toggleEngine();
            break;

        case IDC_START_ON_LAUNCH:
            if (code == BN_CLICKED) {
                settings_.startOnLaunch = IsDlgButtonChecked(hwnd_, IDC_START_ON_LAUNCH) == BST_CHECKED;
                saveNow();
            }
            break;

        case IDC_AUTOSTART:
            if (code == BN_CLICKED) onAutostartClicked();
            break;

        case IDCANCEL:  // Esc: 닫기와 같게 트레이로 숨긴다
            hideToTray();
            break;

        case IDOK:  // Enter: 무시 (기본 단추를 두지 않았다)
        default:
            break;
    }
}

void MainWindow::onVolumeScroll(int code) {
    const int pos =
        std::clamp(static_cast<int>(SendMessageW(item(IDC_VOLUME), TBM_GETPOS, 0, 0)), 0, 100);
    if (pos != settings_.volumePercent) {
        settings_.volumePercent = pos;
        volumeDirty_ = true;
        engine_.setVolume(static_cast<float>(pos) / 100.0f);
        updateVolumeLabel();
    }
    // 끄는 동안에는 매번 저장하지 않고 손을 뗄 때 한 번 저장한다
    if ((code == TB_ENDTRACK || code == TB_THUMBPOSITION) && volumeDirty_) saveNow();
}

void MainWindow::onAutostartClicked() {
    const bool want = IsDlgButtonChecked(hwnd_, IDC_AUTOSTART) == BST_CHECKED;
    if (setAutostart(want)) {
        logLine(L"자동 실행 %ls", want ? L"켬" : L"끔");
    } else {
        logLine(L"자동 실행 %ls 실패", want ? L"켜기" : L"끄기");
    }
    // 실패했으면 체크를 되돌린다. 성공했어도 실제 레지스트리 상태로 맞춘다
    syncAutostartCheck();
}

void MainWindow::toggleEngine() {
    if (engine_.isActive()) {
        logLine(L"사용자가 중지");
        engine_.stop();
    } else if (settings_.targetId.empty()) {
        // 보낼 장치가 없으면 시작하지 않는다. 상태 칸에 엔진 NoTarget 문구가 나온다 (updateStatus).
        // 트레이 메뉴에서 눌렀다면 창이 숨어 있으므로 창을 띄워 장치를 고르게 한다.
        logLine(L"보낼 장치가 없어 시작하지 않음");
        if (!IsWindowVisible(hwnd_)) showWindowFront();
    } else {
        logLine(L"사용자가 시작");
        engine_.start(makeEngineConfig());
    }
    updateStatus();
}

// ---------------------------------------------------------------------------
// 콤보 선택

void MainWindow::onComboChanged(int id, int code) {
    if (filling_) return;
    // 펼친 목록을 화살표로 훑을 때마다 엔진을 다시 시작하지 않도록, 펼쳐져 있으면 닫힐 때(CBN_CLOSEUP) 반영한다.
    // CBN_SELCHANGE와 CBN_CLOSEUP의 순서는 정해져 있지 않지만, 반영 함수는 바뀐 게 없으면 아무것도 하지 않는다.
    if (code == CBN_SELCHANGE && isDropped(id)) return;
    if (id == IDC_SOURCE) {
        applySourceSelection();
    } else if (id == IDC_TARGET) {
        applyTargetSelection();
    } else if (id == IDC_LATENCY) {
        applyLatencySelection();
    }
}

const ComboItem* MainWindow::selectedItem(int id, const std::vector<ComboItem>& items) const {
    HWND combo = item(id);
    const LRESULT sel = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    if (sel < 0) return nullptr;
    const LRESULT data = SendMessageW(combo, CB_GETITEMDATA, static_cast<WPARAM>(sel), 0);
    if (data < 0 || static_cast<std::size_t>(data) >= items.size()) return nullptr;
    return &items[static_cast<std::size_t>(data)];
}

void MainWindow::applySourceSelection() {
    const ComboItem* selected = selectedItem(IDC_SOURCE, sourceItems_);
    if (!selected) return;

    bool follow = settings_.followDefaultSource;
    std::wstring id = settings_.sourceId;
    std::wstring name = settings_.sourceName;
    switch (selected->kind) {
        case ItemKind::FollowDefault:
            follow = true;
            id.clear();
            name.clear();
            break;
        case ItemKind::Device:
            follow = false;
            id = selected->id;
            name = selected->name;
            break;
        case ItemKind::Missing:  // 저장된 (지금은 없는) 장치를 그대로 쓴다
            follow = false;
            id = selected->id;
            name = selected->name;
            break;
        case ItemKind::Placeholder:
            return;
    }
    if (follow == settings_.followDefaultSource && equalsIgnoreCase(id, settings_.sourceId)) return;

    settings_.followDefaultSource = follow;
    settings_.sourceId = id;
    settings_.sourceName = name;
    logLine(L"원본 바꿈: %ls", follow ? L"(기본 장치 따라가기)" : name.c_str());
    saveNow();
    restartEngineIfActive();
    scheduleDeviceRefresh();  // "(연결 안 됨)" 항목 정리
    updateStatus();
}

void MainWindow::applyTargetSelection() {
    const ComboItem* selected = selectedItem(IDC_TARGET, targetItems_);
    if (!selected) return;

    std::wstring id = settings_.targetId;
    std::wstring name = settings_.targetName;
    switch (selected->kind) {
        case ItemKind::Placeholder:
            id.clear();
            name.clear();
            break;
        case ItemKind::Device:
        case ItemKind::Missing:
            id = selected->id;
            name = selected->name;
            break;
        case ItemKind::FollowDefault:  // 대상 목록에는 없다
            return;
    }
    if (equalsIgnoreCase(id, settings_.targetId)) return;

    settings_.targetId = id;
    settings_.targetName = name;
    logLine(L"보낼 장치 바꿈: %ls", id.empty() ? L"(없음)" : name.c_str());
    saveNow();
    restartEngineIfActive();
    scheduleDeviceRefresh();  // "(장치를 골라 주세요)"·"(연결 안 됨)" 항목 정리
    updateStatus();
}

void MainWindow::applyLatencySelection() {
    const LRESULT sel = SendMessageW(item(IDC_LATENCY), CB_GETCURSEL, 0, 0);
    if (sel < 0 || sel >= static_cast<LRESULT>(std::size(kTextLatencyItems))) return;
    const LatencyMode mode = static_cast<LatencyMode>(static_cast<int>(sel));
    if (mode == settings_.latency) return;

    settings_.latency = mode;
    logLine(L"지연 설정 바꿈: %d", latencyIndex(mode));
    saveNow();
    restartEngineIfActive();
}

// ---------------------------------------------------------------------------
// 타이머·상태

void MainWindow::onTimer(UINT_PTR id) {
    if (id == kTimerStatus) {
        updateStatus();
        pollDefaultDevice();
        retryDeviceAccessIfDue();
        logSummaryIfDue();
    } else if (id == kTimerDevices) {
        // 사용자가 목록을 펼쳐 둔 동안에는 내용을 바꾸지 않는다 (타이머가 다음에 다시 온다)
        if (anyComboDropped()) return;
        KillTimer(hwnd_, kTimerDevices);
        devicesTimerPending_ = false;
        refreshDevices();
    } else if (id == kTimerSmokeTest) {
        KillTimer(hwnd_, kTimerSmokeTest);
        logLine(L"smoke-test ok");
        shutdown();
    }
}

void MainWindow::updateStatus() {
    const EngineStatus st = engine_.status();
    std::wstring statusText;
    const wchar_t* tip = kTipStopped;
    switch (st.state) {
        case EngineState::Stopped:
            // 보낼 장치를 아직 안 골랐으면 '멈춤' 대신 무엇을 해야 하는지 알려 준다
            statusText = settings_.targetId.empty() ? engineCodeMessage(EngineCode::NoTarget, S_OK)
                                                    : std::wstring(kTextStateStopped);
            tip = kTipStopped;
            break;
        case EngineState::Starting:
            statusText = kTextStateStarting;
            tip = kTipWaiting;
            break;
        case EngineState::Running: {
            wchar_t buf[128] = {};
            if (std::swprintf(buf, std::size(buf), kTextStateRunningFormat, st.latencyMs / 1000.0,
                              static_cast<unsigned long long>(st.glitches)) < 0) {
                buf[0] = L'\0';
            }
            statusText = buf;
            tip = kTipRunning;
            break;
        }
        case EngineState::Waiting:
        case EngineState::Error:
            statusText = st.message.empty() ? engineCodeMessage(st.code, S_OK) : st.message;
            tip = kTipWaiting;
            break;
    }
    setText(IDC_STATUS, statusText, &shownStatus_);
    setText(IDC_START, engine_.isActive() ? kTextStop : kTextStart, &shownButton_);
    tray_.setTip(tip);  // 같은 글이면 TrayIcon이 셸을 부르지 않는다
}

void MainWindow::setText(int id, const std::wstring& text, std::wstring* shown) {
    if (*shown == text) return;
    SetDlgItemTextW(hwnd_, id, text.c_str());
    *shown = text;
}

void MainWindow::updateVolumeLabel() {
    wchar_t buf[16] = {};
    if (std::swprintf(buf, std::size(buf), kTextVolumeFormat, settings_.volumePercent) < 0) buf[0] = L'\0';
    SetDlgItemTextW(hwnd_, IDC_VOLUME_VALUE, buf);
}

void MainWindow::syncAutostartCheck() {
    CheckDlgButton(hwnd_, IDC_AUTOSTART, isAutostartEnabled() ? BST_CHECKED : BST_UNCHECKED);
}

void MainWindow::logSummaryIfDue() {
    const ULONGLONG now = GetTickCount64();
    if (now - lastSummaryLog_ < kSummaryLogMs) return;
    lastSummaryLog_ = now;
    const EngineStatus st = engine_.status();
    logLine(L"상태 요약: %ls, 원본 %ls, 대상 %ls, 지연 %.1fms, 끊김 %llu회, 클럭 차이 %.1fppm%ls%ls",
            stateName(st.state), st.sourceName.c_str(), st.targetName.c_str(), st.latencyMs,
            static_cast<unsigned long long>(st.glitches), st.driftPpm, st.message.empty() ? L"" : L", ",
            st.message.c_str());
}

INT_PTR MainWindow::onCtlColorStatic(HDC dc, HWND control) {
    // 안내 문구만 회색으로. 고대비 모드에서는 시스템 색을 그대로 쓴다
    if (control != item(IDC_HINT) || isHighContrast()) return FALSE;
    SetTextColor(dc, GetSysColor(COLOR_GRAYTEXT));
    SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
    return reinterpret_cast<INT_PTR>(GetSysColorBrush(COLOR_BTNFACE));
}

// ---------------------------------------------------------------------------
// 창 보이기·숨기기·트레이

void MainWindow::showWindowFront() {
    if (!hwnd_) return;
    syncAutostartCheck();  // 숨어 있는 동안 바뀌었을 수 있다
    ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
    // 프로세스의 첫 ShowWindow는 STARTUPINFO 값(예: 최소화)으로 바뀔 수 있으므로 결과를 보고 한 번 더 맞춘다
    if (!IsWindowVisible(hwnd_)) ShowWindow(hwnd_, SW_SHOW);
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    SetForegroundWindow(hwnd_);
    // 트레이로 시작했으면(WM_INITDIALOG가 FALSE) 아직 어느 컨트롤에도 포커스가 없다. 첫 컨트롤로 옮긴다
    HWND focus = GetFocus();
    if (!focus || !IsChild(hwnd_, focus)) {
        HWND first = GetNextDlgTabItem(hwnd_, nullptr, FALSE);
        if (first) SendMessageW(hwnd_, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(first), TRUE);
    }
}

void MainWindow::hideToTray() {
    ShowWindow(hwnd_, SW_HIDE);
    if (!settings_.trayHintShown) {
        tray_.showBalloon(kBalloonTitle, kBalloonText);
        settings_.trayHintShown = true;
        saveNow();
    }
    flushSettings();  // 휠처럼 끝 알림 없이 바꾼 볼륨이 남아 있으면 저장
}

void MainWindow::onTrayEvent(UINT mouseMsg) {
    switch (mouseMsg) {
        case WM_LBUTTONDBLCLK:
            showWindowFront();
            break;
        case WM_RBUTTONUP:
            showTrayMenu();
            break;
        default:
            break;
    }
}

void MainWindow::showTrayMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, IDM_TRAY_OPEN, kMenuOpen);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_TOGGLE, engine_.isActive() ? kTextStop : kTextStart);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_LOG, kMenuOpenLog);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, kMenuExit);
    SetMenuDefaultItem(menu, IDM_TRAY_OPEN, FALSE);

    POINT pt{};
    GetCursorPos(&pt);
    // 메뉴 밖을 누르면 메뉴가 닫히도록 먼저 창을 앞으로 (숨은 창이어도 필요하다)
    SetForegroundWindow(hwnd_);
    UINT flags = TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY | TPM_BOTTOMALIGN;
    flags |= GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
    const UINT cmd = static_cast<UINT>(TrackPopupMenuEx(menu, flags, pt.x, pt.y, hwnd_, nullptr));
    // 다음 번에도 메뉴가 바로 뜨고 닫히도록 아무 메시지나 하나 보낸다
    if (hwnd_) PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (!hwnd_) return;  // 메뉴가 떠 있는 동안 창이 파괴됐다 (윈도우 종료 등)

    switch (cmd) {
        case IDM_TRAY_OPEN:
            showWindowFront();
            break;
        case IDM_TRAY_TOGGLE:
            toggleEngine();
            break;
        case IDM_TRAY_LOG:
            openLogFile();
            break;
        case IDM_TRAY_EXIT:
            logLine(L"사용자가 종료");
            shutdown();
            break;
        default:
            break;  // 0: 취소
    }
}

void MainWindow::openLogFile() {
    const std::wstring& path = logFilePath();
    if (!path.empty()) {
        const HINSTANCE r = ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(r) > 32) return;
    }
    // 파일을 못 열면 폴더라도 연다
    const std::wstring dir = dataDirectory();
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(r) <= 32) logLine(L"기록 파일을 열지 못함: %ls", path.c_str());
}

// ---------------------------------------------------------------------------
// 장치 목록

void MainWindow::ensureDeviceAccess() {
    if (!enumerator_) {
        const HRESULT hr = createDeviceEnumerator(enumerator_.put());
        if (FAILED(hr)) {
            enumerator_.reset();
            if (!enumeratorFailLogged_) logLine(L"장치 열거자 만들기 실패: %ls", hrText(hr).c_str());
            enumeratorFailLogged_ = true;
            return;
        }
        enumeratorFailLogged_ = false;
    }
    if (!notifier_) {
        DeviceNotifier* notifier = nullptr;
        const HRESULT hr = DeviceNotifier::create(enumerator_.get(), hwnd_, kMsgDevicesChanged, &notifier);
        if (FAILED(hr) || !notifier) {
            if (!notifierFailLogged_) logLine(L"장치 변경 알림 등록 실패: %ls", hrText(hr).c_str());
            notifierFailLogged_ = true;
            return;
        }
        notifier_ = notifier;
        notifierFailLogged_ = false;
    }
}

void MainWindow::retryDeviceAccessIfDue() {
    if (notifier_) return;  // 다 갖췄다
    const ULONGLONG now = GetTickCount64();
    if (now - lastDeviceAccessTry_ < kDeviceAccessRetryMs) return;
    lastDeviceAccessTry_ = now;
    ensureDeviceAccess();
    if (notifier_) {
        logLine(L"장치 변경 알림 등록됨");
        scheduleDeviceRefresh();
    }
}

void MainWindow::releaseNotifier() {
    if (!notifier_) return;
    notifier_->unregister();
    notifier_->Release();
    notifier_ = nullptr;
}

void MainWindow::onDevicesChanged() {
    // 엔진은 바로 깨워 경로를 다시 판단하게 하고(멈춰 있으면 엔진이 무시한다), 목록은 알림을 모아 한 번에 갱신한다
    engine_.notifyDevicesChanged();
    scheduleDeviceRefresh();
}

void MainWindow::scheduleDeviceRefresh() {
    if (devicesTimerPending_ || !hwnd_) return;
    if (SetTimer(hwnd_, kTimerDevices, kDevicesDelayMs, nullptr) != 0) {
        devicesTimerPending_ = true;
    } else {
        refreshDevices();
    }
}

void MainWindow::refreshDevices() {
    devices_.clear();
    defaultId_.clear();
    if (enumerator_) {
        devices_ = listActiveRenderDevices(enumerator_.get());
        defaultId_ = defaultRenderDeviceId(enumerator_.get());
    }
    defaultName_ = deviceName(defaultId_);
    lastDefaultPoll_ = GetTickCount64();
    logDevicesIfChanged();
    rememberDeviceNames();
    fillDeviceCombos();
}

// 진단용: 장치 목록이나 기본 장치가 바뀌었을 때만 기록한다
void MainWindow::logDevicesIfChanged() {
    std::wstring signature = defaultId_;
    for (const RenderDeviceInfo& d : devices_) signature += L"|" + d.id + L"=" + d.name;
    if (signature == loggedDevices_) return;
    loggedDevices_ = signature;
    logLine(L"출력 장치 %u개, 기본 장치: %ls", static_cast<unsigned>(devices_.size()),
            defaultName_.empty() ? L"(없음)" : defaultName_.c_str());
    for (const RenderDeviceInfo& d : devices_) logLine(L"  - %ls", d.name.c_str());
}

// 기본 장치가 바뀌면 알림으로 목록 전체를 다시 채우지만, 알림이 늦거나 등록에 실패했을 때를 위해
// 원본이 '기본 장치 따라가기'일 때는 몇 초마다 직접 확인해 0번 항목의 '(지금: …)'을 맞춘다.
void MainWindow::pollDefaultDevice() {
    if (!settings_.followDefaultSource || !enumerator_) return;
    const ULONGLONG now = GetTickCount64();
    if (now - lastDefaultPoll_ < kDefaultPollMs) return;
    lastDefaultPoll_ = now;
    const std::wstring id = defaultRenderDeviceId(enumerator_.get());
    if (id != defaultId_) {
        defaultId_ = id;
        defaultName_ = deviceName(id);
        // 알림 등록에 실패한 상태면 엔진도 여기서 깨운다 (등록돼 있으면 알림이 따로 온다)
        if (!notifier_) engine_.notifyDevicesChanged();
    }
    updateDefaultItemText();
}

std::wstring MainWindow::deviceName(const std::wstring& id) const {
    if (id.empty()) return std::wstring();
    for (const RenderDeviceInfo& d : devices_) {
        if (equalsIgnoreCase(d.id, id)) return d.name;
    }
    // 목록을 읽은 뒤 새로 생긴 장치일 수 있다
    if (enumerator_) {
        ComPtr<IMMDevice> device;
        if (SUCCEEDED(getDeviceById(enumerator_.get(), id, device.put())) && device) {
            return deviceFriendlyName(device.get());
        }
    }
    return std::wstring();
}

// 고른 장치가 연결돼 있으면 지금 이름을 설정에 적어 둔다 ("(연결 안 됨) 이름" 표시용)
void MainWindow::rememberDeviceNames() {
    bool changed = false;
    auto update = [this, &changed](const std::wstring& id, std::wstring* name) {
        if (id.empty()) return;
        for (const RenderDeviceInfo& d : devices_) {
            if (equalsIgnoreCase(d.id, id)) {
                if (!d.name.empty() && d.name != *name) {
                    *name = d.name;
                    changed = true;
                }
                return;
            }
        }
    };
    if (!settings_.followDefaultSource) update(settings_.sourceId, &settings_.sourceName);
    update(settings_.targetId, &settings_.targetName);
    if (changed) saveNow();
}

void MainWindow::fillDeviceCombos() {
    // 원본: 0번은 항상 '윈도우 기본 출력 장치', 이어서 연결된 장치, 저장된 장치가 없으면 "(연결 안 됨)"
    sourceItems_.clear();
    sourceItems_.push_back({ItemKind::FollowDefault, std::wstring(), std::wstring()});
    for (const RenderDeviceInfo& d : devices_) sourceItems_.push_back({ItemKind::Device, d.id, d.name});
    std::size_t sourceSel = 0;
    if (!settings_.followDefaultSource) {
        sourceSel = kNoItem;
        for (std::size_t i = 0; i < sourceItems_.size(); ++i) {
            if (sourceItems_[i].kind == ItemKind::Device && equalsIgnoreCase(sourceItems_[i].id, settings_.sourceId)) {
                sourceSel = i;
                break;
            }
        }
        if (sourceSel == kNoItem) {
            sourceItems_.push_back({ItemKind::Missing, settings_.sourceId, settings_.sourceName});
            sourceSel = sourceItems_.size() - 1;
        }
    }
    fillCombo(IDC_SOURCE, sourceItems_, sourceSel);

    // 대상: 미선택이면 "(장치를 골라 주세요)", 이어서 연결된 장치, 저장된 장치가 없으면 "(연결 안 됨)"
    targetItems_.clear();
    if (settings_.targetId.empty()) {
        targetItems_.push_back({ItemKind::Placeholder, std::wstring(), std::wstring()});
    }
    for (const RenderDeviceInfo& d : devices_) targetItems_.push_back({ItemKind::Device, d.id, d.name});
    std::size_t targetSel = 0;
    if (!settings_.targetId.empty()) {
        targetSel = kNoItem;
        for (std::size_t i = 0; i < targetItems_.size(); ++i) {
            if (targetItems_[i].kind == ItemKind::Device && equalsIgnoreCase(targetItems_[i].id, settings_.targetId)) {
                targetSel = i;
                break;
            }
        }
        if (targetSel == kNoItem) {
            targetItems_.push_back({ItemKind::Missing, settings_.targetId, settings_.targetName});
            targetSel = targetItems_.size() - 1;
        }
    }
    fillCombo(IDC_TARGET, targetItems_, targetSel);
}

void MainWindow::fillCombo(int id, const std::vector<ComboItem>& items, std::size_t selected) {
    HWND combo = item(id);
    filling_ = true;
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    LRESULT selectedIndex = -1;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const std::wstring text = itemText(items[i]);
        const LRESULT index = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        if (index < 0) continue;  // CB_ERR, CB_ERRSPACE
        SendMessageW(combo, CB_SETITEMDATA, static_cast<WPARAM>(index), static_cast<LPARAM>(i));
        if (i == selected) selectedIndex = index;
    }
    SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(selectedIndex), 0);
    filling_ = false;
    if (id == IDC_SOURCE) shownDefaultItem_ = defaultItemText();
    updateDroppedWidth(combo);
}

std::wstring MainWindow::itemText(const ComboItem& entry) const {
    switch (entry.kind) {
        case ItemKind::FollowDefault:
            return defaultItemText();
        case ItemKind::Device:
            return entry.name.empty() ? entry.id : entry.name;
        case ItemKind::Missing:
            return std::wstring(kTextMissingPrefix) + (entry.name.empty() ? entry.id : entry.name);
        case ItemKind::Placeholder:
            return kTextTargetPlaceholder;
    }
    return std::wstring();
}

std::wstring MainWindow::defaultItemText() const {
    if (defaultId_.empty()) return kTextDefaultNone;
    return std::wstring(kTextDefaultNowPrefix) + (defaultName_.empty() ? defaultId_ : defaultName_) + L")";
}

// 원본 0번 항목의 글만 바꾼다 (목록 전체를 다시 채우지 않는다)
void MainWindow::updateDefaultItemText() {
    const std::wstring text = defaultItemText();
    if (text == shownDefaultItem_) return;
    if (sourceItems_.empty() || sourceItems_[0].kind != ItemKind::FollowDefault) return;
    if (isDropped(IDC_SOURCE)) return;  // 펼쳐져 있으면 다음 번에

    HWND combo = item(IDC_SOURCE);
    const LRESULT cur = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    filling_ = true;
    SendMessageW(combo, CB_DELETESTRING, 0, 0);
    const LRESULT index = SendMessageW(combo, CB_INSERTSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
    if (index >= 0) SendMessageW(combo, CB_SETITEMDATA, static_cast<WPARAM>(index), 0);
    SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(cur), 0);
    filling_ = false;
    shownDefaultItem_ = text;
    updateDroppedWidth(combo);
}

// 장치 이름이 길면 펼친 목록을 넓혀 끝까지 보이게 한다 (화면 너비까지)
void MainWindow::updateDroppedWidth(HWND combo) {
    HDC dc = GetDC(combo);
    if (!dc) return;
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(combo, WM_GETFONT, 0, 0));
    HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;
    int widest = 0;
    const LRESULT count = SendMessageW(combo, CB_GETCOUNT, 0, 0);
    std::wstring text;
    for (LRESULT i = 0; i < count; ++i) {
        const LRESULT len = SendMessageW(combo, CB_GETLBTEXTLEN, static_cast<WPARAM>(i), 0);
        if (len <= 0) continue;
        text.assign(static_cast<std::size_t>(len) + 1, L'\0');
        SendMessageW(combo, CB_GETLBTEXT, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&text[0]));
        SIZE size{};
        if (GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(len), &size)) {
            widest = (std::max)(widest, static_cast<int>(size.cx));
        }
    }
    if (oldFont) SelectObject(dc, oldFont);
    ReleaseDC(combo, dc);

    RECT rc{};
    GetWindowRect(combo, &rc);
    const int comboWidth = static_cast<int>(rc.right - rc.left);
    int want = widest + 2 * GetSystemMetrics(SM_CXVSCROLL) + 4 * GetSystemMetrics(SM_CXEDGE);
    MONITORINFO mi{};
    mi.cbSize = static_cast<DWORD>(sizeof(mi));
    if (GetMonitorInfoW(MonitorFromWindow(combo, MONITOR_DEFAULTTONEAREST), &mi)) {
        want = (std::min)(want, static_cast<int>(mi.rcWork.right - mi.rcWork.left));
    }
    SendMessageW(combo, CB_SETDROPPEDWIDTH, static_cast<WPARAM>((std::max)(want, comboWidth)), 0);
}

bool MainWindow::isDropped(int id) const {
    return SendMessageW(item(id), CB_GETDROPPEDSTATE, 0, 0) != 0;
}

bool MainWindow::anyComboDropped() const {
    return isDropped(IDC_SOURCE) || isDropped(IDC_TARGET) || isDropped(IDC_LATENCY);
}

// ---------------------------------------------------------------------------
// 엔진·설정

EngineConfig MainWindow::makeEngineConfig() const {
    EngineConfig cfg;
    cfg.followDefaultSource = settings_.followDefaultSource;
    cfg.sourceId = settings_.sourceId;
    cfg.targetId = settings_.targetId;
    cfg.volume = static_cast<float>(settings_.volumePercent) / 100.0f;
    cfg.latency = settings_.latency;
    return cfg;
}

void MainWindow::restartEngineIfActive() {
    if (engine_.isActive()) engine_.start(makeEngineConfig());  // start()가 멈춘 뒤 새 설정으로 다시 시작한다
}

void MainWindow::saveNow() {
    if (opts_.smokeTest) return;  // --smoke-test는 설정을 저장하지 않는다
    if (saveSettings(iniPath_, settings_)) {
        saveFailLogged_ = false;
        volumeDirty_ = false;  // 볼륨도 함께 저장됐다
    } else {
        if (!saveFailLogged_) logLine(L"설정 저장 실패: %ls", iniPath_.c_str());
        saveFailLogged_ = true;
    }
}

void MainWindow::flushSettings() {
    // 볼륨을 휠 등으로 바꿔 끝 알림(TB_ENDTRACK) 없이 끝난 경우
    if (volumeDirty_) saveNow();
}

// 끝낼 때 정리. 순서: 엔진 멈춤 -> 장치 알림 해제 -> 트레이 아이콘 제거 -> 기록 파일 닫기.
// 여러 번 불러도 한 번만 한다.
void MainWindow::cleanup() {
    if (cleanedUp_) return;
    cleanedUp_ = true;
    if (hwnd_) {
        KillTimer(hwnd_, kTimerStatus);
        KillTimer(hwnd_, kTimerDevices);
        KillTimer(hwnd_, kTimerSmokeTest);
    }
    devicesTimerPending_ = false;
    engine_.stop();
    releaseNotifier();
    tray_.remove();
    flushSettings();
    logLine(L"끝냄");
    logClose();
}

// 종료 메뉴·윈도우 종료·smoke-test 끝: 정리한 뒤 창을 없앤다 (WM_DESTROY에서 PostQuitMessage)
void MainWindow::shutdown() {
    cleanup();
    if (hwnd_) DestroyWindow(hwnd_);
}

void MainWindow::onDestroy() {
    cleanup();  // 다른 경로로 파괴돼도 정리한다 (이미 했으면 넘어간다)
    hwnd_ = nullptr;
    PostQuitMessage(0);
}

int runMessageLoop(const MainWindow& window) {
    MSG msg{};
    for (;;) {
        const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
        if (got == 0) return static_cast<int>(msg.wParam);  // WM_QUIT
        if (got == -1) return 1;
        // Tab·Esc·Enter 같은 대화상자 키 처리. 창이 파괴된 뒤에는 건너뛴다
        HWND dlg = window.hwnd();
        if (dlg && IsDialogMessageW(dlg, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

}  // namespace

int runApp(HINSTANCE instance, const LaunchOptions& opts) {
    // 기록 파일을 먼저 열어 아래 단계의 실패도 남긴다
    const std::wstring dataDir = dataDirectory();
    logOpen(dataDir + L"\\SoundMirror-log.txt");
    logLine(L"SoundMirror 1.0.0 시작%ls%ls (%ls)", opts.startHidden ? L" --tray" : L"",
            opts.smokeTest ? L" --smoke-test" : L"", dataDir.c_str());

    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hrCom)) {
        logLine(L"COM 초기화 실패: %ls", hrText(hrCom).c_str());
        logClose();
        return 1;
    }

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = static_cast<DWORD>(sizeof(icc));
    icc.dwICC = ICC_STANDARD_CLASSES | ICC_BAR_CLASSES;
    if (!InitCommonControlsEx(&icc)) logLine(L"공용 컨트롤 초기화 실패");

    HICON bigIcon = loadAppIcon(instance, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
    HICON smallIcon = loadAppIcon(instance, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));

    int exitCode = 1;
    bool logClosedByWindow = false;
    if (registerMainClass(instance, bigIcon, smallIcon)) {
        const std::wstring iniPath = dataDir + L"\\SoundMirror.ini";
        AppSettings settings = loadSettings(iniPath);
        // 고정 원본인데 ID가 비어 있으면 기본 장치 따라가기로 본다
        if (!settings.followDefaultSource && settings.sourceId.empty()) settings.followDefaultSource = true;
        settings.volumePercent = std::clamp(settings.volumePercent, 0, 100);

        MainWindow window(instance, opts, iniPath, std::move(settings), smallIcon);
        if (window.create()) {
            if (!opts.startHidden) window.showInitial();
            exitCode = runMessageLoop(window);
        } else {
            logLine(L"창 만들기 실패: %ls", hrText(HRESULT_FROM_WIN32(GetLastError())).c_str());
            exitCode = 1;
        }
        // window가 사라지면서 엔진·장치 알림·트레이를 정리하고 기록 파일을 닫는다 (이미 했으면 넘어간다)
        logClosedByWindow = true;
    }
    UnregisterClassW(kMainClassName, instance);
    if (smallIcon) DestroyIcon(smallIcon);
    if (bigIcon) DestroyIcon(bigIcon);
    CoUninitialize();
    if (!logClosedByWindow) logClose();
    return exitCode;
}

}  // namespace sm
