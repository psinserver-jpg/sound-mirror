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
#include "app/version.h"
#include "core/device_match.h"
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
// kMsgShowWindow의 답 (main.cpp와 같은 값): 창을 보였다 / 이미 끝내는 중이라 보이지 않았다
constexpr LONG_PTR kShowReplyShown = 1;
constexpr LONG_PTR kShowReplyClosing = 0;

// 타이머
constexpr UINT_PTR kTimerStatus = 1;     // 상태 표시 갱신
constexpr UINT_PTR kTimerDevices = 2;    // 장치 알림을 모아 목록을 한 번에 다시 채운다
constexpr UINT_PTR kTimerSmokeTest = 3;  // --smoke-test 끝내기
constexpr UINT kStatusIntervalMs = 300;
constexpr UINT kDevicesDelayMs = 200;
constexpr UINT kSmokeTestMs = 3000;
constexpr ULONGLONG kDefaultPollMs = 3000;                 // 기본 장치 이름 다시 확인 간격
constexpr ULONGLONG kNoticeGraceMs = 1000;                 // 폴링이 먼저 본 기본 장치 변경에 알림이 늦게 와도 되는 시간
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
constexpr wchar_t kTextStateRunningFormat[] = L"동작 중 · 지연 약 %.0fms · 끊김 %llu회";  // 지연은 ms 정수
// 엔진 SameDevice인데 원본이 '기본 장치 따라가기'일 때: 사용자가 고른 게 아니라 윈도우 출력이 바뀐 것이다
constexpr wchar_t kTextSameDeviceFollow[] =
    L"윈도우 소리 출력이 보낼 장치와 같아졌어요. 윈도우 소리 출력을 다른 장치로 바꾸면 자동으로 다시 시작해요.";
// 엔진 TargetMissing·SourceMissing인데 옮겨 꽂은 그 장치일 수 있는 같은 이름 장치가 연결돼 있을 때 (포트를 옮겨 ID가
// 바뀌었을 수 있는데 하나로 정하지 못해 자동으로 다시 연결하지 않은 경우. 쌍둥이를 세는지는 waitingText 참고)
constexpr wchar_t kTextSameNameElsewhere[] = L"같은 이름의 장치가 다른 곳에 연결돼 있어요. 목록에서 다시 골라 주세요.";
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
// 멈춘 채로 창을 닫을 때 (실행마다 한 번)
constexpr wchar_t kBalloonStoppedTitle[] = L"SoundMirror가 트레이에 있어요";
constexpr wchar_t kBalloonStoppedText[] = L"지금은 소리를 보내지 않아요. 아이콘을 두 번 눌러 창을 열고 시작을 누르세요.";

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
    bool tagged;  // 같은 목록에 이름이 같은 다른 장치가 있어 이름 뒤에 " [#xxxx]"를 붙인다
};

constexpr std::size_t kNoItem = static_cast<std::size_t>(-1);

// ---- 장치 이름 ----
// (이름 정규화와 옮겨 꽂은 장치 찾기는 core/device_match.h)

bool isHexDigit(wchar_t c) {
    return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
}

// 엔드포인트 ID 끝 GUID의 마지막 16진수 4글자 (소문자). 이름이 같은 장치를 화면에서 구별하는 데 쓴다.
// 예: "{0.0.0.00000000}.{4e2c0a6f-9e5b-4b8c-8d1f-2a7b3c9d0e1f}" -> "0e1f".
// 모양이 다르면 끝의 '}'(있으면)를 빼고 맨 끝에서 16진수를 4글자까지 모은다. 하나도 없으면 빈 문자열.
std::wstring idTag(const std::wstring& id) {
    std::size_t end = id.size();
    if (end > 0 && id[end - 1] == L'}') --end;
    std::size_t begin = end;
    while (begin > 0 && end - begin < 4 && isHexDigit(id[begin - 1])) --begin;
    std::wstring tag = id.substr(begin, end - begin);
    for (wchar_t& c : tag) {
        if (c >= L'A' && c <= L'F') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return tag;
}

// 화면에 보일 장치 이름. 이름이 비었으면 ID를 보인다. tagged면 뒤에 " [#xxxx]"를 붙인다.
std::wstring deviceLabel(const std::wstring& id, const std::wstring& name, bool tagged) {
    std::wstring label = name.empty() ? id : name;
    if (tagged && !name.empty()) {
        const std::wstring tag = idTag(id);
        if (!tag.empty()) label += L" [#" + tag + L"]";
    }
    return label;
}

// items의 장치 항목(연결된 장치, "(연결 안 됨)") 가운데 ID가 다르고 이름이 같은(대소문자 무시) 것이 있는지.
// 이름이 비면 ID가 보이므로 겹치지 않는다.
bool nameClashes(const std::vector<ComboItem>& items, const std::wstring& id, const std::wstring& name) {
    if (name.empty()) return false;
    for (const ComboItem& other : items) {
        if (other.kind != ItemKind::Device && other.kind != ItemKind::Missing) continue;
        if (equalsIgnoreCase(other.id, id)) continue;
        if (equalsIgnoreCase(other.name, name)) return true;
    }
    return false;
}

// 이름이 겹치는 장치 항목에만 " [#xxxx]" 표시를 정한다
void markNameClashes(std::vector<ComboItem>* items) {
    for (ComboItem& entry : *items) {
        const bool isDevice = entry.kind == ItemKind::Device || entry.kind == ItemKind::Missing;
        entry.tagged = isDevice && nameClashes(*items, entry.id, entry.name);
    }
}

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
    // settingsReadFailed: 시작할 때 설정 파일이 있는데 읽지 못했다 (첫 저장 전에 원본을 .bak로 보관한다)
    MainWindow(HINSTANCE instance, const LaunchOptions& opts, std::wstring iniPath, AppSettings settings,
               bool settingsReadFailed, HICON trayIcon)
        : instance_(instance),
          opts_(opts),
          iniPath_(std::move(iniPath)),
          settings_(std::move(settings)),
          trayIconHandle_(trayIcon),
          backupBeforeSave_(settingsReadFailed) {}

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
    std::wstring waitingText(const EngineStatus& st) const;
    void syncAutostartCheck();
    void showWindowFront();
    bool showForAnotherLaunch();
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
    bool noteDefaultDevice(const std::wstring& id);
    void checkNotifierAlive();
    std::wstring deviceName(const std::wstring& id) const;
    std::vector<NamedDevice> namedDevices() const;
    bool rememberDeviceNames();
    bool noteSelectionPeers(const std::vector<NamedDevice>& active);
    bool reconnectMovedDevices(const std::vector<NamedDevice>& active);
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
    bool backupUnreadSettings();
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
    bool backupBeforeSave_;  // 시작할 때 읽지 못한 설정 파일을 아직 .bak로 보관하지 않았다 (보관 전에는 저장하지 않는다)
    HWND hwnd_ = nullptr;

    MirrorEngine engine_;
    TrayIcon tray_;
    ComPtr<IMMDeviceEnumerator> enumerator_;
    DeviceNotifier* notifier_ = nullptr;  // unregister() 후 Release 해야 해서 직접 관리한다

    std::vector<RenderDeviceInfo> devices_;  // 마지막으로 읽은 활성 출력 장치 (device_match 함수에는 namedDevices()로 넘긴다)
    std::wstring defaultId_;
    std::wstring defaultName_;
    // 콤보 항목 데이터에는 이 벡터의 인덱스를 넣는다
    std::vector<ComboItem> sourceItems_;
    std::vector<ComboItem> targetItems_;

    UINT taskbarCreatedMsg_ = 0;
    bool filling_ = false;              // 콤보를 코드로 채우는 중 (선택 알림 무시)
    bool unsaved_ = false;              // 파일에 아직 쓰지 않은 설정이 있다 (볼륨을 끄는 중, 저장 실패·보류)
    bool devicesTimerPending_ = false;
    bool cleanedUp_ = false;
    bool saveFailLogged_ = false;
    bool enumeratorFailLogged_ = false;
    bool notifierFailLogged_ = false;
    bool stoppedHintShown_ = false;     // 이번 실행에서 '멈춤' 트레이 풍선을 이미 띄웠다 (설정에는 남기지 않는다)

    // 장치 알림이 살아 있는지 보는 데 쓴다 (noteDefaultDevice, checkNotifierAlive)
    // 다음에 기본 장치를 읽을 때 바뀌어 있어도 이상하지 않다: 그 사이 알림이 왔거나, 알림을 막 등록했거나,
    // 아직 한 번도 읽지 않았다. 읽을 때마다 끈다.
    bool defaultChangeExpected_ = true;
    bool noticeOverdue_ = false;  // 알림 없이 바뀐 기본 장치를 봐서 알림을 기다리는 중
    ULONGLONG noticeOverdueSince_ = 0;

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
            // 두 번째로 실행된 프로그램에 답한다. 끝내는 중이라는 답(0)을 받은 쪽은 이 프로그램이 끝나기를
            // 기다렸다가 새로 시작한다 (main.cpp). 창이 파괴된 뒤에는 기본 처리라 0이 간다.
            SetWindowLongPtrW(hwnd_, DWLP_MSGRESULT, showForAnotherLaunch() ? kShowReplyShown : kShowReplyClosing);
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
        unsaved_ = true;
        engine_.setVolume(static_cast<float>(pos) / 100.0f);
        updateVolumeLabel();
    }
    // 끄는 동안에는 매번 저장하지 않고 손을 뗄 때 한 번 저장한다
    if ((code == TB_ENDTRACK || code == TB_THUMBPOSITION) && unsaved_) saveNow();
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
    // 고정 원본을 직접 고르면 peers를 지금 목록으로 새로 잡는다 (전 장치의 peers는 이 장치와 상관없다): 고른 장치가
    // 연결돼 있으면 그 ID와 함께 연결된 같은 이름 장치(쌍둥이), 아니면 빈 목록(본 적 없음).
    // 기본 장치 따라가기는 다시 찾을 저장 장치가 없으므로 비운다.
    if (follow) {
        settings_.sourcePeers.clear();
    } else {
        settings_.sourcePeers = peersFromActive(namedDevices(), id);
    }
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
    // 직접 고른 장치는 peers를 지금 목록으로 새로 잡는다 (전 장치의 peers는 버린다): 연결돼 있으면 그 ID와 함께
    // 연결된 같은 이름 장치(쌍둥이), 아니면(비웠거나 연결 안 된 장치를 골랐다) 빈 목록(본 적 없음)
    settings_.targetPeers = peersFromActive(namedDevices(), id);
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
        checkNotifierAlive();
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
            // 지연은 ms 정수로 보인다 (초 소수 둘째 자리는 45ms 근처에서 0.04와 0.05를 오갔다)
            wchar_t buf[128] = {};
            if (std::swprintf(buf, std::size(buf), kTextStateRunningFormat, st.latencyMs,
                              static_cast<unsigned long long>(st.glitches)) < 0) {
                buf[0] = L'\0';
            }
            statusText = buf;
            tip = kTipRunning;
            break;
        }
        case EngineState::Waiting:
        case EngineState::Error:
            statusText = waitingText(st);
            tip = kTipWaiting;  // 트레이 툴팁에는 엔진 문구를 쓰지 않는다
            break;
    }
    setText(IDC_STATUS, statusText, &shownStatus_);
    setText(IDC_START, engine_.isActive() ? kTextStop : kTextStart, &shownButton_);
    tray_.setTip(tip);  // 같은 글이면 TrayIcon이 셸을 부르지 않는다
}

// 대기·오류 상태 줄. 기본은 엔진 문구이고, 엔진이 모르는 사정을 화면 쪽에서 알 때만 바꾼다.
std::wstring MainWindow::waitingText(const EngineStatus& st) const {
    // 원본이 '기본 장치 따라가기'면 같은 장치가 된 것은 사용자가 고른 탓이 아니라 윈도우 출력이 바뀐 탓이다
    if (st.code == EngineCode::SameDevice && settings_.followDefaultSource) return kTextSameDeviceFollow;
    // 저장된 장치가 없는데 이름이 같은 장치가 연결돼 있으면 다른 포트에 꽂아 ID가 바뀐 것일 수 있다.
    // (하나로 정할 수 있었으면 refreshDevices가 이미 그 장치로 바꿨다. 후보가 둘 이상이거나, 원본·대상과 겹치거나,
    //  저장된 장치를 연결된 채로 본 적이 없어(peers에 저장된 ID가 없어) 쌍둥이와 구별할 수 없어 바꾸지 않은 경우)
    // 저장된 장치와 같은 이름으로 함께 연결돼 있던 쌍둥이(peers)와 다른 칸에 직접 고른 장치는 옮겨 꽂은 그 장치일 수
    // 없으므로 빼고 센다. 본 적이 없으면 쌍둥이 기록을 믿을 수 없어 같은 이름 장치를 모두 센다 (sameNameDeviceElsewhere).
    if (st.code == EngineCode::TargetMissing &&
        sameNameDeviceElsewhere(namedDevices(), settings_.targetId, settings_.targetName,
                                settings_.followDefaultSource ? std::wstring() : settings_.sourceId,
                                settings_.targetPeers)) {
        return kTextSameNameElsewhere;
    }
    if (st.code == EngineCode::SourceMissing && !settings_.followDefaultSource &&
        sameNameDeviceElsewhere(namedDevices(), settings_.sourceId, settings_.sourceName, settings_.targetId,
                                settings_.sourcePeers)) {
        return kTextSameNameElsewhere;
    }
    return st.message.empty() ? engineCodeMessage(st.code, S_OK) : st.message;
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
    syncAutostartCheck();     // 숨어 있는 동안 바뀌었을 수 있다
    scheduleDeviceRefresh();  // 장치 목록도 새로 읽는다 (숨어 있는 동안 알림을 놓쳤을 수 있다)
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

// 두 번째로 실행된 프로그램이 창을 보여 달라고 할 때 (kMsgShowWindow). 보였으면 true.
// 정리를 시작한 뒤(종료 메뉴, 윈도우 종료)에는 보이지 않고 false: 그쪽이 이 프로그램이 끝나기를 기다리게 한다.
bool MainWindow::showForAnotherLaunch() {
    if (cleanedUp_) return false;
    showWindowFront();
    return true;
}

void MainWindow::hideToTray() {
    ShowWindow(hwnd_, SW_HIDE);
    if (engine_.isActive()) {
        // 소리를 보내는 중(연결을 기다리는 중 포함): '계속 동작 중' 안내는 처음 한 번만 (설정에 기억한다)
        if (!settings_.trayHintShown) {
            tray_.showBalloon(kBalloonTitle, kBalloonText);
            settings_.trayHintShown = true;
            saveNow();
        }
    } else if (!stoppedHintShown_) {
        // 멈춰 있으면 '계속 보내요'가 틀린 말이다. 소리를 보내지 않는다고 알린다.
        // trayHintShown은 그대로 두어 나중에 동작 중에 닫을 때 위 안내가 한 번 나오게 하고, 이 안내는 실행마다 한 번만.
        tray_.showBalloon(kBalloonStoppedTitle, kBalloonStoppedText);
        stoppedHintShown_ = true;
    }
    flushSettings();  // 휠처럼 끝 알림 없이 바꾼 볼륨이나 미뤄진 저장이 남아 있으면 저장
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
        defaultChangeExpected_ = true;  // 등록하기 전에 바뀐 것은 이 알림이 알려 주지 않는다
    }
}

void MainWindow::retryDeviceAccessIfDue() {
    if (notifier_) return;  // 다 갖췄다
    const ULONGLONG now = GetTickCount64();
    if (now - lastDeviceAccessTry_ < kDeviceAccessRetryMs) return;
    lastDeviceAccessTry_ = now;
    const bool hadEnumerator = static_cast<bool>(enumerator_);
    ensureDeviceAccess();
    if (notifier_) logLine(L"장치 변경 알림 등록됨");
    // 열거자나 알림을 새로 갖췄으면 그동안 놓친 변경이 있을 수 있다: 목록을 다시 읽고 엔진도 다시 판단하게 한다
    if (notifier_ || (!hadEnumerator && enumerator_)) {
        engine_.notifyDevicesChanged();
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
    // 알림이 살아 있다는 표시 (noteDefaultDevice, checkNotifierAlive가 본다)
    defaultChangeExpected_ = true;
    noticeOverdue_ = false;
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
    std::wstring readDefaultId;
    if (enumerator_) {
        devices_ = listActiveRenderDevices(enumerator_.get());
        readDefaultId = defaultRenderDeviceId(enumerator_.get());
    }
    noteDefaultDevice(readDefaultId);  // 창을 열 때 등 폴링보다 먼저 기본 장치 변경을 볼 수 있다
    defaultName_ = deviceName(defaultId_);
    lastDefaultPoll_ = GetTickCount64();
    logDevicesIfChanged();
    // 고른 장치의 이름·peers를 적고, 옮겨 꽂은 장치를 다시 연결한다. 설정이 여러 곳에서 바뀌어도 한 번만 저장한다.
    const std::vector<NamedDevice> active = namedDevices();
    bool changed = rememberDeviceNames();
    if (noteSelectionPeers(active)) changed = true;
    const bool reconnected = reconnectMovedDevices(active);
    if (changed || reconnected) saveNow();
    if (reconnected) restartEngineIfActive();  // 멈춰 있으면 설정만 바뀐다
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
    for (const RenderDeviceInfo& d : devices_) logLine(L"  - %ls [%ls]", d.name.c_str(), d.id.c_str());
}

// 기본 장치가 바뀌면 알림으로 목록 전체를 다시 채우지만, 알림이 늦거나 등록에 실패했거나 등록이 소리 없이
// 죽었을 때를 위해, 원본이 '기본 장치 따라가기'일 때는 몇 초마다 직접 확인한다.
// 바뀐 것을 보면 알림이 왔든 안 왔든 엔진을 깨우고(noteDefaultDevice) 목록을 다시 읽는다.
void MainWindow::pollDefaultDevice() {
    if (!settings_.followDefaultSource || !enumerator_) return;
    const ULONGLONG now = GetTickCount64();
    if (now - lastDefaultPoll_ < kDefaultPollMs) return;
    lastDefaultPoll_ = now;
    if (noteDefaultDevice(defaultRenderDeviceId(enumerator_.get()))) {
        defaultName_ = deviceName(defaultId_);
        scheduleDeviceRefresh();
    }
    updateDefaultItemText();
}

// 기본 장치 ID를 새로 읽었을 때 (refreshDevices, pollDefaultDevice). 바뀌었으면 defaultId_를 바꾸고 true.
// 누가 먼저 봤든 바뀌었으면 엔진을 깨운다 (같은 경로면 엔진이 그대로 둔다).
// 마지막으로 읽은 뒤 장치 변경 알림 없이 바뀌어 있으면 알림 등록이 죽었을 수 있다. 다만 알림 콜백이 조금
// 늦게 올 수도 있으므로 바로 죽었다고 보지 않고 kNoticeGraceMs 기다린다 (checkNotifierAlive).
bool MainWindow::noteDefaultDevice(const std::wstring& id) {
    const bool expected = defaultChangeExpected_;
    defaultChangeExpected_ = false;
    if (id == defaultId_) return false;
    defaultId_ = id;
    if (!expected && notifier_ && !noticeOverdue_) {
        noticeOverdue_ = true;
        noticeOverdueSince_ = GetTickCount64();
    }
    engine_.notifyDevicesChanged();
    return true;
}

// 알림 없이 바뀐 기본 장치를 본 뒤 kNoticeGraceMs가 지나도록 알림이 하나도 오지 않았으면
// (오디오 서비스가 다시 시작돼 등록이 풀린 경우 등) 기록하고 열거자부터 다시 만들어 다시 등록한다.
void MainWindow::checkNotifierAlive() {
    if (!noticeOverdue_) return;
    const ULONGLONG now = GetTickCount64();
    if (now - noticeOverdueSince_ < kNoticeGraceMs) return;
    noticeOverdue_ = false;
    if (!notifier_) return;  // 그사이 등록이 풀렸으면 retryDeviceAccessIfDue가 다시 만든다
    logLine(L"기본 장치가 바뀌었는데 장치 변경 알림이 %llu ms 안에 오지 않음: 장치 열거자와 알림을 다시 만듦",
            static_cast<unsigned long long>(kNoticeGraceMs));
    releaseNotifier();
    enumerator_.reset();
    lastDeviceAccessTry_ = now;  // 실패하면 retryDeviceAccessIfDue가 간격을 두고 다시 한다
    ensureDeviceAccess();
    if (notifier_) logLine(L"장치 변경 알림 다시 등록됨");
    // 새 열거자로 목록을 다시 읽고 엔진도 다시 판단하게 한다
    engine_.notifyDevicesChanged();
    scheduleDeviceRefresh();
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

// devices_를 device_match 함수에 넘길 모양으로 옮긴다
std::vector<NamedDevice> MainWindow::namedDevices() const {
    std::vector<NamedDevice> named;
    named.reserve(devices_.size());
    for (const RenderDeviceInfo& d : devices_) named.push_back({d.id, d.name});
    return named;
}

// 고른 장치가 연결돼 있으면 지금 이름을 설정에 적어 둔다 ("(연결 안 됨) 이름" 표시용).
// 바뀌었으면 true (저장은 부른 쪽이 한다).
bool MainWindow::rememberDeviceNames() {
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
    return changed;
}

// 고른 장치(대상은 늘, 원본은 고정일 때)의 peers를 지금 목록으로 고친다 (notePeers, core/device_match.h).
// 고른 장치가 연결돼 있으면 그 ID(본 적 있음)와 지금 함께 연결된 같은 이름 장치(쌍둥이)를 더한다. 쌍둥이는 나중에
// 고른 장치가 빠졌을 때 옮겨 꽂은 그 장치로 오인하지 않는다. 이름이 다른 장치는 더하지 않는다.
// 쌍둥이로 기록된 장치가 지금 다른 이름으로 연결돼 있으면(그 HDMI 출력에 다른 모니터 등) 빼는데, 고른 장치가 빠져
// 있으면 저장된 이름과 비교한다.
// 바뀌었으면 true (저장은 부른 쪽이 한다). rememberDeviceNames 뒤, reconnectMovedDevices 전에 부른다.
bool MainWindow::noteSelectionPeers(const std::vector<NamedDevice>& active) {
    bool changed = notePeers(&settings_.targetPeers, active, settings_.targetId, settings_.targetName);
    if (!settings_.followDefaultSource &&
        notePeers(&settings_.sourcePeers, active, settings_.sourceId, settings_.sourceName)) {
        changed = true;
    }
    return changed;
}

// 같은 장치를 다른 USB 포트나 그래픽카드의 다른 HDMI 출력에 꽂으면 엔드포인트 ID가 바뀌어, 저장된 ID로만
// 찾으면 다시는 자동으로 시작하지 않는다. 저장된 ID가 목록에 없을 때, 이름이 같고 쌍둥이로 기록되지 않은(peers에
// 없는) 장치가 하나뿐이면 그 장치로 바꾼다 (findMovedDevice).
// 쌍둥이(같은 모델 둘)는 저장된 장치와 같은 이름으로 함께 연결돼 있던 적이 있어 peers에 있으므로, 저장된 장치가
// 잠깐 빠져도 그 장치로 바꾸지 않는다. 이름이 다른 장치는 기록하지 않으므로, 그래픽카드의 다른 출력에 다른 모니터가
// 함께 연결돼 있었어도 나중에 그 출력으로 옮긴 장치를 찾는다. 저장된 장치를 연결된 채로 본 적이 없으면(peers에
// 저장된 ID가 없으면) 쌍둥이를 가릴 수 없어 바꾸지 않는다.
// 바꿨으면 true (저장과 엔진 다시 시작은 부른 쪽이 한다). noteSelectionPeers 뒤에 부른다.
// - 바꿀 때 notePeersAfterMove로 옛 ID를 peers에서 빼고 새 ID 기준으로 기록한다. 쌍둥이 기록은 그대로 둔다
//   (쌍둥이가 그 순간 빠져 있어도 잊지 않게). 옛 ID는 옮겨 꽂기 전의 같은 장치라 쌍둥이가 아니다: 장치를 원래
//   포트로 되돌리면 그 ID로 다시 찾아야 한다.
// - 되풀이하지 않는다: 바꾼 ID는 지금 연결된 장치라 다음 갱신에서는 목록에 있어 다시 찾지 않는다.
//   그 장치가 다시 빠지고 예전 장치가 돌아오면 그때 한 번 더 바뀔 뿐이다 (장치 변경마다 많아야 한 번).
// - 원본과 대상이 같아지지 않는다: 대상 후보는 지금 원본(고정 원본, 따라가기면 지금 기본 장치)이 아니어야 하고,
//   원본 후보는 (방금 바뀐 것을 포함한) 지금 대상이 아니어야 한다.
bool MainWindow::reconnectMovedDevices(const std::vector<NamedDevice>& active) {
    bool changed = false;

    const std::wstring sourceNow = settings_.followDefaultSource ? defaultId_ : settings_.sourceId;
    const int movedTarget =
        findMovedDevice(active, settings_.targetId, settings_.targetName, sourceNow, settings_.targetPeers);
    if (movedTarget >= 0) {
        const NamedDevice& found = active[static_cast<std::size_t>(movedTarget)];
        const std::wstring oldTargetId = settings_.targetId;
        logLine(L"보낼 장치의 ID가 바뀌어 이름이 같은 장치로 다시 연결: \"%ls\" [%ls] -> [%ls]", found.name.c_str(),
                oldTargetId.c_str(), found.id.c_str());
        settings_.targetId = found.id;
        settings_.targetName = found.name;
        notePeersAfterMove(&settings_.targetPeers, active, oldTargetId, settings_.targetId);
        changed = true;
    }
    if (!settings_.followDefaultSource) {
        const int movedSource =
            findMovedDevice(active, settings_.sourceId, settings_.sourceName, settings_.targetId, settings_.sourcePeers);
        if (movedSource >= 0) {
            const NamedDevice& found = active[static_cast<std::size_t>(movedSource)];
            const std::wstring oldSourceId = settings_.sourceId;
            logLine(L"원본 장치의 ID가 바뀌어 이름이 같은 장치로 다시 연결: \"%ls\" [%ls] -> [%ls]", found.name.c_str(),
                    oldSourceId.c_str(), found.id.c_str());
            settings_.sourceId = found.id;
            settings_.sourceName = found.name;
            notePeersAfterMove(&settings_.sourcePeers, active, oldSourceId, settings_.sourceId);
            changed = true;
        }
    }
    return changed;
}

void MainWindow::fillDeviceCombos() {
    // 원본: 0번은 항상 '윈도우 기본 출력 장치', 이어서 연결된 장치, 저장된 장치가 없으면 "(연결 안 됨)"
    sourceItems_.clear();
    sourceItems_.push_back({ItemKind::FollowDefault, std::wstring(), std::wstring(), false});
    for (const RenderDeviceInfo& d : devices_) sourceItems_.push_back({ItemKind::Device, d.id, d.name, false});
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
            sourceItems_.push_back({ItemKind::Missing, settings_.sourceId, settings_.sourceName, false});
            sourceSel = sourceItems_.size() - 1;
        }
    }
    markNameClashes(&sourceItems_);  // 0번 '(지금: …)'도 이 목록으로 정한다 (defaultItemText)
    fillCombo(IDC_SOURCE, sourceItems_, sourceSel);

    // 대상: 미선택이면 "(장치를 골라 주세요)", 이어서 연결된 장치, 저장된 장치가 없으면 "(연결 안 됨)"
    targetItems_.clear();
    if (settings_.targetId.empty()) {
        targetItems_.push_back({ItemKind::Placeholder, std::wstring(), std::wstring(), false});
    }
    for (const RenderDeviceInfo& d : devices_) targetItems_.push_back({ItemKind::Device, d.id, d.name, false});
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
            targetItems_.push_back({ItemKind::Missing, settings_.targetId, settings_.targetName, false});
            targetSel = targetItems_.size() - 1;
        }
    }
    markNameClashes(&targetItems_);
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
            return deviceLabel(entry.id, entry.name, entry.tagged);
        case ItemKind::Missing:
            return std::wstring(kTextMissingPrefix) + deviceLabel(entry.id, entry.name, entry.tagged);
        case ItemKind::Placeholder:
            return kTextTargetPlaceholder;
    }
    return std::wstring();
}

std::wstring MainWindow::defaultItemText() const {
    if (defaultId_.empty()) return kTextDefaultNone;
    // 원본 목록에 이름이 같은 다른 장치가 있으면 어느 장치가 기본인지 보이도록 같은 표시를 붙인다
    const bool tagged = nameClashes(sourceItems_, defaultId_, defaultName_);
    return std::wstring(kTextDefaultNowPrefix) + deviceLabel(defaultId_, defaultName_, tagged) + L")";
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

// 시작할 때 읽지 못한 설정 파일(loadSettings의 readFailed)을 처음 덮어쓰기 전에 SoundMirror.ini.bak로 복사해 둔다.
// .bak이 이미 있으면(전에 보관한 설정일 수 있다) 덮어쓰지 않고 SoundMirror.ini.YYYYMMDD-HHMMSS.bak(지금 시각)로 복사한다.
// 보관했거나 보관할 것이 없으면 true. 복사하지 못하면 false: 이번 저장은 건너뛰고 다음 저장 때 다시 해 본다.
// 한 번 보관한 뒤로는 평소처럼 저장한다.
bool MainWindow::backupUnreadSettings() {
    if (!backupBeforeSave_) return true;
    std::wstring backupPath = iniPath_ + L".bak";
    bool keptOldBackup = false;
    DWORD error = 0;
    bool copied = CopyFileW(iniPath_.c_str(), backupPath.c_str(), TRUE) != FALSE;  // TRUE: 있으면 덮어쓰지 않고 실패
    if (!copied) error = GetLastError();
    if (!copied && (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS)) {
        // 있던 .bak은 그대로 두고 시각을 붙인 이름으로 보관한다. 이것도 이미 있으면(같은 초) 다음 저장 때 다시 한다.
        keptOldBackup = true;
        SYSTEMTIME now{};
        GetLocalTime(&now);
        backupPath = timestampedBackupPath(iniPath_, now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
        copied = CopyFileW(iniPath_.c_str(), backupPath.c_str(), TRUE) != FALSE;
        if (!copied) error = GetLastError();
    }
    if (copied) {
        logLine(L"읽지 못했던 설정 파일을 덮어쓰기 전에 보관함: %ls%ls", backupPath.c_str(),
                keptOldBackup ? L" (이미 있던 .bak은 그대로 둠)" : L"");
        backupBeforeSave_ = false;
        return true;
    }
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
        // 그사이 원본이 없어졌다. 지킬 것이 없으니 평소처럼 저장한다 (계속 건너뛰면 영영 저장하지 못한다)
        logLine(L"읽지 못했던 설정 파일이 이제 없어 보관하지 않고 저장함: %ls", iniPath_.c_str());
        backupBeforeSave_ = false;
        return true;
    }
    logLine(L"설정 파일 보관 실패 (오류 %lu): %ls. 원본을 덮어쓰지 않도록 이번 저장은 건너뜀", error, backupPath.c_str());
    return false;
}

void MainWindow::saveNow() {
    if (opts_.smokeTest) return;  // --smoke-test는 설정을 저장하지 않는다
    if (!backupUnreadSettings()) {
        unsaved_ = true;  // 창을 숨길 때·끝낼 때(flushSettings)나 다음 저장 때 다시 해 본다
        return;
    }
    if (saveSettings(iniPath_, settings_)) {
        saveFailLogged_ = false;
        unsaved_ = false;  // 모아 둔 볼륨 등도 함께 저장됐다
    } else {
        if (!saveFailLogged_) logLine(L"설정 저장 실패: %ls", iniPath_.c_str());
        saveFailLogged_ = true;
        unsaved_ = true;
    }
}

void MainWindow::flushSettings() {
    // 볼륨을 휠 등으로 바꿔 끝 알림(TB_ENDTRACK) 없이 끝났거나, 앞선 저장이 실패·보류된 경우
    if (unsaved_) saveNow();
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
    logLine(L"SoundMirror " SM_VERSION_WSTR L" 시작%ls%ls (%ls)", opts.startHidden ? L" --tray" : L"",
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
        bool settingsReadFailed = false;  // 있는데 읽지 못했다: 첫 저장 전에 원본을 보관한다
        AppSettings settings = loadSettings(iniPath, &settingsReadFailed);
        // 고정 원본인데 ID가 비어 있으면 기본 장치 따라가기로 본다
        if (!settings.followDefaultSource && settings.sourceId.empty()) settings.followDefaultSource = true;
        settings.volumePercent = std::clamp(settings.volumePercent, 0, 100);

        MainWindow window(instance, opts, iniPath, std::move(settings), settingsReadFailed, smallIcon);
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
