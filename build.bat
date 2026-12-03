@echo off
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%i in (`call "%%VSWHERE%%" -latest -products * -property installationPath`) do set "VS=%%i"
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul || (echo Visual Studio C++ tools not found & exit /b 1)
if exist app.ico (
  rc /nologo /fo app.res app.rc || exit /b 1
  set RES=app.res
)
rem /guard:cf + /CETCOMPAT: exploit mitigations. /DEPENDENTLOADFLAG:0x800: load our DLLs only from System32.
cl /nologo /O1 /MT /EHsc /W3 /std:c++17 /guard:cf /DNDEBUG LiveWallpaper.cpp %RES% /link /SUBSYSTEM:WINDOWS /guard:cf /CETCOMPAT /DEPENDENTLOADFLAG:0x800 /OUT:LiveWallpaper.exe || exit /b 1
del /q *.obj app.res 2>nul
echo Built LiveWallpaper.exe
