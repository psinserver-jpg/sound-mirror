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
//     StartOnLaunch, TrayHintShown. 파일이 없거나 값이 이상하면 기본값. Volume·Latency는 범위로 자른다.
AppSettings loadSettings(const std::wstring& iniPath);

// 임시 파일에 쓴 뒤 MoveFileExW(MOVEFILE_REPLACE_EXISTING)로 바꾼다. 성공하면 true.
bool saveSettings(const std::wstring& iniPath, const AppSettings& s);

}  // namespace sm
