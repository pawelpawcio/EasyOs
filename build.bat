@echo off
setlocal EnableExtensions
cd /d "%~dp0"

rem ============================================================================
rem  EasyOs build script
rem  Compiles the libraries and the example kernels with Clang/LLD for x86_64,
rem  packs the libraries into build\libeasyos.a and creates the bootable ISO
rem  images easyos.iso, build\files.iso and build\shell.iso with Limine
rem  (BIOS + UEFI). Also builds tools\mkdisk.exe and the demo disk image
rem  build\disk.img, and generates build\limine-bios.bin with tools\mkboot.c
rem  (the Limine BIOS boot blob used by the kernel's easyos_install).
rem  Limine itself is not bundled: see third_party\README.md and the
rem  "Getting Limine" section of README.md.
rem
rem  Usage:  build.bat          build everything
rem          build.bat clean    remove build outputs and easyos.iso
rem ============================================================================

if /I "%~1"=="clean" goto :clean
if /I "%~1"=="help" goto :usage
if /I "%~1"=="--help" goto :usage
if /I "%~1"=="-h" goto :usage

echo ============================================================
echo  easyOs build - kernel, libraries and Limine ISO
echo ============================================================
echo.

rem --- Locate the toolchain ---------------------------------------------------
set "CLANG="
for /f "delims=" %%I in ('where clang 2^>nul') do if not defined CLANG set "CLANG=%%I"
if not defined CLANG if exist "%ProgramFiles%\LLVM\bin\clang.exe" set "CLANG=%ProgramFiles%\LLVM\bin\clang.exe"
if not defined CLANG goto :no_clang

set "LLD="
for /f "delims=" %%I in ('where ld.lld 2^>nul') do if not defined LLD set "LLD=%%I"
if not defined LLD if exist "%ProgramFiles%\LLVM\bin\ld.lld.exe" set "LLD=%ProgramFiles%\LLVM\bin\ld.lld.exe"
if not defined LLD goto :no_lld

set "AR="
for /f "delims=" %%I in ('where llvm-ar 2^>nul') do if not defined AR set "AR=%%I"
if not defined AR if exist "%ProgramFiles%\LLVM\bin\llvm-ar.exe" set "AR=%ProgramFiles%\LLVM\bin\llvm-ar.exe"
if not defined AR goto :no_ar

set "XORRISO="
for /f "delims=" %%I in ('where xorriso 2^>nul') do if not defined XORRISO set "XORRISO=%%I"
if not defined XORRISO if exist "%LOCALAPPDATA%\Cosmos\Tools\xorriso\xorriso.exe" set "XORRISO=%LOCALAPPDATA%\Cosmos\Tools\xorriso\xorriso.exe"
if not defined XORRISO if exist "%ProgramFiles%\xorriso\xorriso.exe" set "XORRISO=%ProgramFiles%\xorriso\xorriso.exe"
if not defined XORRISO goto :no_xorriso

if not exist "third_party\limine\limine.exe" goto :no_limine
if not exist "third_party\limine\limine-bios.sys" goto :no_limine
if not exist "third_party\limine\limine-bios-cd.bin" goto :no_limine
if not exist "third_party\limine\limine-uefi-cd.bin" goto :no_limine
if not exist "third_party\limine\BOOTX64.EFI" goto :no_limine
if not exist "third_party\limine\limine.h" goto :no_limine_h

echo [tools] clang     : %CLANG%
"%CLANG%" --version | findstr /B /C:"clang version"
echo [tools] ld.lld    : %LLD%
echo [tools] llvm-ar   : %AR%
echo [tools] xorriso   : %XORRISO%
echo.

rem --- Prepare a clean build tree --------------------------------------------
if exist "build" rmdir /s /q "build"
if exist "easyos.iso" del /q "easyos.iso"
if exist "iso_root" rmdir /s /q "iso_root"
if exist "build" goto :cannot_clean

mkdir "build\lib" || goto :failed
mkdir "build\minimal" || goto :failed
mkdir "build\files" || goto :failed
mkdir "build\shell" || goto :failed

rem --- Compiler flags ---------------------------------------------------------
set "CFLAGS=-target x86_64-unknown-none-elf -std=c11 -O2 -g -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie -fno-common -fno-asynchronous-unwind-tables -fno-unwind-tables -m64 -march=x86-64 -mno-80387 -mno-mmx -mno-sse -mno-sse2 -mno-red-zone -mcmodel=kernel -ffunction-sections -fdata-sections -Wall -Wextra -Werror -Iinclude -Ithird_party/limine -Iexamples/shell"
set "ASFLAGS=-target x86_64-unknown-none-elf -g -Iinclude -Ithird_party/limine -Iexamples/shell"

rem --- Libraries --------------------------------------------------------------
echo [1/9] Compiling EasyOs libraries...
call :compile_c "lib\string\string.c" "build\lib\string.obj" || goto :failed
call :compile_c "lib\console\console.c" "build\lib\console.obj" || goto :failed
call :compile_c "lib\input\input.c" "build\lib\input.obj" || goto :failed
call :compile_c "lib\keyboard\ps2.c" "build\lib\keyboard.obj" || goto :failed
call :compile_c "lib\block\block.c" "build\lib\block.obj" || goto :failed
call :compile_c "lib\block\ata.c" "build\lib\ata.obj" || goto :failed
call :compile_c "lib\fs\fat.c" "build\lib\fat.obj" || goto :failed
call :compile_c "lib\easyos\easyos.c" "build\lib\easyos.obj" || goto :failed
call :compile_c "lib\easyos\limine.c" "build\lib\limine.obj" || goto :failed
call :compile_c "lib\easyos\install.c" "build\lib\install.obj" || goto :failed

echo [2/9] Archiving build\libeasyos.a...
"%AR%" rcs "build\libeasyos.a" "build\lib\string.obj" "build\lib\console.obj" "build\lib\input.obj" "build\lib\keyboard.obj" "build\lib\block.obj" "build\lib\ata.obj" "build\lib\fat.obj" "build\lib\easyos.obj" "build\lib\limine.obj" "build\lib\install.obj"
if errorlevel 1 goto :failed

rem --- Host tools and generated data files ------------------------------------
echo [3/9] Building host tools (mkdisk.exe, mkboot.exe) and generated files...
"%CLANG%" -O2 -Wall -Wextra -Werror -Iinclude "tools\mkdisk.c" -o "build\mkdisk.exe"
if errorlevel 1 (
    echo [ERROR] Host compilation of tools\mkdisk.c failed.
    goto :failed
)
"build\mkdisk.exe" "build\disk.img"
if errorlevel 1 goto :failed

"%CLANG%" -O2 -Wall -Wextra -Werror "tools\mkboot.c" -o "build\mkboot.exe"
if errorlevel 1 (
    echo [ERROR] Host compilation of tools\mkboot.c failed.
    goto :failed
)
"build\mkboot.exe" "third_party\limine\limine.exe" "build\limine-temp.img" "build\limine-bios.bin"
if errorlevel 1 goto :failed
if not exist "build\limine-bios.bin" goto :failed

rem --- Minimal example kernel (examples\minimal\main.c) -----------------------
echo [4/9] Compiling and linking the minimal kernel...
call :compile_c "examples\minimal\main.c" "build\minimal\main.obj" || goto :failed

"%LLD%" -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 -z noexecstack --gc-sections -T "lib\easyos\linker.ld" -o "build\easyos.elf" "build\minimal\main.obj" "build\libeasyos.a"
if errorlevel 1 goto :failed
if not exist "build\easyos.elf" goto :failed

echo [5/9] Creating easyos.iso with Limine (BIOS + UEFI)...
call :make_iso "build\easyos.elf" "easyos.iso" || goto :failed

rem --- Filesystem example kernel (examples\files\main.c) ----------------------
echo [6/9] Compiling and linking the filesystem example...
call :compile_c "examples\files\main.c" "build\files\main.obj" || goto :failed

"%LLD%" -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 -z noexecstack --gc-sections -T "lib\easyos\linker.ld" -o "build\files.elf" "build\files\main.obj" "build\libeasyos.a"
if errorlevel 1 goto :failed
if not exist "build\files.elf" goto :failed

echo [7/9] Creating build\files.iso with Limine (BIOS + UEFI)...
call :make_iso "build\files.elf" "build\files.iso" || goto :failed

rem --- Optional shell example (examples\shell) --------------------------------
echo [8/9] Building the optional shell example ISO (build\shell.iso)...
call :compile_c "examples\shell\shell.c" "build\shell\shell.obj" || goto :failed
call :compile_c "examples\shell\interrupts.c" "build\shell\interrupts.obj" || goto :failed
call :compile_s "examples\shell\isr.S" "build\shell\isr.obj" || goto :failed

"%LLD%" -m elf_x86_64 -nostdlib -static -z max-page-size=0x1000 -z noexecstack --gc-sections -T "lib\easyos\linker.ld" -o "build\shell.elf" "build\shell\shell.obj" "build\shell\interrupts.obj" "build\shell\isr.obj" "build\libeasyos.a"
if errorlevel 1 goto :failed
if not exist "build\shell.elf" goto :failed

call :make_iso "build\shell.elf" "build\shell.iso" || goto :failed

echo [9/9] Done.
echo.
echo ============================================================
echo  [OK] Build finished successfully.
for %%F in ("easyos.iso" "build\files.iso" "build\shell.iso" "build\disk.img" "build\limine-bios.bin") do echo   %%~nxF : %%~fF [%%~zF bytes]
for %%F in ("build\libeasyos.a" "build\easyos.elf" "build\files.elf" "build\shell.elf" "build\mkdisk.exe" "build\mkboot.exe") do echo   %%~nxF : %%~fF [%%~zF bytes]
echo ============================================================
echo  Minimal kernel:  run.bat
echo  Files example:   run.bat files
echo  Shell demo:      run.bat shell
echo  Shell + disk:    run.bat shell disk   (then: setup / format / install)
echo  Installed disk:  run.bat bootdisk      (no ISO, boots build\disk.img)
echo  Manual:          qemu-system-x86_64 -M pc -m 512M -cdrom easyos.iso -boot d -vga std
echo.
exit /b 0

rem --- Subroutines ------------------------------------------------------------
:compile_c
"%CLANG%" %CFLAGS% -c "%~1" -o "%~2"
if errorlevel 1 (
    echo [ERROR] C compilation failed: %~1
    exit /b 1
)
exit /b 0

:compile_s
"%CLANG%" %ASFLAGS% -c "%~1" -o "%~2"
if errorlevel 1 (
    echo [ERROR] Assembly failed: %~1
    exit /b 1
)
exit /b 0

rem Build a hybrid BIOS + UEFI ISO: make_iso <kernel.elf> <output.iso>
:make_iso
set "ISO_ELF=%~1"
set "ISO_OUT=%~2"
set "ISO_STAGE=build\iso_%~n2"
if exist "%ISO_STAGE%" rmdir /s /q "%ISO_STAGE%"
mkdir "%ISO_STAGE%\boot\limine" >nul 2>nul
if errorlevel 1 exit /b 1
mkdir "%ISO_STAGE%\EFI\BOOT" >nul 2>nul
if errorlevel 1 exit /b 1
copy /Y "limine.conf" "%ISO_STAGE%\boot\limine\limine.conf" >nul
if errorlevel 1 exit /b 1
copy /Y "third_party\limine\limine-bios.sys" "%ISO_STAGE%\boot\limine\limine-bios.sys" >nul
if errorlevel 1 exit /b 1
copy /Y "third_party\limine\limine-bios-cd.bin" "%ISO_STAGE%\boot\limine\limine-bios-cd.bin" >nul
if errorlevel 1 exit /b 1
copy /Y "third_party\limine\limine-uefi-cd.bin" "%ISO_STAGE%\boot\limine\limine-uefi-cd.bin" >nul
if errorlevel 1 exit /b 1
copy /Y "third_party\limine\BOOTX64.EFI" "%ISO_STAGE%\EFI\BOOT\BOOTX64.EFI" >nul
if errorlevel 1 exit /b 1
copy /Y "build\limine-bios.bin" "%ISO_STAGE%\boot\limine\limine-bios.bin" >nul
if errorlevel 1 exit /b 1
copy /Y "%ISO_ELF%" "%ISO_STAGE%\boot\easyos.elf" >nul
if errorlevel 1 exit /b 1
"%XORRISO%" -as mkisofs -R -r -J -b boot/limine/limine-bios-cd.bin -no-emul-boot -boot-load-size 4 -boot-info-table -hfsplus -apm-block-size 2048 --efi-boot boot/limine/limine-uefi-cd.bin -efi-boot-part --efi-boot-image --protective-msdos-label "%ISO_STAGE%" -o "%ISO_OUT%"
if errorlevel 1 exit /b 1
echo Installing the Limine BIOS boot code into %ISO_OUT%...
"third_party\limine\limine.exe" bios-install "%ISO_OUT%"
if errorlevel 1 exit /b 1
exit /b 0

rem --- Clean -------------------------------------------------------------------
:clean
if exist "build" rmdir /s /q "build"
if exist "easyos.iso" del /q "easyos.iso"
if exist "iso_root" rmdir /s /q "iso_root"
echo [clean] Removed build\, easyos.iso and iso_root\.
exit /b 0

:usage
echo Usage: build.bat [clean]
echo   (no arguments)  compile libraries + examples, create easyos.iso, build\files.iso,
echo                   build\shell.iso, build\disk.img, build\limine-bios.bin and
echo                   build\libeasyos.a
echo   clean           remove build outputs and easyos.iso
exit /b 0

rem --- Error messages ----------------------------------------------------------
:no_clang
echo [ERROR] clang was not found.
echo         Install LLVM (https://llvm.org/) or add clang.exe to PATH.
echo         Default fallback checked: %ProgramFiles%\LLVM\bin\clang.exe
exit /b 1

:no_lld
echo [ERROR] ld.lld was not found.
echo         It ships with LLVM and is usually next to clang.exe.
exit /b 1

:no_ar
echo [ERROR] llvm-ar was not found.
echo         It ships with LLVM and is usually next to clang.exe.
exit /b 1

:no_xorriso
echo [ERROR] xorriso was not found.
echo         Add xorriso.exe to PATH, install it under %ProgramFiles%\xorriso,
echo         or place it at %LOCALAPPDATA%\Cosmos\Tools\xorriso\xorriso.exe.
exit /b 1

:no_limine
echo [ERROR] Required Limine files are missing from third_party\limine\.
echo         Expected: limine.exe, limine-bios.sys, limine-bios-cd.bin,
echo                   limine-uefi-cd.bin and BOOTX64.EFI.
echo         See third_party\README.md or the "Getting Limine" section of README.md.
exit /b 1

:no_limine_h
echo [ERROR] Limine's protocol header is missing: third_party\limine\limine.h
echo         Download it from the limine-protocol repository:
echo         https://raw.githubusercontent.com/limine-bootloader/limine-protocol/trunk/include/limine.h
echo         and save it as third_party\limine\limine.h.
exit /b 1

:cannot_clean
echo [ERROR] Could not remove the old build\ directory. Close programs using its files and retry.
exit /b 1

:failed
echo.
echo [ERROR] Build failed. See the messages above.
exit /b 1
