@echo off
setlocal EnableExtensions
cd /d "%~dp0"

rem ============================================================================
rem  EasyOs dist rebuild
rem
rem  Rebuilds the prebuilt artifacts shipped in dist\ from the sources:
rem    - dist\libeasyos.a   EasyOs library (same flags as build.bat uses)
rem    - dist\easyos.exe    the 'easyos' command line tool
rem  Requires clang + llvm-ar (LLVM) and third_party\limine\limine.h.
rem  Run install.bat afterwards to update the SDK in %LOCALAPPDATA%\EasyOs.
rem
rem  Usage:  dist.bat
rem ============================================================================

set "CLANG="
for /f "delims=" %%I in ('where clang 2^>nul') do if not defined CLANG set "CLANG=%%I"
if not defined CLANG if exist "%ProgramFiles%\LLVM\bin\clang.exe" set "CLANG=%ProgramFiles%\LLVM\bin\clang.exe"
if not defined CLANG goto :no_clang

set "AR="
for /f "delims=" %%I in ('where llvm-ar 2^>nul') do if not defined AR set "AR=%%I"
if not defined AR if exist "%ProgramFiles%\LLVM\bin\llvm-ar.exe" set "AR=%ProgramFiles%\LLVM\bin\llvm-ar.exe"
if not defined AR goto :no_ar

if not exist "third_party\limine\limine.h" goto :no_limine_h

set "CFLAGS=-target x86_64-unknown-none-elf -std=c11 -O2 -g -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie -fno-common -fno-asynchronous-unwind-tables -fno-unwind-tables -m64 -march=x86-64 -mno-80387 -mno-mmx -mno-sse -mno-sse2 -mno-red-zone -mcmodel=kernel -ffunction-sections -fdata-sections -Wall -Wextra -Werror -Iinclude -Ithird_party/limine"

if not exist "dist" mkdir "dist"
if not exist "dist\obj" mkdir "dist\obj"

echo [1/3] Compiling EasyOs libraries...
"%CLANG%" %CFLAGS% -c "lib\string\string.c"     -o "dist\obj\string.obj"  || goto :failed
"%CLANG%" %CFLAGS% -c "lib\console\console.c"   -o "dist\obj\console.obj" || goto :failed
"%CLANG%" %CFLAGS% -c "lib\input\input.c"       -o "dist\obj\input.obj"   || goto :failed
"%CLANG%" %CFLAGS% -c "lib\keyboard\ps2.c"      -o "dist\obj\ps2.obj"     || goto :failed
"%CLANG%" %CFLAGS% -c "lib\block\block.c"       -o "dist\obj\block.obj"   || goto :failed
"%CLANG%" %CFLAGS% -c "lib\block\ata.c"         -o "dist\obj\ata.obj"     || goto :failed
"%CLANG%" %CFLAGS% -c "lib\fs\fat.c"            -o "dist\obj\fat.obj"     || goto :failed
"%CLANG%" %CFLAGS% -c "lib\easyos\easyos.c"     -o "dist\obj\easyos.obj"  || goto :failed
"%CLANG%" %CFLAGS% -c "lib\easyos\limine.c"     -o "dist\obj\limine.obj"  || goto :failed
"%CLANG%" %CFLAGS% -c "lib\easyos\install.c"    -o "dist\obj\install.obj" || goto :failed

echo [2/3] Archiving dist\libeasyos.a...
"%AR%" rcs "dist\libeasyos.a" "dist\obj\string.obj" "dist\obj\console.obj" "dist\obj\input.obj" "dist\obj\ps2.obj" "dist\obj\block.obj" "dist\obj\ata.obj" "dist\obj\fat.obj" "dist\obj\easyos.obj" "dist\obj\limine.obj" "dist\obj\install.obj"
if errorlevel 1 goto :failed

echo [3/3] Building dist\easyos.exe...
"%CLANG%" -O2 -Wall -Wextra -Werror "tools\easyos.c" -o "dist\easyos.exe" || goto :failed

echo.
echo [OK] dist\libeasyos.a and dist\easyos.exe rebuilt.
echo      Run install.bat to update the SDK in %LOCALAPPDATA%\EasyOs.
exit /b 0

:no_clang
echo [ERROR] clang was not found. Install LLVM or add clang.exe to PATH.
exit /b 1

:no_ar
echo [ERROR] llvm-ar was not found. It ships with LLVM.
exit /b 1

:no_limine_h
echo [ERROR] third_party\limine\limine.h is missing.
echo         Download it from the limine-protocol repository (see
echo         third_party\README.md) and save it as third_party\limine\limine.h.
exit /b 1

:failed
echo.
echo [ERROR] dist rebuild failed. See the messages above.
exit /b 1
