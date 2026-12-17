@echo off
setlocal enabledelayedexpansion

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"
set "DIST=%ROOT%\dist"
set "OUTDIR=%ROOT%\out\installer"
set "VERSION=1.0.0"

set "ISCC="
if exist "C:\Program Files\Inno Setup 7\ISCC.exe" set "ISCC=C:\Program Files\Inno Setup 7\ISCC.exe"
if not defined ISCC if exist "C:\Program Files (x86)\Inno Setup 6\ISCC.exe" set "ISCC=C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
if not defined ISCC if exist "C:\Program Files\Inno Setup 6\ISCC.exe" set "ISCC=C:\Program Files\Inno Setup 6\ISCC.exe"

if not defined ISCC (
  echo [ERROR] Inno Setup compiler ISCC.exe not found.
  exit /b 1
)
echo Using Inno Setup compiler: %ISCC%

for %%F in (
  "NitroAirPlayBridge.exe"
  "airplay2dll.dll"
  "dnssd.dll"
  "avcodec-62.dll"
  "avutil-60.dll"
  "swscale-9.dll"
  "LICENSE"
  "THIRD_PARTY_NOTICES.md"
  "PLAYFAIR-LICENSE-GPL-3.0.md"
  "ALAC-LICENSE.txt"
  "BRIDGE_README.md"
) do (
  if not exist "%DIST%\%%~F" (
    echo [ERROR] Missing required dist file: %DIST%\%%~F
    exit /b 1
  )
)

if not exist "%OUTDIR%" mkdir "%OUTDIR%"

"%ISCC%" /DMyAppVersion="%VERSION%" /O"%OUTDIR%" "%ROOT%\installer\NitroAirPlayBridge.iss"
if errorlevel 1 (
  echo [ERROR] ISCC compilation failed.
  exit /b 1
)

set "SETUP_EXE=%OUTDIR%\NitroAirPlayBridge-Setup-%VERSION%-x64.exe"
if not exist "%SETUP_EXE%" (
  echo [ERROR] Expected installer not found: %SETUP_EXE%
  exit /b 1
)

powershell -NoProfile -Command "$h = (Get-FileHash -Algorithm SHA256 '%SETUP_EXE%').Hash.ToLower(); $name = Split-Path -Leaf '%SETUP_EXE%'; Set-Content -Path '%OUTDIR%\SHA256SUMS.txt' -Value \"$h  $name\" -Encoding ASCII"
if errorlevel 1 (
  echo [ERROR] Failed to write SHA256SUMS.txt
  exit /b 1
)

echo [OK] Installer built: %SETUP_EXE%
type "%OUTDIR%\SHA256SUMS.txt"
exit /b 0
