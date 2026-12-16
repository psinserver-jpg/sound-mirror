#pragma once
// 사용자 설정 <-> SoundMirror.ini ([SoundMirror] 섹션)
#include <string>

#include "core/latency.h"

namespace sm {

struct AppSettings {
    bool followDefaultSource = true;  // 원본 = 윈도우 기본 출력 장치 따라가기
    std::wstring sourceId;            // followDefaultSource가 false일 때 원본 장치 ID
    std::wstring sourceName;          // 연결 안 됐을 때 보여 줄 이름
    std::wstring targetId;            // 보낼 장치 ID
    std::wstring targetName;
    int volumePercent = 100;          // 0..100
    LatencyMode latency = LatencyMode::Normal;
    bool startOnLaunch = true;        // 프로그램을 켜면 바로 시작
    bool trayHintShown = false;       // 트레이 안내 풍선을 이미 보여 줬는지
};

// 키: FollowDefaultSource, SourceId, SourceName, TargetId, TargetName, Volume, Latency(0/1/2),
//     StartOnLaunch, TrayHintShown. 값이 이상하면 그 키만 기본값. Volume·Latency는 범위로 자른다.
// 파일(또는 폴더)이 없으면 처음 실행으로 보고 기본값을 돌려준다. *readFailed는 false.
// 파일이 있는데 읽지 못하면(공유 위반, 권한, 1MB 초과 등) 오류 코드를 기록하고 200ms 간격으로 3번 더 읽어 본다.
// 그래도 안 되면 기본값을 돌려주고 *readFailed를 true로 한다. 이 기본값을 그대로 저장하면 읽지 못한 실제 설정을
// 덮어쓰므로, 호출한 쪽은 첫 저장 전에 원본을 따로 보관해야 한다. readFailed는 nullptr이어도 된다.
AppSettings loadSettings(const std::wstring& iniPath, bool* readFailed);

// 임시 파일에 쓴 뒤 MoveFileExW(MOVEFILE_REPLACE_EXISTING)로 바꾼다. 성공하면 true.
bool saveSettings(const std::wstring& iniPath, const AppSettings& s);

}  // namespace sm
