@echo off
rem Build CostTrace with MSVC. Run from a "x64 Native Tools Command Prompt for VS".
setlocal
where cl >nul 2>nul
if errorlevel 1 (
  echo cl.exe not found. Open the "x64 Native Tools Command Prompt for VS" and run this again.
  exit /b 1
)
if not exist build mkdir build

if /i "%~1"=="test" goto test

rc /nologo /I assets /fo build\costtrace.res assets\costtrace.rc
if errorlevel 1 exit /b 1

cl /nologo /O2 /W3 /std:c11 /DUNICODE /D_UNICODE /Fe:build\costtrace.exe /Fo:build\ ^
  src\core.c src\etw.c src\services.c src\main.c src\gui.c build\costtrace.res ^
  user32.lib gdi32.lib advapi32.lib tdh.lib shell32.lib comctl32.lib comdlg32.lib psapi.lib
if errorlevel 1 exit /b 1
echo built build\costtrace.exe
exit /b 0

:test
cl /nologo /O2 /W3 /std:c11 /Fe:build\test_core.exe /Fo:build\ tests\test_core.c src\core.c
if errorlevel 1 exit /b 1
build\test_core.exe
if errorlevel 1 exit /b 1
cl /nologo /O2 /W3 /std:c11 /Fe:build\test_record.exe /Fo:build\ tests\test_record.c src\core.c
if errorlevel 1 exit /b 1
build\test_record.exe
exit /b %errorlevel%
