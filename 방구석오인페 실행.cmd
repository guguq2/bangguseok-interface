@echo off
rem 방구석오인페 실행: 빌드된 SingMode.exe 를 켠다.
rem 설정 %APPDATA%\SingMode\settings.json, 곡 목록 %APPDATA%\SingMode\songs.json
rem 곡 준비·화음·다른 프로그램 소리는 메인 창에서 고른다. 자세한 것은 README.md
setlocal
set "EXE=%~dp0app\build\SingMode_artefacts\Release\SingMode.exe"
if defined SINGMODE_BUILD_DIR set "EXE=%SINGMODE_BUILD_DIR%\SingMode_artefacts\Release\SingMode.exe"
if not exist "%EXE%" (
  echo 방구석오인페가 아직 빌드되지 않았습니다: %EXE%
  echo README.md 의 빌드 순서대로 app\build.cmd 를 먼저 실행하세요.
  echo VB-Cable 이 없으면 처음 설정 2단계에서 알려 줍니다.
  pause
  exit /b 1
)
start "" "%EXE%" %*
