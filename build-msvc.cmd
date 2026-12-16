@echo off
rem SoundMirror MSVC 빌드 스크립트 (GitHub Actions와 직접 빌드에서 쓴다).
rem 결과물: build\msvc 폴더의 SoundMirror.exe, smtest.exe, run_tests.exe .
rem 필요한 것: Visual Studio 2022 이상 또는 Build Tools의 C++ 데스크톱 개발 구성 요소.
rem 사용법: 어느 폴더에서든 build-msvc.cmd 를 실행한다. 실패하면 종료 코드 1.
rem 주의: cmd는 이 파일을 콘솔 코드 페이지로 읽는다. 그래서 명령과 화면 출력은 ASCII만 쓰고.
rem       한국어 주석은 rem 줄에만 두고 줄 끝을 마침표 같은 ASCII 글자로 끝낸다.
rem       (한국어 코드 페이지에서 UTF-8 글자가 줄바꿈을 삼키지 않게 하려는 것이다.)

setlocal EnableExtensions DisableDelayedExpansion

rem 이 파일이 있는 폴더(저장소 루트)로 가서 상대 경로로 빌드한다.
rem 폴더 경로는 처음에 ROOT에 저장한다. 현재 폴더가 바뀐 뒤에 다시 구하면 틀릴 수 있다.
set "ROOT=%~dp0"
pushd "%ROOT%"
if errorlevel 1 exit /b 1

set "OUT=build\msvc"
set "CFLAGS=/nologo /std:c++17 /utf-8 /EHsc /O2 /MT /W4 /WX /permissive- /MP /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_WIN32_WINNT=0x0A00 /DWINVER=0x0A00 /D_CRT_SECURE_NO_WARNINGS /Isrc"
set "LIBS=ole32.lib uuid.lib avrt.lib comctl32.lib shell32.lib user32.lib gdi32.lib advapi32.lib"

rem 이전 결과를 지우고 대상별 obj 폴더를 만든다. 소스 basename이 겹치지 않아야 한다.
if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%\obj\SoundMirror" "%OUT%\obj\smtest" "%OUT%\obj\run_tests"
if errorlevel 1 goto :fail

rem 1. vswhere로 C++ x64 도구가 있는 Visual Studio를 찾는다.
rem    for /f 대신 파일로 받는다. 경로의 (x86) 괄호와 따옴표 처리 문제를 피하려는 것이다.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto :no_vswhere
"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath > "%OUT%\vs-path.txt"
if errorlevel 1 goto :no_vs
set "VSDIR="
set /p VSDIR=<"%OUT%\vs-path.txt"
if not defined VSDIR goto :no_vs
set "VCVARS=%VSDIR%\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" goto :no_vs
echo [build-msvc] Visual Studio: %VSDIR%

rem    vcvars64.bat로 64비트 빌드 환경을 연다. 종료 코드 대신 cl과 rc가 실제로 보이는지로 판단한다.
call "%VCVARS%"
rem    vcvars가 현재 폴더를 사용자 source 폴더로 바꿀 수 있어서 저장소 루트로 돌아온다.
cd /d "%ROOT%"
where cl.exe >nul 2>nul
if errorlevel 1 goto :no_tools
where rc.exe >nul 2>nul
if errorlevel 1 goto :no_tools

rem 2. 리소스 (대화상자, 아이콘, 매니페스트, 버전 정보). icon.ico와 app.manifest는 /I src\app 에서 찾는다.
echo [build-msvc] rc src\app\app.rc
rc /nologo /I src\app /fo "%OUT%\app.res" src\app\app.rc
if errorlevel 1 goto :fail

rem 3. 대상마다 따로 컴파일하고 링크한다. cl이 *.cpp 를 직접 펼친다.
rem    SoundMirror.exe: 매니페스트는 리소스에 이미 들어 있으므로 링커는 만들지 않는다 (/MANIFEST:NO).
echo [build-msvc] cl SoundMirror.exe
cl %CFLAGS% /Fobuild\msvc\obj\SoundMirror\ /Febuild\msvc\SoundMirror.exe src\core\*.cpp src\win\*.cpp src\app\*.cpp build\msvc\app.res /link /SUBSYSTEM:WINDOWS /MANIFEST:NO %LIBS%
if errorlevel 1 goto :fail

rem    smtest.exe: CI 종단 간 테스트 도구 (콘솔).
echo [build-msvc] cl smtest.exe
cl %CFLAGS% /Fobuild\msvc\obj\smtest\ /Febuild\msvc\smtest.exe src\core\*.cpp src\win\*.cpp tools\smtest\*.cpp /link /SUBSYSTEM:CONSOLE %LIBS%
if errorlevel 1 goto :fail

rem    run_tests.exe: 코어 단위 테스트 (콘솔). 코어는 윈도우 API를 쓰지 않아 라이브러리가 필요 없다.
echo [build-msvc] cl run_tests.exe
cl %CFLAGS% /Fobuild\msvc\obj\run_tests\ /Febuild\msvc\run_tests.exe src\core\*.cpp tests\*.cpp /link /SUBSYSTEM:CONSOLE
if errorlevel 1 goto :fail

echo [build-msvc] OK
dir /b "%OUT%\*.exe"
popd
endlocal
exit /b 0

:no_vswhere
echo [build-msvc] ERROR: vswhere.exe not found. Install Visual Studio 2022 or later with the C++ desktop workload.
goto :fail

:no_vs
echo [build-msvc] ERROR: no Visual Studio installation with C++ x64 build tools was found.
goto :fail

:no_tools
echo [build-msvc] ERROR: cl.exe or rc.exe is not available after vcvars64.bat.
goto :fail

:fail
echo [build-msvc] FAILED
popd
endlocal
exit /b 1
