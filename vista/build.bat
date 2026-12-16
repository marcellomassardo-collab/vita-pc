@echo off
rem Needs Visual Studio 2022 (C++ tools)
for /f "delims=" %%i in ('"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -property installationPath') do call "%%i\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0"
cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /we4715 /we4716 vista.cpp /Fe:..\vista.exe /link /SUBSYSTEM:CONSOLE
del vista.obj 2>nul
