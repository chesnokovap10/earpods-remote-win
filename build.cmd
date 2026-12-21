@echo off
setlocal
cd /d "%~dp0"
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS exit /b 1
call "%VS%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 -no_logo || exit /b 1
if not exist build mkdir build
set "commit=unknown"
if exist .git for /f %%i in ('git rev-parse --short HEAD 2^>nul') do set "commit=%%i"
if not "%commit%"=="unknown" (
    git diff --quiet HEAD -- src tests build.cmd
    if errorlevel 1 set "commit=%commit%-dirty"
)
echo EarPods Remote commit #%commit%
set "flags=/DEARPODS_COMMIT=%commit% /Isrc /nologo /std:c++20 /utf-8 /O2 /MT /EHsc /W4 /permissive- /guard:cf"
rc /nologo /I src /fo build\profiles.res src\profiles.rc || exit /b 1
cl %flags% tests\tests.cpp /Fobuild\tests.obj /Febuild\tests.exe build\profiles.res /link advapi32.lib user32.lib shell32.lib ole32.lib windowsapp.lib cfgmgr32.lib && build\tests.exe || exit /b 1
cl %flags% src\main.cpp src\volume.cpp /Fobuild\ /Febuild\EarPodsRemote.exe build\profiles.res /link /SUBSYSTEM:WINDOWS /ENTRY:wmainCRTStartup /guard:cf advapi32.lib user32.lib shell32.lib wtsapi32.lib taskschd.lib oleaut32.lib windowsapp.lib ole32.lib cfgmgr32.lib
