# SoundMirror 구현 계획

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 설치 없이 실행되는 `SoundMirror.exe`를 만든다. 윈도우 출력 장치 하나(원본)의 소리를 다른 출력 장치(대상)로 실시간 복사하고, 화면은 한국어다. CI로 윈도우에서 빌드·테스트하고 배포한다.

**Architecture:**
- 플랫폼과 무관한 C++17 코어(`src/core`)는 형식 변환, 채널 매핑, 스트리밍 리샘플러, 클럭 보정, 파이프라인, 장치 결정을 맡는다. Mac에서 단위 테스트와 장시간 시뮬레이션으로 검증한다.
- 윈도우 계층(`src/win`)은 오디오 스레드 하나에서 WASAPI 루프백 캡처 → 코어 파이프라인 → 이벤트 방식 렌더를 돌린다.
- GUI(`src/app`)는 대화상자 리소스와 트레이 아이콘으로 만든다.
- `tools/smtest`는 CI의 실제 장치 테스트 도구다.

**Tech Stack:** C++17, Win32, WASAPI(mmdeviceapi/audioclient), MMCSS(avrt), GNU make + mingw-w64(교차 빌드), MSVC cl/rc(CI), GitHub Actions, Python + Pillow(아이콘 생성).

**Spec:** `docs/superpowers/specs/2026-12-16-sound-mirror-design.md`

## Global Constraints

- **대상 OS와 의존성:** Windows 10 1703 이상 또는 Windows 11, x64. 시스템 DLL만 쓴다(mingw는 `-static`, MSVC는 `/MT`).
- **언어 규칙:** C++17. `src/core`는 예외를 던지지 않고 `<windows.h>`를 포함하지 않는다(Mac에서 컴파일·테스트). 윈도우 계층은 `HRESULT`로 오류를 다룬다.
- **경고 0개:**
  - GCC/Clang은 `-Wall -Wextra -Wpedantic -Werror`. mingw 빌드(`make win`, `make win-tests`, `make check-win-headers`)는 `-Wconversion`도 켠다.
  - MSVC는 `/W4 /WX /permissive- /D_CRT_SECURE_NO_WARNINGS`.
  - 좁히는 변환(double→float, size_t→uint32_t, int→uint16_t 등)은 `static_cast`로 드러낸다. 그래야 MSVC C4244/C4267 경고도 안 난다.
- **파일 이름:** 소스 파일 basename은 프로젝트 전체에서 겹치지 않는다. MSVC 빌드가 대상마다 obj를 한 폴더에 모으기 때문이다.
- **인코딩:** 한국어 문자열은 UTF-8 소스의 `L"..."` 리터럴로 쓴다(MSVC는 `/utf-8`). `.rc` 파일에는 ASCII만 쓰고, 화면 글자는 코드에서 넣는다.
- **주석과 이름:** 코드 주석은 한국어, 식별자는 영어.
- **오디오 스레드:** 루프 안에서는 메모리 할당, 파일 쓰기, 기다리는 잠금을 하지 않는다. 로그는 세션 열기·닫기·오류 때만 남긴다.
- **화면 문구:** 아래 '화면 문구' 표를 글자 그대로 쓴다.
- **산출물 이름:** `SoundMirror.exe`, `SoundMirror.ini`, `SoundMirror-log.txt`.

## Review Focus

1. **원본과 대상의 형식이 다를 때:** 44.1kHz 블루투스 이어폰 → 48kHz HDMI, 7.1 가상 서라운드 헤드셋 → 2채널 캡쳐보드 같은 경우에도 음정·크기·채널이 맞아야 한다. → Task 3 `channel_map_71_to_stereo`, Task 6 `pipeline_44k_int16_stereo_to_48k_float_71`
2. **실행 중 장치나 기본 출력이 바뀔 때:** 장치를 뽑았다 꽂거나, 기본 출력이 바뀌어 대상과 같아져도 하울링 없이 대기했다가 저절로 다시 시작해야 한다. → Task 2 `route_*`, Task 10 `smtest same-device`
3. **긴 무음 뒤 갑자기 소리가 날 때:** 몇 분 동안 무음이 이어진 뒤 소리가 나도 밀림이나 '퍽' 소리가 없어야 하고, 지연은 목표대로 유지돼야 한다. → Task 6 `pipeline_long_idle_then_tone`
4. **게임 로딩 같은 멈춤:** 오디오 스레드가 잠깐 멈춰도 지연이 계속 늘어나지 않고 곧바로 목표로 돌아와야 한다. → Task 6 `pipeline_recovers_from_stall`, `pipeline_small_stall_resyncs_immediately`
5. **실행 환경 문제:** 로그인 직후 오디오가 아직 준비 안 됐을 때, 두 번 실행했을 때, 자동 실행을 켠 뒤 exe를 옮겼을 때도 멈추지 않아야 한다. 대기하고, 하나만 실행되고, 체크 상태는 실제와 같아야 한다. → Task 2 `autostart_*`, Task 9 단일 실행

## 파일 구조

| 경로 | 책임 |
|---|---|
| `Makefile` | 호스트 테스트(`test`, `test-asan`), mingw 교차 빌드(`win`, `win-tests`), 헤더 검사(`check-win-headers`) |
| `build-msvc.cmd` | CI에서 MSVC로 `SoundMirror.exe`, `smtest.exe`, `run_tests.exe` 빌드 |
| `src/core/audio_format.*` | 샘플 형식 기술, 장치 바이트 ↔ float 변환, 기본 채널 마스크 |
| `src/core/channel_map.*` | 입력 → 출력 채널 행렬(다운믹스·업믹스) |
| `src/core/resampler.*` | 입력 FIFO를 내장한 윈도우드 싱크 스트리밍 리샘플러(비율 미세 조정) |
| `src/core/drift_controller.*` | 버퍼 채움 → 비율 보정 PI 제어 |
| `src/core/latency.*` | 지연 설정 → 버퍼·렌더 목표, 렌더에 쓸 프레임 수 |
| `src/core/mirror_pipeline.*` | 캡처 패킷 → 렌더 버퍼(priming·넘침·모자람·다시 맞추기·볼륨 램프·통계) |
| `src/core/route.*` | 원본·대상 장치 결정(같은 장치·없는 장치 판정) |
| `src/core/ini_file.*` | UTF-8 INI 읽기·쓰기 |
| `src/core/text_util.*` | UTF-8 ↔ wstring, 자동 실행 명령 만들기·해석 |
| `src/win/com_ptr.h` | 최소 COM 스마트 포인터 |
| `src/win/log.*` | 기록 파일(회전·스레드 안전), HRESULT 이름 |
| `src/win/paths.*` | exe 경로, 데이터 폴더 결정 |
| `src/win/settings.*` | `AppSettings` ↔ `SoundMirror.ini` |
| `src/win/autostart.*` | HKCU Run 등록·해제·확인 |
| `src/win/wasapi_util.*` | `WAVEFORMATEX` → `StreamFormat`, 장치 목록·이름·기본 장치·주기 |
| `src/win/device_notifier.*` | `IMMNotificationClient` → `PostMessage` |
| `src/win/mirror_engine.*` | 오디오 스레드, 세션 열기·루프·재연결, 상태 보고 |
| `src/app/main.cpp` | `wWinMain`, 인자, 단일 실행 |
| `src/app/main_window.*` | 대화상자, 컨트롤, 타이머, 트레이 연동, 설정 저장 |
| `src/app/tray_icon.*` | `Shell_NotifyIconW` 래퍼 |
| `src/app/resource.h`, `app.rc`, `app.manifest`, `icon.ico` | 리소스(ASCII 대화상자, DPI·공용 컨트롤 매니페스트, 아이콘, 버전) |
| `tools/make_icon.py` | `src/app/icon.ico` 생성(Pillow) |
| `tools/check_win_headers.cpp` | 윈도우·앱 헤더 문법 검사용 빈 TU |
| `tools/smtest/smtest.cpp` | CI 종단 간 테스트(`list`, `e2e`, `same-device`, `volume-probe`) |
| `tests/test_framework.h`, `tests/test_main.cpp`, `tests/test_*.cpp` | 의존성 없는 테스트 러너와 코어 테스트 |
| `tests/test_signal.h`, `tests/pipeline_sim.*` | 사인 맞춤 측정 도우미, 파이프라인 시뮬레이터 |
| `ci/setup-virtual-audio.ps1` | CI 러너에 가상 출력 장치 2개 설치 |
| `.github/workflows/ci.yml`, `release.yml` | CI, 태그 릴리스 |
| `README.md`, `docs/release-notes.md` | 한국어 사용 설명서, 릴리스 노트 |

## 화면 문구 (그대로 사용)

| 키 | 문구 |
|---|---|
| 창 제목 | `SoundMirror - 소리 동시 출력` |
| 원본 라벨 | `게임 소리가 나오는 장치 (원본)` |
| 원본 첫 항목 | `윈도우 기본 출력 장치 (지금: %s)` · 기본 장치가 없으면 `윈도우 기본 출력 장치 (없음)` |
| 대상 라벨 | `같이 소리를 보낼 장치 (캡쳐보드 등)` |
| 대상 미선택 | `(장치를 골라 주세요)` |
| 없는 장치 항목 | `(연결 안 됨) %s` |
| 같은 이름 장치 항목 | `%s [#xxxx]` · 목록에 이름이 같은 장치가 둘 이상일 때만 붙인다. xxxx는 장치 ID의 끝 4글자 |
| 볼륨 라벨 / 값 | `보내는 소리 크기` / `%d%%` |
| 지연 라벨 | `지연 설정` |
| 지연 항목 | `짧게 (약 0.03초)`, `보통 (약 0.05초)`, `안정적으로 (약 0.1초)` |
| 버튼 | `시작` / `중지` |
| 상태 | 멈춤: `멈춤` · 시작 중: `시작하는 중…` · 동작: `동작 중 · 지연 약 {정수}ms · 끊김 {N}회`(예: `동작 중 · 지연 약 45ms · 끊김 0회`. 지연은 ms 단위 정수. 처음 계획은 `지연 약 0.05초`처럼 초 단위였다) · 대기/오류: 엔진 메시지 |
| 체크 1 | `프로그램을 켜면 바로 시작` |
| 체크 2 | `윈도우 켤 때 자동 실행` |
| 안내 | `윈도우 소리 출력은 이어폰으로 두고, '같이 소리를 보낼 장치'에서 캡쳐보드를 고르세요. 소리가 끊기면 지연 설정을 '안정적으로'로 바꿔 보세요.` |
| 트레이 툴팁 | `SoundMirror · 동작 중` / `SoundMirror · 멈춤` / `SoundMirror · 대기 중` |
| 트레이 메뉴 | `창 열기`, `시작` 또는 `중지`, `기록 파일 열기`, `종료` |
| 첫 닫기 풍선 | 제목 `SoundMirror가 계속 동작 중이에요` · 본문 `창을 닫아도 여기서 계속 소리를 보내요. 끄려면 이 아이콘을 오른쪽 클릭하고 '종료'를 누르세요.` |
| 멈춤 트레이 풍선 | 제목 `SoundMirror가 트레이에 있어요` · 본문 `지금은 소리를 보내지 않아요. 아이콘을 두 번 눌러 창을 열고 시작을 누르세요.` · 소리를 보내지 않는 채로 트레이에 있을 때 |
| 엔진 NoTarget | `보낼 장치를 골라 주세요.` |
| 엔진 TargetMissing | `보낼 장치가 연결되어 있지 않아요. 연결되면 자동으로 시작해요.` |
| 엔진 SourceMissing | `원본 장치가 연결되어 있지 않아요. 연결되면 자동으로 시작해요.` |
| 엔진 NoDefaultDevice | `윈도우 기본 출력 장치가 없어요.` |
| 엔진 SameDevice (원본 고정) | `원본과 보낼 장치가 같아요. 서로 다른 장치를 골라 주세요.` |
| 엔진 SameDevice (원본 = 윈도우 기본 출력 장치 따라가기) | `윈도우 소리 출력이 보낼 장치와 같아졌어요. 윈도우 소리 출력을 다른 장치로 바꾸면 자동으로 다시 시작해요.` |
| 같은 이름 장치 다시 고르기 | `같은 이름의 장치가 다른 곳에 연결돼 있어요. 목록에서 다시 골라 주세요.` · 엔진 TargetMissing·SourceMissing(원본은 고정일 때만)인데 옮겨 꽂은 그 장치일 수 있는 같은 이름 장치가 연결돼 있어 하나로 정하지 못했을 때 엔진 메시지 대신 보인다. 이름은 앞의 `2- ` 같은 접두어를 무시하고 비교한다. 저장된 장치를 연결된 채로 본 적이 있으면(peers에 저장된 ID가 있으면) 쌍둥이(저장된 장치와 같은 이름으로 함께 연결돼 있던 장치, peers)와 다른 칸에 직접 고른 장치는 세지 않는다. 남은 장치가 하나뿐이고 다른 칸 장치가 아니면 그 장치로 저절로 다시 연결한다. 본 적이 없으면 저절로 바꾸지 않고, 다른 칸에 직접 고른 장치 말고 같은 이름 장치를 모두 센다. 쌍둥이만 연결돼 있으면 엔진 메시지(TargetMissing·SourceMissing)가 그대로 보인다 (문서 끝 '구현 중 바뀐 점' 6 참고) |
| 엔진 DeviceChanged | `장치가 바뀌어서 다시 연결하는 중…` |
| 엔진 DeviceInUse | `다른 프로그램이 장치를 독점하고 있어요. 잠시 후 다시 시도해요.` |
| 엔진 AudioServiceDown | `윈도우 오디오 서비스가 꺼져 있어요. 잠시 후 다시 시도해요.` |
| 엔진 TargetTimeout | `보낼 장치가 응답하지 않아요. 다시 연결하는 중…` |
| 엔진 UnsupportedFormat | `이 장치의 소리 형식은 지원하지 않아요.` |
| 엔진 OtherError | `오류가 났어요 (코드 0x%08X). 잠시 후 다시 시도해요.` |

## 병렬 실행 규칙 (서브에이전트용)

- **파일 소유:** 각 작업은 자기 'Files' 목록에 있는 파일만 만들거나 고친다.
- **빌드:** `make`를 돌리지 않는다. 자기 파일만 아래 명령으로 개인 임시 폴더(예: `$TMPDIR/sm-<작업 이름>/`)에 빌드한다.
  - 코어 테스트: `c++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -Wshorten-64-to-32 -Wfloat-conversion -Wimplicit-int-conversion -Isrc <소스들> tests/test_main.cpp <테스트들> -o <임시폴더>/t && <임시폴더>/t`
  - 코어 파일 MSVC 대비 검사: `x86_64-w64-mingw32-g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -Wconversion -Isrc -c <파일> -o <임시폴더>/x.o`
  - 윈도우 컴파일만: `x86_64-w64-mingw32-g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -Wconversion -municode -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -Isrc -c <파일> -o <임시폴더>/x.o`
- **커밋:** 커밋은 오케스트레이터가 통합 검증 후에 한다. 각 작업의 'Commit' 단계는 오케스트레이터 몫이다.
- **헤더:** 헤더는 Task 1에서 확정됐다. public API가 바뀌어야 하면 고치지 말고 보고한다. 헤더에 "private 멤버는 구현에 맞게 바꿔도 된다"고 적힌 클래스는, 그 클래스의 `.cpp`를 맡은 작업이 private 부분만 바꿀 수 있다.
- **기준값:** 테스트 기준이 물리적으로 맞지 않는다고 판단되면 몰래 낮추지 말고 측정값과 근거를 보고한다.

---

### Task 1: 뼈대 — 빌드 파일, 테스트 러너, 모든 헤더 (완료)

**Files:**
- Create: `Makefile`, `.gitignore`, `.gitattributes`
- Create: `tests/test_framework.h`, `tests/test_main.cpp`, `tests/test_headers_core.cpp`, `tools/check_win_headers.cpp`
- Create: Task 2~9의 Interfaces에 있는 모든 헤더(`src/core/*.h`, `src/win/*.h`, `src/app/*.h`)

**Interfaces:**
- Produces:
  - 테스트 매크로 `SM_TEST(name)`, `CHECK(cond)`, `CHECK_EQ(a, b)`, `CHECK_NEAR(a, b, tol)`. 실패하면 파일·줄·값을 출력하고 계속 진행한다. `CHECK_EQ`는 두 값의 타입 부호가 같아야 경고가 안 난다(예: `900u`).
  - `run_tests [필터]`: 이름에 필터 문자열이 들어간 테스트만 실행하고, 실패 수를 종료 코드로 돌려준다.
  - Makefile 변수: `HOST_CXX ?= c++`, `WIN_CXX ?= x86_64-w64-mingw32-g++`, `WINDRES ?= x86_64-w64-mingw32-windres`, `BUILD ?= build`. 소스 목록은 `$(wildcard ...)` 폴더 단위.
  - Makefile 타깃: `test`(`FILTER=`로 골라 실행), `test-asan`, `win`(`SoundMirror.exe` + `smtest.exe`), `win-tests`(`run_tests.exe`), `check-win-headers`, `clean`.
  - 윈도우 링크: `-static -static-libgcc -static-libstdc++ -municode`, `-lole32 -luuid -lavrt -lcomctl32 -lshell32 -luser32 -lgdi32 -ladvapi32`. 리소스는 `$(WINDRES) -I src/app -O coff src/app/app.rc`.
  - `src/app/resource.h` ID: `IDD_MAIN 100`, `IDI_APP 101`, `IDC_SOURCE_LABEL 1001`, `IDC_SOURCE 1002`, `IDC_TARGET_LABEL 1003`, `IDC_TARGET 1004`, `IDC_VOLUME_LABEL 1005`, `IDC_VOLUME 1006`, `IDC_VOLUME_VALUE 1007`, `IDC_LATENCY_LABEL 1008`, `IDC_LATENCY 1009`, `IDC_START 1010`, `IDC_STATUS 1011`, `IDC_START_ON_LAUNCH 1012`, `IDC_AUTOSTART 1013`, `IDC_HINT 1014`, `IDM_TRAY_OPEN 2001`, `IDM_TRAY_TOGGLE 2002`, `IDM_TRAY_LOG 2003`, `IDM_TRAY_EXIT 2004`

- [x] **Step 1:** 테스트 러너와 `tests/test_headers_core.cpp`(모든 core 헤더 include, `SM_TEST(headers_compile)`)를 만든다.
- [x] **Step 2:** 헤더를 모두 만든다(선언만). `tools/check_win_headers.cpp`는 모든 win·app 헤더를 include하는 빈 TU이고, `make check-win-headers`가 `-fsyntax-only`로 검사한다.
- [x] **Step 3:** `make test` → `1 passed, 0 failed`, `make check-win-headers` → 에러 없음.
- [ ] **Step 4:** Commit `chore: 빌드 뼈대와 인터페이스 헤더`

---

### Task 2: 코어 유틸 — 형식 변환, 텍스트, INI, 장치 결정, 지연 목표

**Files:**
- Create: `src/core/audio_format.cpp`, `src/core/text_util.cpp`, `src/core/ini_file.cpp`, `src/core/route.cpp`, `src/core/latency.cpp`
- Test: `tests/test_audio_format.cpp`, `tests/test_text_util.cpp`, `tests/test_ini_file.cpp`, `tests/test_route.cpp`, `tests/test_latency.cpp`

**Interfaces:**
- Produces (`namespace sm`, 헤더는 이미 있음):

```cpp
// audio_format.h
enum SpeakerBit : uint32_t { kSpeakerFL=0x1, kSpeakerFR=0x2, kSpeakerFC=0x4, kSpeakerLFE=0x8,
  kSpeakerBL=0x10, kSpeakerBR=0x20, kSpeakerFLC=0x40, kSpeakerFRC=0x80, kSpeakerBC=0x100,
  kSpeakerSL=0x200, kSpeakerSR=0x400, kSpeakerTC=0x800, kSpeakerTFL=0x1000, kSpeakerTFC=0x2000,
  kSpeakerTFR=0x4000, kSpeakerTBL=0x8000, kSpeakerTBC=0x10000, kSpeakerTBR=0x20000 };
enum class SampleType { Float32, Int16, Int24, Int32 };   // Int24 = 3바이트 packed, Int32 = 32비트 컨테이너
struct StreamFormat { uint32_t sampleRate = 48000; uint16_t channels = 2;
                      uint32_t channelMask = 0; SampleType sampleType = SampleType::Float32; };
uint32_t bytesPerSample(SampleType t);                 // 4, 2, 3, 4
uint32_t bytesPerFrame(const StreamFormat& f);
uint32_t defaultChannelMask(uint16_t channels);        // 1:0x4 2:0x3 3:0x7 4:0x33 5:0x37 6:0x3F 7:0x13F 8:0x63F, 그 외 하위 n비트
uint32_t effectiveChannelMask(const StreamFormat& f);  // mask가 0이면 default
void toFloat(const void* src, SampleType type, float* dst, size_t sampleCount);
void fromFloat(const float* src, SampleType type, void* dst, size_t sampleCount);
// text_util.h
std::string toUtf8(const std::wstring& w);             // wchar_t 16비트(서로게이트)와 32비트 모두
std::wstring fromUtf8(const std::string& s);           // 잘못된 바이트는 U+FFFD
bool equalsIgnoreCase(const std::wstring& a, const std::wstring& b);  // ASCII만 대소문자 무시
std::wstring makeAutostartCommand(const std::wstring& exePath);       // L"\"" + path + L"\" --tray"
std::wstring extractExePath(const std::wstring& commandLine);         // 따옴표 있으면 그 안, 없으면 첫 공백 전
// ini_file.h
class IniFile { public:
  bool parse(const std::string& utf8);   // [섹션], 키=값, ';' '#' 주석 줄, UTF-8 BOM 허용, 앞뒤 공백 제거
  std::string serialize() const;         // BOM 없음, "\r\n"
  std::string get(const std::string& sec, const std::string& key, const std::string& fallback) const;
  int getInt(const std::string& sec, const std::string& key, int fallback) const;     // 숫자 아니면 fallback
  bool getBool(const std::string& sec, const std::string& key, bool fallback) const;  // 1/true/yes, 0/false/no
  void set(const std::string& sec, const std::string& key, const std::string& value); // 값의 \r\n은 공백으로
  void setInt(const std::string& sec, const std::string& key, int v);
  void setBool(const std::string& sec, const std::string& key, bool v);               // "1"/"0"
};
// route.h
enum class RouteStatus { Ok, NoTarget, TargetMissing, NoDefaultDevice, SourceMissing, SameDevice };
struct RouteDecision { RouteStatus status; std::wstring sourceId; std::wstring targetId; };
RouteDecision decideRoute(bool followDefault, const std::wstring& sourceId, const std::wstring& defaultId,
                          const std::wstring& targetId, const std::vector<std::wstring>& activeIds);
// latency.h
enum class LatencyMode : int { Low = 0, Normal = 1, Stable = 2 };
struct LatencyTargets { double bufferMs; double renderMs; };
LatencyTargets computeLatencyTargets(LatencyMode mode, double srcPeriodMs, double dstPeriodMs);
uint32_t framesToWrite(uint32_t targetFrames, uint32_t paddingFrames, uint32_t bufferFrames);
```

- **규칙:**
  - 정수 → float 입력 배율: Int16은 1/32768, Int24는 1/8388608, Int32는 1/2147483648.
  - float → 정수 출력: [-1,1]로 자른 뒤 32767 / 8388607 / 2147483647을 곱하고 반올림한다(Int32는 double로 계산).
  - Float32 출력은 NaN·Inf를 0으로 바꾸고 [-1,1]로 자른다.
  - `decideRoute` 판정 순서:
    1. 대상이 비었으면 `NoTarget`
    2. 대상이 `activeIds`에 없으면 `TargetMissing`
    3. `followDefault`일 때는 `defaultId`가 비었으면 `NoDefaultDevice`, 아니면 `sourceId`가 비었거나 없으면 `SourceMissing`
    4. 원본과 대상 ID가 같으면(대소문자 무시) `SameDevice`
    5. 나머지는 `Ok`. `sourceId`는 `followDefault`면 `defaultId`다.
  - 지연 프리셋(ms): Low `{10, 15}`, Normal `{20, 25}`, Stable `{40, 50}`.
    - `bufferMs = max(프리셋, srcPeriodMs + 5)`
    - `renderMs = max(프리셋, dstPeriodMs × 1.5)`
  - `framesToWrite = min(bufferFrames − padding, max(0, target − padding))`. padding이 buffer보다 크면 0.

- [ ] **Step 1: 실패하는 테스트 작성**
  - `format_int16_roundtrip`: `toFloat({-32768,0,32767})` → `{-1.0f, 0.0f, 32767/32768.f}`. `fromFloat({-1.0f, 0.5f, 1.5f})` → `{-32767, 16384, 32767}`.
  - `format_int24_sign_extension`: 바이트 `{0x00,0x00,0x80}` → `-1.0f`, `{0xFF,0xFF,0x7F}` → `8388607/8388608.f`. 출력 0.5는 `0x400000`(반올림), -1.0은 `0x800001`.
  - `format_int32_scaling`: `INT32_MIN`은 -1.0, 출력 1.0은 `2147483647`.
  - `format_float_nan_and_clip`: `{NAN, 2.0f, -3.0f, 0.25f}` → `{0, 1, -1, 0.25}`.
  - `format_default_masks`: 1→0x4, 2→0x3, 3→0x7, 6→0x3F, 8→0x63F, 10→0x3FF. `bytesPerFrame({48000, 8, 0, Int24}) == 24`.
  - `text_utf8_roundtrip`: `L"소리 동시 출력 🎧"`이 UTF-8 `"\xEC\x86\x8C..."`로 왕복된다. 4바이트 이모지 포함.
  - `autostart_command_quotes_path`: `makeAutostartCommand(L"C:\\게임 폴더\\SoundMirror.exe") == L"\"C:\\게임 폴더\\SoundMirror.exe\" --tray"`.
  - `autostart_extract_path`:
    - `extractExePath(L"\"C:\\A B\\x.exe\" --tray") == L"C:\\A B\\x.exe"`
    - `extractExePath(L"C:\\x.exe --tray") == L"C:\\x.exe"`
    - `equalsIgnoreCase(L"C:\\X.EXE", L"c:\\x.exe")`
  - `ini_roundtrip`: TargetName `"캡쳐보드 (HDMI)"`와 TargetId `"{0.0.0.00000000}.{abc}"`를 set → serialize → parse 해도 값이 같다. BOM으로 시작하는 텍스트도 읽힌다. `; 주석` 줄은 무시하고, 없는 키는 fallback, `getInt`의 `"abc"`는 fallback이다.
  - `route_no_target`, `route_target_missing`, `route_follow_default_ok`(sourceId가 defaultId로 채워짐), `route_follow_default_none`, `route_same_device_when_default_is_target`, `route_fixed_source_missing`, `route_ids_compare_ignore_case`(`{A}`와 `{a}`는 `SameDevice`)
  - `latency_targets_presets`: Normal(10,10)은 `{20,25}`, Low(10,10)은 `{15,15}`, Stable(10,10)은 `{40,50}`, Normal(10,20)의 render는 30.
  - `frames_to_write`: `(1200,300,1920)→900`, `(1200,1300,1920)→0`, `(3000,300,1920)→1620`, `(1200,2000,1920)→0`.
- [ ] **Step 2:** 코어 테스트 명령으로 실행 → 링크 에러로 실패.
- [ ] **Step 3:** 다섯 `.cpp`를 구현한다.
- [ ] **Step 4:** 다시 실행 → 모두 통과. 다섯 `.cpp`의 MSVC 대비 검사(mingw `-Wconversion`)도 경고 0.
- [ ] **Step 5:** Commit `feat(core): 형식 변환·텍스트·INI·장치 결정·지연 목표`

---

### Task 3: 채널 매핑

**Files:**
- Create: `src/core/channel_map.cpp`
- Test: `tests/test_channel_map.cpp`

**Interfaces:**
- Consumes: `defaultChannelMask`, `SpeakerBit`(Task 2, 링크에 `src/core/audio_format.cpp` 필요)
- Produces:

```cpp
class ChannelMapper { public:
  void configure(uint16_t inChannels, uint32_t inMask, uint16_t outChannels, uint32_t outMask); // mask 0이면 default
  uint16_t inChannels() const;  uint16_t outChannels() const;
  float gain(uint16_t outCh, uint16_t inCh) const;
  bool isIdentity() const;
  void process(const float* in, float* out, size_t frames) const;  // interleaved, in과 out은 겹치지 않음
};
```

- **규칙:** 채널 i의 위치는 mask에서 i번째로 켜진 비트다. 비트가 모자라면 위치 없음(0)으로 본다. 출력 행렬은 0으로 시작한다.
  1. 입출력 위치 순서가 완전히 같으면 identity다.
  2. 입력이 1채널: 출력에 FL·FR이 있으면 둘 다 1.0, 아니면 FC에 1.0, 그것도 없으면 출력 0번에 1.0.
  3. 출력이 1채널: LFE가 아닌 입력 K개를 각각 1/K로 섞는다.
  4. 그 외에는 입력 위치 p마다 다음 순서로 처리한다.
     - 출력에 p가 있으면 1.0.
     - FC → FL·FR 각 0.70710678. FL·FR이 없으면 출력 0번 1.0.
     - LFE → 버린다.
     - BL → SL 1.0, 없으면 FL에 0.70710678. BR → SR 1.0, 없으면 FR에 0.70710678.
     - SL → BL 1.0, 없으면 FL에 0.70710678. SR → BR 1.0, 없으면 FR에 0.70710678.
     - BC → BL·BR 각 0.70710678, 없으면 SL·SR 각 0.70710678, 없으면 FL·FR 각 0.5.
     - FLC → FL 1.0. FRC → FR 1.0.
     - TFL·TBL → FL 0.70710678. TFR·TBR → FR 0.70710678. TC·TFC·TBC → FL·FR 각 0.5.
     - 위치 없음 → 같은 번호의 출력도 위치 없음이면 1.0, 아니면 버린다.
     - 대상 채널(예: FL)이 출력에 없으면 그 항목은 버린다.
  - 정규화: 출력 채널 하나에 더해지는 이득의 합(행 합)이 1을 넘는 행이 하나라도 있으면(5.1·7.1 → 스테레오 같은 다운믹스) 행렬 전체에 0.70710678(-3dB)을 곱한다. 그런 경우에만 파이프라인이 지연 없는 피크 리미터(상한 0.98, 복귀 80ms)를 건다. 행 합이 1 이하이면 그대로 두고, 남은 클리핑은 출력 변환(`fromFloat`)이 처리한다.
    - 처음 계획은 '정규화는 하지 않는다'였다. 적대적 리뷰(DSP-2) 뒤 바꿨다. 아래 Step 1의 5.1·7.1 기대값(`channel_map_51_to_stereo`, `channel_map_71_to_stereo`, `channel_map_process_mixes`)은 처음 계획의 값이고, 새 규칙에서는 모두 0.70710678배가 된다.

- [ ] **Step 1: 실패하는 테스트 작성**
  - `channel_map_identity_stereo`: `isIdentity()`이고, `process`가 그대로 복사한다.
  - `channel_map_mono_to_stereo`: `gain(0,0)==1`, `gain(1,0)==1`.
  - `channel_map_stereo_to_mono`: 0.5, 0.5.
  - `channel_map_51_to_stereo`(0x3F→0x3): FL행은 `{FL 1, FC .7071, BL .7071, LFE 0}`, FR행은 `{FR 1, FC .7071, BR .7071}`.
  - `channel_map_71_to_stereo`(0x63F→0x3): FL행은 `{FL 1, FC .7071, BL .7071, SL .7071}`, LFE는 0.
  - `channel_map_stereo_to_71`: FL→FL 1, FR→FR 1, 나머지는 모두 0.
  - `channel_map_51_to_51side`(0x3F→0x60F): BL→SL 1, BR→SR 1.
  - `channel_map_unassigned_channels`: 4채널 mask 0x3 → 4채널 mask 0x3이면 채널 2·3끼리 1.0.
  - `channel_map_process_mixes`: 5.1 입력 `{FL .1, FR .2, FC .4, LFE .9, BL .3, BR .5}` → 스테레오 출력 `{.1+.4*.7071+.3*.7071, .2+.4*.7071+.5*.7071}` (오차 1e-6).
- [ ] **Step 2:** 실행 → 실패.
- [ ] **Step 3:** 구현.
- [ ] **Step 4:** 실행 → 통과. MSVC 대비 검사도 경고 0.
- [ ] **Step 5:** Commit `feat(core): 채널 매핑`

---

### Task 4: 스트리밍 리샘플러

**Files:**
- Create: `src/core/resampler.cpp`
- Test: `tests/test_resampler.cpp`, `tests/test_signal.h`(사인 생성, 정밀 사인 맞춤, RMS 도우미. Task 6도 씀)

**Interfaces:**
- Produces:

```cpp
struct ResamplerConfig { uint16_t channels = 2; double inRate = 48000; double outRate = 48000;
  size_t capacityFrames = 48000; int taps = 64; int phases = 512; double kaiserBeta = 8.6; double cutoff = 0.91; };
class StreamResampler { public:
  void configure(const ResamplerConfig& cfg);   // 계수 표를 만든 뒤 reset()
  void reset();                                 // 버퍼 비움, 과거 taps/2프레임은 무음, 위상 0, adjust 0
  size_t push(const float* in, size_t frames);  // 실제로 저장한 프레임 수 (capacity 초과분은 버림)
  size_t pushSilence(size_t frames);
  size_t pull(float* out, size_t frames);       // 만든 프레임 수 (입력이 모자라면 더 적음)
  double bufferedFrames() const;                // 끝 프레임 − 읽기 위치 (분수)
  void discard(size_t frames);                  // 읽기 위치를 앞으로 (bufferedFrames보다 많이는 안 감)
  void setRatioAdjust(double adjust);           // [-0.01, 0.01]로 자름
  double ratioAdjust() const;
  double nominalStep() const;                   // inRate / outRate
  uint16_t channels() const;
  int filterDelayFrames() const;                // taps / 2 = 출력에 필요한 lookahead 입력 프레임 수
  size_t capacityFrames() const;
};
```
- `tests/test_signal.h`(헤더 전용, `inline`):
  - `std::vector<float> makeSine(double freq, double rate, size_t frames, uint16_t channels, float amp)` (모든 채널 같은 사인)
  - `struct SineFit { double freq; double amplitude; double snrDb; };`
  - `SineFit fitSine(const float* x, size_t frames, uint16_t channels, uint16_t ch, double freqGuess, double rate)`
    1. `freqGuess ± 0.5Hz`를 0.01Hz 간격으로 거칠게 찾는다.
    2. 가장 좋은 점 ±0.01Hz 구간을 황금분할 탐색으로 폭 1e-7Hz까지 좁힌다.
    3. 각 주파수에서 double 최소제곱으로 `a·sin + b·cos + c`를 맞추고, 잔차 에너지가 가장 작은 주파수를 고른다.
    4. `snrDb = 10·log10(맞춘 사인 에너지 / 잔차 에너지)`, `amplitude = sqrt(a² + b²)`.
    - 0.01Hz 격자만 쓰면 1초 구간에서 측정 한계가 약 40dB라서, 2단계 정밀 탐색이 꼭 필요하다.
  - `double rms(const float* x, size_t frames, uint16_t channels, uint16_t ch)`

- **알고리즘:**
  - 위치는 버퍼 안의 입력 프레임 번호다. 출력 표본 하나는 분수 입력 위치 `p`에서 계산한다.
    - 사용하는 입력 프레임은 `i = floor(p) − taps/2 + 1 … floor(p) + taps/2`이고, 거리는 `d = p − i`다.
  - 커널: `h(d) = fc · sinc(fc·d) · I0(β·sqrt(1 − (d/(taps/2))²)) / I0(β)`
    - `fc = cutoff × min(1, outRate/inRate)`, `sinc(x) = sin(πx)/(πx)`
  - 계수 표는 `phases + 1`행 × `taps`열이다.
    - `frac = k/phases`인 위상별로 만들고, 행마다 합이 1이 되게 정규화한다.
    - `frac × phases` 사이의 두 행을 선형 보간해 쓴다.
  - 출력을 하나 만들 때마다 `p += nominalStep × (1 + adjust)`.
  - 출력 하나를 만들려면 `floor(p) + taps/2 < 끝 프레임`이어야 한다. 즉 `bufferedFrames() > taps/2`.
  - `reset()` 뒤 읽기 위치는 처음 넣을 프레임 자리다. 그 앞 taps/2 프레임은 무음 과거값이라 `bufferedFrames()`는 0이다.
  - 내부 버퍼는 선형 `std::vector<float>`다. 앞쪽이 버퍼의 절반을 넘게 비면 `memmove`로 당기고, 그만큼 `p`에서 뺀다.
  - 할당은 `configure`에서만 한다.

- [ ] **Step 1: 실패하는 테스트 작성**
  - `resampler_dc_gain_is_one`: 48k→48k, 44.1k→48k, 48k→44.1k 각각에서 0.5를 9600프레임 넣으면, 정상 구간(앞쪽 taps 프레임과 끝 제외) 출력이 모두 `0.5 ± 1e-4`다.
  - `resampler_sine_snr_same_rate_with_adjust`: 48k→48k, adjust +1e-4, 1kHz 진폭 0.5. 출력 0.5초 뒤 1초 구간의 `fitSine(..., 1000×(1+1e-4) 근처)` SNR이 75dB 이상이다.
  - `resampler_sine_snr_44k_to_48k`, `resampler_sine_snr_48k_to_44k`: SNR 75dB 이상.
  - `resampler_frame_accounting`: 44.1k→48k에서 입력 441000프레임을 1~700프레임 의사난수 조각으로 push하고 pull 하면, 총 출력은 `480000 ± 64`다.
  - `resampler_buffered_frames`: reset 후 0, push 100 후 100. 비율 1에서 pull로 k개를 만들면 `100 − k`(오차 1e-9). 출력은 `bufferedFrames() > taps/2`인 동안만 나온다.
  - `resampler_capacity_limit`: capacity 1000에 1500을 push하면 1000을 돌려준다.
  - `resampler_discard`: buffered 300에서 `discard(50)` → 250. `discard(1000)` → 0.
  - `resampler_latency`: 비율 1, reset 직후 임펄스(1.0) 하나와 0 99개를 push하고 pull(200) 하면, 만든 개수는 `100 − filterDelayFrames()`이고 절댓값 최댓값 위치는 출력 0번이다.
- [ ] **Step 2:** 실행 → 실패.
- [ ] **Step 3:** 구현.
- [ ] **Step 4:** 실행 → 통과. `-O2`에서 테스트 전체가 5초 안에 끝나야 한다. MSVC 대비 검사도 경고 0.
- [ ] **Step 5:** Commit `feat(core): 윈도우드 싱크 스트리밍 리샘플러`

---

### Task 5: 클럭 보정 제어기

**Files:**
- Create: `src/core/drift_controller.cpp`
- Test: `tests/test_drift_controller.cpp`

**Interfaces:**
- Produces:

```cpp
struct DriftConfig { double sampleRate = 48000; double targetFrames = 960; double filterSeconds = 2.0;
  double correctSeconds = 10.0; double integralSeconds = 60.0; double maxAdjust = 0.005; };
class DriftController { public:
  void configure(const DriftConfig& cfg);
  void reset(double currentFill);                      // 필터=currentFill, 적분 0, adjust 0
  double update(double fill, double elapsedFrames);    // 새 adjust 반환
  double adjust() const;  double filteredFill() const;
};
```
- **알고리즘:**
  - `dt = elapsedFrames / sampleRate`
  - `f += (1 − exp(−dt/filterSeconds)) · (fill − f)`
  - `e = (f − targetFrames) / sampleRate`
  - `integ += e·dt`
  - `adj = (e + integ/integralSeconds) / correctSeconds`
  - `adj`를 ±maxAdjust로 자른다. 잘렸을 때 같은 방향으로 늘어난 이번 `integ` 증가분은 되돌린다(anti-windup).

- [ ] **Step 1: 실패하는 테스트 작성**
  - 시뮬레이션: `fill += 48000·dt·(drift − adj)`, `dt = 10ms`.
  - `drift_zero_error_zero_adjust`: 채움이 목표 그대로면 adjust는 정확히 0이다.
  - `drift_converges_positive`: drift +200ppm, 10분 시뮬레이션 → `|fill − target| < 48`, `|adj − 2e-4| < 2e-5`.
  - `drift_converges_negative`: drift −150ppm, 같은 기준.
  - `drift_clamped`: `reset(target + 48000)` 후 같은 채움으로 update하면 adjust는 `+0.005`다. 이어서 채움을 목표로 두고 계속 update하면 15초 안에 adjust가 `0.001` 아래로 내려온다.
  - `drift_reset`: reset 후 `adjust()==0`, `filteredFill()==currentFill`.
- [ ] **Step 2:** 실행 → 실패.
- [ ] **Step 3:** 구현.
- [ ] **Step 4:** 실행 → 통과. MSVC 대비 검사도 경고 0.
- [ ] **Step 5:** Commit `feat(core): 클럭 보정 PI 제어기`

---

### Task 6: 미러 파이프라인과 장시간 시뮬레이션

**Files:**
- Create: `src/core/mirror_pipeline.cpp`
- Modify: `src/core/mirror_pipeline.h`의 private 부분만(필요하면)
- Test: `tests/test_pipeline.cpp`, `tests/pipeline_sim.h`, `tests/pipeline_sim.cpp`

**Interfaces:**
- Consumes: Task 2~5 전부, `tests/test_signal.h`
- Produces:

```cpp
struct PipelineConfig { StreamFormat input; StreamFormat output; double targetBufferMs = 20.0;
  double maxExtraMs = 200.0; int resamplerTaps = 64; size_t maxPacketFrames = 48000; };
struct PipelineStats { uint64_t underruns = 0; uint64_t overflows = 0; uint64_t discontinuities = 0;
  double bufferedMs = 0; double driftPpm = 0; bool flowing = false; };
class MirrorPipeline { public:
  bool configure(const PipelineConfig& cfg);  // 채널 0개·레이트 0이면 false. 통계 0. 모든 할당은 여기서
  void reset();                               // 통계는 유지, priming부터 다시
  void setVolume(float linear);               // [0,1]로 자름, 20ms 선형 램프
  void pushCapture(const void* data, size_t frames, bool silent);
  void noteDiscontinuity();                   // discontinuities++, 다음 render에서 다시 맞추기 요청
  void render(void* out, size_t frames, double captureLagFrames = 0.0);  // 항상 frames를 전부 채움
  PipelineStats stats() const;
  double bufferedMs() const;                  // 지금 buffered (lag 제외, 필터 없음)
  const PipelineConfig& config() const;
};
```

- **용어:**
  - `buffered` = `resampler.bufferedFrames()` (입력 프레임).
  - `lag` = render 인자 `captureLagFrames`를 `[0, maxPacketFrames]`로 자른 값. 원본 장치가 이미 재생했지만 아직 캡처 패킷으로 오지 않은 양이다(엔진이 패킷 타임스탬프로 계산한다). 모르면 0이다.
  - `total` = `buffered + lag`. **클럭 보정은 `total`로 한다.** `buffered`만 쓰면, 두 장치 주기의 위상이 천천히 바뀔 때 측정값이 한 패킷(10ms)만큼 톱니처럼 흔들린다. 그러면 제어기가 몇십 초마다 음정을 최대 0.1%씩 흔든다. `total`은 이 흔들림이 없다.
  - `targetFrames = targetBufferMs·inRate/1000`, `maxExtraFrames = maxExtraMs·inRate/1000`, `tolFrames = 5ms·inRate/1000`. (구현은 `targetFrames`에 리샘플러 lookahead `taps/2`를 더한다. 문서 끝 '구현 중 바뀐 점' 3 참고)
- **내부 구성:**
  - 입력 경로: `toFloat` → `ChannelMapper`(입력 채널 → 출력 채널) → `StreamResampler`.
    - 리샘플러는 출력 채널 수, `in = input.sampleRate`, `out = output.sampleRate`, `taps = resamplerTaps`로 만든다.
    - capacity = `targetFrames + maxExtraFrames + maxPacketFrames + taps`.
  - `DriftController`는 `sampleRate = inRate`, `targetFrames = targetFrames`로 만들고, 나머지는 기본값이다.
- **pushCapture(data, n, silent):**
  - `maxPacketFrames` 단위로 나눠 처리한다. `silent`이면 0으로 채운다.
  - 자리가 모자라면(`buffered + n > capacity`) 가장 오래된 것부터 버려 자리를 만든다. 이때는 세지 않는다. 넘침은 render에서 센다.
- **render(out, n, lag):** (구현은 맞추는 기준과 제어기를 다시 시작하는 방법이 다르다. 문서 끝 '구현 중 바뀐 점' 1·2 참고. 또 5ms 페이드인을 시작할 때(흐름 시작, 넘침, 다시 맞추기) 리미터 이득도 1로 되돌린다. '구현 중 바뀐 점' 6 참고)
  1. **흐르는 중이면 먼저 확인한다.**
     - `buffered > targetFrames + maxExtraFrames`이면:
       - `overflows++`
       - `discard(buffered − targetFrames)`
       - 5ms 페이드인
       - `drift.reset(targetFrames + lag)`
       - 다시 맞추기 요청을 지운다
     - 아니고 다시 맞추기 요청이 있으면, `total > targetFrames + tolFrames`일 때:
       - `discard(total − targetFrames)`
       - 5ms 페이드인
       - `drift.reset`
       - 요청을 지운다
       - 이미 소리가 끊긴 순간이라 한 번 더 건너뛰어도 티가 안 난다.
  2. **priming 중이면:** `buffered ≥ targetFrames`일 때 흐름을 시작한다. 5ms 페이드인, `drift.reset(total)`, 요청 지움. 아니면 무음을 쓰고 끝낸다.
  3. **흐르는 중:** `produced = pull(n)`. `produced < n`이면 다음을 한다.
     - `underruns++`
     - 마지막 `min(produced, 2ms)` 프레임을 선형 페이드아웃
     - 나머지를 0으로 채움
     - priming으로 돌아감
  4. 페이드인 → 볼륨 램프 → `fromFloat(output.sampleType)`.
  5. 아직 흐르는 중이면 `adj = drift.update(buffered + lag, produced × nominalStep)` 후 `setRatioAdjust(adj)`.
- **통계:**
  - `bufferedMs`는 흐르는 중에는 `drift.filteredFill()`(total 기준)을, 아니면 `buffered` 즉시값을 ms로 바꾼 값이다.
  - `driftPpm = adjust × 1e6`.
- **시뮬레이터(`tests/pipeline_sim.h`):**

```cpp
struct SimEvent { double startSec; double endSec; enum Kind { SilentPackets, NoPackets, RenderStall } kind; };
struct SimSpec { PipelineConfig cfg; double srcPpm = 0, dstPpm = 0; double srcPeriodMs = 10, dstPeriodMs = 10;
  double jitterMs = 1.0; double renderTargetMs = 25; double renderBufferMs = 50; double seconds = 60;
  bool useCaptureLag = true; std::vector<SimEvent> events; double toneHz = 1000; float toneAmp = 0.25f;
  double statsFromSec = 2.0; double recordFromSec = -1; double recordSeconds = 0; uint32_t seed = 1; };
struct SimResult {
  uint64_t underruns = 0, overflows = 0, discontinuities = 0, deviceStarved = 0;  // statsFromSec 이후 늘어난 수
  double minBufferedMs = 0, maxBufferedMs = 0;  // statsFromSec 이후 매 render 직후 bufferedMs() 즉시값의 범위
  std::vector<float> recorded;                  // [recordFromSec, +recordSeconds) 동안 render한 출력 (float, interleaved)
  PipelineStats finalStats; };
SimResult runSim(const SimSpec& spec);
```
  - **캡처 패킷:**
    - 패킷 i는 원본 프레임 `[i·N, (i+1)·N)`을 담는다. `N = srcPeriodMs·inRate/1000`이다.
    - 내용은 원본 시간축에서 위상이 이어지는 톤이다. `SilentPackets` 구간에서는 silent 플래그로 보낸다.
    - 실제 끝 시각은 `end_i = (i+1)·srcPeriod/(1+srcPpm·1e-6)`이고, 도착 시각은 `end_i + U(0, jitterMs)`다.
    - `NoPackets` 구간에 끝나는 패킷은 오지 않는다.
  - **렌더 이벤트:** 이벤트 시각은 `k·dstPeriod/(1+dstPpm·1e-6) + U(0, jitterMs)`다. `RenderStall` 구간에서는 이벤트를 건너뛴다.
  - **장치:**
    - 시작할 때 `renderTargetFrames`만큼 무음을 써 둔 상태다.
    - 소비량은 `consumed(t) = t·outRate·(1+dstPpm·1e-6)`이다.
    - `padding = written − consumed(t)`가 음수면 `deviceStarved++`. 장치는 그동안 무음을 낸 것이므로, 소비량 기준을 당겨 `padding = 0`으로 맞춘다.
  - **이벤트 처리 순서:**
    1. 그때까지 도착한 패킷을 모두 push한다.
    2. 장치가 굶었으면 `noteDiscontinuity()`를 부른다(엔진과 같다).
    3. `lag`를 정한다. `useCaptureLag`이면 `(t − 마지막으로 push한 패킷의 end)·inRate·(1+srcPpm·1e-6)`, 아니면 0이다.
    4. `render(framesToWrite(renderTargetFrames, padding, renderBufferFrames), lag)`.
  - **결정성:** 지터는 `seed`로 만든 결정적 의사난수다.

- [ ] **Step 1: 실패하는 테스트 작성** (긴 시뮬레이션은 `resamplerTaps = 16`. 형식은 따로 적지 않으면 48kHz Float32 스테레오 → 48kHz Float32 스테레오, 목표 20ms)
  - `pipeline_configure_rejects_bad_format`: 채널 0이나 샘플레이트 0이면 `configure`가 false다.
  - `pipeline_steady_state_drift_30min`: src +80ppm, dst −60ppm, 30분, `statsFromSec = 120`.
    - underruns·overflows·discontinuities·deviceStarved 모두 0.
    - min/max 채움은 목표 ±12ms.
  - `pipeline_long_idle_then_tone`: 0~600초는 SilentPackets, 그 뒤 10초 톤(진폭 0.25), 기록은 600.2초부터 2초.
    - underruns 0, overflows 0.
    - 기록 0번 채널 RMS가 `0.25/√2 ± 0.5dB`.
    - min/max 채움은 목표 ±12ms.
  - `pipeline_no_packets_then_resume`: 30~35초 NoPackets, 전체 40초.
    - underruns는 정확히 1.
    - 끝에서 `finalStats.flowing`이고 overflows 0.
  - `pipeline_recovers_from_stall`: 60.0~60.3초 RenderStall, 전체 70초, `statsFromSec = 61.5`.
    - `finalStats.overflows == 1`.
    - `SimResult.overflows == 0`(그 뒤로 더 늘지 않음).
    - min/max 채움은 목표 ±12ms.
  - `pipeline_small_stall_resyncs_immediately`: 60.0~60.1초 RenderStall, 전체 70초, `statsFromSec = 60.5`.
    - `finalStats.overflows == 0`, `finalStats.discontinuities ≥ 1`.
    - min/max 채움은 목표 ±12ms.
  - `pipeline_without_capture_lag_stays_stable`: `useCaptureLag = false`, src +150ppm, 10분, `statsFromSec = 120`.
    - underruns 0, overflows 0, deviceStarved 0.
    - 채움은 `[목표 − 15ms, 목표 + 25ms]`.
  - `pipeline_volume_ramp_no_click`: 시뮬레이터 없이 진폭 0.5 1kHz 톤을 흘리는 도중 `setVolume(0.2)`.
    - 연속 표본 차이의 최댓값이 `램프 전 최댓값 + 0.01` 이하.
    - 바꾸고 30ms 뒤 진폭이 `0.1 ± 0.005`.
  - `pipeline_44k_int16_stereo_to_48k_float_71`: 시뮬레이터 없이 441프레임 push와 480프레임 render를 번갈아 한다.
    - 입력은 Int16 44.1kHz 2채널, 1kHz, 진폭 0.5. 출력은 Float32 48kHz 0x63F.
    - 정상 구간 FL·FR RMS가 `0.5/√2 ± 0.2dB`, 나머지 채널 RMS < 1e-6.
    - `fitSine`으로 찾은 주파수가 `1000 ± 0.5Hz`.
  - `pipeline_snr_with_drift`: src +100ppm, taps 64, 전체 62초, 기록 60초부터 1초. 0번 채널 `fitSine` SNR 60dB 이상.
  - `pipeline_reports_latency`: src +50ppm, dst −30ppm, 120초.
    - `finalStats.bufferedMs`가 목표 ±5ms.
    - `finalStats.driftPpm`이 `80 ± 20`.
- [ ] **Step 2:** 실행 → 실패.
- [ ] **Step 3:** `mirror_pipeline.cpp`, `pipeline_sim.cpp`를 구현한다.
- [ ] **Step 4:** 실행 → 통과. 테스트 전체가 `-O2`에서 60초 안에 끝나야 한다. MSVC 대비 검사도 경고 0.
- [ ] **Step 5:** Commit `feat(core): 미러 파이프라인과 장시간 시뮬레이션 테스트`

---

### Task 7: 윈도우 유틸 — 로그, 경로, 설정, 자동 실행, WASAPI 도우미, 장치 알림

**Files:**
- Create: `src/win/log.cpp`, `src/win/paths.cpp`, `src/win/settings.cpp`, `src/win/autostart.cpp`, `src/win/wasapi_util.cpp`, `src/win/device_notifier.cpp`
- Modify: `src/win/device_notifier.h`의 private 부분만(필요하면)

**Interfaces:**
- Consumes: `IniFile`, `toUtf8`, `fromUtf8`, `makeAutostartCommand`, `extractExePath`, `equalsIgnoreCase`, `StreamFormat`, `LatencyMode`
- Produces (`namespace sm`, `<windows.h>` 사용, 헤더는 이미 있음):

```cpp
template <class T> class ComPtr { /* get, put, operator->, operator bool, reset, attach, detach */ };
void logOpen(const std::wstring& path);   // 1MB 넘으면 ".old"로 바꾸고 새로. 새 파일은 UTF-8 BOM
void logClose();
void logLine(const wchar_t* fmt, ...);    // "[YYYY-MM-DD HH:MM:SS.mmm] " + 본문 + "\r\n", 즉시 flush, 열기 실패면 무시
const std::wstring& logFilePath();
std::wstring hrText(HRESULT hr);          // "0x88890004 AUDCLNT_E_DEVICE_INVALIDATED"
std::wstring exePath();
std::wstring exeDirectory();
std::wstring dataDirectory();             // exe 폴더에 쓸 수 있으면 거기, 아니면 %LOCALAPPDATA%\SoundMirror(만듦)
struct AppSettings { bool followDefaultSource = true; std::wstring sourceId, sourceName, targetId, targetName;
  int volumePercent = 100; LatencyMode latency = LatencyMode::Normal; bool startOnLaunch = true; bool trayHintShown = false; };
AppSettings loadSettings(const std::wstring& iniPath);              // 없거나 깨지면 기본값
bool saveSettings(const std::wstring& iniPath, const AppSettings& s);
bool isAutostartEnabled();                // HKCU\...\Run 값 "SoundMirror"의 exe 경로가 지금 exe와 같을 때
bool setAutostart(bool enable);
bool toStreamFormat(const WAVEFORMATEX* wf, StreamFormat* out);
struct RenderDeviceInfo { std::wstring id; std::wstring name; };
HRESULT createDeviceEnumerator(IMMDeviceEnumerator** out);           // CoCreateInstance(MMDeviceEnumerator)
std::vector<RenderDeviceInfo> listActiveRenderDevices(IMMDeviceEnumerator* e);
std::wstring defaultRenderDeviceId(IMMDeviceEnumerator* e);         // eRender/eConsole, 없으면 L""
HRESULT getDeviceById(IMMDeviceEnumerator* e, const std::wstring& id, IMMDevice** out);
std::wstring deviceIdOf(IMMDevice* d);                               // IMMDevice::GetId, 실패하면 L""
std::wstring deviceFriendlyName(IMMDevice* d);
double devicePeriodMs(IAudioClient* c);                              // 기본 주기, 실패하면 10.0
class DeviceNotifier final : public IMMNotificationClient { public:
  static HRESULT create(IMMDeviceEnumerator* e, HWND hwnd, UINT msg, DeviceNotifier** out);  // 등록까지
  void unregister();   /* IUnknown + IMMNotificationClient 메서드 */ };
```

- **규칙:**
  - **로그:** 스레드 안전(SRWLOCK 또는 CRITICAL_SECTION). 파일은 `_wfopen(path, L"ab")` 같은 바이트 모드로 열고 UTF-8로 쓴다.
  - **INI:** 섹션 `[SoundMirror]`. 키는 `FollowDefaultSource`, `SourceId`, `SourceName`, `TargetId`, `TargetName`, `Volume`, `Latency`(0/1/2), `StartOnLaunch`, `TrayHintShown`.
    - Volume은 0~100으로, Latency는 0~2로 자른다.
    - 저장은 임시 파일에 쓴 뒤 `MoveFileExW(MOVEFILE_REPLACE_EXISTING)`.
  - **쓰기 가능 판정:** exe 폴더에 `CreateFileW(..., CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE)`로 임시 파일을 만들 수 있는지 본다. `%LOCALAPPDATA%`는 `SHGetKnownFolderPath(FOLDERID_LocalAppData)`로 구한다.
  - **자동 실행:** `RegGetValueW`와 `RegSetKeyValueW`/`RegDeleteKeyValueW`(HKCU)를 쓴다.
  - **`hrText`가 아는 이름:**
    - `AUDCLNT_E_NOT_INITIALIZED`(0x88890001), `ALREADY_INITIALIZED`(…02), `WRONG_ENDPOINT_TYPE`(…03), `DEVICE_INVALIDATED`(…04), `NOT_STOPPED`(…05), `BUFFER_TOO_LARGE`(…06), `UNSUPPORTED_FORMAT`(…08), `DEVICE_IN_USE`(…0A), `SERVICE_NOT_RUNNING`(…10), `BUFFER_SIZE_ERROR`(…16)
    - `E_ACCESSDENIED`, `E_OUTOFMEMORY`, `E_INVALIDARG`, `E_POINTER`, `E_NOTFOUND`(0x80070490)
    - 그 밖의 코드는 `FormatMessageW`.
  - **`toStreamFormat`:**
    - `WAVE_FORMAT_IEEE_FLOAT`(32비트) → Float32
    - `WAVE_FORMAT_PCM` 16/24/32 → Int16/Int24/Int32
    - `WAVE_FORMAT_EXTENSIBLE`의 SubFormat이 IEEE_FLOAT 또는 PCM이면 컨테이너 비트(`wBitsPerSample`) 기준으로 같은 규칙을 적용하고, mask는 `dwChannelMask`에서 가져온다.
    - 그 외는 false. 비확장 형식의 mask는 0이다.
  - **장치 이름:** `PKEY_Device_FriendlyName`을 읽고 `PropVariantClear`한다. `GetId` 문자열은 `CoTaskMemFree`한다.
  - **`DeviceNotifier`:**
    - 참조 수는 `std::atomic<ULONG>`.
    - 콜백(`OnDeviceStateChanged`, `OnDeviceAdded`, `OnDeviceRemoved`, `OnDefaultDeviceChanged`의 `flow==eRender`)은 `PostMessageW(hwnd, msg, 0, 0)`만 한다.
    - `OnPropertyValueChanged`는 무시한다.
    - 콜백 안에서 열거자를 호출하지 않는다.

- [ ] **Step 1:** 여섯 파일을 구현한다.
- [ ] **Step 2:** 파일마다 윈도우 컴파일만 명령을 돌린다 → 경고·에러 0.
- [ ] **Step 3:** Commit `feat(win): 로그·경로·설정·자동 실행·WASAPI 도우미·장치 알림`

---

### Task 8: 오디오 엔진

**Files:**
- Create: `src/win/mirror_engine.cpp`
- Modify: `src/win/mirror_engine.h`의 private 부분만(필요하면)

**Interfaces:**
- Consumes: Task 2·6·7 전부
- Produces:

```cpp
enum class EngineState { Stopped, Starting, Running, Waiting, Error };
enum class EngineCode { None, NoTarget, TargetMissing, SourceMissing, NoDefaultDevice, SameDevice,
                        DeviceChanged, DeviceInUse, AudioServiceDown, TargetTimeout, UnsupportedFormat, OtherError };
struct EngineConfig { bool followDefaultSource = true; std::wstring sourceId; std::wstring targetId;
                      float volume = 1.0f; LatencyMode latency = LatencyMode::Normal; };
struct EngineStatus { EngineState state = EngineState::Stopped; EngineCode code = EngineCode::None; std::wstring message;
  std::wstring sourceName, targetName; double latencyMs = 0; uint64_t glitches = 0; double driftPpm = 0; };
std::wstring engineCodeMessage(EngineCode code, HRESULT hr);   // '화면 문구' 표의 엔진 문구
class MirrorEngine { public:
  MirrorEngine(); ~MirrorEngine();                 // 소멸자는 stop()
  void start(const EngineConfig& cfg);             // 실행 중이면 stop 후 다시 시작
  void stop();                                     // 페이드아웃 후 스레드 종료를 최대 5초 기다림
  bool isActive() const;
  void setVolume(float linear);                    // atomic, 다음 주기부터 적용
  void notifyDevicesChanged();                     // wake 이벤트를 켬
  EngineStatus status() const;                     // SRWLOCK 공유 잠금으로 복사
};
```

- **스레드:**
  - `_beginthreadex`로 띄운다.
  - `CoInitializeEx(COINIT_MULTITHREADED)`, `AvSetMmThreadCharacteristicsW(L"Pro Audio")`(실패해도 계속).
  - 끝날 때 `AvRevertMmThreadCharacteristics`, `CoUninitialize`.
  - 이벤트는 stop, wake, render 세 가지(자동 리셋).
  - `start` 직후 상태는 `Starting`이다.
- **바깥 루프:**
  1. stop 신호가 올 때까지 반복한다. 매번 열거자로 장치 목록과 기본 장치를 읽고 `decideRoute`로 판정한다.
  2. Ok가 아니면 `Waiting` 상태와 해당 코드로 바꾸고, stop이나 wake가 오거나 1000ms가 지날 때까지 기다린다.
  3. Ok면 `runSession`을 돈다.
  4. 세션이 오류로 끝나면 다시 시도하기 전에 기다린다.
     - `AUDCLNT_E_DEVICE_INVALIDATED`: `Waiting` + `DeviceChanged`, 300ms
     - `DEVICE_IN_USE`: `Error` + `DeviceInUse`, 2000ms
     - `SERVICE_NOT_RUNNING`: `Error` + `AudioServiceDown`, 2000ms
     - 그 밖: `Error` + `OtherError`, 2000ms
     - 기다리는 동안 wake가 오면 즉시 다시 시도한다.
- **runSession(srcId, dstId):**
  1. **원본 루프백:**
     - `IAudioClient::GetMixFormat`을 `toStreamFormat`으로 해석한다. 실패하면 `UnsupportedFormat`.
     - `Initialize(SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 10'000'000 hns(1초), 0, mix)`, `GetService(IAudioCaptureClient)`.
  2. **원본 무음 유지:**
     - 같은 장치에 렌더 클라이언트를 `Initialize(SHARED, 0, 1'000'000(100ms), 0, mix)`로 연다.
     - 버퍼 전체를 `AUDCLNT_BUFFERFLAGS_SILENT`로 채운다.
     - 실패하면 로그만 남기고 이 단계 없이 진행한다.
  3. **대상 렌더:**
     - mix 형식을 해석한다(실패하면 `UnsupportedFormat`).
     - 지연 목표는 `computeLatencyTargets(cfg.latency, srcPeriodMs, dstPeriodMs)`로 구한다.
     - 버퍼 길이는 `max(2 × renderMs, 40ms)`.
     - `Initialize(SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 버퍼 hns, 0, mix)`, `SetEventHandle(render)`, `GetBufferSize`.
  4. **파이프라인과 시작:**
     - `configure({srcFmt, dstFmt, bufferMs, 200, 64, 48000})`.
     - 대상 버퍼에 무음 `renderTargetFrames`를 먼저 쓴다.
     - 무음 유지 → 캡처 → 대상 순서로 `Start`한다.
     - 상태를 `Running`으로 바꾸고, 장치 이름·형식·주기·목표를 로그에 남긴다.
  5. **루프:** stop, wake, render 세 이벤트를 `WaitForMultipleObjects`로 2000ms까지 기다린다.
     - 시간 초과 → `TargetTimeout`으로 끝낸다.
     - wake → 다시 `decideRoute`를 돌려 경로가 달라졌으면 오류 없이 끝낸다.
     - stop → 볼륨을 0으로 내리고, 최대 100ms 동안 렌더를 계속해 30ms 이상 써서 페이드아웃한 뒤 끝낸다. (구현은 경로가 바뀔 때와 원본이 빠져 끝낼 때도 페이드아웃한다. 문서 끝 '구현 중 바뀐 점' 3·6 참고)
     - render 이벤트:
       1. **캡처 비우기:** `GetNextPacketSize` → `GetBuffer(&data, &n, &flags, nullptr, &qpc)` → `pushCapture(data, n, flags & SILENT)` → `ReleaseBuffer`를 반복한다.
          - DISCONTINUITY 플래그는 세션의 첫 패킷이 아닐 때만 `noteDiscontinuity`.
          - 마지막 패킷의 `qpc`(100ns 단위)와 `n`을 기억한다. `TIMESTAMP_ERROR` 플래그나 `qpc == 0`이면 그 값은 못 쓴다.
       2. **캡처 지연(lag):** `QueryPerformanceCounter`를 100ns 단위로 바꾼 `now`로 계산한다.
          - `lag = (now − qpc)·srcRate/1e7 − n`(프레임). 음수는 0.
          - 타임스탬프를 못 쓰거나 lag가 `[−0.005·srcRate, 0.5·srcRate]` 밖이면, 이번 세션은 lag 0을 쓴다(기록 1회).
          - (구현은 `LagGuard`가 정한다: 처음 1초는 재기만 하고 lag 0, 범위는 `[−5ms, 목표 버퍼 − 2ms]`, 끊김이 되풀이되면 끈다. 문서 끝 '구현 중 바뀐 점' 3 참고)
       3. **무음 유지:** 무음 유지 클라이언트를 `bufferFrames − padding`만큼 SILENT로 채운다.
       4. **대상 쓰기:**
          - `padding = GetCurrentPadding`. 첫 이벤트가 아닌데 `padding == 0`이면 장치가 굶은 것이므로 `noteDiscontinuity()`.
          - `n = framesToWrite(renderTargetFrames, padding, bufferFrames)` → `GetBuffer` → `render(buf, n, lag)` → `ReleaseBuffer(n, 0)`.
       5. **상태:** 스냅샷을 `TryAcquireSRWLockExclusive`로 갱신한다(못 잡으면 다음 주기에).
     - 어느 호출이든 실패하면 그 `HRESULT`로 끝낸다. (구현은 원본 쪽이 장치 없음 오류로 실패하고 대상이 살아 있으면 페이드아웃한 뒤 같은 `HRESULT`로 끝낸다. 페이드아웃 중의 원본 실패는 원본 단계를 건너뛰고 이어 간다. 문서 끝 '구현 중 바뀐 점' 6 참고)
  6. **정리:** 모두 `Stop`하고 Release한다. 끊김 누계는 세션이 끝나도 유지한다.
- **상태 계산:**
  - `latencyMs = stats.bufferedMs + (padding + n)/dstRate×1000`
  - `glitches = underruns + overflows + discontinuities`(누계) (구현은 원본이 빠진 페이드아웃에서 원본이 빠진 뒤에 난 underrun을 세지 않는다. 문서 끝 '구현 중 바뀐 점' 6 참고)
  - `driftPpm = stats.driftPpm`
  - 이름은 `deviceFriendlyName`.

- [ ] **Step 1:** 구현.
- [ ] **Step 2:** 윈도우 컴파일만 → 경고·에러 0.
- [ ] **Step 3:** Commit `feat(win): WASAPI 미러 엔진`

---

### Task 9: GUI 앱 — 대화상자, 트레이, 아이콘, 단일 실행

**Files:**
- Create: `src/app/main.cpp`, `src/app/main_window.cpp`, `src/app/tray_icon.cpp`, `src/app/app.rc`, `src/app/app.manifest`, `src/app/icon.ico`, `tools/make_icon.py`
- Modify: `src/app/tray_icon.h`의 private 부분만(필요하면). `main_window.h`의 `runApp`/`LaunchOptions`는 그대로 쓴다.

**Interfaces:**
- Consumes: Task 7·8 전부, `src/app/resource.h`
- Produces:

```cpp
struct LaunchOptions { bool startHidden = false; bool smokeTest = false; };   // "--tray", "--smoke-test"
int runApp(HINSTANCE inst, const LaunchOptions& opts);                       // main_window.h
class TrayIcon { public: bool add(HWND hwnd, UINT callbackMsg, HICON icon, const std::wstring& tip);
  void setTip(const std::wstring& tip); void showBalloon(const std::wstring& title, const std::wstring& text);
  void readd(); void remove(); };
```

- **리소스:**
  - `app.rc`(ASCII만):
    - `IDD_MAIN` 대화상자. 글꼴 `"Malgun Gothic"` 9, `CLASS "SoundMirrorMainWnd"`, 스타일 `DS_SETFONT | DS_CENTER | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX`. 크기는 약 260×205 DLU.
    - 컨트롤: 라벨+콤보(원본), 라벨+콤보(대상), 라벨+트랙바+값(볼륨), 라벨+콤보(지연), 버튼+상태(2줄), 체크 2개, 안내(3줄).
    - 콤보는 `CBS_DROPDOWNLIST | WS_VSCROLL`이고 높이는 목록을 포함해 100 DLU 정도.
    - 글자는 모두 비워 두거나 ASCII 자리표시만 넣는다. 화면 글자는 코드에서 넣는다.
    - `IDI_APP ICON "icon.ico"`, `1 24 "app.manifest"`, VERSIONINFO 1.0.0.0(ProductName `SoundMirror`).
  - `app.manifest`: Common Controls v6, `dpiAware` true/pm, `dpiAwareness` PerMonitorV2, `asInvoker`, Windows 10 supportedOS.
  - `tools/make_icon.py`:
    - Pillow로 그린다. 둥근 사각형(남색 `#1E3A8A`), 흰 스피커, 양쪽으로 퍼지는 파동 두 겹(왼쪽 흰색, 오른쪽 하늘색 `#38BDF8`).
    - 16·24·32·48·64·128·256 크기를 담은 `src/app/icon.ico`를 만든다.
- **main.cpp:**
  - `wWinMain`에서 인자를 해석한다. `--tray`는 `startHidden`, `--smoke-test`는 `smokeTest`.
  - `smokeTest`가 아니면 이름 있는 뮤텍스 `L"Local\\SoundMirror.SingleInstance.6F2A9C1E"`로 중복 실행을 막는다.
    - 이미 있으면 `FindWindowW(L"SoundMirrorMainWnd", nullptr)`로 창을 찾는다.
    - 그 프로세스에 `AllowSetForegroundWindow(pid)`를 한 뒤 `WM_APP + 3`(창 보이기)을 보내고, 종료 코드 0으로 끝낸다.
  - `runApp`을 호출한다.
- **runApp:**
  1. `CoInitializeEx(APARTMENTTHREADED)`, `InitCommonControlsEx(ICC_STANDARD_CLASSES | ICC_BAR_CLASSES)`.
  2. `GetClassInfoExW(WC_DIALOG)`로 `"SoundMirrorMainWnd"` 클래스를 등록한다(`DLGWINDOWEXTRA`, `DefDlgProcW`, 아이콘 `IDI_APP`).
  3. `logOpen(dataDirectory() + L"\\SoundMirror-log.txt")`, `loadSettings(dataDirectory() + L"\\SoundMirror.ini")`.
  4. `CreateDialogParamW`로 대화상자를 만들고, `IsDialogMessageW` 메시지 루프를 돈다.
- **MainWindow 동작:**
  - **WM_INITDIALOG:**
    - 문구 표대로 모든 글자를 넣는다. 트랙바 범위는 0~100.
    - 장치 목록을 채운다.
      - 원본 0번 항목은 '윈도우 기본 출력 장치 (지금: …)'.
      - 저장된 장치가 지금 없으면 `(연결 안 됨) 이름`을 추가해 선택한다.
      - 대상이 미선택이면 `(장치를 골라 주세요)`를 보인다.
      - 각 콤보 항목의 장치 ID는 `std::vector`에 보관하고, 항목 데이터에는 그 인덱스를 넣는다.
    - 자동 실행 체크는 `isAutostartEnabled()`에서 읽는다.
    - 트레이 아이콘을 추가하고, `DeviceNotifier`를 `WM_APP + 2`로 만든다. `RegisterWindowMessageW(L"TaskbarCreated")` 결과를 기억한다.
    - `startOnLaunch || startHidden`이고 대상이 있으면 엔진을 시작한다.
    - `startHidden`이 아니면 창을 보인다.
  - **콤보·체크·지연 변경:**
    - 설정을 바로 저장하고, 엔진이 실행 중이면 새 설정으로 `start()`한다.
    - 자동 실행 체크는 `setAutostart`를 부른다. 실패하면 체크를 되돌리고 로그를 남긴다.
  - **볼륨 트랙바(WM_HSCROLL):** `engine.setVolume(v/100)`을 부르고 값 라벨을 바꾼다. 저장은 `TB_ENDTRACK`이나 `SB_THUMBPOSITION`일 때만 한다.
  - **시작/중지 버튼:** 대상이 없으면 상태에 엔진 NoTarget 문구를 보인다. 그 외에는 실행 상태를 토글한다.
  - **타이머(300ms):**
    - 엔진 상태를 상태 라벨·버튼 글자·트레이 툴팁에 반영한다(문구 표). `Waiting`과 `Error`는 엔진 메시지를 보이고, 트레이는 '대기 중'이다.
    - 원본이 '기본 장치 따라가기'면 0번 항목의 '(지금: …)'을 갱신한다.
    - 10분마다 상태 요약 한 줄을 로그에 남긴다.
  - **WM_APP + 2:** 목록을 다시 채우되 선택은 ID로 유지하고, `engine.notifyDevicesChanged()`.
  - **트레이 콜백(WM_APP + 1):** 더블클릭은 창 보이기. 오른쪽 클릭은 `SetForegroundWindow` 후 `TrackPopupMenu`로 메뉴(문구 표)를 띄운다.
  - **TaskbarCreated:** `tray.readd()`.
  - **WM_APP + 3:** 창을 보이고(`SW_SHOW`, 최소화 상태면 `SW_RESTORE`) `SetForegroundWindow`.
  - **WM_CLOSE, IDCANCEL(Esc):** 창을 숨긴다. `trayHintShown`이 false면 풍선을 띄우고 true로 저장한다. IDOK(Enter)는 무시한다.
  - **WM_QUERYENDSESSION:** TRUE. **WM_ENDSESSION(wParam TRUE):** `engine.stop()`, `tray.remove()`, `logClose()`.
  - **종료 메뉴:**
    1. `engine.stop()`
    2. `notifier.unregister()` 후 Release
    3. `tray.remove()`
    4. `logClose`
    5. `DestroyWindow` → `PostQuitMessage(0)`
- **`--smoke-test`:** 창을 만들고 장치 목록을 채운 뒤 3초 동안 메시지 루프를 돌린다. 설정은 저장하지 않고 엔진도 시작하지 않는다. 로그에 `smoke-test ok`를 남기고 종료 코드 0으로 끝낸다. 대화상자 생성 실패, COM 실패, 등록 실패가 나면 1로 끝낸다.

- [ ] **Step 1:** `python3 tools/make_icon.py`를 실행 → `src/app/icon.ico`가 생기고 7개 크기가 들어 있어야 한다(`file` 명령으로 확인).
- [ ] **Step 2:** `app.rc`와 `app.manifest`를 쓰고 `x86_64-w64-mingw32-windres -I src/app -O coff src/app/app.rc -o <임시>/app.o` → 에러 0.
- [ ] **Step 3:** `main.cpp`, `main_window.cpp`, `tray_icon.cpp`를 구현하고 파일마다 윈도우 컴파일만 → 경고·에러 0.
- [ ] **Step 4:** Commit `feat(app): 한국어 GUI·트레이·아이콘·단일 실행`

---

### Task 10: 종단 간 테스트 도구 smtest

**Files:**
- Create: `tools/smtest/smtest.cpp`

**Interfaces:**
- Consumes: Task 2·6·7·8
- Produces: 콘솔 프로그램 `smtest.exe`(`wmain`). 종료 코드는 0 통과, 1 실패, 2 준비 실패(장치 없음 등). 출력은 ASCII 영어로 한다(CI 로그 깨짐 방지).
  - 구현 중 종료 코드 3(건너뜀: 드라이버가 원본·대상 두 장치를 동시에 열지 못함)과 톤 진폭 계산이 바뀌었다. 문서 끝 '구현 중 바뀐 점' 3 참고.
  - `smtest list`: 활성 출력 장치마다 `번호 | 이름 | 기본 여부 | mix 형식(레이트/채널/형식) | 하드웨어 볼륨 여부`를 출력한다. 하드웨어 볼륨 여부는 `IAudioEndpointVolume::QueryHardwareSupport`로 본다.
  - `smtest e2e --source <번호|이름 일부> --target <번호|이름 일부> [--seconds 8] [--latency low|normal|stable]`
    1. 원본에 997Hz, 진폭 0.25 사인을 모든 채널로 재생하는 이벤트 방식 렌더 스레드를 띄운다.
    2. `MirrorEngine`을 `followDefaultSource=false`로 시작한다.
    3. 엔진이 `Running`이 된 뒤 1.5초를 기다린다.
    4. 대상 장치를 루프백 캡처로 `seconds`초 녹음한다.
    5. 녹음을 분석해 리포트를 출력한다.
    - **통과 조건:**
      - 0번 채널 100ms 블록마다 997Hz 성분 진폭이 `0.25 ± 1.5dB`.
      - 10ms 블록 RMS가 기대 RMS의 50% 아래로 떨어진 횟수가 0.
      - 최소제곱 사인 맞춤 SNR 40dB 이상(주파수 정밀 탐색 포함).
      - 엔진 상태가 끝까지 `Running`.
    - **리포트:** 엔진 지연(ms), 끊김, 드리프트(ppm), 측정 진폭(dB), SNR.
  - `smtest same-device --device <…>`: 원본과 대상을 같은 장치로 엔진을 시작한다. 2초 안에 `state==Waiting`, `code==SameDevice`가 되고, 그 장치의 루프백 RMS가 1e-4 미만이면 통과(하울링 없음).
  - `smtest volume-probe --source <…> --target <…>`:
    1. e2e처럼 톤을 흘린다.
    2. 원본 `IAudioEndpointVolume`의 스칼라를 1.0과 0.5로 바꿔 가며 대상에서 측정한 레벨 차(dB)를 출력한다.
    3. 원래 볼륨으로 되돌린다.
    - 정보용이라 항상 0으로 끝난다.

- [ ] **Step 1:** 구현.
- [ ] **Step 2:** 윈도우 컴파일만(`-c`) → 경고·에러 0.
- [ ] **Step 3:** Commit `test(tools): 종단 간 테스트 도구 smtest`

---

### Task 11: MSVC 빌드 스크립트, CI, 릴리스, README

**Files:**
- Create: `build-msvc.cmd`, `ci/setup-virtual-audio.ps1`, `.github/workflows/ci.yml`, `.github/workflows/release.yml`, `README.md`, `docs/release-notes.md`

**Interfaces:**
- Consumes: Makefile 타깃(Task 1), `--smoke-test`(Task 9), smtest(Task 10)
- Produces:
  - **`build-msvc.cmd`:**
    1. `vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`로 VS를 찾고 `vcvars64.bat`를 실행한다.
    2. `rc /nologo /fo build\msvc\app.res src\app\app.rc` (`/I src\app`).
    3. `cl /nologo /std:c++17 /utf-8 /EHsc /O2 /MT /W4 /WX /permissive- /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /Isrc`를 대상별로 따로 돌린다. obj 폴더는 `build\msvc\obj\<대상>\`.
       - `SoundMirror.exe`: core + win + app + res, 링크 `/SUBSYSTEM:WINDOWS /MANIFEST:NO`(매니페스트는 리소스에 이미 있음).
       - `smtest.exe`: core + win + tools\smtest, 콘솔.
       - `run_tests.exe`: core + tests, 콘솔.
       - 라이브러리: `ole32.lib uuid.lib avrt.lib comctl32.lib shell32.lib user32.lib gdi32.lib advapi32.lib`.
    4. 어느 단계든 실패하면 `exit /b 1`.
  - **`ci/setup-virtual-audio.ps1`:**
    - `LABSN/sound-ci-helpers`의 Windows 스크립트를 `gh api repos/LABSN/sound-ci-helpers/contents/windows`로 읽고 그 방식을 따른다. 내용은 참고 자료로만 다룬다.
    - 오디오 서비스(`Audiosrv`, `AudioEndpointBuilder`)를 시작하고, 가상 출력 장치 2개를 설치한 뒤 출력 장치 목록을 출력한다.
    - 다운로드는 고정된 릴리스 URL을 쓰고, 가능하면 SHA256을 확인한다.
  - **`ci.yml`**(push·pull_request·workflow_dispatch, `permissions: contents: read`, 서드파티 액션은 `actions/*`만):
    - `linux`(ubuntu-latest):
      - `make test`, `make test-asan`
      - `sudo apt-get install -y g++-mingw-w64-x86-64` 후 `make win win-tests WIN_CXX=x86_64-w64-mingw32-g++-posix WINDRES=x86_64-w64-mingw32-windres`
    - `windows`(windows-latest):
      - `build-msvc.cmd` → `build\msvc\run_tests.exe`
      - `build\msvc\SoundMirror.exe --smoke-test`의 종료 코드를 확인하고 로그를 출력한다.
      - 아티팩트 `SoundMirror-msvc`(exe 2개)를 올린다.
    - `e2e`(windows-latest, needs: windows, `continue-on-error: true`):
      - 아티팩트를 받고 `ci/setup-virtual-audio.ps1`, `smtest list`를 돌린다.
      - `smtest e2e --source 0 --target 1 --seconds 8`, `smtest same-device --device 0`, `smtest volume-probe --source 0 --target 1`.
      - 구현 중 바뀐 점: 각 smtest에 `--log e2e-logs\<명령>.log`를 주고 마지막 `if: always()` 단계에서 그 기록을 출력한다. smtest 종료 코드 3은 단계 성공으로 두고 경고를 남긴다(문서 끝 '구현 중 바뀐 점' 3 참고).
  - **`release.yml`**(tags `v*`, `permissions: contents: write`): windows-latest에서 `build-msvc.cmd`, `run_tests.exe`, smoke-test를 돌린 뒤 `gh release create %TAG% build\msvc\SoundMirror.exe --title "SoundMirror %TAG%" --notes-file docs\release-notes.md`(`GH_TOKEN: ${{ github.token }}`).
    - 구현 중 바뀐 점: 빌드 전에 `src/app/version.h`의 버전 매크로 다섯 개가 서로 맞는지(`SM_VERSION_STR` = `SM_VERSION_MAJOR.MINOR.PATCH`, `SM_VERSION_FILE_STR` = `SM_VERSION_STR` + `.0`), 태그가 `v` + `SM_VERSION_STR`과 같은지, `docs/release-notes.md` 첫 줄이 `# SoundMirror <태그>`인지 확인한다. 다르면 실패로 끝낸다(BLD-3, 문서 끝 '구현 중 바뀐 점' 3·6 참고).
  - **`README.md`**(한국어):
    - 무엇인지(한 문단)와 받는 법(Releases → `SoundMirror.exe`).
    - 처음 실행할 때 SmartScreen 안내('추가 정보' → '실행'). 브라우저가 경고하면 '유지'.
    - 쓰는 법 3단계와 화면 설명.
    - 지연·방향 바꾸기, 끊길 때('안정적으로').
    - 이어폰 볼륨과 녹화 크기의 관계(장치에 따라 함께 줄 수 있음).
    - 녹화 싱크: 캡쳐보드 소리가 화면보다 약 0.05초 늦을 수 있고, OBS라면 오디오 싱크 오프셋으로 맞출 수 있다.
    - 게임이 '독점 모드'로 소리를 내면 복사할 수 없다는 점.
    - 기록 파일 위치, 자동 실행 해제, 직접 빌드(`make win`, `build-msvc.cmd`).
  - `docs/release-notes.md`: v1.0.0 변경 요약(한국어).

- [ ] **Step 1:** 파일들을 작성한다.
- [ ] **Step 2:** `ruby -ryaml -e 'YAML.load_file(ARGV[0])' .github/workflows/ci.yml`로 문법을 확인한다(release도 같게). 둘 다 출력 없이 끝나야 한다.
- [ ] **Step 3:** Commit `ci: MSVC 빌드·CI·릴리스와 README`

---

### Task 12: 통합 검증, 레포 생성, CI 통과, v1.0.0 릴리스 (오케스트레이터)

- [ ] **Step 1:** `make clean && make test && make test-asan && make win && make win-tests` → 모두 통과. `x86_64-w64-mingw32-objdump -p build/win/SoundMirror.exe | grep "DLL Name"` 결과에 시스템 DLL만 있어야 한다.
- [ ] **Step 2:** 적대적 리뷰 워크플로를 돌린다. 리뷰 관점은 WASAPI·COM, 실시간 DSP, Win32 GUI, 동시성, 빌드·CI이고, 관점마다 발견을 검증한다. 확인된 문제를 고치고 Step 1을 반복한다.
- [ ] **Step 3:** `gh repo create psinserver-jpg/sound-mirror --private --description "윈도우에서 소리를 두 출력 장치로 동시에 내보내는 프로그램 (캡쳐보드 + 이어폰)" --source . --remote origin --push`
- [ ] **Step 4:** `gh run watch`로 CI를 확인하고, 실패하면 원인을 고쳐 push한다. `linux`, `windows`는 반드시 녹색이어야 한다. `e2e`는 결과를 확인하고, 실패하면 원인을 기록한다.
- [ ] **Step 5:** `git tag v1.0.0 && git push origin v1.0.0` → release 워크플로가 녹색이고, `gh release view v1.0.0`에 `SoundMirror.exe`가 있어야 한다.

---

## 구현 중 바뀐 점

위 본문은 처음 계획을 그대로 두었다. 구현하면서 계획과 다르게 만든 곳과 그 까닭을 여기 적는다. 바뀐 곳의 본문에는 이 절을 가리키는 말을 붙였다.

1. **Task 6 파이프라인: 맞추는 기준.**
   - 흐름 시작, 넘침, 다시 맞추기를 모두 "이번 render가 `need`(= `frames × nominalStep × (1 + adjust)`)만큼 꺼낸 뒤 `total` = 목표"가 되게 맞춘다. 맞춘 그 render는 보정 0(`setRatioAdjust(0)`)으로 꺼낸다.
   - 까닭: 클럭 보정 제어기는 pull 뒤의 `total`을 잰다. 계획서 순서 그대로 pull 전 값으로 맞추면 render 한 번 분량(보통 10ms, 장치가 굶은 뒤에는 25ms)이 모자라서, 멈춤 뒤 곧바로 underrun이 나고 제어기가 가짜 오차로 출발한다. 계획서 순서로는 시뮬레이션 3개가 실패했고, 통과 여부도 seed에 따라 흔들렸다.
2. **`DriftController::resetFill` 추가.**
   - 넘침, 다시 맞추기, 흐름 재시작 때 `reset`(적분 0) 대신 `resetFill`을 부른다. 필터만 지금 채움으로 맞추고, 적분(지금까지 배운 클럭 차이)은 그대로 둔 채 adjust를 다시 계산한다.
   - 까닭: 같은 두 장치라 클럭 차이는 그대로다. 적분을 지우면 적분 시간 상수(60초) 동안 다시 배우느라 채움이 비례항만큼 처진다.
3. **적대적 리뷰(Task 12 Step 2) 뒤 고친 것.** 괄호 안은 리뷰 ID다. ID가 없는 항목은 이 문서를 고칠 때 ID를 전달받지 못한 것이다.
   - 엔진(`src/win`):
     - 세션 중 장치 알림이 오면 오디오 스레드에서 장치 전체를 열거하지 않고, 원본·대상 장치 상태와 기본 장치 ID만 확인한다. 입력(캡처) 장치 알림은 무시한다.
     - 경로가 바뀔 때도 페이드아웃한다. 원본 장치를 뽑을 때의 페이드아웃은 6 참고.
     - 같은 실패로 다시 시도할 때 남기는 기록을 줄인다. 조용한 재시도의 열기 기록은 6 참고.
   - 엔진·시뮬레이터 공통 `LagGuard`와 리샘플러 탭 수 (DSP-1, ENG-5, DSP-4):
     - 세션마다 처음 1초(첫 측정부터)는 lag를 재기만 하고 0을 쓴다. 범위 검사는 이때도 한다. 그동안의 끊김은 lag 탓이 아니므로 세지 않는다.
     - lag 상한은 `목표 버퍼 − 2ms`다. 상한을 넘거나, 측정 기간이 지나 lag를 쓰는 동안 10초 안에 끊김이 두 번 나면 그 세션은 lag 0으로 돈다.
     - 파이프라인 목표 채움은 `설정 목표 + 리샘플러 lookahead(taps/2)`다. 그래서 다음 render에 lookahead를 빼고도 설정 목표만큼 여유가 남는다.
     - 까닭: 세션을 시작하자마자 lag를 쓰면 흐름이 버퍼를 lag만큼 덜 쌓은 채 시작하고, 곧이어 범위 밖 값을 보고 끄면 그만큼 모자라 끊겼다(타임스탬프가 10ms 이른 시뮬레이션에서 seed 10개 가운데 4개). 또 목표가 설정 목표뿐이면 실제 여유가 lookahead만큼 줄어, lookahead가 4ms인 8kHz 입력의 '짧게'에서 패킷이 둘씩 묶여 오면 끊겼다.
     - 리샘플러 탭 수는 세션마다 `64 × ceil(원본 레이트 / 대상 레이트 − 0.15)`, 최대 256이다.
   - 코어(`src/core`, `tests`):
     - 다운믹스 정규화와 피크 리미터 (DSP-2): Task 3 규칙 참고.
     - 시뮬레이터가 lag 치우침, 패킷 묶음 도착, `LagGuard`를 흉내 낸다.
   - 화면(`src/app`):
     - 상태 줄 지연을 ms 정수로 보인다(`동작 중 · 지연 약 45ms · 끊김 0회`).
     - 원본이 윈도우 기본 출력 장치를 따라갈 때의 SameDevice 문구를 따로 둔다 (SCN-2).
     - 이름이 같은 장치는 목록에서 ` [#xxxx]`로 구별한다. 장치 ID가 바뀌어도 이름이 같고 저장된 장치와 함께 연결된 적이 없는 활성 장치가 하나뿐이면 그 장치로 다시 연결하고, 아니면 목록에서 다시 고르라고 알린다 (SCN-1). 함께 연결된 적이 있는지는 peers로 판단한다(6 참고).
     - 설정 파일을 읽지 못하면 `SoundMirror.ini.bak`(이미 있으면 덮어쓰지 않고 `SoundMirror.ini.YYYYMMDD-HHMMSS.bak`)으로 남겨 두고 처음 설정으로 시작한다(6 참고).
     - 종료 직후 다시 실행하는 경우를 처리한다.
     - 소리를 보내지 않는 채로 트레이에 있을 때 풍선으로 알린다.
     - 버전 번호를 `src/app/version.h`에 둔다. 버전을 바꿀 때는 `SM_VERSION_MAJOR`·`SM_VERSION_MINOR`·`SM_VERSION_PATCH`, `SM_VERSION_STR`, `SM_VERSION_FILE_STR`(= `SM_VERSION_STR` + `.0`) 다섯 줄을 함께 바꾼다. 어긋나면 빌드가 멈춘다(6 참고).
     - 새 문구는 '화면 문구' 표에 반영했다.
   - 시험 도구·CI·문서:
     - smtest 톤 진폭 (BLD-2): e2e와 volume-probe는 원본 모든 채널에 같은 톤을 내고, 채널 매핑의 행 이득 합으로 톤 진폭을 정한다. `row0` = 대상 0번 채널의 행 이득 합, `rowPeak` = 대상 채널 행 이득 합의 최댓값. `toneAmp = rowPeak > 0 ? min(0.25, 0.5 / rowPeak) : 0.25`, e2e의 기대 진폭 = `toneAmp × row0`. 어느 대상 채널도 0.5를 넘지 않아 클리핑이나 리미터에 닿지 않는다. `row0 == 0`이면 e2e는 준비 실패(2), volume-probe는 잴 것이 없어 0으로 끝낸다.
     - smtest DeviceInUse 진단: e2e와 volume-probe에서 엔진이 `Running`에 이르지 못하고 코드가 `DeviceInUse`이면, 엔진을 멈추고 원본 톤이 도는 상태에서 대상에 공유 모드 렌더 스트림(`Activate` → `GetMixFormat` → `Initialize(SHARED, 0, 100ms)` → `Start`)을 따로 열어 단계마다 HRESULT를 출력한다. `AUDCLNT_E_DEVICE_IN_USE`이면 원본 톤을 멈추고 한 번 더 열어 본 뒤 `SKIP` 설명을 출력하고 종료 코드 3(건너뜀)으로 끝낸다. 대상이 열리면 SoundMirror 쪽 문제일 수 있으니 지금처럼 실패(1)다.
     - `ci.yml`: e2e, same-device, volume-probe 단계에 `--log e2e-logs\<명령>.log`를 주고(폴더는 미리 만든다), 마지막 `if: always()` 단계에서 그 기록을 출력한다. smtest 종료 코드 3은 단계 성공으로 두고 `::warning::` 주석을 남긴다. 1, 2는 그대로 실패다.
     - `release.yml` (BLD-3): 빌드 전에 태그가 `v` + `SM_VERSION_STR`과 같고, `docs/release-notes.md` 첫 줄이 `# SoundMirror <태그>`인지 확인한다. 다르면 실패로 끝낸다. `version.h`의 버전 매크로 다섯 개가 서로 맞는지도 함께 확인한다(6 참고).
     - README·릴리스 노트: 상태 줄 예시와 OBS 싱크 예시(`-45 ms`)를 새 형식으로 바꾸고, 상태 줄 안내 표에 새 문구 2개를 넣었다. SameDevice 안내와 문제 해결은 방향(기본 방향, 바꾼 방향)과 관계없이 읽히게 고쳤다 (SCN-2). 다른 포트에 꽂을 때 (SCN-1), 소리를 보내는 동안의 절전 (ENG-4, SCN-3), 다운믹스 소리 크기 (DSP-2), ` [#xxxx]` 구별, `src/app/version.h` 안내를 더했다.
4. **해당 없음·반박된 리뷰.**
   - BLD-1(`CHECK(true)`가 MSVC C4127 경고를 낸다): CI의 MSVC `/W4 /WX` 빌드와 109개 테스트가 통과해 해당 없다.
   - SCN-9(README의 OBS 메뉴 이름): 검증에서 반박됐다.
5. **만들지 않은 것.** ENG-4·SCN-3의 '쉬기' 상태(오래 무음이면 스트림을 멈춰 윈도우 자동 절전을 막지 않게 함)는 만들지 않았다. 대신 README에 소리를 보내는 동안에는 자동 절전이 안 될 수 있으니 녹화가 끝나면 트레이 메뉴에서 `중지`나 `종료`를 누르라고 적었다.
6. **코드 리뷰 뒤 고친 것.** 3의 적대적 리뷰 다음에 한 코드 리뷰에서 확인된 것이다. 괄호 안은 리뷰 ID다.
   - 버전 매크로 일치 확인 (APP-R3, TD-R1, X-R1):
     - exe 버전 리소스의 `FILEVERSION`·`PRODUCTVERSION`은 `SM_VERSION_MAJOR`·`MINOR`·`PATCH`에서, `FileVersion`·`ProductVersion` 문자열은 `SM_VERSION_FILE_STR`에서, 시작 기록과 `release.yml` 확인은 `SM_VERSION_STR`에서 값을 가져온다. 그런데 이 다섯 매크로가 서로 맞는지 보는 곳이 없었고, README와 이 문서는 `SM_VERSION_STR`만 바꾸라고 안내했다. 그대로 따르면 태그 확인은 통과하고 exe 속성의 버전은 예전 값으로 남는다.
     - `src/app/version.h`의 `#ifndef RC_INVOKED` 블록에 `static_assert` 두 개를 둔다. `SM_VERSION_STR`은 세 숫자 매크로를 문자열로 만들어 `.`으로 이은 값과 같아야 하고, `SM_VERSION_FILE_STR`은 `SM_VERSION_STR ".0"`과 같아야 한다. rc.exe와 windres는 이 블록을 보지 않으므로 `#` 문자열화가 자원 컴파일러에 닿지 않는다. `main_window.cpp`와 `tools/check_win_headers.cpp`가 이 헤더를 include하므로 `make win`, `make check-win-headers`, MSVC 빌드가 어긋나면 멈춘다.
     - `release.yml` '버전 확인' 단계도 빌드 전에 다섯 매크로를 정규식으로 읽어 같은 두 조건을 확인하고, 다르면 `::error::`를 남기고 실패한다.
     - README의 '버전' 안내와 이 문서의 버전 안내(Task 11 `release.yml`, 3의 화면 항목과 `release.yml` 항목)를 다섯 줄을 함께 바꾸라는 내용으로 고쳤다.
   - 원본 장치를 뽑을 때도 페이드아웃 (ENG-R3):
     - 전에는 장치 변경 알림(wake)이 먼저 오면 페이드아웃이 죽은 원본의 `GetNextPacketSize`에서 먼저 실패해 램프를 한 프레임도 쓰지 못했다. 렌더 이벤트가 먼저 오면 원본 단계에서 바로 오류로 끝났다. 어느 쪽이든 `Stop`이 사용자 볼륨으로 써 둔 대상 큐를 중간에서 끊어 녹화에 '틱' 소리가 남았다.
     - 이제 페이드아웃 중에 원본 쪽 단계(캡처 비우기, 캡처 지연, 무음 유지)가 실패하면 원본이 빠진 것으로 본다(`sourceGone`). 원본 단계를 건너뛰고(lag 0) 파이프라인에 남은 소리로 20ms 램프를 쓴다. 소리가 모자라면 underrun의 2ms 꼬리 페이드 뒤 무음이 된다.
     - 페이드아웃 중이 아닐 때 원본 쪽 단계가 장치 없음 오류로 실패하고 대상이 아직 활성(`GetState`)이면, 페이드아웃한 뒤 같은 오류(`HRESULT`, 단계)로 끝낸다. 실패한 주기에 건너뛴 대상 쓰기는 페이드아웃이 곧바로 한다(렌더 이벤트를 다시 켠다). 렌더 목표가 장치 주기의 2배보다 작으면 한 주기를 건너뛰는 동안 대상이 굶기 때문이다. 대상 쪽 실패는 지금처럼 바로 끝낸다.
   - 원본이 빠진 페이드아웃의 끊김 집계 (ENG-N1):
     - 페이드아웃은 '쓴 양 - 쓰기 전 padding'이 30ms 이상이 되어야 끝난다. 그래서 원본이 빠진 페이드아웃은 남은 소리보다 많이 써야 하고, render에서 모자람이 반드시 한 번 난다(시뮬레이션의 모든 조합에서 정확히 1회). 이 값이 끊김 누계에 더해져 장치를 다시 꽂으면 상태 줄이 '끊김 1회'로 보였다. 녹화에는 들리지 않는데도 README 안내를 따라 지연을 늘리게 될 수 있었다.
     - 그래서 `Session`에 `underrunsAtGone`을 둔다. 페이드아웃 중 원본 쪽 단계가 처음 실패해 `sourceGone`을 켤 때 그때의 모자람 누계를 적는다. 상태 줄의 끊김, 끝난 세션들의 끊김 누계, '세션 끝' 기록의 모자람은 `sourceGone`이면 이 값을, 아니면 파이프라인 누계를 쓴다(`countedUnderruns`). 원본이 빠진 뒤의 모자람은 원본이 끊겨 남은 소리를 다 쓴 것이라 끊김이 아니다. 원본이 빠진 뒤 `LagGuard`에 모자람을 알리지 않는 것과 같은 까닭이다. 진단을 위해 '세션 끝' 기록에는 `, 원본이 빠진 뒤 모자람 N회는 세지 않음`을 덧붙인다.
     - 한계: wake가 먼저 왔는데 윈도우가 원본 스트림을 늦게 무효화하면 `sourceGone`이 켜지기 전에 난 모자람은 그대로 센다. 실제 장치에서 확인하지 못했다.
   - 조용한 재시도의 열기 기록 (ENG-R1, ENG-R2):
     - 조용한 재시도로 연 세션이 `Running`이 되면 그 주기 직후에 미뤄 둔 세션 열기 기록을 한 번 남긴다 (ENG-R1). 전에는 세션이 끝날 때에야 남겼다. 그래서 회복해 도는 동안 장치 ID, 형식, 주기, 목표 버퍼, 탭 수, lag 상한이 기록에 없었고, 강제 종료되면 끝내 남지 않았다. 오디오 루프 안에서 기록을 쓰는 예외다. 다만 세션마다 한 번이고, 그때 파이프라인은 보통 아직 priming이라 무음을 낸다.
     - 경로를 기다리거나 장치 열거자를 만들지 못한 뒤의 첫 시도는 조용한 재시도로 보지 않는다 (ENG-R2). 전에는 '실패 → 대기 중 대상을 뽑았다 꽂음 → 같은 실패'이면 그 시도의 열기 기록, 세션 끝, 오류 줄이 모두 생략돼 기록이 0줄이었다.
   - 리미터 이득을 1에서 다시 시작 (CORE-R1, CORE-N1):
     - 다운믹스 피크 리미터 이득은 `configure`·`reset`에 더해, 5ms 페이드인을 시작할 때(`startFadeIn`: 흐름 시작, 넘침, 다시 맞추기) 1로 되돌린다. 페이드인은 늘 끊긴 뒤 새로 시작하는 소리라 그 전 이득을 이어 갈 까닭이 없다. 리미터 공격은 프레임 단위로 바로 걸리므로 1에서 시작해도 상한 0.98을 넘지 않는다.
     - 까닭: priming 동안에는 render가 무음을 쓰고 바로 끝나 리미터가 돌지 않는다. 엔진은 `reset()`을 부르지 않으므로, 다운믹스에서 큰 소리, 패킷 끊김, 작은 소리 순으로 오면 underrun 때 눌린 이득이 그대로 남아 다시 시작한 소리가 처음 수백 ms 동안 작게 나갔다(0.9 톤 뒤 0.1 톤으로 재면 페이드인 직후 0.61배, 300ms 뒤 0.99배). 처음 고칠 때(CORE-R1)는 priming에서 흐름을 시작할 때만 1로 되돌렸다. 그런데 render 스레드가 멈춰 대상 장치가 굶으면 엔진이 `noteDiscontinuity`를 부르고, 파이프라인은 흐르는 채로 다시 맞추기(또는 넘침) 경로에서 목표까지 버리고 페이드인한다. 멈춘 동안에는 리미터가 돌지 않아 눌린 이득이 그대로 이어졌다(CORE-N1). 그래서 1로 되돌리는 일을 `startFadeIn()`으로 옮겼다.
     - 회귀 테스트: `pipeline_downmix_limiter_restarts_at_unity_after_underrun`, `pipeline_downmix_limiter_restarts_at_unity_after_resync`, `pipeline_downmix_limiter_restarts_at_unity_after_overflow`. 페이드인 직후 이득이 ±0.5% 안인지 본다.
     - 다시 맞추기 요청이 와도 쌓인 양이 목표 + 5ms 이하면 버리지 않으므로 이득을 이어 간다. 이때는 소리가 끊기지 않고 이어지므로 리미터의 정상 동작으로 본다.
   - 테스트 정리 (CORE-R2): `pipeline_biased_lag_underruns_without_guard`의 `CHECK(!r.lagOff)`는 안전장치를 끈 시뮬레이션에서 늘 참이었다. 그래서 bias 10ms가 raw lag에 실렸는지 보도록 바꿨다(`minRawLagMs >= 9`, 실측 10.02..20.98ms, bias 0이면 0.02ms).
   - 같은 이름 장치를 옮겨 꽂은 장치로 오인하지 않기 (APP-R1, APP-N1, APP-N2):
     - 문제: 이름만으로는 다른 포트에 옮겨 꽂은 장치와 같은 모델 쌍둥이(USB 동글 둘, 모니터 HDMI 오디오 둘, 캡쳐보드 EDID 패스스루)를 구별할 수 없다.
     - 그래서 고른 장치(대상, 고정 원본)마다 peers를 기억한다. 설정 키는 `TargetPeers`·`SourcePeers`이고, ID를 `|`로 잇고 최대 32개(`kMaxDevicePeers`)를 둔다. peers = 저장된 장치 자신의 ID(연결된 채로 본 적 있음 표시) + 저장된 장치와 동시에 연결돼 있었고 그때 정규화한 이름이 같았던 장치(쌍둥이) ID. 판단 로직(`normalizeDeviceName` 포함)은 `core/device_match`에 두어 호스트에서 테스트한다.
     - 장치 목록을 읽을 때마다 `notePeers(…, savedName)`로 고친다. 기준 이름은 저장된 장치가 연결돼 있으면 지금 이름, 아니면 저장된 이름이다. 쌍둥이로 기록된 장치가 지금 다른 이름으로 연결돼 있으면 뺀다(저장된 장치가 빠져 있어도). 저장된 장치가 연결돼 있으면 그 ID와 기준 이름과 같은 장치만 더한다. 한도를 넘으면 저장된 장치와 지금 연결된 장치를 남기고 오래된 것부터 버린다.
     - 저장된 ID가 목록에 없을 때는 `findMovedDevice`가 다음을 모두 만족하는 장치로만 다시 연결한다: 저장된 ID가 peers에 있다(본 적 있음), 정규화한 이름이 같다, peers에 없다, 그런 활성 장치가 정확히 하나다, 다른 칸 장치가 아니다. 본 적이 없으면(설정 파일을 직접 고친 경우, 연결 안 된 장치를 고른 경우 등) 바꾸지 않고, 상태 줄 안내(`sameNameDeviceElsewhere`)는 같은 이름 장치를 모두 센다. 본 적이 있으면 상태 줄 안내도 쌍둥이를 세지 않으므로, 쌍둥이만 연결돼 있으면 엔진 메시지(TargetMissing·SourceMissing)가 보인다.
     - 옮겨 꽂은 장치로 다시 연결할 때는 `notePeersAfterMove`로 옛 ID를 빼고 새 ID 기준으로 기록한다. 쌍둥이 기록은 그대로 둔다. 그래서 원래 포트로 되돌리면 옛 ID로 다시 찾는다.
     - 사용자가 직접 고르면 peers를 지금 목록으로 새로 잡는다(`peersFromActive`: 연결돼 있으면 [그 ID, 함께 연결된 같은 이름 장치], 아니면 빈 목록). 기본 장치 따라가기로 바꾸면 `sourcePeers`를 비운다.
     - 처음(APP-R1)에는 peers에 '저장된 장치와 동시에 연결돼 있던 모든 장치 ID'를 두었다. 이름이 다른 장치까지 넣으면 두 문제가 생겼다. 첫째, 블루투스 재페어링·USB 포트별 새 ID·가상 장치처럼 이름이 다른 ID가 쌓이면 가장 먼저 기록된 쌍둥이가 한도(32)에 밀려났고, 그 직후 저장된 장치를 뽑으면 쌍둥이로 다시 연결됐다(APP-N1). 둘째, 그래픽카드 HDMI 출력처럼 ID는 그대로이고 이름이 연결된 디스플레이를 따르는 엔드포인트가 다른 모니터 이름일 때 함께 기록돼, 나중에 캡쳐보드를 그 출력으로 옮겨도 다시 연결하지도, 상태 줄로 안내하지도 못했다(APP-N2). 그래서 지금의 뜻으로 바꿨다. 설정 키와 형식은 그대로다(배포한 적 없는 키라 뜻만 바꿨다).
   - 읽지 못한 설정 보관이 있던 .bak을 덮어쓰지 않기 (APP-R2): 읽지 못한 설정을 보관할 때 `SoundMirror.ini.bak`이 이미 있으면 덮어쓰지 않고 `SoundMirror.ini.YYYYMMDD-HHMMSS.bak`(지역 시각)로 복사한다. 복사에 성공해야 보관이 끝난다. 실패하면 그 저장을 건너뛰고 다음 저장 때 다시 한다(그사이 원본 설정 파일이 없어졌으면 보관하지 않고 저장한다).
