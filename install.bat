@echo off
setlocal EnableExtensions
cd /d "%~dp0"

rem ============================================================================
rem  EasyOs installer
rem
rem  Installs everything the 'easyos' command needs into %LOCALAPPDATA%\EasyOs:
rem    - the prebuilt EasyOs library (lib\libeasyos.a) with its public headers
rem      (include\easyos\*.h) next to it, plus the shared linker script
rem      (lib\easyos\linker.ld)
rem    - Limine bootloader files + limine.h (third_party\limine\), downloaded
rem      from the official v12.12.0 release (same files/URLs as
rem      third_party\README.md describes)
rem    - the easyos command line tool (bin\easyos.exe), added to your PATH
rem
rem  Usage:  install.bat
rem ============================================================================

set "APPDIR=%LOCALAPPDATA%\EasyOs"

echo ============================================================
echo  EasyOs installer
echo ============================================================
echo  Install directory: %APPDIR%
echo.

rem --- Preflight: everything must be next to this script ----------------------
if not exist "dist\libeasyos.a" goto :no_dist_lib
if not exist "lib\easyos\linker.ld" goto :no_linker
if not exist "include\easyos\easyos.h" goto :no_headers

rem Use the prebuilt easyos.exe; if it is missing, try to compile it with clang.
if exist "dist\easyos.exe" goto :easyos_ok
echo [info] dist\easyos.exe is missing - trying to compile it with clang...
set "CLANG="
for /f "delims=" %%I in ('where clang 2^>nul') do if not defined CLANG set "CLANG=%%I"
if not defined CLANG if exist "%ProgramFiles%\LLVM\bin\clang.exe" set "CLANG=%ProgramFiles%\LLVM\bin\clang.exe"
if not defined CLANG goto :no_easyos
"%CLANG%" -O2 -Wall -Wextra -Werror "tools\easyos.c" -o "dist\easyos.exe"
if errorlevel 1 goto :no_easyos
if not exist "dist\easyos.exe" goto :no_easyos
:easyos_ok

rem --- Create the directory tree ----------------------------------------------
mkdir "%APPDIR%" 2>nul
mkdir "%APPDIR%\bin" 2>nul
mkdir "%APPDIR%\include\easyos" 2>nul
mkdir "%APPDIR%\lib\easyos" 2>nul
mkdir "%APPDIR%\third_party\limine" 2>nul

rem --- Headers + prebuilt library ---------------------------------------------
echo [1/5] Installing headers and the prebuilt library...
copy /Y "include\easyos\*.h" "%APPDIR%\include\easyos\" >nul
if errorlevel 1 goto :failed
copy /Y "dist\libeasyos.a" "%APPDIR%\lib\libeasyos.a" >nul
if errorlevel 1 goto :failed
copy /Y "lib\easyos\linker.ld" "%APPDIR%\lib\easyos\linker.ld" >nul
if errorlevel 1 goto :failed

rem --- Limine (downloaded like third_party\README.md describes) ---------------
echo [2/5] Installing Limine...
set "LIMINE_DIR=%APPDIR%\third_party\limine"
set "LIMINE_OK=1"
for %%F in (limine.exe limine.h limine-bios.sys limine-bios-cd.bin limine-uefi-cd.bin BOOTX64.EFI) do if not exist "%LIMINE_DIR%\%%F" set "LIMINE_OK=0"
if "%LIMINE_OK%"=="1" goto :limine_done

echo        Downloading Limine v12.12.0 from GitHub...
set "LIMINE_TMP=%TEMP%\easyos-limine"
if exist "%LIMINE_TMP%" rmdir /s /q "%LIMINE_TMP%"
mkdir "%LIMINE_TMP%" >nul
powershell -NoProfile -Command "[Net.ServicePointManager]::SecurityProtocol=[Net.SecurityProtocolType]::Tls12; $ProgressPreference='SilentlyContinue'; Invoke-WebRequest -Uri 'https://github.com/limine-bootloader/limine/releases/download/v12.12.0/limine-binary.zip' -OutFile '%LIMINE_TMP%\limine-binary.zip'; Invoke-WebRequest -Uri 'https://raw.githubusercontent.com/limine-bootloader/limine-protocol/trunk/include/limine.h' -OutFile '%LIMINE_TMP%\limine.h'; Expand-Archive -LiteralPath '%LIMINE_TMP%\limine-binary.zip' -DestinationPath '%LIMINE_TMP%' -Force"
if errorlevel 1 goto :limine_download_failed

if not exist "%LIMINE_TMP%\limine-binary\BOOTX64.EFI" goto :limine_layout
copy /Y "%LIMINE_TMP%\limine-binary\BOOTX64.EFI" "%LIMINE_DIR%\" >nul
copy /Y "%LIMINE_TMP%\limine-binary\limine-bios.sys" "%LIMINE_DIR%\" >nul
copy /Y "%LIMINE_TMP%\limine-binary\limine-bios-cd.bin" "%LIMINE_DIR%\" >nul
copy /Y "%LIMINE_TMP%\limine-binary\limine-uefi-cd.bin" "%LIMINE_DIR%\" >nul
copy /Y "%LIMINE_TMP%\limine-binary\limine-tool-windows-x86\limine.exe" "%LIMINE_DIR%\" >nul
copy /Y "%LIMINE_TMP%\limine.h" "%LIMINE_DIR%\" >nul
rmdir /s /q "%LIMINE_TMP%"

for %%F in (limine.exe limine.h limine-bios.sys limine-bios-cd.bin limine-uefi-cd.bin BOOTX64.EFI) do if not exist "%LIMINE_DIR%\%%F" goto :limine_verify
:limine_done
echo        Limine files are in %LIMINE_DIR%

rem --- easyos.exe ---------------------------------------------------------------
echo [3/5] Installing easyos.exe...
if exist "%APPDIR%\bin\easyos.exe" del /q "%APPDIR%\bin\easyos.exe"
copy /Y "dist\easyos.exe" "%APPDIR%\bin\easyos.exe" >nul
if errorlevel 1 goto :easyos_locked

rem --- PATH ---------------------------------------------------------------------
echo [4/5] Adding %APPDIR%\bin to your user PATH...
powershell -NoProfile -Command "$p=[Environment]::GetEnvironmentVariable('Path','User'); if (-not $p) { $p='' }; $add='%APPDIR%\bin'; $present=$false; foreach ($x in $p.Split(';')) { if ($x.TrimEnd('\') -ieq $add.TrimEnd('\')) { $present=$true } }; if (-not $present) { if ($p -ne '' -and -not $p.EndsWith(';')) { $p+=';' }; [Environment]::SetEnvironmentVariable('Path', $p+$add, 'User'); Write-Host '         PATH updated.' } else { Write-Host '         PATH already contains it.' }"
set "PATH=%PATH%;%APPDIR%\bin"

rem --- Verify --------------------------------------------------------------------
echo [5/5] Verifying the installation (easyos doctor)...
"%APPDIR%\bin\easyos.exe" doctor
echo.

echo ============================================================
echo  [OK] EasyOs installed successfully.
echo.
echo   Library + headers : %APPDIR%\lib\libeasyos.a, %APPDIR%\include\easyos\
echo   Linker script     : %APPDIR%\lib\easyos\linker.ld
echo   Limine            : %APPDIR%\third_party\limine\
echo   Command tool      : %APPDIR%\bin\easyos.exe (added to PATH)
echo.
echo   Open a NEW terminal for the PATH change to take effect, then:
echo     easyos doctor          verify the installation
echo     easyos init mykernel   create a project
echo     easyos build           build it
echo     easyos run             run it in QEMU
echo ============================================================
exit /b 0

rem --- Error messages ----------------------------------------------------------
:no_dist_lib
echo [ERROR] dist\libeasyos.a is missing.
echo         This is the prebuilt EasyOs library; restore it from git or
echo         rebuild it with dist.bat (needs clang + llvm-ar).
exit /b 1

:no_linker
echo [ERROR] lib\easyos\linker.ld is missing.
echo         Restore the EasyOs repository files and retry.
exit /b 1

:no_headers
echo [ERROR] include\easyos\ is missing.
echo         Restore the EasyOs repository files and retry.
exit /b 1

:no_easyos
echo [ERROR] Could not prepare dist\easyos.exe.
echo         Install LLVM (clang) or restore dist\easyos.exe from git.
exit /b 1

:easyos_locked
echo [ERROR] Could not install %APPDIR%\bin\easyos.exe.
echo         Close any running 'easyos' process and retry.
exit /b 1

:limine_download_failed
echo [ERROR] Downloading Limine failed (no internet?).
echo         You can download it manually - see third_party\README.md - and
echo         place the files in %LIMINE_DIR%, then run install.bat again.
exit /b 1

:limine_layout
echo [ERROR] The downloaded Limine archive has an unexpected layout.
exit /b 1

:limine_verify
echo [ERROR] Some Limine files are missing in %LIMINE_DIR%.
exit /b 1

:failed
echo.
echo [ERROR] Installation failed. See the messages above.
exit /b 1
