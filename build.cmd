@echo off
setlocal
cd /d "%~dp0"
for /f "usebackq tokens=*" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
if not exist bin mkdir bin
cl /nologo /std:c++20 /utf-8 /EHsc /O1 /MT /W4 /DUNICODE /D_UNICODE main.cpp /Fobin\ /Febin\BingWallLite.exe /link /opt:ref /opt:icf user32.lib shell32.lib advapi32.lib ole32.lib windowsapp.lib windowscodecs.lib winhttp.lib iphlpapi.lib
