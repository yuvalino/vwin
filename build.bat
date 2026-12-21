@echo off
rem Builds src\vwin\bin\vwin64.dll and tests\bin\grabber.exe and presenter.exe with Visual Studio's 64-bit compiler.
setlocal
set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\2019\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (echo vcvars64.bat not found & exit /b 1)
call "%VCVARS%" >nul || exit /b 1
cd /d "%~dp0"
if not exist build mkdir build
if not exist src\vwin\bin mkdir src\vwin\bin
if not exist tests\bin mkdir tests\bin
cl /nologo /W4 /WX /O2 /MT /LD native\vwin.c native\frames.c /Fobuild\ /Fesrc\vwin\bin\vwin64.dll /link /NOIMPLIB /NOEXP user32.lib dxguid.lib || exit /b 1
cl /nologo /W4 /WX /O2 /MT native\grabber.c /Fobuild\ /Fetests\bin\grabber.exe /link user32.lib || exit /b 1
cl /nologo /W4 /WX /O2 /MT native\presenter.c /Fobuild\ /Fetests\bin\presenter.exe /link user32.lib d3d11.lib dxguid.lib || exit /b 1
echo built.
