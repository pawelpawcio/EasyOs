@echo off
setlocal EnableExtensions
cd /d "%~dp0"

rem Build everything (always fresh) and start QEMU with the default PS/2 keyboard.
rem   run.bat          - minimal kernel (easyos.iso)
rem   run.bat shell    - optional shell demo (build\shell.iso)
call "%~dp0build.bat"
if errorlevel 1 exit /b 1

set "ISO=easyos.iso"
if /I "%~1"=="shell" set "ISO=build\shell.iso"

set "QEMU="
for /f "delims=" %%I in ('where qemu-system-x86_64 2^>nul') do if not defined QEMU set "QEMU=%%I"
if not defined QEMU if exist "%ProgramFiles%\qemu\qemu-system-x86_64.exe" set "QEMU=%ProgramFiles%\qemu\qemu-system-x86_64.exe"
if not defined QEMU goto :no_qemu

echo Starting QEMU with %ISO% (close the window to exit)...
"%QEMU%" -M pc -m 512M -cdrom "%ISO%" -boot d -vga std -no-reboot
exit /b %errorlevel%

:no_qemu
echo [ERROR] qemu-system-x86_64 was not found.
echo         Install QEMU or add it to PATH, then run:
echo         qemu-system-x86_64 -M pc -m 512M -cdrom easyos.iso -boot d
exit /b 1
