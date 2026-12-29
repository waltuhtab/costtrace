@echo off
rem Build CostTrace with MinGW-w64 (gcc on PATH).
setlocal
if not exist build mkdir build
windres -I assets -i assets\costtrace.rc -o build\costtrace.res.o
if errorlevel 1 exit /b 1
gcc -std=c11 -O2 -Wall -Wextra -DUNICODE -D_UNICODE -s -static -static-libgcc ^
  -o build\costtrace.exe src\core.c src\etw.c src\services.c src\main.c src\gui.c build\costtrace.res.o ^
  -lcomctl32 -lcomdlg32 -lshell32 -ladvapi32 -ltdh -lgdi32 -luser32 -lpsapi
if errorlevel 1 exit /b 1
echo built build\costtrace.exe
