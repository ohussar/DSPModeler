@echo off
cd /d "%~dp0"
echo.
echo  TANK-G FX BASE: READ FIRMWARE REPORT (levels, CPU, active slot, dbg[0..3]). Nothing is written.
echo  Play for a while first, then run this with the pedal still on.
echo  If Windows offers to FORMAT a disk, click CANCEL.
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tankg_flash.ps1" status
echo.
pause
