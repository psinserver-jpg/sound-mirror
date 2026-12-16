#pragma once
// 윈도우 켤 때 자동 실행 (HKCU\Software\Microsoft\Windows\CurrentVersion\Run, 값 이름 "SoundMirror")

namespace sm {

// Run 값이 있고, 그 명령의 exe 경로가 지금 exe 경로와 같으면(대소문자 무시) true.
// exe를 옮긴 뒤라면 false가 되어 체크가 풀린 것으로 보인다.
bool isAutostartEnabled();

// enable: 값 = makeAutostartCommand(exePath()) 로 쓴다. false면 값을 지운다(없어도 성공).
bool setAutostart(bool enable);

}  // namespace sm
