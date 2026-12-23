@echo off
rem Build SingMode (Release, Ninja). Usage: build.cmd [target ...]
rem juceaide (JUCE's resource tool) crashes on non-ASCII build paths, so when this
rem folder has one, set SINGMODE_BUILD_DIR to an ASCII path (e.g. C:\build\singmode).
setlocal
if not defined SINGMODE_VS_DIR set "SINGMODE_VS_DIR=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools"
set "VSDIR=%SINGMODE_VS_DIR%"
if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "CMAKE=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "NINJA=%VSDIR%\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
rem CMake and Ninja must read MSVC include traces with the same code page.
for /f "tokens=2 delims=:" %%P in ('chcp') do set "SINGMODE_ORIGINAL_CODE_PAGE=%%P"
chcp 65001 >nul || exit /b 1
if "%SINGMODE_BUILD_DIR%"=="" set "SINGMODE_BUILD_DIR=%~dp0build"
"%CMAKE%" -S "%~dp0." -B "%SINGMODE_BUILD_DIR%" -G Ninja "-DCMAKE_MAKE_PROGRAM=%NINJA%" -DCMAKE_BUILD_TYPE=Release %SINGMODE_CMAKE_ARGS%
if errorlevel 1 goto done
if "%~1"=="" (
  "%CMAKE%" --build "%SINGMODE_BUILD_DIR%" -j 12
) else (
  "%CMAKE%" --build "%SINGMODE_BUILD_DIR%" -j 12 --target %*
)
:done
set "SINGMODE_BUILD_RESULT=%ERRORLEVEL%"
if defined SINGMODE_ORIGINAL_CODE_PAGE chcp %SINGMODE_ORIGINAL_CODE_PAGE% >nul
exit /b %SINGMODE_BUILD_RESULT%
