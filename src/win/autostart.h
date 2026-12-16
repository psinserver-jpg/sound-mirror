#pragma once
// 윈도우 켤 때 자동 실행 (HKCU\Software\Microsoft\Windows\CurrentVersion\Run, 값 이름 "SoundMirror")

namespace sm {

// Run 값이 있고, 그 명령의 exe 경로가 지금 exe 경로와 같으면(대소문자 무시),
// 그리고 작업 관리자 '시작 프로그램' 탭에서 '사용 안 함'이 아니면
// (HKCU\...\Explorer\StartupApproved\Run 값의 첫 바이트가 홀수가 아니면) true.
// exe를 옮긴 뒤라면 false가 되어 체크가 풀린 것으로 보인다.
bool isAutostartEnabled();

// enable: 값 = makeAutostartCommand(exePath()) 로 쓰고 StartupApproved 기록을 지운다.
// false면 Run 값과 StartupApproved 기록을 지운다(없어도 성공).
bool setAutostart(bool enable);

}  // namespace sm
