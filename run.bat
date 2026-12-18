@echo off
setlocal EnableExtensions
cd /d "%~dp0"

rem Build everything (always fresh) and start QEMU with the default PS/2 keyboard.
rem   run.bat              - minimal kernel (easyos.iso), no disk
rem   run.bat files        - filesystem example (build\files.iso) + demo disk
rem   run.bat shell        - optional shell demo (build\shell.iso), no disk
rem   run.bat shell disk   - shell demo + demo disk (build\disk.img); run 'setup'
rem                          (or 'format' then 'install') in the shell to install
rem                          EasyOs on the disk
rem   run.bat disk         - minimal kernel + demo disk
rem   run.bat bootdisk     - boot the installed build\disk.img directly with no
rem                          ISO (does not rebuild, so the installed disk stays)
rem "disk" attaches build\disk.img as an IDE disk on the primary master.

set "BOOTDISK=0"
for %%A in (%*) do if /I "%%~A"=="bootdisk" set "BOOTDISK=1"

set "QEMU="
for /f "delims=" %%I in ('where qemu-system-x86_64 2^>nul') do if not defined QEMU set "QEMU=%%I"
if not defined QEMU if exist "%ProgramFiles%\qemu\qemu-system-x86_64.exe" set "QEMU=%ProgramFiles%\qemu\qemu-system-x86_64.exe"
if not defined QEMU goto :no_qemu

if "%BOOTDISK%"=="1" goto :bootdisk

call "%~dp0build.bat"
if errorlevel 1 exit /b 1

set "ISO=easyos.iso"
set "WITH_DISK=0"
for %%A in (%*) do (
    if /I "%%~A"=="shell" set "ISO=build\shell.iso"
    if /I "%%~A"=="files" set "ISO=build\files.iso"
    if /I "%%~A"=="disk" set "WITH_DISK=1"
)

if "%WITH_DISK%"=="1" if not exist "build\disk.img" goto :no_disk

set "DISK_OPT="
if "%WITH_DISK%"=="1" set "DISK_OPT=-drive file=build\disk.img,format=raw,if=ide,index=0,media=disk"

if "%WITH_DISK%"=="1" echo Starting QEMU with %ISO% + build\disk.img (close the window to exit)...
if not "%WITH_DISK%"=="1" echo Starting QEMU with %ISO% (close the window to exit)...
"%QEMU%" -M pc -m 512M -cdrom "%ISO%" -boot d -vga std -no-reboot %DISK_OPT%
exit /b %errorlevel%

:bootdisk
if not exist "build\disk.img" goto :no_installed_disk
echo Starting QEMU from build\disk.img only, no ISO (close the window to exit)...
"%QEMU%" -M pc -m 512M -drive file=build\disk.img,format=raw,if=ide,index=0,media=disk -boot c -vga std -no-reboot
exit /b %errorlevel%

:no_installed_disk
echo [ERROR] build\disk.img was not found.
echo         Run 'run.bat shell disk', type 'setup' (or 'format' and 'install')
echo         in the EasyOs shell, then run 'run.bat bootdisk'.
exit /b 1

:no_disk
echo [ERROR] build\disk.img was not created by build.bat.
echo         Delete build\ and run build.bat again to rebuild the demo disk.
exit /b 1

:no_qemu
echo [ERROR] qemu-system-x86_64 was not found.
echo         Install QEMU or add it to PATH, then run:
echo         qemu-system-x86_64 -M pc -m 512M -cdrom easyos.iso -boot d
exit /b 1
