#pragma once
// 실행 파일 위치와 설정·기록 파일을 둘 폴더
#include <string>

namespace sm {

std::wstring exePath();       // 지금 실행 중인 exe의 전체 경로
std::wstring exeDirectory();  // exe가 있는 폴더 (끝에 \ 없음)

// exe 폴더에 파일을 만들 수 있으면 exe 폴더, 아니면 %LOCALAPPDATA%\SoundMirror (없으면 만든다).
// 끝에 \ 없음. 결과는 처음 한 번 계산해 기억한다.
std::wstring dataDirectory();

}  // namespace sm
