@echo off
setlocal
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0setup_rom.ps1" %*
if errorlevel 1 (
  echo.
  echo Falha ao configurar a ROM.
  pause
)
