@echo off
rem Builds windows\HibouDeNuitDVR.exe (portable, single file, static C runtime).
rem Needs Visual Studio with the "Desktop development with C++" workload.
setlocal
cd /d "%~dp0"

set /p VERSION=<..\VERSION
if defined HIBOU_VERSION set VERSION=%HIBOU_VERSION%
if not defined HIBOU_OUT set HIBOU_OUT=HibouDeNuitDVR.exe
for /f "tokens=1-3 delims=." %%a in ("%VERSION%") do (set VMAJ=%%a& set VMIN=%%b& set VPAT=%%c)

if defined VSCMD_VER goto :haveenv
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR echo Visual Studio C++ introuvable & exit /b 1
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 1
:haveenv

if not exist build mkdir build
rem FFmpeg's H.265 decoder: built once, under WSL (build\ffmpeg can be deleted to build it again).
if not exist build\ffmpeg\avutil.lib (
    set "WSLENV=INCLUDE:LIB"
    wsl -e bash ./build-ffmpeg.sh || (echo FFmpeg : echec & exit /b 1)
)
rc /nologo /DVER_MAJOR=%VMAJ% /DVER_MINOR=%VMIN% /DVER_PATCH=%VPAT% /DVER_STRING=\"%VERSION%\" /fo build\app.res res\app.rc || exit /b 1

cl /nologo /O2 /MT /EHsc /std:c++17 /utf-8 /W3 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN ^
   /D_WIN32_WINNT=0x0A00 /DAPP_VERSION=L\"%VERSION%\" /Ibuild\ffmpeg\include /Fobuild\ %HIBOU_CFLAGS% /Fe:"%HIBOU_OUT%" ^
   src\main.cpp src\dvr_client.cpp src\video_channel.cpp src\settings.cpp src\settings_dialog.cpp src\updater.cpp src\layout.cpp ^
   src\perf.cpp src\perf_source.cpp src\rtsp_client.cpp src\ptz_client.cpp ^
   build\app.res ^
   /link /SUBSYSTEM:WINDOWS ws2_32.lib bcrypt.lib mfplat.lib mfuuid.lib wmcodecdspuuid.lib d2d1.lib dwrite.lib ^
   winhttp.lib crypt32.lib comctl32.lib ole32.lib oleaut32.lib user32.lib gdi32.lib shell32.lib ^
   pdh.lib iphlpapi.lib dxgi.lib advapi32.lib comdlg32.lib ^
   build\ffmpeg\avcodec.lib build\ffmpeg\avutil.lib || exit /b 1

echo.
echo OK : %HIBOU_OUT% (version %VERSION%)
