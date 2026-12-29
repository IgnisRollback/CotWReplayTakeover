@echo off
setlocal
cd /d "%~dp0"
set VSWHERE="%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`%VSWHERE% -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set VSDIR=%%i
if not defined VSDIR ( echo MSVC not found & exit /b 1 )
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1

if not exist bin mkdir bin
set MH=third_party\minhook
rem dsound.dll: drop-in proxy, goes next to CotW-Win64-Shipping.exe (Windows and Linux/Proton).
cl /nologo /O2 /MT /EHsc /std:c++17 /LD /I %MH%\include ^
  src\dllmain.cpp src\dsound_proxy.cpp %MH%\src\buffer.c %MH%\src\hook.c %MH%\src\trampoline.c %MH%\src\hde\hde64.c ^
  /Fo:bin\ /Fe:bin\dsound.dll /link /DEF:src\dsound.def user32.lib gdi32.lib msimg32.lib || exit /b 1
rem Same binary under its own name, for loading into a running game with CotWInject.exe (development).
copy /y bin\dsound.dll bin\CotWReplayTakeover.dll >nul || exit /b 1
cl /nologo /O2 /MT /EHsc /std:c++17 src\injector.cpp /Fo:bin\ /Fe:bin\CotWInject.exe || exit /b 1
del bin\*.obj bin\*.exp bin\*.lib 2>nul
echo Built bin\dsound.dll, bin\CotWReplayTakeover.dll and bin\CotWInject.exe
