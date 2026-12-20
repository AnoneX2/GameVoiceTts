@echo off
setlocal

where cl >nul 2>&1
if not errorlevel 1 goto :compile

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo [Error] Visual Studio Installer not found. Please install Visual Studio 2022 with C++ Desktop Development.
    exit /b 1
)

for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    set "VSINSTALL=%%i"
)

if not defined VSINSTALL (
    echo [Error] MSVC x64 C++ toolset not found. Please install "Desktop development with C++".
    exit /b 1
)

call "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1

:compile
if not exist "%~dp0build" mkdir "%~dp0build"

cl /nologo /std:c++17 /O2 /Os /MT /EHsc /utf-8 /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX ^
  /W3 /Fo"%~dp0build\\" /Fe"%~dp0GameVoiceTts.exe" ^
  "%~dp0src\main.cpp" ^
  "%~dp0src\config.cpp" ^
  "%~dp0src\audio.cpp" ^
  "%~dp0src\fish_api.cpp" ^
  "%~dp0src\edge_tts.cpp" ^
  "%~dp0src\custom_tts.cpp" ^
  "%~dp0src\settings_dialog.cpp" ^
  /link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /OPT:REF /OPT:ICF ^
  user32.lib gdi32.lib shell32.lib ole32.lib crypt32.lib winhttp.lib comctl32.lib dwmapi.lib propsys.lib ^
  mfplat.lib mfreadwrite.lib mfuuid.lib shlwapi.lib advapi32.lib

if errorlevel 1 exit /b 1
echo Build succeeded: %~dp0GameVoiceTts.exe
